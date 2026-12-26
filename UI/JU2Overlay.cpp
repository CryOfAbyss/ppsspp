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
// Juiced 2: Hot Import Nights (PSP, USA / ULUS10312) is running. For
// every other game, EmuScreen keeps using the stock CreatePadLayout
// root view and none of this code runs. Stock GamepadEmu.* is not
// modified. The implementation mirrors the MC L.A. Remix overlay
// (UI/MCLAOverlay.cpp) - see that file for the shared design notes.
//
// The button artwork comes from the approved art package
// (~/workspace/Juiced2_PSP_UI_Assets), shipped inside the APK (see the
// unpackJu2UiAssets Gradle task) and rendered through ManagedTexture,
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
#include "UI/JU2Overlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat ice-blue accent (no glow).
static const uint32_t JU2_FILL = 0xB818161A;
static const uint32_t JU2_FILL_DOWN = 0xD818161A;
static const uint32_t JU2_EDGE = 0xFFF5F5F8;
static const uint32_t JU2_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t JU2_ACCENT = 0xFF7DD3FC;
static const uint32_t JU2_ACCENT_DOWN = 0xFFBAE6FD;
static const uint32_t JU2_TEXT = 0xFFF5F5F8;
static const uint32_t JU2_TEXT_ACCENT = 0xFF7DD3FC;
static const float JU2_BORDER_WIDTH = 3.0f;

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
// JU2_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + JU2_BORDER_WIDTH, b.y + JU2_BORDER_WIDTH,
		b.w - 2.0f * JU2_BORDER_WIDTH, b.h - 2.0f * JU2_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - JU2_BORDER_WIDTH), fillColor);
}

JU2Button::JU2Button(std::string_view key, const char *label, JU2Shape shape, bool accent, JU2Glyph glyph,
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

JU2Button::~JU2Button() = default;


void JU2Button::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void JU2Button::ProcessStickTouch(float x, float y, bool down) {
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

bool JU2Button::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: (UI) button hidden via Touch Control
	// Visibility - invisible AND untouchable in game; the layout
	// editor (editMode_) still shows and moves it.
	if (!editMode_ && def_ && def_->role == JU2Role::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return false;
	}
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (def_ && def_->role == JU2Role::Stick) {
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
		// PPSSPP Classic fork: Juiced 2 has no combo buttons - every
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
			const bool toggleButton = def_ && (def_->role == JU2Role::LayoutToggle || def_->role == JU2Role::StartToggle);
			if (!toggleButton || !down || (input.flags & TouchInputFlags::DOWN) != 0) {
				edgeCallback_(down);
			}
		}
	}
	return retval;
}

void JU2Button::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: nothing per-frame to do - no combo state
	// machine in this game (see Touch).
}

void JU2Button::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void JU2Button::Draw(UIContext &dc) {
	if (!editMode_ && def_ && def_->role == JU2Role::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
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
	// inside the APK (see the unpackJu2UiAssets Gradle task) and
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
			if (def_ && def_->role == JU2Role::Stick && !tex2Path_.empty()) {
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
	const uint32_t fill = colorAlpha(down ? JU2_FILL_DOWN : JU2_FILL, opacity);
	const uint32_t border = colorAlpha(accent_
		? (down ? JU2_ACCENT_DOWN : JU2_ACCENT)
		: (down ? JU2_EDGE_DOWN : JU2_EDGE), opacity);
	const uint32_t textColor = colorAlpha(accent_ ? JU2_TEXT_ACCENT : JU2_TEXT, opacity);

	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();

	switch (shape_) {
	case JU2Shape::Circle: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - JU2_BORDER_WIDTH, fill);
		break;
	}
	case JU2Shape::RoundRect:
		DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
		break;
	case JU2Shape::Pedal:
		DrawBorderedRoundedRect(dc, bounds_, 18.0f, fill, border);
		break;
	}

	switch (glyph_) {
	case JU2Glyph::SquareOutline: {
		const float s = std::min(bounds_.w, bounds_.h) * 0.40f;
		const float th = 2.5f;
		const UI::Drawable bar(textColor);
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy + s * 0.5f - th, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, th, s));
		dc.FillRect(bar, Bounds(cx + s * 0.5f - th, cy - s * 0.5f, th, s));
		break;
	}
	case JU2Glyph::CircleRing: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.20f;
		DrawRing(dc, cx, cy, r, textColor, fill);
		break;
	}
	case JU2Glyph::None:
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

JU2Button *CreateJU2Button(const JU2ButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new JU2Button(def.key, def.label, def.shape, def.accent, def.glyph,
		def.w, def.h, def.keyCode1, def.keyCode2, def.tex, def.tex2, controlMapper, layoutParams);
	button->SetDef(&def);
	return button;
}

namespace {

// Positions/sizes mirror the MC L.A. Remix overlay's tables (same
// screen composition by design). Mapping: the game's own in-game
// Controls screen (PSP version) - Throttle X, Brake/Reverse Square,
// Handbrake Circle, Driver Tactics Triangle, Nitro R, Rear View L,
// Change Camera SELECT, Pause START, steering on the analog stick.
const JU2ButtonDef g_raceButtons[] = {
	{ "JU2 rear view", "REAR", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.055f, 0.15f, 68.0f, 68.0f, CTRL_LTRIGGER, -1 , "ju2_ui/RACE/BUTTON_REAR_VIEW.png" },
	{ "JU2 settings", "MENU", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Gear, 0.500f, 0.085f, 50.0f, 50.0f, -1, -1 , "ju2_ui/RACE/BUTTON_SETTINGS.png" },
	{ "JU2 layout switch", "UI", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::LayoutToggle, 0.578f, 0.085f, 50.0f, 50.0f, -1, -1 , "dual_ui/BUTTON_UI.png" },
	{ "JU2 steer left", "<", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::SteerLeft, 0.085f, 0.79f, 88.0f, 88.0f, -1, -1 , "ju2_ui/RACE/BUTTON_STEER_LEFT.png" },
	{ "JU2 steer right", ">", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::SteerRight, 0.195f, 0.79f, 88.0f, 88.0f, -1, -1 , "ju2_ui/RACE/BUTTON_STEER_RIGHT.png" },
	{ "JU2 change camera", "CAM", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.368f, 0.90f, 52.0f, 52.0f, CTRL_SELECT, -1 , "ju2_ui/RACE/BUTTON_CHANGE_CAMERA.png" },
	{ "JU2 fast forward", ">>", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::FastForward, 0.380f, 0.90f, 76.0f, 40.0f, -1, -1, "ju2_ui/MAIN_MENU/BUTTON_FAST_FORWARD.png" },
	{ "JU2 start", "START", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::Keys, 0.620f, 0.90f, 76.0f, 40.0f, CTRL_START, -1 , "ju2_ui/MAIN_MENU/BUTTON_START.png" },
	{ "JU2 handbrake", "HBRAKE", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.688f, 0.76f, 74.0f, 74.0f, CTRL_CIRCLE, -1 , "ju2_ui/RACE/BUTTON_HANDBRAKE.png" },
	{ "JU2 nitro", "NITRO", JU2Shape::Circle, true, JU2Glyph::None, JU2Role::Keys, 0.782f, 0.52f, 78.0f, 78.0f, CTRL_RTRIGGER, -1 , "ju2_ui/RACE/BUTTON_NITRO.png" },
	{ "JU2 driver tactics", "TACTICS", JU2Shape::Circle, true, JU2Glyph::None, JU2Role::Keys, 0.898f, 0.48f, 78.0f, 78.0f, CTRL_TRIANGLE, -1 , "ju2_ui/RACE/BUTTON_DRIVER_TACTICS.png" },
	// PPSSPP Classic fork: pedal bounds are square - the PNG art is
	// 512x512 (same lesson as the MCLA pedals, owner report run #15).
	{ "JU2 brake pedal", "BRAKE", JU2Shape::Pedal, false, JU2Glyph::None, JU2Role::Keys, 0.812f, 0.76f, 92.0f, 92.0f, CTRL_SQUARE, -1 , "ju2_ui/RACE/BUTTON_REVERSE_BRAKE.png" },
	{ "JU2 throttle pedal", "GAS", JU2Shape::Pedal, true, JU2Glyph::None, JU2Role::Keys, 0.905f, 0.73f, 100.0f, 100.0f, CTRL_CROSS, -1 , "ju2_ui/RACE/BUTTON_THROTTLE.png" },
};

const JU2ButtonDef g_menuButtons[] = {
	// Stock PPSSPP shape/size/position (InitPadLayout landscape),
	// v3 skin. HOME hidden by default exactly like stock.
	{ "JU2 menu dpad up", "^", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.090f, 0.60f, 56.0f, 56.0f, CTRL_UP, -1, "ju2_ui/MAIN_MENU/DPAD_UP.png" },
	{ "JU2 menu dpad left", "<", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.042f, 0.73f, 56.0f, 56.0f, CTRL_LEFT, -1, "ju2_ui/MAIN_MENU/DPAD_LEFT.png" },
	{ "JU2 menu dpad right", ">", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.138f, 0.73f, 56.0f, 56.0f, CTRL_RIGHT, -1, "ju2_ui/MAIN_MENU/DPAD_RIGHT.png" },
	{ "JU2 menu dpad down", "v", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.090f, 0.86f, 56.0f, 56.0f, CTRL_DOWN, -1, "ju2_ui/MAIN_MENU/DPAD_DOWN.png" },
	{ "JU2 menu analog stick", "", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Stick, 0.090f, 0.90f, 140.0f, 140.0f, -1, -1, "ju2_ui/MAIN_MENU/STICK_BASE.png", "ju2_ui/MAIN_MENU/STICK_NUB.png" },
	{ "JU2 menu l", "L", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::Keys, 0.060f, 0.30f, 96.0f, 46.0f, CTRL_LTRIGGER, -1, "ju2_ui/MAIN_MENU/BUTTON_L.png" },
	{ "JU2 menu r", "R", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::Keys, 0.940f, 0.30f, 96.0f, 46.0f, CTRL_RTRIGGER, -1, "ju2_ui/MAIN_MENU/BUTTON_R.png" },
	{ "JU2 menu triangle", "TRI", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Keys, 0.888f, 0.52f, 68.0f, 68.0f, CTRL_TRIANGLE, -1, "ju2_ui/MAIN_MENU/BUTTON_TRIANGLE.png" },
	{ "JU2 menu square", "", JU2Shape::Circle, false, JU2Glyph::SquareOutline, JU2Role::Keys, 0.838f, 0.65f, 68.0f, 68.0f, CTRL_SQUARE, -1, "ju2_ui/MAIN_MENU/BUTTON_SQUARE.png" },
	{ "JU2 menu circle", "", JU2Shape::Circle, false, JU2Glyph::CircleRing, JU2Role::Keys, 0.938f, 0.65f, 68.0f, 68.0f, CTRL_CIRCLE, -1, "ju2_ui/MAIN_MENU/BUTTON_O.png" },
	{ "JU2 menu cross", "X", JU2Shape::Circle, true, JU2Glyph::None, JU2Role::Keys, 0.888f, 0.78f, 68.0f, 68.0f, CTRL_CROSS, -1, "ju2_ui/MAIN_MENU/BUTTON_X.png" },
	{ "JU2 menu fast forward", ">>", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::FastForward, 0.380f, 0.90f, 76.0f, 40.0f, -1, -1, "ju2_ui/MAIN_MENU/BUTTON_FAST_FORWARD.png" },
	{ "JU2 menu select", "SELECT", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::Keys, 0.440f, 0.90f, 76.0f, 40.0f, CTRL_SELECT, -1, "ju2_ui/MAIN_MENU/BUTTON_SELECT.png" },
	{ "JU2 menu start", "START", JU2Shape::RoundRect, true, JU2Glyph::None, JU2Role::Keys, 0.560f, 0.90f, 76.0f, 40.0f, CTRL_START, -1, "ju2_ui/MAIN_MENU/BUTTON_START.png" },
	{ "JU2 menu home", "HOME", JU2Shape::RoundRect, false, JU2Glyph::None, JU2Role::Keys, 0.500f, 0.80f, 76.0f, 40.0f, CTRL_HOME, -1, "ju2_ui/MAIN_MENU/BUTTON_HOME.png", "", true },
	{ "JU2 menu settings", "MENU", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::Gear, 0.500f, 0.085f, 51.0f, 51.0f, -1, -1, "ju2_ui/MAIN_MENU/BUTTON_SETTINGS.png" },
	{ "JU2 menu layout switch", "UI", JU2Shape::Circle, false, JU2Glyph::None, JU2Role::LayoutToggle, 0.578f, 0.085f, 50.0f, 50.0f, -1, -1, "dual_ui/BUTTON_UI.png" },
};

}  // namespace

void JU2DefaultCenter(JU2LayoutGroup group, const JU2ButtonDef &def,
		float xres, float yres, float &cx, float &cy) {
	cx = def.x;
	cy = def.y;
	if (xres <= 0.0f || yres <= 0.0f || (group != JU2LayoutGroup::Menu && def.role != JU2Role::Gear && def.role != JU2Role::LayoutToggle && def.role != JU2Role::FastForward && std::strcmp(def.key, "JU2 start"))) {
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
	if (!std::strcmp(def.key, "JU2 menu dpad up")) { px = dpadX; py = dpadY - 50.0f; }
	else if (!std::strcmp(def.key, "JU2 menu dpad down")) { px = dpadX; py = dpadY + 50.0f; }
	else if (!std::strcmp(def.key, "JU2 menu dpad left")) { px = dpadX - 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "JU2 menu dpad right")) { px = dpadX + 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "JU2 menu triangle")) { px = actionX; py = actionY - 60.0f; }
	else if (!std::strcmp(def.key, "JU2 menu cross")) { px = actionX; py = actionY + 60.0f; }
	else if (!std::strcmp(def.key, "JU2 menu square")) { px = actionX - 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "JU2 menu circle")) { px = actionX + 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "JU2 menu select")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JU2 menu start") || !std::strcmp(def.key, "JU2 start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JU2 menu settings") || !std::strcmp(def.key, "JU2 settings")) { px = xres * 0.5f; py = 36.0f; }
	else if (!std::strcmp(def.key, "JU2 menu analog stick")) { px = 125.0f; py = yres - 80.0f; }
	else if (!std::strcmp(def.key, "JU2 menu l")) { px = 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "JU2 menu r")) { px = xres - 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "JU2 menu fast forward") || !std::strcmp(def.key, "JU2 fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "JU2 menu home")) { px = xres * 0.5f; py = yres - 110.0f; }
	else if (!std::strcmp(def.key, "JU2 menu layout switch") || !std::strcmp(def.key, "JU2 layout switch")) { px = xres * 0.5f + 64.0f; py = 36.0f; }
	if (px >= 0.0f && py >= 0.0f) {
		cx = px / xres;
		cy = py / yres;
	}
}

const JU2ButtonDef *GetJU2ButtonDefs(JU2LayoutGroup group, int &count) {
	if (group == JU2LayoutGroup::Race) {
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
// to a small INI file, ju2_layout.ini, in the SYSTEM directory (next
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

struct JU2Store {
	bool loaded = false;
	std::map<std::string, JU2LayoutOverride> race;
	std::map<std::string, JU2LayoutOverride> menu;
	bool editorSnap = false;
	bool menuStockV3 = false;
	int editorGridSize = 32;
};

JU2Store g_ju2Store;

std::map<std::string, JU2LayoutOverride> &JU2StoreMap(JU2LayoutGroup group) {
	return group == JU2LayoutGroup::Race ? g_ju2Store.race : g_ju2Store.menu;
}

Path JU2StorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "ju2_layout.ini";
}

std::string JU2IniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void JU2EnsureStoreLoaded() {
	if (g_ju2Store.loaded) {
		return;
	}
	g_ju2Store.loaded = true;

	IniFile ini;
	if (!ini.Load(JU2StorePath())) {
		return;  // No file yet: all defaults.
	}
	int menuStockV3 = 0;
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_ju2Store.editorSnap);
		editor->Get("GridSize", &g_ju2Store.editorGridSize);
		editor->Get("MenuStockV3", &menuStockV3);
	}
	// One-time migration (2026-12-25): MENU defaults became the stock
	// PPSSPP positions. Overrides saved under the old defaults would
	// hide them forever, so drop stored MENU overrides once; RACE
	// overrides are untouched. New MENU edits after this are kept.
	const bool migrateMenu = menuStockV3 < 1;
	g_ju2Store.menuStockV3 = true;
	for (int g = 0; g < 2; g++) {
		const JU2LayoutGroup group = g == 0 ? JU2LayoutGroup::Race : JU2LayoutGroup::Menu;
		if (migrateMenu && group == JU2LayoutGroup::Menu) {
			continue;
		}
		const Section *section = ini.GetSection(group == JU2LayoutGroup::Race ? "RACE" : "MENU");
		if (!section) {
			continue;
		}
		int count = 0;
		const JU2ButtonDef *defs = GetJU2ButtonDefs(group, count);
		for (int i = 0; i < count; i++) {
			const std::string base = JU2IniKey(defs[i].key);
			JU2LayoutOverride ov;
			ov.x = defs[i].x;
			ov.y = defs[i].y;
			bool any = false;
			any = section->Get(base + ".x", &ov.x) || any;
			any = section->Get(base + ".y", &ov.y) || any;
			any = section->Get(base + ".scale", &ov.scale) || any;
			any = section->Get(base + ".hidden", &ov.hidden) || any;
			if (any) {
				JU2StoreMap(group)[defs[i].key] = ov;
			}
		}
	}
	if (migrateMenu) {
		JU2SaveLayoutStore();
	}
}

}  // namespace

bool JU2GetOverride(JU2LayoutGroup group, const char *key, JU2LayoutOverride &out) {
	JU2EnsureStoreLoaded();
	const auto &map = JU2StoreMap(group);
	auto it = map.find(key);
	if (it == map.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void JU2SetOverride(JU2LayoutGroup group, const char *key, const JU2LayoutOverride &ov) {
	JU2EnsureStoreLoaded();
	JU2StoreMap(group)[key] = ov;
}

void JU2ClearGroupOverrides(JU2LayoutGroup group) {
	JU2EnsureStoreLoaded();
	JU2StoreMap(group).clear();
}

void JU2SaveLayoutStore() {
	JU2EnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_ju2Store.editorSnap);
	editor->Set("GridSize", g_ju2Store.editorGridSize);
	editor->Set("MenuStockV3", 1);
	for (int g = 0; g < 2; g++) {
		const JU2LayoutGroup group = g == 0 ? JU2LayoutGroup::Race : JU2LayoutGroup::Menu;
		const auto &map = JU2StoreMap(group);
		if (map.empty()) {
			continue;
		}
		Section *section = ini.GetOrCreateSection(group == JU2LayoutGroup::Race ? "RACE" : "MENU");
		for (const auto &entry : map) {
			const std::string base = JU2IniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(JU2StorePath())) {
		WARN_LOG(Log::System, "JU2Overlay: failed to save ju2_layout.ini");
	}
}

bool JU2GetEditorSnap() {
	JU2EnsureStoreLoaded();
	return g_ju2Store.editorSnap;
}

int JU2GetEditorGridSize() {
	JU2EnsureStoreLoaded();
	return g_ju2Store.editorGridSize;
}

void JU2SetEditorPrefs(bool snap, int gridSize) {
	JU2EnsureStoreLoaded();
	g_ju2Store.editorSnap = snap;
	g_ju2Store.editorGridSize = gridSize;
}

// Root view of the custom overlay. Holds the RACE and MAIN_MENU button
// sets as two child AnchorLayouts, exactly one of them visible at a
// time. The small "UI" button (present in both sets) flips between
// them; the flip is deferred to Update() so it never happens
// re-entrantly inside touch dispatch. START only sends CTRL_START.
class JU2OverlayView : public UI::AnchorLayout {
public:
	JU2OverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~JU2OverlayView();

	void Update() override;

	void RequestLayoutToggle() { pendingToggle_ = true; }

private:
	JU2Button *AddButton(UI::AnchorLayout *group, JU2LayoutGroup layoutGroup, const JU2ButtonDef &def);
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

JU2OverlayView::JU2OverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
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

	for (const JU2ButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, JU2LayoutGroup::Race, def);
	}
	for (const JU2ButtonDef &def : g_menuButtons) {
		AddButton(menuGroup_, JU2LayoutGroup::Menu, def);
	}
}

JU2OverlayView::~JU2OverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

JU2Button *JU2OverlayView::AddButton(UI::AnchorLayout *group, JU2LayoutGroup layoutGroup, const JU2ButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	JU2LayoutOverride ov;
	const bool hasOverride = JU2GetOverride(layoutGroup, def.key, ov);
	if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
		return nullptr;
	}
	float defaultCx = def.x, defaultCy = def.y;
	JU2DefaultCenter(layoutGroup, def, xres_, yres_, defaultCx, defaultCy);
	// PPSSPP Classic fork: gear/UI defaults are unified across RACE and
	// MENU (centre / centre+64dp, y=36) so switching layouts never
	// shows the UI button doubled or overlapping the gear. A stored
	// override still sitting at the old fraction default snaps to the
	// unified spot; a deliberately moved button keeps its place.
	const bool snapToDefault = hasOverride && (def.role == JU2Role::FastForward || !std::strcmp(def.key, "JU2 start") || !std::strcmp(def.key, "JU2 menu start") || ((def.role == JU2Role::Gear || def.role == JU2Role::LayoutToggle) && std::abs(ov.x - def.x) < 0.03f && std::abs(ov.y - def.y) < 0.03f));
	const float cx = (hasOverride && !snapToDefault) ? ov.x : defaultCx;
	const float cy = (hasOverride && !snapToDefault) ? ov.y : defaultCy;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(cx * xres_, cy * yres_, NONE, NONE, Centering::Both);
	auto *button = CreateJU2Button(def, controlMapper_, params);
	if (hasOverride && !snapToDefault) {
		button->SetSizeScale(ov.scale);
	}

	switch (def.role) {
	case JU2Role::Gear:
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
		break;
	case JU2Role::SteerLeft:
		button->SetEdgeCallback([this](bool down) {
			steerLeftDown_ = down;
			UpdateSteering();
		});
		break;
	case JU2Role::SteerRight:
		button->SetEdgeCallback([this](bool down) {
			steerRightDown_ = down;
			UpdateSteering();
		});
		break;
	case JU2Role::StartToggle:
	case JU2Role::LayoutToggle:
		button->SetEdgeCallback([this](bool down) {
			if (down) {
				RequestLayoutToggle();
			}
		});
		break;
	case JU2Role::FastForward:
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
		break;
	case JU2Role::Stick:
	case JU2Role::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void JU2OverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

	if (pendingToggle_) {
		pendingToggle_ = false;
		DoLayoutToggle();
	}
}

void JU2OverlayView::UpdateSteering() {
	const float x = (steerRightDown_ ? 1.0f : 0.0f) - (steerLeftDown_ ? 1.0f : 0.0f);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, x, 0.0f);
}

void JU2OverlayView::ReleaseGroup(UI::AnchorLayout *group) {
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

void JU2OverlayView::DoLayoutToggle() {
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

bool IsJuiced2Game() {
#if defined(__arm__) && !defined(__aarch64__)
	// PPSSPP Classic fork: the custom overlay is NOT offered on
	// 32-bit ARM builds (owner decision, same rule as the L.A.
	// Remix overlay) - the stock controls stay there. 64-bit builds
	// (and all other architectures) are unaffected.
	return false;
#endif
	// PPSSPP Classic fork: USA release only - the button mapping and
	// artwork were made for ULUS10312.
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "ULUS10312";
}

void PreloadJU2OverlayTextures(Draw::DrawContext *draw) {
	for (const JU2ButtonDef &def : g_raceButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
	for (const JU2ButtonDef &def : g_menuButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
}

UI::ViewGroup *CreateJU2Overlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "JU2Overlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new JU2OverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
