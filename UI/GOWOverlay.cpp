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
// God of War: Ghost of Sparta (PSP, USA / UCUS98737) is running. For
// every other game, EmuScreen keeps using the stock CreatePadLayout
// root view and none of this code runs. Stock GamepadEmu.* is not
// modified. The implementation mirrors the Juiced Eliminator overlay
// (UI/JEOverlay.cpp) - see that file for the shared design notes.
//
// Differences from the racing overlays, by owner decision: this game
// has a SINGLE layout (no RACE/MENU pair, no layout-switch button -
// every menu input exists inside the gameplay layout), a real analog
// stick for movement, and two combo buttons (Hyperion Charge = L +
// Circle, Evade = L + R). This UI was the first one shipped through
// the "Request UI Istimewa" feature.
//
// The button artwork comes from the approved art package
// (~/workspace/GOW_GhostOfSparta_PSP_UI_Assets), shipped inside the
// APK (see the unpackGowUiAssets Gradle task) and rendered through
// ManagedTexture, with the procedural drawing below as a
// loading/failure fallback.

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
#include "UI/GOWOverlay.h"

// Colors are 0xAARRGGBB, matching the art package: dark fill,
// near-white symbols/edges, flat silver family (no accent color).
static const uint32_t GOW_FILL = 0xB818161A;
static const uint32_t GOW_FILL_DOWN = 0xD818161A;
static const uint32_t GOW_EDGE = 0xFFF5F5F8;
static const uint32_t GOW_EDGE_DOWN = 0xFFFFFFFF;
static const uint32_t GOW_TEXT = 0xFFF5F5F8;
static const float GOW_BORDER_WIDTH = 3.0f;

// Draws a filled disc of radius r centered on (cx, cy), built from
// horizontal strips of UIContext::FillRect. (DrawBuffer::Circle's UV
// mapping can sample a transparent atlas texel - FillRect with a
// solid-color Drawable is the proven path, see JEOverlay.cpp.)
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
// GOW_BORDER_WIDTH, giving a uniform border.
static void DrawBorderedRoundedRect(UIContext &dc, const Bounds &b, float radius, uint32_t fillColor, uint32_t borderColor) {
	DrawFilledRoundedRect(dc, b, radius, borderColor);
	Bounds inner(b.x + GOW_BORDER_WIDTH, b.y + GOW_BORDER_WIDTH,
		b.w - 2.0f * GOW_BORDER_WIDTH, b.h - 2.0f * GOW_BORDER_WIDTH);
	DrawFilledRoundedRect(dc, inner, std::max(1.0f, radius - GOW_BORDER_WIDTH), fillColor);
}

// ---------------------------------------------------------------------------
// PPSSPP Classic fork: refcounted key sending. The combo buttons share
// codes with plain buttons (Block is L; Hyperion Charge is L+Circle;
// Evade is L+R), so a plain per-button send would drop L the moment a
// combo button is released even while Block is still held. Every code
// is refcounted across the overlay: the mapper only sees the 0->1
// DOWN and the 1->0 UP.
// ---------------------------------------------------------------------------
namespace {

std::map<int, int> g_gowKeyRefs;

void GOWKeyDown(ControlMapper *mapper, int code) {
	if (!mapper || code < 0) {
		return;
	}
	if (++g_gowKeyRefs[code] == 1) {
		mapper->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::DOWN);
	}
}

void GOWKeyUp(ControlMapper *mapper, int code) {
	if (!mapper || code < 0) {
		return;
	}
	auto it = g_gowKeyRefs.find(code);
	if (it == g_gowKeyRefs.end()) {
		return;
	}
	if (--it->second <= 0) {
		g_gowKeyRefs.erase(it);
		mapper->PSPKey(DEVICE_ID_TOUCH, code, KeyInputFlags::UP);
	}
}

void GOWReleaseAllKeys(ControlMapper *mapper) {
	if (mapper) {
		for (const auto &entry : g_gowKeyRefs) {
			if (entry.second > 0) {
				mapper->PSPKey(DEVICE_ID_TOUCH, entry.first, KeyInputFlags::UP);
			}
		}
	}
	g_gowKeyRefs.clear();
}

}  // namespace

GOWButton::GOWButton(std::string_view key, const char *label, GOWShape shape, GOWRole role,
		float width, float height, int keyCode1, int keyCode2,
		const char *texPath, const char *tex2Path,
		ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: MultiTouchButton(key, ImageID::invalid(), ImageID::invalid(), ImageID::invalid(), 1.0f, layoutParams),
	  label_(label), shape_(shape), role_(role),
	  width_(width), height_(height),
	  texPath_(texPath ? texPath : ""), tex2Path_(tex2Path ? tex2Path : ""),
	  controlMapper_(controlMapper) {
	if (keyCode1 >= 0) {
		keyCodes_.push_back(keyCode1);
	}
	if (keyCode2 >= 0) {
		keyCodes_.push_back(keyCode2);
	}
}

GOWButton::~GOWButton() = default;

void GOWButton::ResetStick() {
	stickDragPointer_ = -1;
	stickDX_ = 0.0f;
	stickDY_ = 0.0f;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
}

void GOWButton::ProcessStickTouch(float x, float y, bool down) {
	if (!down) {
		ResetStick();
		return;
	}
	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();
	const float radius = std::min(bounds_.w, bounds_.h) * 0.5f;
	if (radius <= 0.0f) {
		return;
	}
	// Mirror PSPStick::ProcessTouch: square clamp, no circular clamp
	// (the PSP stick range is nearly square). Screen Y is down, the
	// analog Y is up, hence the negation.
	float dx = (x - cx) / radius;
	float dy = (y - cy) / radius;
	dx = std::min(1.0f, std::max(-1.0f, dx));
	dy = std::min(1.0f, std::max(-1.0f, dy));
	stickDX_ = dx;
	stickDY_ = -dy;
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, stickDX_, stickDY_);
}

bool GOWButton::Touch(const TouchInput &input) {
	// PPSSPP Classic fork: in the layout editor the buttons are inert;
	// the editor screen hit-tests and drags them itself.
	if (editMode_) {
		return false;
	}

	if (role_ == GOWRole::Stick) {
		// PSPStick-style analog tracking (the stick is not a key
		// button, so MultiTouchButton's mask logic does not apply).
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
			for (int code : keyCodes_) {
				GOWKeyDown(controlMapper_, code);
			}
		} else {
			for (int code : keyCodes_) {
				GOWKeyUp(controlMapper_, code);
			}
		}
		if (edgeCallback_) {
			edgeCallback_(down);
		}
	}
	return retval;
}

void GOWButton::Update() {
	UI::View::Update();
	// PPSSPP Classic fork: nothing per-frame to do - combos are sent
	// simultaneously on the press edge (see Touch).
}

void GOWButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	(void)dc;  // Fixed sizes from the design table; no atlas involved.
	// PPSSPP Classic fork: the layout editor's per-button size scale.
	w = width_ * sizeScale_;
	h = height_ * sizeScale_;
}

void GOWButton::Draw(UIContext &dc) {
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
	// inside the APK (see the unpackGowUiAssets Gradle task) and
	// loaded through VFS by ManagedTexture. While it is still
	// loading (or if it ever fails), fall through to the procedural
	// drawing below so the button never disappears.
	if (!texPath_.empty()) {
		if (!tex_) {
			tex_ = GetCachedTouchArtTexture(dc.GetDrawContext(), texPath_.c_str());
		}
		if (Draw::Texture *texture = tex_->GetTexture()) {
			Bounds b = bounds_;
			if (down && role_ != GOWRole::Stick) {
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
			if (role_ == GOWRole::Stick && !tex2Path_.empty()) {
				// The nub PNG is a full-canvas image designed to
				// overlay the base 1:1 (see the art package), so it
				// is drawn at the same size, offset by the current
				// analog deflection.
				if (!tex2_) {
					tex2_ = GetCachedTouchArtTexture(dc.GetDrawContext(), tex2Path_.c_str());
				}
				if (Draw::Texture *nub = tex2_->GetTexture()) {
					const float travel = bounds_.w * 0.22f;
					Bounds nb = bounds_;
					nb.x += stickDX_ * travel;
					nb.y -= stickDY_ * travel;
					dc.GetDrawContext()->BindTexture(0, nub);
					dc.Draw()->Rect(nb.x, nb.y, nb.w, nb.h, color);
					dc.Flush();
				}
			}
			dc.RebindTexture();
			return;
		}
	}
	const uint32_t fill = colorAlpha(down ? GOW_FILL_DOWN : GOW_FILL, opacity);
	const uint32_t border = colorAlpha(down ? GOW_EDGE_DOWN : GOW_EDGE, opacity);
	const uint32_t textColor = colorAlpha(GOW_TEXT, opacity);

	const float cx = bounds_.centerX();
	const float cy = bounds_.centerY();

	if (role_ == GOWRole::Stick) {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - GOW_BORDER_WIDTH, fill);
		const float travel = bounds_.w * 0.22f;
		const float nx = cx + stickDX_ * travel;
		const float ny = cy - stickDY_ * travel;
		DrawFilledDisc(dc, nx, ny, r * 0.47f, border);
		DrawFilledDisc(dc, nx, ny, r * 0.47f - GOW_BORDER_WIDTH, fill);
		return;
	}

	switch (shape_) {
	case GOWShape::Circle: {
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - GOW_BORDER_WIDTH, fill);
		break;
	}
	case GOWShape::RoundRect:
		DrawBorderedRoundedRect(dc, bounds_, 14.0f, fill, border);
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

GOWButton *CreateGOWButton(const GOWButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams) {
	auto *button = new GOWButton(def.key, def.label, def.shape, def.role,
		def.w, def.h, def.keyCode1, def.keyCode2, def.tex, def.tex2, controlMapper, layoutParams);
	button->SetDef(&def);
	return button;
}

namespace {

// Default arrangement mirrors the stock pad: analog stick bottom
// left, the face-button diamond bottom right, shoulders in the top
// corners, START/SELECT bottom center, the pause gear top center.
// The three magics and Switch Weapon form a small D-Pad-shaped
// cluster on the left (Up = Horn of Boreas / frost, Left = Scourge
// of Erinys / vortex, Right = Eye of Atlantis / lightning, Down =
// switch weapon - the verified in-game mapping), and the two combo
// buttons sit left of the diamond. Everything is movable in the
// layout editor.
const GOWButtonDef g_gowButtons[] = {
	{ "GOW analog stick", "", GOWShape::Circle, GOWRole::Stick, 0.118f, 0.715f, 176.0f, 176.0f, -1, -1, "gow_ui/STICK_BASE.png", "gow_ui/STICK_NUB.png" },
	{ "GOW block", "BLOCK", GOWShape::Circle, GOWRole::Keys, 0.058f, 0.135f, 74.0f, 74.0f, CTRL_LTRIGGER, -1, "gow_ui/BUTTON_BLOCK.png", "" },
	{ "GOW fireblades", "FIRE", GOWShape::Circle, GOWRole::Keys, 0.942f, 0.135f, 74.0f, 74.0f, CTRL_RTRIGGER, -1, "gow_ui/BUTTON_FIREBLADES.png", "" },
	{ "GOW settings", "MENU", GOWShape::Circle, GOWRole::Gear, 0.500f, 0.085f, 50.0f, 50.0f, -1, -1, "gow_ui/BUTTON_SETTINGS.png", "" },
	{ "GOW magic frost", "FROST", GOWShape::Circle, GOWRole::Keys, 0.089f, 0.345f, 60.0f, 60.0f, CTRL_UP, -1, "gow_ui/BUTTON_MAGIC_FROST.png", "" },
	{ "GOW magic vortex", "VOID", GOWShape::Circle, GOWRole::Keys, 0.042f, 0.435f, 60.0f, 60.0f, CTRL_LEFT, -1, "gow_ui/BUTTON_MAGIC_VORTEX.png", "" },
	{ "GOW magic lightning", "BOLT", GOWShape::Circle, GOWRole::Keys, 0.136f, 0.435f, 60.0f, 60.0f, CTRL_RIGHT, -1, "gow_ui/BUTTON_MAGIC_LIGHTNING.png", "" },
	{ "GOW switch weapon", "SWAP", GOWShape::Circle, GOWRole::Keys, 0.089f, 0.525f, 60.0f, 60.0f, CTRL_DOWN, -1, "gow_ui/BUTTON_SWITCH_WEAPON.png", "" },
	{ "GOW evade", "EVADE", GOWShape::Circle, GOWRole::Keys, 0.700f, 0.560f, 68.0f, 68.0f, CTRL_LTRIGGER, CTRL_RTRIGGER, "gow_ui/BUTTON_EVADE.png", "" },
	{ "GOW hyperion charge", "CHARGE", GOWShape::Circle, GOWRole::Keys, 0.700f, 0.760f, 68.0f, 68.0f, CTRL_LTRIGGER, CTRL_CIRCLE, "gow_ui/BUTTON_HYPERION_CHARGE.png", "" },
	{ "GOW heavy attack", "HEAVY", GOWShape::Circle, GOWRole::Keys, 0.888f, 0.470f, 78.0f, 78.0f, CTRL_TRIANGLE, -1, "gow_ui/BUTTON_HEAVY_ATTACK.png", "" },
	{ "GOW grab", "GRAB", GOWShape::Circle, GOWRole::Keys, 0.946f, 0.650f, 78.0f, 78.0f, CTRL_CIRCLE, -1, "gow_ui/BUTTON_GRAB.png", "" },
	{ "GOW light attack", "LIGHT", GOWShape::Circle, GOWRole::Keys, 0.830f, 0.650f, 78.0f, 78.0f, CTRL_SQUARE, -1, "gow_ui/BUTTON_LIGHT_ATTACK.png", "" },
	{ "GOW jump", "JUMP", GOWShape::Circle, GOWRole::Keys, 0.888f, 0.830f, 78.0f, 78.0f, CTRL_CROSS, -1, "gow_ui/BUTTON_JUMP.png", "" },
	{ "GOW select", "SELECT", GOWShape::RoundRect, GOWRole::Keys, 0.500f, 0.905f, 76.0f, 40.0f, CTRL_SELECT, -1, "orig_ui/BUTTON_SELECT.png", "" },
	{ "GOW fast forward", ">>", GOWShape::RoundRect, GOWRole::FastForward, 0.380f, 0.905f, 76.0f, 40.0f, -1, -1, "orig_ui/BUTTON_FAST_FORWARD.png", "" },
	{ "GOW start", "START", GOWShape::RoundRect, GOWRole::Keys, 0.620f, 0.905f, 76.0f, 40.0f, CTRL_START, -1, "orig_ui/BUTTON_START.png", "" },
};

}  // namespace

const GOWButtonDef *GetGOWButtonDefs(int &count) {
	count = (int)(sizeof(g_gowButtons) / sizeof(g_gowButtons[0]));
	return g_gowButtons;
}

// ---------------------------------------------------------------------------
// PPSSPP Classic fork: layout override store.
//
// Overrides live in memory (a map keyed by the def key) and persist to
// a small INI file, gow_layout.ini, in the SYSTEM directory (next to
// ppsspp.ini). The file is loaded lazily on first use; a missing file
// or key simply means "compiled-in defaults". On save the file is
// rewritten from the in-memory map, so a store whose overrides were
// cleared disappears from the file entirely.
//
// File format: one section [LAYOUT] with one set of keys per
// overridden button. The INI key is the def key with spaces replaced
// by underscores, plus a suffix: .x / .y (center fractions), .scale
// (size multiplier), .hidden ("True"/"False"). A second section,
// [Editor], holds the layout editor's snap/grid preferences.
// ---------------------------------------------------------------------------
namespace {

struct GOWStore {
	bool loaded = false;
	std::map<std::string, GOWLayoutOverride> layout;
	bool editorSnap = false;
	int editorGridSize = 32;
};

GOWStore g_gowStore;

Path GOWStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "gow_layout.ini";
}

std::string GOWIniKey(const char *key) {
	std::string result(key);
	for (char &c : result) {
		if (c == ' ') {
			c = '_';
		}
	}
	return result;
}

void GOWEnsureStoreLoaded() {
	if (g_gowStore.loaded) {
		return;
	}
	g_gowStore.loaded = true;

	IniFile ini;
	if (!ini.Load(GOWStorePath())) {
		return;  // No file yet: all defaults.
	}
	if (const Section *editor = ini.GetSection("Editor")) {
		editor->Get("SnapToGrid", &g_gowStore.editorSnap);
		editor->Get("GridSize", &g_gowStore.editorGridSize);
	}
	const Section *section = ini.GetSection("LAYOUT");
	if (!section) {
		return;
	}
	int count = 0;
	const GOWButtonDef *defs = GetGOWButtonDefs(count);
	for (int i = 0; i < count; i++) {
		const std::string base = GOWIniKey(defs[i].key);
		GOWLayoutOverride ov;
		ov.x = defs[i].x;
		ov.y = defs[i].y;
		bool any = false;
		any = section->Get(base + ".x", &ov.x) || any;
		any = section->Get(base + ".y", &ov.y) || any;
		any = section->Get(base + ".scale", &ov.scale) || any;
		any = section->Get(base + ".hidden", &ov.hidden) || any;
		if (any) {
			g_gowStore.layout[defs[i].key] = ov;
		}
	}
}

}  // namespace

bool GOWGetOverride(const char *key, GOWLayoutOverride &out) {
	GOWEnsureStoreLoaded();
	auto it = g_gowStore.layout.find(key);
	if (it == g_gowStore.layout.end()) {
		return false;
	}
	out = it->second;
	return true;
}

void GOWSetOverride(const char *key, const GOWLayoutOverride &ov) {
	GOWEnsureStoreLoaded();
	g_gowStore.layout[key] = ov;
}

void GOWClearLayoutOverrides() {
	GOWEnsureStoreLoaded();
	g_gowStore.layout.clear();
}

void GOWSaveLayoutStore() {
	GOWEnsureStoreLoaded();
	IniFile ini;
	Section *editor = ini.GetOrCreateSection("Editor");
	editor->Set("SnapToGrid", g_gowStore.editorSnap);
	editor->Set("GridSize", g_gowStore.editorGridSize);
	if (!g_gowStore.layout.empty()) {
		Section *section = ini.GetOrCreateSection("LAYOUT");
		for (const auto &entry : g_gowStore.layout) {
			const std::string base = GOWIniKey(entry.first.c_str());
			section->Set(base + ".x", entry.second.x);
			section->Set(base + ".y", entry.second.y);
			section->Set(base + ".scale", entry.second.scale);
			section->Set(base + ".hidden", entry.second.hidden);
		}
	}
	if (!ini.Save(GOWStorePath())) {
		WARN_LOG(Log::System, "GOWOverlay: failed to save gow_layout.ini");
	}
}

bool GOWGetEditorSnap() {
	GOWEnsureStoreLoaded();
	return g_gowStore.editorSnap;
}

int GOWGetEditorGridSize() {
	GOWEnsureStoreLoaded();
	return g_gowStore.editorGridSize;
}

void GOWSetEditorPrefs(bool snap, int gridSize) {
	GOWEnsureStoreLoaded();
	g_gowStore.editorSnap = snap;
	g_gowStore.editorGridSize = gridSize;
}

// Root view of the custom overlay: a single AnchorLayout holding the
// whole button set (see the header for why there is only one layout).
class GOWOverlayView : public UI::AnchorLayout {
public:
	GOWOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~GOWOverlayView();

	void Update() override;

private:
	GOWButton *AddButton(const GOWButtonDef &def);

	bool *pause_;
	ControlMapper *controlMapper_;
	float xres_;
	float yres_;
};

GOWOverlayView::GOWOverlayView(float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), pause_(pause), controlMapper_(controlMapper), xres_(xres), yres_(yres) {
	// Mirror GamepadEmuView: no touch controls at all when the user has
	// them disabled in settings.
	if (!g_Config.bShowTouchControls) {
		return;
	}

	for (const GOWButtonDef &def : g_gowButtons) {
		AddButton(def);
	}
}

GOWOverlayView::~GOWOverlayView() {
	// The analog axis and the refcounted keys are driven directly
	// (not through the mapper's own bookkeeping), so clean both up
	// here - ControlMapper::ReleaseAll cannot do it for us.
	__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0.0f, 0.0f);
	GOWReleaseAllKeys(controlMapper_);
}


// PPSSPP Classic fork: >> / SELECT / START stock row (InitPadLayout
// landscape: centre -bottomSpacing / centre / centre +bottomSpacing,
// y = yres - 60, pill 76x40). Returns true for the three pills and
// writes their centre fractions for the given layout size. Shared by
// the overlay and the layout editor so both show the same row.
bool GOWStockPillCenter(const GOWButtonDef &def, float xres, float yres, float &cx, float &cy) {
	float offset;
	if (def.role == GOWRole::FastForward) {
		offset = -1.0f;
	} else if (!std::strcmp(def.key, "GOW select")) {
		offset = 0.0f;
	} else if (!std::strcmp(def.key, "GOW start")) {
		offset = 1.0f;
	} else {
		return false;
	}
	if (xres <= 0.0f || yres <= 0.0f) {
		return false;
	}
	const float bottomSpacing = xres < 750.0f ? 80.0f : 100.0f;
	cx = (xres * 0.5f + offset * bottomSpacing) / xres;
	cy = (yres - 60.0f) / yres;
	return true;
}

GOWButton *GOWOverlayView::AddButton(const GOWButtonDef &def) {
	using namespace UI;

	// PPSSPP Classic fork: apply the layout editor's stored override
	// (position / size / hidden) for this button, if any.
	GOWLayoutOverride ov;
	const bool hasOverride = GOWGetOverride(def.key, ov);
	if (hasOverride && ov.hidden) {
		return nullptr;
	}
	// >> / SELECT / START: stock shape/size/position (InitPadLayout
	// landscape: centre -/+ bottomSpacing, y = yres - 60, pill 76x40).
	// An override still at the old big default snaps to stock; a
	// deliberately moved button keeps its place (editor still works).
	float defaultCx = def.x, defaultCy = def.y;
	const bool stockPill = GOWStockPillCenter(def, xres_, yres_, defaultCx, defaultCy);
	const bool snapToDefault = hasOverride && stockPill;
	const float cx = (hasOverride && !snapToDefault) ? ov.x : defaultCx;
	const float cy = (hasOverride && !snapToDefault) ? ov.y : defaultCy;

	// Mirrors the buttonLayoutParams lambda in GamepadEmuView's ctor:
	// positions are fractions of the layout size, centered on the point.
	auto *params = new AnchorLayoutParams(cx * xres_, cy * yres_, NONE, NONE, Centering::Both);
	auto *button = CreateGOWButton(def, controlMapper_, params);
	if (hasOverride && !snapToDefault) {
		button->SetSizeScale(ov.scale);
	}

	if (def.role == GOWRole::Gear) {
		button->SetBoolValue(pause_);
		button->SetOpacityFloor(0.1f);
	}
	if (def.role == GOWRole::FastForward) {
		button->SetBoolValue(&PSP_CoreParameter().fastForward);
	}

	Add(button);
	return button;
}

void GOWOverlayView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();
}

bool IsGodOfWarGame() {
	// PPSSPP Classic fork: like the Juiced Eliminator overlay on
	// master, this overlay is intentionally enabled on 32-bit ARM
	// builds too - the universal APK serves the friend's ARMv7 phone,
	// and this game's audience is the same.
	// USA release only - the button mapping and artwork were made
	// for UCUS98737 (the version requested through Request UI
	// Istimewa).
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "UCUS98737";
}

void PreloadGOWOverlayTextures(Draw::DrawContext *draw) {
	for (const GOWButtonDef &def : g_gowButtons) {
		if (def.tex && def.tex[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex);
		}
		if (def.tex2 && def.tex2[0]) {
			PreloadCachedTouchArtTexture(draw, def.tex2);
		}
	}
}

UI::ViewGroup *CreateGOWOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	INFO_LOG(Log::System, "GOWOverlay: custom touch overlay for DISC_ID %s",
		g_paramSFO.GetValueString("DISC_ID").c_str());
	return new GOWOverlayView(xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}
