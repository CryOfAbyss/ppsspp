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
#include "GPU/Common/PresentationCommon.h"
#include "UI/GamepadEmu.h"
#include "UI/TouchControlLayoutScreen.h"
#include "UI/TouchControlVisibilityScreen.h"

static float layoutAreaScale = 1.0f;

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
			tex_ = std::make_unique<ManagedTexture>(dc.GetDrawContext(), "dual_ui/BUTTON_UI.png");
		}
		Draw::Texture *texture = tex_->GetTexture();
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
	std::unique_ptr<ManagedTexture> tex_;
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
	IndividualButtonDragDrop(ConfigTouchPos &scratch, ConfigTouchPos &target, const char *key, ImageID bgImg, ImageID img, const Bounds &screenBounds, const char *artPath = nullptr)
		: DragDropButton(scratch, key, bgImg, img, screenBounds), target_(target), artPath_(artPath) {
	}

	void Draw(UIContext &dc) override {
		// D-pad arm art is a per-direction PNG (it already contains
		// its chevron), drawn the way PSPDPadButtons draws it; while
		// the texture is still loading, fall through to the base
		// class, which draws the rotated atlas segment. Action
		// buttons pass no artPath and draw through the base class
		// (which prefers their SetArtImage PNG) directly.
		if (artPath_) {
			scale_ = theScale_ * layoutAreaScale;
			const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(ImageID("I_DIR"));
			const uint32_t color = colorAlpha(0xFFFFFF, GamepadGetOpacity());
			if (image && artTex_.Draw(dc, artPath_, bounds_.centerX(), bounds_.centerY(), image->w * scale_, image->h * scale_, color)) {
				scale_ = theScale_ / layoutAreaScale;
				return;
			}
		}
		DragDropButton::Draw(dc);
	}

	void SavePosition() override {
		DragDropButton::SavePosition();
		target_.x = x_;
		target_.y = y_;
		target_.scale = theScale_;
	}

private:
	ConfigTouchPos &target_;
	const char *artPath_ = nullptr;
	GamepadArtTexture artTex_;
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
		scale_ = theScale_*layoutAreaScale;
		float opacity = GamepadGetOpacity();
		uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);
		uint32_t color = colorAlpha(0xFFFFFF, opacity);

		int centerX = bounds_.centerX();
		int centerY = bounds_.centerY();

		float spacing = spacing_ * baseActionButtonSpacing * layoutAreaScale;
		// PPSSPP Classic fork: preview the same loose PNG art the
		// in-game buttons use (same rect the atlas round image would
		// occupy). While a texture is still loading, fall back to the
		// atlas pair for that button. Drag/resize handling is not
		// affected - this is Draw only.
		const AtlasImage *roundImage = dc.Draw()->GetAtlas()->getImage(roundId_);
		const float artW = roundImage ? roundImage->w * scale_ : 0.0f;
		const float artH = roundImage ? roundImage->h * scale_ : 0.0f;
		if (circleVisible_) {
			if (!(artW > 0.0f && artTex_[0].Draw(dc, "orig_ui/BUTTON_O.png", centerX + spacing, centerY, artW, artH, color))) {
				dc.Draw()->DrawImageRotated(roundId_, centerX + spacing, centerY, scale_, 0, colorBg, false);
				dc.Draw()->DrawImageRotated(circleId_,  centerX + spacing, centerY, scale_, 0, color, false);
			}
		}

		if (crossVisible_) {
			if (!(artW > 0.0f && artTex_[1].Draw(dc, "orig_ui/BUTTON_X.png", centerX, centerY + spacing, artW, artH, color))) {
				dc.Draw()->DrawImageRotated(roundId_, centerX, centerY + spacing, scale_, 0, colorBg, false);
				dc.Draw()->DrawImageRotated(crossId_, centerX, centerY + spacing, scale_, 0, color, false);
			}
		}

		if (triangleVisible_) {
			if (!(artW > 0.0f && artTex_[2].Draw(dc, "orig_ui/BUTTON_TRIANGLE.png", centerX, centerY - spacing, artW, artH, color))) {
				float y = centerY - spacing;
				y -= 2.8f * scale_;
				dc.Draw()->DrawImageRotated(roundId_, centerX, centerY - spacing, scale_, 0, colorBg, false);
				dc.Draw()->DrawImageRotated(triangleId_, centerX, y, scale_, 0, color, false);
			}
		}

		if (squareVisible_) {
			if (!(artW > 0.0f && artTex_[3].Draw(dc, "orig_ui/BUTTON_SQUARE.png", centerX - spacing, centerY, artW, artH, color))) {
				dc.Draw()->DrawImageRotated(roundId_, centerX - spacing, centerY, scale_, 0, colorBg, false);
				dc.Draw()->DrawImageRotated(squareId_, centerX - spacing, centerY, scale_, 0, color, false);
			}
		}
		scale_ = theScale_/layoutAreaScale;
	};

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(roundId_);

		w = (2.0f * baseActionButtonSpacing * spacing_) + image->w * scale_;
		h = (2.0f * baseActionButtonSpacing * spacing_) + image->h * scale_;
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
	ImageID circleId_ = ImageID("I_CIRCLE");
	ImageID crossId_ = ImageID("I_CROSS");
	ImageID triangleId_ = ImageID("I_TRIANGLE");
	ImageID squareId_ = ImageID("I_SQUARE");

	float &spacing_;
	// PPSSPP Classic fork: circle, cross, triangle, square (Draw order).
	GamepadArtTexture artTex_[4];
};

class PSPDPadButtons : public DragDropButton {
public:
	// PPSSPP Classic fork: arms (optional) points at the four
	// per-arm config entries in Draw order (right, down, left, up),
	// so the preview mirrors the in-game per-arm placement.
	PSPDPadButtons(ConfigTouchPos &pos, const char *key, float &spacing, const Bounds &screenBounds, ConfigTouchPos *const *arms = nullptr)
		: DragDropButton(pos, key, ImageID::invalid(), ImageID::invalid(), screenBounds), spacing_(spacing) {
		for (int i = 0; i < 4; i++) {
			arms_[i] = arms ? arms[i] : nullptr;
		}
	}

	void Draw(UIContext &dc) override {
		scale_ = theScale_*layoutAreaScale;
		float opacity = GamepadGetOpacity();
		uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);
		uint32_t color = colorAlpha(0xFFFFFF, opacity);

		static const float xoff[4] = {1, 0, -1, 0};
		static const float yoff[4] = {0, 1, 0, -1};

		ImageID dirImage = g_Config.iTouchButtonStyle ? ImageID("I_DIR_LINE") : ImageID("I_DIR");

		// PPSSPP Classic fork: preview the same per-direction PNG art
		// as in-game (arm order: right, down, left, up), in the same
		// rect the atlas segment would occupy; atlas fallback while a
		// texture is still loading. Draw only - editing is unaffected.
		static const char *artPaths[4] = { "orig_ui/DPAD_RIGHT.png", "orig_ui/DPAD_DOWN.png", "orig_ui/DPAD_LEFT.png", "orig_ui/DPAD_UP.png" };
		const AtlasImage *dirImg = dc.Draw()->GetAtlas()->getImage(ImageID("I_DIR"));

		for (int i = 0; i < 4; i++) {
			// PPSSPP Classic fork: per-arm placement, mirroring the
			// in-game PSPDpad - hidden arms are skipped, custom arms
			// preview at their stored position with their own scale.
			const ConfigTouchPos *arm = arms_[i];
			if (arm && !arm->show) {
				continue;
			}
			float r = D_pad_Radius * spacing_ * layoutAreaScale;
			float x = bounds_.centerX() + xoff[i] * r;
			float y = bounds_.centerY() + yoff[i] * r;
			float armScale = scale_;
			if (arm && arm->x != -1.0f) {
				x = bounds_.centerX() + (arm->x - x_) * screenBounds_.w;
				y = bounds_.centerY() + (arm->y - y_) * screenBounds_.h;
				armScale = arm->scale * layoutAreaScale;
			}
			float x2 = x + xoff[i] * 10.f * armScale;
			float y2 = y + yoff[i] * 10.f * armScale;
			float angle = i * M_PI / 2;

			if (!(dirImg && artTex_[i].Draw(dc, artPaths[i], x, y, dirImg->w * armScale, dirImg->h * armScale, color))) {
				dc.Draw()->DrawImageRotated(dirImage, x, y, armScale, angle + PI, colorBg, false);
				dc.Draw()->DrawImageRotated(ImageID("I_ARROW"), x2, y2, armScale, angle + PI, color);
			}
		}
		scale_ = theScale_ / layoutAreaScale;
	}

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override {
		const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(ImageID("I_DIR"));
		w = 2.0f * D_pad_Radius * spacing_ + image->w * scale_;
		h = w;
	};

	float GetSpacing() const override { return spacing_; }
	void SetSpacing(float s) override { spacing_ = s; }

private:
	float &spacing_;
	ConfigTouchPos *arms_[4] = {};
	GamepadArtTexture artTex_[4];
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

		// PPSSPP Classic fork: preview the same loose PNG ring/knob
		// art the in-game sticks use (same rects the atlas images
		// would occupy; the knob rect is widened by
		// kStickKnobArtCompensation, as in PSPStick::DrawArtKnob).
		// While a texture is still loading, fall back to the atlas
		// draw for that part. Drag/resize handling is not affected -
		// this is Draw only.
		const AtlasImage *bgImage = dc.Draw()->GetAtlas()->getImage(stickBg);
		if (!(bgImage && ringArtTex_.Draw(dc, "orig_ui/STICK_RING.png", bounds_.centerX(), bounds_.centerY(), bgImage->w * scale_, bgImage->h * scale_, colorBg))) {
			dc.Draw()->DrawImage(stickBg, bounds_.centerX(), bounds_.centerY(), scale_, colorBg, ALIGN_CENTER);
		}
		const AtlasImage *headImage = dc.Draw()->GetAtlas()->getImage(stickImage);
		if (!(headImage && knobArtTex_.Draw(dc, "orig_ui/STICK_KNOB.png", bounds_.centerX(), bounds_.centerY(), headImage->w * scale_ * spacing_ * kStickKnobArtCompensation, headImage->h * scale_ * spacing_ * kStickKnobArtCompensation, colorBg))) {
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
	GamepadArtTexture ringArtTex_;
	GamepadArtTexture knobArtTex_;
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
	bool HasCreatedViews() const {
		return !controls_.empty();
	}

	int mode_ = 0;

private:
	DragDropButton *getPickedControl(const int x, const int y);
	DragDropButton *pickedControl_ = nullptr;

	std::vector<DragDropButton *> controls_;

	// PPSSPP Classic fork: scratch positions backing the individual
	// action button / D-pad arm controls (see
	// IndividualButtonDragDrop). Indices 0-3: circle, cross,
	// triangle, square. Indices 4-7: D-pad right, down, left, up.
	ConfigTouchPos individualScratch_[8];

	// Touch down state for dragging
	float startObjectX_ = -1.0f;
	float startObjectY_ = -1.0f;
	float startDragX_ = -1.0f;
	float startDragY_ = -1.0f;
	float startScale_ = -1.0f;
	float startSpacing_ = -1.0f;

	DeviceOrientation deviceOrientation_;
	int layoutSlot_;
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
		pickedControl_ = 0;
	}
	return true;
}

void ControlLayoutView::Draw(UIContext& dc) {
	float opacity = g_Config.iTouchButtonOpacity / 100.0f;
	GamepadUpdateOpacity(std::max(0.5f, opacity));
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

	if (touch.bShowTouchCircle || touch.bShowTouchCross || touch.bShowTouchTriangle || touch.bShowTouchSquare) {
		PSPActionButtons *actionButtons = new PSPActionButtons(touch.touchActionButtonCenter, "Action buttons", touch.fActionButtonSpacing, bounds);
		actionButtons->setCircleVisibility(touch.bShowTouchCircle);
		actionButtons->setCrossVisibility(touch.bShowTouchCross);
		actionButtons->setTriangleVisibility(touch.bShowTouchTriangle);
		actionButtons->setSquareVisibility(touch.bShowTouchSquare);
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
			{ touch.touchActionCircle, touch.bShowTouchCircle, spacingPx, 0.0f, ImageID("I_CIRCLE"), "Circle button", "orig_ui/BUTTON_O.png", 0 },
			{ touch.touchActionCross, touch.bShowTouchCross, 0.0f, spacingPx, ImageID("I_CROSS"), "Cross button", "orig_ui/BUTTON_X.png", 1 },
			{ touch.touchActionTriangle, touch.bShowTouchTriangle, 0.0f, -spacingPx, ImageID("I_TRIANGLE"), "Triangle button", "orig_ui/BUTTON_TRIANGLE.png", 2 },
			{ touch.touchActionSquare, touch.bShowTouchSquare, -spacingPx, 0.0f, ImageID("I_SQUARE"), "Square button", "orig_ui/BUTTON_SQUARE.png", 3 },
		};
		for (const ActionButtonDef &def : defs) {
			if (!def.show) {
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
			controls_.push_back(b);
		}
	}

	if (touch.touchDpad.show) {
		ConfigTouchPos *dpadArms[4] = { &touch.touchDpadRight, &touch.touchDpadDown, &touch.touchDpadLeft, &touch.touchDpadUp };
		controls_.push_back(new PSPDPadButtons(touch.touchDpad, "D-pad", touch.fDpadSpacing, bounds, dpadArms));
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
			if (!def.perArm.show) {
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
			auto *b = new IndividualButtonDragDrop(scratch, def.perArm, def.key, dirImage, ImageID("I_ARROW"), bounds, def.art);
			b->SetAngle(i * 90.0f + 180.0f);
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
	// No Home image in the stock art set - keeps its atlas rendering.
	addDragDropButton(touch.touchHomeKey, "Home button", rectImage, ImageID("I_HOME"));

	addDragDropButton(touch.touchFastForwardKey, "Fast-forward button", rectImage, ImageID("I_FAST_FORWARD_LINE"), "orig_ui/BUTTON_FAST_FORWARD.png");
	addDragDropButton(touch.touchLKey, "Left shoulder button", shoulderImage, ImageID("I_L"), "orig_ui/BUTTON_L.png");
	if (auto *rbutton = addDragDropButton(touch.touchRKey, "Right shoulder button", shoulderImage, ImageID("I_R"), "orig_ui/BUTTON_R.png")) {
		rbutton->FlipImageH(true);
	}

	if (touch.touchAnalogStick.show) {
		controls_.push_back(new PSPStickDragDrop(touch.touchAnalogStick, "Left analog stick", stickBg, stickImage, bounds, touch.fLeftStickHeadScale));
	}
	if (touch.touchRightAnalogStick.show) {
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

	for (int i = 0; i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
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

		const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
		const DeviceOrientation orientation = GetDeviceOrientation();
		TouchControlConfig &touch = TouchConfigForSlot(layoutSlot_, orientation);
		touch.ResetLayout();
		InitPadLayout(&touch, orientation, bounds.w, bounds.h);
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
