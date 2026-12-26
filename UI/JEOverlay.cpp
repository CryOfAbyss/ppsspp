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

// PPSSPP Classic fork: custom touch-control overlay used ONLY when
// Juiced Eliminator (PSP, USA / ULUS10090) is running. For
// every other game, EmuScreen keeps using the stock CreatePadLayout
// root view and none of this code runs. Stock GamepadEmu.* is not
// modified. The implementation mirrors the MC L.A. Remix overlay
// (UI/MCLAOverlay.cpp) - see that file for the shared design notes.
//
// The button artwork comes from the approved art package
// (~/workspace/JuicedEliminator_PSP_UI_Assets), shipped inside the APK (see the
// unpackJeUiAssets Gradle task) and rendered through ManagedTexture,
// with the procedural drawing below as a loading/failure fallback.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Data/Format/IniFile.h"
#include "Common/File/Path.h"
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
#include "UI/JEOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat ice-blue accent (no glow).
static const uint32_t JE_FILL = 0xB818161A;
static const uint32_t JE_FILL_DOWN = 0xD818161A;
static const uint32_t JE_EDGE = 0xFFF5F5F8;
static const uint32_t JE_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t JE_ACCENT = 0xFF7DD3FC;
static const uint32_t JE_ACCENT_DOWN = 0xFFBAE6FD;
static const uint32_t JE_TEXT = 0xFFF5F5F8;
static const uint32_t JE_TEXT_ACCENT = 0xFF7DD3FC;
static const float JE_BORDER_WIDTH = 3.0f;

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
// JE_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + JE_BORDER_WIDTH, b.y + JE_BORDER_WIDTH,
		b.w - 2.0f * JE_BORDER_WIDTH, b.h - 2.0f * JE_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - JE_BORDER_WIDTH), fillColor);
}

JEButton::JEButton(std::string_view key, const char *label, JEShape shape, bool accent, JEGlyph glyph,
		float width, float height, int keyCode1, int keyCode2, const char *texPath, const char *tex2Path,
		ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: MultiTouchButton(key, ImageID::invalid(), ImageID::invalid(), ImageID::invalid(), 1.0f, layoutParams),
	  label_(label), shape_(shape), accent_(accent), glyph_(glyph),
	  width_(width), height_(height), texPath_(texPath ? texPath : ""), tex2Path_(tex2Path ? tex2Path : ""), controlMapper_(controlMapper) {
	if (keyCode1 >= 0) {
		keyCodes_.push_back(keyCode1);
	}
	if (keyCode2 >= 0) {
		keyCodes_.push_back(keyCode2);
	}
}

JEButton::~JEButton() = default;


void JEButton::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void JEButton::ProcessStickTouch(float x, float y, bool down) {
	if (!down) {
		ResetStick();
		return;
	}
	const float radius = std::min(bounds_.w, bounds_.h) * 0.5f;
	if (radius <= 0.0f) {
		return;
	}
	// Mirror PSPStick::ProcessTouch: square clamp; screen Y down,
	// analog Y up, hence the negation.
	float dx = (x - bounds_.centerX()) / radius;
	float dy = (y - bounds_.centerY()) / radius;
	dx = std::min(1.0f, std::max(-1.0f, dx));
	dy = std::min(1.0f, std::max(-1.0f, dy));
	stickDX_ = dx;
	stickDY_ = -dy;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, stickDX_, stickDY_);
}

bool JEButton::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: (UI) button hidden via Touch Control
	// Visibility - invisible AND untouchable in game; the layout
	// editor (editMode_) still shows and moves it.
	if (!editMode_ && def_ && def_->role == JERole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return false;
	}
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (def_ && def_->role == JERole::Stick) {
		if (input.flags & TouchInputFlags::RELEASE_ALL) {
			ResetStick();
			return false;
		}
		if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
			return false;
		}
		if (input.flags & TouchInputFlags::DOWN) {
			if (stickDragPointer_ == -1 && bounds_.Expand(bounds_.w * 0.25f, bounds_.h * 0.25f).Contains(input.x, input.y)) {
				stickDragPointer_ = input.id;
				ProcessStickTouch(input.x, input.y, true);
				return true;
			}
			return false;
		}
		if (input.flags & TouchInputFlags::MOVE) {
			if (input.id == stickDragPointer_) {
				ProcessStickTouch(input.x, input.y, true);
				return true;
			}
			return false;
		}
		if (input.flags & TouchInputFlags::UP) {
			if (input.id == stickDragPointer_) {
				ProcessStickTouch(input.x, input.y, false);
				return true;
			}
			return false;
		}
		return false;
	}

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
		// PPSSPP Classic fork: Juiced Eliminator has no combo buttons - every
		// def carries a single code, sent directly on the edge (the
		// MCLA overlay's combo state machine is not needed here).
		if (down) {
			for (int code : keyCodes_) {
				controlMapper_->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::DOWN);
			}
		} else {
			for (int code : keyCodes_) {
				controlMapper_->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::UP);
			}
		}
		if (edgeCallback_) {
			// PPSSPP Classic fork: the layout-switch buttons react only
			// to a genuine new press. MultiTouchButton also sets the
			// down bit on MOVE (glide), and after a layout flip the
			// incoming layout's switch button sits at the exact same
			// spot as the one just pressed - the still-held finger
			// would glide-press it and flip the layout straight back,
			// over and over. So for these buttons a down edge only
			// counts when the input that caused it is a real DOWN.
			const bool toggleButton = def_ && (def_->role == JERole::LayoutToggle || def_->role == JERole::StartToggle);
			if (!toggleButton || !down || (input.flags & TouchInputFlags::DOWN) != 0) {
				edgeCallback_(down);
			}
		}
	}
	return retval;
}

void JEButton::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: nothing per-frame to do - no combo state
	// machine in this game (see Touch).
}

void JEButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void JEButton::Draw(UIContext &dc) {
	if (!editMode_ && def_ && def_->role == JERole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return;
	}
	float opacity;
	if (editMode_) {
		// PPSSPP Classic fork: in the layout editor the game is not
		// driving the touch-control fade, so use fixed opacities;
		// edit-hidden buttons stay findable at 25%.
		opacity = editHidden_ ? 0.25f : g_Config.iTouchButtonOpacity / 100.0f;
	} else {
		opacity = std::max(GamepadGetOpacity(), opacityFloor_);
		if (opacity <= 0.0f) {
			return;
		}
	}
	const bool down = IsDownVisually();

	// Preferred rendering: the approved art package's PNG, shipped
	// inside the APK (see the unpackJeUiAssets Gradle task) and
	// loaded through VFS by ManagedTexture. While it is still
	// loading (or if it ever fails), fall through to the procedural
	// drawing below so the button never disappears.
	if (!texPath_.empty()) {
		if (!tex_) {
			tex_ = GetCachedTouchArtTexture(dc.GetDrawContext(), texPath_.c_str());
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
			if (def_ && def_->role == JERole::Stick && !tex2Path_.empty()) {
				if (!tex2_) {
					tex2_ = GetCachedTouchArtTexture(dc.GetDrawContext(), tex2Path_.c_str());
				}
				if (Draw::Texture *nub = tex2_->GetTexture()) {
					const float nubSize = bounds_.w * 0.46f;
					const float nubX = bounds_.centerX() + stickDX_ * bounds_.w * 0.27f - nubSize * 0.5f;
					const float nubY = bounds_.centerY() - stickDY_ * bounds_.h * 0.27f - nubSize * 0.5f;
					dc.GetDrawContext()->BindTexture(0, nub);
					dc.Draw()->Rect(nubX, nubY, nubSize, nubSize, color);
					dc.Flush();
				}
			}
			dc.RebindTexture();
			return;
		}
	}
	const uint32_t fill = colorAlpha(down ? JE_FILL_DOWN : JE_FILL, opacity);
	const uint32_t border = colorAlpha(accent_
		? (down ? JE_ACCENT_DOWN : JE_ACCENT)
		: (down ? JE_EDGE_DOWN : JE_EDGE), opacity);
	const uint32_t textColor = colorAlpha(accent_ ? JE_TEXT_ACCENT : JE_TEXT, opacity);

	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();

	switch (shape_) {
	case JEShape::Circle: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - JE_BORDER_WIDTH, fill);
		break;
	}
	case JEShape::RoundRect:
		DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
		break;
	case JEShape::Pedal:
		DrawBorderedRoundedRect(dc, bounds_, 18.0f, fill, border);
		break;
	}

	switch (glyph_) {
	case JEGlyph::SquareOutline: {
		const float s = std::min(bounds_.w, bounds_.h) * 0.40f;
		const float th = 2.5f;
		const UI::Drawable bar(textColor);
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy + s * 0.5f - th, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, th, s));
		dc.FillRect(bar, Bounds(cx + s * 0.5f - th, cy - s * 0.5f, th, s));
		break;
	}
	case JEGlyph::CircleRing: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.20f;
		DrawRing(dc, cx, cy, r, textColor, fill);
		break;
	}
	case JEGlyph::None:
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

JEButton *CreateJEButton(const JEButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new JEButton(def.key, def.label, def.shape, def.accent, def.glyph,
		def.w, def.h, def.keyCode1, def.keyCode2, def.tex, def.tex2, controlMapper, layoutParams);
	button->SetDef(&def);
	return button;
}

namespace {

// Positions/sizes mirror the MC L.A. Remix overlay's tables (same
// screen composition by design). Mapping: the game's own in-game
// Controls screen (PSP version) - Throttle X, Brake Square, Reverse
// Triangle, Parking Brake Circle, Nitro R, Gear L, Change View
// SELECT, Driver Names D-Pad Up, View Behind D-Pad Down, Pause
// START, steering on the analog stick. Brake and Reverse are
// SEPARATE buttons in this game (unlike Juiced 2's combined
// Brake/Reverse pedal) - the owner tested a combined pedal and
// rejected it. Driver Names / View Behind are D-Pad-derived
// functions sent as plain CTRL_UP / CTRL_DOWN, the same way the
// MCLA overlay sends its plain D-Pad functions (headlights, look
// back); this game has no L-modified combos, and L here is Gear,
// so no combo state machine is needed (same as Juiced 2).
const JEButtonDef g_raceButtons[] = {
	{ "JE gear", "GEAR", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.055f, 0.15f, 68.0f, 68.0f, CTRL_LTRIGGER, -1 , "je_ui/RACE/BUTTON_GEAR.png" },
	{ "JE driver names", "NAMES", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.140f, 0.15f, 54.0f, 54.0f, CTRL_UP, -1 , "je_ui/RACE/BUTTON_DRIVER_NAMES.png" },
	{ "JE settings", "MENU", JEShape::Circle, false, JEGlyph::None, JERole::Gear, 0.500f, 0.085f, 50.0f, 50.0f, -1, -1 , "je_ui/RACE/BUTTON_SETTINGS.png" },
	{ "JE layout switch", "UI", JEShape::Circle, false, JEGlyph::None, JERole::LayoutToggle, 0.578f, 0.085f, 50.0f, 50.0f, -1, -1 , "dual_ui/BUTTON_UI.png" },
	{ "JE view behind", "BEHIND", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.862f, 0.15f, 54.0f, 54.0f, CTRL_DOWN, -1 , "je_ui/RACE/BUTTON_VIEW_BEHIND.png" },
	{ "JE steer left", "<", JEShape::Circle, false, JEGlyph::None, JERole::SteerLeft, 0.085f, 0.79f, 88.0f, 88.0f, -1, -1 , "je_ui/RACE/BUTTON_STEER_LEFT.png" },
	{ "JE steer right", ">", JEShape::Circle, false, JEGlyph::None, JERole::SteerRight, 0.195f, 0.79f, 88.0f, 88.0f, -1, -1 , "je_ui/RACE/BUTTON_STEER_RIGHT.png" },
	{ "JE change view", "VIEW", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.368f, 0.90f, 52.0f, 52.0f, CTRL_SELECT, -1 , "je_ui/RACE/BUTTON_CHANGE_VIEW.png" },
	{ "JE fast forward", ">>", JEShape::RoundRect, false, JEGlyph::None, JERole::FastForward, 0.380f, 0.90f, 76.0f, 40.0f, -1, -1, "je_ui/MAIN_MENU/BUTTON_FAST_FORWARD.png" },
	{ "JE start", "START", JEShape::RoundRect, false, JEGlyph::None, JERole::Keys, 0.620f, 0.90f, 76.0f, 40.0f, CTRL_START, -1 , "je_ui/MAIN_MENU/BUTTON_START.png" },
	{ "JE parking brake", "HBRAKE", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.688f, 0.76f, 74.0f, 74.0f, CTRL_CIRCLE, -1 , "je_ui/RACE/BUTTON_PARKING_BRAKE.png" },
	{ "JE nitro", "NITRO", JEShape::Circle, true, JEGlyph::None, JERole::Keys, 0.782f, 0.52f, 78.0f, 78.0f, CTRL_RTRIGGER, -1 , "je_ui/RACE/BUTTON_NITRO.png" },
	{ "JE reverse", "REVERSE", JEShape::Circle, true, JEGlyph::None, JERole::Keys, 0.898f, 0.48f, 78.0f, 78.0f, CTRL_TRIANGLE, -1 , "je_ui/RACE/BUTTON_REVERSE.png" },
	// PPSSPP Classic fork: pedal bounds are square - the PNG art is
	// 512x512 (same lesson as the MCLA pedals, owner report run #15).
	{ "JE brake pedal", "BRAKE", JEShape::Pedal, false, JEGlyph::None, JERole::Keys, 0.812f, 0.76f, 92.0f, 92.0f, CTRL_SQUARE, -1 , "je_ui/RACE/BUTTON_BRAKE.png" },
	{ "JE throttle pedal", "GAS", JEShape::Pedal, true, JEGlyph::None, JERole::Keys, 0.905f, 0.73f, 100.0f, 100.0f, CTRL_CROSS, -1 , "je_ui/RACE/BUTTON_THROTTLE.png" },
};

const JEButtonDef g_menuButtons[] = {
	// Stock PPSSPP shape/size/position (InitPadLayout landscape),
	// v3 skin. HOME hidden by default exactly like stock.
	{ "JE menu dpad up", "^", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.090f, 0.60f, 56.0f, 56.0f, CTRL_UP, -1, "je_ui/MAIN_MENU/DPAD_UP.png" },
	{ "JE menu dpad left", "<", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.042f, 0.73f, 56.0f, 56.0f, CTRL_LEFT, -1, "je_ui/MAIN_MENU/DPAD_LEFT.png" },
	{ "JE menu dpad right", ">", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.138f, 0.73f, 56.0f, 56.0f, CTRL_RIGHT, -1, "je_ui/MAIN_MENU/DPAD_RIGHT.png" },
	{ "JE menu dpad down", "v", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.090f, 0.86f, 56.0f, 56.0f, CTRL_DOWN, -1, "je_ui/MAIN_MENU/DPAD_DOWN.png" },
	{ "JE menu analog stick", "", JEShape::Circle, false, JEGlyph::None, JERole::Stick, 0.090f, 0.90f, 140.0f, 140.0f, -1, -1, "je_ui/MAIN_MENU/STICK_BASE.png", "je_ui/MAIN_MENU/STICK_NUB.png" },
	{ "JE menu l", "L", JEShape::RoundRect, false, JEGlyph::None, JERole::Keys, 0.060f, 0.30f, 96.0f, 46.0f, CTRL_LTRIGGER, -1, "je_ui/MAIN_MENU/BUTTON_L.png" },
	{ "JE menu r", "R", JEShape::RoundRect, false, JEGlyph::None, JERole::Keys, 0.940f, 0.30f, 96.0f, 46.0f, CTRL_RTRIGGER, -1, "je_ui/MAIN_MENU/BUTTON_R.png" },
	{ "JE menu triangle", "TRI", JEShape::Circle, false, JEGlyph::None, JERole::Keys, 0.888f, 0.52f, 68.0f, 68.0f, CTRL_TRIANGLE, -1, "je_ui/MAIN_MENU/BUTTON_TRIANGLE.png" },
	{ "JE menu square", "", JEShape::Circle, false, JEGlyph::SquareOutline, JERole::Keys, 0.838f, 0.65f, 68.0f, 68.0f, CTRL_SQUARE, -1, "je_ui/MAIN_MENU/BUTTON_SQUARE.png" },
	{ "JE menu circle", "", JEShape::Circle, false, JEGlyph::CircleRing, JERole::Keys, 0.938f, 0.65f, 68.0f, 68.0f, CTRL_CIRCLE, -1, "je_ui/MAIN_MENU/BUTTON_O.png" },
	{ "JE menu cross", "X", JEShape::Circle, true, JEGlyph::None, JERole::Keys, 0.888f, 0.78f, 68.0f, 68.0f, CTRL_CROSS, -1, "je_ui/MAIN_MENU/BUTTON_X.png" },
	{ "JE menu fast forward", ">>", JEShape::RoundRect, false, JEGlyph::None, JERole::FastForward, 0.380f, 0.90f, 76.0f, 40.0f, -1, -1, "je_ui/MAIN_MENU/BUTTON_FAST_FORWARD.png" },
	{ "JE menu select", "SELECT", JEShape::RoundRect, false, JEGlyph::None, JERole::Keys, 0.440f, 0.90f, 76.0f, 40.0f, CTRL_SELECT, -1, "je_ui/MAIN_MENU/BUTTON_SELECT.png" },
	{ "JE menu start", "START", JEShape::RoundRect, true, JEGlyph::None, JERole::Keys, 0.560f, 0.90f, 76.0f, 40.0f, CTRL_START, -1, "je_ui/MAIN_MENU/BUTTON_START.png" },
	{ "JE menu home", "HOME", JEShape::RoundRect, false, JEGlyph::None, JERole::Keys, 0.500f, 0.80f, 76.0f, 40.0f, CTRL_HOME, -1, "je_ui/MAIN_MENU/BUTTON_HOME.png", "", true },
	{ "JE menu settings", "MENU", JEShape::Circle, false, JEGlyph::None, JERole::Gear, 0.500f, 0.085f, 51.0f, 51.0f, -1, -1, "je_ui/MAIN_MENU/BUTTON_SETTINGS.png" },
	{ "JE menu layout switch", "UI", JEShape::Circle, false, JEGlyph::None, JERole::LayoutToggle, 0.578f, 0.085f, 50.0f, 50.0f, -1, -1, "dual_ui/BUTTON_UI.png" },
};

}  // namespace

void JEDefaultCenter(JELayoutGroup group, const JEButtonDef &def,
		float xres, float yres, float &cx, float &cy) {
	cx = def.x;
	cy = def.y;
	if (xres <= 0.0f || yres <= 0.0f || (group != JELayoutGroup::Menu && def.role != JERole::Gear && def.role != JERole::LayoutToggle && def.role != JERole::FastForward && std::strcmp(def.key, "JE start"))) {
		return;
	}
	// Stock PPSSPP default touch layout (InitPadLayout, landscape),
	// same as the MCLA overlay menu.
	const float dpadX = 125.0f;
	const float dpadY = yres - 250.0f;
	const float actionX = xres - 120.0f;
	const float actionY = yres - 120.0f;
	const float bottomSpacing = xres < 750.0f ? 80.0f : 100.0f;
	float px = -1.0f, py = -1.0f;
	if (!std::strcmp(def.key, "JE menu dpad up")) { px = dpadX; py = dpadY - 50.0f; }
	else if (!std::strcmp(def.key, "JE menu dpad down")) { px = dpadX; py = dpadY + 50.0f; }
	else if (!std::strcmp(def.key, "JE menu dpad left")) { px = dpadX - 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "JE menu dpad right")) { px = dpadX + 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "JE menu triangle")) { px = actionX; py = actionY - 60.0f; }
	else if (!std::strcmp(def.key, "JE menu cross")) { px = actionX; py = actionY + 60.0f; }
	else if (!std::strcmp(def.key, "JE menu square")) { px = actionX - 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "JE menu circle")) { px = actionX + 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "JE menu select")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JE menu start") || !std::strcmp(def.key, "JE start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JE menu settings") || !std::strcmp(def.key, "JE settings")) { px = xres * 0.5f; py = 36.0f; }
	else if (!std::strcmp(def.key, "JE menu analog stick")) { px = 125.0f; py = yres - 80.0f; }
	else if (!std::strcmp(def.key, "JE menu l")) { px = 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "JE menu r")) { px = xres - 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "JE menu fast forward") || !std::strcmp(def.key, "JE fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JE menu home")) { px = xres * 0.5f; py = yres - 110.0f; }
	else if (!std::strcmp(def.key, "JE menu layout switch") || !std::strcmp(def.key, "JE layout switch")) { px = xres * 0.5f + 64.0f; py = 36.0f; }
	if (px >= 0.0f && py >= 0.0f) {
		cx = px / xres;
		cy = py / yres;
	}
}

const JEButtonDef *GetJEButtonDefs(JELayoutGroup group, int &count) {
	if (group == JELayoutGroup::Race) {
		count = (int)(sizeof(g_raceButtons) / sizeof(g_raceButtons[0]));
		return g_raceButtons;
	}
	count = (int)(sizeof(g_menuButtons) / sizeof(g_menuButtons[0]));
	return g_menuButtons;
}

// ---------------------------------------------------------------------------
// PPSSPP Classic fork: layout override store.
//
// Overrides live in memory (two maps keyed by the def key) and persist
// to a small INI file, je_layout.ini, in the SYSTEM directory (next
// to ppsspp.ini). The file is loaded lazily on first use; a missing
// file or key simply means "compiled-in defaults". On save the file is
// rewritten from the in-memory maps, so a group whose overrides were
// cleared disappears from the file entirely.
//
// File format (see EDITOR_NOTES.md): sections [RACE] / [MENU], one set
// of keys per overridden button. The INI key is the def key with spaces
// replaced by underscores, plus a suffix: .x / .y (center fractions),
// .scale (size multiplier), .hidden ("True"/"False"). A third section,
// [Editor], holds the layout editor's snap/grid preferences.
// ---------------------------------------------------------------------------
namespace {

struct JEStore {
	bool loaded = false;
	std::map<std::string, JELayoutOverride> race;
	std::map<std::string, JELayoutOverride> menu;
	bool editorSnap = false;
	bool menuStockV3 = false;
	int editorGridSize = 32;
};

JEStore g_jeStore;

std::map<std::string, JELayoutOverride> &JEStoreMap(JELayoutGroup group) {
	return group == JELayoutGroup::Race ? g_jeStore.race : g_jeStore.menu;
}

Path JEStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "je_layout.ini";
}

std::string JEIniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void JEEnsureStoreLoaded() {
	if (g_jeStore.loaded) {
		return;
	}
	g_jeStore.loaded = true;

	IniFile ini;
	if (!ini.Load(JEStorePath())) {
		return;  // No file yet: all defaults.
	}
	int menuStockV3 = 0;
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_jeStore.editorSnap);
		editor->Get("GridSize", &g_jeStore.editorGridSize);
		editor->Get("MenuStockV3", &menuStockV3);
	}
	// One-time migration (2026-12-25): MENU defaults became the stock
	// PPSSPP positions. Overrides saved under the old defaults would
	// hide them forever, so drop stored MENU overrides once; RACE
	// overrides are untouched. New MENU edits after this are kept.
	const bool migrateMenu = menuStockV3 < 1;
	g_jeStore.menuStockV3 = true;
	for (int g = 0; g < 2; g++) {
		const JELayoutGroup group = g == 0 ? JELayoutGroup::Race : JELayoutGroup::Menu;
		if (migrateMenu && group == JELayoutGroup::Menu) {
			continue;
		}
		const Section *section = ini.GetSection(group == JELayoutGroup::Race ? "RACE" : "MENU");
		if (!section) {
			continue;
		}
		int count = 0;
		const JEButtonDef *defs = GetJEButtonDefs(group, count);
		for (int i = 0; i < count; i++) {
			const std::string base = JEIniKey(defs[i].key);
			JELayoutOverride ov;
			ov.x = defs[i].x;
			ov.y = defs[i].y;
			bool any = false;
			any = section->Get(base + ".x", &ov.x) || any;
			any = section->Get(base + ".y", &ov.y) || any;
			any = section->Get(base + ".scale", &ov.scale) || any;
			any = section->Get(base + ".hidden", &ov.hidden) || any;
			if (any) {
				JEStoreMap(group)[defs[i].key] = ov;
			}
		}
	}
	if (migrateMenu) {
		JESaveLayoutStore();
	}
}

}  // namespace

bool JEGetOverride(JELayoutGroup group, const char *key, JELayoutOverride &out) {
	JEEnsureStoreLoaded();
	const auto &map = JEStoreMap(group);
	auto it = map.find(key);
	if (it == map.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void JESetOverride(JELayoutGroup group, const char *key, const JELayoutOverride &ov) {
	JEEnsureStoreLoaded();
	JEStoreMap(group)[key] = ov;
}

void JEClearGroupOverrides(JELayoutGroup group) {
	JEEnsureStoreLoaded();
	JEStoreMap(group).clear();
}

void JESaveLayoutStore() {
	JEEnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_jeStore.editorSnap);
	editor->Set("GridSize", g_jeStore.editorGridSize);
	editor->Set("MenuStockV3", 1);
	for (int g = 0; g < 2; g++) {
		const JELayoutGroup group = g == 0 ? JELayoutGroup::Race : JELayoutGroup::Menu;
		const auto &map = JEStoreMap(group);
		if (map.empty()) {
			continue;
		}
		Section *section = ini.GetOrCreateSection(group == JELayoutGroup::Race ? "RACE" : "MENU");
		for (const auto &entry : map) {
			const std::string base = JEIniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(JEStorePath())) {
		WARN_LOG(Log::System, "JEOverlay: failed to save je_layout.ini");
	}
}

bool JEGetEditorSnap() {
	JEEnsureStoreLoaded();
	return g_jeStore.editorSnap;
}

int JEGetEditorGridSize() {
	JEEnsureStoreLoaded();
	return g_jeStore.editorGridSize;
}

void JESetEditorPrefs(bool snap, int gridSize) {
	JEEnsureStoreLoaded();
	g_jeStore.editorSnap = snap;
	g_jeStore.editorGridSize = gridSize;
}

// Root view of the custom overlay. Holds the RACE and MAIN_MENU button
// sets as two child AnchorLayouts, exactly one of them visible at a
// time. The small "UI" button (present in both sets) flips between
// them; the flip is deferred to Update() so it never happens
// re-entrantly inside touch dispatch. START only sends CTRL_START.
class JEOverlayView : public UI::AnchorLayout {
public:
	JEOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~JEOverlayView();

	void Update() override;

	void RequestLayoutToggle() { pendingToggle_ = true; }

private:
	JEButton *AddButton(UI::AnchorLayout *group, JELayoutGroup layoutGroup, const JEButtonDef &def);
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

JEOverlayView::JEOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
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

	for (const JEButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, JELayoutGroup::Race, def);
	}
	for (const JEButtonDef &def : g_menuButtons) {
		AddButton(menuGroup_, JELayoutGroup::Menu, def);
	}
}

JEOverlayView::~JEOverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

JEButton *JEOverlayView::AddButton(UI::AnchorLayout *group, JELayoutGroup layoutGroup, const JEButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	JELayoutOverride ov;
	const bool hasOverride = JEGetOverride(layoutGroup, def.key, ov);
	if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
		return nullptr;
	}
	float defaultCx = def.x, defaultCy = def.y;
	JEDefaultCenter(layoutGroup, def, xres_, yres_, defaultCx, defaultCy);
	// PPSSPP Classic fork: gear/UI defaults are unified across RACE and
	// MENU (centre / centre+64dp, y=36) so switching layouts never
	// shows the UI button doubled or overlapping the gear. A stored
	// override still sitting at the old fraction default snaps to the
	// unified spot; a deliberately moved button keeps its place.
	const bool snapToDefault = hasOverride && (def.role == JERole::FastForward || !std::strcmp(def.key, "JE start") || !std::strcmp(def.key, "JE menu start") || ((def.role == JERole::Gear || def.role == JERole::LayoutToggle) && std::abs(ov.x - def.x) < 0.03f && std::abs(ov.y - def.y) < 0.03f));
	const float cx = (hasOverride && !snapToDefault) ? ov.x : defaultCx;
	const float cy = (hasOverride && !snapToDefault) ? ov.y : defaultCy;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(cx * xres_, cy * yres_, NONE, NONE, Centering::Both);
	auto *button = CreateJEButton(def, controlMapper_, params);
	if (hasOverride && !snapToDefault) {
		button->SetSizeScale(ov.scale);
	}

	switch (def.role) {
	case JERole::Gear:
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
		break;
	case JERole::SteerLeft:
		button->SetEdgeCallback([this](bool down) {
			steerLeftDown_ = down;
			UpdateSteering();
		});
		break;
	case JERole::SteerRight:
		button->SetEdgeCallback([this](bool down) {
			steerRightDown_ = down;
			UpdateSteering();
		});
		break;
	case JERole::StartToggle:
	case JERole::LayoutToggle:
		button->SetEdgeCallback([this](bool down) {
			if (down) {
				RequestLayoutToggle();
			}
		});
		break;
	case JERole::FastForward:
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
		break;
	case JERole::Stick:
	case JERole::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void JEOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

	if (pendingToggle_) {
		pendingToggle_ = false;
		DoLayoutToggle();
	}
}

void JEOverlayView::UpdateSteering() {
	const float x = (steerRightDown_ ? 1.0f : 0.0f) - (steerLeftDown_ ? 1.0f : 0.0f);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, x, 0.0f);
}

void JEOverlayView::ReleaseGroup(UI::AnchorLayout *group) {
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

void JEOverlayView::DoLayoutToggle() {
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

bool IsJuicedEliminatorGame() {
	// PPSSPP Classic fork: this overlay is intentionally enabled on
	// 32-bit ARM too (unlike the L.A. Remix and Juiced 2 overlays,
	// which stay 64-bit only) - the friend's Realme C11 is a primary
	// device for this game, so the ARMv7 build gets this overlay as
	// well.
	// PPSSPP Classic fork: USA release only - the button mapping and
	// artwork were made for ULUS10090.
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "ULUS10090";
}

void PreloadJEOverlayTextures(Draw::DrawContext *draw) {
	for (const JEButtonDef &def : g_raceButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
	for (const JEButtonDef &def : g_menuButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
}

UI::ViewGroup *CreateJEOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "JEOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new JEOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
