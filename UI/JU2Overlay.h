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

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "UI/GamepadEmu.h"  // MultiTouchButton

namespace UI {
class LayoutParams;
class ViewGroup;
}

class ControlMapper;
class ManagedTexture;
namespace Draw {
class DrawContext;
}

// PPSSPP Classic fork: per-game custom touch overlay for Juiced 2:
// Hot Import Nights (PSP). Returns true when the currently booted game
// is the USA release (ULUS10312, as reported by paramSFO's DISC_ID,
// which has no dash). USA only - other regions keep the stock layout.
bool IsJuiced2Game();

// Creates the custom touch-control root view for Juiced 2, as a
// drop-in replacement for CreatePadLayout (UI/GamepadEmu.h). Signature
// mirrors CreatePadLayout's, minus the TouchControlConfig (positions
// are fixed defaults in v1).
UI::ViewGroup *CreateJU2Overlay(float xres, float yres, bool *pause, ControlMapper *controlMapper);

// PPSSPP Classic fork: starts decoding this overlay's button art
// into the shared touch-art cache (see GamepadEmu.h) before the
// controls are first drawn, so entry/recreation does not flicker
// through the procedural fallback while PNGs decode.
void PreloadJU2OverlayTextures(Draw::DrawContext *draw);

// PPSSPP Classic fork: the two button groups of the overlay. The layout
// editor (UI/JU2LayoutEditor) edits one group at a time.
enum class JU2LayoutGroup {
	Race,
	Menu,
};

enum class JU2Shape {
	Circle,
	RoundRect,
	Pedal,  // tall rounded rect (gas / brake pedals)
};

enum class JU2Glyph {
	None,           // text label only
	SquareOutline,  // drawn outline instead of a label (menu SQUARE)
	CircleRing,     // drawn ring instead of a label (menu O / Circle)
};

enum class JU2Role {
	Keys,          // send keyCode1/keyCode2 on edges
	SteerLeft,     // drives the left analog stick's X axis (with SteerRight)
	SteerRight,
	StartToggle,   // (unused, kept for parity with the MCLA overlay)
	LayoutToggle,  // flips RACE <-> MAIN_MENU layout only, sends no keys
	Gear,          // writes the pause bool (stock pause-button idiom)
	Stick,         // menu analog stick (stock PSPStick idiom)
	FastForward,   // writes PSP_CoreParameter().fastForward while held
};

// One row of the compiled-in button tables (see JU2Overlay.cpp).
// Positions/sizes mirror the MCLA tables. Mapping: the game's own
// in-game Controls screen.
struct JU2ButtonDef {
	const char *key;
	const char *label;
	JU2Shape shape;
	bool accent;
	JU2Glyph glyph;
	JU2Role role;
	float x, y;    // center, as a fraction of the layout size
	float w, h;    // size in dp
	int keyCode1;
	int keyCode2;
	const char *tex;  // APK asset path of the package PNG, "" = procedural
	const char *tex2 = "";  // stick nub art (Stick role only)
	bool hiddenByDefault = false;  // stock-hidden (HOME)
};

// PPSSPP Classic fork: read access to the button tables, for the layout
// editor. Returns the group's def array and writes its size to count.
const JU2ButtonDef *GetJU2ButtonDefs(JU2LayoutGroup group, int &count);
void JU2DefaultCenter(JU2LayoutGroup group, const JU2ButtonDef &def,
		float xres, float yres, float &cx, float &cy);

// PPSSPP Classic fork: one button of the custom overlay. Touch tracking
// (including glide and RELEASE_ALL handling) is inherited verbatim from
// MultiTouchButton; only the drawing is replaced, and press edges are
// routed to the ControlMapper, following the PSPButton/CustomButton/
// BoolButton patterns in UI/GamepadEmu.cpp. In edit mode (used by the
// layout editor) the button never sends game input; the editor screen
// hit-tests and drags the buttons itself.
class JU2Button : public MultiTouchButton {
public:
	// keyCode1/keyCode2 are PSP key codes (CTRL_* or VIRTKEY_*) sent via
	// ControlMapper::PSPKey on press/release edges; -1 means "no code".
	// Juiced 2 has no combo buttons: every button sends a single code
	// (keyCode2 stays -1 in all defs).
	JU2Button(std::string_view key, const char *label, JU2Shape shape, bool accent, JU2Glyph glyph,
			float width, float height, int keyCode1, int keyCode2, const char *texPath, const char *tex2Path,
			ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~JU2Button();

	// The def-table row this button was created from (set by
	// CreateJU2Button). The layout store keys overrides by def->key.
	void SetDef(const JU2ButtonDef *def) { def_ = def; }
	const JU2ButtonDef *Def() const { return def_; }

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

	// PPSSPP Classic fork: layout editor support. The size scale
	// multiplies the def-table size in GetContentDimensions.
	void SetSizeScale(float scale) { sizeScale_ = scale; }
	float GetSizeScale() const { return sizeScale_; }
	// In edit mode Touch() is a no-op (returns false) and Draw() ignores
	// the game's fade opacity; a button flagged edit-hidden is drawn at
	// 25% alpha so it can be found and re-enabled in the editor.
	void SetEditMode(bool edit) { editMode_ = edit; }
	void SetEditHidden(bool hidden) { editHidden_ = hidden; }
	bool EditHidden() const { return editHidden_; }

	bool Touch(const TouchInput &input) override;
	void Update() override;
	bool IsDownVisually() const override { return pointerDownMask_ != 0; }
	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
	void Draw(UIContext &dc) override;

private:
	std::string label_;
	JU2Shape shape_;
	bool accent_;
	JU2Glyph glyph_;
	float width_;
	float height_;
	std::vector<int> keyCodes_;
	std::string texPath_;
	std::string tex2Path_;
	std::shared_ptr<ManagedTexture> tex2_;
	int stickDragPointer_ = -1;
	float stickDX_ = 0.0f;
	float stickDY_ = 0.0f;
	void ResetStick();
	void ProcessStickTouch(float x, float y, bool down);
	std::shared_ptr<ManagedTexture> tex_;
	ControlMapper *controlMapper_;
	bool *boolValue_ = nullptr;
	std::function<void(bool down)> edgeCallback_;
	float opacityFloor_ = 0.0f;
	const JU2ButtonDef *def_ = nullptr;
	float sizeScale_ = 1.0f;
	bool editMode_ = false;
	bool editHidden_ = false;
};

// PPSSPP Classic fork: creates one overlay button from its def row
// (also wires the def pointer used by the layout store/editor).
JU2Button *CreateJU2Button(const JU2ButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);

// PPSSPP Classic fork: per-button layout overrides, edited by
// UI/JU2LayoutEditor and applied by the overlay. Persisted to
// ju2_layout.ini in the SYSTEM directory (see JU2Overlay.cpp).
// A button with no override uses its compiled-in def values.
struct JU2LayoutOverride {
	float x = 0.0f;      // center, fraction of the layout width
	float y = 0.0f;      // center, fraction of the layout height
	float scale = 1.0f;  // size multiplier over the def size
	bool hidden = false;
};

// Returns true and fills out when an override exists for the button.
bool JU2GetOverride(JU2LayoutGroup group, const char *key, JU2LayoutOverride &out);
void JU2SetOverride(JU2LayoutGroup group, const char *key, const JU2LayoutOverride &ov);
void JU2ClearGroupOverrides(JU2LayoutGroup group);
void JU2SaveLayoutStore();

// PPSSPP Classic fork: the layout editor's own preferences, stored in
// the same file.
bool JU2GetEditorSnap();
int JU2GetEditorGridSize();
void JU2SetEditorPrefs(bool snap, int gridSize);
