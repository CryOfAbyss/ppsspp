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
#include <deque>
#include <functional>
#include <memory>
#include <vector>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Render/DrawBuffer.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/Data/Text/I18n.h"
#include "Common/Math/math_util.h"
#include "Common/System/Display.h"
#include "Common/UI/Context.h"
#include "Common/UI/PopupScreens.h"
#include "Common/UI/ScreenManager.h"

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/ELF/ParamSFO.h"
#include "GPU/Common/PresentationCommon.h"
#include "UI/GamepadEmu.h"
#include "UI/GOWOverlay.h"  // IsGodOfWarGame()
#include "UI/MCLAOverlay.h"  // IsMCLARemixGame() + racing Layout 2 editor
#include "UI/JU2Overlay.h"  // IsJuiced2Game()
#include "UI/JEOverlay.h"  // IsJuicedEliminatorGame()
#include "UI/SROverlay.h"
#include "UI/GTOverlay.h"  // IsSegaRallyGame()
#include "UI/TouchControlLayoutScreen.h"
#include "UI/TouchControlVisibilityScreen.h"

static float layoutAreaScale = 1.0f;

// PPSSPP Classic fork: Final Fantasy Type-0 detection for the Layout 2
// editor preview - same DISC_ID set as EmuScreen's IsFFType0Game()
// (English Patched v2 merged NPJH50443/50444, plus the Japanese
// ULJM05900/05901 discs it is built from). Keep the two in sync.
static bool IsFFType0GameForEditor() {
	if (!g_paramSFO.IsValid()) return false;
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "NPJH50443" || id == "NPJH50444" || id == "ULJM05900" || id == "ULJM05901";
}

// PPSSPP Classic fork: which racing special UI (if any) the booted
// game uses as its Layout 2 pad. 0 = none, 1 = MCLA, 2 = Juiced 2,
// 3 = Juiced Eliminator, 4 = SEGA Rally Revo. Same detection as EmuScreen's pad choice,
// so the editor previews exactly the pad the game will show (on
// 32-bit ARM MCLA detection is off in-game and here alike).
static int RacingGameKind() {
	if (IsMCLARemixGame()) return 1;
	if (IsJuiced2Game()) return 2;
	if (IsJuicedEliminatorGame()) return 3;
	if (IsSegaRallyGame()) return 4;
	if (IsGranTurismoGame()) return 5;
	return 0;
}

static u32 GetButtonColor() {
	return g_Config.iTouchButtonStyle != 0 ? 0xFFFFFF : 0xc0b080;
}

class DragDropButton : public MultiTouchButton {
public:
	DragDropButton(ConfigTouchPos &pos, const char *key, ImageID bgImg, ImageID img, const Bounds &screenBounds)
	: MultiTouchButton(key, bgImg, bgImg, img, pos.scale, new UI::AnchorLayoutParams(pos.x * screenBounds.w, pos.y * screenBounds.h, UI::NONE, UI::NONE, UI::Centering::Both)),
		x_(pos.x), y_(pos.y), theScale_(pos.scale), screenBounds_(screenBounds) {
		scale_ = theScale_;
	}

	bool IsDownVisually() const override {
		// Don't want the button to enlarge and throw the user's perspective
		// of button size off whack. Also, the other purpose of IsDown is to prevent auto-hide,
		// but it's not relevant here.
		return false;
	};

	void Draw(UIContext &dc) override {
		scale_ = theScale_*layoutAreaScale; // Scale down just for rendering
		MultiTouchButton::Draw(dc);
		scale_ = theScale_/layoutAreaScale; // is this is needed?
	}

	virtual void SavePosition() {
		x_ = (bounds_.centerX() - screenBounds_.x) / screenBounds_.w;
		y_ = (bounds_.centerY() - screenBounds_.y) / screenBounds_.h;
		scale_ = theScale_;
	}

	virtual float GetScale() const { return theScale_; }
	virtual void SetScale(float s) { theScale_ = s; scale_ = s; }

	virtual float GetSpacing() const { return 1.0f; }
	virtual void SetSpacing(float s) { }

	virtual bool Contains(float x, float y) {
		const float thresholdFactor = 0.25f;
		const float thresholdW = thresholdFactor * bounds_.w;
		const float thresholdH = thresholdFactor * bounds_.h;

		Bounds tolerantBounds(bounds_.x - thresholdW * 0.5, bounds_.y - thresholdH * 0.5 , bounds_.w + thresholdW, bounds_.h + thresholdH);
		return tolerantBounds.Contains(x, y);
	}

protected:
	const Bounds &screenBounds_;
	float &theScale_;
	float &x_, &y_;
};

// PPSSPP Classic fork: the Dual Layout "UI" switch button as an
// editor item. It binds the ONE global g_Config.touchLayoutSwitchKey
// (not a layout profile), so it shows identically under Layout 1 and
// Layout 2 and drags/resizes through the same generic machinery as
// every other DragDropButton. Drawing prefers the owner's PNG art
// (the same texture the in-game button uses); while it loads, the
// stock round backdrop shows instead, at the pause button's geometry
// (the base class was given the pause button's round image).
class DragDropLayoutSwitchButton : public DragDropButton {
public:
	DragDropLayoutSwitchButton(ConfigTouchPos &pos, const char *key, ImageID bgImg, const Bounds &screenBounds)
		: DragDropButton(pos, key, bgImg, ImageID::invalid(), screenBounds) {
	}

	void Draw(UIContext &dc) override {
		if (!tex_) {
			// Shared touch-art cache, same texture the in-game
			// switch button uses, so the editor's preload (see
			// ControlLayoutView::Draw) has it decoded/uploaded
			// before the first preview frame instead of this
			// button starting its own decode on first draw.
			tex_ = GetCachedTouchArtTexture(dc.GetDrawContext(), "dual_ui/BUTTON_UI.png");
		}
		Draw::Texture *texture = tex_ ? tex_->GetTexture() : nullptr;
		if (!texture) {
			DragDropButton::Draw(dc);
			return;
		}
		// Same rendering scale-down as the other editor buttons:
		// content size from the base geometry, shrunk by
		// layoutAreaScale around the button's centre (the
		// PSPActionButtons idiom). ControlLayoutView::Draw has
		// already floored the gamepad opacity at 0.5 for the editor.
		float w = 0.0f, h = 0.0f;
		GetContentDimensions(dc, w, h);
		w *= layoutAreaScale;
		h *= layoutAreaScale;
		const float cx = bounds_.centerX();
		const float cy = bounds_.centerY();
		const uint32_t color = colorAlpha(0xFFFFFFFF, GamepadGetOpacity());
		dc.Flush();
		dc.GetDrawContext()->BindTexture(0, texture);
		dc.Draw()->Rect(cx - w * 0.5f, cy - h * 0.5f, w, h, color);
		dc.Flush();
		dc.RebindTexture();
	}

private:
	std::shared_ptr<ManagedTexture> tex_;
};

// PPSSPP Classic fork: a single action button or D-pad arm as its
// own editor control. It is bound to a scratch ConfigTouchPos seeded
// with the button's current effective position (its per-button entry
// when one is stored, else the cluster-derived position), so the
// real config entry is only written when the user actually drags or
// resizes this control and SavePosition runs - merely opening the
// editor changes nothing. Once stored, the entry makes the button
// independent of its cluster.
class IndividualButtonDragDrop : public DragDropButton {
public:
	IndividualButtonDragDrop(ConfigTouchPos &scratch, ConfigTouchPos &target, const char *key, ImageID bgImg, ImageID img, const Bounds &screenBounds)
		: DragDropButton(scratch, key, bgImg, img, screenBounds), target_(target) {
	}

	void SavePosition() override {
		DragDropButton::SavePosition();
		target_.x = x_;
		target_.y = y_;
		target_.scale = theScale_;
	}

private:
	ConfigTouchPos &target_;
};

// PPSSPP Classic fork: one racing Layout 2 button (MCLA / Juiced 2 /
// Juiced Eliminator) as an editor control. It wraps the game's real
// overlay button in edit mode, so the preview is drawn by the exact
// same code and art as in-game; this wrapper only adds the editor's
// drag/resize machinery (via DragDropButton) and writes the result
// back to the overlay's own layout store on SavePosition, which is
// what the in-game overlay reads. The scratch ConfigTouchPos carries
// centre fractions + size scale, seeded from the stored override or
// the def-table default, so merely opening the editor stores nothing.
template<typename Button>
class RacingDragDropButton : public DragDropButton {
public:
	RacingDragDropButton(ConfigTouchPos &scratch, const char *key, const Bounds &screenBounds,
			Button *button, float defW, float defH,
			std::function<void(float, float, float)> save)
		: DragDropButton(scratch, key, ImageID::invalid(), ImageID::invalid(), screenBounds),
			button_(button), defW_(defW), defH_(defH), save_(std::move(save)) {
		button_->SetEditMode(true);
	}
	~RacingDragDropButton() override {
		delete button_;
	}

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		(void)dc;
		w = defW_ * theScale_;
		h = defH_ * theScale_;
	}

	void Draw(UIContext &dc) override {
		// Same rendering scale-down as the other editor buttons: the
		// preview area is the screen shrunk by layoutAreaScale, so
		// the button is drawn that much smaller around its centre.
		const float w = defW_ * theScale_ * layoutAreaScale;
		const float h = defH_ * theScale_ * layoutAreaScale;
		button_->SetSizeScale(theScale_ * layoutAreaScale);
		button_->SetBounds(Bounds(bounds_.centerX() - w * 0.5f, bounds_.centerY() - h * 0.5f, w, h));
		button_->Draw(dc);
	}

	void SavePosition() override {
		DragDropButton::SavePosition();
		save_(x_, y_, theScale_);
	}

private:
	Button *button_;
	float defW_;
	float defH_;
	std::function<void(float, float, float)> save_;
};

class PSPActionButtons : public DragDropButton {
public:
	PSPActionButtons(ConfigTouchPos &pos, const char *key, float &spacing, const Bounds &screenBounds)
		: DragDropButton(pos, key, ImageID::invalid(), ImageID::invalid(), screenBounds), spacing_(spacing) {
		using namespace UI;
		roundId_ = g_Config.iTouchButtonStyle ? ImageID("I_ROUND_LINE") : ImageID("I_ROUND");
	};

	void setCircleVisibility(bool visible) {
		circleVisible_ = visible;
	}

	void setCrossVisibility(bool visible) {
		crossVisible_ = visible;
	}

	void setTriangleVisibility(bool visible) {
		triangleVisible_ = visible;
	}

	void setSquareVisibility(bool visible) {
		squareVisible_ = visible;
	}

	void Draw(UIContext &dc) override {
		// PPSSPP Classic fork: this control draws nothing. It is the
		// cluster handle for the action buttons' centre position and
		// spacing; the four face buttons themselves are drawn by
		// their individual controls (see
		// ControlLayoutView::CreateViews), which is also where they
		// are dragged and resized one by one. When this control drew
		// the glyphs as well - at the cluster offsets, ignoring any
		// per-button positions - every glyph appeared twice in the
		// preview, and a button moved individually left a ghost at
		// its cluster position. Same fix as the D-pad
		// (PSPDPadButtons).
	}

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(roundId_);
		const float imageW = image ? image->w : 0.0f;
		const float imageH = image ? image->h : 0.0f;

		w = (2.0f * baseActionButtonSpacing * spacing_) + imageW * scale_;
		h = (2.0f * baseActionButtonSpacing * spacing_) + imageH * scale_;
	}

	float GetSpacing() const override { return spacing_; }
	void SetSpacing(float s) override { spacing_ = s; }

	bool Contains(float x, float y) override {
		float xFac = 0.0f;
		float wFac = 0.0f;
		float yFac = 0.0f;
		float hFac = 0.0f;

		// Many cases sadly...
		if (circleVisible_ && !squareVisible_) {
			if (crossVisible_ || triangleVisible_) {
				xFac = 1.0f;
				wFac = -1.0f;
			} else {
				xFac = 2.0f;
				wFac = -2.0f;
				yFac = 1.0f;
				hFac = -2.0f;
			}
		} else if (!circleVisible_ && squareVisible_) {
			if (crossVisible_ || triangleVisible_) {
				wFac = -1.0f;
			} else {
				wFac = -2.0f;
				yFac = 1.0f;
				hFac = -2.0f;
			}
		} else if (circleVisible_ && squareVisible_ && !crossVisible_ && !triangleVisible_) {
			yFac = 1.0f;
			hFac = -2.0f;
		}

		// No else here is intentional
		if (crossVisible_ && !triangleVisible_) {
			if (circleVisible_ || squareVisible_) {
				yFac = 1.0f;
				hFac = -1.0f;
			} else {
				yFac = 2.0f;
				hFac = -2.0f;
				xFac = 1.0f;
				wFac = -2.0f;
			}
		} else if (!crossVisible_ && triangleVisible_) {
			if (circleVisible_ || squareVisible_) {
				hFac = -1.0f;
			} else {
				hFac = -2.0f;
				xFac = 1.0f;
				wFac = -2.0f;
			}
		} else if (!circleVisible_ && !squareVisible_ && crossVisible_ && triangleVisible_) {
			xFac = 1.0f;
			wFac = -2.0f;
		}

		const float thresholdFactor = 0.25f;
		const float thresholdW = thresholdFactor * bounds_.w;
		const float thresholdH = thresholdFactor * bounds_.h;

		float tolerantX = bounds_.x - thresholdW*0.5 + xFac*baseActionButtonSpacing*spacing_;
		float tolerantY = bounds_.y - thresholdH*0.5 + yFac*baseActionButtonSpacing*spacing_;
		float tolerantW = bounds_.w + thresholdW + wFac*baseActionButtonSpacing*spacing_;
		float tolerantH = bounds_.h + thresholdH + hFac*baseActionButtonSpacing*spacing_;

		Bounds tolerantBounds(tolerantX, tolerantY, tolerantW, tolerantH);
		return tolerantBounds.Contains(x, y);
	}

private:
	bool circleVisible_ = true, crossVisible_ = true, triangleVisible_ = true, squareVisible_ = true;

	ImageID roundId_ = ImageID::invalid();

	float &spacing_;
};

class PSPDPadButtons : public DragDropButton {
public:
	PSPDPadButtons(ConfigTouchPos &pos, const char *key, float &spacing, const Bounds &screenBounds)
		: DragDropButton(pos, key, ImageID::invalid(), ImageID::invalid(), screenBounds), spacing_(spacing) {
	}

	void Draw(UIContext &dc) override {
		// PPSSPP Classic fork: this control draws nothing. It is the
		// cluster handle for the D-pad's centre position and spacing;
		// the four arms themselves are drawn by their individual
		// controls (see ControlLayoutView::CreateViews), which is also
		// where they are dragged and resized one by one. When this
		// control drew the arms as well, every arm appeared twice in
		// the preview.
	}

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(ImageID("I_DIR"));
		w = 2.0f * D_pad_Radius * spacing_ + (image ? image->w : 0.0f) * scale_;
		h = w;
	};

	float GetSpacing() const override { return spacing_; }
	void SetSpacing(float s) override { spacing_ = s; }

private:
	float &spacing_;
};

class PSPStickDragDrop : public DragDropButton {
public:
	PSPStickDragDrop(ConfigTouchPos &pos, const char *key, ImageID bgImg, ImageID img, const Bounds &screenBounds, float &spacing)
		: DragDropButton(pos, key, bgImg, img, screenBounds), spacing_(spacing) {
	}

	void Draw(UIContext &dc) override {
		scale_ = theScale_ * layoutAreaScale;

		float opacity = GamepadGetOpacity();
		uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);

		const ImageID stickImage = g_Config.iTouchButtonStyle ? ImageID("I_STICK_LINE") : ImageID("I_STICK");
		const ImageID stickBg = g_Config.iTouchButtonStyle ? ImageID("I_STICK_BG_LINE") : ImageID("I_STICK_BG");

		// PPSSPP Classic fork: preview the same v3 stick art as
		// in-game, in the atlas rects; atlas fallback while loading.
		const uint32_t color = colorAlpha(0xFFFFFF, opacity);
		float bgW = 0.0f, bgH = 0.0f, headW = 0.0f, headH = 0.0f;
		dc.Draw()->GetAtlas()->measureImage(stickBg, &bgW, &bgH);
		dc.Draw()->GetAtlas()->measureImage(stickImage, &headW, &headH);
		if (!bgArt_.Draw(dc, "orig_ui/STICK_BASE.png", bounds_.centerX(), bounds_.centerY(), bgW * scale_, bgH * scale_, color)) {
			dc.Draw()->DrawImage(stickBg, bounds_.centerX(), bounds_.centerY(), scale_, colorBg, ALIGN_CENTER);
		}
		if (!headArt_.Draw(dc, "orig_ui/STICK_NUB.png", bounds_.centerX(), bounds_.centerY(), headW * scale_ * spacing_, headH * scale_ * spacing_, color)) {
			dc.Draw()->DrawImage(stickImage, bounds_.centerX(), bounds_.centerY(), scale_ * spacing_, colorBg, ALIGN_CENTER);
		}

		scale_ = theScale_ / layoutAreaScale;
	}

	float GetSpacing() const override { return spacing_ * 3; }
	void SetSpacing(float s) override {
		// In mapping spacing is clamped between 0.5 and 3.0 and passed to this method
		spacing_ = s/3;
	}

private:
	float &spacing_;
	GamepadArtTexture bgArt_;
	GamepadArtTexture headArt_;
};

class SnapGrid : public UI::View {
public:
	SnapGrid(int leftMargin, int rightMargin, int topMargin, int bottomMargin, u32 color)
		: UI::View(), x1(leftMargin), x2(rightMargin), y1(topMargin), y2(bottomMargin), col(color) {}

	void Draw(UIContext &dc) override {
		if (g_Config.bTouchSnapToGrid) {
			dc.Flush();
			dc.BeginNoTex();
			float xOffset = bounds_.x;
			float yOffset = bounds_.y;

			dc.Draw()->Rect((x1+x2)/2 + xOffset - g_display.pixel_in_dps_x, y1 + yOffset, 3.0f * g_display.pixel_in_dps_x, y2-y1, col);
			dc.Draw()->Rect(x1 + xOffset, (y1+y2)/2 + yOffset - g_display.pixel_in_dps_y, x2-x1, 3.0f * g_display.pixel_in_dps_y, col);

			for (int x = x1 + (x1+x2)/2 % g_Config.iTouchSnapGridSize; x < x2; x += g_Config.iTouchSnapGridSize)
				dc.Draw()->vLine(x + xOffset, y1 + yOffset, y2 + yOffset, col);
			for (int y = y1 + (y1+y2)/2 % g_Config.iTouchSnapGridSize; y < y2; y += g_Config.iTouchSnapGridSize)
				dc.Draw()->hLine(x1 + xOffset, y + yOffset, x2 + xOffset, col);

			dc.Flush();
			dc.Begin();
		}
	}

	std::string DescribeText() const override {
		return "";
	}

private:
	int x1, x2, y1, y2;
	u32 col;
};

class DragDropButton;

// PPSSPP Classic fork: the editor edits one of the two touch layout
// profiles; this picks the config block for the selected slot.
static TouchControlConfig &TouchConfigForSlot(int slot, DeviceOrientation orientation) {
	// PPSSPP Classic fork: Layout 2 khusus edits go to that game's
	// own store; a game without a special Layout 2 edits the global
	// Layout 2 profile and never a special game's (see Config.h).
	g_Config.iLayout2SpecialStore = IsTheWarriorsGame() ? 1
		: IsTekken6Game() ? 2
		: IsGuitarHeroGame() ? 3
		: IsGodOfWarGame() ? 4
		: IsFFType0GameForEditor() ? 5
		: 0;
	return slot == 2 ? g_Config.GetTouchControlsConfig2(orientation) : g_Config.GetTouchControlsConfig(orientation);
}

class ControlLayoutView : public UI::AnchorLayout {
public:
	ControlLayoutView(DeviceOrientation orientation, int layoutSlot, UI::LayoutParams *layoutParams)
		: UI::AnchorLayout(layoutParams), deviceOrientation_(orientation), layoutSlot_(layoutSlot) {
		SetClip(true);
	}

	bool Touch(const TouchInput &input) override;
	void CreateViews();
	void Draw(UIContext& ui) override;
	// PPSSPP Classic fork: re-derive the D-pad arm controls that
	// still follow the cluster after the combined D-pad control has
	// been dragged or resized (see ReseedDpadArms below).
	void ReseedDpadArms();
	// PPSSPP Classic fork: same for the action buttons - re-derive
	// the ones that still follow the cluster after the combined
	// action-button control has been dragged or resized.
	void ReseedActionButtons();
	bool HasCreatedViews() const {
		return !controls_.empty();
	}

	int mode_ = 0;

private:
	DragDropButton *getPickedControl(const int x, const int y);
	DragDropButton *pickedControl_ = nullptr;

	// PPSSPP Classic fork: the combined action-button cluster
	// handle and the four individual action button controls
	// (circle, cross, triangle, square), kept so a cluster
	// drag/resize can re-seed the buttons that follow it.
	PSPActionButtons *actionButtonsControl_ = nullptr;
	IndividualButtonDragDrop *actionButtonControls_[4] = {};

	// PPSSPP Classic fork: the combined D-pad cluster handle and the
	// four individual arm controls (right, down, left, up), kept so a
	// cluster drag/resize can re-seed the arms that follow it.
	PSPDPadButtons *dpadControl_ = nullptr;
	IndividualButtonDragDrop *dpadArmControls_[4] = {};

	std::vector<DragDropButton *> controls_;

	// PPSSPP Classic fork: scratch positions backing the individual
	// action button / D-pad arm controls (see
	// IndividualButtonDragDrop). Indices 0-3: circle, cross,
	// triangle, square. Indices 4-7: D-pad right, down, left, up.
	ConfigTouchPos individualScratch_[8];

	// PPSSPP Classic fork: scratch positions backing the Layout 2
	// special combo controls (FF Type-0 L+R; GoW Hyperion/Cyclone/
	// Tartarus), seeded with the stored position when one exists,
	// else the combo's built-in default spot - same seeding/
	// write-back rule as the individual buttons above, so merely
	// opening the editor stores nothing.
	ConfigTouchPos comboScratch_[8];

	// Touch down state for dragging
	float startObjectX_ = -1.0f;
	float startObjectY_ = -1.0f;
	float startDragX_ = -1.0f;
	float startDragY_ = -1.0f;
	float startScale_ = -1.0f;
	float startSpacing_ = -1.0f;

	DeviceOrientation deviceOrientation_;
	int layoutSlot_;
	// Which racing special UI this game uses as Layout 2 (0 =
	// none), resolved once so Draw can keep its art preloaded
	// while Layout 1 is being edited too.
	int racingKind_ = RacingGameKind();
	// Scratch positions backing the racing controls. A deque so the
	// references DragDropButton holds stay valid as controls are added.
	std::deque<ConfigTouchPos> racingScratch_;

	// PPSSPP Classic fork: build the racing Layout 2 editor controls
	// for one overlay (MCLA/JU2/JE share the same def/override/store
	// shape). Every def button of the selected group becomes a
	// draggable/resizable control showing the real in-game art,
	// seeded from its stored override or its in-game default centre;
	// saving writes the override back and persists the store file,
	// so the next in-game pad creation applies it. Hidden buttons
	// stay visible at edit-hidden alpha and keep their hidden flag.
	template<typename Def, typename Group, typename Override, typename Button>
	void CreateRacingViews(Group group,
			const Def *(*getDefs)(Group, int &),
			void (*defaultCenter)(Group, const Def &, float, float, float &, float &),
			bool (*getOverride)(Group, const char *, Override &),
			void (*setOverride)(Group, const char *, const Override &),
			void (*saveStore)(),
			Button *(*createButton)(const Def &, ControlMapper *, UI::LayoutParams *)) {
		const Bounds &bounds = GetBounds();
		// DefaultCenter derives some centres from stock pixel spots;
		// give it the un-shrunk screen size so the fractions it
		// returns match the in-game fractions.
		const float fullW = bounds.w / layoutAreaScale;
		const float fullH = bounds.h / layoutAreaScale;
		int count = 0;
		const Def *defs = getDefs(group, count);
		for (int i = 0; i < count; i++) {
			const Def &def = defs[i];
			Override ov;
			const bool hasOverride = getOverride(group, def.key, ov);
			float cx = def.x, cy = def.y;
			defaultCenter(group, def, fullW, fullH, cx, cy);
			racingScratch_.push_back(ConfigTouchPos());
			ConfigTouchPos &scratch = racingScratch_.back();
			scratch.x = hasOverride ? ov.x : cx;
			scratch.y = hasOverride ? ov.y : cy;
			scratch.scale = hasOverride ? ov.scale : 1.0f;
			scratch.show = true;
			const bool hidden = hasOverride ? ov.hidden : def.hiddenByDefault;
			Button *button = createButton(def, nullptr, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
			button->SetEditHidden(hidden);
			auto *control = new RacingDragDropButton<Button>(scratch, def.key, bounds, button, def.w, def.h,
				[group, &def, hidden, setOverride, saveStore](float x, float y, float scale) {
					Override out;
					out.x = x;
					out.y = y;
					out.scale = scale;
					out.hidden = hidden;
					setOverride(group, def.key, out);
					saveStore();
				});
			controls_.push_back(control);
		}
	}
};

static Point2D ClampTo(const Point2D &p, const Bounds &b) {
	return Point2D(clamp_value(p.x, b.x, b.x + b.w), clamp_value(p.y, b.y, b.y + b.h));
}

bool ControlLayoutView::Touch(const TouchInput &touch) {
	using namespace UI;

	if ((touch.flags & TouchInputFlags::MOVE) && pickedControl_ != nullptr) {
		if (mode_ == 0) {

			// Allow placing the control halfway outside the play area.
			Bounds validRange = this->GetBounds();
			// Control coordinates are relative inside the bounds.
			validRange.x = 0.0f;
			validRange.y = 0.0f;

			// TODO: Worth keeping?
			// This make sure the control is all inside the screen (commented out only half)
			// const Bounds &controlBounds = pickedControl_->GetBounds();
			//validRange.x += controlBounds.w * 0.5f;
			//validRange.w -= controlBounds.w;
			//validRange.y += controlBounds.h * 0.5f;
			//validRange.h -= controlBounds.h;

			Point2D newPos;
			newPos.x = startObjectX_ + (touch.x - startDragX_);
			newPos.y = startObjectY_ + (touch.y - startDragY_);
			if (g_Config.bTouchSnapToGrid) {
				newPos.x -= fmod(newPos.x - validRange.w/2, g_Config.iTouchSnapGridSize);
				newPos.y -= fmod(newPos.y - validRange.h/2, g_Config.iTouchSnapGridSize);
			}

			newPos = ClampTo(newPos, validRange);
			pickedControl_->ReplaceLayoutParams(new AnchorLayoutParams(newPos.x, newPos.y, NONE, NONE, Centering::Both));
		} else if (mode_ == 1) {
			// Resize. Vertical = scaling, horizontal = spacing;
			// Up should be bigger so let's negate in that direction
			float diffX = (touch.x - startDragX_);
			float diffY = -(touch.y - startDragY_);

			// Snap to grid
			if (g_Config.bTouchSnapToGrid) {
				diffX -= fmod(touch.x - startDragX_, g_Config.iTouchSnapGridSize/2);
				diffY += fmod(touch.y - startDragY_, g_Config.iTouchSnapGridSize/2);
			}
			float movementScale = 0.02f;
			float newScale = startScale_ + diffY * movementScale; 
			float newSpacing = startSpacing_ + diffX * movementScale;
			if (newScale > 3.0f) newScale = 3.0f;
			if (newScale < 0.5f) newScale = 0.5f;
			if (newSpacing > 3.0f) newSpacing = 3.0f;
			if (newSpacing < 0.5f) newSpacing = 0.5f;
			pickedControl_->SetSpacing(newSpacing);
			pickedControl_->SetScale(newScale);
		}
	}
	if ((touch.flags & TouchInputFlags::DOWN) && pickedControl_ == 0) {
		pickedControl_ = getPickedControl(touch.x, touch.y);
		if (pickedControl_) {
			startDragX_ = touch.x;
			startDragY_ = touch.y;
			const auto &prevParams = pickedControl_->GetLayoutParams()->As<AnchorLayoutParams>();
			startObjectX_ = prevParams->left;
			startObjectY_ = prevParams->top;

			startSpacing_ = pickedControl_->GetSpacing();
			startScale_ = pickedControl_->GetScale();
		}
	}
	if ((touch.flags & TouchInputFlags::UP) && pickedControl_ != 0) {
		pickedControl_->SavePosition();
		// PPSSPP Classic fork: if the D-pad cluster handle was the
		// picked control, the arms that follow the cluster must be
		// re-derived from its new position/spacing/scale.
		if (pickedControl_ == dpadControl_) {
			ReseedDpadArms();
		}
		if (pickedControl_ == actionButtonsControl_) {
			ReseedActionButtons();
		}
		pickedControl_ = 0;
	}
	return true;
}

void ControlLayoutView::Draw(UIContext& dc) {
	// PPSSPP Classic fork: keep the art sets this game's two layouts
	// use decoding/uploading from the editor's first frame, whichever
	// layout is being edited, so switching Layout 1 <-> Layout 2
	// shows the real art on the first frame instead of a flash of
	// the atlas/procedural fallback while PNGs catch up. Repeated
	// preload also uploads each texture as soon as its async decode
	// finishes.
	//
	// Only THIS game's special set may be preloaded here. The shared
	// touch-art cache retains just one special-overlay group at a
	// time (see GetCachedTouchArtTexture): preloading another game's
	// set evicts the current game's textures from the cache. This
	// used to preload the FF Type-0 and GoW sets unconditionally,
	// ahead of the racing set, so every editor frame evicted and
	// recreated the racing textures - the buttons on screen kept
	// theirs alive through their shared_ptrs, but the fresh buttons
	// a layout switch creates fetched brand-new, still-decoding
	// textures and drew the procedural fallback for a few frames
	// (the Layout 1 <-> Layout 2 flash in the racing editor, and
	// the same atlas flash in the FF/GoW editors).
	static const char *stockArt[] = {
		"orig_ui/BUTTON_FAST_FORWARD.png",
		"orig_ui/BUTTON_HOME.png",
		"orig_ui/BUTTON_L.png",
		"orig_ui/BUTTON_O.png",
		"orig_ui/BUTTON_R.png",
		"orig_ui/BUTTON_SELECT.png",
		"orig_ui/BUTTON_SETTINGS.png",
		"orig_ui/BUTTON_SQUARE.png",
		"orig_ui/BUTTON_START.png",
		"orig_ui/BUTTON_TRIANGLE.png",
		"orig_ui/BUTTON_X.png",
		"orig_ui/DPAD_DOWN.png",
		"orig_ui/DPAD_LEFT.png",
		"orig_ui/DPAD_RIGHT.png",
		"orig_ui/DPAD_UP.png",
		"orig_ui/STICK_BASE.png",
		"orig_ui/STICK_NUB.png",
		// The Dual Layout "UI" switch button, shown under both
		// layouts (racing Layout 2 included).
		"dual_ui/BUTTON_UI.png",
	};
	for (const char *path : stockArt) {
		PreloadCachedTouchArtTexture(dc.GetDrawContext(), path);
	}
	if (racingKind_ == 1) {
		PreloadMCLAOverlayTextures(dc.GetDrawContext());
	} else if (racingKind_ == 2) {
		PreloadJU2OverlayTextures(dc.GetDrawContext());
	} else if (racingKind_ == 3) {
		PreloadJEOverlayTextures(dc.GetDrawContext());
	} else if (racingKind_ == 4) {
		PreloadSROverlayTextures(dc.GetDrawContext());
	} else if (racingKind_ == 5) {
		PreloadGTOverlayTextures(dc.GetDrawContext());
	} else if (IsTheWarriorsGame()) {
		static const char *warriorsArt[] = {
			"warriors_ui/DIVE.png", "warriors_ui/STRONG.png", "warriors_ui/HOLD_CIRCLE.png",
			"warriors_ui/RAGE.png", "warriors_ui/SHOULDER.png", "warriors_ui/SPRAY.png",
			"warriors_ui/GRAPPLE.png", "warriors_ui/SQUARE_SQUARE_CROSS.png",
		};
		for (const char *path : warriorsArt) {
			PreloadCachedTouchArtTexture(dc.GetDrawContext(), path);
		}
	} else if (IsTekken6Game()) {
		for (const char *path : {"tekken6_ui/COMBO1.png", "tekken6_ui/COMBO2.png", "tekken6_ui/COMBO3.png", "tekken6_ui/COMBO4.png", "tekken6_ui/SQUARE.png", "tekken6_ui/TRIANGLE.png", "tekken6_ui/CROSS.png", "tekken6_ui/CIRCLE.png"}) {
			PreloadCachedTouchArtTexture(dc.GetDrawContext(), path);
		}
	} else if (IsGuitarHeroGame()) {
		for (const char *path : {"guitarhero_ui/GREEN.png", "guitarhero_ui/RED.png", "guitarhero_ui/YELLOW.png", "guitarhero_ui/BLUE.png", "guitarhero_ui/ORANGE.png"}) {
			PreloadCachedTouchArtTexture(dc.GetDrawContext(), path);
		}
	} else if (IsFFType0GameForEditor()) {
		PreloadCachedTouchArtTexture(dc.GetDrawContext(), "ff_ui/COMBO_LR.png");
	} else if (IsGodOfWarGame()) {
		static const char *gowArt[] = {
			"gow2_ui/BLOCK.png",
			"gow2_ui/CYCLONE.png",
			"gow2_ui/EVADE.png",
			"gow2_ui/GRAB.png",
			"gow2_ui/HEAVY.png",
			"gow2_ui/HYPERION.png",
			"gow2_ui/JUMP.png",
			"gow2_ui/LIGHT.png",
			"gow2_ui/TARTARUS.png",
			"gow2_ui/THERA.png",
		};
		for (const char *path : gowArt) {
			PreloadCachedTouchArtTexture(dc.GetDrawContext(), path);
		}
	}
	// PPSSPP Classic fork: never draw an empty preview frame. The
	// sub-controls are normally created from
	// TouchControlLayoutScreen::update(), but that only works once
	// this view has been laid out; on the editor's first frame (and
	// any recreate that reaches render before update) the bounds
	// are only valid here, after LayoutViewHierarchy. Create +
	// measure + layout synchronously so this frame already shows
	// the complete layout being edited.
	if (controls_.empty() && bounds_.w > 0.0f && bounds_.h > 0.0f) {
		CreateViews();
		Measure(dc, UI::MeasureSpec(UI::EXACTLY, bounds_.w), UI::MeasureSpec(UI::EXACTLY, bounds_.h));
		Layout();
	}
	float opacity = g_Config.iTouchButtonOpacity / 100.0f;
	GamepadUpdateOpacity(opacity);  // preview exactly the in-game opacity (15% default)
	using namespace UI;
	dc.FillRect(Drawable(0x80000000), bounds_);
	dc.Flush();
	UI::AnchorLayout::Draw(dc);
}

void ControlLayoutView::CreateViews() {
	using namespace CustomKeyData;
	const Bounds &bounds = GetBounds();
	if (bounds.w == 0.0f || bounds.h == 0.0f) {
		// Layout hasn't happened yet, return.
		// See comment in TouchControlLayoutScreen::update().
		return;
	}

	// Create all the subviews.
	TouchControlConfig &touch = TouchConfigForSlot(layoutSlot_, deviceOrientation_);

	// PPSSPP Classic fork: Layout 2 of FF Type-0 / God of War is the
	// per-game special UI, so its editor preview must show that UI -
	// GoW owner icons on L/R and the face buttons, plus the combo
	// buttons as draggable/resizable controls - not the stock layout.
	// Layout 1 (and every other game) previews exactly as before.
	const bool gowLayout2 = layoutSlot_ == 2 && IsGodOfWarGame();
	const bool ffLayout2 = layoutSlot_ == 2 && IsFFType0GameForEditor();
	// The Warriors Layout 2 is the stock pad plus its 8 combos, so
	// the editor preview is the stock preview (original art/places)
	// with the combos as draggable/resizable controls.
	const bool warriorsLayout2 = layoutSlot_ == 2 && IsTheWarriorsGame();
	const bool tekken6Layout2 = layoutSlot_ == 2 && IsTekken6Game();
	const bool guitarHeroLayout2 = layoutSlot_ == 2 && IsGuitarHeroGame();

	// PPSSPP Classic fork: Layout 2 of the racing games IS the
	// per-game special overlay (MCLA / Juiced 2 / Juiced
	// Eliminator), so its editor must show that UI - every button
	// draggable/resizable, saved to the overlay's layout store -
	// not the stock pad. Layout 1 stays the stock default pad, and
	// the pause (gear) button is the overlay's own, exactly as
	// in-game. RACE only - the MENU group is deleted (owner order
	// 2026-12-27, like GoW); Layout 1 covers game menus.
	const int racingKind = layoutSlot_ == 2 ? RacingGameKind() : 0;
	if (racingKind != 0) {
		if (racingKind == 1) {
			CreateRacingViews(MCLALayoutGroup::Race,
				&GetMCLAButtonDefs, &MCLADefaultCenter, &MCLAGetOverride, &MCLASetOverride, &MCLASaveLayoutStore, &CreateMCLAButton);
		} else if (racingKind == 2) {
			CreateRacingViews(JU2LayoutGroup::Race,
				&GetJU2ButtonDefs, &JU2DefaultCenter, &JU2GetOverride, &JU2SetOverride, &JU2SaveLayoutStore, &CreateJU2Button);
		} else if (racingKind == 3) {
			CreateRacingViews(JELayoutGroup::Race,
				&GetJEButtonDefs, &JEDefaultCenter, &JEGetOverride, &JESetOverride, &JESaveLayoutStore, &CreateJEButton);
		} else if (racingKind == 4) {
			CreateRacingViews(SRLayoutGroup::Race,
				&GetSRButtonDefs, &SRDefaultCenter, &SRGetOverride, &SRSetOverride, &SRSaveLayoutStore, &CreateSRButton);
		} else if (racingKind == 5) {
			CreateRacingViews(GTLayoutGroup::Race,
				&GetGTButtonDefs, &GTDefaultCenter, &GTGetOverride, &GTSetOverride, &GTSaveLayoutStore, &CreateGTButton);
		}
		// PPSSPP Classic fork: the Dual Layout "UI" switch button
		// belongs to neither profile and must show (and drag/
		// resize) under racing Layout 2 exactly as under Layout 1
		// - it was missing here because this branch returns before
		// the stock branch adds it. It binds the one global
		// g_Config.touchLayoutSwitchKey. A switch still sitting at
		// its historical default (+58, 36) is levelled to the
		// in-game spot (+64, 36), beside the racing gear at top
		// centre, so editor and game show the same row; a
		// deliberately moved switch keeps its stored place.
		{
			const float fullW = bounds.w / layoutAreaScale;
			const float fullH = bounds.h / layoutAreaScale;
			ConfigTouchPos &switchPos = g_Config.touchLayoutSwitchKey;
			if (switchPos.x == -1.0f || switchPos.y == -1.0f ||
					(std::abs(switchPos.x * fullW - (fullW * 0.5f + 58.0f)) < 24.0f &&
					 std::abs(switchPos.y * fullH - 36.0f) < 24.0f)) {
				switchPos.x = (fullW * 0.5f + 64.0f) / fullW;
				switchPos.y = 36.0f / fullH;
			}
			const ImageID roundImage = g_Config.iTouchButtonStyle ? ImageID("I_ROUND_LINE") : ImageID("I_ROUND");
			controls_.push_back(new DragDropLayoutSwitchButton(switchPos, "Layout switch button", roundImage, bounds));
		}
		for (size_t i = 0; i < controls_.size(); i++) {
			Add(controls_[i]);
		}
		Add(new SnapGrid(0, bounds.w, 0, bounds.h, 0x3FFFFFFF));
		return;
	}

	if (!guitarHeroLayout2 && (touch.bShowTouchCircle || touch.bShowTouchCross || touch.bShowTouchTriangle || touch.bShowTouchSquare)) {
		PSPActionButtons *actionButtons = new PSPActionButtons(touch.touchActionButtonCenter, "Action buttons", touch.fActionButtonSpacing, bounds);
		actionButtons->setCircleVisibility(touch.bShowTouchCircle);
		actionButtons->setCrossVisibility(touch.bShowTouchCross);
		actionButtons->setTriangleVisibility(touch.bShowTouchTriangle);
		actionButtons->setSquareVisibility(touch.bShowTouchSquare);
		actionButtonsControl_ = actionButtons;
		controls_.push_back(actionButtons);
	}

	ImageID rectImage = g_Config.iTouchButtonStyle ? ImageID("I_RECT_LINE") : ImageID("I_RECT");
	ImageID roundImage = g_Config.iTouchButtonStyle ? ImageID("I_ROUND_LINE") : ImageID("I_ROUND");
	ImageID shoulderImage = g_Config.iTouchButtonStyle ? ImageID("I_SHOULDER_LINE") : ImageID("I_SHOULDER");
	ImageID stickImage = g_Config.iTouchButtonStyle ? ImageID("I_STICK_LINE") : ImageID("I_STICK");
	ImageID stickBg = g_Config.iTouchButtonStyle ? ImageID("I_STICK_BG_LINE") : ImageID("I_STICK_BG");

	auto addDragDropButton = [&](ConfigTouchPos &pos, const char *key, ImageID bgImg, ImageID img, const char *art = nullptr) {
		DragDropButton *b = nullptr;
		if (pos.show) {
			b = new DragDropButton(pos, key, bgImg, img, bounds);
			if (art) {
				// PPSSPP Classic fork: preview the same loose PNG
				// art as in-game (MultiTouchButton::Draw prefers
				// it). Preview only - drag/resize is unaffected.
				b->SetArtImage(art);
			}
			controls_.push_back(b);
		}
		return b;
	};

	// PPSSPP Classic fork: the four action buttons as individual
	// controls, so they can be dragged (and resized) one by one,
	// like in the per-game overlay editors. Each is seeded with its
	// current effective position; see IndividualButtonDragDrop for
	// the write-back rule.
	{
		const float spacingPx = touch.fActionButtonSpacing * baseActionButtonSpacing * layoutAreaScale;
		struct ActionButtonDef {
			ConfigTouchPos &perButton;
			bool show;
			float offX;
			float offY;
			ImageID img;
			const char *key;
			const char *art;
			int scratchIndex;
		};
		const ActionButtonDef defs[4] = {
			{ touch.touchActionCircle, touch.bShowTouchCircle, spacingPx, 0.0f, ImageID("I_CIRCLE"), "Circle button", gowLayout2 ? "gow2_ui/GRAB.png" : tekken6Layout2 ? "tekken6_ui/CIRCLE.png" : "orig_ui/BUTTON_O.png", 0 },
			{ touch.touchActionCross, touch.bShowTouchCross, 0.0f, spacingPx, ImageID("I_CROSS"), "Cross button", gowLayout2 ? "gow2_ui/JUMP.png" : tekken6Layout2 ? "tekken6_ui/CROSS.png" : "orig_ui/BUTTON_X.png", 1 },
			{ touch.touchActionTriangle, touch.bShowTouchTriangle, 0.0f, -spacingPx, ImageID("I_TRIANGLE"), "Triangle button", gowLayout2 ? "gow2_ui/HEAVY.png" : tekken6Layout2 ? "tekken6_ui/TRIANGLE.png" : "orig_ui/BUTTON_TRIANGLE.png", 2 },
			{ touch.touchActionSquare, touch.bShowTouchSquare, -spacingPx, 0.0f, ImageID("I_SQUARE"), "Square button", gowLayout2 ? "gow2_ui/LIGHT.png" : tekken6Layout2 ? "tekken6_ui/SQUARE.png" : "orig_ui/BUTTON_SQUARE.png", 3 },
		};
		for (const ActionButtonDef &def : defs) {
			// Guitar Hero: only Square/Cross come back in the editor
			// (Circle/Triangle are the Blue/Yellow frets - doubled).
			if ((guitarHeroLayout2 && def.scratchIndex != 1 && def.scratchIndex != 3) || !def.show) {
				continue;
			}
			ConfigTouchPos &scratch = individualScratch_[def.scratchIndex];
			if (def.perButton.x != -1.0f) {
				scratch = def.perButton;
			} else {
				scratch.x = touch.touchActionButtonCenter.x + def.offX / bounds.w;
				scratch.y = touch.touchActionButtonCenter.y + def.offY / bounds.h;
				scratch.scale = touch.touchActionButtonCenter.scale;
				scratch.show = true;
			}
			auto *b = new IndividualButtonDragDrop(scratch, def.perButton, def.key, roundImage, def.img, bounds);
			b->SetArtImage(def.art);
			actionButtonControls_[def.scratchIndex] = b;
			controls_.push_back(b);
		}
	}

	if (touch.touchDpad.show) {
		dpadControl_ = new PSPDPadButtons(touch.touchDpad, "D-pad", touch.fDpadSpacing, bounds);
		controls_.push_back(dpadControl_);
	}

	// PPSSPP Classic fork: the four D-pad arms as individual
	// controls, with the same seeding/write-back rule as the action
	// buttons above.
	if (touch.touchDpad.show) {
		const float rPx = D_pad_Radius * touch.fDpadSpacing * layoutAreaScale;
		const ImageID dirImage = g_Config.iTouchButtonStyle ? ImageID("I_DIR_LINE") : ImageID("I_DIR");
		struct DpadArmDef {
			ConfigTouchPos &perArm;
			float offX;
			float offY;
			const char *key;
			const char *art;
			int scratchIndex;
		};
		const DpadArmDef defs[4] = {
			{ touch.touchDpadRight, rPx, 0.0f, "D-pad right", "orig_ui/DPAD_RIGHT.png", 4 },
			{ touch.touchDpadDown, 0.0f, rPx, "D-pad down", "orig_ui/DPAD_DOWN.png", 5 },
			{ touch.touchDpadLeft, -rPx, 0.0f, "D-pad left", "orig_ui/DPAD_LEFT.png", 6 },
			{ touch.touchDpadUp, 0.0f, -rPx, "D-pad up", "orig_ui/DPAD_UP.png", 7 },
		};
		for (int i = 0; i < 4; i++) {
			const DpadArmDef &def = defs[i];
			// Guitar Hero: left/up arms are the Green/Red frets.
			if (!def.perArm.show || (guitarHeroLayout2 && i >= 2)) {
				continue;
			}
			ConfigTouchPos &scratch = individualScratch_[def.scratchIndex];
			if (def.perArm.x != -1.0f) {
				scratch = def.perArm;
			} else {
				scratch.x = touch.touchDpad.x + def.offX / bounds.w;
				scratch.y = touch.touchDpad.y + def.offY / bounds.h;
				scratch.scale = touch.touchDpad.scale;
				scratch.show = true;
			}
			auto *b = new IndividualButtonDragDrop(scratch, def.perArm, def.key, dirImage, ImageID("I_ARROW"), bounds);
			b->SetArtImage(def.art);
			b->SetAngle(i * 90.0f + 180.0f);
			dpadArmControls_[i] = b;
			controls_.push_back(b);
		}
	}

	addDragDropButton(touch.touchPauseKey, "Pause button", roundImage, ImageID("I_HAMBURGER"), "orig_ui/BUTTON_SETTINGS.png");

	// PPSSPP Classic fork: the Dual Layout "UI" switch button. Bound
	// to the one global config value, NOT to this profile's block, so
	// it appears (and edits) identically under Layout 1 and Layout 2.
	controls_.push_back(new DragDropLayoutSwitchButton(g_Config.touchLayoutSwitchKey, "Layout switch button", roundImage, bounds));

	addDragDropButton(touch.touchSelectKey, "Select button", rectImage, ImageID("I_SELECT"), "orig_ui/BUTTON_SELECT.png");
	addDragDropButton(touch.touchStartKey, "Start button", rectImage, ImageID("I_START"), "orig_ui/BUTTON_START.png");
	if (!guitarHeroLayout2) addDragDropButton(touch.touchHomeKey, "Home button", rectImage, ImageID("I_HOME"), "orig_ui/BUTTON_HOME.png");

	addDragDropButton(touch.touchFastForwardKey, "Fast-forward button", rectImage, ImageID("I_FAST_FORWARD_LINE"), "orig_ui/BUTTON_FAST_FORWARD.png");
	// GoW Layout 2: Block/Thera are round owner icons, not shoulder
	// pills - same geometry/art as in-game (GamepadEmuView).
	addDragDropButton(touch.touchLKey, "Left shoulder button", gowLayout2 ? roundImage : shoulderImage, ImageID("I_L"), gowLayout2 ? "gow2_ui/BLOCK.png" : "orig_ui/BUTTON_L.png");
	if (auto *rbutton = addDragDropButton(touch.touchRKey, "Right shoulder button", gowLayout2 ? roundImage : shoulderImage, ImageID("I_R"), gowLayout2 ? "gow2_ui/THERA.png" : "orig_ui/BUTTON_R.png")) {
		rbutton->FlipImageH(true);
	}

	// PPSSPP Classic fork: the Layout 2 special combo buttons as
	// editor controls, so they can be dragged and resized like every
	// other button. Mapping, checked one by one against in-game:
	// FF Type-0 combo = L+R; GoW Evade = L+R, Hyperion = L+Circle,
	// Cyclone = L+Square, Tartarus = L+Triangle. Default spots/scales match
	// GamepadEmuView exactly; a stored position (x != -1) wins.
	if (ffLayout2 || gowLayout2 || warriorsLayout2 || tekken6Layout2 || guitarHeroLayout2) {
		struct ComboDef {
			ConfigTouchPos &pos;
			const char *key;
			const char *art;
			float defX;
			float defY;
			int scratchIndex;
			float defScale = 1.15f;
		};
		const ComboDef ffCombo = { touch.touchFFComboLR, "FF Type-0 L+R combo", "ff_ui/COMBO_LR.png", 0.655f, 0.52f, 0 };
		const ComboDef gowCombos[4] = {
			{ touch.touchGoWEvade, "GoW Evade L+R combo", "gow2_ui/EVADE.png", 0.29f, 0.68f, 4 },
			{ touch.touchGoWHyperion, "GoW Hyperion L+Circle combo", "gow2_ui/HYPERION.png", 0.395f, 0.68f, 1 },
			{ touch.touchGoWCyclone, "GoW Cyclone L+Square combo", "gow2_ui/CYCLONE.png", 0.50f, 0.68f, 2 },
			{ touch.touchGoWTartarus, "GoW Tartarus L+Triangle combo", "gow2_ui/TARTARUS.png", 0.605f, 0.68f, 3 },
		};
		// The Warriors combos, same default grid as GamepadEmuView
		// (preview centres 950/1110/1270/1430 x 335/505/675 on
		// 2048x907). A combo hidden in Kustomisasi Khusus does
		// not show here either (same as in-game and opacity);
		// it comes back from that screen. SavePosition never
		// touches its show flag.
		const ComboDef warriorsCombos[8] = {
			{ touch.touchWarriorsSquareSquareCross, "Warriors Square Square Cross combo", "warriors_ui/SQUARE_SQUARE_CROSS.png", 0.4639f, 0.3694f, 7 },
			{ touch.touchWarriorsDive, "Warriors Dive L+Square combo", "warriors_ui/DIVE.png", 0.5420f, 0.3694f, 0 },
			{ touch.touchWarriorsStrong, "Warriors Strong Square+Cross combo", "warriors_ui/STRONG.png", 0.6201f, 0.3694f, 1 },
			{ touch.touchWarriorsHoldCircle, "Warriors Hold Circle combo", "warriors_ui/HOLD_CIRCLE.png", 0.6982f, 0.3694f, 2 },
			{ touch.touchWarriorsRage, "Warriors Rage L+R combo", "warriors_ui/RAGE.png", 0.5420f, 0.5568f, 3 },
			{ touch.touchWarriorsShoulder, "Warriors Shoulder L+Cross combo", "warriors_ui/SHOULDER.png", 0.6201f, 0.5568f, 4 },
			{ touch.touchWarriorsSpray, "Warriors Spray Triangle+Circle combo", "warriors_ui/SPRAY.png", 0.6982f, 0.5568f, 5 },
			{ touch.touchWarriorsGrapple, "Warriors Grapple Cross+Circle combo", "warriors_ui/GRAPPLE.png", 0.6201f, 0.7442f, 6 },
		};
		const ComboDef guitarHeroFrets[5] = {
			{ touch.touchGuitarHeroGreen, "GuitarHero Green fret", "guitarhero_ui/GREEN.png", 0.3125f, 0.7100f, 0, 1.25f },
			{ touch.touchGuitarHeroRed, "GuitarHero Red fret", "guitarhero_ui/RED.png", 0.4063f, 0.7100f, 1, 1.25f },
			{ touch.touchGuitarHeroYellow, "GuitarHero Yellow fret", "guitarhero_ui/YELLOW.png", 0.5000f, 0.7100f, 2, 1.25f },
			{ touch.touchGuitarHeroBlue, "GuitarHero Blue fret", "guitarhero_ui/BLUE.png", 0.5938f, 0.7100f, 3, 1.25f },
			{ touch.touchGuitarHeroOrange, "GuitarHero Orange fret", "guitarhero_ui/ORANGE.png", 0.6875f, 0.7100f, 4, 1.25f },
		};
		const ComboDef tekken6Combos[4] = {
			{ touch.touchTekken6Combo1, "Tekken6 Combo1 Square+Triangle combo", "tekken6_ui/COMBO1.png", 0.4250f, 0.3694f, 0 },
			{ touch.touchTekken6Combo2, "Tekken6 Combo2 Cross+Circle combo", "tekken6_ui/COMBO2.png", 0.5030f, 0.3694f, 1 },
			{ touch.touchTekken6Combo3, "Tekken6 Combo3 Square+Cross combo", "tekken6_ui/COMBO3.png", 0.4250f, 0.5568f, 2 },
			{ touch.touchTekken6Combo4, "Tekken6 Combo4 Triangle+Circle combo", "tekken6_ui/COMBO4.png", 0.5030f, 0.5568f, 3 },
		};
		auto addComboControl = [&](const ComboDef &def) {
			ConfigTouchPos &scratch = comboScratch_[def.scratchIndex];
			if (def.pos.x != -1.0f) {
				scratch = def.pos;
			} else {
				scratch.x = def.defX;
				scratch.y = def.defY;
				scratch.scale = def.defScale;
			}
			scratch.show = true;
			auto *b = new IndividualButtonDragDrop(scratch, def.pos, def.key, roundImage, ImageID::invalid(), bounds);
			b->SetArtImage(def.art);
			controls_.push_back(b);
		};
		if (ffLayout2) {
			if (ffCombo.pos.show) addComboControl(ffCombo);
		} else if (guitarHeroLayout2) {
			for (const ComboDef &def : guitarHeroFrets) { if (def.pos.show) addComboControl(def); }
		} else if (tekken6Layout2) {
			for (const ComboDef &def : tekken6Combos) { if (def.pos.show) addComboControl(def); }
		} else if (warriorsLayout2) {
			for (const ComboDef &def : warriorsCombos) {
				if (def.pos.show) {
					addComboControl(def);
				}
			}
		} else {
			for (const ComboDef &def : gowCombos) {
				if (def.pos.show) addComboControl(def);
			}
		}
	}

	if (touch.touchAnalogStick.show) {
		controls_.push_back(new PSPStickDragDrop(touch.touchAnalogStick, "Left analog stick", stickBg, stickImage, bounds, touch.fLeftStickHeadScale));
	}
	if (!guitarHeroLayout2 && touch.touchRightAnalogStick.show) {
		controls_.push_back(new PSPStickDragDrop(touch.touchRightAnalogStick, "Right analog stick", stickBg, stickImage, bounds, touch.fRightStickHeadScale));
	}

	auto addDragCustomKey = [&](ConfigTouchPos &pos, const char *key, const ConfigCustomButton& cfg) {
		DragDropButton *b = nullptr;
		if (pos.show) {
			b = new DragDropButton(pos, key, g_Config.iTouchButtonStyle == 0 ? customKeyShapes[cfg.shape].i : customKeyShapes[cfg.shape].l, customKeyImages[cfg.image].i, bounds);
			b->FlipImageH(customKeyShapes[cfg.shape].f);
			b->SetAngle(customKeyImages[cfg.image].r, customKeyShapes[cfg.shape].r);
			controls_.push_back(b);
		}
		return b;
	};

	for (int i = 0; !guitarHeroLayout2 && i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
		// Similar to GamepadEmu, we sanitize the images for valid values.
		CustomKeyData::Sanitize(g_Config.CustomButton[i]);

		char temp[64];
		snprintf(temp, sizeof(temp), "Custom %d button", i);
		addDragCustomKey(touch.touchCustom[i], temp, g_Config.CustomButton[i]);
	}

	for (size_t i = 0; i < controls_.size(); i++) {
		Add(controls_[i]);
	}

	Add(new SnapGrid(0, bounds.w, 0, bounds.h, 0x3FFFFFFF));
}

// PPSSPP Classic fork: the individual action button controls are
// seeded from the cluster (centre + spacing offset) when they have
// no stored position of their own. After the combined action-button
// control moves the cluster or changes its spacing/scale, re-derive
// the buttons that still follow it so the preview matches what the
// game will draw. Buttons the user has placed individually (stored
// x != -1) are independent of the cluster and stay where they are.
void ControlLayoutView::ReseedActionButtons() {
	if (!actionButtonsControl_) {
		return;
	}
	const Bounds &bounds = GetBounds();
	if (bounds.w == 0.0f || bounds.h == 0.0f) {
		return;
	}
	TouchControlConfig &touch = TouchConfigForSlot(layoutSlot_, deviceOrientation_);
	const float spacingPx = touch.fActionButtonSpacing * baseActionButtonSpacing * layoutAreaScale;
	ConfigTouchPos *buttons[4] = { &touch.touchActionCircle, &touch.touchActionCross, &touch.touchActionTriangle, &touch.touchActionSquare };
	const float offX[4] = { spacingPx, 0.0f, 0.0f, -spacingPx };
	const float offY[4] = { 0.0f, spacingPx, -spacingPx, 0.0f };
	for (int i = 0; i < 4; i++) {
		if (!actionButtonControls_[i] || buttons[i]->x != -1.0f) {
			continue;
		}
		ConfigTouchPos &scratch = individualScratch_[i];
		scratch.x = touch.touchActionButtonCenter.x + offX[i] / bounds.w;
		scratch.y = touch.touchActionButtonCenter.y + offY[i] / bounds.h;
		scratch.scale = touch.touchActionButtonCenter.scale;
		scratch.show = true;
		actionButtonControls_[i]->ReplaceLayoutParams(new UI::AnchorLayoutParams(scratch.x * bounds.w, scratch.y * bounds.h, UI::NONE, UI::NONE, UI::Centering::Both));
	}
}

// PPSSPP Classic fork: the individual D-pad arm controls are seeded
// from the cluster (centre + spacing offset) when they have no stored
// position of their own. After the combined D-pad control moves the
// cluster or changes its spacing/scale, re-derive the arms that still
// follow it so the preview matches what the game will draw. Arms the
// user has placed individually (stored x != -1) are independent of
// the cluster and stay where they are.
void ControlLayoutView::ReseedDpadArms() {
	if (!dpadControl_) {
		return;
	}
	const Bounds &bounds = GetBounds();
	if (bounds.w == 0.0f || bounds.h == 0.0f) {
		return;
	}
	TouchControlConfig &touch = TouchConfigForSlot(layoutSlot_, deviceOrientation_);
	const float rPx = D_pad_Radius * touch.fDpadSpacing * layoutAreaScale;
	ConfigTouchPos *arms[4] = { &touch.touchDpadRight, &touch.touchDpadDown, &touch.touchDpadLeft, &touch.touchDpadUp };
	const float offX[4] = { rPx, 0.0f, -rPx, 0.0f };
	const float offY[4] = { 0.0f, rPx, 0.0f, -rPx };
	for (int i = 0; i < 4; i++) {
		if (!dpadArmControls_[i] || arms[i]->x != -1.0f) {
			continue;
		}
		ConfigTouchPos &scratch = individualScratch_[4 + i];
		scratch.x = touch.touchDpad.x + offX[i] / bounds.w;
		scratch.y = touch.touchDpad.y + offY[i] / bounds.h;
		scratch.scale = touch.touchDpad.scale;
		scratch.show = true;
		dpadArmControls_[i]->ReplaceLayoutParams(new UI::AnchorLayoutParams(scratch.x * bounds.w, scratch.y * bounds.h, UI::NONE, UI::NONE, UI::Centering::Both));
	}
}

// return the control which was picked up by the touchEvent. If a control
// was already picked up, then it's being dragged around, so just return that instead
DragDropButton *ControlLayoutView::getPickedControl(const int x, const int y) {
	if (pickedControl_ != 0) {
		return pickedControl_;
	}

	DragDropButton *bestMatch = nullptr;
	float bestDistance;
	for (size_t i = 0; i < controls_.size(); i++) {
		DragDropButton *control = controls_[i];
		if (control->Contains(x, y)) {
			const Bounds &bounds = control->GetBounds();
			float distance = (bounds.centerX()-x)*(bounds.centerX()-x)+(bounds.centerY()-y)*(bounds.centerY()-y);
			if (!bestMatch || distance < bestDistance) {
				bestDistance = distance;
				bestMatch = control;
			}
		}
	}

	return bestMatch;
}

void TouchControlLayoutScreen::resized() {
	UIBaseDialogScreen::resized();
	RecreateViews();
}

void TouchControlLayoutScreen::onFinish(DialogResult reason) {
	UIBaseDialogScreen::onFinish(reason);
	g_Config.Save("TouchControlLayoutScreen::onFinish");
}

ViewLayoutMode TouchControlLayoutScreen::LayoutMode() const {
	return TouchControlsLayoutMode();
}

void TouchControlLayoutScreen::OnReset(UI::EventParams &e) {
	auto co = GetI18NCategory(I18NCat::CONTROLS);
	auto di = GetI18NCategory(I18NCat::DIALOG);
	screenManager()->push(new UI::MessagePopupScreen(di->T("Reset"), co->T("Are you sure you want to reset the touch control layout?"), di->T("Reset"), di->T("Cancel"), [this](bool yes) {
		if (!yes) {
			return;
		}
		INFO_LOG(Log::G3D, "Resetting touch control layout to default.");

		// PPSSPP Classic fork: racing Layout 2 reset clears the
		// overlay's stored RACE overrides (back to the in-game
		// defaults), not the stock profile.
		const int racingKind = layoutSlot_ == 2 ? RacingGameKind() : 0;
		if (racingKind != 0) {
			if (racingKind == 1) {
				MCLAClearGroupOverrides(MCLALayoutGroup::Race);
				MCLASaveLayoutStore();
			} else if (racingKind == 2) {
				JU2ClearGroupOverrides(JU2LayoutGroup::Race);
				JU2SaveLayoutStore();
			} else if (racingKind == 3) {
				JEClearGroupOverrides(JELayoutGroup::Race);
				JESaveLayoutStore();
			} else if (racingKind == 4) {
				SRClearGroupOverrides(SRLayoutGroup::Race);
				SRSaveLayoutStore();
			} else if (racingKind == 5) {
				GTClearGroupOverrides(GTLayoutGroup::Race);
				GTSaveLayoutStore();
			}
			RecreateViews();
			return;
		}

		const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
		const DeviceOrientation orientation = GetDeviceOrientation();
		TouchControlConfig &touch = TouchConfigForSlot(layoutSlot_, orientation);
		touch.ResetLayout();
		InitPadLayout(&touch, orientation, bounds.w, bounds.h);
		// PPSSPP Classic fork: the Dual Layout "UI" switch button is
		// not part of either layout profile - it keeps its position
		// and size in the one global g_Config.touchLayoutSwitchKey -
		// so ResetLayout above never touches it, and its size used to
		// survive a reset while every other control's was restored.
		// Reset its size along with the layout (0.92 is the default
		// scale, the pause button's - see the member in Core/Config.h).
		// Its position is deliberately kept: the button is shared by
		// both layouts, so where it sits is a global preference, not
		// profile data.
		g_Config.touchLayoutSwitchKey.scale = 0.92f;
		RecreateViews();
	}));
};

void TouchControlLayoutScreen::dialogFinished(const Screen *dialog, DialogResult result) {
	UIBaseDialogScreen::dialogFinished(dialog, result);
	RecreateViews();
}

void TouchControlLayoutScreen::update() {
	UIBaseDialogScreen::update();

	if (!layoutView_) {
		return;
	}

	// TODO: We really, really need a cleaner solution for creating sub-views
	// of custom compound controls.
	if (!layoutView_->HasCreatedViews()) {
		layoutView_->CreateViews();
	}
}

void TouchControlLayoutScreen::CreateViews() {
	using namespace UI;

	// setup g_Config for button layout
	const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
	const DeviceOrientation orientation = GetDeviceOrientation();
	// PPSSPP Classic fork: seed the edited profile from the layout the
	// in-game "UI" switch is showing, the first time we are created.
	if (layoutSlot_ == 0) {
		layoutSlot_ = g_Config.iActiveTouchLayout;
	}
	InitPadLayout(&TouchConfigForSlot(layoutSlot_, orientation), orientation, bounds.w, bounds.h);
	// PPSSPP Classic fork: same for the global "UI" switch button, so
	// a fresh config opens with it at its default spot, not off-screen.
	InitLayoutSwitchPos(bounds.w, bounds.h);

	// const bool portrait = GetDeviceOrientation() == DeviceOrientation::Portrait;

	const float leftColumnWidth = 200.0f;
	layoutAreaScale = 1.0f - (leftColumnWidth + 10.0f) / std::max(bounds.w, 1.0f);

	auto co = GetI18NCategory(I18NCat::CONTROLS);
	auto di = GetI18NCategory(I18NCat::DIALOG);

	auto rootLayout = new LinearLayout(ORIENT_HORIZONTAL, new LayoutParams(FILL_PARENT, FILL_PARENT));
	rootLayout->SetSpacing(0.0f);
	root_ = rootLayout;

	ScrollView *leftColumnScroll = root_->Add(new ScrollView(ORIENT_VERTICAL, new LinearLayoutParams(leftColumnWidth, FILL_PARENT)));
	leftColumnScroll->SetAlignOpposite(true);

	ChoiceGroupList *leftColumn = leftColumnScroll->Add(new ChoiceGroupList());

	// More compact spacing since this is not a full on settings view.
	leftColumn->SetSpacing(12.0f);

	// PPSSPP Classic fork: pick which of the two touch layout profiles
	// is being edited. Switching rebuilds the preview against the other
	// profile's config block; edits only ever touch the selected one.
	layoutStrip_ = new ChoiceStrip(ORIENT_VERTICAL);
	layoutStrip_->AddChoice("Layout 1");
	layoutStrip_->AddChoice("Layout 2");
	layoutStrip_->SetSelection(layoutSlot_ - 1, false);
	layoutStrip_->OnChoice.Add([this](UI::EventParams &e) {
		int slot = layoutStrip_->GetSelection() + 1;
		if (slot != layoutSlot_) {
			layoutSlot_ = slot;
			RecreateViews();
		}
	});
	layoutStrip_->SetRoundCorners();

	leftColumn->Add(layoutStrip_);

	mode_ = new ChoiceStrip(ORIENT_VERTICAL);
	mode_->AddChoice(di->T("Move"), ImageID("I_MOVE"));
	mode_->AddChoice(di->T("Resize"), ImageID("I_RESIZE"));
	mode_->SetSelection(0, false);
	mode_->OnChoice.Add([this](UI::EventParams &e) {
		int mode = mode_->GetSelection();
		if (layoutView_) {
			layoutView_->mode_ = mode;
		}
	});
	mode_->SetRoundCorners();

	leftColumn->Add(mode_);
	leftColumn->Add(new Choice(co->T("Customize")))->OnClick.Add([this](UI::EventParams &e) {
		screenManager()->push(new TouchControlVisibilityScreen(gamePath_, layoutSlot_));
	});
	// PPSSPP Classic fork: every Layout 2 khusus combo/fret game
	// (FF Type-0, God of War, The Warriors, Tekken 6, Guitar Hero)
	// gets Kustomisasi Khusus right below Customize - combo/fret +
	// face show toggles, icon + symbol, no names, exactly as the
	// owner's Warriors preview. Racing overlays keep their own
	// editor/store and are not here.
	if (layoutSlot_ == 2 && (IsTheWarriorsGame() || IsTekken6Game() || IsGuitarHeroGame() || IsGodOfWarGame() || IsFFType0GameForEditor())) {
		leftColumn->Add(new Choice("Kustomisasi Khusus"))->OnClick.Add([this](UI::EventParams &e) {
			screenManager()->push(new SpecialLayout2CustomScreen(gamePath_, layoutSlot_));
		});
	}

	ChoiceGroup *gridControls = leftColumn->Add(new ChoiceGroup());
	CheckBox *snap = gridControls->Add(new CheckBox(&g_Config.bTouchSnapToGrid, di->T("Snap")));
	PopupSliderChoice *gridSize = gridControls->Add(new PopupSliderChoice(&g_Config.iTouchSnapGridSize, 2, 256, 64, di->T("Grid"), screenManager(), ""));
	gridSize->SetEnabledPtr(&g_Config.bTouchSnapToGrid);

	leftColumn->Add(new Choice(di->T("Reset")))->OnClick.Handle(this, &TouchControlLayoutScreen::OnReset);
	leftColumn->Add(new Choice(di->T("Back"), ImageID("I_CHEVRON_LEFT")))->OnClick.Handle<UIScreen>(this, &UIScreen::OnBack);

	leftColumn->SetRoundCorners();

	leftColumnScroll->SetShadows(false);

	LinearLayout* rightColumn = root_->Add(new LinearLayout(ORIENT_VERTICAL, new LinearLayoutParams(1.0f, Margins(0.0f, 12.0f, 12.0f, 12.0f))));
	rightColumn->Add(new TextView(co->T(DeviceOrientationToString(orientation))))->SetTextSize(TextSize::Small);
	rightColumn->Add(new Spacer(new LinearLayoutParams(1.0)));
	float previewHeight = bounds.h * layoutAreaScale;
	layoutView_ = rightColumn->Add(new ControlLayoutView(GetDeviceOrientation(), layoutSlot_, new LinearLayoutParams(FILL_PARENT, previewHeight)));
}
