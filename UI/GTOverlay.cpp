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
// Gran Turismo (PSP, USA / UCUS98632) is running. For
// every other game, EmuScreen keeps using the stock CreatePadLayout
// root view and none of this code runs. Stock GamepadEmu.* is not
// modified. The implementation mirrors the MC L.A. Remix overlay
// (UI/MCLAOverlay.cpp) - see that file for the shared design notes.
//
// The button artwork comes from the approved art package
// (sr_ui pack, owner preview v6 2026-12-28), shipped inside the APK (see the
// unpackGtUiAssets Gradle task) and rendered through ManagedTexture,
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
#include "UI/GTOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat ice-blue accent (no glow).
static const uint32_t SR_FILL = 0xB818161A;
static const uint32_t SR_FILL_DOWN = 0xD818161A;
static const uint32_t SR_EDGE = 0xFFF5F5F8;
static const uint32_t SR_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t SR_ACCENT = 0xFF7DD3FC;
static const uint32_t SR_ACCENT_DOWN = 0xFFBAE6FD;
static const uint32_t SR_TEXT = 0xFFF5F5F8;
static const uint32_t SR_TEXT_ACCENT = 0xFF7DD3FC;
static const float SR_BORDER_WIDTH = 3.0f;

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
// SR_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + SR_BORDER_WIDTH, b.y + SR_BORDER_WIDTH,
		b.w - 2.0f * SR_BORDER_WIDTH, b.h - 2.0f * SR_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - SR_BORDER_WIDTH), fillColor);
}

GTButton::GTButton(std::string_view key, const char *label, GTShape shape, bool accent, GTGlyph glyph,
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

GTButton::~GTButton() = default;


void GTButton::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void GTButton::ProcessStickTouch(float x, float y, bool down) {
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

bool GTButton::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: (UI) button hidden via Touch Control
	// Visibility - invisible AND untouchable in game; the layout
	// editor (editMode_) still shows and moves it.
	if (!editMode_ && def_ && def_->role == GTRole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return false;
	}
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (def_ && def_->role == GTRole::Stick) {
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
		// PPSSPP Classic fork: Gran Turismo has no combo buttons - every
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
			const bool toggleButton = def_ && (def_->role == GTRole::LayoutToggle || def_->role == GTRole::StartToggle);
			if (!toggleButton || !down || (input.flags & TouchInputFlags::DOWN) != 0) {
				edgeCallback_(down);
			}
		}
	}
	return retval;
}

void GTButton::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: nothing per-frame to do - no combo state
	// machine in this game (see Touch).
}

void GTButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void GTButton::Draw(UIContext &dc) {
	if (!editMode_ && def_ && def_->role == GTRole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return;
	}
	float opacity;
	if (editMode_) {
		// PPSSPP Classic fork: in the layout editor the game is not
		// driving the touch-control fade, so use fixed opacities;
		// edit-hidden buttons stay findable at 25%. A stored
		// per-button Layout 2 opacity replaces the global percent
		// (the Opacity Layout 2 preview relies on this live).
		opacity = editHidden_ ? 0.25f : g_Config.iTouchButtonOpacity / 100.0f;
		if (!editHidden_ && def_) {
			opacity = OpacityLayout2EffectiveAlpha(def_->key, opacity, opacityFloor_, true);
		}
	} else {
		opacity = std::max(GamepadGetOpacity(), opacityFloor_);
		if (def_) {
			// Per-button Layout 2 opacity; no stored value keeps
			// the global opacity exactly as before.
			opacity = OpacityLayout2EffectiveAlpha(def_->key, opacity, opacityFloor_);
		}
		if (opacity <= 0.0f) {
			return;
		}
	}
	const bool down = IsDownVisually();

	// Preferred rendering: the approved art package's PNG, shipped
	// inside the APK (see the unpackGtUiAssets Gradle task) and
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
			if (def_ && def_->role == GTRole::Stick && !tex2Path_.empty()) {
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
	const uint32_t fill = colorAlpha(down ? SR_FILL_DOWN : SR_FILL, opacity);
	const uint32_t border = colorAlpha(accent_
		? (down ? SR_ACCENT_DOWN : SR_ACCENT)
		: (down ? SR_EDGE_DOWN : SR_EDGE), opacity);
	const uint32_t textColor = colorAlpha(accent_ ? SR_TEXT_ACCENT : SR_TEXT, opacity);

	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();

	switch (shape_) {
	case GTShape::Circle: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - SR_BORDER_WIDTH, fill);
		break;
	}
	case GTShape::RoundRect:
		DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
		break;
	case GTShape::Pedal:
		DrawBorderedRoundedRect(dc, bounds_, 18.0f, fill, border);
		break;
	}

	switch (glyph_) {
	case GTGlyph::SquareOutline: {
		const float s = std::min(bounds_.w, bounds_.h) * 0.40f;
		const float th = 2.5f;
		const UI::Drawable bar(textColor);
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy + s * 0.5f - th, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, th, s));
		dc.FillRect(bar, Bounds(cx + s * 0.5f - th, cy - s * 0.5f, th, s));
		break;
	}
	case GTGlyph::CircleRing: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.20f;
		DrawRing(dc, cx, cy, r, textColor, fill);
		break;
	}
	case GTGlyph::None:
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

GTButton *CreateGTButton(const GTButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new GTButton(def.key, def.label, def.shape, def.accent, def.glyph,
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
const GTButtonDef g_raceButtons[] = {
	// Gran Turismo PSP USA v2.00 original controls, owner preview:
	// L look back, D-Pad up shift down, D-Pad down shift up, SELECT
	// camera, D-Pad steer, triangle reverse, R handbrake, square
	// brake, cross gas, START pause. Layout 2 khusus only.
	{ "GT look back", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.055f, 0.15f, 78.2f, 78.2f, CTRL_LTRIGGER, -1 , "gt_ui/RACE/BUTTON_LOOK_BACK.png" },
	{ "GT shift down", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.155f, 0.15f, 78.2f, 78.2f, CTRL_UP, -1 , "gt_ui/RACE/BUTTON_SHIFT_DOWN.png" },
	{ "GT settings", "", GTShape::Circle, false, GTGlyph::None, GTRole::Gear, 0.500f, 0.085f, 62.6f, 62.6f, -1, -1 , "gt_ui/RACE/BUTTON_SETTINGS.png" },
	{ "GT shift up", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.852f, 0.15f, 78.2f, 78.2f, CTRL_DOWN, -1 , "gt_ui/RACE/BUTTON_SHIFT_UP.png" },
	{ "GT camera", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.944f, 0.15f, 78.2f, 78.2f, CTRL_SELECT, -1 , "gt_ui/RACE/BUTTON_CAMERA.png" },
	{ "GT steer left", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.075f, 0.79f, 78.2f, 78.2f, CTRL_LEFT, -1 , "gt_ui/RACE/BUTTON_STEER_LEFT.png" },
	{ "GT steer right", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.185f, 0.79f, 78.2f, 78.2f, CTRL_RIGHT, -1 , "gt_ui/RACE/BUTTON_STEER_RIGHT.png" },
	{ "GT fast forward", ">>", GTShape::RoundRect, false, GTGlyph::None, GTRole::FastForward, 0.380f, 0.90f, 87.4f, 46.0f, -1, -1, "orig_ui/BUTTON_FAST_FORWARD.png" },
	{ "GT start", "START", GTShape::RoundRect, false, GTGlyph::None, GTRole::Keys, 0.620f, 0.90f, 87.4f, 46.0f, CTRL_START, -1 , "orig_ui/BUTTON_START.png" },
	{ "GT reverse", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.600f, 0.66f, 78.2f, 78.2f, CTRL_TRIANGLE, -1 , "gt_ui/RACE/BUTTON_REVERSE.png" },
	{ "GT handbrake", "", GTShape::Circle, false, GTGlyph::None, GTRole::Keys, 0.700f, 0.66f, 78.2f, 78.2f, CTRL_RTRIGGER, -1 , "gt_ui/RACE/BUTTON_HANDBRAKE.png" },
	{ "GT brake pedal", "BRAKE", GTShape::Pedal, false, GTGlyph::None, GTRole::Keys, 0.812f, 0.76f, 78.2f, 78.2f, CTRL_SQUARE, -1 , "gt_ui/RACE/BUTTON_BRAKE.png" },
	{ "GT throttle pedal", "GAS", GTShape::Pedal, false, GTGlyph::None, GTRole::Keys, 0.905f, 0.73f, 78.2f, 78.2f, CTRL_CROSS, -1 , "gt_ui/RACE/BUTTON_THROTTLE.png" },
};


}  // namespace

void GTDefaultCenter(GTLayoutGroup group, const GTButtonDef &def,
		float xres, float yres, float &cx, float &cy) {
	cx = def.x;
	cy = def.y;
	// PPSSPP Classic fork: the bottom row is one aligned row -
	// fast-forward, VIEW (SELECT, this game's camera button),
	// START - at the stock bottom-key spots (centre - spacing,
	// centre, centre + spacing, all at yres - 60), so VIEW can
	// never sit under the fast-forward button again (it used to
	// keep its old 0.368 fraction, exactly where fast-forward's
	// stock spot lands). Widths 87.4/78.2/87.4 at the stock spacing 115 (92 on
	// narrow screens) never overlap.
	const bool bottomRow = !std::strcmp(def.key, "GT fast forward") ||
		!std::strcmp(def.key, "GT start");
	if (xres <= 0.0f || yres <= 0.0f || (group != GTLayoutGroup::Menu && def.role != GTRole::Gear && def.role != GTRole::LayoutToggle && !bottomRow)) {
		return;
	}
	// Stock PPSSPP default touch layout (InitPadLayout, landscape),
	// same as the MCLA overlay menu.
	const float dpadX = 125.0f;
	const float dpadY = yres - 250.0f;
	const float actionX = xres - 120.0f;
	const float actionY = yres - 120.0f;
	const float bottomSpacing = xres < 750.0f ? 92.0f : 115.0f;
	float px = -1.0f, py = -1.0f;
	if (!std::strcmp(def.key, "GT fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT change view")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT menu dpad up")) { px = dpadX; py = dpadY - 50.0f; }
	else if (!std::strcmp(def.key, "GT menu dpad down")) { px = dpadX; py = dpadY + 50.0f; }
	else if (!std::strcmp(def.key, "GT menu dpad left")) { px = dpadX - 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "GT menu dpad right")) { px = dpadX + 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "GT menu triangle")) { px = actionX; py = actionY - 60.0f; }
	else if (!std::strcmp(def.key, "GT menu cross")) { px = actionX; py = actionY + 60.0f; }
	else if (!std::strcmp(def.key, "GT menu square")) { px = actionX - 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "GT menu circle")) { px = actionX + 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "GT menu select")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT menu start") || !std::strcmp(def.key, "GT start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT menu settings") || !std::strcmp(def.key, "GT settings")) { px = xres * 0.5f; py = 36.0f; }
	else if (!std::strcmp(def.key, "GT menu analog stick")) { px = 125.0f; py = yres - 80.0f; }
	else if (!std::strcmp(def.key, "GT menu l")) { px = 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "GT menu r")) { px = xres - 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "GT menu fast forward") || !std::strcmp(def.key, "GT fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GT menu home")) { px = xres * 0.5f; py = yres - 110.0f; }
	else if (!std::strcmp(def.key, "GT menu layout switch") || !std::strcmp(def.key, "GT layout switch")) { px = xres * 0.5f + 64.0f; py = 36.0f; }
	if (px >= 0.0f && py >= 0.0f) {
		cx = px / xres;
		cy = py / yres;
	}
}

const GTButtonDef *GetGTButtonDefs(GTLayoutGroup group, int &count) {
	// PPSSPP Classic fork: Layout 2 racing is RACE only (owner order
	// 2026-12-27, like GoW) - the MENU group is deleted, so there
	// are no menu defs to edit or show. Layout 1 is the stock pad
	// for navigating game menus.
	if (group != GTLayoutGroup::Race) {
		count = 0;
		return nullptr;
	}
	count = (int)(sizeof(g_raceButtons) / sizeof(g_raceButtons[0]));
	return g_raceButtons;
}

// ---------------------------------------------------------------------------
// PPSSPP Classic fork: layout override store.
//
// Overrides live in memory (two maps keyed by the def key) and persist
// to a small INI file, gt_layout.ini, in the SYSTEM directory (next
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

struct GTStore {
	bool loaded = false;
	std::map<std::string, GTLayoutOverride> race;
	std::map<std::string, GTLayoutOverride> menu;
	bool editorSnap = false;
	bool menuStockV3 = false;
	bool bottomRowV2 = false;
	bool origSizeV1 = false;
	bool startFFLayout1V1 = false;
	int editorGridSize = 32;
};

GTStore g_gtStore;

std::map<std::string, GTLayoutOverride> &GTStoreMap(GTLayoutGroup group) {
	return group == GTLayoutGroup::Race ? g_gtStore.race : g_gtStore.menu;
}

Path GTStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "gt_layout.ini";
}

std::string GTIniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void GTEnsureStoreLoaded() {
	if (g_gtStore.loaded) {
		return;
	}
	g_gtStore.loaded = true;

	IniFile ini;
	if (!ini.Load(GTStorePath())) {
		return;  // No file yet: all defaults.
	}
	int menuStockV3 = 0;
	int bottomRowV2 = 0;
	int origSizeV1 = 0;
	int startFFLayout1V1 = 0;
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_gtStore.editorSnap);
		editor->Get("GridSize", &g_gtStore.editorGridSize);
		editor->Get("MenuStockV3", &menuStockV3);
		editor->Get("BottomRowV2", &bottomRowV2);
		editor->Get("OrigSizeV1", &origSizeV1);
		editor->Get("StartFFLayout1V1", &startFFLayout1V1);
	}
	const bool menuSectionPresent = ini.GetSection("MENU") != nullptr;
	// One-time migration (2026-12-25): MENU defaults became the stock
	// PPSSPP positions. Overrides saved under the old defaults would
	// hide them forever, so drop stored MENU overrides once; RACE
	// overrides are untouched. New MENU edits after this are kept.
	const bool migrateMenu = menuStockV3 < 1;
	g_gtStore.menuStockV3 = true;
	for (int g = 0; g < 2; g++) {
		const GTLayoutGroup group = g == 0 ? GTLayoutGroup::Race : GTLayoutGroup::Menu;
		if (migrateMenu && group == GTLayoutGroup::Menu) {
			continue;
		}
		const Section *section = ini.GetSection(group == GTLayoutGroup::Race ? "RACE" : "MENU");
		if (!section) {
			continue;
		}
		int count = 0;
		const GTButtonDef *defs = GetGTButtonDefs(group, count);
		for (int i = 0; i < count; i++) {
			const std::string base = GTIniKey(defs[i].key);
			GTLayoutOverride ov;
			ov.x = defs[i].x;
			ov.y = defs[i].y;
			bool any = false;
			any = section->Get(base + ".x", &ov.x) || any;
			any = section->Get(base + ".y", &ov.y) || any;
			any = section->Get(base + ".scale", &ov.scale) || any;
			any = section->Get(base + ".hidden", &ov.hidden) || any;
			if (any) {
				GTStoreMap(group)[defs[i].key] = ov;
			}
		}
	}
	// One-time migration (2026-12-27): the bottom row became one
	// aligned row (fast-forward / VIEW / START, see
	// GTDefaultCenter) and the gear levelled with the "UI" switch.
	// Overrides saved under the old RACE/MENU model for just those
	// buttons would keep VIEW under fast-forward and the gear
	// shifted forever, so drop only their stored overrides once;
	// every other saved RACE position is kept exactly. The deleted
	// MENU group's section is dropped from the file at the same
	// save. Editor moves made after this migration are kept
	// (BottomRowV2 flag).
	const bool migrateBottomRow = bottomRowV2 < 1;
	g_gtStore.bottomRowV2 = true;
	if (migrateBottomRow) {
		static const char *const kMigratedKeys[] = {
			"GT settings", "GT fast forward", "GT start", "GT change view",
		};
		for (const char *key : kMigratedKeys) {
			g_gtStore.race.erase(key);
			g_gtStore.menu.erase(key);
		}
	}
	// One-time migration (2026-12-27): every Layout 2 button's
	// default size became the original PPSSPP size (round/pedal =
	// stock face button 68*1.15 = 78.2, >>/START = stock rect
	// 76x40*1.15 = 87.4x46, gear = stock pause 68*0.92 = 62.6,
	// the same size the global "UI" switch already uses). A size
	// scale saved against the old design sizes would keep the old
	// proportions forever, so reset only the stored scale once;
	// saved positions and hidden flags are kept exactly. Editor
	// resizes made after this migration are kept (OrigSizeV1 flag).
	const bool migrateOrigSize = origSizeV1 < 1;
	g_gtStore.origSizeV1 = true;
	if (migrateOrigSize) {
		for (auto &entry : g_gtStore.race) {
			entry.second.scale = 1.0f;
		}
		for (auto &entry : g_gtStore.menu) {
			entry.second.scale = 1.0f;
		}
	}

	// One-time migration (2026-12-27): START and >> in Layout 2 use
	// the exact Layout 1 art (orig_ui) at the exact Layout 1 size
	// (76x40 * 1.15 = 87.4x46). A size scale saved against the old
	// racing art would keep them different from Layout 1, so reset
	// only those two buttons' stored scale once; positions and
	// hidden flags are kept, later editor resizes are kept.
	const bool migrateStartFF = startFFLayout1V1 < 1;
	g_gtStore.startFFLayout1V1 = true;
	if (migrateStartFF) {
		for (auto &entry : g_gtStore.race) {
			if (entry.first == "GT fast forward" || entry.first == "GT start") {
				entry.second.scale = 1.0f;
			}
		}
	}
	if (migrateMenu || migrateBottomRow || migrateOrigSize || menuSectionPresent) {
		GTSaveLayoutStore();
	}
}

}  // namespace

bool GTGetOverride(GTLayoutGroup group, const char *key, GTLayoutOverride &out) {
	GTEnsureStoreLoaded();
	const auto &map = GTStoreMap(group);
	auto it = map.find(key);
	if (it == map.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void GTSetOverride(GTLayoutGroup group, const char *key, const GTLayoutOverride &ov) {
	GTEnsureStoreLoaded();
	GTStoreMap(group)[key] = ov;
}

void GTClearGroupOverrides(GTLayoutGroup group) {
	GTEnsureStoreLoaded();
	GTStoreMap(group).clear();
}

void GTSaveLayoutStore() {
	GTEnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_gtStore.editorSnap);
	editor->Set("GridSize", g_gtStore.editorGridSize);
	editor->Set("MenuStockV3", 1);
	editor->Set("BottomRowV2", 1);
	editor->Set("OrigSizeV1", 1);
	editor->Set("StartFFLayout1V1", 1);
	for (int g = 0; g < 2; g++) {
		const GTLayoutGroup group = g == 0 ? GTLayoutGroup::Race : GTLayoutGroup::Menu;
		const auto &map = GTStoreMap(group);
		if (map.empty()) {
			continue;
		}
		Section *section = ini.GetOrCreateSection(group == GTLayoutGroup::Race ? "RACE" : "MENU");
		for (const auto &entry : map) {
			const std::string base = GTIniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(GTStorePath())) {
		WARN_LOG(Log::System, "GTOverlay: failed to save gt_layout.ini");
	}
}

bool GTGetEditorSnap() {
	GTEnsureStoreLoaded();
	return g_gtStore.editorSnap;
}

int GTGetEditorGridSize() {
	GTEnsureStoreLoaded();
	return g_gtStore.editorGridSize;
}

void GTSetEditorPrefs(bool snap, int gridSize) {
	GTEnsureStoreLoaded();
	g_gtStore.editorSnap = snap;
	g_gtStore.editorGridSize = gridSize;
}

// Root view of the custom overlay: the RACE button set only
// (MENU group deleted 2026-12-27, like GoW). The global "UI"
// switch flips Layout 1 (stock, for game menus) <-> Layout 2
// (this RACE set). START only sends CTRL_START.
class GTOverlayView : public UI::AnchorLayout {
public:
	GTOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~GTOverlayView();

	void Update() override;


private:
	GTButton *AddButton(UI::AnchorLayout *group, GTLayoutGroup layoutGroup, const GTButtonDef &def);
	void ReleaseGroup(UI::AnchorLayout *group);
	void UpdateSteering();

	bool *pause_;
	ControlMapper *controlMapper_;
	float xres_;
	float yres_;
	UI::AnchorLayout *raceGroup_ = nullptr;
	bool steerLeftDown_ = false;
	bool steerRightDown_ = false;
};

GTOverlayView::GTOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), pause_(pause), controlMapper_(controlMapper), xres_(xres), yres_(yres) {
	// Mirror GamepadEmuView: no touch controls at all when the user has
	// them disabled in settings.
	if (!g_Config.bShowTouchControls) {
		return;
	}

	using namespace UI;

	raceGroup_ = Add(new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT)));
	// RACE only: visible from boot, no MENU group to flip to.

	for (const GTButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, GTLayoutGroup::Race, def);
	}
}

GTOverlayView::~GTOverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

GTButton *GTOverlayView::AddButton(UI::AnchorLayout *group, GTLayoutGroup layoutGroup, const GTButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	GTLayoutOverride ov;
	const bool hasOverride = GTGetOverride(layoutGroup, def.key, ov);
	if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
		return nullptr;
	}
	float defaultCx = def.x, defaultCy = def.y;
	GTDefaultCenter(layoutGroup, def, xres_, yres_, defaultCx, defaultCy);
	// PPSSPP Classic fork: a stored override always wins now that
	// the Layout 2 editor can move/resize every racing button
	// (including gear/fast-forward/start/VIEW); only the one-time
	// BottomRowV2 migration in the store load drops overrides
	// saved under the old RACE/MENU model for those buttons.
	const float cx = hasOverride ? ov.x : defaultCx;
	const float cy = hasOverride ? ov.y : defaultCy;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(cx * xres_, cy * yres_, NONE, NONE, Centering::Both);
	auto *button = CreateGTButton(def, controlMapper_, params);
	if (hasOverride) {
		button->SetSizeScale(ov.scale);
	}

	switch (def.role) {
	case GTRole::Gear:
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
		break;
	case GTRole::SteerLeft:
		button->SetEdgeCallback([this](bool down) {
			steerLeftDown_ = down;
			UpdateSteering();
		});
		break;
	case GTRole::SteerRight:
		button->SetEdgeCallback([this](bool down) {
			steerRightDown_ = down;
			UpdateSteering();
		});
		break;
	case GTRole::StartToggle:
	case GTRole::LayoutToggle:
		// Deleted with the MENU group; no def uses these roles.
		break;
	case GTRole::FastForward:
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
		break;
	case GTRole::Stick:
	case GTRole::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void GTOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

}

void GTOverlayView::UpdateSteering() {
	const float x = (steerRightDown_ ? 1.0f : 0.0f) - (steerLeftDown_ ? 1.0f : 0.0f);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, x, 0.0f);
}

void GTOverlayView::ReleaseGroup(UI::AnchorLayout *group) {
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


bool IsGranTurismoGame() {
	// PPSSPP Classic fork: this overlay is intentionally enabled on
	// 32-bit ARM too (unlike the L.A. Remix and Juiced 2 overlays,
	// which stay 64-bit only) - the friend's Realme C11 is a primary
	// device for this game, so the ARMv7 build gets this overlay as
	// well.
	// PPSSPP Classic fork: USA release only - the button mapping and
	// artwork were made for UCUS98632.
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "UCUS98632" || id == "UCUS90691";
}

void PreloadGTOverlayTextures(Draw::DrawContext *draw) {
	for (const GTButtonDef &def : g_raceButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
}

UI::ViewGroup *CreateGTOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "GTOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new GTOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
