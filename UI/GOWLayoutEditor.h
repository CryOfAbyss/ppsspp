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
#include "UI/GOWOverlay.h"

namespace UI {
class Choice;
class ChoiceStrip;
}

class GOWEditAreaView;

// PPSSPP Classic fork: touch-layout editor for the God of War: Ghost
// of Sparta custom overlay (single layout - see GOWOverlay.h).
// Modelled on the stock TouchControlLayoutScreen (sidebar + live
// preview area), but edits the overlay's own buttons and stores the
// result through the layout store in GOWOverlay.cpp
// (gow_layout.ini). Opened from the pause screen ("Edit tata letak
// kontrol khusus"), only while God of War: Ghost of Sparta
// (UCUS98737) is running.
class GOWLayoutEditorScreen : public UIBaseDialogScreen {
public:
	explicit GOWLayoutEditorScreen(const Path &gamePath);

	// The buttons go where they will be in the game.
	bool LimitContentArea() const override { return false; }

	void CreateViews() override;
	void update() override;
	void onFinish(DialogResult reason) override;

	const char *tag() const override { return "GOWLayoutEditor"; }

private:
	void OnReset();
	void SaveNow();
	std::string GridChoiceText() const;

	GOWEditAreaView *areaView_ = nullptr;
	UI::ChoiceStrip *modeStrip_ = nullptr;
	UI::Choice *gridChoice_ = nullptr;
	bool snapToGrid_ = false;
	int gridSize_ = 32;
};
