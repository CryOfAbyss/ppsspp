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

// PPSSPP Classic fork: layout editor for the MC L.A. Remix custom
// touch overlay. See MCLALayoutEditor.h. The screen is modelled on the
// stock TouchControlLayoutScreen: a sidebar with the editing modes on
// the left and a live preview of the buttons on the right. Unlike the
// stock editor, dragging is driven by the preview view itself (the
// buttons are inert in edit mode), and every change is written to the
// overlay's layout store immediately; the store file is saved when
// leaving the screen (and on Reset).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "Common/Data/Text/I18n.h"
#include "Common/Log.h"
#include "Common/System/Display.h"
#include "Common/Math/math_util.h"
#include "Common/UI/Context.h"
#include "Common/UI/ScreenManager.h"
#include "Common/UI/ScrollView.h"
#include "Common/UI/TabHolder.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"

#include "UI/MCLALayoutEditor.h"
#include "UI/MCLAOverlay.h"

// PPSSPP Classic fork: the preview area. An AnchorLayout sized to the
// pillarboxed 16:9 game area; it owns the group's buttons (created
// lazily once its bounds are known, like ControlLayoutView in the
// stock editor) and implements Move / Resize / Customize by hit-testing
// and dragging them directly.
class MCLAEditAreaView : public UI::AnchorLayout {
public:
	MCLAEditAreaView(MCLALayoutGroup group, UI::LayoutParams *layoutParams)
		: UI::AnchorLayout(layoutParams), group_(group) {
		SetClip(true);
	}

	void CreateButtons();
	bool HasCreatedButtons() const { return created_; }

	bool Touch(const TouchInput &input) override;
	void Draw(UIContext &dc) override;

	// Editing state, driven by the screen's sidebar.
	int mode_ = 0;  // 0 = Move, 1 = Resize, 2 = Customize
	bool snap_ = false;
	int gridSize_ = 32;

private:
	MCLAButton *PickButton(float x, float y);
	void SyncToStore(MCLAButton *button);

	MCLALayoutGroup group_;
	std::vector<MCLAButton *> buttons_;
	bool created_ = false;

	// Drag state (single-touch editing, like the stock editor).
	MCLAButton *drag_ = nullptr;
	float startDragX_ = 0.0f;
	float startDragY_ = 0.0f;
	float startCenterX_ = 0.0f;  // layout-params coords (relative center)
	float startCenterY_ = 0.0f;
	float startScale_ = 1.0f;
};

void MCLAEditAreaView::CreateButtons() {
	const Bounds &bounds = GetBounds();
	if (bounds.w == 0.0f || bounds.h == 0.0f) {
		// Layout hasn't happened yet, return. The screen's update()
		// calls us again, like TouchControlLayoutScreen does.
		return;
	}

	int count = 0;
	const MCLAButtonDef *defs = GetMCLAButtonDefs(group_, count);
	for (int i = 0; i < count; i++) {
		const MCLAButtonDef &def = defs[i];
		// PPSSPP Classic fork: every def is editable, including the
		// gear (pause) and layout-switch buttons - the overlay applies
		// their stored overrides (position / scale / hidden) exactly
		// like it does for the game buttons.
		MCLALayoutOverride ov;
		const bool hasOverride = MCLAGetOverride(group_, def.key, ov);
		float defaultCx = def.x, defaultCy = def.y;
		MCLADefaultCenter(group_, def, (float)g_display.dp_xres, (float)g_display.dp_yres, defaultCx, defaultCy);  // full display, so editor fractions == in-game == stock
		const bool snapToDefault = hasOverride && (def.role == MCLARole::FastForward || !std::strcmp(def.key, "MCLA start") || !std::strcmp(def.key, "MCLA menu start") || ((def.role == MCLARole::Gear || def.role == MCLARole::LayoutToggle) && std::abs(ov.x - def.x) < 0.03f && std::abs(ov.y - def.y) < 0.03f));
		const float cx = (hasOverride && !snapToDefault) ? ov.x : defaultCx;
		const float cy = (hasOverride && !snapToDefault) ? ov.y : defaultCy;
		auto *params = new UI::AnchorLayoutParams(cx * bounds.w, cy * bounds.h, UI::NONE, UI::NONE, UI::Centering::Both);
		// No ControlMapper: in edit mode the buttons never send input.
		MCLAButton *button = CreateMCLAButton(def, nullptr, params);
		button->SetEditMode(true);
		button->SetSizeScale((hasOverride && !snapToDefault) ? ov.scale : 1.0f);
		button->SetEditHidden(hasOverride ? ov.hidden : def.hiddenByDefault);
		Add(button);
		buttons_.push_back(button);
	}
	created_ = true;
}

MCLAButton *MCLAEditAreaView::PickButton(float x, float y) {
	// Later buttons draw on top of earlier ones, so test in reverse.
	for (size_t i = buttons_.size(); i-- > 0; ) {
		if (buttons_[i]->GetBounds().Contains(x, y)) {
			return buttons_[i];
		}
	}
	return nullptr;
}

void MCLAEditAreaView::SyncToStore(MCLAButton *button) {
	const Bounds &bounds = GetBounds();
	if (bounds.w <= 0.0f || bounds.h <= 0.0f || !button->Def()) {
		return;
	}
	const auto *params = button->GetLayoutParams()->As<UI::AnchorLayoutParams>();
	MCLALayoutOverride ov;
	ov.x = params->left / bounds.w;
	ov.y = params->top / bounds.h;
	ov.scale = button->GetSizeScale();
	ov.hidden = button->EditHidden();
	MCLASetOverride(group_, button->Def()->key, ov);
}

bool MCLAEditAreaView::Touch(const TouchInput &input) {
	using namespace UI;

	const Bounds &bounds = GetBounds();

	if (input.flags & TouchInputFlags::DOWN) {
		MCLAButton *picked = PickButton(input.x, input.y);
		if (picked) {
			if (mode_ == 2) {
				// Customize: a tap toggles the button's hidden flag.
				// Hidden buttons are drawn at 25% alpha in the editor,
				// so they stay tappable to bring them back.
				picked->SetEditHidden(!picked->EditHidden());
				SyncToStore(picked);
			} else {
				drag_ = picked;
				startDragX_ = input.x;
				startDragY_ = input.y;
				const auto *params = picked->GetLayoutParams()->As<AnchorLayoutParams>();
				startCenterX_ = params->left;
				startCenterY_ = params->top;
				startScale_ = picked->GetSizeScale();
			}
		}
	}
	if ((input.flags & TouchInputFlags::MOVE) && drag_ && bounds.w > 0.0f && bounds.h > 0.0f) {
		if (mode_ == 0) {
			float newX = startCenterX_ + (input.x - startDragX_);
			float newY = startCenterY_ + (input.y - startDragY_);
			if (snap_) {
				// Mirror the stock editor: snap relative to the
				// center of the area.
				newX -= fmod(newX - bounds.w * 0.5f, (float)gridSize_);
				newY -= fmod(newY - bounds.h * 0.5f, (float)gridSize_);
			}
			newX = clamp_value(newX, 0.0f, bounds.w);
			newY = clamp_value(newY, 0.0f, bounds.h);
			drag_->ReplaceLayoutParams(new AnchorLayoutParams(newX, newY, NONE, NONE, Centering::Both));
		} else if (mode_ == 1) {
			// Resize: vertical drag only (the stock editor also maps
			// horizontal drag to cluster spacing, which our buttons
			// don't have). Dragging up grows the button.
			const float diffY = -(input.y - startDragY_);
			float newScale = startScale_ + diffY * 0.02f;
			if (snap_) {
				newScale = std::round(newScale / 0.25f) * 0.25f;
			}
			drag_->SetSizeScale(clamp_value(newScale, 0.5f, 2.5f));
		}
	}
	if ((input.flags & TouchInputFlags::UP) && drag_) {
		SyncToStore(drag_);
		drag_ = nullptr;
	}
	// Swallow all touches over the preview, like ControlLayoutView.
	return true;
}

void MCLAEditAreaView::Draw(UIContext &dc) {
	using namespace UI;
	// Dark backdrop for the game area (the paused game shows around it).
	dc.FillRect(Drawable(0xE0121216), bounds_);
	if (snap_ && gridSize_ > 0) {
		// Grid overlay, drawn the same way as the stock editor's
		// SnapGrid view.
		dc.Flush();
		dc.BeginNoTex();
		const uint32_t col = 0x3FFFFFFF;
		for (float x = bounds_.x + (float)gridSize_; x < bounds_.x2(); x += (float)gridSize_) {
			dc.Draw()->vLine(x, bounds_.y, bounds_.y2(), col);
		}
		for (float y = bounds_.y + (float)gridSize_; y < bounds_.y2(); y += (float)gridSize_) {
			dc.Draw()->hLine(bounds_.x, y, bounds_.x2(), col);
		}
		dc.Flush();
		dc.Begin();
	}
	UI::AnchorLayout::Draw(dc);
}

MCLALayoutEditorScreen::MCLALayoutEditorScreen(const Path &gamePath, MCLALayoutGroup group)
	: UIBaseDialogScreen(gamePath), group_(group) {
	snapToGrid_ = MCLAGetEditorSnap();
	gridSize_ = MCLAGetEditorGridSize();
	// Only the documented cycle values are used.
	if (gridSize_ != 8 && gridSize_ != 16 && gridSize_ != 32 && gridSize_ != 64) {
		gridSize_ = 32;
	}
}

std::string MCLALayoutEditorScreen::GridChoiceText() const {
	char text[32];
	snprintf(text, sizeof(text), "Grid size: %d", gridSize_);
	return text;
}

void MCLALayoutEditorScreen::SaveNow() {
	MCLASetEditorPrefs(snapToGrid_, gridSize_);
	MCLASaveLayoutStore();
}

void MCLALayoutEditorScreen::OnReset() {
	// Stock resets immediately (after its own confirm popup); clear
	// this group's overrides, persist, and rebuild with the defaults.
	MCLAClearGroupOverrides(group_);
	SaveNow();
	RecreateViews();
}

void MCLALayoutEditorScreen::onFinish(DialogResult reason) {
	UIBaseDialogScreen::onFinish(reason);
	NOTICE_LOG(Log::System, "[UI] Special-UI editor closed: MC L.A. Remix");
	// Same pattern as TouchControlLayoutScreen::onFinish saving the
	// config: persist whatever the session changed, however we exit.
	SaveNow();
}

void MCLALayoutEditorScreen::update() {
	UIBaseDialogScreen::update();

	if (!areaView_) {
		return;
	}
	// Create the buttons once the preview has real bounds, and keep
	// the sidebar state mirrored into it.
	if (!areaView_->HasCreatedButtons()) {
		areaView_->CreateButtons();
	}
	areaView_->snap_ = snapToGrid_;
	areaView_->gridSize_ = gridSize_;
	if (modeStrip_) {
		areaView_->mode_ = modeStrip_->GetSelection();
	}
}

void MCLALayoutEditorScreen::CreateViews() {
	using namespace UI;

	const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());

	auto di = GetI18NCategory(I18NCat::DIALOG);

	const float leftColumnWidth = 200.0f;

	auto rootLayout = new LinearLayout(ORIENT_HORIZONTAL, new LayoutParams(FILL_PARENT, FILL_PARENT));
	rootLayout->SetSpacing(0.0f);
	root_ = rootLayout;

	ScrollView *leftColumnScroll = root_->Add(new ScrollView(ORIENT_VERTICAL, new LinearLayoutParams(leftColumnWidth, FILL_PARENT)));
	leftColumnScroll->SetAlignOpposite(true);

	ChoiceGroupList *leftColumn = leftColumnScroll->Add(new ChoiceGroupList());
	// More compact spacing since this is not a full settings view.
	leftColumn->SetSpacing(12.0f);

	modeStrip_ = new ChoiceStrip(ORIENT_VERTICAL);
	modeStrip_->AddChoice(di->T("Move"), ImageID("I_MOVE"));
	modeStrip_->AddChoice(di->T("Resize"), ImageID("I_RESIZE"));
	modeStrip_->AddChoice("Customize", ImageID("I_GEAR"));
	modeStrip_->SetSelection(0, false);
	modeStrip_->SetRoundCorners();
	leftColumn->Add(modeStrip_);

	ChoiceGroup *gridControls = leftColumn->Add(new ChoiceGroup());
	gridControls->Add(new CheckBox(&snapToGrid_, "Snap to grid"));
	gridChoice_ = gridControls->Add(new Choice(GridChoiceText()));
	gridChoice_->OnClick.Add([this](UI::EventParams &e) {
		// Cycle 8 -> 16 -> 32 -> 64 -> 8.
		gridSize_ = gridSize_ >= 64 ? 8 : gridSize_ * 2;
		gridChoice_->SetText(GridChoiceText());
	});
	gridChoice_->SetEnabledPtr(&snapToGrid_);

	leftColumn->Add(new Choice(di->T("Reset")))->OnClick.Add([this](UI::EventParams &e) {
		OnReset();
	});
	leftColumn->Add(new Choice(di->T("Back"), ImageID("I_CHEVRON_LEFT")))->OnClick.Add([this](UI::EventParams &e) {
		SaveNow();
		OnBack(e);
	});

	leftColumn->SetRoundCorners();
	leftColumnScroll->SetShadows(false);

	LinearLayout *rightColumn = root_->Add(new LinearLayout(ORIENT_VERTICAL, new LinearLayoutParams(1.0f, Margins(0.0f, 12.0f, 12.0f, 12.0f))));
	rightColumn->Add(new TextView(group_ == MCLALayoutGroup::Race ? "MC L.A. Remix - RACE layout" : "MC L.A. Remix - MENU layout"))->SetTextSize(TextSize::Small);

	// Pillarbox the preview to the game's 16:9 area inside the space
	// the right column will get.
	const float availW = std::max(1.0f, bounds.w - leftColumnWidth - 12.0f);
	const float availH = std::max(1.0f, bounds.h - 24.0f - 24.0f);
	float gameW = std::min(availW, availH * (16.0f / 9.0f));
	float gameH = gameW * (9.0f / 16.0f);

	rightColumn->Add(new Spacer(new LinearLayoutParams(1.0f)));
	areaView_ = rightColumn->Add(new MCLAEditAreaView(group_, new LinearLayoutParams(gameW, gameH, 0.0f, Gravity::G_HCENTER)));
	rightColumn->Add(new Spacer(new LinearLayoutParams(1.0f)));

	areaView_->mode_ = 0;
	areaView_->snap_ = snapToGrid_;
	areaView_->gridSize_ = gridSize_;
}
