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
// (flat dark fill, white/ice-blue border, text label) - the PNG textures
// will be swapped in later without changing the layout or input logic.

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
#include "UI/MCLAOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill at ~70%
// alpha, near-white symbols/edges, flat ice-blue accent (no glow).
// Layout 2 race buttons all share the same silver edge (owner
// 2026-12-27: warna sama semua) - accent flags in g_raceButtons are
// all false so even the procedural fallback never shows a cyan ring.
static const uint32_t MCLA_FILL = 0xB818161A;
static const uint32_t MCLA_FILL_DOWN = 0xD818161A;
static const uint32_t MCLA_EDGE = 0xFFF5F5F8;
static const uint32_t MCLA_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t MCLA_ACCENT = 0xFF7DD3FC;
static const uint32_t MCLA_ACCENT_DOWN = 0xFFBAE6FD;
static const uint32_t MCLA_TEXT = 0xFFF5F5F8;
static const uint32_t MCLA_TEXT_ACCENT = 0xFF7DD3FC;
static const float MCLA_BORDER_WIDTH = 3.0f;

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

MCLAButton::MCLAButton(std::string_view key, const char *label, MCLAShape shape, bool accent, MCLAGlyph glyph,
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

namespace {

// PPSSPP Classic fork: shared-key refcount. Several buttons send the
// same PSP code (every L combo shares CTRL_LTRIGGER with the SHIFT
// button; BURNOUT shares CTRL_RTRIGGER with handbrake and CTRL_CROSS
// with the gas pedal; music shares D-Pad up/down with headlights /
// look back). Without refcounting, releasing one button sent the
// code UP even while another finger still held it - e.g. tapping
// hydraulics while holding SHIFT dropped L, and releasing BURNOUT
// would cut the gas pedal. First holder sends DOWN, last sends UP.
std::map<int, int> g_mclaKeyRefs;

void MCLAKeyDown(ControlMapper *controlMapper, int code) {
	if (g_mclaKeyRefs[code]++ == 0) {
		controlMapper->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::DOWN);
	}
}

void MCLAKeyUp(ControlMapper *controlMapper, int code) {
	auto it = g_mclaKeyRefs.find(code);
	if (it == g_mclaKeyRefs.end()) {
		return;
	}
	if (--it->second <= 0) {
		g_mclaKeyRefs.erase(it);
		controlMapper->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::UP);
	}
}

}  // namespace

MCLAButton::~MCLAButton() {
	// Never leave a code held (or a refcount leaked) if the overlay
	// is torn down mid-press / mid-combo (layout switch, exit).
	if (comboStage_ == 1 && keyCodes_.size() == 2) {
		MCLAKeyUp(controlMapper_, keyCodes_[1]);
	} else if (comboStage_ == 2 && keyCodes_.size() == 2) {
		MCLAKeyUp(controlMapper_, keyCodes_[0]);
		MCLAKeyUp(controlMapper_, keyCodes_[1]);
	} else if (pointerDownMask_ != 0 && keyCodes_.size() == 1) {
		MCLAKeyUp(controlMapper_, keyCodes_[0]);
	}
}


void MCLAButton::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void MCLAButton::ProcessStickTouch(float x, float y, bool down) {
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

bool MCLAButton::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: (UI) button hidden via Touch Control
	// Visibility - invisible AND untouchable in game; the layout
	// editor (editMode_) still shows and moves it.
	if (!editMode_ && def_ && def_->role == MCLARole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
		return false;
	}
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (def_ && def_->role == MCLARole::Stick) {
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
		if (down) {
			if (keyCodes_.size() == 2) {
				// Combo (e.g. D-Pad + L): the game checks for the
				// direction while the modifier is ALREADY held. The
				// v1 one-frame stagger still left << / >> track-skip
				// dead (owner report, run #17), so the chord is now
				// delivered wide by the state machine in Update:
				// modifier down here, main code a few frames later,
				// and the main code stays down for a minimum span
				// even if the tap itself is shorter than that.
				// A re-press while the previous chord is still in
				// its lead-in / minimum hold just cancels the
				// pending release; re-acquiring the modifier here
				// would leak a refcount and stick the key down.
				if (comboStage_ == 0) {
					MCLAKeyDown(controlMapper_, keyCodes_[1]);
					comboStage_ = 1;
					comboFrames_ = 0;
				}
				comboReleased_ = false;
			} else {
				for (int code : keyCodes_) {
					MCLAKeyDown(controlMapper_, code);
				}
			}
		} else {
			if (keyCodes_.size() == 2) {
				// The state machine in Update finishes the chord
				// (main UP, then modifier UP) once the minimum hold
				// has elapsed; nothing is released here.
				comboReleased_ = true;
			} else {
				for (int code : keyCodes_) {
					MCLAKeyUp(controlMapper_, code);
				}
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
			const bool toggleButton = def_ && (def_->role == MCLARole::LayoutToggle || def_->role == MCLARole::StartToggle);
			if (!toggleButton || !down || (input.flags & TouchInputFlags::DOWN) != 0) {
				edgeCallback_(down);
			}
		}
	}
	return retval;
}

void MCLAButton::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: combo delivery state machine. Lead-in:
	// hold the modifier alone for a few frames so the game clearly
	// sees it held; then press the main code and keep it down for a
	// minimum span (a quick tap must still register as a real press).
	// Hydraulics only (owner verdict run #117: everything else
	// paten, hydraulics dead): L is the game's function shift, and
	// the 3-UI-frame lead-in (~25 ms on a 120 Hz screen) let the
	// direction land before the shift had engaged, so the game
	// read it as plain LOOK left/right and the held chord never
	// became hydraulics. Music/camera/burnout register on the
	// chord edge and stay on the short timing untouched. For
	// hydraulics, hold L alone much longer first (like a human:
	// pin SHIFT, then tap the direction), then keep the direction
	// down for a longer minimum so even a quick tap spans several
	// game frames; while the finger stays, both stay held.
	const bool hydraulics = def_ && (!std::strcmp(def_->key, "MCLA hydraulics left") ||
		!std::strcmp(def_->key, "MCLA hydraulics right"));
	const int leadInFrames = hydraulics ? 14 : 3;
	const int minHoldFrames = hydraulics ? 20 : 5;
	if (comboStage_ == 1) {
		if (++comboFrames_ >= leadInFrames) {
			MCLAKeyDown(controlMapper_, keyCodes_[0]);
			comboStage_ = 2;
			comboFrames_ = 0;
		}
	} else if (comboStage_ == 2) {
		comboFrames_++;
		if (comboReleased_ && comboFrames_ >= minHoldFrames) {
			MCLAKeyUp(controlMapper_, keyCodes_[0]);
			MCLAKeyUp(controlMapper_, keyCodes_[1]);
			comboStage_ = 0;
			comboReleased_ = false;
		}
	}
}

void MCLAButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void MCLAButton::Draw(UIContext &dc) {
	if (!editMode_ && def_ && def_->role == MCLARole::LayoutToggle && !g_Config.touchLayoutSwitchKey.show) {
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
	// inside the APK (see the unpackMclaUiAssets Gradle task) and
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
			if (def_ && def_->role == MCLARole::Stick && !tex2Path_.empty()) {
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

MCLAButton *CreateMCLAButton(const MCLAButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new MCLAButton(def.key, def.label, def.shape, def.accent, def.glyph,
		def.w, def.h, def.keyCode1, def.keyCode2, def.tex, def.tex2, controlMapper, layoutParams);
	button->SetDef(&def);
	return button;
}

namespace {

// Positions/sizes: DESIGN.md section (e). Mapping: DESIGN.md section (d),
// taken from the game's own in-game Controls screen.
const MCLAButtonDef g_raceButtons[] = {
	{ "MCLA function shift", "SHIFT", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.055f, 0.15f, 78.2f, 78.2f, CTRL_LTRIGGER, -1 , "mcla_ui/RACE/BUTTON_FUNCTION_SHIFT.png" },
	{ "MCLA headlights", "LIGHT", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.155f, 0.15f, 78.2f, 78.2f, CTRL_UP, -1 , "mcla_ui/RACE/BUTTON_HEADLIGHTS.png" },
	{ "MCLA look left", "LOOK <", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.760f, 0.15f, 78.2f, 78.2f, CTRL_LEFT, -1 , "mcla_ui/RACE/BUTTON_LOOK_LEFT.png" },
	{ "MCLA look back", "LOOK v", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.852f, 0.15f, 78.2f, 78.2f, CTRL_DOWN, -1 , "mcla_ui/RACE/BUTTON_LOOK_BACK.png" },
	{ "MCLA look right", "LOOK >", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.944f, 0.15f, 78.2f, 78.2f, CTRL_RIGHT, -1 , "mcla_ui/RACE/BUTTON_LOOK_RIGHT.png" },
	{ "MCLA settings", "MENU", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Gear, 0.500f, 0.085f, 62.6f, 62.6f, -1, -1 , "mcla_ui/RACE/BUTTON_SETTINGS.png" },
	{ "MCLA steer left", "<", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::SteerLeft, 0.075f, 0.79f, 78.2f, 78.2f, -1, -1 , "mcla_ui/RACE/BUTTON_STEER_LEFT.png" },
	{ "MCLA steer right", ">", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::SteerRight, 0.185f, 0.79f, 78.2f, 78.2f, -1, -1 , "mcla_ui/RACE/BUTTON_STEER_RIGHT.png" },
	{ "MCLA hydraulics left", "HYD <", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.062f, 0.53f, 78.2f, 78.2f, CTRL_LEFT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_HYDRAULICS_LEFT.png" },
	{ "MCLA hydraulics right", "HYD >", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.168f, 0.53f, 78.2f, 78.2f, CTRL_RIGHT, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_HYDRAULICS_RIGHT.png" },
	// Music track per the game's Controls screen (owner screenshot
	// 2026-12-27): previous = D-Pad DOWN + L, next = D-Pad UP + L.
	// These were CTRL_LEFT / CTRL_RIGHT + L, which is hydraulics -
	// that is why track skip never worked. Hydraulics left/right
	// above are CTRL_LEFT / CTRL_RIGHT + L and were already right.
	{ "MCLA previous track", "<<", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.300f, 0.90f, 78.2f, 78.2f, CTRL_DOWN, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_PREVIOUS_MUSIC_TRACK.png" },
	{ "MCLA gps", "GPS", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.460f, 0.90f, 78.2f, 78.2f, CTRL_SELECT, -1 , "mcla_ui/RACE/BUTTON_GPS.png" },
	{ "MCLA fast forward", ">>", MCLAShape::RoundRect, false, MCLAGlyph::None, MCLARole::FastForward, 0.380f, 0.90f, 87.4f, 46.0f, -1, -1, "orig_ui/BUTTON_FAST_FORWARD.png" },
	{ "MCLA start", "START", MCLAShape::RoundRect, false, MCLAGlyph::None, MCLARole::Keys, 0.540f, 0.90f, 87.4f, 46.0f, CTRL_START, -1 , "orig_ui/BUTTON_START.png" },
	{ "MCLA change camera", "CAM", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.620f, 0.90f, 78.2f, 78.2f, CTRL_CIRCLE, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_CHANGE_CAMERA.png" },
	{ "MCLA next track", ">>", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.700f, 0.90f, 78.2f, 78.2f, CTRL_UP, CTRL_LTRIGGER , "mcla_ui/RACE/BUTTON_NEXT_MUSIC_TRACK.png" },
	{ "MCLA handbrake", "HBRAKE", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.688f, 0.66f, 78.2f, 78.2f, CTRL_RTRIGGER, -1 , "mcla_ui/RACE/BUTTON_HANDBRAKE.png" },
	// Burnout = R + X held together (owner, 2026-12-27): one combo
	// button, R (modifier) delivered first, then X (gas), held as
	// long as the finger stays - no need to pin handbrake + gas
	// with two fingers. Original size 78.2 like every Layout 2
	// button; spot 0.600/0.52 keeps >=85dp centre distance from
	// every neighbour even on narrow screens, editor can move it.
	{ "MCLA burnout", "BURNOUT", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.600f, 0.52f, 78.2f, 78.2f, CTRL_CROSS, CTRL_RTRIGGER , "mcla_ui/RACE/BUTTON_BURNOUT.png" },
	{ "MCLA nitro", "NOS", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.782f, 0.52f, 78.2f, 78.2f, CTRL_SQUARE, -1 , "mcla_ui/RACE/BUTTON_NOS.png" },
	{ "MCLA special ability", "ABILITY", MCLAShape::Circle, false, MCLAGlyph::None, MCLARole::Keys, 0.898f, 0.48f, 78.2f, 78.2f, CTRL_CIRCLE, -1 , "mcla_ui/RACE/BUTTON_SPECIAL_ABILITY.png" },
	// PPSSPP Classic fork: pedal bounds are square - the PNG art is
	// 512x512, and the old tall 60dp-wide bounds squished it thin
	// (owner report, run #15). Sizes in dp.
	{ "MCLA brake pedal", "BRAKE", MCLAShape::Pedal, false, MCLAGlyph::None, MCLARole::Keys, 0.812f, 0.76f, 78.2f, 78.2f, CTRL_TRIANGLE, -1 , "mcla_ui/RACE/BUTTON_REVERSE_BRAKE.png" },
	{ "MCLA gas pedal", "GAS", MCLAShape::Pedal, false, MCLAGlyph::None, MCLARole::Keys, 0.905f, 0.73f, 78.2f, 78.2f, CTRL_CROSS, -1 , "mcla_ui/RACE/BUTTON_GAS.png" },
};


}  // namespace

void MCLADefaultCenter(MCLALayoutGroup group, const MCLAButtonDef &def,
		float xres, float yres, float &cx, float &cy) {
	cx = def.x;
	cy = def.y;
	// PPSSPP Classic fork: the bottom row is one aligned row of
	// six - previous track, fast-forward, GPS (SELECT), START,
	// CAM, next track - centred on the screen at yres - 60, so
	// GPS can never sit under fast-forward and CAM never under
	// START again (they used to keep their old 0.368 / 0.632
	// fractions, exactly where the stock fast-forward / START
	// spots land). Slot spacing 84 against the original-size
	// widths 78.2/87.4/78.2/87.4/78.2/78.2 (round = stock face
	// button, pill = stock rect, both at the 1.15 default scale)
	// leaves a gap between every pair.
	const bool bottomRow = !std::strcmp(def.key, "MCLA previous track") ||
		!std::strcmp(def.key, "MCLA fast forward") ||
		!std::strcmp(def.key, "MCLA gps") ||
		!std::strcmp(def.key, "MCLA start") ||
		!std::strcmp(def.key, "MCLA change camera") ||
		!std::strcmp(def.key, "MCLA next track");
	if (xres <= 0.0f || yres <= 0.0f || (group != MCLALayoutGroup::Menu && def.role != MCLARole::Gear && def.role != MCLARole::LayoutToggle && !bottomRow)) {
		return;
	}
	// Stock PPSSPP default touch layout (InitPadLayout, landscape).
	const float dpadX = 125.0f;            // 2.5 * D_pad_Radius (50)
	const float dpadY = yres - 250.0f;     // D_pad_Radius + 200 for the analog stick below
	const float actionX = xres - 120.0f;   // 2 * baseActionButtonSpacing (60)
	const float actionY = yres - 120.0f;
	const float bottomSpacing = xres < 750.0f ? 92.0f : 115.0f;
	float px = -1.0f, py = -1.0f;
	const float bottomSlot = 84.0f;
	if (!std::strcmp(def.key, "MCLA previous track")) { px = xres * 0.5f - bottomSlot * 2.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA fast forward")) { px = xres * 0.5f - bottomSlot * 1.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA gps")) { px = xres * 0.5f - bottomSlot * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA start")) { px = xres * 0.5f + bottomSlot * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA change camera")) { px = xres * 0.5f + bottomSlot * 1.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA next track")) { px = xres * 0.5f + bottomSlot * 2.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu dpad up")) { px = dpadX; py = dpadY - 50.0f; }
	else if (!std::strcmp(def.key, "MCLA menu dpad down")) { px = dpadX; py = dpadY + 50.0f; }
	else if (!std::strcmp(def.key, "MCLA menu dpad left")) { px = dpadX - 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "MCLA menu dpad right")) { px = dpadX + 50.0f; py = dpadY; }
	else if (!std::strcmp(def.key, "MCLA menu triangle")) { px = actionX; py = actionY - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu cross")) { px = actionX; py = actionY + 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu square")) { px = actionX - 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "MCLA menu circle")) { px = actionX + 60.0f; py = actionY; }
	else if (!std::strcmp(def.key, "MCLA menu select")) { px = xres * 0.5f; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu start") || !std::strcmp(def.key, "MCLA start")) { px = xres * 0.5f + bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu settings") || !std::strcmp(def.key, "MCLA settings")) { px = xres * 0.5f; py = 36.0f; }
	else if (!std::strcmp(def.key, "MCLA menu analog stick")) { px = 125.0f; py = yres - 80.0f; }
	else if (!std::strcmp(def.key, "MCLA menu l")) { px = 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "MCLA menu r")) { px = xres - 60.0f; py = yres - 380.0f; }
	else if (!std::strcmp(def.key, "MCLA menu fast forward") || !std::strcmp(def.key, "MCLA fast forward")) { px = xres * 0.5f - bottomSpacing; py = yres - 60.0f; }
	else if (!std::strcmp(def.key, "MCLA menu home")) { px = xres * 0.5f; py = yres - 110.0f; }
	else if (!std::strcmp(def.key, "MCLA menu layout switch") || !std::strcmp(def.key, "MCLA layout switch")) { px = xres * 0.5f + 64.0f; py = 36.0f; }
	if (px >= 0.0f && py >= 0.0f) {
		cx = px / xres;
		cy = py / yres;
	}
}

const MCLAButtonDef *GetMCLAButtonDefs(MCLALayoutGroup group, int &count) {
	// PPSSPP Classic fork: Layout 2 racing is RACE only (owner order
	// 2026-12-27, like GoW) - the MENU group is deleted, so there
	// are no menu defs to edit or show. Layout 1 is the stock pad
	// for navigating game menus.
	if (group != MCLALayoutGroup::Race) {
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
// to a small INI file, mcla_layout.ini, in the SYSTEM directory (next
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

struct MCLAStore {
	bool loaded = false;
	std::map<std::string, MCLALayoutOverride> race;
	std::map<std::string, MCLALayoutOverride> menu;
	bool editorSnap = false;
	bool menuStockV3 = false;
	bool bottomRowV2 = false;
	bool origSizeV1 = false;
	bool startFFLayout1V1 = false;
	bool rapihLayout2V1 = false;
	int editorGridSize = 32;
};

MCLAStore g_mclaStore;

std::map<std::string, MCLALayoutOverride> &MCLAStoreMap(MCLALayoutGroup group) {
	return group == MCLALayoutGroup::Race ? g_mclaStore.race : g_mclaStore.menu;
}

Path MCLAStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "mcla_layout.ini";
}

std::string MCLAIniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void MCLAEnsureStoreLoaded() {
	if (g_mclaStore.loaded) {
		return;
	}
	g_mclaStore.loaded = true;

	IniFile ini;
	if (!ini.Load(MCLAStorePath())) {
		return;  // No file yet: all defaults.
	}
	int menuStockV3 = 0;
	int bottomRowV2 = 0;
	int origSizeV1 = 0;
	int startFFLayout1V1 = 0;
	int rapihLayout2V1 = 0;
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_mclaStore.editorSnap);
		editor->Get("GridSize", &g_mclaStore.editorGridSize);
		editor->Get("MenuStockV3", &menuStockV3);
		editor->Get("BottomRowV2", &bottomRowV2);
		editor->Get("OrigSizeV1", &origSizeV1);
		editor->Get("StartFFLayout1V1", &startFFLayout1V1);
		editor->Get("RapihLayout2V1", &rapihLayout2V1);
	}
	const bool menuSectionPresent = ini.GetSection("MENU") != nullptr;
	// One-time migration (2026-12-25): MENU defaults became the stock
	// PPSSPP positions. Overrides saved under the old defaults would
	// hide them forever, so drop stored MENU overrides once; RACE
	// overrides are untouched. New MENU edits after this are kept.
	const bool migrateMenu = menuStockV3 < 1;
	g_mclaStore.menuStockV3 = true;
	for (int g = 0; g < 2; g++) {
		const MCLALayoutGroup group = g == 0 ? MCLALayoutGroup::Race : MCLALayoutGroup::Menu;
		if (migrateMenu && group == MCLALayoutGroup::Menu) {
			continue;
		}
		const Section *section = ini.GetSection(group == MCLALayoutGroup::Race ? "RACE" : "MENU");
		if (!section) {
			continue;
		}
		int count = 0;
		const MCLAButtonDef *defs = GetMCLAButtonDefs(group, count);
		for (int i = 0; i < count; i++) {
			const std::string base = MCLAIniKey(defs[i].key);
			MCLALayoutOverride ov;
			ov.x = defs[i].x;
			ov.y = defs[i].y;
			bool any = false;
			any = section->Get(base + ".x", &ov.x) || any;
			any = section->Get(base + ".y", &ov.y) || any;
			any = section->Get(base + ".scale", &ov.scale) || any;
			any = section->Get(base + ".hidden", &ov.hidden) || any;
			if (any) {
				MCLAStoreMap(group)[defs[i].key] = ov;
			}
		}
	}
	// One-time migration (2026-12-27): the bottom row became one
	// aligned row (previous track / fast-forward / GPS / START /
	// CAM / next track, see MCLADefaultCenter) and the gear
	// levelled with the "UI" switch. Overrides saved under the
	// old RACE/MENU model for just those buttons would keep GPS
	// under fast-forward, CAM under START and the gear shifted
	// forever, so drop only their stored overrides once; every
	// other saved RACE position is kept exactly. The deleted MENU
	// group's section is dropped from the file at the same save.
	// Editor moves made after this migration are kept
	// (BottomRowV2 flag).
	const bool migrateBottomRow = bottomRowV2 < 1;
	g_mclaStore.bottomRowV2 = true;
	if (migrateBottomRow) {
		static const char *const kMigratedKeys[] = {
			"MCLA settings", "MCLA previous track", "MCLA fast forward",
			"MCLA gps", "MCLA start", "MCLA change camera", "MCLA next track",
		};
		for (const char *key : kMigratedKeys) {
			g_mclaStore.race.erase(key);
			g_mclaStore.menu.erase(key);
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
	g_mclaStore.origSizeV1 = true;
	if (migrateOrigSize) {
		for (auto &entry : g_mclaStore.race) {
			entry.second.scale = 1.0f;
		}
		for (auto &entry : g_mclaStore.menu) {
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
	g_mclaStore.startFFLayout1V1 = true;
	if (migrateStartFF) {
		for (auto &entry : g_mclaStore.race) {
			if (entry.first == "MCLA fast forward" || entry.first == "MCLA start") {
				entry.second.scale = 1.0f;
			}
		}
	}
	// One-time migration (2026-12-27): Layout 2 defaults are the
	// neat preview arrangement (positions/sizes in g_raceButtons +
	// MCLADefaultCenter, badge art enlarged to match), but overrides
	// saved in mcla_layout.ini under the older layouts keep winning
	// over those defaults on the phone, so the neat arrangement
	// never shows. Drop every stored RACE override once - position,
	// scale and hidden together, because a kept entry would still
	// win over the computed default centre (bottom row / gear) -
	// so every Layout 2 button returns exactly to its default.
	// This store is MCLA Layout 2 only: Layout 1 (stock pad config)
	// and every other game's layout store are untouched, and the
	// deleted MENU group is left as-is. The RapihLayout2V1 marker
	// is persisted by the save below, so editor moves/resizes/hides
	// made after this migration are kept exactly and never reset
	// again.
	const bool migrateRapihLayout2 = rapihLayout2V1 < 1;
	g_mclaStore.rapihLayout2V1 = true;
	if (migrateRapihLayout2) {
		g_mclaStore.race.clear();
	}
	if (migrateMenu || migrateBottomRow || migrateOrigSize || migrateRapihLayout2 || menuSectionPresent) {
		MCLASaveLayoutStore();
	}
}

}  // namespace

bool MCLAGetOverride(MCLALayoutGroup group, const char *key, MCLALayoutOverride &out) {
	MCLAEnsureStoreLoaded();
	const auto &map = MCLAStoreMap(group);
	auto it = map.find(key);
	if (it == map.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void MCLASetOverride(MCLALayoutGroup group, const char *key, const MCLALayoutOverride &ov) {
	MCLAEnsureStoreLoaded();
	MCLAStoreMap(group)[key] = ov;
}

void MCLAClearGroupOverrides(MCLALayoutGroup group) {
	MCLAEnsureStoreLoaded();
	MCLAStoreMap(group).clear();
}

void MCLASaveLayoutStore() {
	MCLAEnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_mclaStore.editorSnap);
	editor->Set("GridSize", g_mclaStore.editorGridSize);
	editor->Set("MenuStockV3", 1);
	editor->Set("BottomRowV2", 1);
	editor->Set("OrigSizeV1", 1);
	editor->Set("StartFFLayout1V1", 1);
	editor->Set("RapihLayout2V1", 1);
	for (int g = 0; g < 2; g++) {
		const MCLALayoutGroup group = g == 0 ? MCLALayoutGroup::Race : MCLALayoutGroup::Menu;
		const auto &map = MCLAStoreMap(group);
		if (map.empty()) {
			continue;
		}
		Section *section = ini.GetOrCreateSection(group == MCLALayoutGroup::Race ? "RACE" : "MENU");
		for (const auto &entry : map) {
			const std::string base = MCLAIniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(MCLAStorePath())) {
		WARN_LOG(Log::System, "MCLAOverlay: failed to save mcla_layout.ini");
	}
}

bool MCLAGetEditorSnap() {
	MCLAEnsureStoreLoaded();
	return g_mclaStore.editorSnap;
}

int MCLAGetEditorGridSize() {
	MCLAEnsureStoreLoaded();
	return g_mclaStore.editorGridSize;
}

void MCLASetEditorPrefs(bool snap, int gridSize) {
	MCLAEnsureStoreLoaded();
	g_mclaStore.editorSnap = snap;
	g_mclaStore.editorGridSize = gridSize;
}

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


private:
	MCLAButton *AddButton(UI::AnchorLayout *group, MCLALayoutGroup layoutGroup, const MCLAButtonDef &def);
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

MCLAOverlayView::MCLAOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), pause_(pause), controlMapper_(controlMapper), xres_(xres), yres_(yres) {
	// Mirror GamepadEmuView: no touch controls at all when the user has
	// them disabled in settings.
	if (!g_Config.bShowTouchControls) {
		return;
	}

	using namespace UI;

	raceGroup_ = Add(new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT)));
	// RACE only: visible from boot, no MENU group to flip to.

	for (const MCLAButtonDef &def : g_raceButtons) {
		AddButton(raceGroup_, MCLALayoutGroup::Race, def);
	}
}

MCLAOverlayView::~MCLAOverlayView() {
	// The analog axis is driven directly (not through the mapper), so
	// ControlMapper::ReleaseAll cannot clean it up for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

MCLAButton *MCLAOverlayView::AddButton(UI::AnchorLayout *group, MCLALayoutGroup layoutGroup, const MCLAButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	MCLALayoutOverride ov;
	const bool hasOverride = MCLAGetOverride(layoutGroup, def.key, ov);
	if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
		return nullptr;
	}
	float defaultCx = def.x, defaultCy = def.y;
	MCLADefaultCenter(layoutGroup, def, xres_, yres_, defaultCx, defaultCy);
	// PPSSPP Classic fork: a stored override always wins now that
	// the Layout 2 editor can move/resize every racing button
	// (including gear/fast-forward/start/CAM); only the one-time
	// BottomRowV2 migration in the store load drops overrides
	// saved under the old RACE/MENU model for those buttons.
	const float cx = hasOverride ? ov.x : defaultCx;
	const float cy = hasOverride ? ov.y : defaultCy;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(cx * xres_, cy * yres_, NONE, NONE, Centering::Both);
	auto *button = CreateMCLAButton(def, controlMapper_, params);
	if (hasOverride) {
		button->SetSizeScale(ov.scale);
	}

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
		// Deleted with the MENU group; no def uses these roles.
		break;
	case MCLARole::FastForward:
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
		break;
	case MCLARole::Stick:
	case MCLARole::Keys:
		break;
	}

	group->Add(button);
	return button;
}

void MCLAOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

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

void PreloadMCLAOverlayTextures(Draw::DrawContext *draw) {
	for (const MCLAButtonDef &def : g_raceButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
	}
}

UI::ViewGroup *CreateMCLAOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "MCLAOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new MCLAOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
