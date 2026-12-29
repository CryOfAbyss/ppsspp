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

#include <algorithm>
#include <map>
#include <memory>
#include <cstring>
#include <string>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Data/Text/I18n.h"
#include "Common/System/Display.h"
#include "Common/System/System.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/Render/TextureAtlas.h"
#include "Common/Math/math_util.h"
#include "Common/UI/Context.h"

#include "Common/Log.h"
#include "Common/TimeUtil.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/System.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/ControlMapper.h"
#include "Core/ELF/ParamSFO.h"  // IsTheWarriorsGame() DISC_ID check
#include "UI/GamepadEmu.h"
#include "UI/MCLAOverlay.h"
#include "UI/JU2Overlay.h"
#include "UI/JEOverlay.h"
#include "UI/SROverlay.h"
#include "UI/GTOverlay.h"  // SEGA Rally Revo Layout 2 khusus

const float TOUCH_SCALE_FACTOR = 1.5f;

// PPSSPP Classic fork: The Warriors detection (see GamepadEmu.h).
bool IsTheWarriorsGame() {
	if (!g_paramSFO.IsValid()) return false;
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "ULUS10213" || id == "ULES00483";
}
bool IsTekken6Game() {
	if (!g_paramSFO.IsValid()) return false;
	return g_paramSFO.GetValueString("DISC_ID") == "ULUS10466";
}
// PPSSPP Classic fork: Guitar Hero 1 PSP homebrew port (GH1DX
// Beta 2.0). Primary identity is its DISC_ID GUIT01367; title and
// boot-folder name are fallbacks in case a build ships without a
// DISC_ID (homebrew EBOOTs often do). Folder matching is on the
// normalised path so GH1-Beta-2.0 / GH1PORT / guitar-hero all hit.
bool IsGuitarHeroGame() {
	if (g_paramSFO.IsValid()) {
		if (g_paramSFO.GetValueString("DISC_ID") == "GUIT01367") return true;
		std::string title = g_paramSFO.GetValueString("TITLE");
		for (char &c : title) {
			if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
		}
		if (title.find("GH1DX") != std::string::npos || title.find("GUITAR HERO") != std::string::npos) return true;
	}
	std::string path = PSP_CoreParameter().fileToStart.ToString();
	std::string norm;
	for (char c : path) {
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) norm += c;
	}
	return norm.find("gh1beta") != std::string::npos || norm.find("gh1port") != std::string::npos ||
		norm.find("gh1dx") != std::string::npos || norm.find("guitarhero") != std::string::npos;
}

static uint32_t usedPointerMask = 0;
static uint32_t analogPointerMask = 0;

static float g_gamepadOpacity;
static double g_lastTouch;

MultiTouchButton *primaryButton[TOUCH_MAX_POINTERS]{};
std::set<int> g_activeGesturePointers;

namespace {
// PPSSPP Classic fork: shared touch-art texture cache (see
// GamepadEmu.h). Keyed by asset path, bound to one draw context.
// Only one special-overlay art set is retained at a time (the
// orig_ui/dual_ui stock sets are tiny and always kept), so playing
// several special-UI games in one session does not accumulate every
// overlay's textures - important on the 32-bit ARMv7 target.
Draw::DrawContext *g_touchArtCacheDraw = nullptr;
std::map<std::string, std::shared_ptr<ManagedTexture>> g_touchArtCache;
std::string g_touchArtCacheGroup;

std::string TouchArtGroup(const std::string &path) {
	const size_t slash = path.find('/');
	return slash == std::string::npos ? path : path.substr(0, slash);
}
}  // namespace

std::shared_ptr<ManagedTexture> GetCachedTouchArtTexture(Draw::DrawContext *draw, const char *path) {
	if (!draw || !path || !path[0]) {
		return nullptr;
	}
	if (g_touchArtCacheDraw != draw) {
		g_touchArtCache.clear();
		g_touchArtCacheGroup.clear();
		g_touchArtCacheDraw = draw;
	}
	const std::string key(path);
	const std::string group = TouchArtGroup(key);
	if (group != "orig_ui" && group != "dual_ui" && group != g_touchArtCacheGroup) {
		// A different special overlay's art set: drop the previous
		// overlay's textures (buttons still holding shared_ptrs keep
		// theirs until their views are deleted, as before).
		for (auto it = g_touchArtCache.begin(); it != g_touchArtCache.end();) {
			const std::string cachedGroup = TouchArtGroup(it->first);
			if (cachedGroup != "orig_ui" && cachedGroup != "dual_ui") {
				it = g_touchArtCache.erase(it);
			} else {
				++it;
			}
		}
		g_touchArtCacheGroup = group;
	}
	auto it = g_touchArtCache.find(key);
	if (it != g_touchArtCache.end()) {
		return it->second;
	}
	auto tex = std::make_shared<ManagedTexture>(draw, key);
	g_touchArtCache.emplace(key, tex);
	return tex;
}

void PreloadCachedTouchArtTexture(Draw::DrawContext *draw, const char *path) {
	if (std::shared_ptr<ManagedTexture> tex = GetCachedTouchArtTexture(draw, path)) {
		// Starts the async decode on first call; on later calls this
		// uploads the texture once decoding has finished, so the
		// first drawn frame already has the real art.
		tex->GetTexture();
	}
}

namespace {
bool g_touchArtCacheDeviceLost = false;
}  // namespace

void CachedTouchArtTexturesDeviceLost() {
	if (g_touchArtCacheDeviceLost) {
		return;
	}
	g_touchArtCacheDeviceLost = true;
	for (auto &entry : g_touchArtCache) {
		entry.second->DeviceLost();
	}
}

void CachedTouchArtTexturesDeviceRestored(Draw::DrawContext *draw) {
	if (!g_touchArtCacheDeviceLost) {
		return;
	}
	g_touchArtCacheDeviceLost = false;
	g_touchArtCacheDraw = draw;
	for (auto &entry : g_touchArtCache) {
		entry.second->DeviceRestored(draw);
	}
}

void GamepadUpdateOpacity(float force) {
	if (force >= 0.0f) {
		g_gamepadOpacity = force;
		return;
	}
	if (coreState == CORE_RUNTIME_ERROR || coreState == CORE_POWERDOWN || coreState == CORE_STEPPING_GE) {
		// No need to show the controls.
		g_gamepadOpacity = 0.0f;
		return;
	}

	float fadeAfterSeconds = g_Config.iTouchButtonHideSeconds;
	float fadeTransitionSeconds = std::min(fadeAfterSeconds, 0.5f);
	float opacity = g_Config.iTouchButtonOpacity / 100.0f;

	float multiplier = 1.0f;
	float secondsWithoutTouch = time_now_d() - g_lastTouch;
	if (secondsWithoutTouch >= fadeAfterSeconds && fadeAfterSeconds > 0.0f) {
		if (secondsWithoutTouch >= fadeAfterSeconds + fadeTransitionSeconds) {
			multiplier = 0.0f;
		} else {
			float secondsIntoFade = secondsWithoutTouch - fadeAfterSeconds;
			multiplier = 1.0f - (secondsIntoFade / fadeTransitionSeconds);
		}
	}

	g_gamepadOpacity = opacity * multiplier;
}

void GamepadResetTouch() {
	g_lastTouch = 0.0f;
}

void GamepadTouch() {
	g_lastTouch = time_now_d();
}

float GamepadGetOpacity() {
	return g_gamepadOpacity;
}

static u32 GetButtonColor() {
	return g_Config.iTouchButtonStyle != 0 ? 0xFFFFFF : 0xc0b080;
}

GamepadComponent::GamepadComponent(std::string_view key, UI::LayoutParams *layoutParams) : UI::View(layoutParams), key_(key) {}

static void rotateTouchHelper(float &dx, float &dy) {
	// rotates dx and dy depending on rotation count
	// modified from controlmapper.cpp
	const DisplayLayoutConfig &layout = g_Config.GetDisplayLayoutConfig(g_display.GetDeviceOrientation());
	if (!layout.bRotateControlsWithScreen) {
		return;
	}
	int rotations = 0;
	switch (layout.iInternalScreenRotation) {
	case ROTATION_LOCKED_HORIZONTAL180: rotations = 2; break;
	case ROTATION_LOCKED_VERTICAL:      rotations = 3; break;
	case ROTATION_LOCKED_VERTICAL180:   rotations = 1; break;
	}
	for (int i = 0; i < rotations; i ++) {
		float tempVal = dx;
		dx = - dy;
		dy = tempVal;
	}
}

std::string GamepadComponent::DescribeText() const {
	return key_;
}

void MultiTouchButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(bgImg_);
	if (image) {
		w = image->w * scale_;
		h = image->h * scale_;
	} else {
		w = 0.0f;
		h = 0.0f;
	}
}

bool MultiTouchButton::CanGlide() const {
	return g_Config.bTouchGliding;
}

bool MultiTouchButton::Touch(const TouchInput &input) {
	// input.id comes from platform-specific touch/pointer IDs. Most of our
	// platforms try to remap to [0, TOUCH_MAX_POINTERS), and all will be updated
	// to do that in the future.
	if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
		return false;
	}

	bool retval = GamepadComponent::Touch(input);
	if ((input.flags & TouchInputFlags::DOWN) && bounds_.Contains(input.x, input.y)) {
		pointerDownMask_ |= 1 << input.id;
		usedPointerMask |= 1 << input.id;
		if (CanGlide() && !primaryButton[input.id])
			primaryButton[input.id] = this;
	}
	if (input.flags & TouchInputFlags::MOVE) {
		if (!(input.flags & TouchInputFlags::MOUSE) || input.buttons) {
			bool ignorePress = false;
			if (g_activeGesturePointers.count(input.id)) {
				// Don't start a button touch if dragging and this pointer is already being used for a gesture.
				ignorePress = true;
			}
			if (bounds_.Contains(input.x, input.y) && !(analogPointerMask & (1 << input.id))) {
				if (!ignorePress) {
					if (CanGlide() && !primaryButton[input.id]) {
						primaryButton[input.id] = this;
					}
					pointerDownMask_ |= 1 << input.id;
				}
			} else if (primaryButton[input.id] != this) {
				pointerDownMask_ &= ~(1 << input.id);
			}
		}
	}
	if (input.flags & TouchInputFlags::UP) {
		pointerDownMask_ &= ~(1 << input.id);
		usedPointerMask &= ~(1 << input.id);
		primaryButton[input.id] = nullptr;
	}
	if (input.flags & TouchInputFlags::RELEASE_ALL) {
		pointerDownMask_ = 0;
		usedPointerMask = 0;
	}
	return retval;
}

bool GamepadArtTexture::Draw(UIContext &dc, const char *path, float cx, float cy, float w, float h, uint32_t color) {
	if (!tex_ || path_ != path) {
		path_ = path;
		tex_ = GetCachedTouchArtTexture(dc.GetDrawContext(), path);
	}
	if (!tex_) {
		return false;
	}
	Draw::Texture *texture = tex_->GetTexture();
	if (!texture) {
		return false;
	}
	dc.Flush();
	dc.GetDrawContext()->BindTexture(0, texture);
	dc.Draw()->Rect(cx - w * 0.5f, cy - h * 0.5f, w, h, color);
	dc.Flush();
	dc.RebindTexture();
	return true;
}

void MultiTouchButton::Draw(UIContext &dc) {
	float opacity = std::max(g_gamepadOpacity, minimumAlpha_);
	if (!opacityLayout2Key_.empty()) {
		// Layout 2 khusus button with a stored per-button percent.
		opacity = OpacityLayout2EffectiveAlpha(opacityLayout2Key_.c_str(), opacity, minimumAlpha_);
	}
	if (opacity <= 0.0f)
		return;

	float scale = scale_;
	if (IsDownVisually()) {
		if (g_Config.iTouchButtonStyle == 2) {
			opacity *= 1.35f;
		} else {
			scale *= TOUCH_SCALE_FACTOR;
			opacity *= 1.15f;
		}
	}

	uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);
	uint32_t downBg = colorAlpha(0xFFFFFF, opacity * 0.5f);
	uint32_t color = colorAlpha(0xFFFFFF, opacity);

	// PPSSPP Classic fork: with loose PNG art assigned, the PNG (which
	// contains both the button disc and its glyph) replaces the atlas
	// background+glyph draws below, drawn into the same rect the atlas
	// background would have occupied (atlas size * scale, centred on
	// the button), reusing the down-state scale/opacity treatment
	// computed above. The horizontal flip is deliberately not applied
	// to the texture: it only mirrors the stock shoulder silhouette,
	// while the new round art must keep its glyph readable (the stock
	// glyph is never flipped either). Rotated buttons (custom keys)
	// keep atlas rendering. While the texture is still loading, fall
	// through to the atlas art so the button never disappears.
	const bool dpadArt = artPath_ && !std::strncmp(artPath_, "orig_ui/DPAD_", 13);
	if (artPath_ && (dpadArt || (angle_ == 0.0f && bgAngle_ == 0.0f))) {
		const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(bgImg_);
		// PPSSPP Classic fork: the stock D-pad arm is ONE atlas image
		// rotated to the four directions, so up/down arms occupy the
		// swapped rect (h x w) of left/right (w x h) - all four arms
		// exactly the same size. The pre-rotated PNG art must be
		// drawn into that same swapped rect for up/down, otherwise
		// those arms render smaller than left/right (owner report).
		const bool verticalArm = dpadArt && (std::strstr(artPath_, "DPAD_UP") || std::strstr(artPath_, "DPAD_DOWN"));
		const float artW = image ? (verticalArm ? image->h : image->w) * scale : 0.0f;
		const float artH = image ? (verticalArm ? image->w : image->h) * scale : 0.0f;
		if (image && artTex_.Draw(dc, artPath_, bounds_.centerX(), bounds_.centerY(), artW, artH, color)) {
			return;
		}
	}

	if (IsDownVisually() && g_Config.iTouchButtonStyle == 2) {
		if (bgImg_ != bgDownImg_)
			dc.Draw()->DrawImageRotated(bgDownImg_, bounds_.centerX(), bounds_.centerY(), scale, bgAngle_ * (M_PI * 2 / 360.0f), downBg, flipImageH_);
	}

	dc.Draw()->DrawImageRotated(bgImg_, bounds_.centerX(), bounds_.centerY(), scale, bgAngle_ * (M_PI * 2 / 360.0f), colorBg, flipImageH_);

	float x = bounds_.centerX();
	float y = bounds_.centerY();
	// Hack round the fact that the center of the rectangular picture the triangle is contained in
	// is not at the "weight center" of the triangle. Same for fast-forward.
	if (img_ == ImageID("I_TRIANGLE"))
		y -= 2.8f * scale;
	if (img_ == ImageID("I_FAST_FORWARD_LINE"))
		x += 2.0f * scale;
	dc.Draw()->DrawImageRotated(img_, x, y, scale, angle_ * (M_PI * 2 / 360.0f), color);
}

bool BoolButton::Touch(const TouchInput &input) {
	bool lastDown = pointerDownMask_ != 0;
	bool retval = MultiTouchButton::Touch(input);
	bool down = pointerDownMask_ != 0;

	if (down != lastDown) {
		*value_ = down;
		UI::EventParams params{ this };
		params.a = down;
		OnChange.Trigger(params);
	}
	return retval;
}

// PPSSPP Classic fork: combo buttons (Layout 2 GoW/FF) carry several
// PSP bits in one PSPButton. The stock visual check lights a button
// when ANY of its bits is down, so pressing one combo (e.g. L+Circle)
// also animated every other combo sharing L, plus the L and Circle
// buttons themselves. Track which bits a touched combo is holding so
// only the touched combo animates; the constituent single buttons
// stay still unless touched themselves. Refcounted per bit because
// several combos share L.
static int g_comboVisualSuppress[32] = {};

static bool IsComboButton(uint32_t bits) {
	return (bits & (bits - 1)) != 0;
}

static void AdjustComboVisualSuppress(uint32_t bits, int delta) {
	for (int i = 0; i < 32; i++) {
		if (bits & (1u << i)) {
			g_comboVisualSuppress[i] += delta;
			if (g_comboVisualSuppress[i] < 0) {
				g_comboVisualSuppress[i] = 0;
			}
		}
	}
}

// PPSSPP Classic fork: staged combo delivery. L goes down first,
// the second button follows a few frames later (Update), stays down
// while held, and on release the second button goes up first and L
// follows a few frames after that - the order the game checks for
// (GoW L+Circle/Square/Triangle, FF Type-0 L+R). A tap shorter than
// the lead-in still delivers the second button for a minimum span,
// so it registers as a real press. Only the timing changes; the
// button mapping is exactly the combo's bits, as before.
static constexpr int COMBO_LEAD_IN_FRAMES = 3;
static constexpr int COMBO_MIN_HOLD_FRAMES = 5;
static constexpr int COMBO_RELEASE_FRAMES = 3;
// Sequence combo (Warriors Square-Square-Cross): each step is a
// real separate tap - down this many frames, fully up for the gap,
// then the next step. 5+5 frames at 60fps is a ~167ms tap period,
// clearly readable as tap-tap-tap (never a chord) while still
// landing inside the game's combo window.
static constexpr int SEQUENCE_DOWN_FRAMES = 5;
static constexpr int SEQUENCE_GAP_FRAMES = 5;

static uint32_t ComboFirstBit(uint32_t bits, uint32_t explicitFirst = 0) {
	// The Warriors combos name their modifier explicitly (Cross in
	// Cross+Circle): the lowest set bit is
	// the wrong button there. Every other combo keeps the old rule:
	// L is the modifier in every GoW/FF Layout 2 combo; fall back to
	// the lowest set bit for any combo without L.
	if (explicitFirst != 0 && (bits & explicitFirst) == explicitFirst) {
		return explicitFirst;
	}
	if (bits & CTRL_LTRIGGER) {
		return CTRL_LTRIGGER;
	}
	return bits & (~bits + 1u);
}

bool PSPButton::Touch(const TouchInput &input) {
	bool lastDown = pointerDownMask_ != 0;
	bool retval = MultiTouchButton::Touch(input);
	bool down = pointerDownMask_ != 0;
	const bool combo = IsComboButton(pspButtonBit_);
	// PPSSPP Classic fork: hold button (The Warriors Circle-tahan):
	// a single bit that stays down for a minimum span after one tap
	// (Update releases it), sequenced like a combo so only this
	// button animates and the stock Circle button stays still.
	const bool hold = holdFrames_ > 0 && !combo;
	const bool sequence = comboSequenceCount_ > 0;
	if ((combo || hold || sequence) && (input.flags & TouchInputFlags::RELEASE_ALL)) {
		// Layout switch / focus loss: never leave a staged combo
		// half-held (Update may not run while this pad is hidden).
		if (comboStage_ != 0) {
			__CtrlUpdateButtons(0, pspButtonBit_);
			AdjustComboVisualSuppress(pspButtonBit_, -1);
			comboStage_ = 0;
			comboFrames_ = 0;
			comboReleased_ = false;
			comboSequenceIndex_ = 0;
			comboSequenceGap_ = false;
		}
		return retval;
	}
	if (down && !lastDown) {
		if (g_Config.bHapticFeedback) {
			System_Vibrate(HAPTIC_VIRTUAL_KEY);
		}
		if (sequence) {
			// One tap runs the whole tap-tap-tap sequence by
			// itself (Update steps it); holding the finger
			// does not repeat it, and a re-press while it is
			// still running is ignored so steps never overlap.
			if (comboStage_ == 0) {
				AdjustComboVisualSuppress(pspButtonBit_, 1);
				__CtrlUpdateButtons(comboSequence_[0], 0);
				comboStage_ = 4;
				comboFrames_ = 0;
				comboSequenceIndex_ = 0;
				comboSequenceGap_ = false;
			}
			comboReleased_ = false;
		} else if (hold) {
			if (comboStage_ == 0) {
				AdjustComboVisualSuppress(pspButtonBit_, 1);
				__CtrlUpdateButtons(pspButtonBit_, 0);
			}
			// (Re-)press starts a fresh minimum hold.
			comboStage_ = 2;
			comboFrames_ = 0;
			comboReleased_ = false;
		} else if (combo && comboSimultaneous_) {
			// Simultaneous combo (Warriors Spray, Strong): both bits
			// land in the same frame, straight to stage 2; Update
			// releases both together once the minimum hold elapsed.
			if (comboStage_ == 0) {
				AdjustComboVisualSuppress(pspButtonBit_, 1);
				__CtrlUpdateButtons(pspButtonBit_, 0);
				comboStage_ = 2;
				comboFrames_ = 0;
			}
			comboReleased_ = false;
		} else if (combo) {
			const uint32_t firstBit = ComboFirstBit(pspButtonBit_, comboFirstBit_);
			if (comboStage_ == 0) {
				AdjustComboVisualSuppress(pspButtonBit_, 1);
				__CtrlUpdateButtons(firstBit, 0);
				comboStage_ = 1;
				comboFrames_ = 0;
			} else if (comboStage_ == 3) {
				// Re-pressed during the release stagger: the modifier
				// is still down, so the second button lands right away.
				__CtrlUpdateButtons(pspButtonBit_ & ~firstBit, 0);
				comboStage_ = 2;
				comboFrames_ = COMBO_MIN_HOLD_FRAMES;
			}
			comboReleased_ = false;
		} else {
			if (visualOwnTouch_) {
				AdjustComboVisualSuppress(pspButtonBit_, 1);
			}
			__CtrlUpdateButtons(pspButtonBit_, 0);
		}
	} else if (lastDown && !down) {
		if (combo || hold || sequence) {
			// Update() finishes the sequence (second button up
			// first, then the modifier; the hold button up once its
			// minimum hold has elapsed).
			comboReleased_ = true;
		} else {
			__CtrlUpdateButtons(0, pspButtonBit_);
			if (visualOwnTouch_) {
				AdjustComboVisualSuppress(pspButtonBit_, -1);
			}
		}
	}
	return retval;
}

void PSPButton::Update() {
	MultiTouchButton::Update();
	const uint32_t firstBit = ComboFirstBit(pspButtonBit_, comboFirstBit_);
	if (comboStage_ == 1) {
		if (++comboFrames_ >= COMBO_LEAD_IN_FRAMES) {
			__CtrlUpdateButtons(pspButtonBit_ & ~firstBit, 0);
			comboStage_ = 2;
			comboFrames_ = 0;
		}
	} else if (comboStage_ == 2) {
		comboFrames_++;
		if (holdFrames_ > 0 && !IsComboButton(pspButtonBit_)) {
			// Hold button: up by itself once the minimum hold has
			// elapsed and the finger is off (holding the finger down
			// longer keeps it down, like a real held button).
			if (comboReleased_ && comboFrames_ >= holdFrames_) {
				__CtrlUpdateButtons(0, pspButtonBit_);
				AdjustComboVisualSuppress(pspButtonBit_, -1);
				comboStage_ = 0;
				comboFrames_ = 0;
				comboReleased_ = false;
			}
		} else if (comboReleased_ && comboFrames_ >= COMBO_MIN_HOLD_FRAMES) {
			if (comboSimultaneous_) {
				// Both bits come up together, same frame.
				__CtrlUpdateButtons(0, pspButtonBit_);
				AdjustComboVisualSuppress(pspButtonBit_, -1);
				comboStage_ = 0;
				comboReleased_ = false;
			} else {
				__CtrlUpdateButtons(0, pspButtonBit_ & ~firstBit);
				comboStage_ = 3;
			}
			comboFrames_ = 0;
		}
	} else if (comboStage_ == 3) {
		if (++comboFrames_ >= COMBO_RELEASE_FRAMES) {
			__CtrlUpdateButtons(0, firstBit);
			AdjustComboVisualSuppress(pspButtonBit_, -1);
			comboStage_ = 0;
			comboFrames_ = 0;
			comboReleased_ = false;
		}
	} else if (comboStage_ == 4) {
		// Sequence combo: finish the current tap, sit fully up
		// for the gap, then tap the next step. Runs to the end
		// even after the finger lifts, like the hold button.
		if (++comboFrames_ >= (comboSequenceGap_ ? SEQUENCE_GAP_FRAMES : SEQUENCE_DOWN_FRAMES)) {
			comboFrames_ = 0;
			if (comboSequenceGap_) {
				__CtrlUpdateButtons(comboSequence_[comboSequenceIndex_], 0);
				comboSequenceGap_ = false;
			} else {
				__CtrlUpdateButtons(0, comboSequence_[comboSequenceIndex_]);
				comboSequenceIndex_++;
				if (comboSequenceIndex_ >= comboSequenceCount_) {
					AdjustComboVisualSuppress(pspButtonBit_, -1);
					comboStage_ = 0;
					comboSequenceIndex_ = 0;
					comboReleased_ = false;
				} else {
					comboSequenceGap_ = true;
				}
			}
		}
	}
}

bool CustomButton::IsDownVisually() const {
	return (toggle_ && on_) || (!toggle_ && pointerDownMask_ != 0);
}

bool CustomButton::IsDownByTouch() const {
	// This check is due to a stupid mistake, see the header.
#ifdef MOBILE_DEVICE
	constexpr int bitNumber = 36;
#else
	constexpr int bitNumber = 38;
#endif
	if (pspButtonBit_ & (1ULL << bitNumber)) {
		return false;
	}
	// VIRTKEY_TOGGLE_TOUCH_CONTROLS from g_customKeyList

	return !toggle_ && pointerDownMask_ != 0;
}

void CustomButton::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	MultiTouchButton::GetContentDimensions(dc, w, h);
	if (invertedContentDimension_) {
		float tmp = w;
		w = h;
		h = tmp;
	}
}

bool CustomButton::Touch(const TouchInput &input) {
	using namespace CustomKeyData;
	bool lastDown = pointerDownMask_ != 0;
	bool retval = MultiTouchButton::Touch(input);
	bool down = pointerDownMask_ != 0;

	if (down && !lastDown) {
		if (g_Config.bHapticFeedback)
			System_Vibrate(HAPTIC_VIRTUAL_KEY);

		if (!repeat_) {
			for (int i = 0; i < ARRAY_SIZE(g_customKeyList); i++) {
				if (pspButtonBit_ & (1ULL << i)) {
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, g_customKeyList[i].c, (on_ && toggle_) ? KeyInputFlags::UP : KeyInputFlags::DOWN);
				}
			}
		}
		on_ = toggle_ ? !on_ : true;
	} else if (!toggle_ && lastDown && !down) {
		if (!repeat_) {
			for (int i = 0; i < ARRAY_SIZE(g_customKeyList); i++) {
				if (pspButtonBit_ & (1ULL << i)) {
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, g_customKeyList[i].c, KeyInputFlags::UP);
				}
			}
		}
		on_ = false;
	}
	return retval;
}

void CustomButton::Update() {
	MultiTouchButton::Update();
	using namespace CustomKeyData;

	if (repeat_) {
		// Give the game some time to process the input, frame based so it's faster when fast-forwarding.
		static constexpr int DOWN_FRAME = 5;

		if (pressedFrames_ == 2*DOWN_FRAME) {
			pressedFrames_ = 0;
		} else if (pressedFrames_ == DOWN_FRAME) {
			for (int i = 0; i < ARRAY_SIZE(g_customKeyList); i++) {
				if (pspButtonBit_ & (1ULL << i)) {
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, g_customKeyList[i].c, KeyInputFlags::UP);
				}
			}
		} else if (on_ && pressedFrames_ == 0) {
			for (int i = 0; i < ARRAY_SIZE(g_customKeyList); i++) {
				if (pspButtonBit_ & (1ULL << i)) {
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, g_customKeyList[i].c, KeyInputFlags::DOWN);
				}
			}
			pressedFrames_ = 1;
		}

		if (pressedFrames_ > 0)
			pressedFrames_++;
	}
}

bool PSPButton::IsDownVisually() const {
	if (visualOwnTouch_) {
		// Guitar Hero fret: only its own touch animates it. The
		// stock button sharing the bit (Orange fret = R shoulder)
		// is held still by the visual suppress set in Touch, and
		// touching that stock button (or a physical pad) does not
		// animate the fret.
		return pointerDownMask_ != 0;
	}
	const uint32_t visual = __CtrlPeekButtonsVisual();
	if (holdFrames_ > 0 && !IsComboButton(pspButtonBit_)) {
		// Hold button: only this button animates, for the whole
		// held span; the stock button of the same bit stays still
		// (visual suppress, set in Touch).
		return pointerDownMask_ != 0 || comboStage_ != 0;
	}
	if (comboSequenceCount_ > 0) {
		// Sequence button (Warriors Square-Square-Cross): only its
		// own touch animates it. Its bitmask is identical to the
		// Strong Square+Cross chord, so the visual-bits check below
		// would light it up whenever Strong is pressed (and a
		// physical Square+Cross chord is Strong, not the sequence).
		return pointerDownMask_ != 0 || comboStage_ != 0;
	}
	if (IsComboButton(pspButtonBit_)) {
		// Only this combo animates: touched itself, or (physical
		// pad) every one of its bits down together. Sharing one
		// bit (L) with the pressed combo is not enough.
		return pointerDownMask_ != 0 || comboStage_ != 0 || (visual & (uint32_t)pspButtonBit_) == (uint32_t)pspButtonBit_;
	}
	if (pointerDownMask_ == 0) {
		// A touched combo holding this bit must not animate the
		// single button; touching the button itself still does.
		for (int i = 0; i < 32; i++) {
			if ((pspButtonBit_ & (1u << i)) && g_comboVisualSuppress[i] > 0) {
				return false;
			}
		}
	}
	return (visual & (uint32_t)pspButtonBit_) != 0;
}

// PPSSPP Classic fork: shared by PSPDpad::Draw and ::ProcessTouch -
// how many quarter turns the on-screen D-pad arms are rotated against
// the PSP directions they represent.
static int TouchDPadRotations() {
	int rotations = 0;
	const DisplayLayoutConfig &layout = g_Config.GetDisplayLayoutConfig(g_display.GetDeviceOrientation());
	if (layout.bRotateControlsWithScreen) {
		switch (layout.iInternalScreenRotation) {
		case ROTATION_LOCKED_HORIZONTAL180: rotations = 2; break;
		case ROTATION_LOCKED_VERTICAL:      rotations = 3; break;
		case ROTATION_LOCKED_VERTICAL180:   rotations = 1; break;
		}
	}
	return rotations;
}

PSPDpad::PSPDpad(ImageID arrowIndex, std::string_view key, ImageID arrowDownIndex, ImageID overlayIndex, float scale, float spacing, UI::LayoutParams *layoutParams)
	: GamepadComponent(key, layoutParams), arrowIndex_(arrowIndex), arrowDownIndex_(arrowDownIndex), overlayIndex_(overlayIndex),
		scale_(scale), spacing_(spacing), dragPointerId_(-1), down_(0) {
}

void PSPDpad::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(arrowIndex_);
	if (image) {
		armImageW_ = image->w;
		armImageH_ = image->h;
		w = 2.0f * D_pad_Radius * spacing_ + image->w * scale_;
		h = w;
		// PPSSPP Classic fork: grow (symmetrically, so the centre
		// stays on the pad's anchor) until every custom arm fits
		// inside the bounds - touches are only delivered to points
		// within them.
		for (int i = 0; i < 4; i++) {
			if (armOverrides_[i].custom) {
				const float ew = (fabsf(armOverrides_[i].offX) + image->w * armOverrides_[i].scale * 0.5f) * 2.0f;
				const float eh = (fabsf(armOverrides_[i].offY) + image->h * armOverrides_[i].scale * 0.5f) * 2.0f;
				if (ew > w) {
					w = ew;
				}
				if (eh > h) {
					h = eh;
				}
			}
		}
	} else {
		w = 0.0f;
		h = 0.0f;
	}
}

bool PSPDpad::Touch(const TouchInput &input) {
	// See the comment in MultiTouchButton::Touch().
	if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
		return false;
	}

	bool retval = GamepadComponent::Touch(input);

	if (input.flags & TouchInputFlags::RELEASE_ALL) {
		// PPSSPP Classic fork: without this, a D-pad direction held while
		// the touch layout is switched (or focus is lost) would never be
		// released. Mirrors PSPStick's RELEASE_ALL branch.
		if (dragPointerId_ != -1) {
			dragPointerId_ = -1;
			usedPointerMask = 0;
			ProcessTouch(input.x, input.y, false, false);
		}
		return retval;
	}

	if (input.flags & TouchInputFlags::DOWN) {
		if (dragPointerId_ == -1 && bounds_.Contains(input.x, input.y)) {
			dragPointerId_ = input.id;
			usedPointerMask |= 1 << input.id;
			ProcessTouch(input.x, input.y, true, false);
		}
	}
	if (input.flags & TouchInputFlags::MOVE) {
		if (!(input.flags & TouchInputFlags::MOUSE) || input.buttons) {
			bool ignorePress = false;
			if (g_activeGesturePointers.count(input.id)) {
				// Don't start a dpad touch if dragging and this pointer is already being used for a gesture.
				ignorePress = true;
			}

			if (dragPointerId_ == -1 && bounds_.Contains(input.x, input.y) && !(analogPointerMask & (1 << input.id))) {
				dragPointerId_ = input.id;
			}

			if (input.id == dragPointerId_) {
				ProcessTouch(input.x, input.y, true, ignorePress);
			}
		}
	}
	if (input.flags & TouchInputFlags::UP) {
		if (input.id == dragPointerId_) {
			dragPointerId_ = -1;
			usedPointerMask &= ~(1 << input.id);
			ProcessTouch(input.x, input.y, false, false);
		}
	}
	return retval;
}

void PSPDpad::ProcessTouch(float x, float y, bool down, bool ignorePress) {
	// PPSSPP Classic fork: with any arm custom-placed or hidden, the
	// radial stock logic below no longer describes the pad. Instead
	// an arm is pressed while the pointer is inside its disc (in
	// screen space; the slot-to-direction remap is the same one Draw
	// uses). Overlapping discs can be hit at once, so diagonals still
	// work, and hidden arms never fire. Releases (down == false)
	// still flow through the stock path, which zeroes the mask.
	if (down && HasArmOverrides() && armImageW_ > 0.0f) {
		static const int dir[4] = { CTRL_RIGHT, CTRL_DOWN, CTRL_LEFT, CTRL_UP };
		const int rotations = TouchDPadRotations();
		int rotatedDir[4];
		for (int i = 0; i < 4; i++) {
			rotatedDir[i] = dir[(i + rotations) % 4];
		}
		int ctrlMask = 0;
		for (int i = 0; i < 4; i++) {
			const ArmOverride &arm = armOverrides_[i];
			if (arm.hidden) {
				continue;
			}
			const float ax = bounds_.centerX() + arm.offX;
			const float ay = bounds_.centerY() + arm.offY;
			// Disc slightly larger than the drawn arm, so adjacent
			// arms at stock spacing overlap a little, like the
			// radial logic's diagonal zones.
			const float ndx = (x - ax) / (armImageW_ * arm.scale * 0.6f);
			const float ndy = (y - ay) / (armImageH_ * arm.scale * 0.6f);
			if (ndx * ndx + ndy * ndy <= 1.0f) {
				ctrlMask |= rotatedDir[i];
			}
		}
		int lastDown = down_;
		int pressed = ctrlMask & ~lastDown;
		int released = (~ctrlMask) & lastDown;
		down_ = ctrlMask;
		bool vibrate = false;
		for (int i = 0; i < 4; i++) {
			if (!ignorePress && (pressed & dir[i])) {
				vibrate = true;
				__CtrlUpdateButtons(dir[i], 0);
			}
			if (released & dir[i]) {
				__CtrlUpdateButtons(0, dir[i]);
			}
		}
		if (vibrate && g_Config.bHapticFeedback) {
			System_Vibrate(HAPTIC_VIRTUAL_KEY);
		}
		return;
	}

	float stick_size = bounds_.w;
	float inv_stick_size = 1.0f / stick_size;
	const float deadzone = 0.05f;

	float dx = (x - bounds_.centerX()) * inv_stick_size;
	float dy = (y - bounds_.centerY()) * inv_stick_size;
	float rad = sqrtf(dx * dx + dy * dy);
	rotateTouchHelper(dx, dy);
	if (!g_Config.bStickyTouchDPad && (rad < deadzone || fabs(dx) > 0.5f || fabs(dy) > 0.5))
		down = false;

	int ctrlMask = 0;
	bool fourWay = g_Config.bDisableDpadDiagonals || rad < 0.2f;
	if (down) {
		if (fourWay) {
			int direction = (int)(floorf((atan2f(dy, dx) / (2 * M_PI) * 4) + 0.5f)) & 3;
			switch (direction) {
			case 0: ctrlMask = CTRL_RIGHT; break;
			case 1: ctrlMask = CTRL_DOWN; break;
			case 2: ctrlMask = CTRL_LEFT; break;
			case 3: ctrlMask = CTRL_UP; break;
			}
			// 4 way pad
		} else {
			// 8 way pad
			int direction = (int)(floorf((atan2f(dy, dx) / (2 * M_PI) * 8) + 0.5f)) & 7;
			switch (direction) {
			case 0: ctrlMask = CTRL_RIGHT; break;
			case 1: ctrlMask = CTRL_RIGHT | CTRL_DOWN; break;
			case 2: ctrlMask = CTRL_DOWN; break;
			case 3: ctrlMask = CTRL_DOWN | CTRL_LEFT; break;
			case 4: ctrlMask = CTRL_LEFT; break;
			case 5: ctrlMask = CTRL_UP | CTRL_LEFT; break;
			case 6: ctrlMask = CTRL_UP; break;
			case 7: ctrlMask = CTRL_UP | CTRL_RIGHT; break;
			}
		}
	}

	int lastDown = down_;
	int pressed = ctrlMask & ~lastDown;
	int released = (~ctrlMask) & lastDown;
	down_ = ctrlMask;
	bool vibrate = false;
	static const int dir[4] = { CTRL_RIGHT, CTRL_DOWN, CTRL_LEFT, CTRL_UP };
	for (int i = 0; i < 4; i++) {
		if (!ignorePress && (pressed & dir[i])) {
			vibrate = true;
			__CtrlUpdateButtons(dir[i], 0);
		}
		if (released & dir[i]) {
			__CtrlUpdateButtons(0, dir[i]);
		}
	}
	if (vibrate && g_Config.bHapticFeedback) {
		System_Vibrate(HAPTIC_VIRTUAL_KEY);
	}
}

void PSPDpad::Draw(UIContext &dc) {
	float opacity = g_gamepadOpacity;
	if (opacity <= 0.0f && opacityLayout2Key_.empty())
		return;
	// from control mapper.cpp
	const int rotations = TouchDPadRotations();
	static const float xoff[4] = {1, 0, -1, 0};
	static const float yoff[4] = {0, 1, 0, -1};
	static const int dir[4] = {CTRL_RIGHT, CTRL_DOWN, CTRL_LEFT, CTRL_UP};
	// shitfs right by amount of rotations (accounts for overflow)
	int rotatedDir[4];
	for (int i = 0; i < 4; i ++) {
		rotatedDir[i] = dir[(i+rotations)%4];
	}
	int buttons = __CtrlPeekButtons();
	float r = D_pad_Radius * spacing_;
	if (const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(arrowIndex_)) {
		armImageW_ = image->w;
		armImageH_ = image->h;
	}
	for (int i = 0; i < 4; i++) {
		// PPSSPP Classic fork: per-arm placement - a hidden arm is
		// not drawn at all; a custom arm sits at its own centre with
		// its own scale. Non-custom arms use the stock formula.
		const ArmOverride &arm = armOverrides_[i];
		if (arm.hidden) {
			continue;
		}
		const float armScale = arm.custom ? arm.scale : scale_;
		bool isDown = (buttons & rotatedDir[i]) != 0;
		float x = arm.custom ? bounds_.centerX() + arm.offX : bounds_.centerX() + xoff[i] * r;
		float y = arm.custom ? bounds_.centerY() + arm.offY : bounds_.centerY() + yoff[i] * r;
		float x2 = x + xoff[i] * 10.f * armScale;
		float y2 = y + yoff[i] * 10.f * armScale;
		float angle = i * (M_PI / 2.0f);
		float imgScale = isDown ? armScale * TOUCH_SCALE_FACTOR : armScale;
		float imgOpacity = opacity;
		if (!opacityLayout2Key_.empty()) {
			// Per-arm Layout 2 opacity (right, down, left, up).
			static const char *armKeys[4] = { "D-pad right", "D-pad down", "D-pad left", "D-pad up" };
			imgOpacity = OpacityLayout2EffectiveAlpha(armKeys[i], opacity);
			if (imgOpacity <= 0.0f) {
				continue;
			}
		}

		if (isDown && g_Config.iTouchButtonStyle == 2) {
			imgScale = armScale;
			imgOpacity *= 1.35f;

			uint32_t downBg = colorAlpha(0x00FFFFFF, imgOpacity * 0.5f);
			if (arrowIndex_ != arrowDownIndex_)
				dc.Draw()->DrawImageRotated(arrowDownIndex_, x, y, imgScale, angle + PI, downBg, false);
		}

		uint32_t colorBg = colorAlpha(GetButtonColor(), imgOpacity);
		uint32_t color = colorAlpha(0xFFFFFF, imgOpacity);

		// PPSSPP Classic fork: v3 wedge art per arm, in the exact
		// rect the atlas arm image would occupy; atlas fallback
		// while the PNG loads.
		static const char *armArtPaths[4] = {
			"orig_ui/DPAD_RIGHT.png", "orig_ui/DPAD_DOWN.png",
			"orig_ui/DPAD_LEFT.png", "orig_ui/DPAD_UP.png",
		};
		// Up/down arms (i odd) occupy the rotated atlas rect, so
		// their art rect swaps w/h - same arm size in all four
		// directions, exactly like the stock rotated image.
		const float armArtW = (i % 2 == 1 ? armImageH_ : armImageW_) * imgScale;
		const float armArtH = (i % 2 == 1 ? armImageW_ : armImageH_) * imgScale;
		if (armImageW_ > 0.0f && armArt_[i].Draw(dc, armArtPaths[i], x, y, armArtW, armArtH, color)) {
			continue;
		}
		dc.Draw()->DrawImageRotated(arrowIndex_, x, y, imgScale, angle + PI, colorBg, false);
		if (overlayIndex_.isValid())
			dc.Draw()->DrawImageRotated(overlayIndex_, x2, y2, imgScale, angle + PI, color);
	}
}

PSPStick::PSPStick(ImageID bgImg, std::string_view key, ImageID stickImg, ImageID stickDownImg, int stick, float scale, UI::LayoutParams *layoutParams)
	: GamepadComponent(key, layoutParams), bgImg_(bgImg), stickImageIndex_(stickImg), stickDownImg_(stickDownImg), stick_(stick), scale_(scale) {
	stick_size_ = 50;
}

void PSPStick::GetContentDimensions(const UIContext &dc, float &w, float &h) const {
	dc.Draw()->GetAtlas()->measureImage(bgImg_, &w, &h);
	w *= scale_;
	h *= scale_;
}

void PSPStick::Draw(UIContext &dc) {
	float opacity = g_gamepadOpacity;
	if (!opacityLayout2Key_.empty()) {
		opacity = OpacityLayout2EffectiveAlpha(opacityLayout2Key_.c_str(), opacity);
	}
	if (opacity <= 0.0f)
		return;

	if (dragPointerId_ != -1 && g_Config.iTouchButtonStyle == 2) {
		opacity *= 1.35f;
	}

	uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);
	uint32_t downBg = colorAlpha(0x00FFFFFF, opacity * 0.5f);

	if (centerX_ < 0.0f) {
		centerX_ = bounds_.centerX();
		centerY_ = bounds_.centerY();
	}

	float stickX = centerX_;
	float stickY = centerY_;

	float dx, dy;
	__CtrlPeekAnalog(stick_, &dx, &dy);
	rotateTouchHelper(dx, dy);

	const TouchControlConfig &config = g_Config.GetActiveTouchControlsConfig(g_display.GetDeviceOrientation());

	if (!config.bHideStickBackground) {
		float bgW = 0.0f, bgH = 0.0f;
		dc.Draw()->GetAtlas()->measureImage(bgImg_, &bgW, &bgH);
		if (!bgArt_.Draw(dc, "orig_ui/STICK_BASE.png", stickX, stickY, bgW * scale_, bgH * scale_, colorAlpha(0xFFFFFF, opacity))) {
			dc.Draw()->DrawImage(bgImg_, stickX, stickY, 1.0f * scale_, colorBg, ALIGN_CENTER);
		}
	}
	float headScale = stick_ ? config.fRightStickHeadScale : config.fLeftStickHeadScale;
	const float headX = stickX + dx * stick_size_ * scale_;
	const float headY = stickY - dy * stick_size_ * scale_;
	if (dragPointerId_ != -1 && g_Config.iTouchButtonStyle == 2 && stickDownImg_ != stickImageIndex_) {
		dc.Draw()->DrawImage(stickDownImg_, headX, headY, 1.0f * scale_ * headScale, downBg, ALIGN_CENTER);
	}
	{
		float headW = 0.0f, headH = 0.0f;
		dc.Draw()->GetAtlas()->measureImage(stickImageIndex_, &headW, &headH);
		if (!headArt_.Draw(dc, "orig_ui/STICK_NUB.png", headX, headY, headW * scale_ * headScale, headH * scale_ * headScale, colorAlpha(0xFFFFFF, opacity))) {
			dc.Draw()->DrawImage(stickImageIndex_, headX, headY, 1.0f * scale_ * headScale, colorBg, ALIGN_CENTER);
		}
	}
}

bool PSPStick::Touch(const TouchInput &input) {
	// See the comment in MultiTouchButton::Touch().
	if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
		return false;
	}

	bool retval = GamepadComponent::Touch(input);
	if (input.flags & TouchInputFlags::RELEASE_ALL) {
		dragPointerId_ = -1;
		centerX_ = bounds_.centerX();
		centerY_ = bounds_.centerY();
		__CtrlSetAnalogXY(stick_, 0.0f, 0.0f);
		usedPointerMask = 0;
		analogPointerMask = 0;
		return retval;
	}
	if (input.flags & TouchInputFlags::DOWN) {
		const TouchControlConfig &config = g_Config.GetActiveTouchControlsConfig(g_display.GetDeviceOrientation());
		float fac = 0.5f * (stick_ ? config.fRightStickHeadScale : config.fLeftStickHeadScale)-0.5f;
		if (dragPointerId_ == -1 && bounds_.Expand(bounds_.w*fac, bounds_.h*fac).Contains(input.x, input.y)) {
			if (g_Config.bAutoCenterTouchAnalog) {
				centerX_ = input.x;
				centerY_ = input.y;
			} else {
				centerX_ = bounds_.centerX();
				centerY_ = bounds_.centerY();
			}
			dragPointerId_ = input.id;
			usedPointerMask |= 1 << input.id;
			analogPointerMask |= 1 << input.id;
			ProcessTouch(input.x, input.y, true);
			retval = true;
		}
	}
	if (input.flags & TouchInputFlags::MOVE) {
		if (input.id == dragPointerId_) {
			ProcessTouch(input.x, input.y, true);
			retval = true;
		}
	}
	if (input.flags & TouchInputFlags::UP) {
		if (input.id == dragPointerId_) {
			dragPointerId_ = -1;
			centerX_ = bounds_.centerX();
			centerY_ = bounds_.centerY();
			usedPointerMask &= ~(1 << input.id);
			analogPointerMask &= ~(1 << input.id);
			ProcessTouch(input.x, input.y, false);
			retval = true;
		}
	}
	return retval;
}

void PSPStick::ProcessTouch(float x, float y, bool down) {
	if (down && centerX_ >= 0.0f) {
		float inv_stick_size = 1.0f / (stick_size_ * scale_);

		float dx = (x - centerX_) * inv_stick_size;
		float dy = (y - centerY_) * inv_stick_size;
		rotateTouchHelper(dx, dy);
		// Do not clamp to a circle! The PSP has nearly square range!

		// Old code to clamp to a circle
		// float len = sqrtf(dx * dx + dy * dy);
		// if (len > 1.0f) {
		//	dx /= len;
		//	dy /= len;
		//}

		// Still need to clamp to a square
		dx = std::min(1.0f, std::max(-1.0f, dx));
		dy = std::min(1.0f, std::max(-1.0f, dy));

		__CtrlSetAnalogXY(stick_, dx, -dy);
	} else {
		__CtrlSetAnalogXY(stick_, 0.0f, 0.0f);
	}
}

PSPCustomStick::PSPCustomStick(ImageID bgImg, const char *key, ImageID stickImg, ImageID stickDownImg, int stick, float scale, UI::LayoutParams *layoutParams)
	: PSPStick(bgImg, key, stickImg, stickDownImg, stick, scale, layoutParams) {
}

void PSPCustomStick::Draw(UIContext &dc) {
	float opacity = g_gamepadOpacity;
	if (!opacityLayout2Key_.empty()) {
		opacity = OpacityLayout2EffectiveAlpha(opacityLayout2Key_.c_str(), opacity);
	}
	if (opacity <= 0.0f)
		return;

	if (dragPointerId_ != -1 && g_Config.iTouchButtonStyle == 2) {
		opacity *= 1.35f;
	}

	uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);
	uint32_t downBg = colorAlpha(0x00FFFFFF, opacity * 0.5f);

	if (centerX_ < 0.0f) {
		centerX_ = bounds_.centerX();
		centerY_ = bounds_.centerY();
	}

	float stickX = centerX_;
	float stickY = centerY_;

	float dx, dy;
	dx = posX_;
	dy = -posY_;

	const TouchControlConfig &config = g_Config.GetActiveTouchControlsConfig(g_display.GetDeviceOrientation());
	const float headScale = config.fRightStickHeadScale;
	if (!config.bHideStickBackground) {
		float bgW = 0.0f, bgH = 0.0f;
		dc.Draw()->GetAtlas()->measureImage(bgImg_, &bgW, &bgH);
		if (!bgArt_.Draw(dc, "orig_ui/STICK_BASE.png", stickX, stickY, bgW * scale_, bgH * scale_, colorAlpha(0xFFFFFF, opacity))) {
			dc.Draw()->DrawImage(bgImg_, stickX, stickY, 1.0f * scale_, colorBg, ALIGN_CENTER);
		}
	}
	const float headX = stickX + dx * stick_size_ * scale_;
	const float headY = stickY - dy * stick_size_ * scale_;
	if (dragPointerId_ != -1 && g_Config.iTouchButtonStyle == 2 && stickDownImg_ != stickImageIndex_) {
		dc.Draw()->DrawImage(stickDownImg_, headX, headY, 1.0f * scale_ * headScale, downBg, ALIGN_CENTER);
	}
	{
		float headW = 0.0f, headH = 0.0f;
		dc.Draw()->GetAtlas()->measureImage(stickImageIndex_, &headW, &headH);
		if (!headArt_.Draw(dc, "orig_ui/STICK_NUB.png", headX, headY, headW * scale_ * headScale, headH * scale_ * headScale, colorAlpha(0xFFFFFF, opacity))) {
			dc.Draw()->DrawImage(stickImageIndex_, headX, headY, 1.0f * scale_ * headScale, colorBg, ALIGN_CENTER);
		}
	}
}

bool PSPCustomStick::Touch(const TouchInput &input) {
	if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
		return false;
	}

	bool retval = GamepadComponent::Touch(input);
	if (input.flags & TouchInputFlags::RELEASE_ALL) {
		dragPointerId_ = -1;
		centerX_ = bounds_.centerX();
		centerY_ = bounds_.centerY();
		posX_ = 0.0f;
		posY_ = 0.0f;
		usedPointerMask = 0;
		analogPointerMask = 0;
		return false;
	}
	if (input.flags & TouchInputFlags::DOWN) {
		const TouchControlConfig &config = g_Config.GetActiveTouchControlsConfig(g_display.GetDeviceOrientation());
		float fac = 0.5f * config.fRightStickHeadScale - 0.5f;
		if (dragPointerId_ == -1 && bounds_.Expand(bounds_.w*fac, bounds_.h*fac).Contains(input.x, input.y)) {
			if (g_Config.bAutoCenterTouchAnalog) {
				centerX_ = input.x;
				centerY_ = input.y;
			} else {
				centerX_ = bounds_.centerX();
				centerY_ = bounds_.centerY();
			}
			dragPointerId_ = input.id;
			usedPointerMask |= 1 << input.id;
			analogPointerMask |= 1 << input.id;
			ProcessTouch(input.x, input.y, true);
			retval = true;
		}
	}
	if (input.flags & TouchInputFlags::MOVE) {
		if (input.id == dragPointerId_) {
			ProcessTouch(input.x, input.y, true);
			retval = true;
		}
	}
	if (input.flags & TouchInputFlags::UP) {
		if (input.id == dragPointerId_) {
			dragPointerId_ = -1;
			centerX_ = bounds_.centerX();
			centerY_ = bounds_.centerY();
			usedPointerMask &= ~(1 << input.id);
			analogPointerMask &= ~(1 << input.id);
			ProcessTouch(input.x, input.y, false);
			retval = true;
		}
	}
	return retval;
}

void PSPCustomStick::ProcessTouch(float x, float y, bool down) {
	static const int buttons[] = {0, CTRL_LTRIGGER, CTRL_RTRIGGER, CTRL_SQUARE, CTRL_TRIANGLE, CTRL_CIRCLE, CTRL_CROSS, CTRL_UP, CTRL_DOWN, CTRL_LEFT, CTRL_RIGHT, CTRL_START, CTRL_SELECT};
	static const int analogs[] = {VIRTKEY_AXIS_RIGHT_Y_MAX, VIRTKEY_AXIS_RIGHT_Y_MIN, VIRTKEY_AXIS_RIGHT_X_MIN, VIRTKEY_AXIS_RIGHT_X_MAX, VIRTKEY_AXIS_Y_MAX, VIRTKEY_AXIS_Y_MIN, VIRTKEY_AXIS_X_MIN, VIRTKEY_AXIS_X_MAX};
	u32 press = 0;
	u32 release = 0;

	auto toggle = [&](int config, bool simpleCheck, bool diagCheck = true) {
		if (config <= 0 || (size_t)config >= ARRAY_SIZE(buttons))
			return;

		if (simpleCheck && (!g_Config.bRightAnalogDisableDiagonal || diagCheck))
			press |= buttons[config];
		else
			release |= buttons[config];
	};

	auto analog = [&](float dx, float dy) {
		if (g_Config.bRightAnalogDisableDiagonal) {
			if (fabs(dx) > fabs(dy)) {
				dy = 0.0f;
			} else {
				dx = 0.0f;
			}
		}

		auto assign = [&](int config, float value) {
			if (config < ARRAY_SIZE(buttons) || config >= ARRAY_SIZE(buttons) + ARRAY_SIZE(analogs)) {
				return;
			}
			switch(analogs[config - ARRAY_SIZE(buttons)]) {
			case VIRTKEY_AXIS_Y_MAX:
				__CtrlSetAnalogY(0, value);
				break;
			case VIRTKEY_AXIS_Y_MIN:
				__CtrlSetAnalogY(0, value * -1.0f);
				break;
			case VIRTKEY_AXIS_X_MIN:
				__CtrlSetAnalogX(0, value * -1.0f);
				break;
			case VIRTKEY_AXIS_X_MAX:
				__CtrlSetAnalogX(0, value);
				break;
			case VIRTKEY_AXIS_RIGHT_Y_MAX:
				__CtrlSetAnalogY(1, value);
				break;
			case VIRTKEY_AXIS_RIGHT_Y_MIN:
				__CtrlSetAnalogY(1, value * -1.0f);
				break;
			case VIRTKEY_AXIS_RIGHT_X_MIN:
				__CtrlSetAnalogX(1, value * -1.0f);
				break;
			case VIRTKEY_AXIS_RIGHT_X_MAX:
				__CtrlSetAnalogX(1, value);
				break;
			}
		};

		// if/when we ever get iLeftAnalog settings, check stick_ for the config to use
		// let 0.0f through during centering
		if (dy >= 0.0f) {
			// down
			assign(g_Config.iRightAnalogUp, 0.0f);
			assign(g_Config.iRightAnalogDown, dy);
		}
		if (dy <= 0.0f) {
			// up
			assign(g_Config.iRightAnalogDown, 0.0f);
			assign(g_Config.iRightAnalogUp, dy * -1.0f);
		}
		if (dx <= 0.0f) {
			// left
			assign(g_Config.iRightAnalogRight, 0.0f);
			assign(g_Config.iRightAnalogLeft, dx * -1.0f);
		}
		if (dx >= 0.0f) {
			// right
			assign(g_Config.iRightAnalogLeft, 0.0f);
			assign(g_Config.iRightAnalogRight, dx);
		}
	};

	if (down && centerX_ >= 0.0f) {
		float inv_stick_size = 1.0f / (stick_size_ * scale_);

		float dx = (x - centerX_) * inv_stick_size;
		float dy = (y - centerY_) * inv_stick_size;

		dx = std::min(1.0f, std::max(-1.0f, dx));
		dy = std::min(1.0f, std::max(-1.0f, dy));

		toggle(g_Config.iRightAnalogRight, dx > 0.5f, fabs(dx) > fabs(dy));
		toggle(g_Config.iRightAnalogLeft, dx < -0.5f, fabs(dx) > fabs(dy));
		toggle(g_Config.iRightAnalogUp, dy < -0.5f, fabs(dx) <= fabs(dy));
		toggle(g_Config.iRightAnalogDown, dy > 0.5f, fabs(dx) <= fabs(dy));
		toggle(g_Config.iRightAnalogPress, true);

		analog(dx, dy);

		posX_ = dx;
		posY_ = dy;

	} else {
		toggle(g_Config.iRightAnalogRight, false);
		toggle(g_Config.iRightAnalogLeft, false);
		toggle(g_Config.iRightAnalogUp, false);
		toggle(g_Config.iRightAnalogDown, false);
		toggle(g_Config.iRightAnalogPress, false);

		analog(0.0f, 0.0f);

		posX_ = 0.0f;
		posY_ = 0.0f;
	}

	if (release || press) {
		__CtrlUpdateButtons(press, release);
	}
}

void InitPadLayout(TouchControlConfig *config, DeviceOrientation orientation, float xres, float yres, float globalScale) {
	const float scale = globalScale;
	const int halfW = xres / 2;

	const bool portrait = orientation == DeviceOrientation::Portrait;
	const float screenBottom = portrait ? (yres - yres * 0.11f) : yres;

	auto initTouchPos = [=](ConfigTouchPos *touch, float x, float y, float extraScale = 1.0f) {
		// Before the first layout the screen size can still be zero; placing a
		// button then would store inf/NaN for good. Wait for a real size.
		if (xres <= 0.0f || yres <= 0.0f)
			return;
		if (touch->x == -1.0f || touch->y == -1.0f) {
			touch->x = x / xres;
			touch->y = std::max(y, 20.0f * globalScale) / yres;
			touch->scale = scale * extraScale;
		}
	};

	// Pause button. Has some special handling, it MUST be visible on some platforms.
	float Pause_button_center_X = halfW;
	float Pause_button_center_Y = 36.0f;

	if (!System_GetPropertyBool(SYSPROP_HAS_BACK_BUTTON)) {
		// Make really sure the pause button will be visible. Setting to -1 ensures reinit.
		if (config->touchPauseKey.x < 0.0f || config->touchPauseKey.x > 1.0f) {
			config->touchPauseKey.x = -1;
		}
		if (config->touchPauseKey.y < 0.0f || config->touchPauseKey.y > 1.0f) {
			config->touchPauseKey.y = -1;
		}
		config->touchPauseKey.show = true;
	}

	initTouchPos(&config->touchPauseKey, Pause_button_center_X, Pause_button_center_Y, 0.8f);

	// PSP buttons (triangle, circle, square, cross)---------------------
	// space between the PSP buttons (triangle, circle, square and cross)
	if (config->fActionButtonSpacing < 0) {
		config->fActionButtonSpacing = 1.0f;
	}

	// Position of the circle button (the PSP circle button). It is the farthest to the left
	float Action_button_spacing = config->fActionButtonSpacing * baseActionButtonSpacing;
	int Action_button_center_X = xres - Action_button_spacing * 2;
	int Action_button_center_Y = screenBottom - Action_button_spacing * 2;
	if (config->touchRightAnalogStick.show) {
		Action_button_center_Y -= 150 * scale;
	} else if (portrait) {
		Action_button_center_Y -= 120 * scale;
	}
	initTouchPos(&config->touchActionButtonCenter, Action_button_center_X, Action_button_center_Y);

	//D-PAD (up down left right) (aka PSP cross)----------------------------
	//radius to the D-pad
	// TODO: Make configurable

	int D_pad_X = 2.5 * D_pad_Radius * scale;
	int D_pad_Y = screenBottom - D_pad_Radius * scale;
	if (config->touchAnalogStick.show) {
		D_pad_Y -= 200 * scale;
	}
	initTouchPos(&config->touchDpad, D_pad_X, D_pad_Y);

	//analog stick-------------------------------------------------------
	//keep the analog stick right below the D pad
	int analog_stick_X = D_pad_X;
	int analog_stick_Y = screenBottom - 80 * scale;
	initTouchPos(&config->touchAnalogStick, analog_stick_X, analog_stick_Y);

	//right analog stick-------------------------------------------------
	//keep the right analog stick right below the face buttons
	int right_analog_stick_X = Action_button_center_X;
	int right_analog_stick_Y = screenBottom - 80 * scale;
	initTouchPos(&config->touchRightAnalogStick, right_analog_stick_X, right_analog_stick_Y);

	//select, start, throttle--------------------------------------------
	//space between the bottom keys (space between select, start and un-throttle)
	float bottom_key_spacing = 100;
	if (g_display.dp_xres < 750) {
		bottom_key_spacing *= 0.8f;
	}

	// On IOS, nudge the bottom button up a little to avoid the task switcher.
	// Additionally, in portrait mode on any platform, move the defaults up by quite a bit - much
	// more comfortable to reach.
#if PPSSPP_PLATFORM(IOS)
	constexpr float bottom_button_Y = 80.0f;
#else
	constexpr float bottom_button_Y = 60.0f;
#endif
	if (orientation == DeviceOrientation::Portrait) {
		int start_key_X = halfW;
		int start_key_Y = screenBottom - bottom_button_Y * scale + 30;
		initTouchPos(&config->touchStartKey, start_key_X, start_key_Y);

		int select_key_X = halfW;
		int select_key_Y = screenBottom - bottom_button_Y * scale - 40;
		initTouchPos(&config->touchSelectKey, select_key_X, select_key_Y);

		int fast_forward_key_X = halfW;
		int fast_forward_key_Y = screenBottom - bottom_button_Y * scale - 110;
		initTouchPos(&config->touchFastForwardKey, fast_forward_key_X, fast_forward_key_Y);

		int home_key_X = halfW;
		int home_key_Y = screenBottom - bottom_button_Y * scale - 150;
		initTouchPos(&config->touchHomeKey, home_key_X, home_key_Y);
	} else {
		int start_key_X = halfW + bottom_key_spacing * scale;
		int start_key_Y = screenBottom - bottom_button_Y * scale;
		initTouchPos(&config->touchStartKey, start_key_X, start_key_Y);

		int select_key_X = halfW;
		int select_key_Y = screenBottom - bottom_button_Y * scale;
		initTouchPos(&config->touchSelectKey, select_key_X, select_key_Y);

		// Above select.
		int home_key_X = halfW;
		int home_key_Y = select_key_Y - 50;
		initTouchPos(&config->touchHomeKey, home_key_X, home_key_Y);

		int fast_forward_key_X = halfW - bottom_key_spacing * scale;
		int fast_forward_key_Y = screenBottom - bottom_button_Y * scale;
		initTouchPos(&config->touchFastForwardKey, fast_forward_key_X, fast_forward_key_Y);
	}

	// L and R------------------------------------------------------------
	// Put them above the analog stick / above the buttons to the right.
	// The corners were very hard to reach..

	int l_key_X = 70 * scale;
	int l_key_Y = screenBottom - 380 * scale;
	initTouchPos(&config->touchLKey, l_key_X, l_key_Y);

	int r_key_X = xres - 70 * scale;
	int r_key_Y = l_key_Y;
	initTouchPos(&config->touchRKey, r_key_X, r_key_Y);

	struct { float x; float y; } customButtonPositions[10] = {
		{ 1.2f, 0.5f },
		{ 2.2f, 0.5f },
		{ 3.2f, 0.5f },
		{ 1.2f, 0.333f },
		{ 2.2f, 0.333f },
		{ -1.2f, 0.5f },
		{ -2.2f, 0.5f },
		{ -3.2f, 0.5f },
		{ -1.2f, 0.333f },
		{ -2.2f, 0.333f },
	};

	for (int i = 0; i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
		const float y_offset = (float)(i / 10) * 0.08333f;

		int combo_key_X = halfW + bottom_key_spacing * scale * customButtonPositions[i % 10].x;
		int combo_key_Y = screenBottom * (y_offset + customButtonPositions[i % 10].y);

		initTouchPos(&config->touchCustom[i], combo_key_X, combo_key_Y);
	}
}

// PPSSPP Classic fork: default position for the Dual Layout "UI"
// switch button. Mirrors InitPadLayout's initTouchPos: only an
// uninitialized (-1) position is filled, and not before the screen
// size is real. The default centre is the button's historical fixed
// spot, (xres/2 + 64, 36), level with the pause gear at top
// centre (the same spot DualPadLayoutView snaps a switch still
// sitting at the historical +58 default to). Scale is not
// touched here - the persisted value (default 0.92, the pause
// button's scale) rules.
void InitLayoutSwitchPos(float xres, float yres) {
	if (xres <= 0.0f || yres <= 0.0f) {
		return;
	}
	ConfigTouchPos &pos = g_Config.touchLayoutSwitchKey;
	if (pos.x == -1.0f || pos.y == -1.0f) {
		pos.x = (xres * 0.5f + 64.0f) / xres;
		pos.y = std::max(36.0f, 20.0f * 1.15f) / yres;
	}
}

ViewLayoutMode TouchControlsLayoutMode() {
	// The only control the defaults put in the top third is the centered menu button.
	const float sideInsetsBottom = System_GetPropertyFloat(SYSPROP_DISPLAY_SIDE_INSETS_BOTTOM);
	if (sideInsetsBottom >= 0.0f && sideInsetsBottom < g_display.dp_yres / 3.0f) {
		return ViewLayoutMode::IgnoreSideInsets;
	}
	return ViewLayoutMode::ApplyInsets;
}

UI::ViewGroup *CreatePadLayout(const TouchControlConfig &config, float xres, float yres, bool *pause, ControlMapper *controlMapper) {
	using namespace UI;
	return new GamepadEmuView(config, xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
}

// PPSSPP Classic fork: dual touch layouts (Layout 1 / Layout 2) for the
// stock controls, in all games. The container below holds one stock
// GamepadEmuView per layout; only the active one is VISIBLE, and a
// V_GONE ViewGroup child receives no touches, draws nothing and is not
// updated, so the hidden layout costs nothing per frame. The "UI"
// button flips between the two.

// Draws a filled disc of radius r centered on (cx, cy), built from
// horizontal strips of UIContext::FillRect. (DrawBuffer::Circle samples
// the UI atlas and rendered nothing on device in the MCLA overlay - see
// MCLAOverlay.cpp - so this uses the same proven FillRect path.)
static void DrawFilledDisc(UIContext &dc, float cx, float cy, float r, uint32_t color) {
	if (r <= 0.0f || (color & 0xFF000000) == 0) {
		return;
	}
	const int strips = 24;
	const UI::Drawable drawable(color);
	for (int i = 0; i < strips; i++) {
		const float y0 = cy - r + (2.0f * r * (float)i) / (float)strips;
		const float y1 = cy - r + (2.0f * r * (float)(i + 1)) / (float)strips;
		const float dy = (y0 + y1) * 0.5f - cy;
		const float half = std::sqrt(std::max(0.0f, r * r - dy * dy));
		if (half > 0.0f) {
			dc.FillRect(drawable, Bounds(cx - half, y0, 2.0f * half, (y1 - y0) + 0.5f));
		}
	}
}

// The "UI" switch button. It deliberately sends no PSP input: a
// press only raises a flag that the parent container consumes in
// Update(), so the visibility flip never happens inside touch dispatch
// (the same lesson as the MCLA overlay's layout toggle).
// Its position/scale are the one global persisted value
// (g_Config.touchLayoutSwitchKey, movable/resizable in the touch
// layout editor), and it renders the owner's PNG art. I_ROUND is
// passed as the background image only so the inherited
// GetContentDimensions gives it the stock pause button's geometry
// (atlas size * scale) - Draw below is fully custom.
class LayoutSwitchButton : public MultiTouchButton {
public:
	LayoutSwitchButton(int *pendingSwitches, float scale, UI::LayoutParams *layoutParams, bool opacityLayout2 = false)
		: MultiTouchButton("Layout switch button", ImageID("I_ROUND"), ImageID("I_ROUND"), ImageID::invalid(), scale, layoutParams), pendingSwitches_(pendingSwitches), opacityLayout2_(opacityLayout2) {
	}

	bool Touch(const TouchInput &input) override {
		bool lastDown = pointerDownMask_ != 0;
		bool retval = MultiTouchButton::Touch(input);
		bool down = pointerDownMask_ != 0;
		if (down && !lastDown) {
			if (g_Config.bHapticFeedback) {
				System_Vibrate(HAPTIC_VIRTUAL_KEY);
			}
			// Count presses, don't just flag one: two fast taps
			// inside one frame must flip twice (back to the
			// layout the user started from), not collapse into
			// a single flip that leaves the other layout up.
			(*pendingSwitches_)++;
		}
		return retval;
	}

	bool IsDownVisually() const override { return pointerDownMask_ != 0; }

	void Draw(UIContext &dc) override {
		// Same 0.1 opacity floor as the pause button, so the switch
		// stays findable when the other controls have faded out.
		float opacity = std::max(GamepadGetOpacity(), 0.1f);
		if (opacityLayout2_ && g_Config.iActiveTouchLayout == 2) {
			// Per-button opacity applies to the UI switch only
			// while Layout 2 khusus is showing; in Layout 1 it
			// keeps the global opacity exactly as before.
			opacity = OpacityLayout2EffectiveAlpha("Layout switch button", opacity, 0.1f);
		}
		if (opacity <= 0.0f) {
			return;
		}
		const bool down = IsDownVisually();

		// Preferred rendering: the owner's PNG art, shipped inside
		// the APK (see the unpackDualUiAssets Gradle task) and loaded
		// through VFS by ManagedTexture - the MCLA overlay's pattern.
		// While it is still loading (or if it ever fails), fall
		// through to the procedural drawing below so the button never
		// disappears.
		if (!tex_) {
			tex_ = GetCachedTouchArtTexture(dc.GetDrawContext(), "dual_ui/BUTTON_UI.png");
		}
		if (Draw::Texture *texture = tex_->GetTexture()) {
			Bounds b = bounds_;
			if (down) {
				const float growW = b.w * 0.04f;
				const float growH = b.h * 0.04f;
				b.x -= growW * 0.5f;
				b.y -= growH * 0.5f;
				b.w += growW;
				b.h += growH;
			}
			const uint32_t color = colorAlpha(0xFFFFFFFF, opacity);
			dc.Flush();
			dc.GetDrawContext()->BindTexture(0, texture);
			dc.Draw()->Rect(b.x, b.y, b.w, b.h, color);
			dc.Flush();
			dc.RebindTexture();
			return;
		}

		const uint32_t fill = colorAlpha(down ? 0x0018161A : 0x0018161A, opacity);
		const uint32_t border = colorAlpha(down ? 0xFFFFFFFF : 0xFFF5F5F8, opacity);
		const uint32_t textColor = colorAlpha(0xFFF5F5F8, opacity);
		const float cx = bounds_.centerX();
		const float cy = bounds_.centerY();
		const float r = std::min(bounds_.w, bounds_.h) * 0.5f;
		DrawFilledDisc(dc, cx, cy, r, border);
		DrawFilledDisc(dc, cx, cy, r - 3.0f, fill);

		// Fit the label inside the button (same idiom as MCLAButton).
		float tw = 0.0f, th = 0.0f;
		dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, "UI", &tw, &th);
		float scale = 1.0f;
		if (tw > 0.0f) {
			scale = std::min(scale, (bounds_.w * 0.84f) / tw);
		}
		if (th > 0.0f) {
			scale = std::min(scale, (bounds_.h * 0.62f) / th);
		}
		dc.SetFontScale(scale, scale);
		dc.DrawText(dc.GetTheme().uiFont, "UI", cx, cy, textColor, ALIGN_CENTER);
		dc.SetFontScale(1.0f, 1.0f);
	}

private:
	int *pendingSwitches_;
	bool opacityLayout2_ = false;
	std::shared_ptr<ManagedTexture> tex_;
};

class DualPadLayoutView : public UI::AnchorLayout {
public:
	DualPadLayoutView(const TouchControlConfig &config1, const TouchControlConfig &config2, float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams, SpecialLayout2 special = SpecialLayout2::None)
		: UI::AnchorLayout(layoutParams), special_(special) {
		using namespace UI;
		pad1_ = Add(new GamepadEmuView(config1, xres, yres, pause, controlMapper, new LayoutParams(FILL_PARENT, FILL_PARENT)));
		// Racing specials: Layout 2 is the game's own RACE overlay
		// only (MENU group deleted 2026-12-27, like GoW; saved RACE
		// positions kept exactly); Layout 1 above stays the
		// untouched stock default for game menus.
		if (special == SpecialLayout2::MCLA) {
			pad2_ = Add(CreateMCLAOverlay(xres, yres, pause, controlMapper));
		} else if (special == SpecialLayout2::Juiced2) {
			pad2_ = Add(CreateJU2Overlay(xres, yres, pause, controlMapper));
		} else if (special == SpecialLayout2::JuicedEliminator) {
			pad2_ = Add(CreateJEOverlay(xres, yres, pause, controlMapper));
		} else if (special == SpecialLayout2::SegaRally) {
			pad2_ = Add(CreateSROverlay(xres, yres, pause, controlMapper));
		} else if (special == SpecialLayout2::GranTurismo) {
			pad2_ = Add(CreateGTOverlay(xres, yres, pause, controlMapper));
		} else {
			pad2_ = Add(new GamepadEmuView(config2, xres, yres, pause, controlMapper, new LayoutParams(FILL_PARENT, FILL_PARENT), special));
		}
		ApplyActiveLayout();
		if (g_Config.bShowTouchControls && g_Config.touchLayoutSwitchKey.show) {
			// Position/scale are the one global persisted value
			// (movable/resizable in the touch layout editor); the
			// default filled by InitLayoutSwitchPos is beside the
			// pause button's stock top-center position. The button
			// belongs to neither editable layout profile.
			const ConfigTouchPos &pos = g_Config.touchLayoutSwitchKey;
			float switchX = pos.x * xres;
			float switchY = pos.y * yres;
			// PPSSPP Classic fork: a switch still sitting at (or
			// near) its historical default spot snaps level with
			// the pause gear, 64dp right of top-centre; a
			// deliberately moved switch keeps its stored place.
			if (std::abs(switchX - (xres * 0.5f + 58.0f)) < 24.0f && std::abs(switchY - 36.0f) < 24.0f) {
				switchX = xres * 0.5f + 64.0f;
				switchY = 36.0f;
			}
			Add(new LayoutSwitchButton(&pendingSwitches_, pos.scale, new AnchorLayoutParams(switchX, switchY, NONE, NONE, Centering::Both), special_ != SpecialLayout2::None));
		}
	}

	void Update() override {
		UI::AnchorLayout::Update();
		while (pendingSwitches_ > 0) {
			pendingSwitches_--;
			DoSwitch();
		}
	}

	void Draw(UIContext &dc) override {
		// PPSSPP Classic fork: racing Layout 2 art is kept warm
		// while Layout 1 is showing. ManagedTexture decodes
		// asynchronously and only uploads when GetTexture() is
		// called again, and the hidden pad never draws - so
		// without this, a fast Layout 1 -> 2 switch showed the
		// procedural fallback (or an empty frame) until the PNGs
		// caught up. Preloading here uploads each texture as
		// soon as its decode finishes, whichever layout is up.
		const bool racing = g_Config.bShowTouchControls &&
			(special_ == SpecialLayout2::MCLA ||
			special_ == SpecialLayout2::Juiced2 ||
			special_ == SpecialLayout2::JuicedEliminator ||
			special_ == SpecialLayout2::SegaRally || special_ == SpecialLayout2::GranTurismo);
		if (racing) {
			Draw::DrawContext *draw = dc.GetDrawContext();
			PreloadCachedTouchArtTexture(draw, "dual_ui/BUTTON_UI.png");
			if (special_ == SpecialLayout2::MCLA) {
				PreloadMCLAOverlayTextures(draw);
			} else if (special_ == SpecialLayout2::Juiced2) {
				PreloadJU2OverlayTextures(draw);
			} else if (special_ == SpecialLayout2::SegaRally) {
				PreloadSROverlayTextures(draw);
			} else if (special_ == SpecialLayout2::GranTurismo) {
				PreloadGTOverlayTextures(draw);
			} else {
				PreloadJEOverlayTextures(draw);
			}
			// Consume a pending switch before drawing, not only
			// in Update(): a tap that lands after this frame's
			// Update would otherwise draw the old layout for one
			// more frame - the flash of the previous UI on a
			// fast switch. DoSwitch only releases touches and
			// flips visibility; no views are created or deleted.
			while (pendingSwitches_ > 0) {
				pendingSwitches_--;
				DoSwitch();
			}
		}
		UI::AnchorLayout::Draw(dc);
	}

private:
	void ApplyActiveLayout() {
		const bool layout2 = g_Config.iActiveTouchLayout == 2;
		pad1_->SetVisibility(layout2 ? UI::V_GONE : UI::V_VISIBLE);
		pad2_->SetVisibility(layout2 ? UI::V_VISIBLE : UI::V_GONE);
	}

	void DoSwitch() {
		// Release everything the outgoing layout is holding before it
		// goes invisible, or its buttons would never see their UP.
		TouchInput releaseAll{};
		releaseAll.id = 0;
		releaseAll.flags = TouchInputFlags::RELEASE_ALL;
		(g_Config.iActiveTouchLayout == 2 ? pad2_ : pad1_)->Touch(releaseAll);

		g_Config.iActiveTouchLayout = g_Config.iActiveTouchLayout == 2 ? 1 : 2;
		ApplyActiveLayout();
	}

	GamepadEmuView *pad1_ = nullptr;
	UI::ViewGroup *pad2_ = nullptr;
	SpecialLayout2 special_ = SpecialLayout2::None;
	int pendingSwitches_ = 0;
};

UI::ViewGroup *CreateDualPadLayout(const TouchControlConfig &config1, const TouchControlConfig &config2, float xres, float yres, bool *pause, ControlMapper *controlMapper, SpecialLayout2 special) {
	using namespace UI;
	return new DualPadLayoutView(config1, config2, xres, yres, pause, controlMapper, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT), special);
}

namespace {
// PPSSPP Classic fork: stock touch controls wear the v3 art set
// (orig_ui pack) in every game. Shape/size/position/opacity stay
// stock - MultiTouchButton::Draw puts the PNG in the exact rect
// the atlas background would occupy, at the stock opacity.
const char *StockArtForKey(const char *key) {
	if (!std::strcmp(key, "Circle button")) return "orig_ui/BUTTON_O.png";
	if (!std::strcmp(key, "Cross button")) return "orig_ui/BUTTON_X.png";
	if (!std::strcmp(key, "Triangle button")) return "orig_ui/BUTTON_TRIANGLE.png";
	if (!std::strcmp(key, "Square button")) return "orig_ui/BUTTON_SQUARE.png";
	if (!std::strcmp(key, "Start button")) return "orig_ui/BUTTON_START.png";
	if (!std::strcmp(key, "Select button")) return "orig_ui/BUTTON_SELECT.png";
	if (!std::strcmp(key, "Home button")) return "orig_ui/BUTTON_HOME.png";
	if (!std::strcmp(key, "Fast-forward button")) return "orig_ui/BUTTON_FAST_FORWARD.png";
	if (!std::strcmp(key, "Left shoulder button")) return "orig_ui/BUTTON_L.png";
	if (!std::strcmp(key, "Right shoulder button")) return "orig_ui/BUTTON_R.png";
	return nullptr;
}

// PPSSPP Classic fork: GoW Layout 2 wears the owner's icons (black made
// transparent, white glyph full inside the circle, badge pill below).
// D-Pad and analog stay stock default art, as ordered.
const char *SpecialArtForKey(SpecialLayout2 special, const char *key) {
	if (special == SpecialLayout2::GodOfWar) {
		if (!std::strcmp(key, "Left shoulder button")) return "gow2_ui/BLOCK.png";
		if (!std::strcmp(key, "Right shoulder button")) return "gow2_ui/THERA.png";
		if (!std::strcmp(key, "Triangle button")) return "gow2_ui/HEAVY.png";
		if (!std::strcmp(key, "Square button")) return "gow2_ui/LIGHT.png";
		if (!std::strcmp(key, "Circle button")) return "gow2_ui/GRAB.png";
		if (!std::strcmp(key, "Cross button")) return "gow2_ui/JUMP.png";
	}
	if (special == SpecialLayout2::Tekken6) {
		if (!std::strcmp(key, "Triangle button")) return "tekken6_ui/TRIANGLE.png";
		if (!std::strcmp(key, "Square button")) return "tekken6_ui/SQUARE.png";
		if (!std::strcmp(key, "Circle button")) return "tekken6_ui/CIRCLE.png";
		if (!std::strcmp(key, "Cross button")) return "tekken6_ui/CROSS.png";
	}
	// The Warriors Layout 2: face buttons keep the stock
	// original art (owner order); only the combo buttons
	// wear the owner's icons.
	return StockArtForKey(key);
}
}  // namespace

GamepadEmuView::GamepadEmuView(const TouchControlConfig &config, float xres, float yres, bool *pause, ControlMapper *controlMapper, UI::LayoutParams *layoutParams, SpecialLayout2 special)
	: UI::AnchorLayout(layoutParams)
{
	if (!g_Config.bShowTouchControls) {
		return;
	}

	using namespace UI;

	struct ButtonOffset {
		float x;
		float y;
	};
	auto buttonLayoutParams = [=](const ConfigTouchPos &touch, ButtonOffset off = { 0, 0 }) {
		return new AnchorLayoutParams(touch.x * xres + off.x, touch.y * yres + off.y, NONE, NONE, Centering::Both);
	};

	// Space between the PSP buttons (triangle, circle, square and cross)
	const float actionButtonSpacing = config.fActionButtonSpacing * baseActionButtonSpacing;
	// Position of the circle button (the PSP circle button).  It is the farthest to the right.
	ButtonOffset circleOffset{ actionButtonSpacing, 0.0f };
	ButtonOffset crossOffset{ 0.0f, actionButtonSpacing };
	ButtonOffset triangleOffset{ 0.0f, -actionButtonSpacing };
	ButtonOffset squareOffset{ -actionButtonSpacing, 0.0f };

	const int halfW = xres / 2;

	const ImageID roundImage = g_Config.iTouchButtonStyle ? ImageID("I_ROUND_LINE") : ImageID("I_ROUND");
	const ImageID rectImage = g_Config.iTouchButtonStyle ? ImageID("I_RECT_LINE") : ImageID("I_RECT");
	const ImageID shoulderImage = g_Config.iTouchButtonStyle ? ImageID("I_SHOULDER_LINE") : ImageID("I_SHOULDER");
	const ImageID stickImage = g_Config.iTouchButtonStyle ? ImageID("I_STICK_LINE") : ImageID("I_STICK");
	const ImageID stickBg = g_Config.iTouchButtonStyle ? ImageID("I_STICK_BG_LINE") : ImageID("I_STICK_BG");

	auto addPSPButton = [this, buttonLayoutParams, special](int buttonBit, const char *key, ImageID bgImg, ImageID bgDownImg, ImageID img, const ConfigTouchPos &touch, ButtonOffset off = { 0, 0 }) -> PSPButton * {
		if (touch.show) {
			auto *button = Add(new PSPButton(buttonBit, key, bgImg, bgDownImg, img, touch.scale, buttonLayoutParams(touch, off)));
			if (special != SpecialLayout2::None) {
				button->SetOpacityLayout2Key(key);
			}
			if (const char *art = SpecialArtForKey(special, key)) {
				button->SetArtImage(art);
			}
			return button;
		}
		return nullptr;
	};
	auto addBoolButton = [this, buttonLayoutParams, special](bool *value, const char *key, ImageID bgImg, ImageID bgDownImg, ImageID img, const ConfigTouchPos &touch) -> BoolButton * {
		if (touch.show) {
			auto *button = Add(new BoolButton(value, key, bgImg, bgDownImg, img, touch.scale, buttonLayoutParams(touch)));
			if (special != SpecialLayout2::None) {
				button->SetOpacityLayout2Key(key);
			}
			if (const char *art = StockArtForKey(key)) {
				button->SetArtImage(art);
			}
			return button;
		}
		return nullptr;
	};
	auto addCustomButton = [this, buttonLayoutParams, controlMapper, special](const ConfigCustomButton& cfg, const char *key, const ConfigTouchPos &touch) -> CustomButton * {
		using namespace CustomKeyData;
		if (touch.show) {
			_dbg_assert_(cfg.shape < ARRAY_SIZE(customKeyShapes));
			_dbg_assert_(cfg.image < ARRAY_SIZE(customKeyImages));

			// Note: cfg.shape and cfg.image are bounds-checked elsewhere.
			auto aux = Add(new CustomButton(cfg.key, key, cfg.toggle, cfg.repeat, controlMapper,
					g_Config.iTouchButtonStyle == 0 ? customKeyShapes[cfg.shape].i : customKeyShapes[cfg.shape].l, customKeyShapes[cfg.shape].i,
					customKeyImages[cfg.image].i, touch.scale, customKeyShapes[cfg.shape].d, buttonLayoutParams(touch)));
			aux->SetAngle(customKeyImages[cfg.image].r, customKeyShapes[cfg.shape].r);
			aux->FlipImageH(customKeyShapes[cfg.shape].f);
			if (special != SpecialLayout2::None) {
				aux->SetOpacityLayout2Key(key);
			}
			return aux;
		}
		return nullptr;
	};

	if (config.touchPauseKey.show) {
		auto button = addBoolButton(pause, "Pause button", roundImage, ImageID("I_ROUND"), ImageID("I_HAMBURGER"), config.touchPauseKey);
		if (button) {
			// The user is not allowed to hide this completely on some platforms - it must be findable.
			button->SetMinimumAlpha(0.1f);
			// PPSSPP Classic fork: the pause button is the stock
			// overlay's settings/menu entry, so it wears the art
			// set's settings gear.
			button->SetArtImage("orig_ui/BUTTON_SETTINGS.png");
		}
	}

	// touchActionButtonCenter.show will always be true, since that's the default.
	// PPSSPP Classic fork: a button with its own stored position
	// (perButton.x != -1) is placed there with its own scale and no
	// cluster offset; otherwise it follows the cluster centre +
	// spacing offset exactly as before.
	auto addActionButton = [this, addPSPButton, roundImage, &config](int buttonBit, const char *key, ImageID img, const ConfigTouchPos &perButton, ButtonOffset off) -> PSPButton * {
		if (perButton.x != -1.0f) {
			return addPSPButton(buttonBit, key, roundImage, ImageID("I_ROUND"), img, perButton);
		}
		return addPSPButton(buttonBit, key, roundImage, ImageID("I_ROUND"), img, config.touchActionButtonCenter, off);
	};
	const bool guitarHero = special == SpecialLayout2::GuitarHero;
	// Guitar Hero: only the buttons no fret carries come back -
	// Square and Cross here; Circle (Blue fret) and Triangle
	// (Yellow fret) stay suppressed so nothing is doubled.
	if (!guitarHero && config.bShowTouchCircle) {
		addActionButton(CTRL_CIRCLE, "Circle button", ImageID("I_CIRCLE"), config.touchActionCircle, circleOffset);
	}
	if (config.bShowTouchCross) {
		addActionButton(CTRL_CROSS, "Cross button", ImageID("I_CROSS"), config.touchActionCross, crossOffset);
	}
	if (!guitarHero && config.bShowTouchTriangle) {
		addActionButton(CTRL_TRIANGLE, "Triangle button", ImageID("I_TRIANGLE"), config.touchActionTriangle, triangleOffset);
	}
	if (config.bShowTouchSquare) {
		addActionButton(CTRL_SQUARE, "Square button", ImageID("I_SQUARE"), config.touchActionSquare, squareOffset);
	}

	addPSPButton(CTRL_START, "Start button", rectImage, ImageID("I_RECT"), ImageID("I_START"), config.touchStartKey);
	addPSPButton(CTRL_SELECT, "Select button", rectImage, ImageID("I_RECT"), ImageID("I_SELECT"), config.touchSelectKey);
	if (!guitarHero) addPSPButton(CTRL_HOME, "Home button", rectImage, ImageID("I_RECT"), ImageID("I_HOME"), config.touchHomeKey);

	BoolButton *fastForward = addBoolButton(&PSP_CoreParameter().fastForward, "Fast-forward button", rectImage, ImageID("I_RECT"), ImageID("I_FAST_FORWARD_LINE"), config.touchFastForwardKey);
	if (fastForward) {
		fastForward->OnChange.Add([](UI::EventParams &e) {
			if (e.a && coreState == CORE_STEPPING_CPU) {
				Core_Resume();
			}
		});
	}

	// GoW Layout 2: Block/Thera are round owner icons, not shoulder pills.
	const ImageID shoulderBg = special == SpecialLayout2::GodOfWar ? roundImage : shoulderImage;
	const ImageID shoulderBgDown = special == SpecialLayout2::GodOfWar ? ImageID("I_ROUND") : ImageID("I_SHOULDER");
	addPSPButton(CTRL_LTRIGGER, "Left shoulder button", shoulderBg, shoulderBgDown, ImageID("I_L"), config.touchLKey);
	PSPButton *rTrigger = addPSPButton(CTRL_RTRIGGER, "Right shoulder button", shoulderBg, shoulderBgDown, ImageID("I_R"), config.touchRKey);
	if (rTrigger) {
		rTrigger->FlipImageH(true);
	}

	if (config.touchDpad.show) {
		const ImageID dirImage = g_Config.iTouchButtonStyle ? ImageID("I_DIR_LINE") : ImageID("I_DIR");
		auto *dpad = Add(new PSPDpad(dirImage, "D-pad", ImageID("I_DIR"), ImageID("I_ARROW"), config.touchDpad.scale, config.fDpadSpacing, buttonLayoutParams(config.touchDpad)));
		// PPSSPP Classic fork: per-arm placement (slot order: right,
		// down, left, up). Custom arms convert their stored screen
		// fractions to pixel offsets from the pad centre; the rest
		// keep the stock spacing offsets, so a pad with no per-arm
		// entries behaves exactly as before.
		const ConfigTouchPos *armPos[4] = { &config.touchDpadRight, &config.touchDpadDown, &config.touchDpadLeft, &config.touchDpadUp };
		const float stockOff = D_pad_Radius * config.fDpadSpacing;
		static const float armXOff[4] = { 1.0f, 0.0f, -1.0f, 0.0f };
		static const float armYOff[4] = { 0.0f, 1.0f, 0.0f, -1.0f };
		PSPDpad::ArmOverride armOverrides[4];
		for (int i = 0; i < 4; i++) {
			// Guitar Hero: left (Green fret) and up (Red fret) arms
			// stay hidden - only the missing down/right arms show,
			// so no direction is doubled. Slot order right, down,
			// left, up.
			armOverrides[i].hidden = !armPos[i]->show || (guitarHero && i >= 2);
			armOverrides[i].scale = config.touchDpad.scale;
			armOverrides[i].offX = armXOff[i] * stockOff;
			armOverrides[i].offY = armYOff[i] * stockOff;
			if (armPos[i]->x != -1.0f) {
				armOverrides[i].custom = true;
				armOverrides[i].scale = armPos[i]->scale;
				armOverrides[i].offX = (armPos[i]->x - config.touchDpad.x) * xres;
				armOverrides[i].offY = (armPos[i]->y - config.touchDpad.y) * yres;
			}
		}
		dpad->SetArmOverrides(armOverrides);
		if (special != SpecialLayout2::None) {
			dpad->SetOpacityLayout2Key("D-pad");
		}
	}

	if (config.touchAnalogStick.show) {
		auto *stick = Add(new PSPStick(stickBg, "Left analog stick", stickImage, ImageID("I_STICK"), 0, config.touchAnalogStick.scale, buttonLayoutParams(config.touchAnalogStick)));
		if (special != SpecialLayout2::None) {
			stick->SetOpacityLayout2Key("Left analog stick");
		}
	}

	if (!guitarHero && config.touchRightAnalogStick.show) {
		PSPStick *stick = nullptr;
		if (g_Config.bRightAnalogCustom) {
			stick = Add(new PSPCustomStick(stickBg, "Right analog stick", stickImage, ImageID("I_STICK"), 1, config.touchRightAnalogStick.scale, buttonLayoutParams(config.touchRightAnalogStick)));
		} else {
			stick = Add(new PSPStick(stickBg, "Right analog stick", stickImage, ImageID("I_STICK"), 1, config.touchRightAnalogStick.scale, buttonLayoutParams(config.touchRightAnalogStick)));
		}
		if (special != SpecialLayout2::None) {
			stick->SetOpacityLayout2Key("Right analog stick");
		}
	}

	// Sanitize custom button images, while adding them.
	for (int i = 0; !guitarHero && i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
		CustomKeyData::Sanitize(g_Config.CustomButton[i]);

		char temp[64];
		snprintf(temp, sizeof(temp), "Custom %d button", i + 1);
		addCustomButton(g_Config.CustomButton[i], temp, config.touchCustom[i]);
	}

	// PPSSPP Classic fork: Layout 2 combo buttons. PSPButton takes a
	// bitmask, so one tap presses both PSP buttons together. Position/
	// scale come from the Layout 2 profile once the user has moved
	// the combo in the touch layout editor (stored x != -1); until
	// then it sits at the built-in default spot below, exactly as
	// before editor support existed.
	auto addComboButton = [this, roundImage, xres, yres, special](int bits, const char *key, const char *art, const ConfigTouchPos &pos, float defX, float defY, int firstBit = 0, int holdFrames = 0, bool simultaneous = false, const int *sequence = nullptr, int sequenceCount = 0, float defScale = 1.15f, bool visualOwnTouch = false) {
		// The Warriors combos carry a persisted show flag; a hidden
		// combo is not created in-game at all, and is absent from
		// the editor and opacity example too - Kustomisasi Khusus
		// brings it back.
		// GoW/FF combo entries have no show key and always show.
		if ((special == SpecialLayout2::TheWarriors || special == SpecialLayout2::Tekken6 || special == SpecialLayout2::GuitarHero) && !pos.show) {
			return;
		}
		const bool moved = pos.x != -1.0f;
		auto *combo = Add(new PSPButton(bits, key, roundImage, ImageID("I_ROUND"), ImageID::invalid(), moved ? pos.scale : defScale,
			new AnchorLayoutParams(xres * (moved ? pos.x : defX), yres * (moved ? pos.y : defY), NONE, NONE, Centering::Both)));
		combo->SetArtImage(art);
		combo->SetComboFirstBit(firstBit);
		combo->SetHoldFrames(holdFrames);
		combo->SetComboSimultaneous(simultaneous);
		combo->SetVisualOwnTouch(visualOwnTouch);
		if (sequence && sequenceCount > 0) {
			combo->SetComboSequence(sequence, sequenceCount);
		}
		if (special != SpecialLayout2::None) {
			combo->SetOpacityLayout2Key(key);
		}
	};
	if (special == SpecialLayout2::FFType0) {
		addComboButton(CTRL_LTRIGGER | CTRL_RTRIGGER, "FF Type-0 L+R combo", "ff_ui/COMBO_LR.png", config.touchFFComboLR, 0.655f, 0.52f);
	} else if (special == SpecialLayout2::GodOfWar) {
		addComboButton(CTRL_LTRIGGER | CTRL_RTRIGGER, "GoW Evade L+R combo", "gow2_ui/EVADE.png", config.touchGoWEvade, 0.29f, 0.68f);
		addComboButton(CTRL_LTRIGGER | CTRL_CIRCLE, "GoW Hyperion L+Circle combo", "gow2_ui/HYPERION.png", config.touchGoWHyperion, 0.395f, 0.68f);
		addComboButton(CTRL_LTRIGGER | CTRL_SQUARE, "GoW Cyclone L+Square combo", "gow2_ui/CYCLONE.png", config.touchGoWCyclone, 0.50f, 0.68f);
		addComboButton(CTRL_LTRIGGER | CTRL_TRIANGLE, "GoW Tartarus L+Triangle combo", "gow2_ui/TARTARUS.png", config.touchGoWTartarus, 0.605f, 0.68f);
	} else if (special == SpecialLayout2::TheWarriors) {
		// PPSSPP Classic fork: The Warriors Layout 2 = the stock pad
		// exactly as-is (analog move, L+analog camera, L sprint,
		// R lock-on, Square light, Cross heavy, Circle grab,
		// Triangle action, D-Pad up camera / down block, SELECT
		// commands, START pause) plus these 8 combos only, at the
		// owner's approved preview grid (2048x907 centres
		// x 950/1110/1270/1430, y 335/505/675 -> the fractions below),
		// original combo size (scale 1.15, like GoW/FF). Delivery
		// (staged modifier-first, or simultaneous), checked one by one:
		// Dive L+Square, Strong Square+Cross (simultaneous, same
		// frame - Square alone is the light attack and opens the
		// chain buffer, so a staged Square lead-in reads as the
		// Square-Square-Cross chain instead of Strong),
		// Circle-tahan (one tap holds Circle ~40 frames by itself),
		// Rage L+R, Shoulder L+Cross, Spray Triangle+Circle
		// (simultaneous, same frame - Triangle alone is action),
		// Grapple Cross+Circle (Cross first), and Square-Square-
		// Cross as a tap-tap-tap sequence (leftmost of the top
		// row, one grid step left of Dive, same spacing).
		static const int squareSquareCrossSeq[3] = { CTRL_SQUARE, CTRL_SQUARE, CTRL_CROSS };
		addComboButton(CTRL_SQUARE | CTRL_CROSS, "Warriors Square Square Cross combo", "warriors_ui/SQUARE_SQUARE_CROSS.png", config.touchWarriorsSquareSquareCross, 0.4639f, 0.3694f, 0, 0, false, squareSquareCrossSeq, 3);
		addComboButton(CTRL_LTRIGGER | CTRL_SQUARE, "Warriors Dive L+Square combo", "warriors_ui/DIVE.png", config.touchWarriorsDive, 0.5420f, 0.3694f, CTRL_LTRIGGER);
		addComboButton(CTRL_SQUARE | CTRL_CROSS, "Warriors Strong Square+Cross combo", "warriors_ui/STRONG.png", config.touchWarriorsStrong, 0.6201f, 0.3694f, CTRL_SQUARE, 0, true);
		addComboButton(CTRL_CIRCLE, "Warriors Hold Circle combo", "warriors_ui/HOLD_CIRCLE.png", config.touchWarriorsHoldCircle, 0.6982f, 0.3694f, 0, 40);
		addComboButton(CTRL_LTRIGGER | CTRL_RTRIGGER, "Warriors Rage L+R combo", "warriors_ui/RAGE.png", config.touchWarriorsRage, 0.5420f, 0.5568f, CTRL_LTRIGGER);
		addComboButton(CTRL_LTRIGGER | CTRL_CROSS, "Warriors Shoulder L+Cross combo", "warriors_ui/SHOULDER.png", config.touchWarriorsShoulder, 0.6201f, 0.5568f, CTRL_LTRIGGER);
		addComboButton(CTRL_TRIANGLE | CTRL_CIRCLE, "Warriors Spray Triangle+Circle combo", "warriors_ui/SPRAY.png", config.touchWarriorsSpray, 0.6982f, 0.5568f, CTRL_TRIANGLE, 0, true);
		addComboButton(CTRL_CROSS | CTRL_CIRCLE, "Warriors Grapple Cross+Circle combo", "warriors_ui/GRAPPLE.png", config.touchWarriorsGrapple, 0.6201f, 0.7442f, CTRL_CROSS);
	} else if (special == SpecialLayout2::Tekken6) {
		// Tekken 6 Layout 2: stock pad, punch/kick face icons,
		// 4 simultaneous combos (preview grid, no overlap).
		addComboButton(CTRL_SQUARE | CTRL_TRIANGLE, "Tekken6 Combo1 Square+Triangle combo", "tekken6_ui/COMBO1.png", config.touchTekken6Combo1, 0.4250f, 0.3694f, 0, 0, true);
		addComboButton(CTRL_CROSS | CTRL_CIRCLE, "Tekken6 Combo2 Cross+Circle combo", "tekken6_ui/COMBO2.png", config.touchTekken6Combo2, 0.5030f, 0.3694f, 0, 0, true);
		addComboButton(CTRL_SQUARE | CTRL_CROSS, "Tekken6 Combo3 Square+Cross combo", "tekken6_ui/COMBO3.png", config.touchTekken6Combo3, 0.4250f, 0.5568f, 0, 0, true);
		addComboButton(CTRL_TRIANGLE | CTRL_CIRCLE, "Tekken6 Combo4 Triangle+Circle combo", "tekken6_ui/COMBO4.png", config.touchTekken6Combo4, 0.5030f, 0.5568f, 0, 0, true);
	} else if (special == SpecialLayout2::GuitarHero) {
		// Guitar Hero Layout 2 (owner preview): 5 square frets in
		// one row, badge on the fret only. Only the stock buttons
		// no fret carries show above (Square, Cross, D-pad down/
		// right, left analog) - Circle/Triangle/D-pad left/up are
		// the Blue/Yellow/Green/Red frets, so they stay suppressed
		// and nothing is doubled; HOME/custom/right analog stay
		// suppressed, L/R + gear + speed + SELECT/START original.
		// Frets are visual own-touch: pressing Orange must not
		// light the R shoulder, and vice versa. Mapping from the port's
		// controls: Green=D-pad Left, Red=D-pad Up, Yellow=Triangle,
		// Blue=Circle, Orange=R (SELECT=Star Power, START=Pause).
		// Centres from the preview (2048 wide: x 640/832/1024/1216/
		// 1408, y 0.71 of height); spacing 0.0938 > fret width at
		// scale 1.25 (~0.083), so no overlap.
		addComboButton(CTRL_LEFT, "GuitarHero Green fret", "guitarhero_ui/GREEN.png", config.touchGuitarHeroGreen, 0.3125f, 0.7100f, 0, 0, true, nullptr, 0, 1.25f, true);
		addComboButton(CTRL_UP, "GuitarHero Red fret", "guitarhero_ui/RED.png", config.touchGuitarHeroRed, 0.4063f, 0.7100f, 0, 0, true, nullptr, 0, 1.25f, true);
		addComboButton(CTRL_TRIANGLE, "GuitarHero Yellow fret", "guitarhero_ui/YELLOW.png", config.touchGuitarHeroYellow, 0.5000f, 0.7100f, 0, 0, true, nullptr, 0, 1.25f, true);
		addComboButton(CTRL_CIRCLE, "GuitarHero Blue fret", "guitarhero_ui/BLUE.png", config.touchGuitarHeroBlue, 0.5938f, 0.7100f, 0, 0, true, nullptr, 0, 1.25f, true);
		addComboButton(CTRL_RTRIGGER, "GuitarHero Orange fret", "guitarhero_ui/ORANGE.png", config.touchGuitarHeroOrange, 0.6875f, 0.7100f, 0, 0, true, nullptr, 0, 1.25f, true);
	}

	// Add the two gesture zones.
	for (int i = 0; i < 2; i++) {
		if (g_Config.gestureControls[i].bGestureControlEnabled || g_Config.gestureControls[i].iAnalogGesture != (int)AnalogGestureStick::OFF) {
			// We have them both cover the whole surface, then limit in the touch handler.
			// This is because there's no easy way to do "half the screen" in AnchorLayout.
			// We can do more complex layout combinations, but meh.
			Add(new GestureGamepad(controlMapper, i, new AnchorLayoutParams(FILL_PARENT, FILL_PARENT, 0.0f, 0.0f, 0.0f, 0.0f)));
		}
	}
}

void GamepadEmuView::Update() {
	AnchorLayout::Update();
	GamepadUpdateOpacity();

	bool anyDown = false;
	for (auto view : views_) {
		GamepadComponent *component = dynamic_cast<GamepadComponent *>(view);
		if (component && component->IsDownByTouch()) {
			// INFO_LOG(Log::System, "GamepadEmuView::Update: component is down by touch: %s", component->DescribeText().c_str());
			anyDown = true;
		}
	}

	if (anyDown) {
		// INFO_LOG(Log::System, "last touch in update");
		g_lastTouch = time_now_d();
	}
}

const GestureControlConfig &GestureGamepad::GetZone() {
	// TODO: Add support for multiple zones.
	return g_Config.gestureControls[zoneIndex_];
}

GestureGamepad::~GestureGamepad() {
	if (dragPointerId_ != -1) {
		g_activeGesturePointers.erase(dragPointerId_);
	}
}

// The gesture config ints (iDoubleTapGesture/iSwipeUp/Down/Left/Right) are
// PER_GAME config values loaded from an ini with no range clamp applied, unlike
// the UI (a PopupMultiChoice) that normally sets them - a hand-edited, corrupted,
// or version-skewed config could contain an out-of-range value, which would
// otherwise index GestureKey::keyList[] out of bounds below. Mirrors the bounds
// check PSPCustomStick::ProcessTouch already does for its own config->buttons[]
// lookup.
static bool ValidGestureKeyConfig(int config) {
	return config > 0 && (size_t)config <= ARRAY_SIZE(GestureKey::keyList);
}

// The stick the zone's analog stick gesture drives, or -1 if it's off.
static int AnalogGestureStickIndex(const GestureControlConfig &zone) {
	switch ((AnalogGestureStick)zone.iAnalogGesture) {
	case AnalogGestureStick::LEFT: return CTRL_STICK_LEFT;
	case AnalogGestureStick::RIGHT: return CTRL_STICK_RIGHT;
	default: return -1;
	}
}

bool GestureGamepad::Touch(const TouchInput &input) {
	// See the comment in MultiTouchButton::Touch().
	if (input.id < 0 || input.id >= TOUCH_MAX_POINTERS) {
		return false;
	}

	const GestureControlConfig &zone = GetZone();

	if (usedPointerMask & (1 << input.id)) {
		if (input.id == dragPointerId_)
			dragPointerId_ = -1;
		return false;
	}

	if (input.flags & TouchInputFlags::RELEASE_ALL) {
		dragPointerId_ = -1;
		if (analogStick_ != -1) {
			__CtrlSetAnalogXY(analogStick_, 0, 0);
			analogStick_ = -1;
		}
		g_activeGesturePointers.clear();
		return false;
	}

	if (input.flags & TouchInputFlags::DOWN) {
		// Handle the zones here, easier than with AnchorLayout.
		const float minX = zoneIndex_ == 0 ? 0.0f : bounds_.w * 0.5f;
		const float maxX = zoneIndex_ == 0 ? bounds_.w * 0.5f : bounds_.w;

		if (dragPointerId_ == -1 && input.x >= minX && input.x < maxX) {
			dragPointerId_ = input.id;
			lastX_ = input.x;
			lastY_ = input.y;
			downX_ = input.x;
			downY_ = input.y;
			analogStick_ = AnalogGestureStickIndex(zone);

			const float now = time_now_d();
			if (now - lastTapRelease_ < 0.3f && !haveDoubleTapped_) {
				if (ValidGestureKeyConfig(zone.iDoubleTapGesture))
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[zone.iDoubleTapGesture - 1], KeyInputFlags::DOWN);
				haveDoubleTapped_ = true;
			}

			lastTouchDown_ = now;
		}
	}
	if (input.flags & TouchInputFlags::MOVE) {
		if (input.id == dragPointerId_) {
			deltaX_ += input.x - lastX_;
			deltaY_ += input.y - lastY_;
			lastX_ = input.x;
			lastY_ = input.y;

			const float distance = sqrtf((input.x - downX_) * (input.x - downX_) + (input.y - downY_) * (input.y - downY_));
			// TODO: Configurable distance?
			if (distance > 50.0f * g_display.dpi_scale_x) {
				// The user has dragged some distance from the initial touch. Start ignoring button presses.
				g_activeGesturePointers.insert(input.id);
			} else {
				g_activeGesturePointers.erase(input.id);
			}

			if (analogStick_ != -1) {
				const float k = zone.fAnalogGestureSensitivity * 0.02;
				float dx = (input.x - downX_) * g_display.dpi_scale_x * k;
				float dy = (input.y - downY_) * g_display.dpi_scale_y * k;
				dx = std::clamp(dx, -1.0f, 1.0f);
				dy = std::clamp(dy, -1.0f, 1.0f);
				__CtrlSetAnalogXY(analogStick_, dx, -dy);
			}
		}
	}
	if (input.flags & TouchInputFlags::UP) {
		g_activeGesturePointers.erase(input.id);
		if (input.id == dragPointerId_) {
			dragPointerId_ = -1;
			if (time_now_d() - lastTouchDown_ < 0.3f)
				lastTapRelease_ = time_now_d();

			if (haveDoubleTapped_) {
				if (ValidGestureKeyConfig(zone.iDoubleTapGesture))
					controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[zone.iDoubleTapGesture - 1], KeyInputFlags::UP);
				haveDoubleTapped_ = false;
			}

			if (analogStick_ != -1) {
				__CtrlSetAnalogXY(analogStick_, 0, 0);
				analogStick_ = -1;
			}
		}
	}
	return true;
}

void GestureGamepad::Draw(UIContext &dc) {
	float opacity = g_Config.iTouchButtonOpacity / 100.0;
	if (opacity <= 0.0f)
		return;

	uint32_t colorBg = colorAlpha(GetButtonColor(), opacity);

	if (analogStick_ != -1 && dragPointerId_ != -1) {
		dc.Draw()->DrawImage(ImageID("I_CIRCLE"), downX_, downY_, 0.7f, colorBg, ALIGN_CENTER);
	}
}

void GestureGamepad::Update() {
	const float th = 1.0f;
	float dx = deltaX_ * g_display.dpi_scale_x * GetZone().fSwipeSensitivity;
	float dy = deltaY_ * g_display.dpi_scale_y * GetZone().fSwipeSensitivity;
	const float smoothing = GetZone().fSwipeSmoothing;
	deltaX_ *= smoothing;
	deltaY_ *= smoothing;

	if (!GetZone().bGestureControlEnabled) {
		return;
	}

	if (ValidGestureKeyConfig(GetZone().iSwipeRight)) {
		if (dx > th) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeRight - 1], KeyInputFlags::DOWN);
			swipeRightReleased_ = false;
		} else if (!swipeRightReleased_) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeRight -1], KeyInputFlags::UP);
			swipeRightReleased_ = true;
		}
	}
	if (ValidGestureKeyConfig(GetZone().iSwipeLeft)) {
		if (dx < -th) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeLeft - 1], KeyInputFlags::DOWN);
			swipeLeftReleased_ = false;
		} else if (!swipeLeftReleased_) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeLeft - 1], KeyInputFlags::UP);
			swipeLeftReleased_ = true;
		}
	}
	if (ValidGestureKeyConfig(GetZone().iSwipeUp)) {
		if (dy < -th) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeUp - 1], KeyInputFlags::DOWN);
			swipeUpReleased_ = false;
		} else if (!swipeUpReleased_) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeUp - 1], KeyInputFlags::UP);
			swipeUpReleased_ = true;
		}
	}
	if (ValidGestureKeyConfig(GetZone().iSwipeDown)) {
		if (dy > th) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeDown - 1], KeyInputFlags::DOWN);
			swipeDownReleased_ = false;
		} else if (!swipeDownReleased_) {
			controlMapper_->PSPKey(DEVICE_ID_TOUCH, GestureKey::keyList[GetZone().iSwipeDown - 1], KeyInputFlags::UP);
			swipeDownReleased_ = true;
		}
	}
}
