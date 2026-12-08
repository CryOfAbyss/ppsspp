// Copyright (c) 2026- PPSSPP Classic fork (CryOfAbyssTEAM).

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// See XmbHome.h for the overview. Implementation notes:
// * The shell, category bar and lists are drawn by hand (Draw) because
//   no stock widget expresses the XMB composition; input is custom hit
//   testing in Touch + HandleKey (fed from MainScreen::key).
// * Game listing mirrors UI/GameBrowser.cpp (same filters, same folder
//   game detection) and game rows read GameInfoCache, so names, IDs and
//   ICON0 covers are the same data the stock UI shows.
// * The Pengaturan drill-down hosts the stock settings pages in place:
//   SettingsPage data built by the stock builders in
//   UI/Settings/MainSettingsPages.h, views by CreateSettingViews, so the
//   rows and their editors ARE the stock ones. Link rows open their
//   target page as a deeper drill level.

#include "ppsspp_config.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "Common/Common.h"
#include "Common/Data/Text/I18n.h"
#include "Common/File/FileUtil.h"
#include "Common/GPU/thin3d.h"
#include "Common/Render/DrawBuffer.h"
#include "Common/StringUtils.h"
#include "Common/System/OSD.h"
#include "Common/System/System.h"
#include "Common/TimeUtil.h"
#include "Common/UI/Context.h"
#include "Common/UI/Root.h"
#include "Common/UI/ScrollView.h"
#include "Common/UI/ScreenManager.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Core/Config.h"
#include "Core/Reporting.h"
#include "Core/System.h"
#include "Core/Util/RecentFiles.h"
#include "UI/GameInfoCache.h"
#include "UI/GameSettingsScreen.h"
#include "UI/XmbHome.h"

namespace {

constexpr float kAnimSeconds = 0.28f;
constexpr float kRowH = 92.0f;
constexpr float kCoverW = 120.0f;
constexpr float kCoverH = 67.0f;
constexpr float kTextRowH = 56.0f;  // Pengaturan pages list pitch (single-line text rows).
constexpr uint32_t kAccentColor = 0xFFE3B48F;  // Spec accent #8FB4E3 (ABGR storage), selected category icons.

float EaseOutCubic(float t) {
	t = std::clamp(t, 0.0f, 1.0f);
	float u = 1.0f - t;
	return 1.0f - u * u * u;
}

// A tween from `from` to `to`, eased, kAnimSeconds long, starting at
// `start` (time_now_d seconds). start <= 0 means "already done".
float TweenValue(float from, float to, double start, double now) {
	if (start <= 0.0) {
		return to;
	}
	float t = (float)((now - start) / kAnimSeconds);
	if (t >= 1.0f) {
		return to;
	}
	return from + (to - from) * EaseOutCubic(t);
}

uint32_t ScaleAlpha(uint32_t color, float mul) {
	uint32_t a = (color >> 24) & 0xFF;
	a = (uint32_t)std::clamp(a * mul, 0.0f, 255.0f);
	return (color & 0x00FFFFFF) | (a << 24);
}

uint32_t BlendColor(uint32_t a, uint32_t b, float t) {
	t = std::clamp(t, 0.0f, 1.0f);
	auto ch = [t](uint32_t x, uint32_t y) -> uint32_t {
		// Signed math: in uint32_t, (y - x) underflows whenever a
		// channel decreases - which is every dimming blend - and the
		// wrapped value produced garbage hues on device (saturated
		// blue game names, teal icons) instead of the spec palette
		// blends. The palette constants were always correct.
		float v = (float)x + ((float)y - (float)x) * t;
		return (uint32_t)std::clamp(v, 0.0f, 255.0f);
	};
	return (ch((a >> 24) & 0xFF, (b >> 24) & 0xFF) << 24) |
		(ch((a >> 16) & 0xFF, (b >> 16) & 0xFF) << 16) |
		(ch((a >> 8) & 0xFF, (b >> 8) & 0xFF) << 8) |
		ch(a & 0xFF, b & 0xFF);
}

// A thick line segment, emitted as a quad sampling the center of the
// atlas' solid white image (DrawBuffer::Circle's UVs span the whole
// atlas, so it can't be reused for plain shapes).
void DrawThickLine(UIContext &dc, float x1, float y1, float x2, float y2, float halfThick, uint32_t color) {
	float dx = x2 - x1, dy = y2 - y1;
	float len = std::sqrt(dx * dx + dy * dy);
	if (len < 0.5f) {
		return;
	}
	const AtlasImage *white = dc.Draw()->GetAtlas()->getImage(ImageID("I_SOLIDWHITE"));
	if (!white) {
		return;
	}
	float um = (white->u1 + white->u2) * 0.5f;
	float vm = (white->v1 + white->v2) * 0.5f;
	float nx = -dy / len * halfThick, ny = dx / len * halfThick;
	auto *draw = dc.Draw();
	draw->V(x1 + nx, y1 + ny, 0.0f, color, um, vm);
	draw->V(x1 - nx, y1 - ny, 0.0f, color, um, vm);
	draw->V(x2 - nx, y2 - ny, 0.0f, color, um, vm);
	draw->V(x1 + nx, y1 + ny, 0.0f, color, um, vm);
	draw->V(x2 - nx, y2 - ny, 0.0f, color, um, vm);
	draw->V(x2 + nx, y2 + ny, 0.0f, color, um, vm);
}

// The fork's UI is Indonesian-first; the header date uses Indonesian
// day/month names like the approved illustration.
const char *const kDayNames[] = {"Minggu", "Senin", "Selasa", "Rabu", "Kamis", "Jumat", "Sabtu"};
const char *const kMonthNames[] = {"Jan", "Feb", "Mar", "Apr", "Mei", "Jun", "Jul", "Agu", "Sep", "Okt", "Nov", "Des"};

// Mirrors GameBrowser's RemoveDescribedDiscImages: a .bin/.img that a
// .cue/.ccd in the same listing describes is not shown separately.
void RemoveDescribedDiscImages(std::vector<File::FileInfo> *fileInfo) {
	auto lower = [](std::string s) {
		for (char &c : s) {
			c = (char)tolower((unsigned char)c);
		}
		return s;
	};
	std::vector<std::string> describedNames;
	for (const auto &fi : *fileInfo) {
		std::string ext = fi.fullName.GetFileExtension();
		if (lower(ext) == ".cue" || lower(ext) == ".ccd") {
			std::string base = fi.fullName.GetFilename();
			base = base.substr(0, base.size() - ext.size());
			describedNames.push_back(lower(base + ".bin"));
			describedNames.push_back(lower(base + ".img"));
		}
	}
	if (describedNames.empty()) {
		return;
	}
	fileInfo->erase(std::remove_if(fileInfo->begin(), fileInfo->end(), [&](const File::FileInfo &fi) {
		return !fi.isDirectory && std::find(describedNames.begin(), describedNames.end(), lower(fi.name)) != describedNames.end();
	}), fileInfo->end());
}

}  // namespace

XmbView::XmbView(XmbHomeState *state, XmbHomeCallbacks callbacks, ScreenManager *screenManager, int requesterToken, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), state_(state), callbacks_(std::move(callbacks)), screenManager_(screenManager), requesterToken_(requesterToken) {
	// The XMB's settings pages, in the spec's order. Titles and editor
	// categories mirror GameSettingsScreen's page table, so titles come
	// out in the user's language ("Graphic Setup" -> "Setelan Grafis"
	// in id_ID) and items keep their stock translations.
	pageDefs_ = {
		{ "Graphics", I18NCat::GRAPHICS, [](SettingsPage *p) { BuildGraphicsSettings(p); } },
		{ "Graphic Setup", I18NCat::GRAPHICS, [](SettingsPage *p) { BuildGraphicSetupSettings(p); } },
		{ "Audio", I18NCat::AUDIO, [](SettingsPage *p) { BuildAudioSettings(p); } },
		{ "Controls", I18NCat::CONTROLS, [](SettingsPage *p) { BuildControlsSettings(p); } },
		{ "System", I18NCat::SYSTEM, [this](SettingsPage *p) { BuildSystemSettings(p, &systemState_); } },
		{ "Networking", I18NCat::NETWORKING, [](SettingsPage *p) { BuildNetworkingSettings(p); } },
		{ "Konfigurasi Multiplayer", I18NCat::NETWORKING, [](SettingsPage *p) { BuildMultiplayerSettings(p); } },
	};

	gamesPath_.SetUserAgent(StringFromFormat("PPSSPP/%s", PPSSPP_GIT_VERSION));
	gamesPath_.SetPath(Path(g_Config.currentDirectory));

	// The settings items column. Positioned by Layout() from the drill
	// animation; hidden until a settings page is entered.
	settingsScroll_ = Add(new UI::ScrollView(ORIENT_VERTICAL, new UI::AnchorLayoutParams(0.0f, 0.0f, 0.0f, 0.0f)));
	settingsScroll_->SetVisibility(UI::V_GONE);
	settingsContents_ = new UI::LinearLayout(ORIENT_VERTICAL, new UI::LinearLayoutParams(UI::FILL_PARENT, UI::WRAP_CONTENT));
	settingsScroll_->Add(settingsContents_);

	catAnimFrom_ = (float)state_->category;
	if (state_->settingsPage >= 0 && state_->category == (int)XmbCategory::Settings) {
		// Recreated while drilled (rotation, returning from a popup):
		// rebuild the page in place, without animating.
		EnterSettingsPage(state_->settingsPage, true);
	}
}

XmbView::~XmbView() {
	// Mirror GameSettingsScreen's teardown: if settings pages were
	// hosted here, apply the reporting choice and persist the config.
	if (state_->settingsTouched) {
		if (systemStateRead_) {
			Reporting::Enable(systemState_.enableReports, "report.ppsspp.org");
			Reporting::UpdateConfig();
		}
		g_Config.Save("XmbView destructor");
		state_->settingsTouched = false;
	}
}

// ---------------------------------------------------------------------------
// Layout geometry. Fractions of the content bounds follow the user's own
// layout reference: the bar is centered in the upper zone (~20% height),
// the lists are anchored left (~6% from the edge), rows reach to ~68%.
// ---------------------------------------------------------------------------

float XmbView::BarCenterY() const {
	return std::max(bounds_.y + 96.0f, bounds_.y + bounds_.h * 0.20f);
}

float XmbView::ListTop() const {
	return bounds_.y + bounds_.h * 0.325f;
}

float XmbView::ListBottom() const {
	return bounds_.y2() - 46.0f;
}

float XmbView::ListX() const {
	return bounds_.x + std::max(10.0f, bounds_.w * 0.048f);
}

float XmbView::RowWidth() const {
	// The (i) badge sits beside the ID tag now, so the row only needs to
	// span the cover + name area; keep the reference's ~68% reach so
	// long names get room, capped by the screen edge.
	float target = bounds_.x + bounds_.w * 0.68f;
	float maxRight = bounds_.x2() - 14.0f;
	return std::min(target, maxRight) - ListX();
}

float XmbView::AnchorX() const {
	return bounds_.centerX();
}

float XmbView::IconSpacing() const {
	return std::clamp(bounds_.w * 0.106f, 92.0f, 170.0f);
}

float XmbView::DrillTop() const {
	// Everything drill-related (page title, items panel, receded
	// pages column) starts below the category bar: the bar's labels
	// end around BarCenterY + 80, and on shorter screens the
	// proportional ListTop() alone is not below them, which let the
	// items panel cover the labels and the page title poke into the
	// bar zone on device.
	return std::max(ListTop(), BarCenterY() + 88.0f);
}

float XmbView::ItemsX() const {
	return ListX() + (bounds_.w < 640.0f ? 150.0f : 216.0f);
}

float XmbView::ListTopFor(int category) const {
	if (category == (int)XmbCategory::Settings && IsDrilled()) {
		return DrillTop();
	}
	return ListTop();
}

float XmbView::RowPitch(int category) const {
	// Game rows need the tall cover pitch; the Pengaturan pages are
	// single-line text and looked loose and uneven at the same pitch.
	return category == (int)XmbCategory::Settings ? kTextRowH : kRowH;
}

Bounds XmbView::SettingsPanelBounds() const {
	float p = TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, time_now_d());
	float slide = (1.0f - p) * 140.0f;
	float rise = (1.0f - p) * 14.0f;
	Bounds b;
	b.x = ItemsX() + slide;
	b.y = DrillTop() + rise;
	b.w = std::max(0.0f, bounds_.x2() - 14.0f - b.x);
	b.h = std::max(0.0f, ListBottom() - b.y + 8.0f);
	return b;
}

// ---------------------------------------------------------------------------
// Row building
// ---------------------------------------------------------------------------

void XmbView::BuildRows(int category) {
	auto mm = GetI18NCategory(I18NCat::MAINMENU);
	auto &rows = rows_[category];
	rows.clear();

	switch ((XmbCategory)category) {
	case XmbCategory::Recent:
		BuildRecentRows();
		break;
	case XmbCategory::Games:
		if (!hasStorageAccess_) {
			Row info;
			info.kind = Row::Kind::Info;
			info.label = mm->T("PPSSPP can't load games or save right now");
			rows.push_back(info);
			Row allow;
			allow.kind = Row::Kind::Action;
			allow.id = ACT_ALLOW_STORAGE;
			allow.label = mm->T("Give PPSSPP permission to access storage");
			rows.push_back(allow);
		} else if (gamesDirty_) {
			Row loading;
			loading.kind = Row::Kind::Info;
			loading.label = "Memuat\xe2\x80\xa6";
			rows.push_back(loading);
		} else {
			BuildGameRowsFromListing();
		}
		break;
	case XmbCategory::Browse: {
		Row browse;
		browse.kind = Row::Kind::Action;
		browse.id = ACT_BROWSE_FOLDER;
		browse.label = "Telusuri folder\xe2\x80\xa6";
		rows.push_back(browse);
		Row home;
		home.kind = Row::Kind::Action;
		home.id = ACT_HOME_FOLDER;
		home.label = "Folder utama";
		rows.push_back(home);
		Row storage;
		storage.kind = Row::Kind::Action;
		storage.id = ACT_SWITCH_STORAGE;
		storage.label = "Ganti penyimpanan";
		storage.enabled = !System_GetPropertyStringVec(SYSPROP_ADDITIONAL_STORAGE_DIRS).empty();
		rows.push_back(storage);
		Row refresh;
		refresh.kind = Row::Kind::Action;
		refresh.id = ACT_REFRESH;
		refresh.label = "Segarkan";
		rows.push_back(refresh);
		break;
	}
	case XmbCategory::Settings: {
		// Search is the first row of the pages list (it used to be a
		// floating magnifier overlapping the category bar). It opens
		// the full settings screen, exactly like the magnifier did,
		// and is labelled like the stock search (MAINSETTINGS
		// "Search", the string SettingsPagesDialogScreen uses).
		Row search;
		search.kind = Row::Kind::Action;
		search.id = ACT_SEARCH_SETTINGS;
		search.label = GetI18NCategory(I18NCat::MAINSETTINGS)->T("Search");
		rows.push_back(search);
		for (size_t i = 0; i < pageDefs_.size(); i++) {
			Row page;
			page.kind = Row::Kind::Page;
			page.id = (int)i;
			page.label = GetI18NCategory(I18NCat::MAINSETTINGS)->T(pageDefs_[i].titleKey);
			rows.push_back(page);
		}
		break;
	}
	case XmbCategory::About: {
		Row version;
		version.kind = Row::Kind::Info;
		version.label = "Versi";
		version.value = PPSSPP_GIT_VERSION;
		rows.push_back(version);
		Row about;
		about.kind = Row::Kind::Action;
		about.id = ACT_ABOUT_SCREEN;
		about.label = mm->T("About PPSSPP");
		rows.push_back(about);
		Row credits;
		credits.kind = Row::Kind::Action;
		credits.id = ACT_ABOUT_SCREEN;
		credits.label = "Kredit";
		rows.push_back(credits);
		Row license;
		license.kind = Row::Kind::Action;
		license.id = ACT_ABOUT_SCREEN;
		license.label = "Lisensi";
		rows.push_back(license);
		Row site;
		site.kind = Row::Kind::Action;
		site.id = ACT_ORG_SITE;
		site.label = "www.ppsspp.org";
		rows.push_back(site);
		break;
	}
	}

	int sel = state_->rowSel[category];
	if (sel >= (int)rows.size()) {
		state_->rowSel[category] = std::max(0, (int)rows.size() - 1);
	}
}

void XmbView::BuildRecentRows() {
	auto &rows = rows_[(int)XmbCategory::Recent];
	for (const std::string &str : g_recentFiles.GetRecentFiles()) {
		Row row;
		row.kind = Row::Kind::Game;
		row.gamePath = Path(str);
		rows.push_back(row);
	}
	if (rows.empty()) {
		Row info;
		info.kind = Row::Kind::Info;
		info.label = "Belum ada game yang dimainkan.";
		rows.push_back(info);
	}
}

void XmbView::BuildGameRowsFromListing() {
	auto &rows = rows_[(int)XmbCategory::Games];

	if (storageTemporary_) {
		Row warn;
		warn.kind = Row::Kind::Info;
		warn.label = GetI18NCategory(I18NCat::MAINMENU)->T("SavesAreTemporary", "Saves are stored in temporary storage");
		rows.push_back(warn);
		Row ignore;
		ignore.kind = Row::Kind::Action;
		ignore.id = ACT_IGNORE_TEMP;
		ignore.label = GetI18NCategory(I18NCat::MAINMENU)->T("SavesAreTemporaryIgnore", "Ignore warning");
		rows.push_back(ignore);
	}

	// Same filters and folder-game detection as GameBrowser.
	std::vector<File::FileInfo> fileInfo;
	gamesPath_.GetListing(fileInfo, "iso:cso:chd:pbp:elf:prx:ppdmp:cue:ccd:mds:bin:img:");
	RemoveDescribedDiscImages(&fileInfo);

	Path basePath = gamesPath_.GetPath();
	bool probeDirs = !basePath.IsRoot() && !basePath.IsNetworkRoot();
	for (auto &fi : fileInfo) {
		bool isGame = !fi.isDirectory;
		bool isSaveData = false;
		if (fi.isDirectory && probeDirs) {
			Path dirPath = basePath / fi.name;
			if (File::Exists(dirPath / "EBOOT.PBP") || File::Exists(dirPath / "PSP_GAME/SYSDIR")) {
				isGame = true;
			} else if (File::Exists(dirPath / "PARAM.SFO")) {
				isSaveData = true;
			}
		}
		if (isGame || isSaveData) {
			Row row;
			row.kind = Row::Kind::Game;
			row.gamePath = fi.fullName;
			row.isDir = fi.isDirectory;
			rows.push_back(row);
		}
	}

	fileInfo.clear();
	gamesPath_.GetListing(fileInfo, "zip:rar:r00:r01:7z:pkg:");
	for (auto &fi : fileInfo) {
		if (!fi.isDirectory) {
			Row row;
			row.kind = Row::Kind::Game;
			row.gamePath = fi.fullName;
			rows.push_back(row);
		}
	}

	bool anyGames = false;
	for (const auto &row : rows) {
		if (row.kind == Row::Kind::Game) {
			anyGames = true;
			break;
		}
	}
	if (!anyGames) {
		Row info;
		info.kind = Row::Kind::Info;
		info.label = "Tidak ada game di folder ini.";
		rows.push_back(info);
	}

	// The two fork rows live at the end of the Game list.
	Row download;
	download.kind = Row::Kind::Action;
	download.id = ACT_DOWNLOAD_GAME;
	download.label = GetI18NCategory(I18NCat::MAINMENU)->T("Download game");
	rows.push_back(download);
	Row request;
	request.kind = Row::Kind::Action;
	request.id = ACT_REQUEST_UI;
	request.label = "Request UI Istimewa";
	rows.push_back(request);
}

// ---------------------------------------------------------------------------
// Activation and category/selection changes
// ---------------------------------------------------------------------------

void XmbView::SetCategory(int category) {
	if (category == state_->category) {
		return;
	}
	double now = time_now_d();
	catAnimFrom_ = TweenValue(catAnimFrom_, (float)state_->category, catAnimStart_, now);
	catAnimStart_ = now;
	listAnimDir_ = category > state_->category ? 1 : -1;
	listAnimStart_ = now;
	if (IsDrilled()) {
		// The drill-down only exists inside Pengaturan.
		ClearSettingsViews();
		pageStack_.clear();
		state_->settingsPage = -1;
		drillAnimFrom_ = drillAnimTo_ = 0.0f;
		drillAnimStart_ = 0.0;
	}
	suppressFollow_[category] = false;
	state_->category = category;
	rowsDirty_ = true;
}

void XmbView::SetSelection(int category, int index) {
	int count = (int)rows_[category].size();
	if (count <= 0) {
		return;
	}
	state_->rowSel[category] = std::clamp(index, 0, count - 1);
}

void XmbView::ActivateRow(int category, int index, bool infoButton) {
	if (index < 0 || index >= (int)rows_[category].size()) {
		return;
	}
	const Row &row = rows_[category][index];
	if (!row.enabled) {
		return;
	}
	switch (row.kind) {
	case Row::Kind::Game:
		if (infoButton) {
			if (callbacks_.gameInfo) {
				callbacks_.gameInfo(row.gamePath);
			}
		} else {
			if (callbacks_.launchGame) {
				callbacks_.launchGame(row.gamePath);
			}
		}
		return;
	case Row::Kind::Page:
		EnterSettingsPage(row.id);
		return;
	case Row::Kind::Info:
		return;
	case Row::Kind::Action:
		break;
	}

	switch (row.id) {
	case ACT_SEARCH_SETTINGS:
		if (callbacks_.openSettingsScreen) {
			callbacks_.openSettingsScreen();
		}
		break;
	case ACT_DOWNLOAD_GAME:
		if (callbacks_.downloadGame) {
			callbacks_.downloadGame();
		}
		break;
	case ACT_REQUEST_UI:
		if (callbacks_.requestUI) {
			callbacks_.requestUI();
		}
		break;
	case ACT_BROWSE_FOLDER: {
		// Same folder picker flow as GameBrowser's Browse button.
		auto mm = GetI18NCategory(I18NCat::MAINMENU);
		System_BrowseForFolder(requesterToken_, mm->T("Choose folder"), gamesPath_.GetPath(), [this](std::string_view value, int) {
			Path newPath = Path(std::string(value));
			g_Config.currentDirectory = newPath;
			gamesPath_.SetPath(newPath);
			gamesDirty_ = true;
			listingWasReady_ = false;
			state_->rowSel[(int)XmbCategory::Games] = 0;
			scrollOffset_[(int)XmbCategory::Games] = 0.0f;
			SetCategory((int)XmbCategory::Games);
			rowsDirty_ = true;
		});
		break;
	}
	case ACT_HOME_FOLDER: {
		// GameBrowser's Home target: the memstick root.
		Path home = g_Config.memStickDirectory;
		g_Config.currentDirectory = home;
		gamesPath_.SetPath(home);
		gamesDirty_ = true;
		listingWasReady_ = false;
		state_->rowSel[(int)XmbCategory::Games] = 0;
		scrollOffset_[(int)XmbCategory::Games] = 0.0f;
		SetCategory((int)XmbCategory::Games);
		rowsDirty_ = true;
		break;
	}
	case ACT_SWITCH_STORAGE: {
		std::vector<std::string> dirs = System_GetPropertyStringVec(SYSPROP_ADDITIONAL_STORAGE_DIRS);
		if (!dirs.empty()) {
			Path newPath = Path(dirs[0]);
			g_Config.currentDirectory = newPath;
			gamesPath_.SetPath(newPath);
			gamesDirty_ = true;
			listingWasReady_ = false;
			state_->rowSel[(int)XmbCategory::Games] = 0;
			scrollOffset_[(int)XmbCategory::Games] = 0.0f;
			SetCategory((int)XmbCategory::Games);
			rowsDirty_ = true;
		}
		break;
	}
	case ACT_REFRESH:
		gamesPath_.Refresh();
		gamesDirty_ = true;
		listingWasReady_ = false;
		rowsDirty_ = true;
		break;
	case ACT_ABOUT_SCREEN:
		if (callbacks_.openCredits) {
			callbacks_.openCredits();
		}
		break;
	case ACT_ORG_SITE:
		if (callbacks_.openOrgSite) {
			callbacks_.openOrgSite();
		}
		break;
	case ACT_ALLOW_STORAGE:
		if (callbacks_.allowStorage) {
			callbacks_.allowStorage();
		}
		break;
	case ACT_IGNORE_TEMP:
		if (callbacks_.ignoreTempWarning) {
			callbacks_.ignoreTempWarning();
		}
		break;
	}
}

void XmbView::RequestGameRefresh() {
	gamesPath_.Refresh();
	gamesDirty_ = true;
	listingWasReady_ = false;
	rowsDirty_ = true;
}

void XmbView::FocusGame(const Path &path) {
	for (int cat = 0; cat < 2; cat++) {
		for (size_t i = 0; i < rows_[cat].size(); i++) {
			if (rows_[cat][i].kind == Row::Kind::Game && rows_[cat][i].gamePath == path) {
				state_->category = cat;
				state_->rowSel[cat] = (int)i;
				suppressFollow_[cat] = false;
				catAnimFrom_ = (float)cat;
				catAnimStart_ = 0.0;
				return;
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Settings drill-down (Tahap 4)
// ---------------------------------------------------------------------------

void XmbView::EnterSettingsPage(int pageIndex, bool instant) {
	if (pageIndex < 0 || pageIndex >= (int)pageDefs_.size()) {
		return;
	}
	if (!systemStateRead_) {
		ReadSystemPageState(&systemState_);
		systemStateRead_ = true;
	}
	ClearSettingsViews();
	pageStack_.clear();
	BuiltSettingsPage built;
	built.build = pageDefs_[pageIndex].build;
	built.cat = pageDefs_[pageIndex].pageCat;
	built.title = GetI18NCategory(I18NCat::MAINSETTINGS)->T(pageDefs_[pageIndex].titleKey);
	pageStack_.push_back(std::move(built));
	state_->settingsPage = pageIndex;
	state_->settingsTouched = true;
	RebuildSettingsViews();
	settingsScroll_->SetVisibility(UI::V_VISIBLE);
	double now = time_now_d();
	drillAnimFrom_ = instant ? 1.0f : TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, now);
	drillAnimTo_ = 1.0f;
	drillAnimStart_ = instant ? 0.0 : now;
}

void XmbView::ExitSettingsPage() {
	if (pageStack_.size() > 1) {
		// Back out of a link sub-page: the page below survived, only its
		// views were replaced. Views die before the page they used.
		ClearSettingsViews();
		pageStack_.pop_back();
		RebuildSettingsViews();
		return;
	}
	ClearSettingsViews();
	pageStack_.clear();
	state_->settingsPage = -1;
	double now = time_now_d();
	drillAnimFrom_ = TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, now);
	drillAnimTo_ = 0.0f;
	drillAnimStart_ = now;
	g_Config.Save("XmbView ExitSettingsPage");
}

void XmbView::PushSettingsPage(std::function<void(SettingsPage *)> build, I18NCat cat, const std::string &title) {
	BuiltSettingsPage built;
	built.build = std::move(build);
	built.cat = cat;
	built.title = title;
	pageStack_.push_back(std::move(built));
	RebuildSettingsViews();
}

void XmbView::RebuildSettingsViews() {
	ClearSettingsViews();
	if (pageStack_.empty()) {
		return;
	}
	BuiltSettingsPage &top = pageStack_.back();
	top.page = std::make_unique<SettingsPage>(top.cat, this);
	top.build(top.page.get());

	std::vector<UI::View *> views;
	CreateSettingViews(*top.page, settingsContents_, screenManager_, &views);

	// Link rows are plain Choice views; CreateSettingViews cannot know
	// where they lead ("The screen showing the page handles the click"),
	// so wire their clicks here (parallel vectors: one view per
	// SettingItem, in order - hidden items still get a view).
	const std::deque<SettingItem> &items = top.page->Items();
	size_t vi = 0;
	for (size_t i = 0; i < items.size() && vi < views.size(); i++) {
		UI::View *view = views[vi++];
		const SettingItem &item = items[i];
		if (view && item.type == SettingType::Link) {
			auto *choice = dynamic_cast<UI::Choice *>(view);
			if (choice) {
				auto build = item.linkBuild;
				I18NCat cat = item.linkCat;
				I18NCat textCat = cat != I18NCat::NONE ? cat : top.cat;
				std::string title(item.text.Translate(textCat));
				choice->OnClick.Add([this, build, cat, title](UI::EventParams &) {
					PushSettingsPage(build, cat, title);
				});
			}
		}
	}
	settingsViewsBuilt_ = true;
	focusPending_ = true;
	panelMeasureDirty_ = true;
}

void XmbView::ClearSettingsViews() {
	if (settingsContents_) {
		// Destroy the views before any page they reference goes away.
		settingsContents_->Clear();
	}
	settingsViewsBuilt_ = false;
	panelMeasureDirty_ = true;
}

void XmbView::RecreatePageViews() {
	// A setting asked for its page to be rebuilt (mirrors
	// GameSettingsScreen::RecreatePageViews): rebuild the top page from
	// its builder so conditional items refresh.
	if (!pageStack_.empty()) {
		RebuildSettingsViews();
	}
}

void XmbView::RestartOrDo(std::function<void()> otherwise) {
	TriggerRestart("XMB settings", false, gamePath_);
	otherwise();
}

// ---------------------------------------------------------------------------
// Update: poll the folder listing, keep the selection scrolled into view,
// move focus into the settings column once it has real bounds.
// ---------------------------------------------------------------------------

void XmbView::Update() {
	UI::AnchorLayout::Update();

	// Deferred activations from Touch/HandleKey (see the header note).
	if (pendingCallback_) {
		auto cb = pendingCallback_;
		pendingCallback_ = nullptr;
		cb();
	}
	if (pendingActivation_) {
		pendingActivation_ = false;
		ActivateRow(pendingCategory_, pendingRow_, pendingInfo_);
	}

	if (gamesDirty_ && gamesPath_.IsListingReady()) {
		gamesDirty_ = false;
		listingWasReady_ = true;
		rowsDirty_ = true;
	}
	if (rowsDirty_) {
		for (int cat = 0; cat < XMB_CATEGORY_COUNT; cat++) {
			BuildRows(cat);
		}
		rowsDirty_ = false;
	}

	double now = time_now_d();
	float dt = lastUpdateTime_ > 0.0 ? (float)std::min(now - lastUpdateTime_, 0.1) : 0.016f;
	lastUpdateTime_ = now;

	int cat = state_->category;
	float pitch = RowPitch(cat);
	float listH = ListBottom() - ListTopFor(cat);
	float maxScroll = std::max(0.0f, (float)rows_[cat].size() * pitch - listH);
	float &offset = scrollOffset_[cat];
	bool fingerDown = pressRow_ >= 0 && pressCategory_ == cat;
	if (fingerDown) {
		// The finger owns the offset: Touch tracks it 1:1. This block
		// used to ease the offset toward the selection-derived target
		// every frame unconditionally, so a drag constantly fought a
		// pull back toward the selected row - the "heavy, hard"
		// scrolling the user reported.
		scrollVelocity_[cat] = 0.0f;
	} else if (scrollVelocity_[cat] != 0.0f) {
		// Fling, with the stock ScrollView's physics: keep the drag
		// velocity, decay it by 0.92 per frame (at 60 fps), stop
		// below its 0.1 dp/frame threshold, and die at the edges.
		float v = scrollVelocity_[cat];
		offset += v * dt;
		v *= std::pow(0.92f, dt * 60.0f);
		if (offset <= 0.0f || offset >= maxScroll) {
			offset = std::clamp(offset, 0.0f, maxScroll);
			v = 0.0f;
		}
		if (std::fabs(v) < 6.0f) {
			v = 0.0f;
		}
		scrollVelocity_[cat] = v;
	} else if (!suppressFollow_[cat]) {
		// Selection-follow easing, for gamepad/keyboard navigation.
		// After a touch scroll it stays off (suppressFollow_) until
		// keys move the selection again, so the list is never yanked
		// back toward the selected row once the fling settles.
		float target = 0.0f;
		int sel = state_->rowSel[cat];
		if (sel > 0) {
			target = std::clamp(sel * pitch - pitch, 0.0f, maxScroll);
		}
		float step = 1.0f - std::pow(0.0001f, dt);  // fast, smooth approach
		offset += (target - offset) * std::min(step, 1.0f);
		if (std::fabs(target - offset) < 0.5f) {
			offset = target;
		}
	} else {
		offset = std::clamp(offset, 0.0f, maxScroll);
	}

	if (focusPending_ && IsDrilled() && settingsScroll_->GetBounds().w > 0.0f) {
		focusPending_ = false;
		// Focus the first focusable item view so gamepad/keyboard users
		// land inside the column.
		std::function<bool(UI::ViewGroup *)> focusFirst = [&](UI::ViewGroup *group) -> bool {
			for (int i = 0; i < group->GetNumSubviews(); i++) {
				UI::View *v = group->GetViewByIndex(i);
				if (v->CanBeFocused() && v->GetVisibility() == UI::V_VISIBLE) {
					v->SetFocus(UI::FocusFlags::CAUSE_OTHER);
					UI::ScrollFocusedViewIntoView();
					return true;
				}
				if (auto *sub = dynamic_cast<UI::ViewGroup *>(v)) {
					if (focusFirst(sub)) {
						return true;
					}
				}
			}
			return false;
		};
		focusFirst(settingsContents_);
	}

	// Hide the settings column once the drill-out animation finished.
	if (!IsDrilled() && settingsScroll_->GetVisibility() == UI::V_VISIBLE) {
		float p = TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, now);
		if (p <= 0.001f) {
			settingsScroll_->SetVisibility(UI::V_GONE);
		}
	}
}

void XmbView::Layout() {
	// Position the settings column by hand: AnchorLayout would size it
	// from its measured size, but the column must track the drill
	// animation (slide in from the right with a slight rise). The
	// width-correct measure happens in Draw (see there).
	if (settingsScroll_) {
		settingsScroll_->SetBounds(SettingsPanelBounds());
		settingsScroll_->Layout();
	}
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void XmbView::Draw(UIContext &dc) {
	double now = time_now_d();
	DrawHeader(dc);
	DrawCategoryBar(dc, now);
	DrawList(dc, now);
	DrawExitDoor(dc);

	// Current folder path, small at bottom-left.
	const UI::Theme &theme = dc.GetTheme();
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Tiny), g_Config.currentDirectory.ToVisualString(),
		bounds_.x + 14.0f, bounds_.y2() - 10.0f, theme.infoStyle.fgColor, ALIGN_BOTTOMLEFT);

	// The settings items column (a real view subtree) draws on top.
	// First make sure it is measured at its real panel size: the root
	// measure pass measures the column at full-screen width (its
	// anchor params are full-bleed) and ScrollView::Layout lays the
	// content out at that measured width, which pushed the items -
	// and their right-aligned values - off the panel's right edge.
	if (settingsScroll_ && settingsScroll_->GetVisibility() == UI::V_VISIBLE) {
		Bounds b = SettingsPanelBounds();
		if (panelMeasureDirty_ || b.x != measuredPanelBounds_.x || b.y != measuredPanelBounds_.y ||
			b.w != measuredPanelBounds_.w || b.h != measuredPanelBounds_.h) {
			settingsScroll_->SetBounds(b);
			settingsScroll_->Measure(dc, UI::MeasureSpec(UI::EXACTLY, b.w), UI::MeasureSpec(UI::EXACTLY, b.h));
			settingsScroll_->Layout();
			measuredPanelBounds_ = b;
			panelMeasureDirty_ = false;
		}
	}
	UI::AnchorLayout::Draw(dc);
}

void XmbView::DrawHeader(UIContext &dc) {
	const UI::Theme &theme = dc.GetTheme();
	const AtlasImage *iconImg = dc.Draw()->GetAtlas()->getImage(ImageID("I_ICON"));
	const AtlasImage *logoImg = dc.Draw()->GetAtlas()->getImage(ImageID("I_LOGO"));
	if (iconImg && logoImg) {
		dc.Draw()->DrawImage(ImageID("I_ICON"), bounds_.x + 4.0f, bounds_.y + 6.0f, 1.0f);
		dc.Draw()->DrawImage(ImageID("I_LOGO"), bounds_.x + 4.0f + iconImg->w + 8.0f, bounds_.y + 10.0f, 1.0f);
		// The fork watermark sits under the wordmark, where stock draws
		// the version (the real version lives in Tentang).
		dc.Flush();
		const std::string watermark = "CryOfAbyssTEAM";
		const FontStyle *style = UI::GetTextStyle(dc, watermark.size() > 10 ? UI::TextSize::Tiny : UI::TextSize::Small);
		dc.DrawText(*style, watermark, bounds_.x + 4.0f + iconImg->w + 8.0f,
			bounds_.y + 10.0f + logoImg->h + 8.0f, theme.infoStyle.fgColor);
	}

	// Device clock + date, right-aligned, Indonesian names.
	std::time_t t = std::time(nullptr);
	std::tm tmv{};
#ifdef _WIN32
	localtime_s(&tmv, &t);
#else
	localtime_r(&t, &tmv);
#endif
	char timeBuf[8];
	std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
	std::string dateStr = StringFromFormat("%s, %d %s %d", kDayNames[tmv.tm_wday], tmv.tm_mday, kMonthNames[tmv.tm_mon], tmv.tm_year + 1900);
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Big), timeBuf, bounds_.x2() - 14.0f, bounds_.y + 12.0f,
		theme.itemStyle.fgColor, ALIGN_TOPRIGHT);
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), dateStr, bounds_.x2() - 14.0f, bounds_.y + 56.0f,
		theme.infoStyle.fgColor, ALIGN_TOPRIGHT);
}

void XmbView::DrawCategoryBar(UIContext &dc, double now) {
	const UI::Theme &theme = dc.GetTheme();
	auto mm = GetI18NCategory(I18NCat::MAINMENU);
	const std::string_view labels[XMB_CATEGORY_COUNT] = {
		mm->T("Recent"),
		mm->T("Games"),
		"Telusuri",
		GetI18NCategory(I18NCat::MAINSETTINGS)->T("Settings", "Pengaturan"),
		mm->T("About", "Tentang"),
	};
	float animCat = TweenValue(catAnimFrom_, (float)state_->category, catAnimStart_, now);
	float cy = BarCenterY();
	float spacing = IconSpacing();
	for (int i = 0; i < XMB_CATEGORY_COUNT; i++) {
		float cx = AnchorX() + (i - 2) * spacing;
		float dist = std::min(std::fabs((float)i - animCat), 1.0f);
		float scale = 1.34f - 0.42f * dist;
		uint32_t color = BlendColor(theme.itemStyle.fgColor, theme.infoStyle.fgColor, dist * 0.85f);
		// Icons sit in the spec accent when selected, dimming toward
		// muted with distance; labels keep the off-white -> muted ramp.
		uint32_t iconColor = BlendColor(kAccentColor, theme.infoStyle.fgColor, dist * 0.85f);
		DrawCategoryIcon(dc, i, cx, cy, scale, iconColor);
		const FontStyle *style = UI::GetTextStyle(dc, dist < 0.5f ? UI::TextSize::Normal : UI::TextSize::Small);
		float labelY = cy + 30.0f * scale + 14.0f;
		float glow = std::clamp(1.0f - dist, 0.0f, 1.0f);
		if (glow > 0.01f) {
			// Selected category label: the same tight white glyph
			// halo as the selected list rows (REQ 6).
			const uint32_t haloColor = ScaleAlpha(0xFFFFFFFF, 0.45f * glow);
			static const float offsets[4][2] = { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f } };
			for (const auto &offset : offsets) {
				dc.DrawText(*style, labels[i], cx + offset[0], labelY + offset[1], haloColor, ALIGN_TOP | ALIGN_HCENTER);
			}
		}
		dc.DrawText(*style, labels[i], cx, labelY, color, ALIGN_TOP | ALIGN_HCENTER);
	}
}

void XmbView::DrawList(UIContext &dc, double now) {
	int cat = state_->category;
	const std::vector<Row> &rows = rows_[cat];
	int sel = state_->rowSel[cat];
	bool drilled = IsDrilled() && cat == (int)XmbCategory::Settings;

	float drillP = TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, now);
	float colX = ListX();
	float brightMul = 1.0f;
	if (cat == (int)XmbCategory::Settings) {
		// The pages column recedes left and dims as the items emerge.
		// The recession is small: ListX is only ~5% of the width, so
		// the old 120 dp shift pushed the column off the left edge
		// and only word fragments stayed visible.
		colX += -34.0f * drillP;
		brightMul = 1.0f - 0.62f * drillP;
	}

	float tp = listAnimStart_ > 0.0 ? EaseOutCubic((float)((now - listAnimStart_) / kAnimSeconds)) : 1.0f;
	float slideX = (1.0f - tp) * 110.0f * (float)listAnimDir_;
	float alphaMul = (0.30f + 0.70f * tp) * brightMul;

	float y0 = ListTopFor(cat);
	float y1 = ListBottom();
	dc.PushScissor(Bounds(bounds_.x, y0 - 6.0f, bounds_.w, (y1 - y0) + 12.0f));
	float pitch = RowPitch(cat);
	for (size_t i = 0; i < rows.size(); i++) {
		float rowY = y0 + (float)i * pitch - scrollOffset_[cat];
		if (rowY + pitch < y0 - 12.0f || rowY > y1 + 12.0f) {
			continue;
		}
		int dist = std::abs((int)i - sel);
		float bright = dist == 0 ? 1.0f : dist == 1 ? 0.74f : dist == 2 ? 0.58f : 0.46f;
		// Press feedback, the same language as the menu framework's:
		// while held the row sinks 1.5 dp and its text glows tight white;
		// on release it springs back over 0.1 s. No background appears.
		float pressFx = 0.0f;
		if (pressCategory_ == cat && pressRow_ == (int)i && !dragScrolling_) {
			pressFx = std::min(1.0f, (float)((now - pressStart_) / 0.1));
		} else if (pressReleaseCategory_ == cat && pressReleaseRow_ == (int)i) {
			pressFx = std::max(0.0f, 1.0f - (float)((now - pressReleaseTime_) / 0.1));
		}
		Bounds rowBounds(colX + slideX, rowY + 1.5f * pressFx, RowWidth(), pitch);
		if (rows[i].kind == Row::Kind::Game) {
			DrawGameRow(dc, rows[i], rowBounds, bright * alphaMul, (int)i == sel, pressFx);
			if (badgeCx_[cat].size() != rows.size()) {
				badgeCx_[cat].assign(rows.size(), -1.0f);
				badgeCy_[cat].assign(rows.size(), -1.0f);
			}
			badgeCx_[cat][i] = lastBadgeCx_;
			badgeCy_[cat][i] = lastBadgeCy_;
		} else {
			DrawTextRow(dc, rows[i], rowBounds, bright * alphaMul, (int)i == sel, pressFx);
		}
	}
	dc.PopScissor();

	if (cat == (int)XmbCategory::Settings) {
		const UI::Theme &theme = dc.GetTheme();
		if (drilled && !pageStack_.empty() && !pageStack_.back().title.empty()) {
			// The entered page's title, in the gap between the bar
			// and the items panel - both anchored to DrillTop, so it
			// can never collide with the category labels.
			dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), pageStack_.back().title,
				ItemsX() + 4.0f, DrillTop() - 30.0f, ScaleAlpha(theme.itemStyle.fgColor, drillP), ALIGN_TOPLEFT);
		}
	}
}

void XmbView::DrawGameRow(UIContext &dc, const Row &row, const Bounds &rowBounds, float brightness, bool selected, float pressGlow) {
	const UI::Theme &theme = dc.GetTheme();
	uint32_t nameColor = ScaleAlpha(BlendColor(theme.itemStyle.fgColor, theme.infoStyle.fgColor, 1.0f - brightness), std::min(brightness + 0.25f, 1.0f));
	uint32_t subColor = ScaleAlpha(theme.infoStyle.fgColor, brightness);

	std::shared_ptr<GameInfo> ginfo = g_gameInfoCache->GetInfo(dc.GetDrawContext(), row.gamePath, GameInfoFlags::PARAM_SFO | GameInfoFlags::ICON);

	// Cover: the game's ICON0, aspect-fit into the cover box; a plain
	// placeholder with a file-type glyph until it loads.
	Bounds cover(rowBounds.x, rowBounds.y + (kRowH - kCoverH) * 0.5f, kCoverW, kCoverH);
	bool drewCover = false;
	if (ginfo && ginfo->Ready(GameInfoFlags::ICON) && ginfo->icon.texture) {
		Draw::Texture *texture = ginfo->icon.texture;
		float tw = (float)texture->Width();
		float th = (float)texture->Height();
		if (tw > 0.0f && th > 0.0f) {
			float s = std::min(kCoverW / tw, kCoverH / th);
			float nw = tw * s;
			float nh = th * s;
			Bounds tb(cover.x + (kCoverW - nw) * 0.5f, cover.y + (kCoverH - nh) * 0.5f, nw, nh);
			// Flush BEFORE binding the cover texture (the stock
			// GameButton order): DrawBuffer::Flush renders everything
			// buffered so far with the texture bound at flush time,
			// so flushing after BindTexture drew the previous row's
			// buffered atlas work - its (i) badge - sampling this
			// row's cover, as a dark filled square with a wrong-
			// coloured glyph. The last row's badge flushed later,
			// after RebindTexture, which is why it alone was correct.
			dc.Draw()->Flush();
			dc.GetDrawContext()->BindTexture(0, texture);
			dc.Draw()->DrawTexRect(tb, 0.0f, 0.0f, 1.0f, 1.0f, ScaleAlpha(0xFFFFFFFF, brightness));
			dc.Draw()->Flush();
			dc.RebindTexture();
			drewCover = true;
		}
	}
	if (!drewCover) {
		dc.Draw()->DrawRoundRect(cover, 6.0f, ScaleAlpha(0xFF22354F, brightness), RoundRectStyle::Filled);
		if (ginfo) {
			ImageID fallback = row.isDir ? ImageID("I_FOLDER") : ImageID("I_APP");
			dc.Draw()->DrawImage(fallback, cover.centerX(), cover.centerY(), 0.9f, ScaleAlpha(0xFFFFFFFF, brightness), ALIGN_CENTER);
		}
	}

	float nameX = rowBounds.x + kCoverW + 18.0f;
	float nameW = rowBounds.x2() - nameX;
	std::string title = ginfo ? ginfo->GetTitle() : row.gamePath.GetFilename();
	ReplaceAll(title, "\n", " ");
	ReplaceAll(title, "\r", " ");
	const FontStyle *nameStyle = UI::GetTextStyle(dc, selected ? UI::TextSize::Big : UI::TextSize::Normal);
	Bounds nameBounds(nameX, rowBounds.y + 6.0f, nameW, 40.0f);
	// The selected row's name carries the tight white glyph halo
	// persistently, like the Dolphin XMB's selected game name
	// (REQ 6); a press adds its own via pressGlow - take the
	// stronger of the two so they never stack.
	float glow = std::max(pressGlow, selected ? 1.0f : 0.0f);
	if (glow > 0.0f) {
		// Tight white halo hugging the glyphs, like the framework's.
		const uint32_t haloColor = ScaleAlpha(0xFFFFFFFF, 0.45f * glow);
		static const float offsets[4][2] = { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f } };
		for (const auto &offset : offsets) {
			Bounds haloBounds = nameBounds;
			haloBounds.x += offset[0];
			haloBounds.y += offset[1];
			dc.DrawTextRectSqueeze(*nameStyle, title, haloBounds, haloColor, ALIGN_LEFT | ALIGN_VCENTER);
		}
	}
	dc.DrawTextRectSqueeze(*nameStyle, title, nameBounds, nameColor, ALIGN_LEFT | ALIGN_VCENTER);

	// Sub-line: the boxed ID tag (the row's only boxed element), with
	// the small (i) badge immediately beside it. No ID yet: plain
	// "PSP Game" text, badge after the text.
	float subY = rowBounds.y + 58.0f;
	std::string id = ginfo ? ginfo->id : "";
	float badgeCx;
	if (!id.empty()) {
		std::string tag = "[" + id + "]";
		const FontStyle *tagStyle = UI::GetTextStyle(dc, UI::TextSize::Tiny);
		float tw = 0.0f, th = 0.0f;
		dc.MeasureText(*tagStyle, 1.0f, 1.0f, tag, &tw, &th);
		Bounds tagBox(nameX - 2.0f, subY - 4.0f, tw + 14.0f, 25.0f);
		dc.Draw()->DrawRoundRect(tagBox, 5.0f, subColor, RoundRectStyle::OutlineThin);
		dc.DrawText(*tagStyle, tag, nameX + 5.0f, tagBox.centerY(), subColor, ALIGN_LEFT | ALIGN_VCENTER);
		badgeCx = tagBox.x2() + 8.0f + 12.5f;
	} else {
		const FontStyle *subStyle = UI::GetTextStyle(dc, UI::TextSize::Small);
		const char *fallbackText = "PSP Game";
		float tw = 0.0f, th = 0.0f;
		dc.MeasureText(*subStyle, 1.0f, 1.0f, fallbackText, &tw, &th);
		dc.DrawText(*subStyle, fallbackText, nameX, subY + 8.0f, subColor, ALIGN_LEFT | ALIGN_VCENTER);
		badgeCx = nameX + tw + 8.0f + 12.5f;
	}
	DrawInfoBadge(dc, badgeCx, subY + 8.0f, subColor);
	lastBadgeCx_ = badgeCx;
	lastBadgeCy_ = subY + 8.0f;
}

void XmbView::DrawTextRow(UIContext &dc, const Row &row, const Bounds &rowBounds, float brightness, bool selected, float pressGlow) {
	const UI::Theme &theme = dc.GetTheme();
	uint32_t color = ScaleAlpha(BlendColor(theme.itemStyle.fgColor, theme.infoStyle.fgColor, 1.0f - brightness), std::min(brightness + 0.25f, 1.0f));
	if (!row.enabled) {
		color = ScaleAlpha(theme.itemDisabledStyle.fgColor, brightness);
	}
	const FontStyle *style = UI::GetTextStyle(dc, UI::TextSize::Normal);
	float textX = rowBounds.x + 6.0f;
	Bounds labelBounds(textX, rowBounds.y, rowBounds.w - 12.0f, rowBounds.h);
	// Selected rows glow persistently, like the game names (REQ 6).
	float glow = std::max(pressGlow, selected ? 1.0f : 0.0f);
	if (glow > 0.0f) {
		// Tight white halo hugging the glyphs, like the framework's.
		const uint32_t haloColor = ScaleAlpha(0xFFFFFFFF, 0.45f * glow);
		static const float offsets[4][2] = { { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f } };
		for (const auto &offset : offsets) {
			Bounds haloBounds = labelBounds;
			haloBounds.x += offset[0];
			haloBounds.y += offset[1];
			dc.DrawTextRectSqueeze(*style, row.label, haloBounds, haloColor, ALIGN_LEFT | ALIGN_VCENTER);
		}
	}
	dc.DrawTextRectSqueeze(*style, row.label, labelBounds, color, ALIGN_LEFT | ALIGN_VCENTER);
	if (!row.value.empty()) {
		dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), row.value, rowBounds.x2() - 6.0f, rowBounds.centerY(),
			ScaleAlpha(theme.infoStyle.fgColor, brightness), ALIGN_RIGHT | ALIGN_VCENTER);
	}
	if (row.kind == Row::Kind::Page && IsDrilled() && row.id == state_->settingsPage) {
		// The entered page keeps a ">" marker, like the approved mock.
		float tw = 0.0f, th = 0.0f;
		dc.MeasureText(*style, 1.0f, 1.0f, row.label, &tw, &th);
		dc.DrawText(*style, ">", textX + tw + 16.0f, rowBounds.centerY(), color, ALIGN_LEFT | ALIGN_VCENTER);
	}
}

void XmbView::DrawInfoBadge(UIContext &dc, float cx, float cy, uint32_t color) {
	dc.Draw()->DrawRoundRect(Bounds(cx - 12.5f, cy - 12.5f, 25.0f, 25.0f), 12.5f, color, RoundRectStyle::OutlineMedium);
	dc.Draw()->DrawRoundRect(Bounds(cx - 2.2f, cy - 7.7f, 4.4f, 4.4f), 2.2f, color, RoundRectStyle::Filled);
	dc.Draw()->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - 1.6f, cy - 1.0f, 3.2f, 8.0f), color);
}

void XmbView::DrawExitDoor(UIContext &dc) {
	if (g_Config.bHideExitButton) {
		return;
	}
	const UI::Theme &theme = dc.GetTheme();
	uint32_t color = theme.itemStyle.fgColor;
	float cx = bounds_.x2() - 44.0f;
	float cy = bounds_.y2() - 46.0f;
	// Door: an outlined rectangle, arrow pointing out through its right.
	dc.Draw()->DrawRoundRect(Bounds(cx - 15.0f, cy - 17.0f, 24.0f, 34.0f), 2.0f, color, RoundRectStyle::OutlineMedium);
	dc.Draw()->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - 4.0f, cy - 2.5f, 22.0f, 5.0f), color);
	// Arrow head: a chevron at the shaft's end.
	DrawThickLine(dc, cx + 10.0f, cy - 8.0f, cx + 19.0f, cy, 2.6f, color);
	DrawThickLine(dc, cx + 19.0f, cy, cx + 10.0f, cy + 8.0f, 2.6f, color);
}

void XmbView::DrawCategoryIcon(UIContext &dc, int category, float cx, float cy, float scale, uint32_t color) {
	auto *draw = dc.Draw();
	float s = 30.0f * scale;  // half-extent of the glyph box
	switch ((XmbCategory)category) {
	case XmbCategory::Recent: {
		// Clock: ring + two hands.
		float r = s * 0.78f;
		draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::OutlineMedium);
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - 1.6f, cy - r * 0.55f, 3.2f, r * 0.55f), color);
		// Second hand as a thin horizontal bar rotated by using a wide rect.
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx, cy - 1.6f, r * 0.45f, 3.2f), color);
		break;
	}
	case XmbCategory::Games: {
		// Gamepad: rounded outline, D-pad cross on the left, two buttons right.
		draw->DrawRoundRect(Bounds(cx - s, cy - s * 0.62f, s * 2.0f, s * 1.24f), s * 0.5f, color, RoundRectStyle::OutlineMedium);
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - s * 0.66f, cy - 2.4f, s * 0.44f, 4.8f), color);
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - s * 0.55f, cy - s * 0.20f, 4.8f, s * 0.40f), color);
		draw->DrawRoundRect(Bounds(cx + s * 0.38f, cy - s * 0.36f, 9.0f, 9.0f), 4.5f, color, RoundRectStyle::Filled);
		draw->DrawRoundRect(Bounds(cx + s * 0.60f, cy - s * 0.08f, 9.0f, 9.0f), 4.5f, color, RoundRectStyle::Filled);
		break;
	}
	case XmbCategory::Browse: {
		// Folder: tab + outlined body.
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - s * 0.95f, cy - s * 0.80f, s * 0.80f, s * 0.26f), color);
		draw->DrawRoundRect(Bounds(cx - s * 0.95f, cy - s * 0.56f, s * 1.90f, s * 1.16f), 4.0f, color, RoundRectStyle::OutlineMedium);
		break;
	}
	case XmbCategory::Settings: {
		// Gear: thick ring + 8 teeth (short bars at 45-degree steps) + hub.
		float r = s * 0.52f;
		draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::OutlineThick);
		for (int k = 0; k < 8; k++) {
			float ang = (float)k * 0.7853981f;
			float ca = std::cos(ang), sa = std::sin(ang);
			float mx = cx + ca * s * 0.80f, my = cy + sa * s * 0.80f;
			float half = s * 0.13f;
			// Axis-aligned approximation: teeth on the axes are bars,
			// diagonal teeth are small squares. Reads as a gear at UI size.
			if (k % 2 == 0) {
				if (std::fabs(ca) > 0.5f) {
					draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(mx - s * 0.17f, my - half * 0.6f, s * 0.34f, half * 1.2f), color);
				} else {
					draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(mx - half * 0.6f, my - s * 0.17f, half * 1.2f, s * 0.34f), color);
				}
			} else {
				draw->DrawRoundRect(Bounds(mx - half, my - half, half * 2.0f, half * 2.0f), half * 0.4f, color, RoundRectStyle::Filled);
			}
		}
		draw->DrawRoundRect(Bounds(cx - s * 0.16f, cy - s * 0.16f, s * 0.32f, s * 0.32f), s * 0.16f, color, RoundRectStyle::Filled);
		break;
	}
	case XmbCategory::About: {
		// Info: ring + dot + bar (same glyph as the row badges, bigger).
		float r = s * 0.78f;
		draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::OutlineMedium);
		draw->DrawRoundRect(Bounds(cx - 3.0f, cy - r * 0.52f, 6.0f, 6.0f), 3.0f, color, RoundRectStyle::Filled);
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(cx - 2.2f, cy - r * 0.14f, 4.4f, r * 0.55f), color);
		break;
	}
	}
}

// ---------------------------------------------------------------------------
// Hit testing and input
// ---------------------------------------------------------------------------

int XmbView::HitRow(float x, float y, bool *infoButton) {
	*infoButton = false;
	int cat = state_->category;
	float lx = ListX();
	if (x < lx - 10.0f || x > lx + RowWidth() + 70.0f) {
		return -1;
	}
	float top = ListTopFor(cat);
	if (y < top || y > ListBottom()) {
		return -1;
	}
	float rel = y - top + scrollOffset_[cat];
	int i = (int)(rel / RowPitch(cat));
	if (i < 0 || i >= (int)rows_[cat].size()) {
		return -1;
	}
	if (rows_[cat][i].kind == Row::Kind::Game && i < (int)badgeCx_[cat].size() && badgeCx_[cat][i] > 0.0f) {
		float dx = x - badgeCx_[cat][i];
		float dy = y - badgeCy_[cat][i];
		if (dx * dx + dy * dy < 34.0f * 34.0f) {
			*infoButton = true;
		}
	}
	return i;
}

bool XmbView::HitExit(float x, float y) const {
	if (g_Config.bHideExitButton) {
		return false;
	}
	float dx = x - (bounds_.x2() - 44.0f);
	float dy = y - (bounds_.y2() - 46.0f);
	return dx * dx + dy * dy < 36.0f * 36.0f;
}

int XmbView::HitCategory(float x, float y) const {
	float cy = BarCenterY();
	if (y < cy - 54.0f || y > cy + 74.0f) {
		return -1;
	}
	float spacing = IconSpacing();
	for (int i = 0; i < XMB_CATEGORY_COUNT; i++) {
		float cx = AnchorX() + (i - 2) * spacing;
		if (std::fabs(x - cx) < spacing * 0.5f) {
			return i;
		}
	}
	return -1;
}

bool XmbView::HitPagesColumn(float x, float y) const {
	// Matches the drawn receded column: from its shifted left edge
	// to the items panel's left edge.
	return x >= ListX() - 46.0f && x <= ItemsX() + 10.0f && y >= ListTopFor((int)XmbCategory::Settings) - 12.0f && y <= ListBottom() + 12.0f;
}

bool XmbView::Touch(const TouchInput &input) {
	// The settings items column gets first chance at its own area.
	if (UI::ViewGroup::Touch(input)) {
		return true;
	}
	double now = time_now_d();

	if (input.flags & TouchInputFlags::DOWN) {
		if (HitExit(input.x, input.y)) {
			exitPressed_ = true;
			return true;
		}
		if (IsDrilled()) {
			// Tapping the receded pages column is the way back.
			if (HitPagesColumn(input.x, input.y)) {
				ExitSettingsPage();
			}
			return true;
		}
		int cat = HitCategory(input.x, input.y);
		if (cat >= 0) {
			SetCategory(cat);
			return true;
		}
		bool info = false;
		int row = HitRow(input.x, input.y, &info);
		if (row >= 0) {
			pressRow_ = row;
			pressCategory_ = state_->category;
			pressStart_ = now;
			pressOnInfo_ = info;
			pressStartY_ = input.y;
			pressStartScroll_ = scrollOffset_[state_->category];
			dragScrolling_ = false;
			// A new press stops any fling (the stock ScrollView does
			// the same) and hands this list to the finger: Update
			// must not ease it toward the selection while it is held,
			// and the follow stays suppressed after release.
			scrollVelocity_[state_->category] = 0.0f;
			suppressFollow_[state_->category] = true;
			dragVelY_ = 0.0f;
			dragLastY_ = input.y;
			dragLastTime_ = now;
			SetSelection(state_->category, row);
			return true;
		}
		return false;
	}

	if (input.flags & TouchInputFlags::MOVE) {
		if (pressRow_ >= 0 && pressCategory_ == state_->category) {
			// Track a smoothed finger velocity for the release fling.
			double dtm = now - dragLastTime_;
			if (dtm > 0.001) {
				float instV = (input.y - dragLastY_) / (float)dtm;
				dragVelY_ = dragVelY_ * 0.6f + instV * 0.4f;
				dragLastY_ = input.y;
				dragLastTime_ = now;
			}
			float dy = input.y - pressStartY_;
			if (!dragScrolling_ && std::fabs(dy) > 16.0f) {
				dragScrolling_ = true;
			}
			if (dragScrolling_) {
				int cat = state_->category;
				float maxScroll = std::max(0.0f, (float)rows_[cat].size() * RowPitch(cat) - (ListBottom() - ListTopFor(cat)));
				scrollOffset_[cat] = std::clamp(pressStartScroll_ - dy, 0.0f, maxScroll);
				return true;
			}
		}
		return false;
	}

	if (input.flags & TouchInputFlags::UP) {
		if (exitPressed_) {
			exitPressed_ = false;
			if (HitExit(input.x, input.y)) {
				pendingCallback_ = callbacks_.exitApp;
			}
			return true;
		}
		if (pressRow_ >= 0) {
			int row = pressRow_;
			int cat = pressCategory_;
			bool wasScroll = dragScrolling_;
			if (wasScroll) {
				// Fling: the list keeps the finger's velocity and
				// Update decays it (stock ScrollView physics). A
				// finger that paused before lifting doesn't fling.
				float v = (now - dragLastTime_ < 0.08) ? -dragVelY_ : 0.0f;
				scrollVelocity_[cat] = std::fabs(v) > 30.0f ? v : 0.0f;
			}
			bool info = pressOnInfo_ || (now - pressStart_) > 0.5;
			if (!wasScroll) {
				pressReleaseRow_ = row;
				pressReleaseCategory_ = cat;
				pressReleaseTime_ = now;
			}
			pressRow_ = -1;
			dragScrolling_ = false;
			if (!wasScroll && cat == state_->category) {
				pendingActivation_ = true;
				pendingCategory_ = cat;
				pendingRow_ = row;
				pendingInfo_ = info;
			}
			return true;
		}
		return false;
	}
	return false;
}

bool XmbView::HandleKey(const KeyInput &key) {
	bool down = (key.flags & KeyInputFlags::DOWN) != 0;
	bool repeat = (key.flags & KeyInputFlags::IS_REPEAT) != 0;
	bool up = (key.flags & KeyInputFlags::UP) != 0;
	int cat = state_->category;

	if (IsDrilled()) {
		// Inside the drill-down, the framework owns focus and the stock
		// item editors; only Back (and Left, when focus is outside the
		// items column) is ours.
		if (down && (key.keyCode == NKCODE_BACK || UI::IsEscapeKey(key))) {
			ExitSettingsPage();
			return true;
		}
		if (down && key.keyCode == NKCODE_DPAD_LEFT) {
			UI::View *focused = UI::GetFocusedView();
			bool focusInColumn = focused && settingsScroll_ && settingsScroll_->ContainsSubview(focused);
			if (!focusInColumn) {
				ExitSettingsPage();
				return true;
			}
		}
		return false;
	}

	if (up) {
		if (keyPressActive_) {
			keyPressActive_ = false;
			int sel = state_->rowSel[cat];
			if (pressCategory_ == cat && sel == pressRow_) {
				// A long hold on a game row opens its info screen,
				// matching the touch behavior.
				bool held = (time_now_d() - pressStart_) > 0.5;
				pendingActivation_ = true;
				pendingCategory_ = cat;
				pendingRow_ = sel;
				pendingInfo_ = held && rows_[cat][sel].kind == Row::Kind::Game;
				pressReleaseRow_ = pressRow_;
				pressReleaseCategory_ = pressCategory_;
				pressReleaseTime_ = time_now_d();
				pressRow_ = -1;
			}
			return true;
		}
		return false;
	}
	if (!down && !repeat) {
		return false;
	}

	switch (key.keyCode) {
	case NKCODE_DPAD_LEFT:
		SetCategory(std::max(0, cat - 1));
		return true;
	case NKCODE_DPAD_RIGHT:
		SetCategory(std::min(XMB_CATEGORY_COUNT - 1, cat + 1));
		return true;
	case NKCODE_DPAD_UP:
		SetSelection(cat, state_->rowSel[cat] - 1);
		suppressFollow_[cat] = false;
		return true;
	case NKCODE_DPAD_DOWN:
		SetSelection(cat, state_->rowSel[cat] + 1);
		suppressFollow_[cat] = false;
		return true;
	case NKCODE_ENTER:
	case NKCODE_NUMPAD_ENTER:
	case NKCODE_SPACE:
	case NKCODE_DPAD_CENTER:
	case NKCODE_BUTTON_2:  // gamepad cross / A
		if (down && !repeat) {
			keyPressActive_ = true;
			pressCategory_ = cat;
			pressRow_ = state_->rowSel[cat];
			pressStart_ = time_now_d();
		}
		return true;
	case NKCODE_BUTTON_3:  // gamepad triangle / Y: info for game rows
		if (down && !repeat) {
			int sel = state_->rowSel[cat];
			if (sel >= 0 && sel < (int)rows_[cat].size() && rows_[cat][sel].kind == Row::Kind::Game) {
				pendingActivation_ = true;
				pendingCategory_ = cat;
				pendingRow_ = sel;
				pendingInfo_ = true;
			}
		}
		return true;
	default:
		return false;
	}
}
