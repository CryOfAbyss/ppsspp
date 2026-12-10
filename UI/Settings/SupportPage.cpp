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

#include "Common/System/System.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "UI/SettingsPage.h"
#include "UI/Settings/MainSettingsPages.h"

// PPSSPP Classic fork: the "Support Kami" page. It holds no settings
// at all - one line of text and a single link row that opens the
// team's Sociabuzz page in the browser, through the same
// System_LaunchUrl path the stock screens use for external links
// (the Download game guide, www.ppsspp.org). No webview, no amounts.

void BuildSupportSettings(SettingsPage *page) {
	using namespace UI;

	page->Header();

	// PPSSPP Classic fork: what this page is for, in one line.
	page->Description(SettingText::Raw("Dukung pengembangan PPSSPP Classic lewat Sociabuzz."));

	// PPSSPP Classic fork: the one link. Opens externally.
	page->Choice(SettingText::Raw("Sociabuzz (cryofabyss_team)")).OnClick([](UI::EventParams &e) {
		System_LaunchUrl(LaunchUrlType::BROWSER_URL, "https://sociabuzz.com/cryofabyss_team");
	}).SearchLabel("Sociabuzz (cryofabyss_team)");
}
