// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

// PPSSPP Classic fork (Stage 3.3): custom touch-control overlay used
// ONLY when Midnight Club: L.A. Remix is running. For every other game,
// EmuScreen keeps using the stock CreatePadLayout root view and none of
// this code runs. Stock GamepadEmu.* is not modified.
//
// The button artwork from the approved art package
// (~/workspace/MCLA_Remix_UI_Assets) is rendered procedurally for now
// (flat dark fill, white/orange border, text label) - the PNG textures
// will be swapped in later without changing the layout or input logic.

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Log.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/System/System.h"
#include "Common/UI/Context.h"
#include "Common/UI/ViewGroup.h"

#include "Core/Config.h"
#include "Core/ControlMapper.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/System.h"

#include "UI/GamepadEmu.h"
#include "UI/MCLAOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat brick-orange accent (no glow).
static const uint32_t MCLA_FILL = 0xB818161A;
static const uint32_t MCLA_FILL_DOWN = 0xD818161A;
static const uint32_t MCLA_EDGE = 0xFFF5F5F8;
static const uint32_t MCLA_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t MCLA_ACCENT = 0xFFC96F35;
static const uint32_t MCLA_ACCENT_DOWN = 0xFFFF9A4D;
static const uint32_t MCLA_TEXT = 0xFFF5F5F8;
static const uint32_t MCLA_TEXT_ACCENT = 0xFFF0B27E;
static const float MCLA_BORDER_WIDTH = 3.0f;

enum class MCLAShape {
	Circle,
	RoundRect,
	Pedal,  // tall rounded rect (gas / brake pedals)
};

enum class MCLAGlyph {
	None,         // text label only
	SquareOutline,  // drawn outline instead of a label (menu SQUARE)
	CircleRing,   // drawn ring instead of a label (menu O / Circle)
};

// Draws a filled disc of radius r centered on (cx, cy), built from
// horizontal strips of UIContext::FillRect. (v1 used DrawBuffer::Circle,
// whose UV mapping sampled a transparent atlas texel at u_mul=0 - the
// discs rendered nothing on device, leaving cross-shaped buttons.
// FillRect with a solid-color Drawable is the proven path.)
static void DrawFilledDisc(UIContext &dc, float cx, float cy, float r, uint32_t color) {
	if (r <= 0.0f || (color & 0xFF000000) == 0) {
		return;
	}
	const int strips = 24;
	const UI::Drawable drawable(color);
	for (int i = 0; i < strips; i++) {
		const float y0 = cy - r + (2.0f * r * (float)i) / (float)strips;
		const float y1 = cy - r + (2.0f * r * (float)(i + 1)) / (float)strips;
		const float dy = (y0 + y1) * 0.5f - cy;
		const float half = std::sqrt(std::max(0.0f, r * r - dy * dy));
		if (half > 0.0f) {
			dc.FillRect(drawable, Bounds(cx - half, y0, 2.0f * half, (y1 - y0) + 0.5f));
		}
	}
}

// Draws a ring (used for the menu Circle glyph): an outer disc in the
// ring color with an inner disc in the button's fill color on top.
static void DrawRing(UIContext &dc, float cx, float cy, float r, uint32_t ringColor, uint32_t innerColor) {
	DrawFilledDisc(dc, cx, cy, r, ringColor);
	DrawFilledDisc(dc, cx, cy, r - 2.5f, innerColor);
}

// Draws a filled rounded rect (square corners replaced by quarter discs).
static void DrawFilledRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t color) {
	if ((color & 0xFF000000) == 0 || b.w <= 0.0f || b.h <= 0.0f) {
		return;
	}
	radius = std::min(radius, std::min(b.w, b.h) * 0.5f);
	dc.FillRect(UI::Drawable(color), Bounds(b.x + radius, b.y, b.w - 2.0f * radius, b.h));
	dc.FillRect(UI::Drawable(color), Bounds(b.x, b.y + radius, b.w, b.h - 2.0f * radius));
	DrawFilledDisc(dc, b.x + radius, b.y + radius, radius, color);
	DrawFilledDisc(dc, b.x2() - radius, b.y + radius, radius, color);
	DrawFilledDisc(dc, b.x + radius, b.y2() - radius, radius, color);
	DrawFilledDisc(dc, b.x2() - radius, b.y2() - radius, radius, color);
}

// Draws a rounded rect as a border shape with the fill shape inset by
// MCLA_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + MCLA_BORDER_WIDTH, b.y + MCLA_BORDER_WIDTH,
		b.w - 2.0f * MCLA_BORDER_WIDTH, b.h - 2.0f * MCLA_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - MCLA_BORDER_WIDTH), fillColor);
}

// One button of the custom overlay. Touch tracking (including glide and
// RELEASE_ALL handling) is inherited verbatim from MultiTouchButton; we
// only replace the drawing and route press edges to the ControlMapper,
// following the PSPButton/CustomButton/BoolButton patterns in
// UI/GamepadEmu.cpp.
class MCLAButton : public MultiTouchButton {
public:
	// keyCode1/keyCode2 are PSP key codes (CTRL_* or VIRTKEY_*) sent via
	// ControlMapper::PSPKey on press/release edges; -1 means "no code".
	// Two codes make combo buttons (e.g. Hydraulics = D-Pad + L trigger).
	MCLAButton(std::string_view key, const char *label, MCLAShape shape, bool accent, MCLAGlyph glyph,
			float width, float height, int keyCode1, int keyCode2, const char *texPath,
			ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
		: MultiTouchButton(key, ImageID::invalid(), ImageID::invalid(), ImageID::invalid(), 1.0f, layoutParams),
		  label_(label), shape_(shape), accent_(accent), glyph_(glyph),
		  width_(width), height_(height), texPath_(texPath ? texPath : ""), controlMapper_(controlMapper) {
		if (keyCode1 >= 0) {
			keyCodes_.push_back(keyCode1);
		}
		if (keyCode2 >= 0) {
			keyCodes_.push_back(keyCode2);
		}
	}

	// BoolButton semantics: the bool is written on every down-state
	// change (used for the gear button, which drives EmuScreen's
	// pauseTrigger_ exactly like the stock pause BoolButton).
	void SetBoolValue(bool *value) { boolValue_ = value; }

	// Called on every press/release edge, after the key codes are sent.
	void SetEdgeCallback(std::function<void(bool down)> callback) { edgeCallback_ = std::move(callback); }

	// Like the stock pause button: keep the gear findable even when the
	// other controls have faded out. (MultiTouchButton's own
	// minimumAlpha_ is private, so we track our own floor here.)
	void SetOpacityFloor(float floor) { opacityFloor_ = floor; }

	bool Touch(const TouchInput &input) override {
		bool lastDown = pointerDownMask_ != 0;
		bool retval = MultiTouchButton::Touch(input);
		bool down = pointerDownMask_ != 0;

		if (down != lastDown) {
			if (down && g_Config.bHapticFeedback) {
				System_Vibrate(HAPTIC_VIRTUAL_KEY);
			}
			if (boolValue_) {
				*boolValue_ = down;
			}
			if (down) {
				if (keyCodes_.size() == 2) {
					// Combo (e.g. D-Pad + L): the game checks for the
					// direction while the modifier is ALREADY held, so
					// send the modifier now and the main code next
					// frame (see Update). Sending both in the same
					// instant made << / >> track-skip a no-op.
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, keyCodes_[1], KeyInputFlags::DOWN);
					pendingCode_ = keyCodes_[0];
				} else {
					for (int code : keyCodes_) {
						controlMapper_->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::DOWN);
					}
				}
			} else {
				if (keyCodes_.size() == 2) {
					if (pendingCode_ >= 0) {
						pendingCode_ = -1;  // released before the staggered code fired
					} else {
						controlMapper_->PSPKey(DEVICE_ID_TOUCH, keyCodes_[0], KeyInputFlags::UP);
					}
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, keyCodes_[1], KeyInputFlags::UP);
				} else {
					for (int code : keyCodes_) {
						controlMapper_->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::UP);
					}
				}
			}
			if (edgeCallback_) {
				edgeCallback_(down);
			}
		}
		return retval;
	}

	void Update() override {
		UI::View::Update();
		if (pendingCode_ >= 0) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, pendingCode_, KeyInputFlags::DOWN);
			pendingCode_ = -1;
		}
	}

	bool IsDownVisually() const override { return pointerDownMask_ != 0; }

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		(void)dc;  // Fixed sizes from the design table; no atlas involved.
		w = width_;
		h = height_;
	}

	void Draw(UIContext &dc) override {
		float opacity = std::max(GamepadGetOpacity(), opacityFloor_);
		if (opacity <= 0.0f) {
			return;
		}
		const bool down = IsDownVisually();

		// Preferred rendering: the approved art package's PNG, shipped
		// inside the APK (see the unpackMclaUiAssets Gradle task) and
		// loaded through VFS by ManagedTexture. While it is still
		// loading (or if it ever fails), fall through to the procedural
		// drawing below so the button never disappears.
		if (!texPath_.empty()) {
			if (!tex_) {
				tex_ = std::make_unique<ManagedTexture>(dc.GetDrawContext(), texPath_);
			}
			if (Draw::Texture *texture = tex_->GetTexture()) {
				Bounds b = bounds_;
				if (down) {
					const float growW = b.w * 0.04f;
					const float growH = b.h * 0.04f;
					b.x -= growW * 0.5f;
					b.y -= growH * 0.5f;
					b.w += growW;
					b.h += growH;
				}
				const uint32_t color = colorAlpha(0xFFFFFFFF, opacity);
				dc.Flush();
				dc.GetDrawContext()->BindTexture(0, texture);
				dc.Draw()->Rect(b.x, b.y, b.w, b.h, color);
				dc.Flush();
				dc.RebindTexture();
				return;
			}
		}
		const uint32_t fill = colorAlpha(down ? MCLA_FILL_DOWN : MCLA_FILL, opacity);
		const uint32_t border = colorAlpha(accent_
			? (down ? MCLA_ACCENT_DOWN : MCLA_ACCENT)
			: (down ? MCLA_EDGE_DOWN : MCLA_EDGE), opacity);
		const uint32_t textColor = colorAlpha(accent_ ? MCLA_TEXT_ACCENT : MCLA_TEXT, opacity);

		const float cx = bounds_.centerX();
		const float cy = bounds_.centerY();

		switch (shape_) {
		case MCLAShape::Circle: {
			const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
			DrawFilledDisc(dc, cx, cy, r, border);
			DrawFilledDisc(dc, cx, cy, r - MCLA_BORDER_WIDTH, fill);
			break;
		}
		case MCLAShape::RoundRect:
			DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
			break;
		case MCLAShape::Pedal:
			DrawBorderedRoundedRect(dc, bounds_, 18.0f, fill, border);
			break;
		}

		switch (glyph_) {
		case MCLAGlyph::SquareOutline: {
			const float s = std::min(bounds_.w, bounds_.h) * 0.40f;
			const float th = 2.5f;
			const UI::Drawable bar(textColor);
			dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, s, th));
			dc.FillRect(bar, Bounds(cx - s * 0.5f, cy + s * 0.5f - th, s, th));
			dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, th, s));
			dc.FillRect(bar, Bounds(cx + s * 0.5f - th, cy - s * 0.5f, th, s));
			break;
		}
		case MCLAGlyph::CircleRing: {
			const float r = std::min(bounds_.w, bounds_.h) * 0.20f;
			DrawRing(dc, cx, cy, r, textColor, fill);
			break;
		}
		case MCLAGlyph::None:
			break;
		}

		if (!label_.empty()) {
			// Fit the label inside the button: measure at scale 1, then
			// shrink (never grow past the art package's look) to fit.
			float tw = 0.0f, th = 0.0f;
			dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, label_, &tw, &th);
			float scale = 1.0f;
			if (tw > 0.0f) {
				scale = std::min(scale, (bounds_.w * 0.84f) / tw);
			}
			if (th > 0.0f) {
				scale = std::min(scale, (bounds_.h * 0.62f) / th);
			}
			dc.SetFontScale(scale, scale);
			dc.DrawText(dc.GetTheme().uiFont, label_, cx, cy, textColor, ALIGN_CENTER);
			dc.SetFontScale(1.0f, 1.0f);
		}
	}

private:
	std::string label_;
	MCLAShape shape_;
	bool accent_;
	MCLAGlyph glyph_;
	float width_;
	float height_;
	std::vector<int> keyCodes_;
	int pendingCode_ = -1;
	std::string texPath_;
	std::unique_ptr<ManagedTexture> tex_;
	ControlMapper *controlMapper_;
	bool *boolValue_ = nullptr;
	std::function<void(bool down)> edgeCallback_;
	float opacityFloor_ = 0.0f;
};

namespace {

enum class MCLARole {
	Keys,        // send keyCode1/keyCode2 on edges
	SteerLeft,   // drives the left analog stick's X axis (with SteerRight)
	SteerRight,
	StartToggle, // (legacy) sends CTRL_START and flips the layout
	LayoutToggle, // flips RACE <-> MAIN_MENU layout only, sends no keys
	Gear,        // writes the pause bool (stock pause-button idiom)
};

struct MCLAButtonDef {
	const char *key;
	const char *label;
	MCLAShape shape;
	bool accent;
	MCLAGlyph glyph;
	MCLARole role;
	float x, y;    // center, as a fraction of the layout size
	float w, h;    // size in dp
	int keyCode1;
	int keyCode2;
	const char *tex;  // APK asset path of the package PNG, "" = procedural
};

// Positions/sizes: DESIGN.md section (e). Mapping: DESIGN.md section (d),
// taken from the game's own in-game Controls screen.
const MCLAButtonDef g_raceButtons[] = {
	{ "MCLA function shift", "SHIFT", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.055f, 0.15f, 68.0f, 68.0f, CTRL_LTRIGGER, -1 , "mcla_ui/RACE/BUTTON_FUNCTION_SHIFT.png" },
	{ "MCLA headlights", "LIGHT", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.140f, 0.15f, 54.0f, 54.0f, CTRL_UP, -1 , "mcla_ui/RACE/BUTTON_HEADLIGHTS.png" },
	{ "MCLA look left", "LOOK <", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.800f, 0.15f, 54.0f, 54.0f, CTRL_LEFT, -1 , "mcla_ui/RACE/BUTTON_LOOK_LEFT.png" },
	{ "MCLA look back", "LOOK v", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.862f, 0.15f, 54.0f, 54.0f, CTRL_DOWN, -1 , "mcla_ui/RACE/BUTTON_LOOK_BACK.png" },
	{ "MCLA look right", "LOOK >", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.924f, 0.15f, 54.0f, 54.0f, CTRL_RIGHT, -1 , "mcla_ui/RACE/BUTTON_LOOK_RIGHT.png" },
	{ "MCLA settings", "MENU", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Gear, 0.500f, 0.085f, 50.0f, 50.0f, -1, -1 , "mcla_ui/RACE/BUTTON_SETTINGS.png" },
	{ "MCLA layout switch", "UI", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::LayoutToggle, 0.578f, 0.085f, 46.0f, 46.0f, -1, -1 , "" },
	{ "MCLA steer left", "<", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::SteerLeft, 0.085f, 0.79f, 88.0f, 88.0f, -1, -1 , "mcla_ui/RACE/BUTTON_STEER_LEFT.png" },
	{ "MCLA steer right", ">", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::SteerRight, 0.195f, 0.79f, 88.0f, 88.0f, -1, -1 , "mcla_ui/RACE/BUTTON_STEER_RIGHT.png" },
	{ "MCLA hydraulics left", "HYD <", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.062f, 0.53f, 58.0f, 58.0f, CTRL_LEFT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_HYDRAULICS_LEFT.png" },
	{ "MCLA hydraulics right", "HYD >", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.168f, 0.53f, 58.0f, 58.0f, CTRL_RIGHT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_HYDRAULICS_RIGHT.png" },
	{ "MCLA previous track", "<<", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.295f, 0.90f, 48.0f, 48.0f, CTRL_LEFT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_PREVIOUS_MUSIC_TRACK.png" },
	{ "MCLA gps", "GPS", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.368f, 0.90f, 52.0f, 52.0f, CTRL_SELECT, -1 , "mcla_ui/RACE/BUTTON_GPS.png" },
	{ "MCLA start", "START", MCLAShape::RoundRect, false, MCLAGlyph::None, MCLARole::Keys, 0.500f, 0.90f, 84.0f, 44.0f, CTRL_START, -1 , "mcla_ui/RACE/BUTTON_START.png" },
	{ "MCLA change camera", "CAM", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.632f, 0.90f, 52.0f, 52.0f, CTRL_CIRCLE, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_CHANGE_CAMERA.png" },
	{ "MCLA next track", ">>", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.705f, 0.90f, 48.0f, 48.0f, CTRL_RIGHT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_NEXT_MUSIC_TRACK.png" },
	{ "MCLA handbrake", "HBRAKE", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.688f, 0.76f, 74.0f, 74.0f, CTRL_RTRIGGER, -1 , "mcla_ui/RACE/BUTTON_HANDBRAKE.png" },
	{ "MCLA nitro", "NOS", MCLAShape::Circle, true, MCLAGlyph::None, MCLARole::Keys, 0.782f, 0.52f, 78.0f, 78.0f, CTRL_SQUARE, -1 , "mcla_ui/RACE/BUTTON_NOS.png" },
	{ "MCLA special ability", "ABILITY", MCLAShape::Circle, true, MCLAGlyph::None, MCLARole::Keys, 0.898f, 0.48f, 78.0f, 78.0f, CTRL_CIRCLE, -1 , "mcla_ui/RACE/BUTTON_SPECIAL_ABILITY.png" },
	{ "MCLA brake pedal", "BRAKE", MCLAShape::Pedal, false, MCLAGlyph::None, MCLARole::Keys, 0.812f, 0.76f, 60.0f, 108.0f, CTRL_TRIANGLE, -1 , "mcla_ui/RACE/BUTTON_REVERSE_BRAKE.png" },
	{ "MCLA gas pedal", "GAS", MCLAShape::Pedal, true, MCLAGlyph::None, MCLARole::Keys, 0.905f, 0.73f, 60.0f, 124.0f, CTRL_CROSS, -1 , "mcla_ui/RACE/BUTTON_GAS.png" },
};

const MCLAButtonDef g_menuButtons[] = {
	{ "MCLA menu dpad up", "^", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.090f, 0.60f, 56.0f, 56.0f, CTRL_UP, -1 , "mcla_ui/MAIN_MENU/DPAD_UP.png" },
	{ "MCLA menu dpad left", "<", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.042f, 0.73f, 56.0f, 56.0f, CTRL_LEFT, -1 , "mcla_ui/MAIN_MENU/DPAD_LEFT.png" },
	{ "MCLA menu dpad right", ">", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.138f, 0.73f, 56.0f, 56.0f, CTRL_RIGHT, -1 , "mcla_ui/MAIN_MENU/DPAD_RIGHT.png" },
	{ "MCLA menu dpad down", "v", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.090f, 0.86f, 56.0f, 56.0f, CTRL_DOWN, -1 , "mcla_ui/MAIN_MENU/DPAD_DOWN.png" },
	{ "MCLA menu triangle", "TRI", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.888f, 0.52f, 64.0f, 64.0f, CTRL_TRIANGLE, -1 , "mcla_ui/MAIN_MENU/BUTTON_TRIANGLE.png" },
	{ "MCLA menu square", "", MCLAShape::Circle, false, MCLAGlyph::SquareOutline, MCLARole::Keys, 0.838f, 0.65f, 64.0f, 64.0f, CTRL_SQUARE, -1 , "mcla_ui/MAIN_MENU/BUTTON_SQUARE.png" },
	{ "MCLA menu circle", "", MCLAShape::Circle, false, MCLAGlyph::CircleRing, MCLARole::Keys, 0.938f, 0.65f, 64.0f, 64.0f, CTRL_CIRCLE, -1 , "mcla_ui/MAIN_MENU/BUTTON_O.png" },
	{ "MCLA menu cross", "X", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.888f, 0.78f, 64.0f, 64.0f, CTRL_CROSS, -1 , "mcla_ui/MAIN_MENU/BUTTON_X.png" },
	{ "MCLA menu select", "SELECT", MCLAShape::RoundRect, false, MCLAGlyph::None, MCLARole::Keys, 0.440f, 0.90f, 76.0f, 40.0f, CTRL_SELECT, -1 , "mcla_ui/MAIN_MENU/BUTTON_SELECT.png" },
	{ "MCLA menu start", "START", MCLAShape::RoundRect, false, MCLAGlyph::None, MCLARole::Keys, 0.560f, 0.90f, 76.0f, 40.0f, CTRL_START, -1 , "mcla_ui/MAIN_MENU/BUTTON_START.png" },
	{ "MCLA menu settings", "MENU", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Gear, 0.500f, 0.085f, 50.0f, 50.0f, -1, -1 , "mcla_ui/MAIN_MENU/BUTTON_SETTINGS.png" },
	{ "MCLA menu layout switch", "UI", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::LayoutToggle, 0.578f, 0.085f, 46.0f, 46.0f, -1, -1 , "" },
};

}  // namespace

// Root view of the custom overlay. Holds the RACE and MAIN_MENU button
// sets as two child AnchorLayouts, exactly one of them visible at a
// time. START (present in both sets) flips between them; the flip is
// deferred to Update() so it never happens re-entrantly inside touch
// dispatch.
class MCLAOverlayView : public UI::AnchorLayout {
public:
	MCLAOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~MCLAOverlayView();

	void Update() override;

	void RequestLayoutToggle() { pendingToggle_ = true; }

private:
	MCLAButton *AddButton(UI::AnchorLayout *group, const MCLAButtonDef &def);
	void DoLayoutToggle();
	void ReleaseGroup(UI::AnchorLayout *group);
	void UpdateSteering();

	bool *pause_;
	ControlMapper *controlMapper_;
	float xres_;
	float yres_;
	UI::AnchorLayout *raceGroup_ = nullptr;
	UI::AnchorLayout *menuGroup_ = nullptr;
	bool menuMode_ = true;  // games boot to their menu first
	bool pendingToggle_ = false;
	bool steerLeftDown_ = false;
	bool steerRightDown_ = false;
};

MCLAOverlayView::MCLAOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), pause_(pause), controlMapper_(controlMapper), xres_(xres), yres_(yres) {
	// Mirror GamepadEmuView: no touch controls at all when the user has
	// them disabled in settings.
	if (!g_Config.bShowTouchControls) {
		return;
	}

	using namespace UI;

	raceGroup_ = Add(new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT)));
	menuGroup_ = Add(new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT)));
	raceGroup_->SetVisibility(V_GONE);  // MAIN_MENU layout is the initial one

	for (const MCLAButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, def);
	}
	for (const MCLAButtonDef &def : g_menuButtons) {
		AddButton(menuGroup_, def);
	}
}

MCLAOverlayView::~MCLAOverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

MCLAButton *MCLAOverlayView::AddButton(UI::AnchorLayout *group, const MCLAButtonDef &def) {
	using namespace UI;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(def.x * xres_, def.y * yres_, NONE, NONE, Centering::Both);
	auto *button = new MCLAButton(def.key, def.label, def.shape, def.accent, def.glyph,
		def.w, def.h, def.keyCode1, def.keyCode2, def.tex, controlMapper_, params);

	switch (def.role) {
	case MCLARole::Gear:
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
		break;
	case MCLARole::SteerLeft:
		button->SetEdgeCallback([this](bool down) {
			steerLeftDown_ = down;
			UpdateSteering();
		});
		break;
	case MCLARole::SteerRight:
		button->SetEdgeCallback([this](bool down) {
			steerRightDown_ = down;
			UpdateSteering();
		});
		break;
	case MCLARole::StartToggle:
	case MCLARole::LayoutToggle:
		button->SetEdgeCallback([this](bool down) {
			if (down) {
				RequestLayoutToggle();
			}
		});
		break;
	case MCLARole::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void MCLAOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

	if (pendingToggle_) {
		pendingToggle_ = false;
		DoLayoutToggle();
	}
}

void MCLAOverlayView::UpdateSteering() {
	const float x = (steerRightDown_ ? 1.0f : 0.0f) - (steerLeftDown_ ? 1.0f : 0.0f);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, x, 0.0f);
}

void MCLAOverlayView::ReleaseGroup(UI::AnchorLayout *group) {
	if (!group) {
		return;
	}
	// MultiTouchButton handles RELEASE_ALL by clearing its pointer mask;
	// our buttons see the resulting down->up edge and send their key UPs.
	// This must run while the group is still V_VISIBLE: ViewGroup::Touch
	// only dispatches to visible children.
	TouchInput releaseAll{};
	releaseAll.id = 0;
	releaseAll.flags = TouchInputFlags::RELEASE_ALL;
	group->Touch(releaseAll);
}

void MCLAOverlayView::DoLayoutToggle() {
	if (!raceGroup_ || !menuGroup_) {
		return;
	}
	// Release everything the outgoing layout may be holding (including
	// the START button that triggered this) before hiding it, so no
	// input can get stuck down. Steering is reset for the same reason.
	ReleaseGroup(menuMode_ ? menuGroup_ : raceGroup_);
	steerLeftDown_ = false;
	steerRightDown_ = false;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);

	menuMode_ = !menuMode_;
	raceGroup_->SetVisibility(menuMode_ ? UI::V_GONE : UI::V_VISIBLE);
	menuGroup_->SetVisibility(menuMode_ ? UI::V_VISIBLE : UI::V_GONE);
}

bool IsMCLARemixGame() {
#if defined(__arm__) && !defined(__aarch64__)
	// PPSSPP Classic fork: the custom overlay is NOT offered on
	// 32-bit ARM builds (e.g. the Helio G35 Realme C11). L.A. Remix
	// is already too heavy on that hardware; per the project owner's
	// decision the stock controls stay there. 64-bit builds (and all
	// other architectures) are unaffected.
	return false;
#endif
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "ULUS10383" || id == "ULES01144" || id == "ULJS00180";
}

UI::ViewGroup *CreateMCLAOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "MCLAOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new MCLAOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
