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

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "Common/System/Display.h"
#include "Common/UI/Context.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Common/Render/TextureAtlas.h"
#include "Common/Data/Text/I18n.h"
#include "Common/StringUtils.h"
#include "Common/UI/TabHolder.h"
#include "Common/UI/PopupScreens.h"
#include "Common/UI/ScreenManager.h"

#include "Core/Config.h"

#include "UI/TouchControlVisibilityScreen.h"
#include "UI/CustomButtonMappingScreen.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/System.h"  // g_paramSFO declaration (Kustomisasi Khusus DISC_ID check)
#include "UI/GamepadEmu.h"  // IsTheWarriorsGame()/IsTekken6Game()/IsGuitarHeroGame() + art textures
#include "UI/GOWOverlay.h"  // IsGodOfWarGame()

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
	// PPSSPP Classic fork: Layout 2 khusus combo/fret + face show
	// toggles live in Kustomisasi Khusus (SpecialLayout2CustomScreen
	// below), not in this general list.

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


// ---------------------------------------------------------------------------
// PPSSPP Classic fork: Layout 2 khusus "Kustomisasi Khusus"
// (owner Warriors preview, now FF Type-0 / God of War / The
// Warriors / Tekken 6 / Guitar Hero). Cards in preview order, icon
// + symbol pill + toggle switch only, no names: the combos/frets,
// then the face buttons that are not doubled, then L, R and the
// left analog stick (owner order 2026-12-30, every combo/fret
// game). Tapping a card flips
// its show flag; a hidden button is not created in-game and is
// absent from the opacity example and the layout editor until it
// is switched back on here. Symbol glyphs are drawn as shapes
// (square/cross/triangle/circle/arrows), never as font characters,
// so they cannot render as tofu.
// ---------------------------------------------------------------------------
namespace {

// ABGR colours (see OpacityLayout2.cpp): bg #071426, panel #0D223A,
// border #2D5F8C, badge #D7E6F2, ink #10233B, muted #9FB6C9,
// toggle-on track #7FB2D9, toggle-off track #33465C.
const uint32_t WC_BG = 0xFF261407;
const uint32_t WC_PANEL = 0xFF3A220D;
const uint32_t WC_BORDER = 0xFF8C5F2D;
const uint32_t WC_BADGE = 0xFFF2E6D7;
const uint32_t WC_INK = 0xFF3B2310;
const uint32_t WC_TEXT = 0xFFFFFFFF;
const uint32_t WC_MUTED = 0xFFC9B69F;
const uint32_t WC_ON = 0xFFD9B27F;
const uint32_t WC_OFF = 0xFF5C4633;

void WCFill(UIContext &dc, uint32_t color, const Bounds &b) {
	dc.FillRect(UI::Drawable(color), b);
}

void WCDisc(UIContext &dc, float cx, float cy, float r, uint32_t color) {
	if (r <= 0.0f) {
		return;
	}
	const int strips = 20;
	for (int i = 0; i < strips; i++) {
		const float y0 = cy - r + (2.0f * r * (float)i) / (float)strips;
		const float y1 = cy - r + (2.0f * r * (float)(i + 1)) / (float)strips;
		const float dy = (y0 + y1) * 0.5f - cy;
		const float half = std::sqrt(std::max(0.0f, r * r - dy * dy));
		if (half > 0.0f) {
			WCFill(dc, color, Bounds(cx - half, y0, 2.0f * half, (y1 - y0) + 0.5f));
		}
	}
}

void WCText(UIContext &dc, const std::string &text, float x, float cy, float scale, uint32_t color, bool center) {
	float tw = 0.0f, th = 0.0f;
	dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, text, &tw, &th);
	dc.SetFontScale(scale, scale);
	dc.DrawText(dc.GetTheme().uiFont, text, center ? x : x + tw * scale * 0.5f, cy, color, ALIGN_CENTER);
	dc.SetFontScale(1.0f, 1.0f);
}

// One symbol token width at unit u (glyph box 18u). Codes:
// S=square X=cross T=triangle O=circle +=plus L/R letters,
// "tahan" is drawn as text. Spaces are narrow gaps.
float WCTokenWidth(const std::string &symbol, size_t &i, float u) {
	if (symbol.compare(i, 5, "tahan") == 0) {
		i += 5;
		return 46.0f * u;
	}
	if (symbol.compare(i, 4, "dpad") == 0) {
		i += 4;
		return 44.0f * u;
	}
	if (symbol.compare(i, 6, "analog") == 0) {
		i += 6;
		return 52.0f * u;
	}
	const char c = symbol[i++];
	switch (c) {
	case 'S': case 'X': case 'T': case 'O': case '<': case '^': return 18.0f * u;
	case '+': return 13.0f * u;
	case ' ': return 6.0f * u;
	default: return 13.0f * u;  // L, R
	}
}

float WCSymbolWidth(const std::string &symbol, float u) {
	float w = 0.0f;
	size_t i = 0;
	while (i < symbol.size()) {
		w += WCTokenWidth(symbol, i, u) + 4.0f * u;
	}
	return w > 0.0f ? w - 4.0f * u : 0.0f;
}

// Draw the symbol with its left edge at x, centred vertically on cy.
void WCDrawSymbol(UIContext &dc, const std::string &symbol, float x, float cy, float u) {
	const float box = 18.0f * u;
	const float t = std::max(1.5f, 2.6f * u);
	size_t i = 0;
	while (i < symbol.size()) {
		if (symbol.compare(i, 5, "tahan") == 0) {
			i += 5;
			WCText(dc, "tahan", x, cy, 0.85f * u, WC_INK, false);
			x += 46.0f * u + 4.0f * u;
			continue;
		}
		if (symbol.compare(i, 4, "dpad") == 0) {
			i += 4;
			WCText(dc, "D-PAD", x, cy, 0.85f * u, WC_INK, false);
			x += 44.0f * u + 4.0f * u;
			continue;
		}
		if (symbol.compare(i, 6, "analog") == 0) {
			i += 6;
			WCText(dc, "analog", x, cy, 0.85f * u, WC_INK, false);
			x += 52.0f * u + 4.0f * u;
			continue;
		}
		const char c = symbol[i++];
		const float top = cy - box * 0.5f;
		switch (c) {
		case 'S':
			WCFill(dc, WC_INK, Bounds(x, top, box, t));
			WCFill(dc, WC_INK, Bounds(x, top + box - t, box, t));
			WCFill(dc, WC_INK, Bounds(x, top, t, box));
			WCFill(dc, WC_INK, Bounds(x + box - t, top, t, box));
			x += box + 4.0f * u;
			break;
		case 'X':
			for (int s = 0; s <= 8; s++) {
				const float f = (float)s / 8.0f;
				WCFill(dc, WC_INK, Bounds(x + f * (box - t), top + f * (box - t), t, t));
				WCFill(dc, WC_INK, Bounds(x + f * (box - t), top + (1.0f - f) * (box - t), t, t));
			}
			x += box + 4.0f * u;
			break;
		case 'T':
			WCFill(dc, WC_INK, Bounds(x, top + box - t, box, t));
			for (int s = 0; s <= 8; s++) {
				const float f = (float)s / 8.0f;
				WCFill(dc, WC_INK, Bounds(x + box * 0.5f - f * box * 0.5f - t * 0.5f, top + f * (box - t), t, t));
				WCFill(dc, WC_INK, Bounds(x + box * 0.5f + f * box * 0.5f - t * 0.5f, top + f * (box - t), t, t));
			}
			x += box + 4.0f * u;
			break;
		case 'O':
			WCDisc(dc, x + box * 0.5f, cy, box * 0.5f, WC_INK);
			WCDisc(dc, x + box * 0.5f, cy, box * 0.5f - t, WC_BADGE);
			x += box + 4.0f * u;
			break;
		case '<': case '^': {
			// D-pad direction chevron (Guitar Hero Green/Red frets).
			for (int s2 = 0; s2 <= 8; s2++) {
				const float f = (float)s2 / 8.0f;
				const float d = std::fabs(f - 0.5f) * 2.0f;  // 1 at ends, 0 mid
				if (c == '<') {
					WCFill(dc, WC_INK, Bounds(x + d * (box - t), top + f * (box - t), t, t));
				} else {
					WCFill(dc, WC_INK, Bounds(x + f * (box - t), top + d * (box - t), t, t));
				}
			}
			x += box + 4.0f * u;
			break;
		}
		case '+':
			WCFill(dc, WC_INK, Bounds(x, cy - t * 0.5f, 13.0f * u, t));
			WCFill(dc, WC_INK, Bounds(x + 6.5f * u - t * 0.5f, cy - 6.5f * u, t, 13.0f * u));
			x += 13.0f * u + 4.0f * u;
			break;
		case ' ':
			x += 6.0f * u + 4.0f * u;
			break;
		default: {  // L, R
			WCText(dc, std::string(1, c), x + 6.5f * u, cy, 0.9f * u, WC_INK, true);
			x += 13.0f * u + 4.0f * u;
			break;
		}
		}
	}
}

struct SpecialCustomEntry {
	const char *art;
	const char *symbol;
	bool *show;
	const char *art2 = nullptr;  // second layer (analog base + nub)
	GamepadArtTexture tex2;
	GamepadArtTexture tex;
	Bounds card = Bounds(0.0f, 0.0f, 0.0f, 0.0f);
};

class SpecialCustomView : public UI::ViewGroup {
public:
	SpecialCustomView(std::vector<SpecialCustomEntry> entries, const char *subtitle, std::function<void()> onBack, UI::LayoutParams *layoutParams)
		: UI::ViewGroup(layoutParams), entries_(std::move(entries)), subtitle_(subtitle), onBack_(std::move(onBack)) {
	}

	void Measure(const UIContext &dc, UI::MeasureSpec horiz, UI::MeasureSpec vert) override {
		UI::MeasureBySpec(layoutParams_->width, 0.0f, horiz, &measuredWidth_);
		UI::MeasureBySpec(layoutParams_->height, 0.0f, vert, &measuredHeight_);
	}

	void Layout() override {
	}

	bool Touch(const TouchInput &input) override {
		if (input.flags & TouchInputFlags::DOWN) {
			if (back_.Contains(input.x, input.y)) {
				if (onBack_) {
					onBack_();
				}
				return true;
			}
			for (auto &entry : entries_) {
				if (entry.card.Contains(input.x, input.y)) {
					*entry.show = !*entry.show;
					return true;
				}
			}
		}
		return true;
	}

	void Draw(UIContext &dc) override {
		const float W = bounds_.w;
		const float H = bounds_.h;
		const float k = std::min(1.1f, std::max(0.7f, H / 480.0f));
		const float margin = std::max(14.0f * k, W * 0.02f);
		for (auto &entry : entries_) {
			PreloadCachedTouchArtTexture(dc.GetDrawContext(), entry.art);
			if (entry.art2) {
				PreloadCachedTouchArtTexture(dc.GetDrawContext(), entry.art2);
			}
		}
		WCFill(dc, WC_BG, bounds_);

		// Header: back button + title + subtitle (preview).
		const float headerH = H * 0.13f;
		back_ = Bounds(bounds_.x + margin, bounds_.y + H * 0.025f, 64.0f * k, headerH * 0.72f);
		dc.Draw()->DrawRoundRect(back_, 14.0f * k, WC_PANEL, RoundRectStyle::Filled);
		dc.Draw()->DrawRoundRect(back_, 14.0f * k, WC_BORDER, RoundRectStyle::OutlineThin);
		WCText(dc, "<", back_.centerX(), back_.centerY(), 1.3f * k, WC_TEXT, true);
		WCText(dc, "Kustomisasi Khusus", back_.x2() + 18.0f * k, bounds_.y + H * 0.055f, 1.5f * k, WC_TEXT, false);
		WCText(dc, subtitle_, back_.x2() + 18.0f * k, bounds_.y + H * 0.105f, 0.85f * k, WC_MUTED, false);

		// Card grid: 4 columns landscape (preview), 2 portrait.
		const int cols = W > H ? 4 : 2;
		const int rows = (int)((entries_.size() + cols - 1) / cols);
		const float gridY = bounds_.y + headerH + 8.0f * k;
		const float gridH = bounds_.y2() - margin - gridY;
		const float gap = 12.0f * k;
		const float cardW = (W - margin * 2.0f - gap * (cols - 1)) / cols;
		const float cardH = (gridH - gap * (rows - 1)) / rows;
		for (size_t idx = 0; idx < entries_.size(); idx++) {
			SpecialCustomEntry &entry = entries_[idx];
			const int col = (int)idx % cols;
			const int row = (int)idx / cols;
			entry.card = Bounds(bounds_.x + margin + col * (cardW + gap), gridY + row * (cardH + gap), cardW, cardH);
			const Bounds &card = entry.card;
			dc.Draw()->DrawRoundRect(card, 16.0f * k, WC_PANEL, RoundRectStyle::Filled);
			dc.Draw()->DrawRoundRect(card, 16.0f * k, WC_BORDER, RoundRectStyle::OutlineThin);

			// Icon left, full circle art exactly as in-game.
			const float icon = std::min(card.h * 0.8f, card.w * 0.44f);
			const float iconCx = card.x + 14.0f * k + icon * 0.5f;
			entry.tex.Draw(dc, entry.art, iconCx, card.centerY(), icon, icon, 0xFFFFFFFF);
			if (entry.art2) {
				entry.tex2.Draw(dc, entry.art2, iconCx, card.centerY(), icon, icon, 0xFFFFFFFF);
			}

			// Symbol pill, top area right of the icon.
			const float pillX = card.x + 22.0f * k + icon;
			const float pillAvail = card.x2() - 12.0f * k - pillX;
			float u = 1.15f * k;
			const float symW = WCSymbolWidth(entry.symbol, u);
			if (symW + 26.0f * k > pillAvail && symW > 0.0f) {
				u *= std::max(0.4f, (pillAvail - 26.0f * k) / symW);
			}
			const float pillW = WCSymbolWidth(entry.symbol, u) + 26.0f * k;
			const float pillH = 34.0f * k;
			const Bounds pill(pillX, card.y + card.h * 0.16f, pillW, pillH);
			dc.Draw()->DrawRoundRect(pill, pillH * 0.5f, WC_BADGE, RoundRectStyle::Filled);
			WCDrawSymbol(dc, entry.symbol, pill.x + 13.0f * k, pill.centerY(), u);

			// Toggle switch, bottom right (preview).
			const float swW = 58.0f * k;
			const float swH = 32.0f * k;
			const Bounds sw(card.x2() - 14.0f * k - swW, card.y2() - 14.0f * k - swH, swW, swH);
			dc.Draw()->DrawRoundRect(sw, swH * 0.5f, *entry.show ? WC_ON : WC_OFF, RoundRectStyle::Filled);
			const float knobR = swH * 0.5f - 3.0f * k;
			WCDisc(dc, *entry.show ? sw.x2() - swH * 0.5f : sw.x + swH * 0.5f, sw.centerY(), knobR, WC_TEXT);
		}
	}

private:
	std::vector<SpecialCustomEntry> entries_;
	const char *subtitle_;
	std::function<void()> onBack_;
	Bounds back_ = Bounds(0.0f, 0.0f, 0.0f, 0.0f);
};

}  // namespace

void SpecialLayout2CustomScreen::CreateViews() {
	using namespace UI;
	TouchControlConfig &touch = layoutSlot_ == 2
		? g_Config.GetTouchControlsConfig2(GetDeviceOrientation())
		: g_Config.GetTouchControlsConfig(GetDeviceOrientation());
	// Preview order per game: combos/frets first, then Square,
	// Cross, Triangle, Circle (only the face buttons that are not
	// doubled by a fret - Guitar Hero keeps Square/Cross only).
	std::vector<SpecialCustomEntry> entries;
	const char *subtitle = "Layout 2";
	const std::string discId = g_paramSFO.IsValid() ? g_paramSFO.GetValueString("DISC_ID") : std::string();
	const bool ffType0 = discId == "NPJH50443" || discId == "NPJH50444" || discId == "ULJM05900" || discId == "ULJM05901";
	if (ffType0) {
		subtitle = "Final Fantasy Type-0 - Layout 2";
		entries = {
			{ "ff_ui/COMBO_LR.png", "L+R", &touch.touchFFComboLR.show },
			{ "orig_ui/BUTTON_SQUARE.png", "S", &touch.bShowTouchSquare },
			{ "orig_ui/BUTTON_X.png", "X", &touch.bShowTouchCross },
			{ "orig_ui/BUTTON_TRIANGLE.png", "T", &touch.bShowTouchTriangle },
			{ "orig_ui/BUTTON_O.png", "O", &touch.bShowTouchCircle },
			{ "orig_ui/BUTTON_L.png", "L", &touch.touchLKey.show },
			{ "orig_ui/BUTTON_R.png", "R", &touch.touchRKey.show },
			{ "orig_ui/STICK_BASE.png", "analog", &touch.touchAnalogStick.show, "orig_ui/STICK_NUB.png" },
		};
	} else if (IsGodOfWarGame()) {
		subtitle = "God of War - Layout 2";
		entries = {
			{ "gow2_ui/EVADE.png", "L+R", &touch.touchGoWEvade.show },
			{ "gow2_ui/HYPERION.png", "L+O", &touch.touchGoWHyperion.show },
			{ "gow2_ui/CYCLONE.png", "L+S", &touch.touchGoWCyclone.show },
			{ "gow2_ui/TARTARUS.png", "L+T", &touch.touchGoWTartarus.show },
			{ "gow2_ui/LIGHT.png", "S", &touch.bShowTouchSquare },
			{ "gow2_ui/JUMP.png", "X", &touch.bShowTouchCross },
			{ "gow2_ui/HEAVY.png", "T", &touch.bShowTouchTriangle },
			{ "gow2_ui/GRAB.png", "O", &touch.bShowTouchCircle },
			{ "gow2_ui/BLOCK.png", "L", &touch.touchLKey.show },
			{ "gow2_ui/THERA.png", "R", &touch.touchRKey.show },
			{ "orig_ui/STICK_BASE.png", "analog", &touch.touchAnalogStick.show, "orig_ui/STICK_NUB.png" },
		};
	} else if (IsTekken6Game()) {
		subtitle = "Tekken 6 - Layout 2";
		entries = {
			{ "tekken6_ui/COMBO1.png", "S+T", &touch.touchTekken6Combo1.show },
			{ "tekken6_ui/COMBO2.png", "X+O", &touch.touchTekken6Combo2.show },
			{ "tekken6_ui/COMBO3.png", "S+X", &touch.touchTekken6Combo3.show },
			{ "tekken6_ui/COMBO4.png", "T+O", &touch.touchTekken6Combo4.show },
			{ "tekken6_ui/SQUARE.png", "S", &touch.bShowTouchSquare },
			{ "tekken6_ui/CROSS.png", "X", &touch.bShowTouchCross },
			{ "tekken6_ui/TRIANGLE.png", "T", &touch.bShowTouchTriangle },
			{ "tekken6_ui/CIRCLE.png", "O", &touch.bShowTouchCircle },
			{ "orig_ui/BUTTON_L.png", "L", &touch.touchLKey.show },
			{ "orig_ui/BUTTON_R.png", "R", &touch.touchRKey.show },
			{ "orig_ui/STICK_BASE.png", "analog", &touch.touchAnalogStick.show, "orig_ui/STICK_NUB.png" },
		};
	} else if (IsGuitarHeroGame()) {
		subtitle = "Guitar Hero - Layout 2";
		entries = {
			{ "guitarhero_ui/GREEN.png", "dpad<", &touch.touchGuitarHeroGreen.show },
			{ "guitarhero_ui/RED.png", "dpad^", &touch.touchGuitarHeroRed.show },
			{ "guitarhero_ui/YELLOW.png", "T", &touch.touchGuitarHeroYellow.show },
			{ "guitarhero_ui/BLUE.png", "O", &touch.touchGuitarHeroBlue.show },
			{ "guitarhero_ui/ORANGE.png", "R", &touch.touchGuitarHeroOrange.show },
			{ "orig_ui/BUTTON_SQUARE.png", "S", &touch.bShowTouchSquare },
			{ "orig_ui/BUTTON_X.png", "X", &touch.bShowTouchCross },
			{ "orig_ui/BUTTON_L.png", "L", &touch.touchLKey.show },
			{ "orig_ui/BUTTON_R.png", "R", &touch.touchRKey.show },
			{ "orig_ui/STICK_BASE.png", "analog", &touch.touchAnalogStick.show, "orig_ui/STICK_NUB.png" },
		};
	} else {
		// The Warriors (owner preview order, L/R/analog appended).
		subtitle = "The Warriors - Layout 2";
		entries = {
			{ "warriors_ui/DIVE.png", "L+S", &touch.touchWarriorsDive.show },
			{ "warriors_ui/STRONG.png", "S+X", &touch.touchWarriorsStrong.show },
			{ "warriors_ui/HOLD_CIRCLE.png", "O tahan", &touch.touchWarriorsHoldCircle.show },
			{ "warriors_ui/RAGE.png", "L+R", &touch.touchWarriorsRage.show },
			{ "warriors_ui/SHOULDER.png", "L+X", &touch.touchWarriorsShoulder.show },
			{ "warriors_ui/SPRAY.png", "T+O", &touch.touchWarriorsSpray.show },
			{ "warriors_ui/GRAPPLE.png", "X+O", &touch.touchWarriorsGrapple.show },
			{ "warriors_ui/SQUARE_SQUARE_CROSS.png", "SSX", &touch.touchWarriorsSquareSquareCross.show },
			{ "orig_ui/BUTTON_SQUARE.png", "S", &touch.bShowTouchSquare },
			{ "orig_ui/BUTTON_X.png", "X", &touch.bShowTouchCross },
			{ "orig_ui/BUTTON_TRIANGLE.png", "T", &touch.bShowTouchTriangle },
			{ "orig_ui/BUTTON_O.png", "O", &touch.bShowTouchCircle },
			{ "orig_ui/BUTTON_L.png", "L", &touch.touchLKey.show },
			{ "orig_ui/BUTTON_R.png", "R", &touch.touchRKey.show },
			{ "orig_ui/STICK_BASE.png", "analog", &touch.touchAnalogStick.show, "orig_ui/STICK_NUB.png" },
		};
	}
	root_ = new SpecialCustomView(std::move(entries), subtitle,
		[this]() {
			UI::EventParams e{};
			OnBack(e);
		},
		new LayoutParams(FILL_PARENT, FILL_PARENT));
}

void SpecialLayout2CustomScreen::resized() {
	UIBaseDialogScreen::resized();
	RecreateViews();
}

void SpecialLayout2CustomScreen::onFinish(DialogResult reason) {
	g_Config.Save("SpecialLayout2CustomScreen::onFinish");
	UIBaseDialogScreen::onFinish(reason);
}

ViewLayoutMode SpecialLayout2CustomScreen::LayoutMode() const {
	return TouchControlsLayoutMode();
}
