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

#include "Common/System/Display.h"
#include "Common/Render/TextureAtlas.h"
#include "Common/Data/Text/I18n.h"
#include "Common/StringUtils.h"
#include "Common/UI/TabHolder.h"
#include "Common/UI/PopupScreens.h"
#include "Common/UI/ScreenManager.h"

#include "Core/Config.h"

#include "UI/TouchControlVisibilityScreen.h"
#include "UI/CustomButtonMappingScreen.h"
#include "UI/GamepadEmu.h"  // IsTheWarriorsGame()

static const int leftColumnWidth = 140;

class CheckBoxChoice : public UI::Choice {
public:
	CheckBoxChoice(std::string_view text, UI::CheckBox *checkbox, UI::LayoutParams *lp)
		: Choice(text, lp), checkbox_(checkbox) {
		OnClick.Handle(this, &CheckBoxChoice::HandleClick);
	}
	CheckBoxChoice(ImageID imgID, UI::CheckBox *checkbox, UI::LayoutParams *lp)
		: Choice(imgID, lp), checkbox_(checkbox) {
		OnClick.Handle(this, &CheckBoxChoice::HandleClick);
	}

private:
	void HandleClick(UI::EventParams &e);

	UI::CheckBox *checkbox_;
};

std::string_view TouchControlVisibilityScreen::GetTitle() const {
	auto co = GetI18NCategory(I18NCat::CONTROLS);
	return co->T("Touch Control Visibility");
}

void TouchControlVisibilityScreen::CreateContextMenu(UI::ViewGroup *parent) {
	using namespace UI;

	auto di = GetI18NCategory(I18NCat::DIALOG);

	Choice *toggleAll = parent->Add(new Choice(di->T("Toggle All")));
	toggleAll->OnClick.Add([this](UI::EventParams &e) {
		// TODO: Is this a meaningful operation to support?
		// Shows them all, unless they all are already. Pause is left alone where it can't be hidden.
		const bool lockedPause = !System_GetPropertyBool(SYSPROP_HAS_BACK_BUTTON);
		bool allShown = true;
		for (const auto &toggle : toggles_) {
			if (!(lockedPause && toggle.key == "Pause") && !*toggle.show) {
				allShown = false;
			}
		}
		for (const auto &toggle : toggles_) {
			if (!(lockedPause && toggle.key == "Pause")) {
				*toggle.show = !allShown;
			}
		}
	});
}

void TouchControlVisibilityScreen::CreateDialogViews(UI::ViewGroup *parent) {
	using namespace UI;
	using namespace CustomKeyData;

	auto di = GetI18NCategory(I18NCat::DIALOG);
	auto co = GetI18NCategory(I18NCat::CONTROLS);

	TouchControlConfig &touch = layoutSlot_ == 2 ? g_Config.GetTouchControlsConfig2(GetDeviceOrientation()) : g_Config.GetTouchControlsConfig(GetDeviceOrientation());

	toggles_.clear();
	toggles_.push_back({ "Circle", &touch.bShowTouchCircle, ImageID("I_CIRCLE"), nullptr });
	toggles_.push_back({ "Cross", &touch.bShowTouchCross, ImageID("I_CROSS"), nullptr });
	toggles_.push_back({ "Square", &touch.bShowTouchSquare, ImageID("I_SQUARE"), nullptr });
	toggles_.push_back({ "Triangle", &touch.bShowTouchTriangle, ImageID("I_TRIANGLE"), nullptr });
	toggles_.push_back({ "L", &touch.touchLKey.show, ImageID("I_L"), nullptr });
	toggles_.push_back({ "R", &touch.touchRKey.show, ImageID("I_R"), nullptr });
	toggles_.push_back({ "Start", &touch.touchStartKey.show, ImageID("I_START"), nullptr });
	toggles_.push_back({ "Select", &touch.touchSelectKey.show, ImageID("I_SELECT"), nullptr });
	toggles_.push_back({ "Home", &touch.touchHomeKey.show, ImageID("I_HOME"), nullptr });
	toggles_.push_back({ "Dpad", &touch.touchDpad.show, ImageID::invalid(), nullptr });
	// PPSSPP Classic fork: per-arm visibility for the D-pad (the
	// per-button position entries carry their own show flag).
	toggles_.push_back({ "Dpad Up", &touch.touchDpadUp.show, ImageID::invalid(), nullptr });
	toggles_.push_back({ "Dpad Down", &touch.touchDpadDown.show, ImageID::invalid(), nullptr });
	toggles_.push_back({ "Dpad Left", &touch.touchDpadLeft.show, ImageID::invalid(), nullptr });
	toggles_.push_back({ "Dpad Right", &touch.touchDpadRight.show, ImageID::invalid(), nullptr });
	toggles_.push_back({ "Analog Stick", &touch.touchAnalogStick.show, ImageID::invalid(), nullptr });
	toggles_.push_back({ "Right Analog Stick", &touch.touchRightAnalogStick.show, ImageID::invalid(), [=](EventParams &e) {
		screenManager()->push(new RightAnalogMappingScreen(gamePath_, layoutSlot_));
	}});
	toggles_.push_back({ "Fast-forward", &touch.touchFastForwardKey.show, ImageID::invalid(), nullptr});
	toggles_.push_back({ "Pause", &touch.touchPauseKey.show, ImageID("I_HAMBURGER"), nullptr});
	// PPSSPP Classic fork: the (UI) layout-switch button gets its
	// own visibility toggle here, like every other touch button.
	// One global flag: it hides/shows the UI button in the stock
	// dual layout and in every special overlay (RACE/MENU) alike.
	// The layout editor still shows it so it can be moved/resized.
	toggles_.push_back({ "UI", &g_Config.touchLayoutSwitchKey.show, ImageID::invalid(), nullptr });
	// PPSSPP Classic fork: The Warriors Layout 2 combos each get a
	// visibility toggle (Layout 2 of that game only); a hidden
	// combo is not created in-game and not shown in the opacity
	// example, and this screen brings it back.
	if (layoutSlot_ == 2 && IsTheWarriorsGame()) {
		toggles_.push_back({ "Warriors Dive L+Square", &touch.touchWarriorsDive.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Strong Square+Cross", &touch.touchWarriorsStrong.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Hold Circle", &touch.touchWarriorsHoldCircle.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Rage L+R", &touch.touchWarriorsRage.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Shoulder L+Cross", &touch.touchWarriorsShoulder.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Spray Triangle+Circle", &touch.touchWarriorsSpray.show, ImageID::invalid(), nullptr });
		toggles_.push_back({ "Warriors Grapple Cross+Circle", &touch.touchWarriorsGrapple.show, ImageID::invalid(), nullptr });
	}

	for (int i = 0; i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
		char temp[256];
		snprintf(temp, sizeof(temp), "Custom %d", i + 1);
		toggles_.push_back({ temp, &touch.touchCustom[i].show, ImageID::invalid(), [=](EventParams &e) {
			screenManager()->push(new CustomButtonMappingScreen(GetDeviceOrientation(), gamePath_, i));
		} });
	}

	auto mc = GetI18NCategory(I18NCat::MAPPABLECONTROLS);

	// PPSSPP Classic fork: modern grouped layout - section cards
	// (Action / Shoulder & System / D-Pad / Analog & More), each
	// row an icon chip + full name on the left and the toggle
	// switch aligned on the right, instead of the old mixed
	// 3-column grid with the switch on the left.
	auto addRow = [&](GridLayout *grid, const auto &toggle) {
		LinearLayout *row = new LinearLayout(ORIENT_HORIZONTAL, new LinearLayoutParams(FILL_PARENT, WRAP_CONTENT));
		row->SetSpacing(0);
		CheckBox *checkbox = new CheckBox(toggle.show, "", "", new LinearLayoutParams(64, WRAP_CONTENT));
		Choice *choice;
		if (toggle.handle) {
			char translated[256];
			int i = 0;
			if (sscanf(toggle.key.c_str(), "Custom %d", &i) == 1) {
				truncate_cpy(translated, sizeof(translated), ApplySafeSubstitutions(mc->T("Custom %1"), i).c_str());
			} else {
				truncate_cpy(translated, sizeof(translated), mc->T(toggle.key));
			}
			choice = new Choice(std::string(translated), "", new LinearLayoutParams(1.0f));
			choice->OnClick.Add(toggle.handle);
		} else if (toggle.img.isValid()) {
			// Icon chip + full name: tapping either toggles.
			Choice *icon = new CheckBoxChoice(toggle.img, checkbox, new LinearLayoutParams(64, WRAP_CONTENT));
			icon->SetCentered(true);
			row->Add(icon);
			choice = new CheckBoxChoice(mc->T(toggle.key), checkbox, new LinearLayoutParams(1.0f));
		} else {
			choice = new CheckBoxChoice(mc->T(toggle.key), checkbox, new LinearLayoutParams(1.0f));
		}
		if (toggle.key == "Pause" && !System_GetPropertyBool(SYSPROP_HAS_BACK_BUTTON)) {
			checkbox->SetEnabled(false);
			choice->SetEnabled(false);
		}
		row->Add(choice);
		row->Add(checkbox);
		grid->Add(row);
	};
	auto addGroup = [&](std::string_view title, std::initializer_list<const char *> keys) {
		parent->Add(new ItemHeader(title));
		const bool portrait = GetDeviceOrientation() == DeviceOrientation::Portrait;
		const int cellSize = portrait ? std::min((g_display.dp_xres / 2 - 10), 290) : 380;
		UI::GridLayoutSettings gridsettings(cellSize, 64, 5);
		gridsettings.fillCells = true;
		GridLayout *grid = parent->Add(new GridLayoutList(gridsettings, new LayoutParams(FILL_PARENT, WRAP_CONTENT)));
		for (const char *key : keys) {
			for (const auto &toggle : toggles_) {
				if (toggle.key == key) {
					addRow(grid, toggle);
					break;
				}
			}
		}
	};
	addGroup(mc->T("Action Buttons"), {"Circle", "Cross", "Square", "Triangle"});
	addGroup(mc->T("Shoulder & System"), {"L", "R", "Start", "Select", "Home", "Pause", "UI"});
	addGroup(mc->T("D-Pad"), {"Dpad", "Dpad Up", "Dpad Down", "Dpad Left", "Dpad Right"});
	addGroup(mc->T("Analog & More"), {"Analog Stick", "Right Analog Stick", "Fast-forward", "Custom 1", "Custom 2", "Custom 3"});
	if (layoutSlot_ == 2 && IsTheWarriorsGame()) {
		addGroup("The Warriors Combo", {"Warriors Dive L+Square", "Warriors Strong Square+Cross", "Warriors Hold Circle", "Warriors Rage L+R", "Warriors Shoulder L+Cross", "Warriors Spray Triangle+Circle", "Warriors Grapple Cross+Circle"});
	}
}

void TouchControlVisibilityScreen::onFinish(DialogResult result) {
	g_Config.Save("TouchControlVisibilityScreen::onFinish");
}

std::string_view RightAnalogMappingScreen::GetTitle() const {
	auto mc = GetI18NCategory(I18NCat::MAPPABLECONTROLS);
	return mc->T("Right Analog Stick");
}

void RightAnalogMappingScreen::CreateDialogViews(UI::ViewGroup *parent) {
	using namespace UI;

	auto di = GetI18NCategory(I18NCat::DIALOG);
	auto co = GetI18NCategory(I18NCat::CONTROLS);
	auto mc = GetI18NCategory(I18NCat::MAPPABLECONTROLS);

	TouchControlConfig &touch = layoutSlot_ == 2 ? g_Config.GetTouchControlsConfig2(GetDeviceOrientation()) : g_Config.GetTouchControlsConfig(GetDeviceOrientation());

	static const char *rightAnalogButton[] = {"None", "L", "R", "Square", "Triangle", "Circle", "Cross", "D-pad up", "D-pad down", "D-pad left", "D-pad right", "Start", "Select", "RightAn.Up", "RightAn.Down", "RightAn.Left", "RightAn.Right", "An.Up", "An.Down", "An.Left", "An.Right"};

	parent->Add(new ItemHeader(co->T("Analog Style")));
	parent->Add(new CheckBox(&touch.touchRightAnalogStick.show, co->T("Visible")));
	parent->Add(new CheckBox(&g_Config.bRightAnalogCustom, co->T("Use custom right analog")));
	parent->Add(new CheckBox(&g_Config.bRightAnalogDisableDiagonal, co->T("Disable diagonal input")))->SetEnabledPtr(&g_Config.bRightAnalogCustom);

	parent->Add(new ItemHeader(co->T("Analog Binding")));
	parent->Add(new PopupMultiChoice(&g_Config.iRightAnalogUp, mc->T("RightAn.Up"), rightAnalogButton, 0, ARRAY_SIZE(rightAnalogButton), I18NCat::MAPPABLECONTROLS, screenManager()))->SetEnabledPtr(&g_Config.bRightAnalogCustom);
	parent->Add(new PopupMultiChoice(&g_Config.iRightAnalogDown, mc->T("RightAn.Down"), rightAnalogButton, 0, ARRAY_SIZE(rightAnalogButton), I18NCat::MAPPABLECONTROLS, screenManager()))->SetEnabledPtr(&g_Config.bRightAnalogCustom);
	parent->Add(new PopupMultiChoice(&g_Config.iRightAnalogLeft, mc->T("RightAn.Left"), rightAnalogButton, 0, ARRAY_SIZE(rightAnalogButton), I18NCat::MAPPABLECONTROLS, screenManager()))->SetEnabledPtr(&g_Config.bRightAnalogCustom);
	parent->Add(new PopupMultiChoice(&g_Config.iRightAnalogRight, mc->T("RightAn.Right"), rightAnalogButton, 0, ARRAY_SIZE(rightAnalogButton), I18NCat::MAPPABLECONTROLS, screenManager()))->SetEnabledPtr(&g_Config.bRightAnalogCustom);
	parent->Add(new PopupMultiChoice(&g_Config.iRightAnalogPress, co->T("Keep this button pressed when right analog is pressed"), rightAnalogButton, 0, ARRAY_SIZE(rightAnalogButton) - 8, I18NCat::MAPPABLECONTROLS, screenManager()))->SetEnabledPtr(&g_Config.bRightAnalogCustom);
}

void CheckBoxChoice::HandleClick(UI::EventParams &e) {
	checkbox_->Toggle();
};
