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

// PPSSPP Classic fork: simplified multiplayer setup page ("Konfigurasi
// Multiplayer", Indonesian labels on purpose). It gathers the real
// networking keys from the stock Networking page into a few taps; the
// Networking page itself is untouched and keeps every advanced option.
// Nothing here persists a key of its own - the Mode choice below is
// derived from, and writes back to, the existing config keys.

// PPSSPP Classic fork: Mode values. 0 = Nonaktif, 1 = Jadi Host,
// 2 = Gabung ke Host.
static const char *multiplayerModeNames[] = { "Nonaktif", "Jadi Host", "Gabung ke Host" };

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

	// PPSSPP Classic fork: the derived Mode choice described above.
	page->Custom(SettingText::Raw("Mode"), [host](UI::ViewGroup *parent) -> UI::View * {
		s_multiplayerMode = MultiplayerModeFromConfig();
		PopupMultiChoice *mode = parent->Add(new PopupMultiChoice(&s_multiplayerMode, "Mode", multiplayerModeNames, 0, 3, I18NCat::NONE, host->PageScreenManager()));
		mode->SetChoicesUntranslated(0, 2);
		mode->OnChoice.Add([host](UI::EventParams &e) {
			ApplyMultiplayerMode(s_multiplayerMode);
			// Rebuild so the Alamat Server row shows the address the
			// mode just set (127.0.0.1 for hosts).
			host->RecreatePageViews();
		});
		return mode;
	}).SearchLabel("Mode");

	// PPSSPP Classic fork: nickname, mirroring AddNicknameChoice on the
	// Networking page (same key, same infrastructure-username copy and
	// warning icon), but with the Indonesian title "Nama Pemain".
	page->Custom(SettingText::Raw("Nama Pemain"), [host](UI::ViewGroup *parent) -> UI::View * {
		PopupTextInputChoice *nickname = parent->Add(new PopupTextInputChoice(host->PageRequesterToken(), &g_Config.sNickName, "Nama Pemain", "", 32, host->PageScreenManager()));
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
	}).SearchLabel("Nama Pemain");

	// PPSSPP Classic fork: the ad hoc server address as a plain text edit.
	// This writes the same g_Config.sProAdhocServer key that the Networking
	// page's server screen edits - a host's WiFi IP goes here when joining.
	page->Custom(SettingText::Raw("Alamat Server"), [host](UI::ViewGroup *parent) -> UI::View * {
		return parent->Add(new PopupTextInputChoice(host->PageRequesterToken(), &g_Config.sProAdhocServer, "Alamat Server", "", 64, host->PageScreenManager()));
	}).SearchLabel("Alamat Server");

	// PPSSPP Classic fork: port offset, edited exactly like on the
	// Networking page (the label, range and step come from the shared
	// config registration for g_Config.iPortOffset).
	page->Setting(&g_Config.iPortOffset);

	// PPSSPP Classic fork: short how-to, in a popup.
	page->Choice(SettingText::Raw("Tutorial / Cara Multiplayer")).OnClick([host](UI::EventParams &e) {
		host->PageScreenManager()->push(new MessagePopupScreen(
			"Cara Multiplayer",
			"Selamat datang di mode multiplayer. Ikuti panduan ini agar koneksi berjalan lancar.\n\nPERSIAPAN\nKedua pemain wajib menggunakan game, region, dan versi yang sama persis.\nGunakan koneksi WiFi yang stabil. Untuk hasil terbaik, kedua pemain berada di jaringan yang sama.\n\nMEMBUAT RUANGAN (HOST) - SATU WIFI\n1. Atur Mode ke Jadi Host.\n2. Jalankan game, pilih mode Multiplayer/Ad-Hoc.\n3. Buat ruangan dan tunggu pemain lain bergabung.\n\nBERGABUNG (PEMAIN TAMU) - SATU WIFI\n1. Atur Mode ke Gabung ke Host.\n2. Isi Alamat Server dengan alamat IP WiFi milik host.\n3. Jalankan game yang sama, lalu bergabung ke ruangan host.\n\nBERMAIN JARAK JAUH (INTERNET)\n1. Host mengaktifkan UPnP pada halaman Koneksi, atau kedua pemain menggunakan alamat server komunitas yang sama.\n2. Pemain yang berbagi satu koneksi internet wajib memakai Port Offset berbeda (contoh: 0, 100, 200).\n\nMENGALAMI MASALAH?\nPastikan Mode dan Alamat Server sudah benar di kedua perangkat.\nMulai ulang game setelah mengubah pengaturan jaringan.\nNonaktifkan cheat - cheat yang aktif dapat memutus sinkronisasi permainan.",
			"Tutup", ""));
	});

	// PPSSPP Classic fork: reminder that networking latches at game boot.
	page->Description(SettingText::Raw("Pengaturan jaringan berlaku saat game dimulai ulang."));
}
