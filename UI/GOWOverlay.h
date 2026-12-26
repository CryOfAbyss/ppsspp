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

// PPSSPP Classic fork: per-game custom touch overlay for God of War:
// Ghost of Sparta (PSP). Returns true when the currently booted game
// is the USA release (UCUS98737, as reported by paramSFO's DISC_ID,
// which has no dash). USA only - other regions keep the stock layout.
// This was the first UI shipped through the "Request UI Istimewa"
// feature (requested by a user of the v1.1 build).
bool IsGodOfWarGame();

// Creates the custom touch-control root view for God of War: Ghost of
// Sparta, as a drop-in replacement for CreatePadLayout
// (UI/GamepadEmu.h). This game uses a SINGLE layout (owner decision):
// every menu input exists inside the gameplay layout (START opens the
// menu, the D-Pad directions live on the magic / switch-weapon
// buttons, and the action buttons double as menu keys), so unlike the
// racing overlays there is no separate MENU layout and no layout
// switch button.
UI::ViewGroup *CreateGOWOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper);

// PPSSPP Classic fork: starts decoding this overlay's button art
// into the shared touch-art cache (see GamepadEmu.h) before the
// controls are first drawn, so entry/recreation does not flicker
// through the procedural fallback while PNGs decode.
void PreloadGOWOverlayTextures(Draw::DrawContext *draw);

enum class GOWShape {
	Circle,
	RoundRect,
};

enum class GOWRole {
	Keys,   // send keyCode1/keyCode2 on edges (combos send both)
	Stick,  // drives the left analog stick (the movement nub)
	Gear,   // writes the pause bool (stock pause-button idiom)
	FastForward,  // writes PSP_CoreParameter().fastForward
};

// One row of the compiled-in button table (see GOWOverlay.cpp).
// Mapping: the game's own controls - Square light attack, Triangle
// heavy attack, Circle grab, Cross jump, L block, R (held) Thera's
// Bane fire blades, L+Circle Hyperion Charge, L+R evade, D-Pad
// Right/Left/Up the three magics, D-Pad Down switch weapon.
struct GOWButtonDef {
	const char *key;
	const char *label;
	GOWShape shape;
	GOWRole role;
	float x, y;    // center, as a fraction of the layout size
	float w, h;    // size in dp
	int keyCode1;
	int keyCode2;
	const char *tex;   // APK asset path of the package PNG, "" = procedural
	const char *tex2;  // stick only: the nub PNG drawn over tex
};

// PPSSPP Classic fork: read access to the button table, for the layout
// editor. Writes the table size to count.
const GOWButtonDef *GetGOWButtonDefs(int &count);

// PPSSPP Classic fork: >> / SELECT / START stock row centre fractions
// for a layout size; false for every other button.
bool GOWStockPillCenter(const GOWButtonDef &def, float xres, float yres, float &cx, float &cy);

// PPSSPP Classic fork: one button of the custom overlay. Touch
// tracking (including glide and RELEASE_ALL handling) is inherited
// from MultiTouchButton for the Keys/Gear roles; the Stick role
// implements PSPStick-style analog tracking itself. Drawing prefers
// the shipped package PNG, with a procedural fallback. In edit mode
// (used by the layout editor) the button never sends game input; the
// editor screen hit-tests and drags the buttons itself.
class GOWButton : public MultiTouchButton {
public:
	// keyCode1/keyCode2 are PSP key codes (CTRL_* or VIRTKEY_*) sent
	// via ControlMapper::PSPKey on press/release edges; -1 means "no
	// code". Combo buttons (Hyperion Charge = L+Circle, Evade = L+R)
	// carry both codes and send them together; a small refcount in
	// GOWOverlay.cpp keeps a shared code (L) held while any button
	// still holds it.
	GOWButton(std::string_view key, const char *label, GOWShape shape, GOWRole role,
			float width, float height, int keyCode1, int keyCode2,
			const char *texPath, const char *tex2Path,
			ControlMapper *controlMapper, UI::LayoutParams *layoutParams);
	~GOWButton();

	// The def-table row this button was created from (set by
	// CreateGOWButton). The layout store keys overrides by def->key.
	void SetDef(const GOWButtonDef *def) { def_ = def; }
	const GOWButtonDef *Def() const { return def_; }

	// BoolButton semantics: the bool is written on every down-state
	// change (used for the gear button, which drives EmuScreen's
	// pauseTrigger_ exactly like the stock pause BoolButton).
	void SetBoolValue(bool *value) { boolValue_ = value; }

	// Called on every press/release edge, after the key codes are sent.
	void SetEdgeCallback(std::function<void(bool down)> callback) { edgeCallback_ = std::move(callback); }

	// Like the stock pause button: keep the gear findable even when
	// the other controls have faded out. (MultiTouchButton's own
	// minimumAlpha_ is private, so we track our own floor here.)
	void SetOpacityFloor(float floor) { opacityFloor_ = floor; }

	// PPSSPP Classic fork: layout editor support. The size scale
	// multiplies the def-table size in GetContentDimensions.
	void SetSizeScale(float scale) { sizeScale_ = scale; }
	float GetSizeScale() const { return sizeScale_; }
	// In edit mode Touch() is a no-op (returns false) and Draw()
	// ignores the game's fade opacity; a button flagged edit-hidden
	// is drawn at 25% alpha so it can be found and re-enabled in the
	// editor.
	void SetEditMode(bool edit) { editMode_ = edit; }
	void SetEditHidden(bool hidden) { editHidden_ = hidden; }
	bool EditHidden() const { return editHidden_; }

	bool Touch(const TouchInput &input) override;
	void Update() override;
	bool IsDownVisually() const override { return role_ == GOWRole::Stick ? stickDragPointer_ != -1 : pointerDownMask_ != 0; }
	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
	void Draw(UIContext &dc) override;

private:
	void ProcessStickTouch(float x, float y, bool down);
	void ResetStick();

	std::string label_;
	GOWShape shape_;
	GOWRole role_;
	float width_;
	float height_;
	std::vector<int> keyCodes_;
	std::string texPath_;
	std::string tex2Path_;
	std::shared_ptr<ManagedTexture> tex_;
	std::shared_ptr<ManagedTexture> tex2_;
	ControlMapper *controlMapper_;
	bool *boolValue_ = nullptr;
	std::function<void(bool down)> edgeCallback_;
	float opacityFloor_ = 0.0f;
	const GOWButtonDef *def_ = nullptr;
	float sizeScale_ = 1.0f;
	bool editMode_ = false;
	bool editHidden_ = false;

	// Stick role state (PSPStick pattern): the tracked pointer and
	// the current analog output, also used to offset the nub in Draw.
	int stickDragPointer_ = -1;
	float stickDX_ = 0.0f;
	float stickDY_ = 0.0f;
};

// PPSSPP Classic fork: creates one overlay button from its def row
// (also wires the def pointer used by the layout store/editor).
GOWButton *CreateGOWButton(const GOWButtonDef &def, ControlMapper *controlMapper, UI::LayoutParams *layoutParams);

// PPSSPP Classic fork: per-button layout overrides, edited by
// UI/GOWLayoutEditor and applied by the overlay. Persisted to
// gow_layout.ini in the SYSTEM directory (see GOWOverlay.cpp).
// A button with no override uses its compiled-in def values.
struct GOWLayoutOverride {
	float x = 0.0f;      // center, fraction of the layout width
	float y = 0.0f;      // center, fraction of the layout height
	float scale = 1.0f;  // size multiplier over the def size
	bool hidden = false;
};

// Returns true and fills out when an override exists for the button.
bool GOWGetOverride(const char *key, GOWLayoutOverride &out);
void GOWSetOverride(const char *key, const GOWLayoutOverride &ov);
void GOWClearLayoutOverrides();
void GOWSaveLayoutStore();

// PPSSPP Classic fork: the layout editor's own preferences, stored in
// the same file.
bool GOWGetEditorSnap();
int GOWGetEditorGridSize();
void GOWSetEditorPrefs(bool snap, int gridSize);
