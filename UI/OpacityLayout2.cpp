// Copyright (c) 2012- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// PPSSPP Classic fork: per-button opacity for Layout 2 khusus pads.
// See UI/OpacityLayout2.h for the rules (Layout 1 untouched, no
// stored value = follow the global opacity, default 45% not forced).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Data/Format/IniFile.h"
#include "Common/File/Path.h"
#include "Common/Log.h"
#include "Common/Render/TextureAtlas.h"
#include "Common/System/Display.h"
#include "Common/System/System.h"
#include "Common/UI/Context.h"
#include "Common/UI/ScreenManager.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"

#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/System.h"  // g_paramSFO, DIRECTORY_SYSTEM (PathUtil)

#include "UI/GamepadEmu.h"
#include "UI/GOWOverlay.h"  // IsGodOfWarGame()
#include "UI/MCLAOverlay.h"
#include "UI/JU2Overlay.h"
#include "UI/JEOverlay.h"
#include "UI/SROverlay.h"
#include "UI/GTOverlay.h"
#include "UI/OpacityLayout2.h"

// ---------------------------------------------------------------------------
// Store: opacity_layout2.ini in the SYSTEM directory, one section per
// DISC_ID, one key per button (button key sanitized, percent 10-100).
// Loaded lazily once; the in-memory cache is what Draw reads, so the
// preview updates live while the slider moves and the file is written
// on slider release / reset / leaving the screen (auto-save, no save
// button). EmuScreen includes this file in its touch-controls
// signature, so returning to the game recreates the pad and applies.
// ---------------------------------------------------------------------------
namespace {

struct OpacityStore {
	bool loaded = false;
	bool dirty = false;
	IniFile ini;
	// discId -> button key -> percent (-1 = known unset)
	std::map<std::string, std::map<std::string, int>> cache;
};

OpacityStore g_opacityStore;

Path OpacityStorePath() {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "opacity_layout2.ini";
}

std::string CurrentDiscId() {
	if (g_paramSFO.IsValid()) {
		const std::string id = g_paramSFO.GetValueString("DISC_ID");
		if (!id.empty()) {
			return id;
		}
	}
	// Guitar Hero homebrew may ship without a DISC_ID; give its
	// opacity store a stable section anyway.
	return IsGuitarHeroGame() ? std::string("GUIT01367") : std::string();
}

std::string OpacityIniKey(const char *key) {
	std::string result(key ? key : "");
	for (char &c : result) {
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
		if (!ok) {
			c = '_';
		}
	}
	return result;
}

void EnsureOpacityStoreLoaded() {
	if (g_opacityStore.loaded) {
		return;
	}
	g_opacityStore.loaded = true;
	g_opacityStore.ini.Load(OpacityStorePath());
}

void SaveOpacityStore() {
	EnsureOpacityStoreLoaded();
	if (!g_opacityStore.dirty) {
		return;
	}
	if (g_opacityStore.ini.Save(OpacityStorePath())) {
		g_opacityStore.dirty = false;
	} else {
		WARN_LOG(Log::System, "OpacityLayout2: failed to save opacity_layout2.ini");
	}
}

void SetOpacityPercent(const char *key, int percent, bool save) {
	EnsureOpacityStoreLoaded();
	const std::string discId = CurrentDiscId();
	if (discId.empty() || !key) {
		return;
	}
	percent = std::min(100, std::max(10, percent));
	g_opacityStore.cache[discId][key] = percent;
	Section *section = g_opacityStore.ini.GetOrCreateSection(discId.c_str());
	section->Set(OpacityIniKey(key), percent);
	g_opacityStore.dirty = true;
	if (save) {
		SaveOpacityStore();
	}
}

bool IsFFType0GameForOpacity() {
	if (!g_paramSFO.IsValid()) {
		return false;
	}
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "NPJH50443" || id == "NPJH50444" || id == "ULJM05900" || id == "ULJM05901";
}

}  // namespace

bool IsOpacityLayout2Game() {
	return IsGodOfWarGame() || IsFFType0GameForOpacity() || IsMCLARemixGame() ||
		IsJuiced2Game() || IsJuicedEliminatorGame() || IsSegaRallyGame() ||
		IsGranTurismoGame() || IsTheWarriorsGame() || IsTekken6Game() || IsGuitarHeroGame();
}

int OpacityLayout2GetPercent(const char *key) {
	EnsureOpacityStoreLoaded();
	const std::string discId = CurrentDiscId();
	if (discId.empty() || !key) {
		return -1;
	}
	auto &gameCache = g_opacityStore.cache[discId];
	auto it = gameCache.find(key);
	if (it != gameCache.end()) {
		return it->second;
	}
	int percent = -1;
	if (const Section *section = g_opacityStore.ini.GetSection(discId.c_str())) {
		int value = -1;
		if (section->Get(OpacityIniKey(key), &value)) {
			percent = std::min(100, std::max(10, value));
		}
	}
	gameCache[key] = percent;
	return percent;
}

float OpacityLayout2EffectiveAlpha(const char *key, float fallbackOpacity, float floorOpacity, bool editMode) {
	const int percent = OpacityLayout2GetPercent(key);
	if (percent < 0) {
		return fallbackOpacity;
	}
	if (!editMode && (coreState == CORE_RUNTIME_ERROR || coreState == CORE_POWERDOWN || coreState == CORE_STEPPING_GE)) {
		return fallbackOpacity;
	}
	// The stored percent replaces the global percent; the auto-hide
	// fade (already folded into GamepadGetOpacity) still applies.
	float fade = 1.0f;
	if (!editMode && g_Config.iTouchButtonOpacity > 0) {
		fade = GamepadGetOpacity() / (g_Config.iTouchButtonOpacity / 100.0f);
		fade = std::min(1.0f, std::max(0.0f, fade));
	}
	return std::max(percent / 100.0f * fade, floorOpacity);
}

// ---------------------------------------------------------------------------
// Preview items: one per Layout 2 button of the current game, at the
// position/size the game itself uses (def table + layout-editor store
// for the racing overlays, Layout 2 config profile for GoW/FF), plus
// the gear (in the pad) and the global "UI" switch button. The real
// button objects draw themselves, so the preview art and the live
// per-button alpha are exactly the in-game ones. Buttons cannot be
// moved here - tap only selects.
// ---------------------------------------------------------------------------
namespace {

struct OpacityItem {
	std::string key;
	std::string label;
	float cx = 0.5f;  // centre, fraction of the full screen
	float cy = 0.5f;
	float w = 68.0f;  // size in dp at full screen (hit-test fallback)
	float h = 68.0f;
	float baseScale = 1.0f;   // stock button scale (full screen)
	float sizeScale = 1.0f;   // racing store size scale
	bool racing = false;
	bool uiSwitch = false;
	UI::View *view = nullptr;  // owned
	Bounds bounds = Bounds(0.0f, 0.0f, 0.0f, 0.0f);  // last drawn (hit test)
};

std::string RacingLabel(const char *key, const char *label) {
	if (std::strstr(key, "settings")) {
		return "Gear (jeda)";
	}
	if (label && label[0]) {
		return label;
	}
	// Strip the game prefix ("GT throttle pedal" -> "throttle pedal").
	const char *space = std::strchr(key, ' ');
	return space ? space + 1 : key;
}

template <typename Def, typename Group, typename Override, typename Button>
void AddRacingItems(std::vector<OpacityItem> &items, Group group,
		const Def *(*getDefs)(Group, int &),
		void (*defaultCenter)(Group, const Def &, float, float, float &, float &),
		bool (*getOverride)(Group, const char *, Override &),
		Button *(*createButton)(const Def &, ControlMapper *, UI::LayoutParams *),
		float fullW, float fullH) {
	int count = 0;
	const Def *defs = getDefs(group, count);
	for (int i = 0; i < count; i++) {
		const Def &def = defs[i];
		Override ov;
		const bool hasOverride = getOverride(group, def.key, ov);
		// Editor-hidden buttons are not in game, so they are not
		// in the opacity example either (example = in-game pad).
		if ((hasOverride && ov.hidden) || (!hasOverride && def.hiddenByDefault)) {
			continue;
		}
		float cx = def.x, cy = def.y;
		defaultCenter(group, def, fullW, fullH, cx, cy);
		OpacityItem item;
		item.key = def.key;
		item.label = RacingLabel(def.key, def.label);
		item.cx = hasOverride ? ov.x : cx;
		item.cy = hasOverride ? ov.y : cy;
		item.w = def.w;
		item.h = def.h;
		item.sizeScale = hasOverride ? ov.scale : 1.0f;
		item.racing = true;
		Button *button = createButton(def, nullptr, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
		// Edit mode: inert (no game input) and drawn at the exact
		// per-button percent.
		button->SetEditMode(true);
		item.view = button;
		items.push_back(std::move(item));
	}
}

void AddStockItem(std::vector<OpacityItem> &items, const char *key, const char *label,
		float cx, float cy, float scale, ImageID bgImg, ImageID img, const char *art,
		bool flipH = false, float minimumAlpha = 0.0f) {
	auto *button = new MultiTouchButton(key, bgImg, bgImg, img, scale,
		new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
	if (art) {
		button->SetArtImage(art);
	}
	if (flipH) {
		button->FlipImageH(true);
	}
	if (minimumAlpha > 0.0f) {
		button->SetMinimumAlpha(minimumAlpha);
	}
	button->SetOpacityLayout2Key(key);
	OpacityItem item;
	item.key = key;
	item.label = label;
	item.cx = cx;
	item.cy = cy;
	item.baseScale = scale;
	item.view = button;
	items.push_back(std::move(item));
}

// GoW / FF Type-0: Layout 2 is the stock pad shape with special art
// and combo buttons, positions from the Layout 2 config profile -
// the same sources GamepadEmuView and the layout editor use.
void AddStockLayout2Items(std::vector<OpacityItem> &items, bool gow, bool warriors, bool tekken6, bool guitarHero,
		const TouchControlConfig &touch, float fullW, float fullH) {
	const ImageID roundImage = g_Config.iTouchButtonStyle ? ImageID("I_ROUND_LINE") : ImageID("I_ROUND");
	const ImageID rectImage = g_Config.iTouchButtonStyle ? ImageID("I_RECT_LINE") : ImageID("I_RECT");
	const ImageID shoulderImage = g_Config.iTouchButtonStyle ? ImageID("I_SHOULDER_LINE") : ImageID("I_SHOULDER");
	const ImageID stickImage = g_Config.iTouchButtonStyle ? ImageID("I_STICK_LINE") : ImageID("I_STICK");
	const ImageID stickBg = g_Config.iTouchButtonStyle ? ImageID("I_STICK_BG_LINE") : ImageID("I_STICK_BG");

	// Gear (pause) first, like the preview. Every stock button is
	// filtered with the same show flag GamepadEmuView uses, so the
	// example never shows ghost buttons (right analog / HOME)
	// that are off in the Layout 2 profile.
	if (touch.touchPauseKey.show) {
		AddStockItem(items, "Pause button", "Gear (jeda)", touch.touchPauseKey.x, touch.touchPauseKey.y,
		touch.touchPauseKey.scale, roundImage, ImageID("I_HAMBURGER"), "orig_ui/BUTTON_SETTINGS.png", false, 0.1f);
	}
	if (touch.touchLKey.show) {
		AddStockItem(items, "Left shoulder button", "L", touch.touchLKey.x, touch.touchLKey.y,
		touch.touchLKey.scale, gow ? roundImage : shoulderImage, ImageID("I_L"),
			gow ? "gow2_ui/BLOCK.png" : "orig_ui/BUTTON_L.png");
	}
	if (touch.touchRKey.show) {
		AddStockItem(items, "Right shoulder button", "R", touch.touchRKey.x, touch.touchRKey.y,
		touch.touchRKey.scale, gow ? roundImage : shoulderImage, ImageID("I_R"),
			gow ? "gow2_ui/THERA.png" : "orig_ui/BUTTON_R.png", true);
	}

	// Action buttons: per-button position when stored, else the
	// cluster centre + spacing offset (GamepadEmuView's rule).
	const float spacing = touch.fActionButtonSpacing * baseActionButtonSpacing;
	struct ActionDef {
		bool show;
		const ConfigTouchPos &perButton;
		float offX, offY;
		ImageID img;
		const char *key;
		const char *label;
		const char *art;
	};
	const ActionDef actions[4] = {
		{ touch.bShowTouchCircle, touch.touchActionCircle, spacing, 0.0f, ImageID("I_CIRCLE"), "Circle button", "Circle", gow ? "gow2_ui/GRAB.png" : tekken6 ? "tekken6_ui/CIRCLE.png" : "orig_ui/BUTTON_O.png" },
		{ touch.bShowTouchCross, touch.touchActionCross, 0.0f, spacing, ImageID("I_CROSS"), "Cross button", "Cross", gow ? "gow2_ui/JUMP.png" : tekken6 ? "tekken6_ui/CROSS.png" : "orig_ui/BUTTON_X.png" },
		{ touch.bShowTouchTriangle, touch.touchActionTriangle, 0.0f, -spacing, ImageID("I_TRIANGLE"), "Triangle button", "Triangle", gow ? "gow2_ui/HEAVY.png" : tekken6 ? "tekken6_ui/TRIANGLE.png" : "orig_ui/BUTTON_TRIANGLE.png" },
		{ touch.bShowTouchSquare, touch.touchActionSquare, -spacing, 0.0f, ImageID("I_SQUARE"), "Square button", "Square", gow ? "gow2_ui/LIGHT.png" : tekken6 ? "tekken6_ui/SQUARE.png" : "orig_ui/BUTTON_SQUARE.png" },
	};
	for (const ActionDef &def : actions) {
		// Guitar Hero: Circle/Triangle are the Blue/Yellow frets;
		// only the missing Cross/Square show, nothing doubled.
		if (guitarHero && (std::string_view(def.key) == "Circle button" || std::string_view(def.key) == "Triangle button")) continue;
		const bool own = def.perButton.x != -1.0f;
		// Same rule as GamepadEmuView::addActionButton: bShowTouch*
		// plus the show flag of the position actually used.
		if (!def.show || !(own ? def.perButton.show : touch.touchActionButtonCenter.show)) {
			continue;
		}
		AddStockItem(items, def.key, def.label,
			own ? def.perButton.x : touch.touchActionButtonCenter.x + def.offX / fullW,
			own ? def.perButton.y : touch.touchActionButtonCenter.y + def.offY / fullH,
			own ? def.perButton.scale : touch.touchActionButtonCenter.scale,
			roundImage, def.img, def.art);
	}

	// D-pad arms, one opacity each (right, down, left, up).
	const float armOff = D_pad_Radius * touch.fDpadSpacing;
	const ImageID dirImage = g_Config.iTouchButtonStyle ? ImageID("I_DIR_LINE") : ImageID("I_DIR");
	struct ArmDef {
		const ConfigTouchPos &perArm;
		float offX, offY;
		const char *key;
		const char *label;
		const char *art;
	};
	const ArmDef arms[4] = {
		{ touch.touchDpadRight, armOff, 0.0f, "D-pad right", "D-Pad kanan", "orig_ui/DPAD_RIGHT.png" },
		{ touch.touchDpadDown, 0.0f, armOff, "D-pad down", "D-Pad bawah", "orig_ui/DPAD_DOWN.png" },
		{ touch.touchDpadLeft, -armOff, 0.0f, "D-pad left", "D-Pad kiri", "orig_ui/DPAD_LEFT.png" },
		{ touch.touchDpadUp, 0.0f, -armOff, "D-pad up", "D-Pad atas", "orig_ui/DPAD_UP.png" },
	};
	for (const ArmDef &def : arms) {
		// Guitar Hero: left/up arms are the Green/Red frets.
		if (guitarHero && (std::string_view(def.key) == "D-pad left" || std::string_view(def.key) == "D-pad up")) continue;
		if (!touch.touchDpad.show || !def.perArm.show) {
			continue;
		}
		const bool own = def.perArm.x != -1.0f;
		AddStockItem(items, def.key, def.label,
			own ? def.perArm.x : touch.touchDpad.x + def.offX / fullW,
			own ? def.perArm.y : touch.touchDpad.y + def.offY / fullH,
			own ? def.perArm.scale : touch.touchDpad.scale,
			dirImage, ImageID("I_ARROW"), def.art);
	}

	// Analog sticks.
	if (touch.touchAnalogStick.show) {
		auto *stick = new PSPStick(stickBg, "Left analog stick", stickImage, ImageID("I_STICK"), 0,
			touch.touchAnalogStick.scale, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
		stick->SetOpacityLayout2Key("Left analog stick");
		OpacityItem item;
		item.key = "Left analog stick";
		item.label = "Analog kiri";
		item.cx = touch.touchAnalogStick.x;
		item.cy = touch.touchAnalogStick.y;
		item.baseScale = touch.touchAnalogStick.scale;
		item.view = stick;
		items.push_back(std::move(item));
	}
	if (!guitarHero && touch.touchRightAnalogStick.show) {
		auto *stick = new PSPStick(stickBg, "Right analog stick", stickImage, ImageID("I_STICK"), 1,
			touch.touchRightAnalogStick.scale, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
		stick->SetOpacityLayout2Key("Right analog stick");
		OpacityItem item;
		item.key = "Right analog stick";
		item.label = "Analog kanan";
		item.cx = touch.touchRightAnalogStick.x;
		item.cy = touch.touchRightAnalogStick.y;
		item.baseScale = touch.touchRightAnalogStick.scale;
		item.view = stick;
		items.push_back(std::move(item));
	}

	if (touch.touchStartKey.show) {
		AddStockItem(items, "Start button", "START", touch.touchStartKey.x, touch.touchStartKey.y,
		touch.touchStartKey.scale, rectImage, ImageID("I_START"), "orig_ui/BUTTON_START.png");
	}
	if (touch.touchSelectKey.show) {
		AddStockItem(items, "Select button", "SELECT", touch.touchSelectKey.x, touch.touchSelectKey.y,
		touch.touchSelectKey.scale, rectImage, ImageID("I_SELECT"), "orig_ui/BUTTON_SELECT.png");
	}
	if (!guitarHero && touch.touchHomeKey.show) {
		AddStockItem(items, "Home button", "HOME", touch.touchHomeKey.x, touch.touchHomeKey.y,
		touch.touchHomeKey.scale, rectImage, ImageID("I_HOME"), "orig_ui/BUTTON_HOME.png");
	}
	if (touch.touchFastForwardKey.show) {
		AddStockItem(items, "Fast-forward button", ">>", touch.touchFastForwardKey.x, touch.touchFastForwardKey.y,
		touch.touchFastForwardKey.scale, rectImage, ImageID("I_FAST_FORWARD_LINE"), "orig_ui/BUTTON_FAST_FORWARD.png");
	}

	// Combo buttons (same defaults as GamepadEmuView).
	auto addCombo = [&](const ConfigTouchPos &pos, const char *key, const char *label,
			const char *art, float defX, float defY, float defScale = 1.15f) {
		// A hidden Warriors combo is not in game, so it is not in
		// the opacity example either (example = in-game pad).
		if ((warriors || tekken6 || guitarHero) && !pos.show) {
			return;
		}
		const bool moved = pos.x != -1.0f;
		AddStockItem(items, key, label, moved ? pos.x : defX, moved ? pos.y : defY,
			moved ? pos.scale : defScale, roundImage, ImageID::invalid(), art);
	};
	if (warriors) {
		addCombo(touch.touchWarriorsSquareSquareCross, "Warriors Square Square Cross combo", "Square Square Cross", "warriors_ui/SQUARE_SQUARE_CROSS.png", 0.4639f, 0.3694f);
		addCombo(touch.touchWarriorsDive, "Warriors Dive L+Square combo", "Dive L+Square", "warriors_ui/DIVE.png", 0.5420f, 0.3694f);
		addCombo(touch.touchWarriorsStrong, "Warriors Strong Square+Cross combo", "Strong Square+Cross", "warriors_ui/STRONG.png", 0.6201f, 0.3694f);
		addCombo(touch.touchWarriorsHoldCircle, "Warriors Hold Circle combo", "Circle tahan", "warriors_ui/HOLD_CIRCLE.png", 0.6982f, 0.3694f);
		addCombo(touch.touchWarriorsRage, "Warriors Rage L+R combo", "Rage L+R", "warriors_ui/RAGE.png", 0.5420f, 0.5568f);
		addCombo(touch.touchWarriorsShoulder, "Warriors Shoulder L+Cross combo", "Shoulder L+Cross", "warriors_ui/SHOULDER.png", 0.6201f, 0.5568f);
		addCombo(touch.touchWarriorsSpray, "Warriors Spray Triangle+Circle combo", "Spray Triangle+Circle", "warriors_ui/SPRAY.png", 0.6982f, 0.5568f);
		addCombo(touch.touchWarriorsGrapple, "Warriors Grapple Cross+Circle combo", "Grapple Cross+Circle", "warriors_ui/GRAPPLE.png", 0.6201f, 0.7442f);
	} else if (guitarHero) {
		addCombo(touch.touchGuitarHeroGreen, "GuitarHero Green fret", "Green", "guitarhero_ui/GREEN.png", 0.3125f, 0.7100f, 1.25f);
		addCombo(touch.touchGuitarHeroRed, "GuitarHero Red fret", "Red", "guitarhero_ui/RED.png", 0.4063f, 0.7100f, 1.25f);
		addCombo(touch.touchGuitarHeroYellow, "GuitarHero Yellow fret", "Yellow", "guitarhero_ui/YELLOW.png", 0.5000f, 0.7100f, 1.25f);
		addCombo(touch.touchGuitarHeroBlue, "GuitarHero Blue fret", "Blue", "guitarhero_ui/BLUE.png", 0.5938f, 0.7100f, 1.25f);
		addCombo(touch.touchGuitarHeroOrange, "GuitarHero Orange fret", "Orange", "guitarhero_ui/ORANGE.png", 0.6875f, 0.7100f, 1.25f);
	} else if (tekken6) {
		addCombo(touch.touchTekken6Combo1, "Tekken6 Combo1 Square+Triangle combo", "Combo 1", "tekken6_ui/COMBO1.png", 0.4250f, 0.3694f);
		addCombo(touch.touchTekken6Combo2, "Tekken6 Combo2 Cross+Circle combo", "Combo 2", "tekken6_ui/COMBO2.png", 0.5030f, 0.3694f);
		addCombo(touch.touchTekken6Combo3, "Tekken6 Combo3 Square+Cross combo", "Combo 3", "tekken6_ui/COMBO3.png", 0.4250f, 0.5568f);
		addCombo(touch.touchTekken6Combo4, "Tekken6 Combo4 Triangle+Circle combo", "Combo 4", "tekken6_ui/COMBO4.png", 0.5030f, 0.5568f);
	} else if (gow) {
		addCombo(touch.touchGoWEvade, "GoW Evade L+R combo", "Evade L+R", "gow2_ui/EVADE.png", 0.29f, 0.68f);
		addCombo(touch.touchGoWHyperion, "GoW Hyperion L+Circle combo", "Hyperion L+Circle", "gow2_ui/HYPERION.png", 0.395f, 0.68f);
		addCombo(touch.touchGoWCyclone, "GoW Cyclone L+Square combo", "Cyclone L+Square", "gow2_ui/CYCLONE.png", 0.50f, 0.68f);
		addCombo(touch.touchGoWTartarus, "GoW Tartarus L+Triangle combo", "Tartarus L+Triangle", "gow2_ui/TARTARUS.png", 0.605f, 0.68f);
	} else {
		addCombo(touch.touchFFComboLR, "FF Type-0 L+R combo", "Combo L+R", "ff_ui/COMBO_LR.png", 0.655f, 0.52f);
	}

	// Shown custom buttons only (hidden ones would clutter).
	for (int i = 0; !guitarHero && i < TouchControlConfig::CUSTOM_BUTTON_COUNT; i++) {
		if (!touch.touchCustom[i].show) {
			continue;
		}
		CustomKeyData::Sanitize(g_Config.CustomButton[i]);
		char key[64];
		snprintf(key, sizeof(key), "Custom %d button", i + 1);
		char label[64];
		snprintf(label, sizeof(label), "Custom %d", i + 1);
		auto *button = new MultiTouchButton(key,
			g_Config.iTouchButtonStyle == 0 ? CustomKeyData::customKeyShapes[g_Config.CustomButton[i].shape].i
				: CustomKeyData::customKeyShapes[g_Config.CustomButton[i].shape].l,
			CustomKeyData::customKeyShapes[g_Config.CustomButton[i].shape].i,
			CustomKeyData::customKeyImages[g_Config.CustomButton[i].image].i,
			touch.touchCustom[i].scale, new UI::LayoutParams(UI::FILL_PARENT, UI::FILL_PARENT));
		button->SetAngle(CustomKeyData::customKeyImages[g_Config.CustomButton[i].image].r,
			CustomKeyData::customKeyShapes[g_Config.CustomButton[i].shape].r);
		button->FlipImageH(CustomKeyData::customKeyShapes[g_Config.CustomButton[i].shape].f);
		button->SetOpacityLayout2Key(key);
		OpacityItem item;
		item.key = key;
		item.label = label;
		item.cx = touch.touchCustom[i].x;
		item.cy = touch.touchCustom[i].y;
		item.baseScale = touch.touchCustom[i].scale;
		item.view = button;
		items.push_back(std::move(item));
	}
}

void AddUISwitchItem(std::vector<OpacityItem> &items, float fullW, float fullH) {
	const ConfigTouchPos &pos = g_Config.touchLayoutSwitchKey;
	float switchX = pos.x * fullW;
	float switchY = pos.y * fullH;
	// Same levelling as the in-game DualPadLayoutView.
	if (std::abs(switchX - (fullW * 0.5f + 58.0f)) < 24.0f && std::abs(switchY - 36.0f) < 24.0f) {
		switchX = fullW * 0.5f + 64.0f;
		switchY = 36.0f;
	}
	OpacityItem item;
	item.key = "Layout switch button";
	item.label = "UI";
	item.cx = fullW > 0.0f ? switchX / fullW : 0.5f;
	item.cy = fullH > 0.0f ? switchY / fullH : 0.1f;
	item.baseScale = pos.scale;
	item.uiSwitch = true;
	items.push_back(std::move(item));
}

}  // namespace

// ---------------------------------------------------------------------------
// The screen itself, following the owner's preview: back + title +
// percent badge on top, the button preview panel in the middle
// (tap a button to select it, highlighted with its name tag), and
// the slider panel below with Reset semua. No save button.
// ---------------------------------------------------------------------------
namespace {

// PPSSPP colours are ABGR (alpha, blue, green, red), NOT ARGB:
// writing navy as 0xFF0D223A rendered brown on device (R/B swapped).
// Values below are the house navy/ice-blue (PauseScreen panels +
// owner preview), byte-swapped: BG #071426, panel #0D223A,
// border #2D5F8C, ice accent #7DD3FC, muted #9FB6C9, track #1C466E.
const uint32_t COL_BG = 0xFF261407;
const uint32_t COL_PANEL = 0xFF3A220D;
const uint32_t COL_BORDER = 0xFF8C5F2D;
const uint32_t COL_ACCENT = 0xFFFCD37D;
const uint32_t COL_TEXT = 0xFFFFFFFF;
const uint32_t COL_MUTED = 0xFFC9B69F;
const uint32_t COL_TRACK = 0xFF6E461C;
const uint32_t COL_TAG = 0xFF6E4A10;  // #104A6E

void FillRectColor(UIContext &dc, uint32_t color, const Bounds &b) {
	dc.FillRect(UI::Drawable(color), b);
}

void DrawPanel(UIContext &dc, const Bounds &b) {
	// Rounded navy panel + border, same style as PauseScreen.
	const float radius = std::min(16.0f, b.h * 0.22f);
	dc.Draw()->DrawRoundRect(b, radius, COL_PANEL, RoundRectStyle::Filled);
	dc.Draw()->DrawRoundRect(b, radius, COL_BORDER, RoundRectStyle::OutlineThin);
}

void DrawDisc(UIContext &dc, float cx, float cy, float r, uint32_t color) {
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
			FillRectColor(dc, color, Bounds(cx - half, y0, 2.0f * half, (y1 - y0) + 0.5f));
		}
	}
}

// Left-aligned text (DrawText centres, so offset by half the width).
float DrawTextLeft(UIContext &dc, const std::string &text, float x, float cy, float scale, uint32_t color) {
	float tw = 0.0f, th = 0.0f;
	dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, text, &tw, &th);
	dc.SetFontScale(scale, scale);
	dc.DrawText(dc.GetTheme().uiFont, text, x + tw * scale * 0.5f, cy, color, ALIGN_CENTER);
	dc.SetFontScale(1.0f, 1.0f);
	return tw * scale;
}

void DrawTextCenter(UIContext &dc, const std::string &text, float cx, float cy, float scale, uint32_t color) {
	dc.SetFontScale(scale, scale);
	dc.DrawText(dc.GetTheme().uiFont, text, cx, cy, color, ALIGN_CENTER);
	dc.SetFontScale(1.0f, 1.0f);
}

// Largest scale <= desired whose measured text fits maxW x maxH, so
// no label can spill past its panel edge on any screen height.
float FitTextScale(UIContext &dc, const std::string &text, float desired, float maxW, float maxH) {
	float tw = 0.0f, th = 0.0f;
	dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, text, &tw, &th);
	float scale = desired;
	if (tw > 0.0f && maxW > 0.0f) {
		scale = std::min(scale, maxW / tw);
	}
	if (th > 0.0f && maxH > 0.0f) {
		scale = std::min(scale, maxH / th);
	}
	return std::max(0.3f, scale);
}

// ViewGroup (not plain View) because UIScreen::root_ is a ViewGroup*.
// The preview buttons are not children - they are drawn manually in
// Draw() - so Measure only sizes this view itself and Layout is empty.
class OpacityLayout2View : public UI::ViewGroup {
public:
	OpacityLayout2View(std::vector<OpacityItem> items, float fullW, float fullH,
			std::function<void()> onBack, UI::LayoutParams *layoutParams)
		: UI::ViewGroup(layoutParams), items_(std::move(items)), fullW_(fullW), fullH_(fullH), onBack_(std::move(onBack)) {
		// Default selection: GAS where there is one (owner preview),
		// else Cross, else the first button.
		selected_ = 0;
		for (size_t i = 0; i < items_.size(); i++) {
			if (items_[i].label == "GAS") {
				selected_ = (int)i;
				break;
			}
			if (items_[i].key == "Cross button") {
				selected_ = (int)i;
			}
		}
		percent_ = EffectivePercent();
	}

	~OpacityLayout2View() override {
		for (auto &item : items_) {
			delete item.view;
		}
	}

	void Measure(const UIContext &dc, UI::MeasureSpec horiz, UI::MeasureSpec vert) override {
		UI::MeasureBySpec(layoutParams_->width, 0.0f, horiz, &measuredWidth_);
		UI::MeasureBySpec(layoutParams_->height, 0.0f, vert, &measuredHeight_);
	}

	void Layout() override {
		// No child views to position; Draw() places everything.
	}

	bool Touch(const TouchInput &input) override {
		const Rects r = ComputeRects();
		if (input.flags & TouchInputFlags::DOWN) {
			if (r.back.Contains(input.x, input.y)) {
				SaveOpacityStore();
				if (onBack_) {
					onBack_();
				}
				return true;
			}
			if (r.reset.Contains(input.x, input.y)) {
				for (const auto &item : items_) {
					SetOpacityPercent(item.key.c_str(), 45, false);
				}
				SaveOpacityStore();
				percent_ = 45;
				return true;
			}
			if (r.sliderHit.Contains(input.x, input.y)) {
				sliderDragging_ = true;
				SetPercentFromSlider(input.x, r);
				return true;
			}
			// Tap a button to select it (nearest centre wins on
			// overlap). Positions cannot be moved on this screen.
			int best = -1;
			float bestDist = 0.0f;
			for (size_t i = 0; i < items_.size(); i++) {
				const Bounds &b = items_[i].bounds;
				if (b.w <= 0.0f || !b.Expand(10.0f, 10.0f).Contains(input.x, input.y)) {
					continue;
				}
				const float dx = b.centerX() - input.x;
				const float dy = b.centerY() - input.y;
				const float dist = dx * dx + dy * dy;
				if (best < 0 || dist < bestDist) {
					best = (int)i;
					bestDist = dist;
				}
			}
			if (best >= 0) {
				selected_ = best;
				percent_ = EffectivePercent();
				return true;
			}
		}
		if ((input.flags & TouchInputFlags::MOVE) && sliderDragging_) {
			SetPercentFromSlider(input.x, r);
			return true;
		}
		if ((input.flags & TouchInputFlags::UP) && sliderDragging_) {
			sliderDragging_ = false;
			SaveOpacityStore();  // auto-save, no save button
			return true;
		}
		return true;
	}

	void Draw(UIContext &dc) override {
		const Rects r = ComputeRects();
		// Font unit follows screen height (preview proportions), so
		// text and panels scale together instead of fixed dp sizes
		// overflowing a shorter screen.
		const float k = std::min(1.1f, std::max(0.7f, bounds_.h / 480.0f));
		const float pad = std::max(16.0f * k, bounds_.w * 0.014f);
		// Preview exactly the in-game percent: unstored buttons at
		// the global opacity, stored ones at their own (the button
		// Draw code applies the per-button value on top of this).
		GamepadUpdateOpacity(g_Config.iTouchButtonOpacity / 100.0f);
		PreloadArt(dc);

		FillRectColor(dc, COL_BG, bounds_);

		// Header: back, title, percent badge. Every label is fitted
		// to its box (FitTextScale) with padding on all sides.
		DrawPanel(dc, r.back);
		DrawTextCenter(dc, "< Kembali", r.back.centerX(), r.back.centerY(),
			FitTextScale(dc, "< Kembali", 0.95f * k, r.back.w - 14.0f * k, r.back.h * 0.62f), COL_TEXT);
		const float titleX = r.back.x2() + 18.0f * k;
		const float titleW = r.badge.x - 14.0f * k - titleX;
		DrawTextLeft(dc, "Opacity Layout 2", titleX, r.back.y + r.back.h * 0.36f,
			FitTextScale(dc, "Opacity Layout 2", 1.55f * k, titleW, r.back.h * 0.66f), COL_TEXT);
		DrawTextLeft(dc, "Berlaku untuk semua game Layout 2 khusus", titleX, r.back.y + r.back.h * 0.84f,
			FitTextScale(dc, "Berlaku untuk semua game Layout 2 khusus", 0.8f * k, titleW, r.back.h * 0.32f), COL_MUTED);
		DrawPanel(dc, r.badge);
		char badge[16];
		snprintf(badge, sizeof(badge), "%d%%", percent_);
		DrawTextCenter(dc, badge, r.badge.centerX(), r.badge.centerY(),
			FitTextScale(dc, badge, 1.25f * k, r.badge.w - 14.0f * k, r.badge.h * 0.62f), COL_ACCENT);

		// Preview panel + buttons.
		DrawPanel(dc, r.preview);
		DrawTextLeft(dc, "TAP TOMBOL BUAT ATUR SENDIRI-SENDIRI", r.preview.x + pad, r.preview.y + r.preview.h * 0.055f,
			FitTextScale(dc, "TAP TOMBOL BUAT ATUR SENDIRI-SENDIRI", 0.75f * k, r.preview.w - pad * 2.0f, r.preview.h * 0.09f), COL_MUTED);
		DrawItems(dc, r);

		// Slider panel: title/sub/slider/labels all inside the panel
		// with bottom padding (fractions of panel height, fitted).
		DrawPanel(dc, r.bottom);
		const std::string &label = items_.empty() ? std::string() : items_[selected_].label;
		const std::string title = "Opacity " + label;
		DrawTextLeft(dc, title, r.bottom.x + pad, r.bottom.y + r.bottom.h * 0.21f,
			FitTextScale(dc, title, 1.2f * k, r.reset.x - pad * 1.6f - (r.bottom.x + pad), r.bottom.h * 0.34f), COL_TEXT);
		const std::string sub = "Slider ini mengatur tombol " + label + " saja - tap tombol lain, termasuk gear/UI, buat atur sendiri";
		DrawTextLeft(dc, sub, r.bottom.x + pad, r.bottom.y + r.bottom.h * 0.43f,
			FitTextScale(dc, sub, 0.78f * k, r.reset.x - pad * 1.6f - (r.bottom.x + pad), r.bottom.h * 0.24f), COL_MUTED);
		const float trackH = std::max(5.0f, 6.0f * k);
		FillRectColor(dc, COL_TRACK, Bounds(r.slider.x, r.slider.centerY() - trackH * 0.5f, r.slider.w, trackH));
		const float frac = (percent_ - 10) / 90.0f;
		FillRectColor(dc, COL_ACCENT, Bounds(r.slider.x, r.slider.centerY() - trackH * 0.5f, r.slider.w * frac, trackH));
		DrawDisc(dc, r.slider.x + r.slider.w * frac, r.slider.centerY(), 11.0f * k, COL_TEXT);
		const float labelCy = r.bottom.y2() - r.bottom.h * 0.12f;
		DrawTextLeft(dc, "10%", r.slider.x, labelCy,
			FitTextScale(dc, "10%", 0.75f * k, 60.0f * k, r.bottom.h * 0.18f), COL_MUTED);
		DrawTextCenter(dc, "100%", r.slider.x2() - 20.0f * k, labelCy,
			FitTextScale(dc, "100%", 0.75f * k, 64.0f * k, r.bottom.h * 0.18f), COL_MUTED);
		DrawPanel(dc, r.reset);
		DrawTextCenter(dc, "Reset semua", r.reset.centerX(), r.reset.y + r.reset.h * 0.36f,
			FitTextScale(dc, "Reset semua", 1.05f * k, r.reset.w - 16.0f * k, r.reset.h * 0.42f), COL_TEXT);
		DrawTextCenter(dc, "semua kembali 45%", r.reset.centerX(), r.reset.y + r.reset.h * 0.73f,
			FitTextScale(dc, "semua kembali 45%", 0.75f * k, r.reset.w - 16.0f * k, r.reset.h * 0.34f), COL_MUTED);
	}

private:
	struct Rects {
		Bounds back, badge, preview, bottom, slider, sliderHit, reset;
	};

	// Preview proportions (owner Preview-Opacity-Fix): header ~13%
	// of height, preview panel ~56%, slider panel ~24%. The old
	// fixed 68+138dp chrome left the preview only ~40% tall, which
	// shrank every example button to ~1/3 of its in-game size.
	Rects ComputeRects() const {
		Rects r;
		const float W = bounds_.w;
		const float H = bounds_.h;
		const float k = std::min(1.1f, std::max(0.7f, H / 480.0f));
		const float margin = std::max(12.0f * k, W * 0.017f);
		const float pad = std::max(16.0f * k, W * 0.014f);
		const float headerH = H * 0.105f;
		const float headW = std::min(W * 0.14f, std::max(112.0f * k, W * 0.096f));
		r.back = Bounds(bounds_.x + margin, bounds_.y + H * 0.028f, headW, headerH);
		r.badge = Bounds(bounds_.x2() - margin - headW, bounds_.y + H * 0.028f, headW, headerH);
		const float bottomH = H * 0.243f;
		r.bottom = Bounds(bounds_.x + margin, bounds_.y2() - H * 0.025f - bottomH, W - margin * 2.0f, bottomH);
		const float previewY = bounds_.y + H * 0.152f;
		r.preview = Bounds(bounds_.x + margin, previewY, W - margin * 2.0f,
			r.bottom.y - H * 0.017f - previewY);
		const float resetW = std::min(W * 0.20f, std::max(160.0f * k, W * 0.145f));
		r.reset = Bounds(r.bottom.x2() - pad - resetW, r.bottom.y + bottomH * 0.10f, resetW, bottomH * 0.54f);
		r.slider = Bounds(r.bottom.x + pad, r.bottom.y + bottomH * 0.66f,
			r.reset.x - pad * 1.4f - (r.bottom.x + pad), 8.0f * k);
		r.sliderHit = r.slider.Expand(14.0f * k, bottomH * 0.16f);
		return r;
	}

	int EffectivePercent() const {
		if (items_.empty()) {
			return 45;
		}
		const int stored = OpacityLayout2GetPercent(items_[selected_].key.c_str());
		if (stored >= 0) {
			return stored;
		}
		// Unset: the slider starts at the effective (global) value.
		return std::min(100, std::max(10, g_Config.iTouchButtonOpacity));
	}

	void SetPercentFromSlider(float x, const Rects &r) {
		const float frac = std::min(1.0f, std::max(0.0f, (x - r.slider.x) / std::max(1.0f, r.slider.w)));
		const int percent = 10 + (int)std::lround(frac * 90.0f);
		if (percent != percent_ && !items_.empty()) {
			percent_ = percent;
			// Cache updates now (preview live); file writes on release.
			SetOpacityPercent(items_[selected_].key.c_str(), percent, false);
		}
	}

	void PreloadArt(UIContext &dc) {
		Draw::DrawContext *draw = dc.GetDrawContext();
		static const char *stockArt[] = {
			"orig_ui/BUTTON_FAST_FORWARD.png", "orig_ui/BUTTON_HOME.png",
			"orig_ui/BUTTON_L.png", "orig_ui/BUTTON_O.png", "orig_ui/BUTTON_R.png",
			"orig_ui/BUTTON_SELECT.png", "orig_ui/BUTTON_SETTINGS.png",
			"orig_ui/BUTTON_SQUARE.png", "orig_ui/BUTTON_START.png",
			"orig_ui/BUTTON_TRIANGLE.png", "orig_ui/BUTTON_X.png",
			"orig_ui/DPAD_DOWN.png", "orig_ui/DPAD_LEFT.png",
			"orig_ui/DPAD_RIGHT.png", "orig_ui/DPAD_UP.png",
			"orig_ui/STICK_BASE.png", "orig_ui/STICK_NUB.png",
			"dual_ui/BUTTON_UI.png",
		};
		for (const char *path : stockArt) {
			PreloadCachedTouchArtTexture(draw, path);
		}
		if (IsMCLARemixGame()) {
			PreloadMCLAOverlayTextures(draw);
		} else if (IsJuiced2Game()) {
			PreloadJU2OverlayTextures(draw);
		} else if (IsJuicedEliminatorGame()) {
			PreloadJEOverlayTextures(draw);
		} else if (IsSegaRallyGame()) {
			PreloadSROverlayTextures(draw);
		} else if (IsGranTurismoGame()) {
			PreloadGTOverlayTextures(draw);
		} else if (IsTheWarriorsGame()) {
			static const char *warriorsArt[] = {
				"warriors_ui/DIVE.png", "warriors_ui/STRONG.png", "warriors_ui/HOLD_CIRCLE.png",
				"warriors_ui/RAGE.png", "warriors_ui/SHOULDER.png", "warriors_ui/SPRAY.png",
				"warriors_ui/GRAPPLE.png", "warriors_ui/SQUARE_SQUARE_CROSS.png",
			};
			for (const char *path : warriorsArt) {
				PreloadCachedTouchArtTexture(draw, path);
			}
		} else if (IsTekken6Game()) {
			for (const char *path : {"tekken6_ui/COMBO1.png", "tekken6_ui/COMBO2.png", "tekken6_ui/COMBO3.png", "tekken6_ui/COMBO4.png", "tekken6_ui/SQUARE.png", "tekken6_ui/TRIANGLE.png", "tekken6_ui/CROSS.png", "tekken6_ui/CIRCLE.png"}) {
				PreloadCachedTouchArtTexture(draw, path);
			}
		} else if (IsGuitarHeroGame()) {
			for (const char *path : {"guitarhero_ui/GREEN.png", "guitarhero_ui/RED.png", "guitarhero_ui/YELLOW.png", "guitarhero_ui/BLUE.png", "guitarhero_ui/ORANGE.png"}) {
				PreloadCachedTouchArtTexture(draw, path);
			}
		} else if (IsFFType0GameForOpacity()) {
			PreloadCachedTouchArtTexture(draw, "ff_ui/COMBO_LR.png");
		} else if (IsGodOfWarGame()) {
			static const char *gowArt[] = {
				"gow2_ui/BLOCK.png", "gow2_ui/CYCLONE.png", "gow2_ui/EVADE.png",
				"gow2_ui/GRAB.png", "gow2_ui/HEAVY.png", "gow2_ui/HYPERION.png",
				"gow2_ui/JUMP.png", "gow2_ui/LIGHT.png", "gow2_ui/TARTARUS.png",
				"gow2_ui/THERA.png",
			};
			for (const char *path : gowArt) {
				PreloadCachedTouchArtTexture(draw, path);
			}
		}
	}

	void DrawItems(UIContext &dc, const Rects &r) {
		// Map the full screen into the preview panel (below its
		// label), uniformly: positions AND sizes are the in-game
		// ones times s = panelArea/fullScreen (preview ~0.53), so
		// buttons keep their real relative size/place, never the
		// old ~1/3 shrink. No anisotropic stretch (would distort).
		const float labelH = r.preview.h * 0.11f;
		const Bounds area(r.preview.x + 6.0f, r.preview.y + labelH, r.preview.w - 12.0f, r.preview.h - labelH - 8.0f);
		const float s = std::min(area.w / std::max(1.0f, fullW_), area.h / std::max(1.0f, fullH_));
		const float originX = area.centerX() - fullW_ * s * 0.5f;
		const float originY = area.centerY() - fullH_ * s * 0.5f;

		for (size_t i = 0; i < items_.size(); i++) {
			OpacityItem &item = items_[i];
			const float cx = originX + item.cx * fullW_ * s;
			const float cy = originY + item.cy * fullH_ * s;
			float w = item.w * s;
			float h = item.h * s;
			if (item.racing) {
				w = item.w * item.sizeScale * s;
				h = item.h * item.sizeScale * s;
				// Racing buttons draw from their bounds.
			} else if (item.uiSwitch) {
				if (const AtlasImage *image = dc.Draw()->GetAtlas()->getImage(ImageID("I_ROUND"))) {
					w = image->w * item.baseScale * s;
					h = image->h * item.baseScale * s;
				}
			} else if (item.view) {
				if (auto *button = dynamic_cast<MultiTouchButton *>(item.view)) {
					button->SetPreviewScale(item.baseScale * s);
				} else if (auto *stick = dynamic_cast<PSPStick *>(item.view)) {
					stick->SetPreviewScale(item.baseScale * s);
				}
				item.view->GetContentDimensions(dc, w, h);
				if (w <= 0.0f) {
					w = item.w * s;
				}
				if (h <= 0.0f) {
					h = item.h * s;
				}
			}
			item.bounds = Bounds(cx - w * 0.5f, cy - h * 0.5f, w, h);
			if (item.uiSwitch) {
				const float alpha = OpacityLayout2EffectiveAlpha(item.key.c_str(),
					std::max(g_Config.iTouchButtonOpacity / 100.0f, 0.1f), 0.1f, true);
				if (!uiArt_.Draw(dc, "dual_ui/BUTTON_UI.png", cx, cy, w, h, colorAlpha(0xFFFFFFFF, alpha))) {
					DrawDisc(dc, cx, cy, std::min(w, h) * 0.5f, colorAlpha(0xFF1A1618, alpha));  // #18161A in ABGR
					DrawTextCenter(dc, "UI", cx, cy, FitTextScale(dc, "UI", 0.9f, w * 0.8f, h * 0.5f), colorAlpha(0xFFFFFFFF, alpha));
				}
			} else if (item.view) {
				item.view->SetBounds(item.bounds);
				item.view->Draw(dc);
			}
		}

		// Selected highlight + name tag (owner preview), tag fitted
		// and clamped inside the preview panel.
		if (!items_.empty()) {
			const OpacityItem &item = items_[selected_];
			const Bounds b = item.bounds.Expand(6.0f, 6.0f);
			dc.Draw()->DrawRoundRect(b, 10.0f, COL_ACCENT, RoundRectStyle::OutlineMedium);
			const float k = std::min(1.1f, std::max(0.7f, bounds_.h / 480.0f));
			const float tagScale = FitTextScale(dc, item.label, 0.85f * k, r.preview.w * 0.4f, 20.0f * k);
			float tw = 0.0f, th = 0.0f;
			dc.MeasureText(dc.GetTheme().uiFont, 1.0f, 1.0f, item.label, &tw, &th);
			const float tagW = tw * tagScale + 22.0f * k;
			const float tagH = std::max(22.0f * k, th * tagScale + 8.0f * k);
			float tagX = std::min(std::max(b.centerX() - tagW * 0.5f, r.preview.x + 6.0f), r.preview.x2() - 6.0f - tagW);
			float tagY = b.y - tagH - 6.0f;
			if (tagY < r.preview.y + labelH) {
				tagY = std::min(b.y2() + 6.0f, r.preview.y2() - 6.0f - tagH);
			}
			const Bounds tag(tagX, tagY, tagW, tagH);
			dc.Draw()->DrawRoundRect(tag, tagH * 0.4f, COL_TAG, RoundRectStyle::Filled);
			dc.Draw()->DrawRoundRect(tag, tagH * 0.4f, COL_ACCENT, RoundRectStyle::OutlineThin);
			DrawTextCenter(dc, item.label, tag.centerX(), tag.centerY(), tagScale, COL_TEXT);
		}
	}

	std::vector<OpacityItem> items_;
	float fullW_;
	float fullH_;
	std::function<void()> onBack_;
	int selected_ = 0;
	int percent_ = 45;
	bool sliderDragging_ = false;
	GamepadArtTexture uiArt_;
};

}  // namespace

void OpacityLayout2Screen::CreateViews() {
	using namespace UI;
	const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
	const DeviceOrientation orientation = GetDeviceOrientation();
	InitLayoutSwitchPos(bounds.w, bounds.h);

	std::vector<OpacityItem> items;
	if (IsMCLARemixGame()) {
		AddRacingItems(items, MCLALayoutGroup::Race, &GetMCLAButtonDefs, &MCLADefaultCenter,
			&MCLAGetOverride, &CreateMCLAButton, bounds.w, bounds.h);
	} else if (IsJuiced2Game()) {
		AddRacingItems(items, JU2LayoutGroup::Race, &GetJU2ButtonDefs, &JU2DefaultCenter,
			&JU2GetOverride, &CreateJU2Button, bounds.w, bounds.h);
	} else if (IsJuicedEliminatorGame()) {
		AddRacingItems(items, JELayoutGroup::Race, &GetJEButtonDefs, &JEDefaultCenter,
			&JEGetOverride, &CreateJEButton, bounds.w, bounds.h);
	} else if (IsSegaRallyGame()) {
		AddRacingItems(items, SRLayoutGroup::Race, &GetSRButtonDefs, &SRDefaultCenter,
			&SRGetOverride, &CreateSRButton, bounds.w, bounds.h);
	} else if (IsGranTurismoGame()) {
		AddRacingItems(items, GTLayoutGroup::Race, &GetGTButtonDefs, &GTDefaultCenter,
			&GTGetOverride, &CreateGTButton, bounds.w, bounds.h);
	} else {
		// GoW / FF Type-0: seed the Layout 2 profile defaults the
		// same way the game and the layout editor do.
		g_Config.iLayout2SpecialStore = IsTheWarriorsGame() ? 1
			: IsTekken6Game() ? 2
			: IsGuitarHeroGame() ? 3
			: IsGodOfWarGame() ? 4
			: IsFFType0GameForOpacity() ? 5
			: 0;
		TouchControlConfig &touch2 = g_Config.GetTouchControlsConfig2(orientation);
		InitPadLayout(&touch2, orientation, bounds.w, bounds.h);
		AddStockLayout2Items(items, IsGodOfWarGame(), IsTheWarriorsGame(), IsTekken6Game(), IsGuitarHeroGame(), touch2, bounds.w, bounds.h);
	}
	AddUISwitchItem(items, bounds.w, bounds.h);

	root_ = new OpacityLayout2View(std::move(items), bounds.w, bounds.h,
		[this]() {
			UI::EventParams e{};
			OnBack(e);
		},
		new LayoutParams(FILL_PARENT, FILL_PARENT));
}

void OpacityLayout2Screen::resized() {
	UIBaseDialogScreen::resized();
	RecreateViews();
}

void OpacityLayout2Screen::onFinish(DialogResult reason) {
	SaveOpacityStore();
	UIBaseDialogScreen::onFinish(reason);
}

ViewLayoutMode OpacityLayout2Screen::LayoutMode() const {
	return TouchControlsLayoutMode();
}
