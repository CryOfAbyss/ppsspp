// Copyright (c) 2012- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#pragma once

#include <string>

#include "Common/File/Path.h"
#include "UI/BaseScreens.h"
#include "UI/GamepadEmu.h"  // ViewLayoutMode / TouchControlsLayoutMode

// PPSSPP Classic fork: per-button opacity for the Layout 2 khusus
// pads only (MCLA, Juiced 2, Juiced Eliminator, God of War,
// FF Type-0, SEGA Rally Revo, Gran Turismo, The Warriors), gear and the "UI"
// switch button included. Layout 1 is never touched: buttons only
// carry an opacity key when they belong to a Layout 2 pad (see
// GamepadEmu.cpp), and the racing overlays only exist as Layout 2.
//
// Values persist per game (DISC_ID section) per button key in
// opacity_layout2.ini in the SYSTEM directory. A button with no
// stored value follows the existing global touch-button opacity
// exactly as before (default 45%, never forced permanent); a stored
// value replaces the global percent for that button in Layout 2
// only, still multiplied by the auto-hide fade.

// True when the booted game uses a Layout 2 khusus pad.
bool IsOpacityLayout2Game();

// Stored percent (10-100) for a button key of the current game, or
// -1 when the user never set it (follow the global opacity).
int OpacityLayout2GetPercent(const char *key);

// OpacityLayout2EffectiveAlpha() is declared in UI/GamepadEmu.h so
// every button Draw can use it without an include cycle.

// The "Opacity Layout 2" screen from the pause menu: tap a button in
// the preview of the current game's Layout 2 pad, drag the slider
// (10-100%) for that button only. Positions cannot be moved here.
// Auto-saves; going back applies immediately in game.
class OpacityLayout2Screen : public UIBaseDialogScreen {
public:
	bool LimitContentArea() const override { return false; }
	OpacityLayout2Screen(const Path &gamePath) : UIBaseDialogScreen(gamePath) {}

	void CreateViews() override;
	void resized() override;
	void onFinish(DialogResult reason) override;

	const char *tag() const override { return "OpacityLayout2"; }

protected:
	ViewLayoutMode LayoutMode() const override;
};
