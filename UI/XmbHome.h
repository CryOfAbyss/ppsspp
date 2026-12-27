// Copyright (c) 2026- PPSSPP Classic fork (CryOfAbyssTEAM).

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// PS3 XMB-style home screen content for PPSSPP Classic. Replaces the
// stock main screen's tabs/toolbar/right panel with:
//   * a header line (logo + PPSSPP + CryOfAbyssTEAM, clock/date),
//   * a centered category bar (Terbaru / Game / Telusuri / Pengaturan /
//     Tentang) in the upper zone just below the header; icons are
//     vector glyphs drawn with the UI draw buffer - never emoji,
//   * per-category lists anchored to the left under the title area,
//     drawn directly on the stock Waves background (no panels),
//   * an in-place settings drill-down for Pengaturan: the pages column
//     recedes (slides left, dims, stays tappable) while the entered
//     page's real setting items (built by the stock page builders and
//     CreateSettingViews, i.e. the stock editors) slide in from the
//     right with a slight rise,
//   * in Terbaru only: the selected game's PIC1 as the fullscreen
//     background, entering with a blur-in over the stock background
//     and blurring back out when the selection or category leaves it.
// All slide animations are soft eased slides of ~280 ms, no bounce,
// matching the Dolphin fork's XMB feel.

#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Common/File/Path.h"
#include "Common/File/PathBrowser.h"
#include "Common/UI/ViewGroup.h"
#include "UI/SettingsPage.h"
#include "UI/Settings/MainSettingsPages.h"

class ScreenManager;
class ManagedTexture;

// The XMB categories. Recent/Games/More are the PS5-style home's
// top-left tabs (in that order); Browse/Settings/About keep their
// existing header-icon entries (search / gear / PPSSPP icon) and
// their numeric values, so saved state and every paten home
// behaviour keyed on them is unchanged. More is appended last for
// exactly that reason, even though its tab sits third.
enum class XmbCategory {
	Recent = 0,
	Games = 1,
	Browse = 2,
	Settings = 3,
	About = 4,
	More = 5,
};
constexpr int XMB_CATEGORY_COUNT = 6;

// State that survives the view recreation PPSSPP does on rotation,
// returning from dialogs, and so on. Owned by MainScreen.
struct XmbHomeState {
	int category = (int)XmbCategory::Games;
	int rowSel[XMB_CATEGORY_COUNT] = {0, 0, 0, 0, 0, 0};
	int settingsPage = -1;  // Drilled-into settings page index, -1 = pages list.
	bool settingsTouched = false;  // A settings page was built; save config when the view dies.
	std::string searchQuery;  // The Cari drill's current query, kept here so it survives view recreation.
};

// Everything the XMB needs from the screen that hosts it. Implemented
// by MainScreen with its existing handlers (LaunchFile, GameScreen,
// the Download game gate, the Request UI dialog, ...).
struct XmbHomeCallbacks {
	std::function<void(const Path &)> launchGame;   // Tap a game row: boot it (stock LaunchFile path).
	std::function<void(const Path &)> gameInfo;     // (i) button / hold a game row: the game info screen.
	std::function<void()> downloadGame;             // "Download game" row in Game.
	std::function<void()> requestUI;                // "Request Layout 2 Khusus" row in More.
	std::function<void()> openCredits;              // Tentang PPSSPP row (the stock credits screen).
	std::function<void()> openSettingsScreen;       // Search exception: the full settings screen.
	std::function<void()> allowStorage;             // Storage permission row (no access yet).
	std::function<void()> ignoreTempWarning;        // "Ignore warning" row for temporary storage.
	std::function<void()> exitApp;                  // The bare exit door, bottom-right.
};

class XmbView : public UI::AnchorLayout, public SettingsPageHost {
public:
	XmbView(XmbHomeState *state, XmbHomeCallbacks callbacks, ScreenManager *screenManager, int requesterToken, UI::LayoutParams *layoutParams);
	~XmbView();

	// Storage state, computed by MainScreen::CreateViews like the stock
	// main screen does.
	void SetStorageState(bool hasAccess, bool temporaryWarning) {
		hasStorageAccess_ = hasAccess;
		storageTemporary_ = temporaryWarning;
		rowsDirty_ = true;
	}

	void Draw(UIContext &dc) override;
	void Update() override;
	void Layout() override;
	void Measure(const UIContext &dc, UI::MeasureSpec horiz, UI::MeasureSpec vert) override;
	bool Touch(const TouchInput &input) override;

	// MainScreen::key forwards keys here before the framework sees them.
	// Returns true when the XMB consumed the key.
	bool HandleKey(const KeyInput &key);

	bool IsDrilled() const { return state_->settingsPage >= 0; }
	void RequestGameRefresh();
	// After returning from a game's info screen: select it again.
	void FocusGame(const Path &path);

	// SettingsPageHost (the drill-down hosts the stock settings pages).
	ScreenManager *PageScreenManager() override { return screenManager_; }
	int PageRequesterToken() override { return requesterToken_; }
	void RecreatePageViews() override;
	const Path &PageGamePath() const override { return gamePath_; }
	void RestartOrDo(std::function<void()> otherwise) override;

private:
	// Logo-style vector glyphs for text rows (REQ 12), drawn by
	// DrawRowIcon in the category icons' line style - never emoji.
	// One user-ordered exception: the Support Kami row's icon is the
	// real Sociabuzz logo (raster art from the support_ui asset
	// pack, see DrawSociabuzzMark). Game rows keep their covers
	// instead.
	enum class RowIcon {
		None, Search, Monitor, Sliders, Speaker, Gamepad, Chip, Wifi,
		Multiplayer, Folder, Home, Storage, Refresh, Tag, Info, People,
		Document, Globe, Download, Touch, Sociabuzz,
	};

	struct Row {
		enum class Kind { Game, Action, Info, Page } kind = Kind::Action;
		Path gamePath;          // Game rows.
		bool isDir = false;     // Game rows: directory (vs file).
		std::string label;      // Action / Info / Page rows (already translated).
		std::string value;      // Info rows: right-hand value text.
		int id = -1;            // Action: which action. Page: settings page index.
		bool enabled = true;
		RowIcon icon = RowIcon::None;  // Text rows: glyph left of the label.
	};

	// Actions for Row::Kind::Action, per category.
	enum ActionId {
		ACT_DOWNLOAD_GAME = 0,
		ACT_REQUEST_UI,
		ACT_BROWSE_FOLDER,
		ACT_HOME_FOLDER,
		ACT_SWITCH_STORAGE,
		ACT_REFRESH,
		ACT_ABOUT_SCREEN,
		// More link rows (Request reuses ACT_REQUEST_UI above).
		ACT_MORE_YOUTUBE,
		ACT_MORE_TELEGRAM,
		ACT_MORE_SOCIABUZZ,
		ACT_MORE_FORUMS,
		ACT_MORE_DISCORD,
		ACT_MORE_X,
		ACT_MORE_ORG_SITE,
		ACT_ALLOW_STORAGE,
		ACT_IGNORE_TEMP,
		ACT_SEARCH_SETTINGS,
	};

	void BuildRows(int category);
	void BuildGameRowsFromListing();
	void BuildRecentRows();
	void ActivateRow(int category, int index, bool infoButton);
	void SetCategory(int category);
	void SetSelection(int category, int index);

	// Settings drill-down.
	void EnterSettingsPage(int pageIndex, bool instant = false);
	void ExitSettingsPage();       // Back to the pages list (or out of a sub-page).
	void PushSettingsPage(std::function<void(SettingsPage *)> build, I18NCat cat, const std::string &title);
	void RebuildSettingsViews();
	void ClearSettingsViews();
	void FlattenSettingsViews(UI::ViewGroup *root);

	// The Cari drill (REQ 14): an XMB-native search page. While it is
	// open, settingsPage holds kSearchPageIndex, so IsDrilled() and
	// every drill behaviour (recession, divider, inactive exit door)
	// apply unchanged; the full settings screen is never opened.
	void EnterSearchPage(bool instant = false);
	void BuildSearchViews();
	void RebuildSearchResults();
	bool InSearchDrill() const { return state_->settingsPage == kSearchPageIndex; }

	// Layout helpers (dp units, matching the approved illustrations).
	float BarCenterY() const;
	float ListTop() const;
	float ListBottom() const;
	float ListX() const;
	float RowWidth() const;
	float AnchorX() const;
	float IconSpacing() const;
	float DrillTop() const;
	float ItemsX() const;
	float ListTopFor(int category) const;
	float RowPitch(int category) const;
	Bounds SettingsPanelBounds() const;

	void DrawPic1Background(UIContext &dc, double now);  // Now: intro-video bg.
	void DrawPs5Home(UIContext &dc, double now);
	void DrawMore(UIContext &dc, double now);
	void DrawMoreIcon(UIContext &dc, int index, float cx, float cy, float r, float alpha);
	int HitMore(float x, float y) const;
	bool IsPs5Home() const;
	int HitHomeCover(float x, float y) const;
	int HitHomeButton(float x, float y) const;  // 1 Mainkan, 2 ..., 0 none
	float Pic1BgProgress(double now) const;
	void SetPic1BgTarget(float to, double now);
	void DrawHeader(UIContext &dc);
	void DrawCategoryBar(UIContext &dc, double now);
	void DrawList(UIContext &dc, double now);
	void DrawGameRow(UIContext &dc, const Row &row, const Bounds &rowBounds, float brightness, bool selected, float pressGlow);
	void DrawTextRow(UIContext &dc, const Row &row, const Bounds &rowBounds, float brightness, bool selected, float pressGlow);
	void DrawCategoryIcon(UIContext &dc, int category, float cx, float cy, float scale, uint32_t color);
	void DrawRowIcon(UIContext &dc, RowIcon icon, float cx, float cy, uint32_t color);
	bool DrawSociabuzzMark(UIContext &dc, float cx, float cy, uint32_t color);
	void DrawInfoBadge(UIContext &dc, float cx, float cy, uint32_t color);
	void DrawExitDoor(UIContext &dc);

	// Hit testing, shared by touch. Returns the row index or -1; sets
	// infoButton when the (i) badge of a game row was hit.
	int HitRow(float x, float y, bool *infoButton);
	bool HitExit(float x, float y) const;
	int HitCategory(float x, float y) const;
	bool HitPagesColumn(float x, float y) const;

	XmbHomeState *state_;
	XmbHomeCallbacks callbacks_;
	ScreenManager *screenManager_;
	int requesterToken_;
	Path gamePath_;  // Always empty: the XMB edits the global settings.

	bool hasStorageAccess_ = true;
	bool storageTemporary_ = false;

	std::vector<Row> rows_[XMB_CATEGORY_COUNT];
	bool rowsDirty_ = true;
	bool gamesDirty_ = true;
	PathBrowser gamesPath_;
	bool listingWasReady_ = false;

	// Animation state. All tweens are eased slides, ~0.28 s, no bounce.
	double catAnimStart_ = 0.0;
	float catAnimFrom_ = 1.0f;
	double listAnimStart_ = 0.0;
	int listAnimDir_ = 1;
	float scrollOffset_[XMB_CATEGORY_COUNT] = {};
	double drillAnimStart_ = 0.0;
	float drillAnimFrom_ = 0.0f;
	float drillAnimTo_ = 0.0f;
	double lastUpdateTime_ = 0.0;

	// Terbaru PIC1 background state. pic1BgPath_ is the game whose
	// PIC1 is on screen (entering, fully in, or leaving); the eased
	// progress tweens between pic1BgFrom_ and pic1BgTo_ (each 0 or 1)
	// over kPic1AnimSeconds, starting at pic1BgAnimStart_. Empty path
	// = the stock background alone.
	Path pic1BgPath_;
	double pic1BgAnimStart_ = 0.0;
	float pic1BgFrom_ = 0.0f;
	float pic1BgTo_ = 0.0f;

	// The official Sociabuzz logo texture (support_ui asset pack)
	// behind the Support Kami row icon, loaded lazily on first draw.
	std::unique_ptr<ManagedTexture> supportLogoTex_;
	// PS5 home: animated cover position (in row units, wall-clock
	// tweened toward the selection) + intro-video decoder state.
	float coverPos_[2] = {-1.0f, -1.0f};
	double coverAnimStart_ = 0.0;  // Last DrawPs5Home time (dt source).
	void *homeVideo_ = nullptr;  // HomeVideo (defined in the .cpp).
	void *videoTex_ = nullptr;   // Draw::Texture*, owned here.
	uint64_t videoTexSeq_ = 0;
	int videoTexW_ = 0, videoTexH_ = 0;

	// Press-and-hold detection (tap = activate, hold = game info),
	// shared by touch and keys.
	int pressRow_ = -1;
	int pressCategory_ = -1;
	double pressStart_ = 0.0;
	// Release tail of the row press feedback: the row just let go keeps
	// sinking/glowing back over 0.1 s (see DrawList).
	int pressReleaseRow_ = -1;
	int pressReleaseCategory_ = -1;
	double pressReleaseTime_ = 0.0;
	bool pressOnInfo_ = false;
	bool keyPressActive_ = false;
	bool exitPressed_ = false;
	float pressStartY_ = 0.0f;
	float pressStartScroll_ = 0.0f;
	bool dragScrolling_ = false;
	// Fling inertia (stock ScrollView physics) and the selection-
	// follow suppression a touch scroll leaves behind: while either
	// is active, Update must not pull the list toward the selection.
	float scrollVelocity_[XMB_CATEGORY_COUNT] = {};
	bool suppressFollow_[XMB_CATEGORY_COUNT] = {};
	float dragVelY_ = 0.0f;  // Smoothed finger velocity, dp/s.
	float dragLastY_ = 0.0f;
	double dragLastTime_ = 0.0;
	bool focusPending_ = false;  // Move focus into the settings column after the next layout.
	// More: the gamepad/keyboard selection ring only appears once
	// keys actually navigate there, so the touch home matches the
	// approved preview (no ring) exactly.
	bool moreFocusVisible_ = false;

	// Activations are deferred to Update(): Touch/HandleKey run inside
	// input dispatch, where pushing screens (LaunchFile, popups) is not
	// safe. Update() is the UI thread's safe point.
	bool pendingActivation_ = false;
	int pendingCategory_ = -1;
	int pendingRow_ = -1;
	bool pendingInfo_ = false;
	std::function<void()> pendingCallback_;

	// (i) badge positions from the last Draw pass, per category/row, so
	// touch hit testing matches what's on screen (the tag width varies).
	std::vector<float> badgeCx_[XMB_CATEGORY_COUNT];
	std::vector<float> badgeCy_[XMB_CATEGORY_COUNT];
	float lastBadgeCx_ = -1.0f;
	float lastBadgeCy_ = -1.0f;

	// Settings drill-down.
	struct SettingsPageDef {
		const char *titleKey;   // In MAINSETTINGS, like GameSettingsScreen's page table.
		I18NCat pageCat;
		RowIcon icon;           // The pages-list row's glyph.
		std::function<void(SettingsPage *)> build;
	};
	std::vector<SettingsPageDef> pageDefs_;
	struct BuiltSettingsPage {
		std::function<void(SettingsPage *)> build;
		I18NCat cat = I18NCat::NONE;
		std::string title;  // The page's name. Not drawn separately: the pages column highlights it.
		std::unique_ptr<SettingsPage> page;
	};
	std::vector<BuiltSettingsPage> pageStack_;
	UI::ScrollView *settingsScroll_ = nullptr;
	UI::ViewGroup *settingsContents_ = nullptr;
	SystemPageState systemState_;
	bool systemStateRead_ = false;
	bool settingsViewsBuilt_ = false;

	// The Cari drill's search bar and results container. They are
	// children of settingsContents_, so they die with it;
	// ClearSettingsViews nulls these pointers.
	static constexpr int kSearchPageIndex = 1000;
	UI::TextEdit *searchField_ = nullptr;
	UI::ViewGroup *searchResults_ = nullptr;
	bool searchKeyboardForced_ = false;
};
