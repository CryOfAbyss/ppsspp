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
// SEGA Rally Revo (PSP, USA / ULUS10311) is running. For
// every other game, EmuScreen keeps using the stock CreatePadLayout
// root view and none of this code runs. Stock GamepadEmu.* is not
// modified. The implementation mirrors the MC L.A. Remix overlay
// (UI/MCLAOverlay.cpp) - see that file for the shared design notes.
//
// The button artwork comes from the approved art package
// (sr_ui pack, owner preview v6 2026-12-28), shipped inside the APK (see the
// unpackSrUiAssets Gradle task) and rendered through ManagedTexture,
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
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Common/System/OSD.h"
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
#include "UI/GTAOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat ice-blue accent (no glow).
static const uint32_t GTA_FILL = 0xB818161A;
static const uint32_t GTA_FILL_DOWN = 0xD818161A;
static const uint32_t GTA_EDGE = 0xFFF5F5F8;
static const uint32_t GTA_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t GTA_ACCENT = 0xFF7DD3FC;
static const uint32_t GTA_ACCENT_DOWN = 0xFFBAE6FD;
static const uint32_t GTA_TEXT = 0xFFF5F5F8;
static const uint32_t GTA_TEXT_ACCENT = 0xFF7DD3FC;
static const float GTA_BORDER_WIDTH = 3.0f;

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
// GTA_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + GTA_BORDER_WIDTH, b.y + GTA_BORDER_WIDTH,
		b.w - 2.0f * GTA_BORDER_WIDTH, b.h - 2.0f * GTA_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - GTA_BORDER_WIDTH), fillColor);
}

GTAButton::GTAButton(std::string_view key, const char *label, GTAShape shape, bool accent, GTAGlyph glyph,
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

GTAButton::~GTAButton() = default;


void GTAButton::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void GTAButton::ProcessStickTouch(float x, float y, bool down) {
	const bool camera = def_ && std::strstr(def_->key, "camera");
	if (!down) {
		if (camera && controlMapper_) controlMapper_->PSPKey(DEVICE_ID_TOUCH, CTRL_LTRIGGER, KeyInputFlags::UP);
		ResetStick();
		return;
	}
	if (camera && controlMapper_) controlMapper_->PSPKey(DEVICE_ID_TOUCH, CTRL_LTRIGGER, KeyInputFlags::DOWN);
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

bool GTAButton::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: (UI) button hidden via Touch Control
	// Visibility - invisible AND untouchable in game; the layout
	// editor (editMode_) still shows and moves it.
	if (!editMode_ && def_ && def_->role == GTARole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return false;
	}
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (def_ && def_->role == GTARole::Stick) {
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
		// PPSSPP Classic fork: SEGA Rally Revo has no combo buttons - every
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
			const bool toggleButton = def_ && (def_->role == GTARole::LayoutToggle || def_->role == GTARole::StartToggle);
			if (!toggleButton || !down || (input.flags & TouchInputFlags::DOWN) != 0) {
				edgeCallback_(down);
			}
		}
	}
	return retval;
}

void GTAButton::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: nothing per-frame to do - no combo state
	// machine in this game (see Touch).
}

void GTAButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void GTAButton::Draw(UIContext &dc) {
	if (!editMode_ && def_ && def_->role == GTARole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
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
	// inside the APK (see the unpackSrUiAssets Gradle task) and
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
			if (def_ && def_->role == GTARole::Stick && !tex2Path_.empty()) {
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
	const uint32_t fill = colorAlpha(down ? GTA_FILL_DOWN : GTA_FILL, opacity);
	const uint32_t border = colorAlpha(accent_
		? (down ? GTA_ACCENT_DOWN : GTA_ACCENT)
		: (down ? GTA_EDGE_DOWN : GTA_EDGE), opacity);
	const uint32_t textColor = colorAlpha(accent_ ? GTA_TEXT_ACCENT : GTA_TEXT, opacity);

	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();

	switch (shape_) {
	case GTAShape::Circle: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - GTA_BORDER_WIDTH, fill);
		break;
	}
	case GTAShape::RoundRect:
		DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
		break;
	case GTAShape::Pedal:
		DrawBorderedRoundedRect(dc, bounds_, 18.0f, fill, border);
		break;
	}

	switch (glyph_) {
	case GTAGlyph::SquareOutline: {
		const float s = std::min(bounds_.w, bounds_.h) * 0.40f;
		const float th = 2.5f;
		const UI::Drawable bar(textColor);
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy + s * 0.5f - th, s, th));
		dc.FillRect(bar, Bounds(cx - s * 0.5f, cy - s * 0.5f, th, s));
		dc.FillRect(bar, Bounds(cx + s * 0.5f - th, cy - s * 0.5f, th, s));
		break;
	}
	case GTAGlyph::CircleRing: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.20f;
		DrawRing(dc, cx, cy, r, textColor, fill);
		break;
	}
	case GTAGlyph::None:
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

GTAButton *CreateGTAButton(const GTAButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new GTAButton(def.key, def.label, def.shape, def.accent, def.glyph,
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
const GTAButtonDef g_raceButtons[] = {
	// GTA SA PSP (PS2RC SLES-52541) Layout 2 khusus, preview owner
	// 2026-12-28: original art, L2 over L1, R2 over R1, tight pentagon
	// D-Pad, left stick move, right stick camera (L+left stick vector),
	// face buttons, >>/SELECT/START pills, gear top centre.
	// Mapping (UNPROVEN on device): L1=L, R1=R, L2=L+SELECT, R2=R+SELECT.
	{ "GTA L2", "L2", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.107f, 0.132f, 110.0f, 40.0f, CTRL_LTRIGGER, CTRL_SELECT, "gta_ui/BUTTON_L2.png" },
	{ "GTA L1", "L1", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.107f, 0.231f, 110.0f, 40.0f, CTRL_LTRIGGER, -1, "gta_ui/BUTTON_L1.png" },
	{ "GTA R2", "R2", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.893f, 0.132f, 110.0f, 40.0f, CTRL_RTRIGGER, CTRL_SELECT, "gta_ui/BUTTON_R2.png" },
	{ "GTA R1", "R1", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.893f, 0.231f, 110.0f, 40.0f, CTRL_RTRIGGER, -1, "gta_ui/BUTTON_R1.png" },
	{ "GTA settings", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Gear, 0.500f, 0.085f, 62.6f, 62.6f, -1, -1, "orig_ui/BUTTON_SETTINGS.png" },
	{ "GTA dpad up", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.115f, 0.400f, 78.2f, 78.2f, CTRL_UP, -1, "gta_ui/DPAD_UP.png" },
	{ "GTA dpad down", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.115f, 0.625f, 78.2f, 78.2f, CTRL_DOWN, -1, "gta_ui/DPAD_DOWN.png" },
	{ "GTA dpad left", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.065f, 0.512f, 78.2f, 78.2f, CTRL_LEFT, -1, "gta_ui/DPAD_LEFT.png" },
	{ "GTA dpad right", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.165f, 0.512f, 78.2f, 78.2f, CTRL_RIGHT, -1, "gta_ui/DPAD_RIGHT.png" },
	{ "GTA analog stick", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Stick, 0.146f, 0.805f, 120.0f, 120.0f, -1, -1, "orig_ui/STICK_BASE.png", "orig_ui/STICK_NUB.png" },
	{ "GTA camera stick", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Stick, 0.855f, 0.805f, 120.0f, 120.0f, -1, -1, "orig_ui/STICK_BASE.png", "orig_ui/STICK_NUB.png" },
	{ "GTA triangle", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.930f, 0.500f, 62.5f, 62.5f, CTRL_TRIANGLE, -1, "orig_ui/BUTTON_TRIANGLE.png" },
	{ "GTA circle", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.967f, 0.605f, 62.5f, 62.5f, CTRL_CIRCLE, -1, "orig_ui/BUTTON_O.png" },
	{ "GTA cross", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.930f, 0.710f, 62.5f, 62.5f, CTRL_CROSS, -1, "orig_ui/BUTTON_X.png" },
	{ "GTA square", "", GTAShape::Circle, false, GTAGlyph::None, GTARole::Keys, 0.893f, 0.605f, 62.5f, 62.5f, CTRL_SQUARE, -1, "orig_ui/BUTTON_SQUARE.png" },
	{ "GTA fast forward", ">>", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::FastForward, 0.415f, 0.904f, 87.4f, 46.0f, -1, -1, "orig_ui/BUTTON_FAST_FORWARD.png" },
	{ "GTA select", "SELECT", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.500f, 0.904f, 87.4f, 46.0f, CTRL_SELECT, -1, "orig_ui/BUTTON_SELECT.png" },
	{ "GTA start", "START", GTAShape::RoundRect, false, GTAGlyph::None, GTARole::Keys, 0.585f, 0.904f, 87.4f, 46.0f, CTRL_START, -1, "orig_ui/BUTTON_START.png" },
};


}  // namespace

void GTADefaultCenter(GTALayoutGroup group, const GTAButtonDef &def,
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
	const bool bottomRow = !std::strcmp(def.key, "GTA fast forward") ||
		!std::strcmp(def.key, "GTA start");
	if (xres <= 0.0f || yres <= 0.0f || (group != GTALayoutGroup::Menu && def.role != GTARole::Gear && def.role != GTARole::LayoutToggle && !bottomRow)) {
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
	if (!std::strcmp(def.key, "GTA fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA change view")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu dpad up")) { px = dpadX; py = dpadY - 50.0f; }
	else if (!std::strcmp(def.key, "GTA menu dpad down")) { px = dpadX; py = dpadY + 50.0f; }
	else if (!std::strcmp(def.key, "GTA menu dpad left")) { px = dpadX - 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "GTA menu dpad right")) { px = dpadX + 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "GTA menu triangle")) { px = actionX; py = actionY - 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu cross")) { px = actionX; py = actionY + 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu square")) { px = actionX - 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "GTA menu circle")) { px = actionX + 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "GTA menu select")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu start") || !std::strcmp(def.key, "GTA start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu settings") || !std::strcmp(def.key, "GTA settings")) { px = xres * 0.5f; py = 36.0f; }
	else if (!std::strcmp(def.key, "GTA menu analog stick")) { px = 125.0f; py = yres - 80.0f; }
	else if (!std::strcmp(def.key, "GTA menu l")) { px = 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "GTA menu r")) { px = xres - 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "GTA menu fast forward") || !std::strcmp(def.key, "GTA fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "GTA menu home")) { px = xres * 0.5f; py = yres - 110.0f; }
	else if (!std::strcmp(def.key, "GTA menu layout switch") || !std::strcmp(def.key, "GTA layout switch")) { px = xres * 0.5f + 64.0f; py = 36.0f; }
	if (px >= 0.0f && py >= 0.0f) {
		cx = px / xres;
		cy = py / yres;
	}
}

const GTAButtonDef *GetGTAButtonDefs(GTALayoutGroup group, int &count) {
	// PPSSPP Classic fork: Layout 2 racing is RACE only (owner order
	// 2026-12-27, like GoW) - the MENU group is deleted, so there
	// are no menu defs to edit or show. Layout 1 is the stock pad
	// for navigating game menus.
	if (group != GTALayoutGroup::Race) {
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
// to a small INI file, gta_layout.ini, in the SYSTEM directory (next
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

struct GTAStore {
	bool loaded = false;
	std::map<std::string, GTALayoutOverride> race;
	std::map<std::string, GTALayoutOverride> menu;
	bool editorSnap = false;
	bool menuStockV3 = false;
	bool bottomRowV2 = false;
	bool origSizeV1 = false;
	bool startFFLayout1V1 = false;
	int editorGridSize = 32;
};

GTAStore g_gtaStore;

std::map<std::string, GTALayoutOverride> &GTAStoreMap(GTALayoutGroup group) {
	return group == GTALayoutGroup::Race ? g_gtaStore.race : g_gtaStore.menu;
}

Path GTAStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "gta_layout.ini";
}

std::string GTAIniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void GTAEnsureStoreLoaded() {
	if (g_gtaStore.loaded) {
		return;
	}
	g_gtaStore.loaded = true;

	IniFile ini;
	if (!ini.Load(GTAStorePath())) {
		return;  // No file yet: all defaults.
	}
	int menuStockV3 = 0;
	int bottomRowV2 = 0;
	int origSizeV1 = 0;
	int startFFLayout1V1 = 0;
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_gtaStore.editorSnap);
		editor->Get("GridSize", &g_gtaStore.editorGridSize);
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
	g_gtaStore.menuStockV3 = true;
	for (int g = 0; g < 2; g++) {
		const GTALayoutGroup group = g == 0 ? GTALayoutGroup::Race : GTALayoutGroup::Menu;
		if (migrateMenu && group == GTALayoutGroup::Menu) {
			continue;
		}
		const Section *section = ini.GetSection(group == GTALayoutGroup::Race ? "RACE" : "MENU");
		if (!section) {
			continue;
		}
		int count = 0;
		const GTAButtonDef *defs = GetGTAButtonDefs(group, count);
		for (int i = 0; i < count; i++) {
			const std::string base = GTAIniKey(defs[i].key);
			GTALayoutOverride ov;
			ov.x = defs[i].x;
			ov.y = defs[i].y;
			bool any = false;
			any = section->Get(base + ".x", &ov.x) || any;
			any = section->Get(base + ".y", &ov.y) || any;
			any = section->Get(base + ".scale", &ov.scale) || any;
			any = section->Get(base + ".hidden", &ov.hidden) || any;
			if (any) {
				GTAStoreMap(group)[defs[i].key] = ov;
			}
		}
	}
	// One-time migration (2026-12-27): the bottom row became one
	// aligned row (fast-forward / VIEW / START, see
	// GTADefaultCenter) and the gear levelled with the "UI" switch.
	// Overrides saved under the old RACE/MENU model for just those
	// buttons would keep VIEW under fast-forward and the gear
	// shifted forever, so drop only their stored overrides once;
	// every other saved RACE position is kept exactly. The deleted
	// MENU group's section is dropped from the file at the same
	// save. Editor moves made after this migration are kept
	// (BottomRowV2 flag).
	const bool migrateBottomRow = bottomRowV2 < 1;
	g_gtaStore.bottomRowV2 = true;
	if (migrateBottomRow) {
		static const char *const kMigratedKeys[] = {
			"GTA settings", "GTA fast forward", "GTA start", "GTA change view",
		};
		for (const char *key : kMigratedKeys) {
			g_gtaStore.race.erase(key);
			g_gtaStore.menu.erase(key);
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
	g_gtaStore.origSizeV1 = true;
	if (migrateOrigSize) {
		for (auto &entry : g_gtaStore.race) {
			entry.second.scale = 1.0f;
		}
		for (auto &entry : g_gtaStore.menu) {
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
	g_gtaStore.startFFLayout1V1 = true;
	if (migrateStartFF) {
		for (auto &entry : g_gtaStore.race) {
			if (entry.first == "GTA fast forward" || entry.first == "GTA start") {
				entry.second.scale = 1.0f;
			}
		}
	}
	if (migrateMenu || migrateBottomRow || migrateOrigSize || menuSectionPresent) {
		GTASaveLayoutStore();
	}
}

}  // namespace

bool GTAGetOverride(GTALayoutGroup group, const char *key, GTALayoutOverride &out) {
	GTAEnsureStoreLoaded();
	const auto &map = GTAStoreMap(group);
	auto it = map.find(key);
	if (it == map.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void GTASetOverride(GTALayoutGroup group, const char *key, const GTALayoutOverride &ov) {
	GTAEnsureStoreLoaded();
	GTAStoreMap(group)[key] = ov;
}

void GTAClearGroupOverrides(GTALayoutGroup group) {
	GTAEnsureStoreLoaded();
	GTAStoreMap(group).clear();
}

void GTASaveLayoutStore() {
	GTAEnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_gtaStore.editorSnap);
	editor->Set("GridSize", g_gtaStore.editorGridSize);
	editor->Set("MenuStockV3", 1);
	editor->Set("BottomRowV2", 1);
	editor->Set("OrigSizeV1", 1);
	editor->Set("StartFFLayout1V1", 1);
	for (int g = 0; g < 2; g++) {
		const GTALayoutGroup group = g == 0 ? GTALayoutGroup::Race : GTALayoutGroup::Menu;
		const auto &map = GTAStoreMap(group);
		if (map.empty()) {
			continue;
		}
		Section *section = ini.GetOrCreateSection(group == GTALayoutGroup::Race ? "RACE" : "MENU");
		for (const auto &entry : map) {
			const std::string base = GTAIniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(GTAStorePath())) {
		WARN_LOG(Log::System, "GTAOverlay: failed to save gta_layout.ini");
	}
}

bool GTAGetEditorSnap() {
	GTAEnsureStoreLoaded();
	return g_gtaStore.editorSnap;
}

int GTAGetEditorGridSize() {
	GTAEnsureStoreLoaded();
	return g_gtaStore.editorGridSize;
}

void GTASetEditorPrefs(bool snap, int gridSize) {
	GTAEnsureStoreLoaded();
	g_gtaStore.editorSnap = snap;
	g_gtaStore.editorGridSize = gridSize;
}

// Root view of the custom overlay: the RACE button set only
// (MENU group deleted 2026-12-27, like GoW). The global "UI"
// switch flips Layout 1 (stock, for game menus) <-> Layout 2
// (this RACE set). START only sends CTRL_START.
class GTAOverlayView : public UI::AnchorLayout {
public:
	GTAOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~GTAOverlayView();

	void Update() override;


private:
	GTAButton *AddButton(UI::AnchorLayout *group, GTALayoutGroup layoutGroup, const GTAButtonDef &def);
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

GTAOverlayView::GTAOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), pause_(pause), controlMapper_(controlMapper), xres_(xres), yres_(yres) {
	// Mirror GamepadEmuView: no touch controls at all when the user has
	// them disabled in settings.
	if (!g_Config.bShowTouchControls) {
		return;
	}

	using namespace UI;

	raceGroup_ = Add(new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT)));
	// RACE only: visible from boot, no MENU group to flip to.

	for (const GTAButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, GTALayoutGroup::Race, def);
	}
}

GTAOverlayView::~GTAOverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

GTAButton *GTAOverlayView::AddButton(UI::AnchorLayout *group, GTALayoutGroup layoutGroup, const GTAButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	GTALayoutOverride ov;
	const bool hasOverride = GTAGetOverride(layoutGroup, def.key, ov);
	if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
		return nullptr;
	}
	float defaultCx = def.x, defaultCy = def.y;
	GTADefaultCenter(layoutGroup, def, xres_, yres_, defaultCx, defaultCy);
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
	auto *button = CreateGTAButton(def, controlMapper_, params);
	if (hasOverride) {
		button->SetSizeScale(ov.scale);
	}

	switch (def.role) {
	case GTARole::Gear:
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
		break;
	case GTARole::SteerLeft:
		button->SetEdgeCallback([this](bool down) {
			steerLeftDown_ = down;
			UpdateSteering();
		});
		break;
	case GTARole::SteerRight:
		button->SetEdgeCallback([this](bool down) {
			steerRightDown_ = down;
			UpdateSteering();
		});
		break;
	case GTARole::StartToggle:
	case GTARole::LayoutToggle:
		// Deleted with the MENU group; no def uses these roles.
		break;
	case GTARole::FastForward:
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
		break;
	case GTARole::Stick:
	case GTARole::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void GTAOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

}

void GTAOverlayView::UpdateSteering() {
	const float x = (steerRightDown_ ? 1.0f : 0.0f) - (steerLeftDown_ ? 1.0f : 0.0f);
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, x, 0.0f);
}

void GTAOverlayView::ReleaseGroup(UI::AnchorLayout *group) {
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


bool IsGTASAGame() {
	if (g_paramSFO.IsValid()) {
		const std::string id = g_paramSFO.GetValueString("DISC_ID");
		const std::string title = g_paramSFO.GetValueString("TITLE");
		if (id.find("SLES52541") != std::string::npos || id.find("SLES-52541") != std::string::npos
			|| title.find("San Andreas") != std::string::npos || title.find("SANANDREAS") != std::string::npos
			|| title.find("SAN ANDREAS") != std::string::npos) {
			return true;
		}
	}
	// Homebrew EBOOT.PBP (PS2RC conversion): no DISC_ID in PARAM.SFO,
	// so detect by game path + companion files in the game folder.
	const std::string origPath = PSP_CoreParameter().fileToStart;
	std::string path = origPath;
	for (char &ch : path) {
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
		if (ch == '\\') ch = '/';
	}
	if (path.find("ps2rc_sles52541") != std::string::npos
		|| path.find("/gtasa/") != std::string::npos
		|| path.find("gtasapsp") != std::string::npos
		|| path.find("sanandreas") != std::string::npos
		|| path.find("san andreas") != std::string::npos) {
		return true;
	}
	const size_t slash = path.rfind('/');
	if (slash != std::string::npos) {
		const Path dir(origPath.substr(0, slash));
		return File::Exists(dir / "ps2rc.cfg") && File::Exists(dir / "SLES_525.41");
	}
	return false;
}

void PreloadGTAOverlayTextures(Draw::DrawContext *draw) {
	for (const GTAButtonDef &def : g_raceButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
}

UI::ViewGroup *CreateGTAOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "GTAOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new GTAOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}

// --- GTA SA PS2 cheats (10 implemented, structure ready to extend to 89) ---
namespace {
enum GTAKey { GK_L1, GK_L2, GK_R1, GK_R2, GK_UP, GK_DOWN, GK_LEFT, GK_RIGHT, GK_TRI, GK_CIR, GK_CRO, GK_SQU };
struct GTACheatSeq { const char *name; bool oneShot; GTAKey seq[14]; int len; };
const GTACheatSeq g_gtaCheats[] = {
	{ "Senjata 1", true, { GK_R1,GK_R2,GK_L1,GK_R2,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP }, 12 },
	{ "Senjata 2", true, { GK_R1,GK_R2,GK_L1,GK_R2,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP,GK_LEFT,GK_DOWN,GK_DOWN,GK_LEFT }, 12 },
	{ "Senjata 3", true, { GK_R1,GK_R2,GK_L1,GK_R2,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP,GK_LEFT,GK_DOWN,GK_DOWN,GK_DOWN }, 12 },
	{ "Kebal", false, { GK_DOWN,GK_CRO,GK_RIGHT,GK_LEFT,GK_RIGHT,GK_R1,GK_RIGHT,GK_DOWN,GK_UP,GK_TRI }, 10 },
	{ "Uang + Nyawa + Armor", true, { GK_R1,GK_R2,GK_L1,GK_CRO,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP,GK_LEFT,GK_DOWN,GK_RIGHT,GK_UP }, 12 },
	{ "Wanted Level Naik", true, { GK_R1,GK_R1,GK_CIR,GK_R2,GK_LEFT,GK_RIGHT,GK_LEFT,GK_RIGHT,GK_LEFT,GK_RIGHT }, 10 },
	{ "Wanted Level Hilang", true, { GK_R1,GK_R1,GK_CIR,GK_R2,GK_UP,GK_DOWN,GK_UP,GK_DOWN,GK_UP,GK_DOWN }, 10 },
	{ "Jetpack", true, { GK_LEFT,GK_RIGHT,GK_L1,GK_L2,GK_R1,GK_R2,GK_UP,GK_DOWN,GK_LEFT,GK_RIGHT }, 10 },
	{ "Parasut", true, { GK_LEFT,GK_RIGHT,GK_L1,GK_L2,GK_R1,GK_R2,GK_R2,GK_UP,GK_DOWN,GK_RIGHT,GK_L1 }, 11 },
	{ "Polisi Tidak Mengejar", false, { GK_CIR,GK_RIGHT,GK_CIR,GK_RIGHT,GK_LEFT,GK_SQU,GK_TRI,GK_UP }, 8 },
};
int g_cheatIndex = -1; int g_cheatStep = 0; int g_cheatFrame = 0; bool g_cheatDown = false;
void SendGTAKey(ControlMapper *m, GTAKey k, bool down) {
	const auto f = down ? KeyInputFlags::DOWN : KeyInputFlags::UP;
	auto send = [&](int c){ m->PSPKey(DEVICE_ID_TOUCH, c, f); };
	switch (k) {
	case GK_L1: send(CTRL_LTRIGGER); break;
	case GK_R1: send(CTRL_RTRIGGER); break;
	case GK_L2: send(CTRL_LTRIGGER); send(CTRL_SELECT); break;
	case GK_R2: send(CTRL_RTRIGGER); send(CTRL_SELECT); break;
	case GK_UP: send(CTRL_UP); break;
	case GK_DOWN: send(CTRL_DOWN); break;
	case GK_LEFT: send(CTRL_LEFT); break;
	case GK_RIGHT: send(CTRL_RIGHT); break;
	case GK_TRI: send(CTRL_TRIANGLE); break;
	case GK_CIR: send(CTRL_CIRCLE); break;
	case GK_CRO: send(CTRL_CROSS); break;
	case GK_SQU: send(CTRL_SQUARE); break;
	}
}
}  // namespace
const GTACheatDef *GetGTACheatDefs(int &count) {
	static GTACheatDef defs[sizeof(g_gtaCheats)/sizeof(g_gtaCheats[0])];
	count = (int)(sizeof(g_gtaCheats)/sizeof(g_gtaCheats[0]));
	for (int i = 0; i < count; i++) defs[i] = { g_gtaCheats[i].name, g_gtaCheats[i].oneShot };
	return defs;
}
void QueueGTACheat(int index) { g_cheatIndex = index; g_cheatStep = 0; g_cheatFrame = 0; g_cheatDown = false; }
void TickGTACheat(ControlMapper *m) {
	if (g_cheatIndex < 0 || !m) return;
	if (++g_cheatFrame < 4) return;  // staged frame gap
	g_cheatFrame = 0;
	const auto &c = g_gtaCheats[g_cheatIndex];
	if (g_cheatStep >= c.len) {
		g_OSD.Show(OSDType::MESSAGE_SUCCESS, std::string("Cheat ") + c.name + " Aktif", 2.5f, "gtaCheat");
		g_cheatIndex = -1;
		return;
	}
	SendGTAKey(m, c.seq[g_cheatStep], !g_cheatDown);
	if (g_cheatDown) g_cheatStep++;
	g_cheatDown = !g_cheatDown;
}
