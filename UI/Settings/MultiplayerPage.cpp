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

#include <string>

#include "Common/Data/Text/I18n.h"
#include "Common/StringUtils.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Common/UI/PopupScreens.h"
#include "Common/UI/ScreenManager.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Core/Config.h"
#include "UI/SettingsPage.h"
#include "UI/Settings/MainSettingsPages.h"

// PPSSPP Classic fork: simplified multiplayer setup page
// ("Multiplayer Setup"). Its labels go through the [Networking] i18n
// category like everything else. It gathers the real networking keys
// from the stock Networking page into a few taps; the Networking page
// itself is untouched and keeps every advanced option.
// Nothing here persists a key of its own - the Mode choice below is
// derived from, and writes back to, the existing config keys.

// PPSSPP Classic fork: Mode values. 0 = Off, 1 = Host, 2 = Join a Host.
// The names are translated when the page is built (see
// BuildMultiplayerSettings), so this storage is refreshed on every
// build, like s_multiplayerMode below.
static std::string multiplayerModeNameStorage[3];
static const char *multiplayerModeNames[3] = { "", "", "" };

// PPSSPP Classic fork: derive the displayed mode from the real keys:
// networking off -> Nonaktif; on + built-in ad hoc server on -> Jadi Host;
// on + server off -> Gabung ke Host.
static int MultiplayerModeFromConfig() {
	if (!g_Config.bEnableWlan) {
		return 0;
	}
	return g_Config.bEnableAdhocServer ? 1 : 2;
}

// PPSSPP Classic fork: apply a chosen mode to the real keys, immediately.
static void ApplyMultiplayerMode(int mode) {
	switch (mode) {
	case 1:  // Jadi Host: networking on, built-in server on, serve locally.
		g_Config.bEnableWlan = true;
		g_Config.bEnableAdhocServer = true;
		g_Config.sProAdhocServer = "127.0.0.1";
		System_RequestLocalNetworkPermission();
		break;
	case 2:  // Gabung ke Host: networking on, server off, address untouched.
		g_Config.bEnableWlan = true;
		g_Config.bEnableAdhocServer = false;
		System_RequestLocalNetworkPermission();
		break;
	default:  // Nonaktif.
		g_Config.bEnableWlan = false;
		break;
	}
}

// PPSSPP Classic fork: scratch storage for the Mode PopupMultiChoice, which
// needs an int *. It is re-derived from the config every time the page's
// views are created, and picking a mode writes straight back to the real
// keys via ApplyMultiplayerMode - it is never saved anywhere itself.
static int s_multiplayerMode = 0;

void BuildMultiplayerSettings(SettingsPage *page) {
	using namespace UI;
	SettingsPageHost *host = page->Host();

	page->Header();

	// PPSSPP Classic fork: the mode names, in the current UI language.
	multiplayerModeNameStorage[0] = T(I18NCat::NETWORKING, "Multiplayer Off", "Off");
	multiplayerModeNameStorage[1] = T(I18NCat::NETWORKING, "Multiplayer Host", "Host");
	multiplayerModeNameStorage[2] = T(I18NCat::NETWORKING, "Multiplayer Join", "Join a Host");
	for (int i = 0; i < 3; i++) {
		multiplayerModeNames[i] = multiplayerModeNameStorage[i].c_str();
	}
	const std::string modeLabel(T(I18NCat::NETWORKING, "Mode", "Mode"));

	// PPSSPP Classic fork: the derived Mode choice described above.
	page->Custom(SettingText("Mode"), [host, modeLabel](UI::ViewGroup *parent) -> UI::View * {
		s_multiplayerMode = MultiplayerModeFromConfig();
		PopupMultiChoice *mode = parent->Add(new PopupMultiChoice(&s_multiplayerMode, modeLabel, multiplayerModeNames, 0, 3, I18NCat::NONE, host->PageScreenManager()));
		mode->SetChoicesUntranslated(0, 2);
		mode->OnChoice.Add([host](UI::EventParams &e) {
			ApplyMultiplayerMode(s_multiplayerMode);
			// Rebuild so the Alamat Server row shows the address the
			// mode just set (127.0.0.1 for hosts).
			host->RecreatePageViews();
		});
		return mode;
	}).SearchLabel(modeLabel);

	// PPSSPP Classic fork: nickname, mirroring AddNicknameChoice on the
	// Networking page (same key, same infrastructure-username copy and
	// warning icon), under the "Player Name" title.
	const std::string playerNameLabel(T(I18NCat::NETWORKING, "Player Name", "Player Name"));
	page->Custom(SettingText("Player Name"), [host, playerNameLabel](UI::ViewGroup *parent) -> UI::View * {
		PopupTextInputChoice *nickname = parent->Add(new PopupTextInputChoice(host->PageRequesterToken(), &g_Config.sNickName, playerNameLabel, "", 32, host->PageScreenManager()));
		if (g_Config.sNickName == "PPSSPP") {
			nickname->SetIconRight(ImageID("I_WARNING"));
		}
		nickname->OnChange.Add([host](UI::EventParams &e) {
			// Copy to infrastructure name if valid and not already set.
			if (g_Config.sInfrastructureUsername.empty()) {
				if (g_Config.sNickName == SanitizeString(g_Config.sNickName, StringRestriction::AlphaNumDashUnderscore, 3, 16)) {
					g_Config.sInfrastructureUsername = g_Config.sNickName;
				}
			}
			// Updates the warning icon.
			host->RecreatePageViews();
		});
		return nickname;
	}).SearchLabel(playerNameLabel);

	// PPSSPP Classic fork: the ad hoc server address as a plain text edit.
	// This writes the same g_Config.sProAdhocServer key that the Networking
	// page's server screen edits - a host's WiFi IP goes here when joining.
	const std::string serverAddressLabel(T(I18NCat::NETWORKING, "Server Address", "Server Address"));
	page->Custom(SettingText("Server Address"), [host, serverAddressLabel](UI::ViewGroup *parent) -> UI::View * {
		return parent->Add(new PopupTextInputChoice(host->PageRequesterToken(), &g_Config.sProAdhocServer, serverAddressLabel, "", 64, host->PageScreenManager()));
	}).SearchLabel(serverAddressLabel);

	// PPSSPP Classic fork: port offset, edited exactly like on the
	// Networking page (the label, range and step come from the shared
	// config registration for g_Config.iPortOffset).
	page->Setting(&g_Config.iPortOffset);

	// PPSSPP Classic fork: short how-to, in a popup. Title, body and
	// the close button all come from [Networking]; the body's
	// translation is stored with \n escapes in the lang files, like
	// the stock multi-line strings.
	page->Choice(SettingText("Tutorial / How to Play Multiplayer")).OnClick([host](UI::EventParams &e) {
		host->PageScreenManager()->push(new MessagePopupScreen(
			T(I18NCat::NETWORKING, "How to Play Multiplayer", "How to Play Multiplayer"),
			T(I18NCat::NETWORKING, "Multiplayer Tutorial Text",
				"Welcome to multiplayer mode. Follow this guide to keep your connection running smoothly.\n\nPREPARATION\nBoth players must use the exact same game, region, and version.\nUse a stable WiFi connection. For the best results, both players should be on the same network.\n\nHOSTING A ROOM (HOST) - SAME WIFI\n1. Set Mode to Host.\n2. Start the game and choose Multiplayer/Ad-Hoc mode.\n3. Create a room and wait for other players to join.\n\nJOINING (GUEST PLAYER) - SAME WIFI\n1. Set Mode to Join a Host.\n2. Fill in Server Address with the host's WiFi IP address.\n3. Start the same game, then join the host's room.\n\nPLAYING OVER THE INTERNET\n1. The host enables UPnP on the Networking page, or both players use the same community server address.\n2. Players sharing one internet connection must use different Port Offsets (for example: 0, 100, 200).\n\nHAVING TROUBLE?\nMake sure Mode and Server Address are correct on both devices.\nRestart the game after changing network settings.\nDisable cheats - active cheats can break game synchronization."),
			T(I18NCat::NETWORKING, "Close", "Close"), ""));
	});

	// PPSSPP Classic fork: reminder that networking latches at game boot.
	page->Description(SettingText("Network settings take effect when the game is restarted."));
}
