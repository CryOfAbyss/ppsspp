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

#include "UI/BaseScreens.h"
#include "UI/JU2Overlay.h"

namespace UI {
class Choice;
class ChoiceStrip;
}

class JU2EditAreaView;

// PPSSPP Classic fork: touch-layout editor for one group (RACE or MENU)
// of the Juiced 2 custom overlay. Modelled on the stock
// TouchControlLayoutScreen (sidebar + live preview area), but edits the
// overlay's own buttons and stores the result through the layout store
// in JU2Overlay.cpp (ju2_layout.ini). Opened from the pause screen,
// only while Juiced 2 (ULUS10312) is running.
class JU2LayoutEditorScreen : public UIBaseDialogScreen {
public:
	JU2LayoutEditorScreen(const Path &gamePath, JU2LayoutGroup group);

	// The buttons go where they will be in the game.
	bool LimitContentArea() const override { return false; }

	void CreateViews() override;
	void update() override;
	void onFinish(DialogResult reason) override;

	const char *tag() const override { return "JU2LayoutEditor"; }

private:
	void OnReset();
	void SaveNow();
	std::string GridChoiceText() const;

	JU2LayoutGroup group_;
	JU2EditAreaView *areaView_ = nullptr;
	UI::ChoiceStrip *modeStrip_ = nullptr;
	UI::Choice *gridChoice_ = nullptr;
	bool snapToGrid_ = false;
	int gridSize_ = 32;
};
