// Copyright (c) 2013- PPSSPP Project.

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

#include <vector>
#include <string>
#include "Common/Render/TextureAtlas.h"
#include "UI/BaseScreens.h"
#include "UI/SimpleDialogScreen.h"

namespace UI {
	class CheckBox;
}

struct TouchButtonToggle {
	std::string key;
	bool *show;
	ImageID img;
	std::function<void(UI::EventParams&)> handle;
};

class TouchControlVisibilityScreen : public UISimpleBaseDialogScreen {
public:
	// PPSSPP Classic fork: layoutSlot selects which of the two touch
	// layout profiles is edited (1 or 2, default 1 as before).
	TouchControlVisibilityScreen(const Path &gamePath, int layoutSlot = 1) : UISimpleBaseDialogScreen(gamePath, SimpleDialogFlags::ContentsCanScroll | SimpleDialogFlags::CustomContextMenu), layoutSlot_(layoutSlot) {}
	void CreateDialogViews(UI::ViewGroup *parent) override;
	void CreateContextMenu(UI::ViewGroup *parent) override;
	void onFinish(DialogResult result) override;

	const char *tag() const override { return "TouchControlVisibility"; }

	std::string_view GetTitle() const override;
private:
	std::vector<TouchButtonToggle> toggles_;
	int layoutSlot_ = 1;
};

// PPSSPP Classic fork: Layout 2 khusus "Kustomisasi Khusus"
// (owner Warriors preview, now every combo/fret game: FF Type-0,
// God of War, The Warriors, Tekken 6, Guitar Hero): show/hide
// toggles for the combo/fret buttons plus the face buttons that
// are not doubled - icon + symbol + toggle, no names.
// Gear/analog/UI/D-Pad/speed/SELECT/START/L/R are not here; they
// stay in the general Customize screen. A hidden button
// disappears in-game, in the opacity example and in the layout
// editor, and comes back from this screen.
class SpecialLayout2CustomScreen : public UIBaseDialogScreen {
public:
	bool LimitContentArea() const override { return false; }
	SpecialLayout2CustomScreen(const Path &gamePath, int layoutSlot = 2)
		: UIBaseDialogScreen(gamePath), layoutSlot_(layoutSlot) {}
	void CreateViews() override;
	void resized() override;
	void onFinish(DialogResult reason) override;

	const char *tag() const override { return "SpecialLayout2Custom"; }

protected:
	ViewLayoutMode LayoutMode() const override;

private:
	int layoutSlot_ = 2;
};

class RightAnalogMappingScreen : public UISimpleBaseDialogScreen {
public:
	RightAnalogMappingScreen(const Path &gamePath, int layoutSlot = 1) : UISimpleBaseDialogScreen(gamePath, SimpleDialogFlags::ContentsCanScroll), layoutSlot_(layoutSlot) {}
	void CreateDialogViews(UI::ViewGroup *parent) override;
	std::string_view GetTitle() const override;

	const char *tag() const override { return "RightAnalogMapping"; }
private:
	int layoutSlot_ = 1;
};
