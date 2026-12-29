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

#include <memory>

#include "Common/Input/InputState.h"
#include "Common/Render/DrawBuffer.h"
#include "Common/Render/ManagedTexture.h"

#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Core/ConfigValues.h"
#include "Core/CoreParameter.h"
#include "Core/HLE/sceCtrl.h"
#include "UI/EmuScreen.h"

struct TouchControlConfig;
class ControlMapper;

// PPSSPP Classic fork: per-game Layout 2 specials. Layout 1 is always
// the untouched stock default; only Layout 2 gets these.
enum class SpecialLayout2 { None, FFType0, GodOfWar, MCLA, Juiced2, JuicedEliminator, SegaRally, GranTurismo, TheWarriors, Tekken6, GuitarHero };

// PPSSPP Classic fork: The Warriors (USA ULUS10213, EU ULES00483, as
// reported by paramSFO's DISC_ID, which has no dash). Layout 2 is
// the stock pad exactly as-is plus 8 combo buttons (see
// GamepadEmu.cpp); Layout 1 stays the untouched stock default.
bool IsTheWarriorsGame();
bool IsTekken6Game();  // Tekken 6 USA ULUS10466
bool IsGuitarHeroGame();  // GH1DX Beta 2.0 homebrew GUIT01367 (title/folder fallback)

class GamepadEmuView : public UI::AnchorLayout {
public:
	GamepadEmuView(const TouchControlConfig &config, float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams, SpecialLayout2 special = SpecialLayout2::None);
	void Update() override;
};

class GamepadComponent : public UI::View {
public:
	GamepadComponent(std::string_view key, UI::LayoutParams *layoutParams);

	bool Key(const KeyInput &input) override {
		return false;
	}
	std::string DescribeText() const override;
	virtual bool IsDownByTouch() const {
		return false;
	}
	bool CanBeFocused() const override { return false; }

	// PPSSPP Classic fork: per-button Layout 2 opacity key. Only set
	// on buttons that belong to a Layout 2 khusus pad (never Layout
	// 1), so Draw can look up the stored percent for this button.
	void SetOpacityLayout2Key(const char *key) { opacityLayout2Key_ = key ? key : ""; }
	const std::string &OpacityLayout2Key() const { return opacityLayout2Key_; }

protected:
	std::string key_;
	std::string opacityLayout2Key_;
};

// PPSSPP Classic fork: a loose PNG shipped inside the APK assets (see
// the unpackOrigUiAssets Gradle task) and loaded through VFS by
// ManagedTexture, drawn in place of stock UI atlas art. Callers pass
// the exact rect the atlas image would have occupied, so geometry,
// touch handling and layout-editor behaviour are untouched; a false
// return means "texture not loaded yet, draw the atlas art instead",
// so a control never disappears. Same pattern as the layout switch
// button's PNG rendering in GamepadEmu.cpp.
// PPSSPP Classic fork: touch-control art textures are cached and
// shared across view recreations. ManagedTexture decodes PNGs
// asynchronously, so giving every recreated button a fresh one made
// the controls flicker through their procedural fallback on every
// return from pause/settings. The cache keeps the current special
// overlay's art set (plus the small stock/dual sets) alive for the
// draw context; the device lost/restored hooks below reload each
// cached texture exactly once so stale GPU textures are never
// reused after a restore.
std::shared_ptr<ManagedTexture> GetCachedTouchArtTexture(Draw::DrawContext *draw, const char *path);
void PreloadCachedTouchArtTexture(Draw::DrawContext *draw, const char *path);
void CachedTouchArtTexturesDeviceLost();
void CachedTouchArtTexturesDeviceRestored(Draw::DrawContext *draw);

class GamepadArtTexture {
public:
	bool Draw(UIContext &dc, const char *path, float cx, float cy, float w, float h, uint32_t color);

private:
	std::shared_ptr<ManagedTexture> tex_;
	std::string path_;
};

class MultiTouchButton : public GamepadComponent {
public:
	MultiTouchButton(std::string_view key, ImageID bgImg, ImageID bgDownImg, ImageID img, float scale, UI::LayoutParams *layoutParams)
		: GamepadComponent(key, layoutParams), scale_(scale), bgImg_(bgImg), bgDownImg_(bgDownImg), img_(img) {
	}

	bool Touch(const TouchInput &input) override;
	void Draw(UIContext &dc) override;
	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
	virtual bool IsDownVisually() const { return false; }
	bool IsDownByTouch() const override { return pointerDownMask_ != 0; }

	// chainable
	MultiTouchButton *FlipImageH(bool flip) { flipImageH_ = flip; return this; }
	// PPSSPP Classic fork: chainable. Points this button at a loose PNG
	// (GamepadArtTexture) that replaces its atlas background+glyph pair
	// in Draw. Purely visual - content dimensions still come from the
	// atlas background image, so layout and the touch layout editor
	// behave exactly as before.
	MultiTouchButton *SetArtImage(const char *path) { artPath_ = path; return this; }
	MultiTouchButton *SetAngle(float angle) { angle_ = angle; bgAngle_ = angle; return this; }
	MultiTouchButton *SetAngle(float angle, float bgAngle) { angle_ = angle; bgAngle_ = bgAngle; return this; }

	bool CanGlide() const;
	void SetMinimumAlpha(float minAlpha) { minimumAlpha_ = minAlpha; }
	// Opacity Layout 2 preview only: draw at the preview scale.
	void SetPreviewScale(float scale) { scale_ = scale; }

protected:
	uint32_t pointerDownMask_ = 0;
	float scale_;

private:
	ImageID bgImg_;
	ImageID bgDownImg_;
	ImageID img_;
	float bgAngle_ = 0.0f;
	float angle_ = 0.0f;
	bool flipImageH_ = false;
	float minimumAlpha_ = 0.0f;
	const char *artPath_ = nullptr;
	GamepadArtTexture artTex_;
};

class BoolButton : public MultiTouchButton {
public:
	BoolButton(bool *value, std::string_view key, ImageID bgImg, ImageID bgDownImg, ImageID img, float scale, UI::LayoutParams *layoutParams)
		: MultiTouchButton(key, bgImg, bgDownImg, img, scale, layoutParams), value_(value) {
	}
	bool Touch(const TouchInput &input) override;
	bool IsDownVisually() const override { return *value_; }

	UI::Event OnChange;

private:
	bool *value_;
};

class PSPButton : public MultiTouchButton {
public:
	PSPButton(int pspButtonBit, std::string_view key, ImageID bgImg, ImageID bgDownImg, ImageID img, float scale, UI::LayoutParams *layoutParams)
		: MultiTouchButton(key, bgImg, bgDownImg, img, scale, layoutParams), pspButtonBit_(pspButtonBit) {
	}
	bool Touch(const TouchInput &input) override;
	bool IsDownVisually() const override;
	// PPSSPP Classic fork: drives the staged combo delivery below.
	void Update() override;
	// PPSSPP Classic fork: the modifier bit that goes down first in a
	// staged combo (The Warriors Cross+Circle, where
	// the lowest set bit is not the modifier). 0 = default rule
	// (L when present, else the lowest set bit) - GoW/FF unchanged.
	void SetComboFirstBit(int bit) { comboFirstBit_ = bit; }
	// PPSSPP Classic fork: hold button (The Warriors Circle-tahan):
	// one tap holds the single bit for at least this many frames,
	// then releases it by itself. 0 = normal button.
	void SetHoldFrames(int frames) { holdFrames_ = frames; }
	// PPSSPP Classic fork: simultaneous combo (The Warriors Spray
	// Triangle+Circle, Strong Square+Cross): both bits go down in
	// the same frame and come up together after the minimum hold -
	// no lead-in, because Triangle alone is the action button and
	// Square alone is the light attack that opens the chain buffer;
	// the game would execute/buffer them before the second bit
	// lands. False = staged delivery as before.
	void SetComboSimultaneous(bool simultaneous) { comboSimultaneous_ = simultaneous; }
	// PPSSPP Classic fork: visual own-touch (Guitar Hero frets). A
	// fret is a single PSP bit that a stock button also carries
	// (Orange = R), so the stock visual check lit both. With this
	// set, only the touched fret animates and the stock button of
	// the same bit stays still (visual suppress, set in Touch);
	// touching the stock button does not animate the fret either.
	// Input delivery is unchanged - immediate down/up, no staging.
	void SetVisualOwnTouch(bool ownTouch) { visualOwnTouch_ = ownTouch; }
	// PPSSPP Classic fork: sequence combo (The Warriors
	// Square-Square-Cross): one tap sends the given bits one at a
	// time as separate taps (down, up, down, up, ...) in order -
	// never a chord, so the game reads a real tap-tap-tap combo
	// input. Up to 4 steps; count 0 = not a sequence button.
	void SetComboSequence(const int *bits, int count) {
		comboSequenceCount_ = count < 0 ? 0 : (count > 4 ? 4 : count);
		for (int i = 0; i < comboSequenceCount_; i++) {
			comboSequence_[i] = bits[i];
		}
	}

private:
	int pspButtonBit_;
	// PPSSPP Classic fork: staged combo delivery (Layout 2 GoW/FF
	// combos, e.g. L+Circle). The game must see L already held before
	// the second button lands, and the second button released before
	// L, so a combo press is sequenced over frames in Update():
	// stage 1 = L down, lead-in running; stage 2 = both down;
	// stage 3 = second button up, L still down, release stagger
	// running. 0 = idle. Mapping itself is unchanged.
	int comboStage_ = 0;
	int comboFrames_ = 0;
	bool comboReleased_ = false;
	int comboFirstBit_ = 0;
	int holdFrames_ = 0;
	bool comboSimultaneous_ = false;
	bool visualOwnTouch_ = false;
	// Sequence combo state (stage 4 in Update): steps to send,
	// which step is currently down (or next, while in the gap),
	// and whether that step is in its up-gap between taps.
	int comboSequence_[4] = {};
	int comboSequenceCount_ = 0;
	int comboSequenceIndex_ = 0;
	bool comboSequenceGap_ = false;
};

class PSPDpad : public GamepadComponent {
public:
	PSPDpad(ImageID arrowIndex, std::string_view key, ImageID arrowDownIndex, ImageID overlayIndex, float scale, float spacing, UI::LayoutParams *layoutParams);

	// PPSSPP Classic fork: per-arm placement, in Draw order (right,
	// down, left, up). An arm with custom == true is drawn and
	// hit-tested at the pad centre + (offX, offY) pixels with its own
	// scale, instead of at the stock spacing position; hidden == true
	// suppresses the arm entirely. CreatePadLayout fills all four
	// slots from the config (non-custom slots get the stock offsets),
	// so when nothing is custom or hidden the pad behaves exactly as
	// stock and these members change nothing.
	struct ArmOverride {
		bool custom = false;
		bool hidden = false;
		float offX = 0.0f;
		float offY = 0.0f;
		float scale = 1.0f;
	};
	void SetArmOverrides(const ArmOverride (&arms)[4]) {
		for (int i = 0; i < 4; i++) {
			armOverrides_[i] = arms[i];
		}
	}
	bool HasArmOverrides() const {
		for (int i = 0; i < 4; i++) {
			if (armOverrides_[i].custom || armOverrides_[i].hidden) {
				return true;
			}
		}
		return false;
	}

	bool Touch(const TouchInput &input) override;
	void Draw(UIContext &dc) override;
	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
	bool IsDownByTouch() const override { return down_ != 0; }
	void SetPreviewScale(float scale, float spacing) { scale_ = scale; spacing_ = spacing; }

private:
	void ProcessTouch(float x, float y, bool down, bool ignorePress);
	ImageID arrowIndex_;
	ImageID arrowDownIndex_;
	ImageID overlayIndex_;

	float scale_;
	float spacing_;

	int dragPointerId_;
	int down_;

	ArmOverride armOverrides_[4];
	// Atlas arm image size, cached by Draw/GetContentDimensions for
	// the per-arm hit test in ProcessTouch (which has no UIContext).
	mutable float armImageW_ = 0.0f;
	mutable float armImageH_ = 0.0f;
	GamepadArtTexture armArt_[4];
};

class PSPStick : public GamepadComponent {
public:
	PSPStick(ImageID bgImg, std::string_view key, ImageID stickImg, ImageID stickDownImg, int stick, float scale, UI::LayoutParams *layoutParams);

	bool Touch(const TouchInput &input) override;
	void Draw(UIContext &dc) override;
	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
	bool IsDownByTouch() const override { return dragPointerId_ != -1; }
	void SetPreviewScale(float scale) { scale_ = scale; }

protected:
	int dragPointerId_ = -1;
	ImageID bgImg_;
	ImageID stickImageIndex_;
	ImageID stickDownImg_;

	int stick_;
	float stick_size_;
	float scale_;

	float centerX_ = -1.0f;
	float centerY_ = -1.0f;
	GamepadArtTexture bgArt_;
	GamepadArtTexture headArt_;

private:
	void ProcessTouch(float x, float y, bool down);
};

class PSPCustomStick : public PSPStick {
public:
	PSPCustomStick(ImageID bgImg, const char *key, ImageID stickImg, ImageID stickDownImg, int stick, float scale, UI::LayoutParams *layoutParams);

	bool Touch(const TouchInput &input) override;
	void Draw(UIContext &dc) override;

private:
	void ProcessTouch(float x, float y, bool down);

	float posX_ = 0.0f;
	float posY_ = 0.0f;
};

struct TouchControlConfig;

// Initializes the layout from Config. if a default layout does not exist, it sets up default values
void InitPadLayout(TouchControlConfig *config, DeviceOrientation orientation, float xres, float yres, float globalScale = 1.15f);
// Lets the controls use the full width when the side insets don't reach down to them.
ViewLayoutMode TouchControlsLayoutMode();
UI::ViewGroup *CreatePadLayout(const TouchControlConfig &config, float xres, float yres, bool *pause, ControlMapper *controlMapper);

// PPSSPP Classic fork: dual touch layouts. Builds a container holding one
// GamepadEmuView per layout (config1 = Layout 1, config2 = Layout 2) plus
// the "UI" switch button that flips between them in-game, for all
// games. See DualPadLayoutView in GamepadEmu.cpp.
UI::ViewGroup *CreateDualPadLayout(const TouchControlConfig &config1, const TouchControlConfig &config2, float xres, float yres, bool *pause, ControlMapper *controlMapper, SpecialLayout2 special = SpecialLayout2::None);

// PPSSPP Classic fork: fills the default position of the Dual Layout
// "UI" switch button (g_Config.touchLayoutSwitchKey) while it is
// uninitialized (-1): top-center beside the pause button, matching
// the button's historical fixed spot. Called from EmuScreen and the
// touch layout editor, next to their InitPadLayout calls.
void InitLayoutSwitchPos(float xres, float yres);

const int D_pad_Radius = 50;
const int baseActionButtonSpacing = 60;

// Customizable buttons, press a combination of buttons specified by pspButtonBit.
class CustomButton : public MultiTouchButton {
public:
	CustomButton(uint64_t pspButtonBit, std::string_view key, bool toggle, bool repeat, ControlMapper* controllMapper, ImageID bgImg, ImageID bgDownImg, ImageID img, float scale, bool invertedContentDimension, UI::LayoutParams *layoutParams)
		: MultiTouchButton(key, bgImg, bgDownImg, img, scale, layoutParams), pspButtonBit_(pspButtonBit), toggle_(toggle), repeat_(repeat), controlMapper_(controllMapper), on_(false), invertedContentDimension_(invertedContentDimension) {
	}
	bool Touch(const TouchInput &input) override;
	void Update() override;

	bool IsDownVisually() const override;  // For visual purpose
	bool IsDownByTouch() const override;

	void GetContentDimensions(const UIContext &dc, float &w, float &h) const override;
private:
	uint64_t pspButtonBit_;
	bool toggle_;
	bool repeat_;
	int pressedFrames_ = 0;
	ControlMapper* controlMapper_;
	bool on_;
	bool invertedContentDimension_; // Swap width and height
};

struct GestureControlConfig;

class GestureGamepad : public UI::View {
public:
	explicit GestureGamepad(ControlMapper* controlMapper, int zoneIndex, UI::LayoutParams *layoutParams) : UI::View(layoutParams), controlMapper_(controlMapper), zoneIndex_(zoneIndex) {}
	~GestureGamepad();

	bool Touch(const TouchInput &input) override;
	void Update() override;
	void Draw(UIContext &dc) override;

protected:
	virtual std::string DescribeText() const override { return zoneIndex_ == 0 ? "gesture-left" : "gesture-right"; }

private:
	const GestureControlConfig &GetZone();

	int zoneIndex_;
	float lastX_ = 0.0f;
	float lastY_ = 0.0f;
	float deltaX_ = 0.0f;
	float deltaY_ = 0.0f;
	float downX_ = 0.0f;
	float downY_ = 0.0f;
	float lastTapRelease_ = 0.0f;
	float lastTouchDown_ = 0.0f;
	int dragPointerId_ = -1;
	int analogStick_ = -1;  // The stick the current drag's analog stick gesture drives, or -1.
	bool swipeLeftReleased_ = true;
	bool swipeRightReleased_ = true;
	bool swipeUpReleased_ = true;
	bool swipeDownReleased_ = true;
	bool haveDoubleTapped_ = false;
	ControlMapper* controlMapper_;
};

// Just edit this to add new image, shape or button function
namespace CustomKeyData {
	// Image list
	struct keyImage {
		ImageID i; // ImageID
		float r; // Rotation angle in degree
	};
	static const keyImage customKeyImages[] = {
		{ ImageID("I_1"), 0.0f },
		{ ImageID("I_2"), 0.0f },
		{ ImageID("I_3"), 0.0f },
		{ ImageID("I_4"), 0.0f },
		{ ImageID("I_5"), 0.0f },
		{ ImageID("I_6"), 0.0f },
		{ ImageID("I_A"), 0.0f },
		{ ImageID("I_B"), 0.0f },
		{ ImageID("I_C"), 0.0f },
		{ ImageID("I_D"), 0.0f },
		{ ImageID("I_E"), 0.0f },
		{ ImageID("I_F"), 0.0f },
		{ ImageID("I_CIRCLE"), 0.0f },
		{ ImageID("I_CROSS"), 0.0f },
		{ ImageID("I_SQUARE"), 0.0f },
		{ ImageID("I_TRIANGLE"), 0.0f },
		{ ImageID("I_L"), 0.0f },
		{ ImageID("I_R"),  0.0f },
		{ ImageID("I_START"), 0.0f },
		{ ImageID("I_SELECT"), 0.0f },
		{ ImageID("I_CROSS"), 45.0f },
		{ ImageID("I_SQUARE"), 45.0f },
		{ ImageID("I_TRIANGLE"), 180.0f },
		{ ImageID("I_ARROW"), 90.0f},
		{ ImageID("I_ARROW"), 270.0f},
		{ ImageID("I_ARROW"), 0.0f},
		{ ImageID("I_ARROW"), 180.0f},
		{ ImageID("I_GEAR"), 0.0f},
		{ ImageID("I_ROTATE_LEFT"), 0.0f},
		{ ImageID("I_ROTATE_RIGHT"), 0.0f},
		{ ImageID("I_ARROW_LEFT"), 0.0f},
		{ ImageID("I_ARROW_RIGHT"), 0.0f},
		{ ImageID("I_ARROW_UP"), 0.0f},
		{ ImageID("I_ARROW_DOWN"), 0.0f},
		{ ImageID("I_THREE_DOTS"), 0.0f},
		{ ImageID("I_EMPTY"), 0.0f},
	};

	// Shape list
	struct keyShape {
		ImageID i; // ImageID
		ImageID l; // ImageID line version
		float r; // Rotation angle in dregree
		bool f; // Flip Horizontally
		bool d; // Invert height and width for context dimension (for example for 90 degree rot)
	};
	static const keyShape customKeyShapes[] = {
		{ ImageID("I_ROUND"), ImageID("I_ROUND_LINE"), 0.0f, false, false },
		{ ImageID("I_RECT"), ImageID("I_RECT_LINE"), 0.0f, false, false },
		{ ImageID("I_RECT"), ImageID("I_RECT_LINE"), 90.0f, false, true },
		{ ImageID("I_SHOULDER"), ImageID("I_SHOULDER_LINE"), 0.0f, false, false },
		{ ImageID("I_SHOULDER"), ImageID("I_SHOULDER_LINE"), 0.0f, true, false },
		{ ImageID("I_DIR"), ImageID("I_DIR_LINE"), 270.0f, false, true },
		{ ImageID("I_DIR"), ImageID("I_DIR_LINE"), 90.0f, false, true },
		{ ImageID("I_DIR"), ImageID("I_DIR_LINE"), 180.0f, false, false },
		{ ImageID("I_DIR"), ImageID("I_DIR_LINE"), 0.0f, false, false },
		{ ImageID("I_SQUARE_SHAPE"), ImageID("I_SQUARE_SHAPE_LINE"), 0.0f, false, false },
		{ ImageID("I_EMPTY"), ImageID("I_EMPTY"), 0.0f, false, false },
	};

	// Button list
	struct keyList {
		ImageID i; // UI ImageID
		uint32_t c; // Key code
	};
	// For CustomButton. NOTE: This list can NOT be freely reordered! We store a bitmask of the indices.
	// NOTE 2: Unfortunately we messed up here, we should NOT have used ifdefs! This breaks the order.
	static const keyList g_customKeyList[] = {
		{ ImageID("I_SQUARE"), CTRL_SQUARE },
		{ ImageID("I_TRIANGLE"), CTRL_TRIANGLE },
		{ ImageID("I_CIRCLE"), CTRL_CIRCLE },
		{ ImageID("I_CROSS"), CTRL_CROSS },
		{ ImageID::invalid(), CTRL_UP },
		{ ImageID::invalid(), CTRL_DOWN },
		{ ImageID::invalid(), CTRL_LEFT },
		{ ImageID::invalid(), CTRL_RIGHT },
		{ ImageID("I_START"), CTRL_START },
		{ ImageID("I_SELECT"), CTRL_SELECT },
		{ ImageID("I_L"), CTRL_LTRIGGER },
		{ ImageID("I_R"), CTRL_RTRIGGER },
		{ ImageID::invalid(), VIRTKEY_RAPID_FIRE },
		{ ImageID::invalid(), VIRTKEY_FASTFORWARD },
		{ ImageID::invalid(), VIRTKEY_SPEED_TOGGLE },
		{ ImageID::invalid(), VIRTKEY_REWIND },
		{ ImageID::invalid(), VIRTKEY_SAVE_STATE },
		{ ImageID::invalid(), VIRTKEY_LOAD_STATE },
		{ ImageID::invalid(), VIRTKEY_NEXT_SLOT },
#if !defined(MOBILE_DEVICE)  // BAD!!
		{ ImageID::invalid(), VIRTKEY_TOGGLE_FULLSCREEN },
#endif
		{ ImageID::invalid(), VIRTKEY_SPEED_CUSTOM1 },
		{ ImageID::invalid(), VIRTKEY_SPEED_CUSTOM2 },
		{ ImageID::invalid(), VIRTKEY_TEXTURE_DUMP },
		{ ImageID::invalid(), VIRTKEY_TEXTURE_REPLACE },
		{ ImageID::invalid(), VIRTKEY_SCREENSHOT },
		{ ImageID::invalid(), VIRTKEY_MUTE_TOGGLE },
		{ ImageID::invalid(), VIRTKEY_OPENCHAT },
		{ ImageID::invalid(), VIRTKEY_ANALOG_ROTATE_CW },
		{ ImageID::invalid(), VIRTKEY_ANALOG_ROTATE_CCW },
		{ ImageID::invalid(), VIRTKEY_PAUSE },
		{ ImageID::invalid(), VIRTKEY_RESET_EMULATION },
		{ ImageID::invalid(), VIRTKEY_DEVMENU },
#ifndef MOBILE_DEVICE  // BAD!!!
		{ ImageID::invalid(), VIRTKEY_RECORD },
#endif
		{ ImageID::invalid(), VIRTKEY_AXIS_X_MIN },
		{ ImageID::invalid(), VIRTKEY_AXIS_Y_MIN },
		{ ImageID::invalid(), VIRTKEY_AXIS_X_MAX },
		{ ImageID::invalid(), VIRTKEY_AXIS_Y_MAX },
		{ ImageID::invalid(), VIRTKEY_PREVIOUS_SLOT },
		{ ImageID::invalid(), VIRTKEY_TOGGLE_TOUCH_CONTROLS },  // 38 if !MOBILE_DEVICE, 36 if MOBILE_DEVICE. See IsDownForFadeoutCheck
		{ ImageID::invalid(), VIRTKEY_TOGGLE_DEBUGGER },
		{ ImageID::invalid(), VIRTKEY_PAUSE_NO_MENU },
		{ ImageID::invalid(), VIRTKEY_TOGGLE_TILT },
		{ ImageID("I_HOME"), CTRL_HOME },
		// IMPORTANT: Only add at the end!
	};
	static_assert(ARRAY_SIZE(g_customKeyList) <= 64, "Too many key for a uint64_t bit mask");

	// image and shape come straight from the ini and index the tables above, so anything that
	// reads them has to run this first.
	inline void Sanitize(ConfigCustomButton &cfg) {
		if (cfg.image < 0 || cfg.image >= (int)ARRAY_SIZE(customKeyImages)) {
			cfg.image = 0;
		}
		if (cfg.shape < 0 || cfg.shape >= (int)ARRAY_SIZE(customKeyShapes)) {
			cfg.shape = 0;
		}
	}
};

// Gesture key only have virtual button that can work without constant press
namespace GestureKey {
	static const uint32_t keyList[] = {
		CTRL_SQUARE,
		CTRL_TRIANGLE,
		CTRL_CIRCLE,
		CTRL_CROSS,
		CTRL_UP,
		CTRL_DOWN,
		CTRL_LEFT,
		CTRL_RIGHT,
		CTRL_START,
		CTRL_SELECT,
		CTRL_LTRIGGER,
		CTRL_RTRIGGER,
		VIRTKEY_AXIS_Y_MAX,
		VIRTKEY_AXIS_Y_MIN,
		VIRTKEY_AXIS_X_MIN,
		VIRTKEY_AXIS_X_MAX, 
		VIRTKEY_SPEED_TOGGLE,
		VIRTKEY_REWIND, 
		VIRTKEY_SAVE_STATE,
		VIRTKEY_LOAD_STATE,
		VIRTKEY_PREVIOUS_SLOT,
		VIRTKEY_NEXT_SLOT,
		VIRTKEY_TEXTURE_DUMP, 
		VIRTKEY_TEXTURE_REPLACE,
		VIRTKEY_SCREENSHOT,
		VIRTKEY_MUTE_TOGGLE,
		VIRTKEY_OPENCHAT,
		VIRTKEY_PAUSE,
		VIRTKEY_DEVMENU,
#ifndef MOBILE_DEVICE
		VIRTKEY_RECORD,
#endif
		VIRTKEY_AXIS_RIGHT_X_MIN,
		VIRTKEY_AXIS_RIGHT_Y_MIN,
		VIRTKEY_AXIS_RIGHT_X_MAX,
		VIRTKEY_AXIS_RIGHT_Y_MAX,
		VIRTKEY_TOGGLE_DEBUGGER,
		VIRTKEY_TOGGLE_TILT,
		CTRL_HOME,
	};
}

// PPSSPP Classic fork: per-button Layout 2 opacity (UI/OpacityLayout2.cpp).
// Returns fallbackOpacity unchanged when the button has no stored
// percent, so unconfigured buttons and Layout 1 behave exactly as before.
float OpacityLayout2EffectiveAlpha(const char *key, float fallbackOpacity, float floorOpacity = 0.0f, bool editMode = false);

void GamepadTouch();
void GamepadResetTouch();
void GamepadUpdateOpacity(float force = -1.0f);
float GamepadGetOpacity();
