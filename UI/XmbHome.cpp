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
// * Terbaru's background is the selected game's PIC1 (from
//   GameInfoCache, the same texture the stock game-info screen uses),
//   drawn fullscreen by DrawPic1Background under everything else the
//   view draws. The blur-in is a 9-tap offset blur over the cached
//   texture - no render targets, no per-frame decode.

#include "ppsspp_config.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>
#include <atomic>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <utility>
#include <thread>

#include "Common/Common.h"
#include "Common/Data/Text/I18n.h"
#include "Common/Thread/ThreadUtil.h"  // AndroidJNIThreadContext
#include "Common/File/FileUtil.h"
#include "Common/GPU/thin3d.h"
#include "Common/Log.h"
#include "Common/Render/DrawBuffer.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/StringUtils.h"
#include "Common/System/OSD.h"
#include "Common/System/Request.h"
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
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/Loaders.h"
// Bundled ffmpeg is always linked on Android; do NOT guard on
// USE_FFMPEG here: that macro is not defined for this TU (proven
// run #93: decode log strings absent from the .so, intro never
// decoded, Waves only), while MediaEngine.cpp gets it.
extern "C" {
#include "libavcodec/avcodec.h"
#include "libavformat/avformat.h"
#include "libavutil/frame.h"
#include "libavutil/imgutils.h"
#include "libswscale/swscale.h"
}
#include "UI/GameSettingsScreen.h"
#include "UI/XmbHome.h"

namespace {

constexpr float kAnimSeconds = 0.28f;
constexpr float kPic1AnimSeconds = 0.45f;  // Terbaru PIC1 blur-in/out duration.
constexpr float kPic1MaxBlur = 9.0f;       // Offset-blur radius (dp) at progress 0.
constexpr float kRowH = 92.0f;
constexpr float kCoverW = 120.0f;
constexpr float kCoverH = 67.0f;
constexpr float kTextRowH = 56.0f;  // Pengaturan pages list pitch (single-line text rows).
constexpr float kListRaise = 28.0f;  // How far the lists followed the bar up to the header line (user: "sedikit").
constexpr uint32_t kAccentColor = 0xFFE3B48F;  // Spec accent #8FB4E3 (ABGR storage), selected category icons.
constexpr uint32_t kIceColor = 0xFFFCD37D;  // Ice blue #7DD3FC (ABGR storage), Lucide category/exit accent.
// The fork's own release version, shown on the Tentang "Versi" row.
// Keep in sync with versionName in android/build.gradle.kts - bump
// both together (one line each) per release.
constexpr const char *kForkVersion = "1.1";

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

// A filled triangle in a flat colour (same solid-white UV trick as
// DrawThickLine). Used by the More tab's brand glyphs: play button,
// Telegram plane. Vector shapes, so they stay sharp at any density.
void DrawFilledTriangle(UIContext &dc, float x1, float y1, float x2, float y2, float x3, float y3, uint32_t color) {
	const AtlasImage *white = dc.Draw()->GetAtlas()->getImage(ImageID("I_SOLIDWHITE"));
	if (!white) {
		return;
	}
	float um = (white->u1 + white->u2) * 0.5f;
	float vm = (white->v1 + white->v2) * 0.5f;
	auto *draw = dc.Draw();
	draw->V(x1, y1, 0.0f, color, um, vm);
	draw->V(x2, y2, 0.0f, color, um, vm);
	draw->V(x3, y3, 0.0f, color, um, vm);
}

// More tab geometry, shared by drawing and hit testing so they can
// never disagree. Fractions of the bounds follow the approved
// preview: two columns, group headings over four rows each, equal
// circular icons, no panel - the rows sit on the Waves background.
struct MoreLayout {
	float colX[2];       // Heading / icon-left edge per column.
	float iconCx[2];
	float labelX[2];
	float labelRight[2];
	float headingY;
	float rowY[4];       // Row centres.
	float rowPitch;
	float iconR;
};
MoreLayout ComputeMoreLayout(const Bounds &b) {
	MoreLayout m;
	m.iconR = std::clamp(std::min(b.w * 0.054f, b.h * 0.121f) * 0.5f, 17.0f, 28.0f);
	m.iconCx[0] = b.x + b.w * 0.112f;
	m.iconCx[1] = b.x + b.w * 0.579f;
	for (int c = 0; c < 2; c++) {
		m.colX[c] = m.iconCx[c] - m.iconR;
		m.labelX[c] = m.iconCx[c] + m.iconR + 16.0f;
	}
	m.labelRight[0] = m.colX[1] - 18.0f;
	m.labelRight[1] = b.x2() - 28.0f;
	m.headingY = b.y + b.h * 0.175f;
	m.rowPitch = b.h * 0.193f;
	for (int i = 0; i < 4; i++) {
		m.rowY[i] = b.y + b.h * (0.285f + 0.193f * (float)i);
	}
	return m;
}

// The stock settings search's match rule (SettingsPagesDialogScreen's
// SettingTextMatches): a setting matches when the query appears in
// its translated text or in the English original, so a search works
// in either language.
bool SearchTextMatches(const SettingText &text, I18NCat pageCat, std::string_view query) {
	if (text.empty()) {
		return false;
	}
	return containsNoCase(text.Translate(pageCat), query) || containsNoCase(text.English(), query);
}

// The fork's UI is Indonesian-first; the header date uses Indonesian
// day/month names like the approved illustration.
// PPSSPP Classic fork: header clock names, looked up in [MainMenu]
// at draw time (the keys are the English names; id_ID/en_US carry the
// per-language spellings, other languages fall back to the keys).
const char *const kDayNames[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char *const kMonthNames[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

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

// True if a folder holds at least one entry the Game list would show:
// a file with one of the extensions BuildGameRowsFromListing lists
// (the bootable set plus the archive set), or a subfolder that is a
// folder game (contains EBOOT.PBP). The extension filter is ignored
// for directories, so one listing answers both halves. Used only to
// pick the fresh-profile default folder in the constructor below.
//
// The folder is enumerated through a PathBrowser - the exact
// machinery the game listing itself uses - not by calling
// File::GetFilesInDir directly from this thread. On Android,
// content-URI (SAF) listing bottoms out in JNI calls that need an
// attached thread and the activity (getEnv() asserts on unattached
// threads); PathBrowser's worker thread carries that context, and
// it is the enumeration path that demonstrably works on SAF folders
// in the listing below.
bool FolderHasListableGame(const Path &dir) {
	if (dir.empty()) {
		return false;
	}
	PathBrowser browser;
	browser.SetPath(dir);
	std::vector<File::FileInfo> files;
	browser.GetListing(files, "iso:cso:chd:pbp:elf:prx:ppdmp:cue:ccd:mds:bin:img:zip:rar:r00:r01:7z:pkg:");
	bool probeDirs = !dir.IsRoot() && !dir.IsNetworkRoot();
	for (const auto &fi : files) {
		if (!fi.isDirectory) {
			return true;
		}
		if (probeDirs && File::Exists(dir / fi.name / "EBOOT.PBP")) {
			return true;
		}
	}
	return false;
}

// Content URIs can name the same folder with different strings:
// the tree root differs between a folder picked directly in the
// system picker and the same folder constructed under the memstick
// root, and Path::operator== is an exact string match, so such a
// stored folder silently fails an equality test against the
// GetSysDirectory folders. The visual string of a content URI is
// its decoded document path - identical for the same folder under
// any tree root - so compare those too. (For native paths the
// visual string is the path itself; an empty visual string never
// matches, so tree-only URIs, whose visual string is empty, still
// rely on exact equality.)
bool SameFolder(const Path &a, const Path &b) {
	if (a == b) {
		return true;
	}
	std::string visualA = a.ToVisualString();
	std::string visualB = b.ToVisualString();
	return !visualA.empty() && visualA == visualB;
}

}  // namespace

XmbView::XmbView(XmbHomeState *state, XmbHomeCallbacks callbacks, ScreenManager *screenManager, int requesterToken, UI::LayoutParams *layoutParams)
	: UI::AnchorLayout(layoutParams), state_(state), callbacks_(std::move(callbacks)), screenManager_(screenManager), requesterToken_(requesterToken) {
	// The XMB's settings pages, in the spec's order. Titles and editor
	// categories mirror GameSettingsScreen's page table, so titles come
	// out in the user's language ("Graphic Setup" -> "Setelan Grafis"
	// in id_ID) and items keep their stock translations.
	pageDefs_ = {
		// PPSSPP Classic fork: no "Support Us" page here anymore -
		// Sociabuzz moved to the home's More tab (no duplicates).
		// That also drops it from the Cari search, which builds its
		// defs from this list.
		{ "Graphics", I18NCat::GRAPHICS, RowIcon::Monitor, [](SettingsPage *p) { BuildGraphicsSettings(p); } },
		{ "Graphic Setup", I18NCat::GRAPHICS, RowIcon::Sliders, [](SettingsPage *p) { BuildGraphicSetupSettings(p); } },
		{ "Audio", I18NCat::AUDIO, RowIcon::Speaker, [](SettingsPage *p) { BuildAudioSettings(p); } },
		{ "Controls", I18NCat::CONTROLS, RowIcon::Gamepad, [](SettingsPage *p) { BuildControlsSettings(p); } },
		{ "System", I18NCat::SYSTEM, RowIcon::Chip, [this](SettingsPage *p) { BuildSystemSettings(p, &systemState_); } },
		// PPSSPP Classic fork: General (Umum) in the pages list too - it
		// holds User interface > UI background animation (Animasi latar
		// belakang UI), which was unreachable from the XMB before.
		{ "General", I18NCat::SYSTEM, RowIcon::Home, [this](SettingsPage *p) { BuildGeneralSettings(p, &systemState_); } },
		{ "Language", I18NCat::SYSTEM, RowIcon::Globe, [](SettingsPage *p) { BuildLanguageSettings(p); } },
		{ "Networking", I18NCat::NETWORKING, RowIcon::Wifi, [](SettingsPage *p) { BuildNetworkingSettings(p); } },
		{ "Multiplayer Setup", I18NCat::NETWORKING, RowIcon::Multiplayer, [](SettingsPage *p) { BuildMultiplayerSettings(p); } },
	};

	gamesPath_.SetUserAgent(StringFromFormat("PPSSPP/%s", PPSSPP_GIT_VERSION));
	// The home folders are the memstick root, the PSP folder and
	// PSP/GAME. If the stored browse folder is unset, or is one of
	// those home folders but holds no listable game, pick the home
	// game folder by probing: PSP/GAME first (the canonical game
	// folder), then the PSP folder itself - some users keep their
	// game archives directly in it - and PSP/GAME again when neither
	// holds a listable game. The stored-value check matters because
	// an earlier build stored PSP/GAME unconditionally, which strands
	// users whose games live in the PSP folder. The choice is stored,
	// so the footer and later starts agree. A stored home folder that
	// does hold games is kept, and any other folder - one the user
	// actually picked in Telusuri - is left completely untouched,
	// even if it is empty.
	//
	// The home-folder test uses SameFolder, not just Path equality:
	// a stored content URI can name a home folder under a different
	// tree root than the one GetSysDirectory constructs (the system
	// picker roots the URI at the picked folder), and exact string
	// equality then silently fails, disabling the rescue entirely.
	// The [XMB-PROBE] lines below record the raw strings, the test
	// outcome and the probe results in the auto log
	// (PSP/SYSTEM/CryOfAbyssTEAM.log) so a failure on device can be
	// diagnosed from the log instead of guessed at.
	Path initialGamesPath = Path(g_Config.currentDirectory);
	Path gameDir = GetSysDirectory(DIRECTORY_GAME);
	Path pspDir = GetSysDirectory(DIRECTORY_PSP);
	bool isHomeFolder = initialGamesPath.empty() || SameFolder(initialGamesPath, g_Config.memStickDirectory) ||
		SameFolder(initialGamesPath, pspDir) || SameFolder(initialGamesPath, gameDir);
	NOTICE_LOG(Log::System, "[XMB-PROBE] currentDirectory raw='%s' visual='%s'", g_Config.currentDirectory.ToString().c_str(), initialGamesPath.ToVisualString().c_str());
	NOTICE_LOG(Log::System, "[XMB-PROBE] memStickDirectory raw='%s' visual='%s'", g_Config.memStickDirectory.ToString().c_str(), g_Config.memStickDirectory.ToVisualString().c_str());
	NOTICE_LOG(Log::System, "[XMB-PROBE] gameDir raw='%s' visual='%s'", gameDir.ToString().c_str(), gameDir.ToVisualString().c_str());
	NOTICE_LOG(Log::System, "[XMB-PROBE] pspDir raw='%s' visual='%s'", pspDir.ToString().c_str(), pspDir.ToVisualString().c_str());
	NOTICE_LOG(Log::System, "[XMB-PROBE] isHomeFolder=%d", isHomeFolder ? 1 : 0);
	if (isHomeFolder) {
		bool currentHasGame = FolderHasListableGame(initialGamesPath);
		bool gameDirHasGame = FolderHasListableGame(gameDir);
		bool pspDirHasGame = FolderHasListableGame(pspDir);
		NOTICE_LOG(Log::System, "[XMB-PROBE] probe current=%d game=%d psp=%d", currentHasGame ? 1 : 0, gameDirHasGame ? 1 : 0, pspDirHasGame ? 1 : 0);
		if (!currentHasGame) {
			if (gameDirHasGame) {
				initialGamesPath = gameDir;
			} else if (pspDirHasGame) {
				initialGamesPath = pspDir;
			} else {
				initialGamesPath = gameDir;
			}
			g_Config.currentDirectory = initialGamesPath;
		}
		NOTICE_LOG(Log::System, "[XMB-PROBE] chosen raw='%s'", initialGamesPath.ToString().c_str());
	}
	gamesPath_.SetPath(initialGamesPath);

	// The settings items column. Positioned by Layout() from the drill
	// animation; hidden until a settings page is entered.
	settingsScroll_ = Add(new UI::ScrollView(ORIENT_VERTICAL, new UI::AnchorLayoutParams(0.0f, 0.0f, 0.0f, 0.0f)));
	settingsScroll_->SetVisibility(UI::V_GONE);
	// The scroll view's drop shadows paint up to 40 dp ABOVE its top
	// edge once scrolled - straight into the category bar zone. The
	// items column must stay strictly below the bar, so they are off.
	settingsScroll_->SetShadows(false);
	settingsContents_ = new UI::LinearLayout(ORIENT_VERTICAL, new UI::LinearLayoutParams(UI::FILL_PARENT, UI::WRAP_CONTENT));
	settingsScroll_->Add(settingsContents_);

	catAnimFrom_ = (float)state_->category;
	if (state_->category == (int)XmbCategory::Settings && InSearchDrill()) {
		// Recreated inside the Cari drill (rotation, returning from a
		// full-screen editor a result opened): rebuild it in place,
		// query and results intact - the query lives in the state.
		EnterSearchPage(true);
	} else if (state_->settingsPage >= 0 && state_->category == (int)XmbCategory::Settings) {
		// Recreated while drilled (rotation, returning from a popup):
		// rebuild the page in place, without animating.
		EnterSettingsPage(state_->settingsPage, true);
	}
}



// ---------------------------------------------------------------------------
// Home intro-video background (PS5-style). Finds INTRO*.PMF (then
// MENU*.PMF) inside the selected game's ISO automatically, decodes it
// muted on a worker thread with the stock MediaEngine (ffmpeg), and
// hands RGBA frames to the UI thread through a double buffer. The UI
// thread only uploads a 480x272 texture when a new frame lands, so
// cover animation stays wall-clock smooth (150 Hz displays included)
// and decode never blocks input. No PIC1 is ever used here; a game
// without an intro simply leaves the stock Waves background.
// ---------------------------------------------------------------------------
namespace {

struct HomeVideo {
	std::thread worker;
	std::atomic<bool> stop{false};
	std::atomic<uint64_t> generation{0};
	std::mutex mutex;
	std::condition_variable cv;
	std::string gameKey;
	Path pendingPath;
	bool hasPending = false;
	std::vector<uint8_t> frame;
	int frameW = 0, frameH = 0;
	uint64_t frameSeq = 0;
	bool failed = false;
	// PMF bytes cache (last 3 games): swiping back is instant.
	std::vector<std::pair<std::string, std::vector<uint8_t>>> cache;

	HomeVideo() { worker = std::thread([this]() { WorkerLoop(); }); }
	~HomeVideo() { Shutdown(); }
	void Shutdown() {
		stop = true; generation++;
		cv.notify_all();
		if (worker.joinable()) worker.join();
	}
	bool Alive(uint64_t gen) const { return !stop && generation.load() == gen; }
	// UI thread: never joins/blocks. Latest selection wins; the
	// worker abandons stale loads/decodes at the next checkpoint.
	// Returns true when the selection changed (UI drops old texture).
	bool Request(const Path &gamePath) {
		std::string key = gamePath.ToString();
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (key == gameKey) return false;
			gameKey = key;
			pendingPath = gamePath;
			hasPending = true;
			frame.clear(); frameW = frameH = 0; failed = false;
		}
		generation++;
		cv.notify_all();
		return true;
	}
	void WorkerLoop() {
		AndroidJNIThreadContext jniContext;
		while (!stop) {
			Path path; uint64_t gen;
			{
				std::unique_lock<std::mutex> lock(mutex);
				cv.wait(lock, [&]() { return stop.load() || hasPending; });
				if (stop) return;
				// Short settle: fast swipes skip intermediate games,
				// but 70ms never feels left behind.
				uint64_t g0 = generation.load();
				cv.wait_for(lock, std::chrono::milliseconds(70),
					[&]() { return stop.load() || generation.load() != g0; });
				if (stop) return;
				path = pendingPath; hasPending = false;
				gen = generation.load();
			}
			if (path.ToString().empty()) continue;
			Run(path, gen);
		}
	}
	static std::string Upper(std::string v) {
		for (char &c : v) c = (char)std::toupper((unsigned char)c);
		return v;
	}
	// Broad PMF hunt: score every PMF in the disc. Intro-like
	// names win, then menu/title/movie, else the largest PMF
	// (many games name theirs e.g. OPENING.PMF / MOVIE01.PMF).
	static int PmfScore(const std::string &name) {
		// ICON1.PMF (the XMB animated icon, PSP_GAME/ICON1.PMF or
		// SYSDIR) is the last-resort background for games with no
		// real intro/menu PMF: score 1 loses to every named PMF,
		// but still beats Waves. Fullscreen cover-crop already
		// upscales its small frame edge to edge.
		if (name == "ICON1.PMF") return 1;
		if (name.find("INTRO") != std::string::npos) return 100;
		if (name.find("OPENING") != std::string::npos) return 95;
		if (name.find("ATTRACT") != std::string::npos) return 90;
		if (name.find("MENU") != std::string::npos) return 80;
		if (name.find("TITLE") != std::string::npos) return 75;
		if (name.find("DEMO") != std::string::npos) return 70;
		if (name.find("MOVIE") != std::string::npos) return 60;
		if (name.find("VIDEO") != std::string::npos) return 55;
		if (name.rfind("OP", 0) == 0) return 50;
		return 10;
	}
	static void FindPmf(IFileSystem &umd, const std::string &dir, int depth,
			std::string *best, int *bestScore, int64_t *bestSize,
			std::string *icon1 = nullptr) {
		if (depth > 10) return;
		for (const PSPFileInfo &info : umd.GetDirListing(dir)) {
			std::string name = Upper(info.name);
			std::string full = dir + info.name;
			if (info.type == FILETYPE_DIRECTORY) {
				if (name != "." && name != "..")
					FindPmf(umd, full + "/", depth + 1, best, bestScore, bestSize, icon1);
			} else if (name.size() > 4 && name.compare(name.size() - 4, 4, ".PMF") == 0) {
				int score = PmfScore(name);
				if (name == "ICON1.PMF" && icon1 && icon1->empty()) *icon1 = full;
				if (score > *bestScore || (score == *bestScore && score > 0 && info.size > *bestSize)) {
					*best = full; *bestScore = score; *bestSize = info.size;
				}
			}
		}
	}
	void Run(Path gamePath, uint64_t gen) {
		// The ISO usually lives behind a SAF content:// URI: opening
		// it bottoms out in JNI, which asserts (FC) on a thread that
		// was never attached. Attach for the whole worker lifetime.
		std::vector<uint8_t> data;
		{
			std::lock_guard<std::mutex> lock(mutex);
			for (auto &kv : cache) if (kv.first == gamePath.ToString()) data = kv.second;
		}
		if (data.empty()) {
		{
			// ISO/CSO games must go through ISOFileSystem over a
			// BlockDevice (the stock GameInfoCache pattern).
			// VirtualDiscFileSystem treats its base path as an
			// extracted-disc DIRECTORY, so listing an ISO file
			// through it always came back empty and no intro was
			// ever found. Extracted folders keep the virtual disc.
			SequentialHandleAllocator handles;
			std::unique_ptr<FileLoader> loader(ConstructFileLoader(gamePath));
			std::string bdError;
			std::shared_ptr<BlockDevice> bd;
			if (loader) bd.reset(ConstructBlockDevice(loader.get(), &bdError));
			std::unique_ptr<IFileSystem> umd;
			if (bd) {
				umd = std::make_unique<ISOFileSystem>(&handles, bd);
			} else {
				umd = std::make_unique<VirtualDiscFileSystem>(&handles, gamePath);
			}
			NOTICE_LOG(Log::System, "[HOME-VIDEO] game='%s' loader=%d blockDevice=%d bdError='%s'",
				gamePath.ToVisualString().c_str(), loader ? 1 : 0, bd ? 1 : 0, bdError.c_str());
			std::string pick; int pickScore = -1; int64_t pickSize = 0;
			std::string icon1;
			FindPmf(*umd, "/", 0, &pick, &pickScore, &pickSize, &icon1);
			// No big/named PMF (only a tiny generic clip): the
			// animated ICON1 is the better background.
			if (!icon1.empty() && pick != icon1 &&
					(pick.empty() || (pickScore <= 10 && pickSize < 2 * 1024 * 1024))) {
				pick = icon1; pickScore = 1;
			}
			NOTICE_LOG(Log::System, "[HOME-VIDEO] pick='%s' score=%d", pick.c_str(), pickScore);
			if (pick.empty() || !Alive(gen)) { if (Alive(gen)) MarkFailed(); return; }
			PSPFileInfo info = umd->GetFileInfo(pick);
			NOTICE_LOG(Log::System, "[HOME-VIDEO] pick exists=%d size=%lld",
				info.exists ? 1 : 0, (long long)info.size);
			if (!info.exists || info.size < 2048 || info.size > 96 * 1024 * 1024) { MarkFailed(); return; }
			int handle = umd->OpenFile(pick, FILEACCESS_READ);
			if (handle < 0) { MarkFailed(); return; }
			data.resize((size_t)info.size);
			size_t got = 0;
			while (got < data.size() && Alive(gen)) {
				size_t chunk = umd->ReadFile(handle, data.data() + got, (s64)(data.size() - got));
				if (chunk == 0) break;
				got += chunk;
			}
			umd->CloseFile(handle);
			data.resize(got);
			NOTICE_LOG(Log::System, "[HOME-VIDEO] read %zu/%lld magic=%.4s",
				got, (long long)info.size, got >= 4 ? (const char *)data.data() : "????");
			if (got < 2048 || std::memcmp(data.data(), "PSMF", 4) != 0) { MarkFailed(); return; }
		}
			if (!data.empty()) {
				std::lock_guard<std::mutex> lock(mutex);
				cache.erase(std::remove_if(cache.begin(), cache.end(),
					[&](const std::pair<std::string, std::vector<uint8_t>> &kv) { return kv.first == gamePath.ToString(); }), cache.end());
				cache.push_back({gamePath.ToString(), data});
				while (cache.size() > 3) cache.erase(cache.begin());
			}
		}
		if (!Alive(gen)) return;
		// Decode loop with restart-on-end (looping background).
		// Direct ffmpeg over the in-memory stream (skipping the
		// 2048-byte PSMF header, offset at +8): MediaEngine's
		// openContext failure path double-frees its IO context in
		// closeContext, which FC'd the app when a PMF would not
		// open (FlatOut INTROIPA, run #92). Here every failure
		// path frees exactly once and falls back to Waves.
		// The bundled old ffmpeg needs explicit registration, which
		// stock only does inside sceMpeg (in-game). At home nothing
		// had registered the demuxers/codecs yet, so
		// avformat_open_input always failed and Waves showed
		// (run #96). Register once here.
		static std::once_flag ffmpegOnce;
		std::call_once(ffmpegOnce, []() {
			avcodec_register_all();
			av_register_all();
		});
		int header = 2048;
		if (data.size() > 12) {
			int off = (int)((data[8] << 24) | (data[9] << 16) | (data[10] << 8) | data[11]);
			if (off >= 0 && off < (int)data.size()) header = off;
		}
		while (Alive(gen)) {
			bool anyFrame = false;
			struct MemIO { const uint8_t *data; size_t size; size_t pos; };
			MemIO mem{data.data() + header, data.size() - header, 0};
			auto readCb = [](void *opaque, uint8_t *buf, int bufSize) -> int {
				MemIO *m = (MemIO *)opaque;
				size_t left = m->size - m->pos;
				if (left == 0) return AVERROR_EOF;
				size_t n = std::min<size_t>(left, (size_t)bufSize);
				std::memcpy(buf, m->data + m->pos, n);
				m->pos += n;
				return (int)n;
			};
			auto seekCb = [](void *opaque, int64_t offset, int whence) -> int64_t {
				MemIO *m = (MemIO *)opaque;
				if (whence == AVSEEK_SIZE) return (int64_t)m->size;
				int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)m->pos : (int64_t)m->size;
				int64_t np = base + offset;
				if (np < 0 || np > (int64_t)m->size) return -1;
				m->pos = (size_t)np;
				return np;
			};
			uint8_t *ioBuf = (uint8_t *)av_malloc(64 * 1024);
			AVIOContext *io = ioBuf ? avio_alloc_context(ioBuf, 64 * 1024, 0, &mem, readCb, nullptr, seekCb) : nullptr;
			AVFormatContext *fmt = io ? avformat_alloc_context() : nullptr;
			if (fmt) fmt->pb = io;
			int openRes = fmt ? avformat_open_input(&fmt, nullptr, nullptr, nullptr) : -1;
			if (openRes != 0) {
				NOTICE_LOG(Log::System, "[HOME-VIDEO] avformat_open_input failed %d, Waves fallback", openRes);
				if (io) { av_freep(&io->buffer); av_freep(&io); }
				if (Alive(gen)) MarkFailed(); return;
			}
			AVCodecContext *codec = nullptr;
			SwsContext *sws = nullptr;
			AVFrame *frame = av_frame_alloc();
			AVFrame *rgb = av_frame_alloc();
			AVPacket *pkt = av_packet_alloc();
			std::vector<uint8_t> rgbBuf;
			int vstream = -1;
			if (avformat_find_stream_info(fmt, nullptr) >= 0) {
				vstream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
			}
			bool codecOwned = false;
			if (vstream >= 0) {
				// Bundled ffmpeg is the old API (run #94 RED: no
				// codecpar/send/receive, same guards as MediaEngine).
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(57, 33, 100)
				const AVCodec *dec = avcodec_find_decoder(fmt->streams[vstream]->codecpar->codec_id);
				codec = dec ? avcodec_alloc_context3(dec) : nullptr;
				codecOwned = codec != nullptr;
				if (codec && (avcodec_parameters_to_context(codec, fmt->streams[vstream]->codecpar) < 0 ||
						avcodec_open2(codec, dec, nullptr) < 0)) {
					avcodec_free_context(&codec);
				}
#else
				codec = fmt->streams[vstream]->codec;
				AVCodec *dec = codec ? avcodec_find_decoder(codec->codec_id) : nullptr;
				if (!dec || avcodec_open2(codec, dec, nullptr) < 0) {
					codec = nullptr;  // owned by fmt, freed on close
				}
#endif
			}
			NOTICE_LOG(Log::System, "[HOME-VIDEO] decode setup vstream=%d codec=%d %dx%d",
				vstream, codec ? 1 : 0, codec ? codec->width : 0, codec ? codec->height : 0);
			if (codec && frame && rgb && pkt) {
				double start = time_now_d();
				double firstPts = -1;
				auto processFrame = [&]() {
					int w = frame->width, hgt = frame->height;
					if (w <= 0 || hgt <= 0 || w > 1920 || hgt > 1080) return;
					if (!sws) {
						sws = sws_getContext(w, hgt, (AVPixelFormat)frame->format, w, hgt,
							AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
						rgbBuf.resize((size_t)w * hgt * 4);
						av_image_fill_arrays(rgb->data, rgb->linesize, rgbBuf.data(), AV_PIX_FMT_RGBA, w, hgt, 1);
					}
					if (!sws) return;
					sws_scale(sws, frame->data, frame->linesize, 0, hgt, rgb->data, rgb->linesize);
					// Old swscale can leave alpha 0 for YUV sources,
					// which would blend the video invisibly over
					// Waves. Force opaque.
					for (size_t i = 3; i < rgbBuf.size(); i += 4) rgbBuf[i] = 255;
					anyFrame = true;
					int64_t bestPts = av_frame_get_best_effort_timestamp(frame);
					double pts = bestPts == AV_NOPTS_VALUE ? -1 :
						bestPts * av_q2d(fmt->streams[vstream]->time_base);
					if (pts >= 0) {
						if (firstPts < 0) { firstPts = pts; start = time_now_d(); }
						// Real PTS pacing: sleep the FULL wait (the
						// old 50ms cap published frames early and
						// the video ran sped up), in small chunks
						// so a selection change cancels instantly.
						double wait = start + (pts - firstPts) - time_now_d();
						while (wait > 0.001 && Alive(gen)) {
							std::this_thread::sleep_for(std::chrono::duration<double>(std::min(wait, 0.01)));
							wait = start + (pts - firstPts) - time_now_d();
						}
					}
					if (!Alive(gen)) return;
					{
						// Swap buffers instead of copying 522KB per
						// frame; the old UI buffer becomes the next
						// decode target (capacity retained).
						std::lock_guard<std::mutex> lock(mutex);
						this->frame.swap(rgbBuf);
						frameW = w; frameH = hgt; frameSeq++;
					}
					if (rgbBuf.size() != (size_t)w * hgt * 4) {
						rgbBuf.resize((size_t)w * hgt * 4);
						av_image_fill_arrays(rgb->data, rgb->linesize, rgbBuf.data(), AV_PIX_FMT_RGBA, w, hgt, 1);
					}
				};
				bool eof = false;
				while (Alive(gen) && !eof) {
					int rr = av_read_frame(fmt, pkt);
					if (rr < 0) {
						eof = true;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 48, 101)
						avcodec_send_packet(codec, nullptr);
						while (avcodec_receive_frame(codec, frame) == 0) processFrame();
#else
						AVPacket empty;
						av_init_packet(&empty);
						empty.data = nullptr;
						empty.size = 0;
						int got = 0;
						do {
							got = 0;
							avcodec_decode_video2(codec, frame, &got, &empty);
							if (got) processFrame();
						} while (got && Alive(gen));
#endif
						break;
					}
					if (pkt->stream_index != vstream) { av_packet_unref(pkt); continue; }
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(57, 48, 101)
					avcodec_send_packet(codec, pkt);
					av_packet_unref(pkt);
					while (avcodec_receive_frame(codec, frame) == 0) {
						processFrame();
						if (!Alive(gen)) break;
					}
#else
					AVPacket tmp = *pkt;
					while (tmp.size > 0 && Alive(gen)) {
						int got = 0;
						int consumed = avcodec_decode_video2(codec, frame, &got, &tmp);
						if (consumed < 0) break;
						if (got) processFrame();
						if (consumed == 0) break;
						tmp.data += consumed;
						tmp.size -= consumed;
					}
					av_packet_unref(pkt);
#endif
				}
			}
			NOTICE_LOG(Log::System, "[HOME-VIDEO] decode anyFrame=%d", anyFrame ? 1 : 0);
			if (sws) sws_freeContext(sws);
			av_packet_free(&pkt);
			av_frame_free(&rgb);
			av_frame_free(&frame);
			if (codec && codecOwned) avcodec_free_context(&codec);
			avformat_close_input(&fmt);
			if (io) { av_freep(&io->buffer); av_freep(&io); }
			if (!anyFrame) { if (Alive(gen)) MarkFailed(); return; }
			// Loop: replay from the top.
		}
	}
	void MarkFailed() {
		std::lock_guard<std::mutex> lock(mutex);
		failed = true;
	}
};

}  // namespace

// Defined after HomeVideo so the delete sees the complete type.
XmbView::~XmbView() {
	if (homeVideo_) { delete (HomeVideo *)homeVideo_; homeVideo_ = nullptr; }
	if (videoTex_) { ((Draw::Texture *)videoTex_)->Release(); videoTex_ = nullptr; }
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
// layout reference: the lists are anchored left (~6% from the edge),
// rows reach to ~68%. The category bar rides on the header line (user
// directive): its icons sit level with the PPSSPP wordmark on the left
// and the clock/date on the right. The lists follow the bar up only a
// little (kListRaise, ~28 units — a modest raise, not the full
// distance), and both list anchors keep a hard floor below the bar's
// labels so nothing can ever reach into the bar/header zone.
// ---------------------------------------------------------------------------

float XmbView::BarCenterY() const {
	// Header line: the wordmark is drawn at bounds_.y + 10 and the
	// clock block (big time over small date) spans roughly
	// bounds_.y + 12 .. +78, so the line they share centres about
	// 46 units below the top edge. The tallest glyph (selected gear,
	// half-extent ~38) then starts at ~y + 8: no clipping at the top.
	return bounds_.y + 46.0f;
}

float XmbView::ListTop() const {
	// Raised by kListRaise now that the bar sits on the header line,
	// but never above the floor BarCenterY + 88: the bar's labels end
	// around BarCenterY + 80, so on short screens the raise shrinks
	// before a list could ever touch them.
	return std::max(bounds_.y + bounds_.h * 0.325f - kListRaise, BarCenterY() + 88.0f);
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
	float spacing = std::clamp(bounds_.w * 0.106f, 92.0f, 170.0f);
	// Now that the bar shares the header line, keep it clear of the
	// header elements on narrower screens: the title block (icon +
	// wordmark + watermark) ends ~340 units from the left edge and
	// the clock/date block reaches ~250 units in from the right.
	// Tighten the spacing before ever letting an outer icon (plus its
	// ~46-unit half-extent and margin) run into either block. On wide
	// screens this guard does not engage and the spacing is unchanged.
	float avail = std::min(AnchorX() - (bounds_.x + 340.0f),
		(bounds_.x2() - 250.0f) - AnchorX());
	spacing = std::min(spacing, std::max(56.0f, (avail - 46.0f) * 0.5f));
	return spacing;
}

float XmbView::DrillTop() const {
	// Everything drill-related (items column, receded pages column,
	// the divider between them) starts below the category bar. The
	// drill follows the lists' modest raise exactly: the second term
	// is the anchor this function had when the bar sat in the upper
	// zone (old BarCenterY + 88), shifted up by the same kListRaise,
	// so the drill top moves up by precisely that amount on every
	// screen — and ListTop()'s own floor (BarCenterY + 88, below the
	// raised bar's labels) still bounds it from above.
	return std::max(ListTop(), bounds_.y + std::max(96.0f, bounds_.h * 0.20f) + 88.0f - kListRaise);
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
			loading.label = mm->T("Loading\xe2\x80\xa6", "Loading\xe2\x80\xa6");
			rows.push_back(loading);
		} else {
			BuildGameRowsFromListing();
		}
		break;
	case XmbCategory::Browse: {
		Row browse;
		browse.kind = Row::Kind::Action;
		browse.id = ACT_BROWSE_FOLDER;
		browse.icon = RowIcon::Folder;
		browse.label = mm->T("Browse Folder", "Browse folder...");
		rows.push_back(browse);
		Row home;
		home.kind = Row::Kind::Action;
		home.id = ACT_HOME_FOLDER;
		home.icon = RowIcon::Home;
		home.label = mm->T("Home Folder", "Home folder");
		rows.push_back(home);
		Row storage;
		storage.kind = Row::Kind::Action;
		storage.id = ACT_SWITCH_STORAGE;
		storage.icon = RowIcon::Storage;
		storage.label = mm->T("Switch Storage", "Switch storage");
		storage.enabled = !System_GetPropertyStringVec(SYSPROP_ADDITIONAL_STORAGE_DIRS).empty();
		rows.push_back(storage);
		Row refresh;
		refresh.kind = Row::Kind::Action;
		refresh.id = ACT_REFRESH;
		refresh.icon = RowIcon::Refresh;
		refresh.label = mm->T("Refresh", "Refresh");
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
		search.icon = RowIcon::Search;
		search.label = GetI18NCategory(I18NCat::MAINSETTINGS)->T("Search");
		rows.push_back(search);
		for (size_t i = 0; i < pageDefs_.size(); i++) {
			Row page;
			page.kind = Row::Kind::Page;
			page.id = (int)i;
			page.icon = pageDefs_[i].icon;
			page.label = GetI18NCategory(I18NCat::MAINSETTINGS)->T(pageDefs_[i].titleKey);
			rows.push_back(page);
		}
		break;
	}
	case XmbCategory::About: {
		Row version;
		version.kind = Row::Kind::Info;
		version.icon = RowIcon::Tag;
		version.label = mm->T("Version", "Version");
		version.value = kForkVersion;
		rows.push_back(version);
		Row about;
		about.kind = Row::Kind::Action;
		about.id = ACT_ABOUT_SCREEN;
		about.icon = RowIcon::Info;
		about.label = mm->T("About PPSSPP");
		rows.push_back(about);
		// No separate Kredit / Lisensi rows (REQ 13): all three used
		// to open the same stock credits screen, so only
		// "Tentang PPSSPP" stays - one row per function.
		// www.ppsspp.org moved to the More tab (no duplicates).
		break;
	}
	case XmbCategory::More: {
		// Two groups of four, in preview order: CryOfAbyssTEAM
		// (rows 0-3, left column), then PPSSPP Original (rows
		// 4-7, right column). DrawMore renders the grid; these
		// rows carry labels, selection and activation.
		struct MoreDef { int id; const char *label; };
		const MoreDef defs[8] = {
			{ ACT_REQUEST_UI, nullptr },  // Label below (translated).
			{ ACT_MORE_YOUTUBE, "YouTube" },
			{ ACT_MORE_TELEGRAM, "Telegram" },
			{ ACT_MORE_SOCIABUZZ, "Sociabuzz" },
			{ ACT_MORE_FORUMS, "PPSSPP Forums" },
			{ ACT_MORE_DISCORD, "Discord" },
			{ ACT_MORE_X, "@PPSSPP_emu" },
			{ ACT_MORE_ORG_SITE, "www.ppsspp.org" },
		};
		for (const MoreDef &def : defs) {
			Row row;
			row.kind = Row::Kind::Action;
			row.id = def.id;
			row.label = def.label ? def.label
				: std::string(mm->T("Request Layout 2 Khusus", "Request Layout 2 Khusus"));
			rows.push_back(row);
		}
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
		info.label = GetI18NCategory(I18NCat::MAINMENU)->T("No games played yet", "No games played yet.");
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
		info.label = GetI18NCategory(I18NCat::MAINMENU)->T("No games in this folder", "No games in this folder.");
		rows.push_back(info);
	}

	// The fork's Download row lives at the end of the Game list.
	// (Request Layout 2 Khusus moved to the More tab.)
	Row download;
	download.kind = Row::Kind::Action;
	download.id = ACT_DOWNLOAD_GAME;
	download.icon = RowIcon::Download;
	download.label = GetI18NCategory(I18NCat::MAINMENU)->T("Download game");
	rows.push_back(download);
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
	if (category != (int)XmbCategory::Recent) {
		// PIC1 is Terbaru-only: clear its state outright on leaving,
		// no blur-out tail that can linger over Game/Pengaturan
		// (device report: bright PIC1 stuck across categories).
		pic1BgPath_.clear();
		pic1BgFrom_ = pic1BgTo_ = 0.0f;
		pic1BgAnimStart_ = 0.0;
	}
	suppressFollow_[category] = false;
	moreFocusVisible_ = false;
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
		// Cari never leaves the XMB (REQ 14): it drills in place like
		// a settings page, with its own search bar and results. The
		// full settings screen - a duplicate of this very list - is
		// no longer opened from here.
		EnterSearchPage();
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
	case ACT_MORE_YOUTUBE:
	case ACT_MORE_TELEGRAM:
	case ACT_MORE_SOCIABUZZ:
	case ACT_MORE_FORUMS:
	case ACT_MORE_DISCORD:
	case ACT_MORE_X:
	case ACT_MORE_ORG_SITE: {
		// More links open in the browser, through the same
		// System_LaunchUrl path the stock screens use. Guarded:
		// no browser (SYSPROP_CAN_LAUNCH_URL false) shows a notice
		// instead of a dead tap, and on Android the Java side
		// already catches ActivityNotFoundException, so a missing
		// browser can never crash the home.
		const char *url = nullptr;
		switch (row.id) {
		case ACT_MORE_YOUTUBE: url = "https://youtube.com/@cry_of_abyss"; break;
		case ACT_MORE_TELEGRAM: url = "https://t.me/+zZhBrv_3lrM5MmY1"; break;
		case ACT_MORE_SOCIABUZZ: url = "https://sociabuzz.com/cryofabyss_team"; break;
		case ACT_MORE_FORUMS: url = "https://forums.ppsspp.org"; break;
		case ACT_MORE_DISCORD: url = "https://discord.gg/5NJB6dD"; break;
		case ACT_MORE_X: url = "https://x.com/PPSSPP_emu"; break;
		default: url = "https://www.ppsspp.org"; break;
		}
		if (System_GetPropertyBool(SYSPROP_CAN_LAUNCH_URL)) {
			System_LaunchUrl(LaunchUrlType::BROWSER_URL, url);
		} else {
			g_OSD.Show(OSDType::MESSAGE_WARNING, "Tidak ada browser untuk membuka link ini.");
		}
		break;
	}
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
	if (pageStack_.size() == 1 && InSearchDrill()) {
		// Back out of a page a search result's Link opened: the Cari
		// drill is the base (it has no pageStack_ entry of its own),
		// so rebuild it - query and results intact, since the query
		// lives in the shared state.
		ClearSettingsViews();
		pageStack_.pop_back();
		BuildSearchViews();
		return;
	}
	if (InSearchDrill()) {
		// Leaving Cari for the pages list: the next entry starts with
		// a fresh field, and the forced device keyboard drops here
		// (Update's tracking would catch it a frame later anyway).
		state_->searchQuery.clear();
		if (searchKeyboardForced_) {
			System_SetSoftKeyboardForced(false, false);
			searchKeyboardForced_ = false;
		}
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

// ---------------------------------------------------------------------------
// The Cari drill (REQ 14): an XMB-native search page. It drills exactly
// like a settings page - the pages column recedes with "Cari >" marked,
// the divider appears, the items column holds a search bar over a
// results area - and it never opens the full settings screen, which
// duplicates this whole list.
// ---------------------------------------------------------------------------

void XmbView::EnterSearchPage(bool instant) {
	if (!systemStateRead_) {
		// The index covers the General and System pages too, whose
		// builders read this state.
		ReadSystemPageState(&systemState_);
		systemStateRead_ = true;
	}
	ClearSettingsViews();
	pageStack_.clear();
	state_->settingsPage = kSearchPageIndex;
	state_->settingsTouched = true;
	BuildSearchViews();
	settingsScroll_->SetVisibility(UI::V_VISIBLE);
	double now = time_now_d();
	drillAnimFrom_ = instant ? 1.0f : TweenValue(drillAnimFrom_, drillAnimTo_, drillAnimStart_, now);
	drillAnimTo_ = 1.0f;
	drillAnimStart_ = instant ? 0.0 : now;
}

void XmbView::BuildSearchViews() {
	// The search bar is built once per entry and never rebuilt while
	// typing: the stock search's live-rebuild pattern
	// (SettingsPagesDialogScreen::RefreshCurrentTabContents) exists
	// because recreating the field would destroy its focus and the
	// device keyboard with it. Only the results below it rebuild,
	// per keystroke.
	auto se = GetI18NCategory(I18NCat::SEARCH);
	searchField_ = settingsContents_->Add(new UI::TextEdit(state_->searchQuery, se->T("Find settings"), se->T("Find settings"),
		new UI::LinearLayoutParams(UI::FILL_PARENT, UI::ITEM_HEIGHT)));
	searchField_->SetMaxLen(64);
	searchField_->OnTextChange.Add([this](UI::EventParams &) {
		state_->searchQuery = searchField_->GetText();
		RebuildSearchResults();
	});
	searchResults_ = settingsContents_->Add(new UI::LinearLayout(ORIENT_VERTICAL,
		new UI::LinearLayoutParams(UI::FILL_PARENT, UI::WRAP_CONTENT)));
	RebuildSearchResults();
	settingsViewsBuilt_ = true;
	focusPending_ = true;
}

void XmbView::RebuildSearchResults() {
	if (!searchResults_) {
		return;
	}
	searchResults_->Clear();

	// The query as typed, stripped the way the stock search strips
	// it when applying. While it's empty, the results area stays
	// empty: results only appear once typing starts.
	std::string query(StripSpaces(state_->searchQuery));
	if (query.empty()) {
		return;
	}

	// The searchable set: the same stock page builders the settings
	// screen's tabs use - the XMB's pages, plus Tools, which has no
	// row in the XMB's pages list and used to be
	// reachable only through the full settings screen Cari must no
	// longer open. VR is skipped, like the stock screen skips it on
	// non-VR devices.
	struct SearchPageDef {
		I18NCat cat;
		std::function<void(SettingsPage *)> build;
	};
	std::vector<SearchPageDef> defs;
	for (const SettingsPageDef &def : pageDefs_) {
		defs.push_back(SearchPageDef{ def.pageCat, def.build });
	}
	defs.push_back(SearchPageDef{ I18NCat::MAINSETTINGS, [](SettingsPage *p) { BuildToolsSettings(p); } });

	struct Match {
		std::string name;    // The shown (translated) label.
		bool prefix = false; // The name starts with the query.
		SettingItem item;    // A copy; its view is created from it below.
		I18NCat pageCat = I18NCat::NONE;
	};
	std::vector<Match> matches;
	// Recurse into Link subpages (depth-limited): rows like UI
	// background animation live under General > User interface, and
	// a top-level-only scan never found them ("animasi"/"latar"
	// returned nothing on device).
	std::function<void(SettingsPage &, I18NCat, int)> collect = [&](SettingsPage &model, I18NCat cat, int depth) {
		bool sectionMatches = false;
		for (const SettingItem &item : model.Items()) {
			if (item.type == SettingType::Header) {
				sectionMatches = SearchTextMatches(item.text, cat, query);
				continue;
			}
			if (item.type == SettingType::Description || !item.visible) {
				continue;
			}
			if (item.restoresDefaults) {
				continue;
			}
			if (item.linkBuild && depth < 2) {
				SettingsPage sub(item.linkCat != I18NCat::NONE ? item.linkCat : cat, this);
				item.linkBuild(&sub);
				collect(sub, item.linkCat != I18NCat::NONE ? item.linkCat : cat, depth + 1);
			}
			bool isMatch = sectionMatches || SearchTextMatches(item.text, cat, query) ||
				(!item.hint.empty() && SearchTextMatches(item.hint, cat, query));
			if (!isMatch) {
				continue;
			}
			Match match;
			match.name = !item.searchLabel.empty() ? item.searchLabel : std::string(item.text.Translate(cat));
			if (match.name.empty()) {
				continue;
			}
			match.prefix = startsWithNoCase(match.name, query) || startsWithNoCase(item.text.English(), query);
			match.item = item;
			match.pageCat = cat;
			matches.push_back(std::move(match));
		}
	};
	for (const SearchPageDef &def : defs) {
		SettingsPage model(def.cat, this);
		def.build(&model);
		collect(model, def.cat, 0);
	}

	// Prefix matches first ("sesuai huruf pertama dulu"), then the
	// other contains-matches; alphabetical within each group.
	auto lower = [](const std::string &s) {
		std::string out = s;
		for (char &c : out) {
			c = (char)std::tolower((unsigned char)c);
		}
		return out;
	};
	// "latar" search: Hapus latar UI (back to default) first, then
	// Animasi latar, then Transparan - the order the user expects.
	auto latarRank = [](const Match &m) {
		std::string e(m.item.text.English());
		if (e.rfind("Clear UI background", 0) == 0 || e.rfind("Set UI background", 0) == 0) return 0;
		if (e == "UI background animation") return 1;
		if (e == "Transparent UI background") return 2;
		return 3;
	};
	std::stable_sort(matches.begin(), matches.end(), [&](const Match &a, const Match &b) {
		int ra = latarRank(a), rb = latarRank(b);
		if (ra != rb) {
			return ra < rb;
		}
		if (a.prefix != b.prefix) {
			return a.prefix;
		}
		return lower(a.name) < lower(b.name);
	});

	if (matches.empty()) {
		auto se = GetI18NCategory(I18NCat::SEARCH);
		std::string message(se->T("No settings matched '%1'"));
		ReplaceAll(message, "%1", query);
		searchResults_->Add(new UI::TextView(message, new UI::LinearLayoutParams(UI::Margins(20, 5))));
		return;
	}

	// Each result is the setting's own view, created from a copy of
	// its item on a page of its own (SettingsPage::AddItem) - so
	// tapping it opens the same editor it opens on its home page,
	// and the change persists like a normal edit. The views live in
	// this column, which an editor popup leaves untouched, so
	// closing the editor lands back here with query and results
	// intact. Result rows show just the item's name: the item views
	// have no slot for their home page's name.
	for (const Match &match : matches) {
		SettingsPage single(match.pageCat, this);
		single.AddItem(match.item);
		std::vector<UI::View *> views;
		CreateSettingViews(single, searchResults_, screenManager_, &views);
		if (match.item.type == SettingType::Link && !views.empty() && views[0]) {
			// Like RebuildSettingsViews: the screen showing the page
			// wires Link clicks. A link result opens its target (the
			// touch-control editor's page and friends) as a drill
			// sub-page, exactly as on its home page.
			if (auto *choice = dynamic_cast<UI::Choice *>(views[0])) {
				auto build = match.item.linkBuild;
				I18NCat cat = match.item.linkCat;
				I18NCat textCat = cat != I18NCat::NONE ? cat : match.pageCat;
				std::string title(match.item.text.Translate(textCat));
				choice->OnClick.Add([this, build, cat, title](UI::EventParams &) {
					PushSettingsPage(build, cat, title);
				});
			}
		}
	}
	FlattenSettingsViews(searchResults_);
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

	// In the drill-down the settings cards render flat - see
	// FlattenSettingsViews.
	FlattenSettingsViews(settingsContents_);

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
}

// PPSSPP Classic: in the drill-down the settings cards render flat
// ("hapus bingkai" - the user's prescription). Opting every group in
// as a menu group makes its items draw text-only via the framework's
// menu-text treatment (no fills, the XMB's sink + glow press
// language), its section header a plain heading over its divider
// line, and its info rows fill-free; framed description boxes lose
// their frame. The rows sit directly on the Waves background, like
// the XMB's own lists. The full settings screen hosts the same pages
// without opting in, so it keeps the stock cards untouched.
void XmbView::FlattenSettingsViews(UI::ViewGroup *root) {
	for (int i = 0; i < root->GetNumSubviews(); i++) {
		UI::View *v = root->GetViewByIndex(i);
		if (auto *choiceGroup = dynamic_cast<UI::ChoiceGroup *>(v)) {
			choiceGroup->SetMenuTextEnabled(true);
		}
		if (auto *textView = dynamic_cast<UI::TextView *>(v)) {
			textView->SetFrame(false);
		}
		if (auto *sub = dynamic_cast<UI::ViewGroup *>(v)) {
			FlattenSettingsViews(sub);
		}
	}
}

void XmbView::ClearSettingsViews() {
	if (settingsContents_) {
		// Destroy the views before any page they reference goes away.
		settingsContents_->Clear();
	}
	// The Cari drill's bar and results die with the contents.
	searchField_ = nullptr;
	searchResults_ = nullptr;
	settingsViewsBuilt_ = false;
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

	// Mirror the stock settings search: while the Cari field has
	// focus, the device keyboard is forced up for it; the force
	// drops the moment focus leaves the field or the drill closes.
	if (InSearchDrill() && searchField_ && searchField_->HasFocus()) {
		if (!searchKeyboardForced_) {
			System_SetSoftKeyboardForced(true, false);
			searchKeyboardForced_ = true;
		}
	} else if (searchKeyboardForced_) {
		System_SetSoftKeyboardForced(false, false);
		searchKeyboardForced_ = false;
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
	// Position the settings column by hand: AnchorLayout would place
	// it from its anchor params, but the column must track the drill
	// animation (slide in from the right with a slight rise). Its
	// measured size is already the panel size (see Measure), so this
	// lays the content out at the panel's real width.
	if (settingsScroll_) {
		settingsScroll_->SetBounds(SettingsPanelBounds());
		settingsScroll_->Layout();
	}
}

void XmbView::Measure(const UIContext &dc, UI::MeasureSpec horiz, UI::MeasureSpec vert) {
	UI::AnchorLayout::Measure(dc, horiz, vert);

	// The settings column must be measured at its panel size, not at
	// the size its anchor params imply. The framework runs a full
	// measure + layout pass every frame (UIScreen::render ->
	// LayoutViewHierarchy), and AnchorLayout measures the column
	// from its full-bleed anchor params (0,0,0,0) - at full screen
	// width. The stock settings items then lay out at that width
	// inside the much narrower panel, which pushes their
	// right-aligned values off the screen's right edge: the
	// persistent "kepotong" from the user's screenshots. The old
	// Draw-time re-measure could never hold against this: the very
	// next frame's pass re-measured the column at full width again,
	// while the panel bounds themselves no longer changed, so its
	// change-guard never fired.
	// Owning the measure instead: after the stock pass, measure the
	// column once more at the panel bounds. Every frame's Layout
	// then works from the bounded measured size - at rest, at any
	// scroll position, and at every point of the drill animation -
	// so every row and every right-aligned value stays inside the
	// screen with the panel's right margin to spare.
	if (settingsScroll_ && settingsScroll_->GetVisibility() != UI::V_GONE) {
		Bounds b = SettingsPanelBounds();
		if (b.w > 0.0f && b.h > 0.0f) {
			settingsScroll_->Measure(dc, UI::MeasureSpec(UI::EXACTLY, b.w), UI::MeasureSpec(UI::EXACTLY, b.h));
		}
	}
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void XmbView::Draw(UIContext &dc) {
	double now = time_now_d();
	// The Terbaru PIC1 background goes under everything else the
	// view draws (it covers the stock animated background, which a
	// separate BackgroundScreen painted underneath this screen).
	DrawPic1Background(dc, now);
	DrawHeader(dc);
	const bool isMore = state_->category == (int)XmbCategory::More;
	if (IsPs5Home()) {
		DrawPs5Home(dc, now);
	} else if (isMore) {
		DrawMore(dc, now);
	} else {
		DrawList(dc, now);
	}
	// More matches the preview exactly: no exit door, no folder
	// path - just the two link groups on the Waves background.
	// (Terbaru/Game and every other category are untouched.)
	if (!isMore) {
		DrawExitDoor(dc);
	}

	// Current folder path, small at bottom-left.
	const UI::Theme &theme = dc.GetTheme();
	if (!IsPs5Home() && !isMore) dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Tiny), g_Config.currentDirectory.ToVisualString(),
		bounds_.x + 14.0f, bounds_.y2() - 10.0f, theme.infoStyle.fgColor, ALIGN_BOTTOMLEFT);

	// The settings items column (a real view subtree) draws on top.
	// It was measured at its panel size in Measure(), above.
	UI::AnchorLayout::Draw(dc);
}

float XmbView::Pic1BgProgress(double now) const {
	if (pic1BgAnimStart_ <= 0.0) {
		return pic1BgTo_;
	}
	float t = (float)((now - pic1BgAnimStart_) / kPic1AnimSeconds);
	if (t >= 1.0f) {
		return pic1BgTo_;
	}
	if (t <= 0.0f) {
		return pic1BgFrom_;
	}
	return pic1BgFrom_ + (pic1BgTo_ - pic1BgFrom_) * EaseOutCubic(t);
}

void XmbView::SetPic1BgTarget(float to, double now) {
	pic1BgFrom_ = Pic1BgProgress(now);
	pic1BgTo_ = to;
	pic1BgAnimStart_ = now;
}

// Terbaru only: while a game row is selected there, its PIC1 is the
// fullscreen background. It enters blurred and sharpens as it fades
// in (and blurs back out on the way away), over the stock background
// the BackgroundScreen paints underneath this screen - which is what
// shows again whenever no PIC1 is on screen: another category, no
// game selected, a game without a PIC1, or one still loading.
bool XmbView::IsPs5Home() const {
	return state_->category == (int)XmbCategory::Recent ||
		state_->category == (int)XmbCategory::Games;
}

// Intro-video background for the PS5 home: the selected game's
// INTRO/MENU PMF plays muted fullscreen. A game with no video
// falls back to its PIC1 image fullscreen in Terbaru only (user
// order 2026-12-27, "gambar aja seperti dulu"); in Game it leaves
// the stock Waves background. Frames arrive from the decoder
// thread; this only uploads when a new frame landed.
void XmbView::DrawPic1Background(UIContext &dc, double now) {
	(void)now;
	if (!IsPs5Home()) {
		if (homeVideo_) ((HomeVideo *)homeVideo_)->Request(Path());
		return;
	}
	int cat = state_->category;
	int sel = state_->rowSel[cat];
	Path desired;
	if (sel >= 0 && sel < (int)rows_[cat].size() && rows_[cat][sel].kind == Row::Kind::Game) {
		desired = rows_[cat][sel].gamePath;
	}
	if (!homeVideo_) homeVideo_ = new HomeVideo();
	HomeVideo *video = (HomeVideo *)homeVideo_;
	if (video->Request(desired)) videoTexSeq_ = 0;  // drop previous game's frame at once
	std::vector<uint8_t> frame;
	int fw = 0, fh = 0;
	uint64_t seq = 0;
	bool videoFailed = false;
	{
		std::lock_guard<std::mutex> lock(video->mutex);
		videoFailed = video->failed;
		if (video->frameSeq != videoTexSeq_ && !video->frame.empty()) {
			frame.swap(video->frame);  // no 522KB copy per UI frame
			fw = video->frameW; fh = video->frameH; seq = video->frameSeq;
		}
	}
	if (!frame.empty()) {
		Draw::Texture *tex = (Draw::Texture *)videoTex_;
		if (!tex || videoTexW_ != fw || videoTexH_ != fh) {
			if (tex) tex->Release();
			Draw::TextureDesc desc{};
			desc.type = Draw::TextureType::LINEAR2D;
			desc.format = Draw::DataFormat::R8G8B8A8_UNORM;
			desc.width = fw; desc.height = fh; desc.depth = 1;
			desc.mipLevels = 1; desc.generateMips = false;
			desc.swizzle = Draw::TextureSwizzle::DEFAULT;
			desc.tag = "HomeIntroVideo";
			tex = dc.GetDrawContext()->CreateTexture(desc);
			videoTex_ = tex; videoTexW_ = fw; videoTexH_ = fh;
		}
		if (tex) {
			const uint8_t *data = frame.data();
			dc.GetDrawContext()->UpdateTextureLevels(tex, &data, nullptr, 1);
			videoTexSeq_ = seq;
		}
	}
	Draw::Texture *tex = (Draw::Texture *)videoTex_;
	if (!tex || videoTexSeq_ == 0) {
		// No video for this game (worker gave up): Terbaru falls
		// back to the PIC1 image fullscreen like before; Game
		// keeps the Waves default underneath.
		if (cat == (int)XmbCategory::Recent && videoFailed && !desired.ToString().empty()) {
			std::shared_ptr<GameInfo> ginfo = g_gameInfoCache->GetInfo(
				dc.GetDrawContext(), desired, GameInfoFlags::PIC1);
			if (ginfo && ginfo->Ready(GameInfoFlags::PIC1) && ginfo->pic1.texture) {
				Draw::Texture *pic = ginfo->pic1.texture;
				float tw = (float)pic->Width(), th = (float)pic->Height();
				if (tw > 0 && th > 0) {
					const Bounds screen = dc.GetBounds();
					float aspect = tw / th;
					float w = screen.w, h = screen.h;
					if (aspect > screen.AspectRatio()) w = screen.h * aspect;
					else h = screen.w / aspect;
					Bounds b = Bounds::FromCenterWH(screen.centerX(), screen.centerY(), w, h);
					dc.Draw()->Flush();
					dc.GetDrawContext()->BindTexture(0, pic);
					dc.Draw()->DrawTexRect(b, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFD8D8D8);
					dc.Draw()->Flush();
					dc.RebindTexture();
				}
			}
		}
		return;
	}
	// Fullscreen cover-crop, edge to edge, slight dim for legibility.
	const Bounds screen = dc.GetBounds();
	float aspect = (float)videoTexW_ / (float)std::max(1, videoTexH_);
	float w = screen.w, h = screen.h;
	if (aspect > screen.AspectRatio()) w = screen.h * aspect;
	else h = screen.w / aspect;
	Bounds b = Bounds::FromCenterWH(screen.centerX(), screen.centerY(), w, h);
	dc.Draw()->Flush();
	dc.GetDrawContext()->BindTexture(0, tex);
	dc.Draw()->DrawTexRect(b, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFD8D8D8);
	dc.Draw()->Flush();
	dc.RebindTexture();
}

// PS5-style top bar, no panels: Terbaru + Game + More top-left; search,
// settings gear (opens the modern settings), small PPSSPP icon and
// clock top-right, in that order.
void XmbView::DrawHeader(UIContext &dc) {
	const UI::Theme &theme = dc.GetTheme();
	auto mm = GetI18NCategory(I18NCat::MAINMENU);
	float y = bounds_.y + 34.0f;
	float x = bounds_.x + 48.0f;
	// Terbaru / Game keep their exact paten positions and active
	// style (white). More follows after Game with the same gap;
	// active More is ice-blue with a dot under it (preview).
	const std::string_view tabs[3] = {mm->T("Recent"), mm->T("Games"), "More"};
	const int tabCats[3] = {(int)XmbCategory::Recent, (int)XmbCategory::Games, (int)XmbCategory::More};
	for (int i = 0; i < 3; i++) {
		bool active = state_->category == tabCats[i];
		bool isMoreTab = tabCats[i] == (int)XmbCategory::More;
		const FontStyle *style = UI::GetTextStyle(dc, UI::TextSize::Normal);
		uint32_t color = active ? (isMoreTab ? kIceColor : 0xFFFFFFFF)
			: ScaleAlpha(theme.infoStyle.fgColor, 0.85f);
		dc.DrawText(*style, tabs[i], x, y, color, ALIGN_VCENTER | ALIGN_LEFT);
		float tw = 0, th = 0; dc.MeasureText(*style, 1.0f, 1.0f, std::string(tabs[i]), &tw, &th);
		if (active && isMoreTab) {
			dc.Draw()->DrawRoundRect(Bounds(x + tw * 0.5f - 3.0f, y + 17.0f, 6.0f, 6.0f), 3.0f, kIceColor, RoundRectStyle::Filled);
		}
		x += tw + 44.0f;
	}
	// Clock far right.
	std::time_t t = std::time(nullptr);
	std::tm tmv{};
#ifdef _WIN32
	localtime_s(&tmv, &t);
#else
	localtime_r(&t, &tmv);
#endif
	char timeBuf[8];
	std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Normal), timeBuf, bounds_.x2() - 40.0f, y,
		theme.itemStyle.fgColor, ALIGN_VCENTER | ALIGN_RIGHT);
	float clockW = 0, clockH = 0; dc.MeasureText(*UI::GetTextStyle(dc, UI::TextSize::Normal), 1.0f, 1.0f, timeBuf, &clockW, &clockH);
	float iconX = bounds_.x2() - 40.0f - clockW - 36.0f;
	// Small PPSSPP icon.
	const AtlasImage *iconImg = dc.Draw()->GetAtlas()->getImage(ImageID("I_ICON"));
	if (iconImg && iconImg->h > 0) {
		float scale = 30.0f / iconImg->h;
		dc.Draw()->DrawImage(ImageID("I_ICON"), iconX, y, scale, 0xFFFFFFFF, ALIGN_CENTER);
	}
	iconX -= 52.0f;
	// Settings gear: Lucide settings glyph (existing category icon).
	DrawCategoryIcon(dc, (int)XmbCategory::Settings, iconX, y, 0.62f, 0xFFFFFFFF);
	iconX -= 52.0f;
	// Search: Lucide magnifier.
	// Lucide "search": circle (cx 11, cy 11, r 8) + handle line
	// (21,21)-(16.65,16.65), scaled to a 28dp box. No slash
	// through the circle.
	dc.Draw()->DrawRoundRect(Bounds(iconX - 12.0f, y - 12.0f, 19.0f, 19.0f), 9.5f, 0xFFFFFFFF, RoundRectStyle::OutlineMedium);
	DrawThickLine(dc, iconX + 5.0f, y + 5.0f, iconX + 13.0f, y + 13.0f, 2.2f, 0xFFFFFFFF);
}

void XmbView::DrawCategoryBar(UIContext &dc, double now) {
	const UI::Theme &theme = dc.GetTheme();
	auto mm = GetI18NCategory(I18NCat::MAINMENU);
	const std::string_view labels[XMB_CATEGORY_COUNT] = {
		mm->T("Recent"),
		mm->T("Games"),
		mm->T("BrowseLabel", "Browse"),
		GetI18NCategory(I18NCat::MAINSETTINGS)->T("Settings", "Settings"),
		mm->T("About", "About"),
		"More",
	};
	float animCat = TweenValue(catAnimFrom_, (float)state_->category, catAnimStart_, now);
	float cy = BarCenterY();
	float spacing = IconSpacing();
	for (int i = 0; i < XMB_CATEGORY_COUNT; i++) {
		float cx = AnchorX() + (i - 2) * spacing;
		float dist = std::min(std::fabs((float)i - animCat), 1.0f);
		float scale = 1.0f - 0.22f * dist;
		uint32_t color = BlendColor(theme.itemStyle.fgColor, theme.infoStyle.fgColor, dist * 0.85f);
		// Icons sit in the spec accent when selected, dimming toward
		// muted with distance; labels keep the off-white -> muted ramp.
		uint32_t iconColor = BlendColor(kIceColor, theme.infoStyle.fgColor, dist * 0.85f);
		if (dist < 0.5f) {
			// Active category: NO panel/card (user order) - ice
			// icon + label + small dot under the label only.
			color = BlendColor(kIceColor, color, dist * 2.0f);
		}
		DrawCategoryIcon(dc, i, cx, cy, scale, iconColor);
		const FontStyle *style = UI::GetTextStyle(dc, dist < 0.5f ? UI::TextSize::Normal : UI::TextSize::Small);
		float labelY = cy + 26.0f * scale + 10.0f;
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
		if (dist < 0.5f) {
			uint32_t dot = ScaleAlpha(kIceColor, 1.0f - dist * 2.0f);
			dc.Draw()->DrawRoundRect(Bounds(cx - 3.0f, labelY + 30.0f, 6.0f, 6.0f), 3.0f, dot, RoundRectStyle::Filled);
		}
	}
}


// PS5-style home: cover row under the top bar. The selector point is
// fixed and invisible; covers slide through it and enlarge as they
// pass, clipped to the row area so an enlarged cover can never cover
// the top buttons. Tap a cover = select only; Mainkan launches.
void XmbView::DrawPs5Home(UIContext &dc, double now) {
	int cat = state_->category;
	const std::vector<Row> &rows = rows_[cat];
	int sel = std::clamp(state_->rowSel[cat], 0, std::max(0, (int)rows.size() - 1));
	// Wall-clock tween of the row position toward the selection:
	// frame-rate independent, smooth at any refresh rate.
	float &pos = coverPos_[cat];
	if (pos < 0.0f) pos = (float)sel;
	// Wall-clock exponential settle, frame-rate independent. The last
	// draw time lives in coverAnimStart_ (per view, not static, so a
	// recreated screen or category switch cannot inherit a stale
	// timestamp) and dt is capped at 1/30 s so returning from another
	// screen never jumps half the distance in one frame. While the
	// finger is dragging the row it owns pos outright: easing toward
	// the rounded selection mid-drag fought the finger (jitter).
	double drawDt = coverAnimStart_ > 0.0 ? std::min(now - coverAnimStart_, 1.0 / 30.0) : 0.016;
	coverAnimStart_ = now;
	bool dragging = pressRow_ >= 0 && pressCategory_ == cat && dragScrolling_;
	if (!dragging) {
		float step = 1.0f - std::exp(-14.0f * (float)drawDt);
		pos += ((float)sel - pos) * step;
		if (std::fabs((float)sel - pos) < 0.001f) pos = (float)sel;
	}

	const float marginX = bounds_.x + 48.0f;
	const float rowTop = bounds_.y + 64.0f;       // below top bar, hard clip
	const float coverW = 126.0f, coverH = 70.0f, pitch = 144.0f;  // ICON0 original 144x80 aspect
	const float slotCx = marginX + coverW * 0.5f + pitch;  // fixed point
	dc.PushScissor(Bounds(bounds_.x, rowTop, bounds_.w, coverH * 1.32f));
	for (size_t i = 0; i < rows.size(); i++) {
		if (rows[i].kind != Row::Kind::Game) continue;
		float cx = slotCx + ((float)i - pos) * pitch;
		if (cx < bounds_.x - pitch || cx > bounds_.x2() + pitch) continue;
		float dist = std::min(1.0f, std::fabs(cx - slotCx) / pitch);
		float scale = 1.30f - 0.30f * dist;  // enlarges passing the point
		float w = coverW * scale, h = coverH * scale;
		// Bottom-aligned inside the clip: growth goes up only to
		// rowTop, never over the top buttons.
		Bounds cover(cx - w * 0.5f, rowTop + coverH * 1.30f - h, w, h);
		std::shared_ptr<GameInfo> ginfo = g_gameInfoCache->GetInfo(dc.GetDrawContext(), rows[i].gamePath, GameInfoFlags::PARAM_SFO | GameInfoFlags::ICON);
		bool drew = false;
		if (ginfo && ginfo->Ready(GameInfoFlags::ICON) && ginfo->icon.texture) {
			Draw::Texture *texture = ginfo->icon.texture;
			float tw = (float)texture->Width(), th = (float)texture->Height();
			if (tw > 0 && th > 0) {
				float sc = std::min(w / tw, h / th);  // fit whole original cover, no crop/stretch
				Bounds tb(cx - tw * sc * 0.5f, cover.y + h * 0.5f - th * sc * 0.5f, tw * sc, th * sc);
				dc.PushScissor(cover);
				dc.Draw()->Flush();
				dc.GetDrawContext()->BindTexture(0, texture);
				dc.Draw()->DrawTexRect(tb, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFF);
				dc.Draw()->Flush();
				dc.RebindTexture();
				dc.PopScissor();
				drew = true;
			}
		}
		if (!drew) {
			dc.Draw()->DrawRoundRect(cover, 10.0f, 0xFF22354F, RoundRectStyle::Filled);
		}
		// Unselected covers fade a little toward black; the cover at
		// the selector point (dist 0) stays fully bright. Black
		// overlay, not alpha, so the video/Waves behind cannot wash
		// the cover out. Fades smoothly as covers slide through.
		if (dist > 0.0f) {
			dc.Draw()->DrawRoundRect(cover, 10.0f, ScaleAlpha(0xFF000000, 0.43f * dist), RoundRectStyle::Filled);
		}
	}
	dc.PopScissor();
	if (rows.empty() || rows[sel].kind != Row::Kind::Game) {
		// Non-game rows (loading / storage / download / request):
		// fall back to the plain list so nothing is ever lost.
		DrawList(dc, now);
		return;
	}
	const Row &row = rows[sel];
	std::shared_ptr<GameInfo> ginfo = g_gameInfoCache->GetInfo(dc.GetDrawContext(), row.gamePath, GameInfoFlags::PARAM_SFO | GameInfoFlags::ICON);
	std::string title = ginfo ? ginfo->GetTitle() : row.gamePath.GetFilename();
	ReplaceAll(title, "\n", " ");
	std::string gameID = ginfo ? ginfo->id : "";
	float titleY = bounds_.y + bounds_.h * 0.62f;
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Big), title, marginX, titleY, 0xFFFFFFFF, ALIGN_TOPLEFT);
	if (!gameID.empty()) {
		dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), "[" + gameID + "]", marginX, titleY + 44.0f, ScaleAlpha(0xFFFFFFFF, 0.85f), ALIGN_TOPLEFT);
	}
	// Mainkan pill + ... circle, translucent, no panel.
	float btnY = titleY + 84.0f;
	Bounds play(marginX, btnY, 190.0f, 50.0f);
	dc.Draw()->DrawRoundRect(play, 25.0f, 0x73000000, RoundRectStyle::Filled);
	auto mm = GetI18NCategory(I18NCat::MAINMENU);
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Normal), mm->T("Play", "Mainkan"), play.centerX(), play.centerY(), 0xFFFFFFFF, ALIGN_CENTER);
	Bounds more(play.x2() + 16.0f, btnY, 50.0f, 50.0f);
	dc.Draw()->DrawRoundRect(more, 25.0f, 0x73000000, RoundRectStyle::Filled);
	dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Normal), "...", more.centerX(), more.centerY(), 0xFFFFFFFF, ALIGN_CENTER);
	// No name under the cover: the title already sits above Mainkan.
}


// ---------------------------------------------------------------------------
// More tab: two link groups on the Waves background, exactly the
// approved preview - CryOfAbyssTEAM (left) and PPSSPP Original
// (right), four rows each, equal circular brand icons drawn as
// clean vectors (sharp at any density, no raster pack needed: the
// only existing brand art, support_ui's Sociabuzz wordmark, is a
// 300x60 raster and the stock atlas logos are small), bold white
// labels, ice-blue group headings, no panel, no Mainkan pill.
// ---------------------------------------------------------------------------

void XmbView::DrawMoreIcon(UIContext &dc, int index, float cx, float cy, float r, float alpha) {
	auto *draw = dc.Draw();
	auto col = [&](uint32_t c) { return ScaleAlpha(c, alpha); };
	const uint32_t navy = col(0xFF36200D);      // #0D2036 disc
	const uint32_t outline = col(0xCCCCB69F);   // silver-blue ring
	const uint32_t ice = col(kIceColor);
	const uint32_t white = col(0xFFFFFFFF);
	auto disc = [&](uint32_t fill, bool ring) {
		draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, fill, RoundRectStyle::Filled);
		if (ring) {
			draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, outline, RoundRectStyle::OutlineThin);
		}
	};
	auto dot = [&](float x, float y, float d, uint32_t c) {
		draw->DrawRoundRect(Bounds(x - d * 0.5f, y - d * 0.5f, d, d), d * 0.5f, c, RoundRectStyle::Filled);
	};
	auto line = [&](float x1, float y1, float x2, float y2, float half, uint32_t c) {
		DrawThickLine(dc, x1, y1, x2, y2, half, c);
	};

	switch (index) {
	case 0: {  // Request Layout 2 Khusus: 2x2 layout grid, ice.
		disc(navy, true);
		float s = r * 0.50f, gap = r * 0.14f;
		for (int gy = 0; gy < 2; gy++) {
			for (int gx = 0; gx < 2; gx++) {
				float x = cx + (gx ? gap * 0.5f : -gap * 0.5f - s);
				float y = cy + (gy ? gap * 0.5f : -gap * 0.5f - s);
				draw->DrawRoundRect(Bounds(x, y, s, s), s * 0.28f, ice, RoundRectStyle::OutlineMedium);
			}
		}
		break;
	}
	case 1: {  // YouTube: red rounded rect + white play triangle.
		disc(navy, true);
		float w = r * 1.18f, h = r * 0.84f;
		draw->DrawRoundRect(Bounds(cx - w * 0.5f, cy - h * 0.5f, w, h), h * 0.28f, col(0xFF0000FF), RoundRectStyle::Filled);
		DrawFilledTriangle(dc, cx - r * 0.18f, cy - r * 0.26f, cx - r * 0.18f, cy + r * 0.26f, cx + r * 0.34f, cy, white);
		break;
	}
	case 2: {  // Telegram: white paper plane on sky blue.
		disc(col(0xFFEEAB2A), false);  // #2AABEE
		// Plane outline points (preview proportions), fanned from
		// the inner fold point so the concave shape fills cleanly.
		float tipX = cx + r * 0.52f, tipY = cy - r * 0.44f;
		float leftX = cx - r * 0.54f, leftY = cy + r * 0.04f;
		float foldX = cx - r * 0.12f, foldY = cy + r * 0.16f;
		float botX = cx - r * 0.20f, botY = cy + r * 0.54f;
		float midX = cx + r * 0.04f, midY = cy + r * 0.30f;
		DrawFilledTriangle(dc, leftX, leftY, tipX, tipY, foldX, foldY, white);
		DrawFilledTriangle(dc, foldX, foldY, tipX, tipY, midX, midY, white);
		DrawFilledTriangle(dc, foldX, foldY, midX, midY, botX, botY, white);
		// Fold crease back to the tip, in the disc colour.
		line(foldX, foldY, tipX - r * 0.06f, tipY + r * 0.10f, r * 0.035f, col(0xFFEEAB2A));
		break;
	}
	case 3: {  // Sociabuzz: ice S on navy.
		disc(navy, true);
		dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Big), "S", cx, cy, ice, ALIGN_CENTER);
		break;
	}
	case 4: {  // PPSSPP Forums: ice chat bubble + three dots.
		disc(navy, true);
		float w = r * 1.16f, h = r * 0.86f, by = cy - r * 0.10f;
		// Tail first, then the filled bubble covers its top edge.
		line(cx - r * 0.34f, by + h * 0.32f, cx - r * 0.30f, cy + r * 0.52f, r * 0.07f, ice);
		line(cx - r * 0.30f, cy + r * 0.52f, cx - r * 0.02f, by + h * 0.42f, r * 0.07f, ice);
		draw->DrawRoundRect(Bounds(cx - w * 0.5f, by - h * 0.5f, w, h), h * 0.30f, navy, RoundRectStyle::Filled);
		draw->DrawRoundRect(Bounds(cx - w * 0.5f, by - h * 0.5f, w, h), h * 0.30f, ice, RoundRectStyle::OutlineMedium);
		for (int i = -1; i <= 1; i++) {
			dot(cx + (float)i * r * 0.34f, by, r * 0.17f, ice);
		}
		break;
	}
	case 5: {  // Discord: white Clyde on blurple.
		disc(col(0xFFF26558), false);  // #5865F2
		// Horn bumps behind the head.
		dot(cx - r * 0.44f, cy - r * 0.36f, r * 0.36f, white);
		dot(cx + r * 0.44f, cy - r * 0.36f, r * 0.36f, white);
		float w = r * 1.24f, h = r * 0.88f;
		draw->DrawRoundRect(Bounds(cx - w * 0.5f, cy - h * 0.5f + r * 0.04f, w, h), h * 0.44f, white, RoundRectStyle::Filled);
		uint32_t blurple = col(0xFFF26558);
		dot(cx - r * 0.28f, cy - r * 0.04f, r * 0.19f, blurple);
		dot(cx + r * 0.28f, cy - r * 0.04f, r * 0.19f, blurple);
		// Smile arc.
		for (int i = 0; i < 8; i++) {
			float a0 = 0.35f + (float)i / 8.0f * 2.44f;
			float a1 = 0.35f + (float)(i + 1) / 8.0f * 2.44f;
			line(cx + std::cos(a0) * r * 0.34f, cy + r * 0.02f + std::sin(a0) * r * 0.30f,
				cx + std::cos(a1) * r * 0.34f, cy + r * 0.02f + std::sin(a1) * r * 0.30f, r * 0.045f, blurple);
		}
		break;
	}
	case 6: {  // @PPSSPP_emu: white X on black.
		disc(col(0xFF000000), true);
		float e = r * 0.40f;
		line(cx - e, cy - e, cx + e, cy + e, r * 0.11f, white);
		line(cx + e, cy - e, cx - e, cy + e, r * 0.11f, white);
		break;
	}
	default: {  // www.ppsspp.org: ice globe.
		disc(navy, true);
		float gr = r * 0.64f;
		draw->DrawRoundRect(Bounds(cx - gr, cy - gr, gr * 2.0f, gr * 2.0f), gr, ice, RoundRectStyle::OutlineMedium);
		// Equator + two latitude chords.
		line(cx - gr, cy, cx + gr, cy, r * 0.045f, ice);
		float latY = gr * 0.52f, latHalf = gr * 0.85f;
		line(cx - latHalf, cy - latY, cx + latHalf, cy - latY, r * 0.04f, ice);
		line(cx - latHalf, cy + latY, cx + latHalf, cy + latY, r * 0.04f, ice);
		// Meridian ellipse.
		for (int i = 0; i < 16; i++) {
			float a0 = (float)i / 16.0f * 6.2831853f;
			float a1 = (float)(i + 1) / 16.0f * 6.2831853f;
			line(cx + std::cos(a0) * gr * 0.46f, cy + std::sin(a0) * gr,
				cx + std::cos(a1) * gr * 0.46f, cy + std::sin(a1) * gr, r * 0.04f, ice);
		}
		break;
	}
	}
}

void XmbView::DrawMore(UIContext &dc, double now) {
	const std::vector<Row> &rows = rows_[(int)XmbCategory::More];
	MoreLayout m = ComputeMoreLayout(bounds_);
	// Same soft slide-in as the category lists.
	float tp = listAnimStart_ > 0.0 ? EaseOutCubic((float)((now - listAnimStart_) / kAnimSeconds)) : 1.0f;
	float slideX = (1.0f - tp) * 110.0f * (float)listAnimDir_;
	float alpha = 0.30f + 0.70f * tp;

	const char *headings[2] = {"CryOfAbyssTEAM", "PPSSPP Original"};
	for (int c = 0; c < 2; c++) {
		dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), headings[c],
			m.colX[c] + slideX, m.headingY, ScaleAlpha(kIceColor, alpha), ALIGN_LEFT | ALIGN_VCENTER);
	}

	int sel = state_->rowSel[(int)XmbCategory::More];
	for (int i = 0; i < 8 && i < (int)rows.size(); i++) {
		int c = i / 4, row = i % 4;
		float cx = m.iconCx[c] + slideX;
		float cy = m.rowY[row];
		bool pressed = pressCategory_ == (int)XmbCategory::More && pressRow_ == i && !dragScrolling_;
		if (pressed || (moreFocusVisible_ && i == sel)) {
			// Press / gamepad focus: a thin ice ring outside the
			// icon. Touch at rest shows no ring (preview).
			float rr = m.iconR + 4.0f;
			dc.Draw()->DrawRoundRect(Bounds(cx - rr, cy - rr, rr * 2.0f, rr * 2.0f), rr,
				ScaleAlpha(kIceColor, alpha), RoundRectStyle::OutlineMedium);
		}
		DrawMoreIcon(dc, i, cx, cy, m.iconR, alpha);
		Bounds labelBounds(m.labelX[c] + slideX, cy - m.rowPitch * 0.5f,
			std::max(0.0f, m.labelRight[c] - m.labelX[c]), m.rowPitch);
		dc.DrawTextRectSqueeze(*UI::GetTextStyle(dc, UI::TextSize::Normal), rows[i].label,
			labelBounds, ScaleAlpha(0xFFFFFFFF, alpha), ALIGN_LEFT | ALIGN_VCENTER);
	}
}

int XmbView::HitMore(float x, float y) const {
	MoreLayout m = ComputeMoreLayout(bounds_);
	for (int i = 0; i < 8; i++) {
		int c = i / 4, row = i % 4;
		if (x >= m.colX[c] - 12.0f && x <= m.labelRight[c] &&
			std::fabs(y - m.rowY[row]) <= m.rowPitch * 0.5f) {
			return i;
		}
	}
	return -1;
}

int XmbView::HitHomeCover(float x, float y) const {
	int cat = state_->category;
	const float rowTop = bounds_.y + 64.0f;
	const float coverW = 126.0f, coverH = 70.0f, pitch = 144.0f;
	if (y < rowTop || y > rowTop + coverH * 1.30f) return -1;
	float slotCx = bounds_.x + 48.0f + coverW * 0.5f + pitch;
	float pos = coverPos_[cat] < 0.0f ? (float)state_->rowSel[cat] : coverPos_[cat];
	int i = (int)std::lround(pos + (x - slotCx) / pitch);
	if (i < 0 || i >= (int)rows_[cat].size() || rows_[cat][i].kind != Row::Kind::Game) return -1;
	return i;
}

int XmbView::HitHomeButton(float x, float y) const {
	float marginX = bounds_.x + 48.0f;
	float btnY = bounds_.y + bounds_.h * 0.62f + 84.0f;
	if (y < btnY || y > btnY + 50.0f) return 0;
	if (x >= marginX && x <= marginX + 190.0f) return 1;
	if (x >= marginX + 206.0f && x <= marginX + 256.0f) return 2;
	return 0;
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
	float scissorW = bounds_.w;
	if (drilled) {
		// While drilled, the pages column is confined to its side of
		// the divider: clip the column's drawing there, so no label,
		// halo or glyph can ever paint across it into the items
		// column. (The items column is clipped to its own panel by
		// the ScrollView.) This is the hard backstop behind the
		// label squeeze in DrawTextRow.
		scissorW = std::max(0.0f, ItemsX() - 16.0f - bounds_.x);
	}
	dc.PushScissor(Bounds(bounds_.x, y0 - 6.0f, scissorW, (y1 - y0) + 12.0f));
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

	if (cat == (int)XmbCategory::Settings && drilled && drillP > 0.001f) {
		// The divider ("pembatas" - the user's sketch: the pages
		// column, then a rule, then the items): a thin muted vertical
		// line at the column boundary, running the drill area's
		// height and fading in with the drill animation. There is no
		// separate page title above the items anymore - the pages
		// column already names the current page (bright, with its
		// ">" marker), and the old floating title was what overlapped
		// the category labels in the bar zone.
		const UI::Theme &theme = dc.GetTheme();
		float dividerX = ItemsX() - 16.0f;
		uint32_t dividerColor = ScaleAlpha(theme.infoStyle.fgColor, 0.55f * drillP);
		dc.Draw()->DrawImageCenterTexel(theme.whiteImage, dividerX, DrillTop(), dividerX + 2.0f, ListBottom(), dividerColor);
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
	if (row.icon != RowIcon::None) {
		// The row's logo-style glyph (REQ 12), in the row's own
		// colour: muted rows draw it muted, the selected row draws
		// it bright right alongside its glowing text. Same slot on
		// every row, so the labels stay aligned down the list.
		DrawRowIcon(dc, row.icon, rowBounds.x + 6.0f + 13.0f, rowBounds.centerY(), color);
		textX = rowBounds.x + 6.0f + 34.0f;
	}
	// The label this row actually shows. The entered page (or the
	// Cari drill) keeps its ">" marker, like the approved mock -
	// folded INTO the string, so the marker is part of the measured
	// width when the label is squeezed. It used to be drawn
	// separately at the label's natural width, which put it - and
	// the tail of a long label - across the divider, over the items
	// column (Konfigurasi Multiplayer).
	std::string label = row.label;
	bool entered = IsDrilled() && ((row.kind == Row::Kind::Page && row.id == state_->settingsPage) ||
		(row.kind == Row::Kind::Action && row.id == ACT_SEARCH_SETTINGS && InSearchDrill()));
	if (entered) {
		label += " >";
	}
	float labelRight = rowBounds.x2() - 6.0f;
	if (state_->category == (int)XmbCategory::Settings && IsDrilled()) {
		// In the receded pages column, the label is squeezed into the
		// column: its right bound is the divider (ItemsX - 16) minus
		// a small margin, never the full row width.
		labelRight = std::min(labelRight, ItemsX() - 16.0f - 8.0f);
	}
	Bounds labelBounds(textX, rowBounds.y, std::max(0.0f, labelRight - textX), rowBounds.h);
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
			dc.DrawTextRectSqueeze(*style, label, haloBounds, haloColor, ALIGN_LEFT | ALIGN_VCENTER);
		}
	}
	dc.DrawTextRectSqueeze(*style, label, labelBounds, color, ALIGN_LEFT | ALIGN_VCENTER);
	if (!row.value.empty()) {
		dc.DrawText(*UI::GetTextStyle(dc, UI::TextSize::Small), row.value, rowBounds.x2() - 6.0f, rowBounds.centerY(),
			ScaleAlpha(theme.infoStyle.fgColor, brightness), ALIGN_RIGHT | ALIGN_VCENTER);
	}
}

// Row glyphs (REQ 12): small logo-style icons in the same line
// vocabulary as the category icons - round-rect outlines, solid
// bars and thick lines, arcs approximated by line segments (the
// draw buffer has no arc primitive). Drawn in a 26 dp box around
// (cx, cy), in the row's colour. No emoji, no raster art.
// PPSSPP Classic fork: the Support Kami row's icon is the real
// Sociabuzz logo, not a vector glyph. The official white logo (the
// file sociabuzz.com itself serves) ships in the support_ui asset
// pack and is loaded through ManagedTexture, the same route as the
// per-game overlay art. Only the logo's "S" mark fits a row icon's
// square slot, so this draws the mark's sub-rectangle of the
// texture, tinted with the row color like every other glyph (the
// logo is white, so the tint behaves exactly like the glyphs'
// fill). Returns false while the texture is still loading - the
// caller then falls back to the People glyph, so the row is never
// blank.
bool XmbView::DrawSociabuzzMark(UIContext &dc, float cx, float cy, uint32_t color) {
	if (!supportLogoTex_) {
		supportLogoTex_ = std::make_unique<ManagedTexture>(dc.GetDrawContext(), "support_ui/sociabuzz_logo.png");
	}
	Draw::Texture *texture = supportLogoTex_->GetTexture();
	if (!texture) {
		return false;
	}
	// The mark occupies the left 48x60 px of the logo's 300x60
	// canvas; fit it into the glyphs' 26 dp box, aspect preserved.
	const float mh = 26.0f;
	const float mw = mh * 48.0f / 60.0f;
	dc.Draw()->Flush();
	dc.GetDrawContext()->BindTexture(0, texture);
	dc.Draw()->DrawTexRect(Bounds(cx - mw * 0.5f, cy - mh * 0.5f, mw, mh), 0.0f, 0.0f, 48.0f / 300.0f, 1.0f, color);
	dc.Draw()->Flush();
	dc.RebindTexture();
	return true;
}

void XmbView::DrawRowIcon(UIContext &dc, RowIcon icon, float cx, float cy, uint32_t color) {
	auto *draw = dc.Draw();
	auto bar = [&](float x, float y, float w, float h) {
		draw->DrawImageStretch(ImageID("I_SOLIDWHITE"), Bounds(x, y, w, h), color);
	};
	auto dot = [&](float x, float y, float d) {
		draw->DrawRoundRect(Bounds(x - d * 0.5f, y - d * 0.5f, d, d), d * 0.5f, color, RoundRectStyle::Filled);
	};
	auto ring = [&](float x, float y, float r) {
		draw->DrawRoundRect(Bounds(x - r, y - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::OutlineMedium);
	};
	// Arc from angle a0 to a1 (radians, y-down) around (x, y).
	auto arc = [&](float x, float y, float r, float a0, float a1, int steps) {
		for (int i = 0; i < steps; i++) {
			float t0 = a0 + (a1 - a0) * (float)i / (float)steps;
			float t1 = a0 + (a1 - a0) * (float)(i + 1) / (float)steps;
			DrawThickLine(dc, x + std::cos(t0) * r, y + std::sin(t0) * r, x + std::cos(t1) * r, y + std::sin(t1) * r, 1.4f, color);
		}
	};

	switch (icon) {
	case RowIcon::Search:
		// Magnifier: ring + handle.
		ring(cx - 2.0f, cy - 2.0f, 7.5f);
		DrawThickLine(dc, cx + 3.4f, cy + 3.4f, cx + 10.5f, cy + 10.5f, 1.7f, color);
		break;
	case RowIcon::Monitor:
		// Display: outlined screen + stand + base.
		draw->DrawRoundRect(Bounds(cx - 11.5f, cy - 9.0f, 23.0f, 15.0f), 2.0f, color, RoundRectStyle::OutlineMedium);
		bar(cx - 1.2f, cy + 6.0f, 2.4f, 3.6f);
		bar(cx - 6.5f, cy + 9.6f, 13.0f, 2.4f);
		break;
	case RowIcon::Sliders:
		// Three faders, knobs at different positions.
		for (int i = 0; i < 3; i++) {
			float y = cy - 7.5f + (float)i * 7.5f;
			bar(cx - 11.0f, y - 1.3f, 22.0f, 2.6f);
		}
		dot(cx - 4.0f, cy - 7.5f, 5.6f);
		dot(cx + 5.0f, cy, 5.6f);
		dot(cx - 1.5f, cy + 7.5f, 5.6f);
		break;
	case RowIcon::Speaker:
		// Speaker body + cone + two sound arcs.
		bar(cx - 10.5f, cy - 3.4f, 4.6f, 6.8f);
		DrawThickLine(dc, cx - 5.9f, cy - 3.4f, cx - 0.5f, cy - 8.6f, 1.5f, color);
		DrawThickLine(dc, cx - 0.5f, cy - 8.6f, cx - 0.5f, cy + 8.6f, 1.5f, color);
		DrawThickLine(dc, cx - 0.5f, cy + 8.6f, cx - 5.9f, cy + 3.4f, 1.5f, color);
		arc(cx - 1.0f, cy, 7.6f, -0.85f, 0.85f, 4);
		arc(cx - 1.0f, cy, 11.4f, -0.85f, 0.85f, 4);
		break;
	case RowIcon::Gamepad:
		// The category gamepad, small: body, D-pad cross, two buttons.
		draw->DrawRoundRect(Bounds(cx - 13.0f, cy - 8.0f, 26.0f, 16.0f), 6.0f, color, RoundRectStyle::OutlineMedium);
		bar(cx - 10.4f, cy - 1.9f, 7.6f, 3.8f);
		bar(cx - 8.5f, cy - 5.7f, 3.8f, 7.6f);
		dot(cx + 5.8f, cy - 3.2f, 4.2f);
		dot(cx + 9.6f, cy + 0.8f, 4.2f);
		break;
	case RowIcon::Chip:
		// Chip: outlined die in an outlined package, three pins a side.
		draw->DrawRoundRect(Bounds(cx - 8.6f, cy - 8.6f, 17.2f, 17.2f), 2.0f, color, RoundRectStyle::OutlineMedium);
		draw->DrawRoundRect(Bounds(cx - 3.4f, cy - 3.4f, 6.8f, 6.8f), 1.0f, color, RoundRectStyle::OutlineMedium);
		for (int i = -1; i <= 1; i++) {
			float off = (float)i * 5.2f;
			bar(cx + off - 1.1f, cy - 12.2f, 2.2f, 3.6f);
			bar(cx + off - 1.1f, cy + 8.6f, 2.2f, 3.6f);
			bar(cx - 12.2f, cy + off - 1.1f, 3.6f, 2.2f);
			bar(cx + 8.6f, cy + off - 1.1f, 3.6f, 2.2f);
		}
		break;
	case RowIcon::Wifi:
		// Radiating fan over a dot.
		dot(cx, cy + 8.6f, 4.2f);
		arc(cx, cy + 8.6f, 7.2f, -2.42f, -0.72f, 4);
		arc(cx, cy + 8.6f, 11.6f, -2.42f, -0.72f, 4);
		break;
	case RowIcon::Multiplayer: {
		// Two players, front and back, with a small wifi fan above.
		dot(cx + 0.5f, cy - 8.0f, 2.4f);
		arc(cx + 0.5f, cy - 8.0f, 4.4f, -2.5f, -0.64f, 3);
		dot(cx - 4.8f, cy - 3.2f, 6.0f);
		draw->DrawRoundRect(Bounds(cx - 10.6f, cy + 1.4f, 11.4f, 8.2f), 3.4f, color, RoundRectStyle::Filled);
		dot(cx + 5.8f, cy - 3.8f, 5.4f);
		draw->DrawRoundRect(Bounds(cx + 1.0f, cy + 0.8f, 10.4f, 8.2f), 3.2f, color, RoundRectStyle::Filled);
		break;
	}
	case RowIcon::Folder:
		// The category folder, small: tab + outlined body.
		bar(cx - 12.0f, cy - 9.6f, 10.5f, 3.2f);
		draw->DrawRoundRect(Bounds(cx - 12.0f, cy - 6.4f, 24.0f, 15.4f), 2.5f, color, RoundRectStyle::OutlineMedium);
		break;
	case RowIcon::Home:
		// House: chevron roof, outlined walls, door.
		DrawThickLine(dc, cx - 11.5f, cy - 0.5f, cx, cy - 10.5f, 1.6f, color);
		DrawThickLine(dc, cx, cy - 10.5f, cx + 11.5f, cy - 0.5f, 1.6f, color);
		draw->DrawRoundRect(Bounds(cx - 8.2f, cy - 0.5f, 16.4f, 10.6f), 1.5f, color, RoundRectStyle::OutlineMedium);
		bar(cx - 1.9f, cy + 4.2f, 3.8f, 5.9f);
		break;
	case RowIcon::Storage:
		// SD card: outlined card, two contacts, label window.
		draw->DrawRoundRect(Bounds(cx - 8.2f, cy - 11.0f, 16.4f, 22.0f), 2.0f, color, RoundRectStyle::OutlineMedium);
		bar(cx - 5.6f, cy - 8.2f, 3.1f, 5.2f);
		bar(cx - 1.2f, cy - 8.2f, 3.1f, 5.2f);
		draw->DrawRoundRect(Bounds(cx - 5.2f, cy + 1.6f, 10.4f, 6.8f), 1.5f, color, RoundRectStyle::OutlineMedium);
		break;
	case RowIcon::Refresh:
		// Two chasing arcs, an arrowhead at each end.
		arc(cx, cy, 9.6f, -2.83f, -0.16f, 5);
		arc(cx, cy, 9.6f, 0.31f, 2.98f, 5);
		DrawThickLine(dc, cx + 9.47f, cy - 1.53f, cx + 3.9f, cy - 2.6f, 1.5f, color);
		DrawThickLine(dc, cx + 9.47f, cy - 1.53f, cx + 8.3f, cy + 4.4f, 1.5f, color);
		DrawThickLine(dc, cx - 9.45f, cy + 1.55f, cx - 3.9f, cy + 2.6f, 1.5f, color);
		DrawThickLine(dc, cx - 9.45f, cy + 1.55f, cx - 8.3f, cy - 4.4f, 1.5f, color);
		break;
	case RowIcon::Tag:
		// Price tag: a diamond outline with its hole.
		DrawThickLine(dc, cx, cy - 11.5f, cx + 11.5f, cy, 1.5f, color);
		DrawThickLine(dc, cx + 11.5f, cy, cx, cy + 11.5f, 1.5f, color);
		DrawThickLine(dc, cx, cy + 11.5f, cx - 11.5f, cy, 1.5f, color);
		DrawThickLine(dc, cx - 11.5f, cy, cx, cy - 11.5f, 1.5f, color);
		dot(cx + 4.6f, cy - 4.6f, 3.8f);
		break;
	case RowIcon::Info:
		// The info badge glyph: ring, dot, stem.
		ring(cx, cy, 10.6f);
		dot(cx, cy - 4.6f, 4.2f);
		bar(cx - 1.5f, cy - 0.4f, 3.0f, 6.8f);
		break;
	case RowIcon::Sociabuzz:
		// The real Sociabuzz logo's "S" mark (see DrawSociabuzzMark);
		// while its texture is loading, fall through to the People
		// glyph so the row is never blank.
		if (DrawSociabuzzMark(dc, cx, cy, color)) {
			break;
		}
		[[fallthrough]];
	case RowIcon::People:
		// Two figures side by side: heads over shoulders.
		dot(cx - 5.6f, cy - 4.8f, 6.2f);
		dot(cx + 5.6f, cy - 4.8f, 6.2f);
		draw->DrawRoundRect(Bounds(cx - 11.4f, cy + 0.4f, 11.2f, 8.4f), 3.4f, color, RoundRectStyle::Filled);
		draw->DrawRoundRect(Bounds(cx + 0.2f, cy + 0.4f, 11.2f, 8.4f), 3.4f, color, RoundRectStyle::Filled);
		break;
	case RowIcon::Document:
		// Page: outline, folded corner, three text lines.
		draw->DrawRoundRect(Bounds(cx - 8.2f, cy - 11.0f, 16.4f, 22.0f), 2.0f, color, RoundRectStyle::OutlineMedium);
		DrawThickLine(dc, cx + 3.4f, cy - 11.0f, cx + 8.2f, cy - 6.2f, 1.2f, color);
		bar(cx - 5.2f, cy - 1.5f, 10.4f, 2.1f);
		bar(cx - 5.2f, cy + 2.8f, 10.4f, 2.1f);
		bar(cx - 5.2f, cy + 7.1f, 6.8f, 2.1f);
		break;
	case RowIcon::Globe: {
		// Globe: ring, equator, a slim meridian ellipse.
		ring(cx, cy, 10.6f);
		bar(cx - 10.6f, cy - 1.1f, 21.2f, 2.2f);
		for (int i = 0; i < 8; i++) {
			float u0 = (-80.0f + (float)i * 42.5f) * 0.0174533f;
			float u1 = (-80.0f + (float)(i + 1) * 42.5f) * 0.0174533f;
			DrawThickLine(dc, cx + std::cos(u0) * 4.6f, cy + std::sin(u0) * 10.6f, cx + std::cos(u1) * 4.6f, cy + std::sin(u1) * 10.6f, 1.1f, color);
		}
		break;
	}
	case RowIcon::Download:
		// Arrow down into a tray.
		bar(cx - 1.7f, cy - 10.5f, 3.4f, 11.5f);
		DrawThickLine(dc, cx - 6.8f, cy - 3.2f, cx, cy + 3.4f, 1.7f, color);
		DrawThickLine(dc, cx, cy + 3.4f, cx + 6.8f, cy - 3.2f, 1.7f, color);
		bar(cx - 10.5f, cy + 8.2f, 21.0f, 2.6f);
		bar(cx - 10.5f, cy + 3.4f, 2.6f, 7.4f);
		bar(cx + 7.9f, cy + 3.4f, 2.6f, 7.4f);
		break;
	case RowIcon::Touch:
		// Fingertip with radiating ticks.
		ring(cx, cy + 2.5f, 4.6f);
		DrawThickLine(dc, cx, cy - 4.5f, cx, cy - 10.0f, 1.4f, color);
		DrawThickLine(dc, cx - 5.5f, cy - 3.2f, cx - 9.3f, cy - 7.6f, 1.4f, color);
		DrawThickLine(dc, cx + 5.5f, cy - 3.2f, cx + 9.3f, cy - 7.6f, 1.4f, color);
		break;
	case RowIcon::None:
		break;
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
	// While a settings page is drilled open the door is inactive
	// (REQ 11): drawn dimmed so the state is visible. At the top
	// level - any category list, the pages list included - it is
	// fully lit and one tap quits, as before.
	bool dimmed = IsDrilled();
	uint32_t bracket = dimmed ? ScaleAlpha(theme.infoStyle.fgColor, 0.5f) : theme.infoStyle.fgColor;
	uint32_t arrow = dimmed ? ScaleAlpha(kIceColor, 0.5f) : kIceColor;
	float cx = bounds_.x2() - 44.0f;
	float cy = bounds_.y2() - 46.0f;
	// Lucide log-out: silver door bracket on the left, ice-blue
	// arrow leaving through its opening to the right.
	DrawThickLine(dc, cx + 6.0f, cy - 17.0f, cx - 15.0f, cy - 17.0f, 1.7f, bracket);
	DrawThickLine(dc, cx - 15.0f, cy - 17.0f, cx - 15.0f, cy + 17.0f, 1.7f, bracket);
	DrawThickLine(dc, cx - 15.0f, cy + 17.0f, cx + 6.0f, cy + 17.0f, 1.7f, bracket);
	DrawThickLine(dc, cx - 6.0f, cy, cx + 19.0f, cy, 2.0f, arrow);
	DrawThickLine(dc, cx + 10.0f, cy - 9.0f, cx + 19.0f, cy, 2.0f, arrow);
	DrawThickLine(dc, cx + 19.0f, cy, cx + 10.0f, cy + 9.0f, 2.0f, arrow);
}

void XmbView::DrawCategoryIcon(UIContext &dc, int category, float cx, float cy, float scale, uint32_t color) {
	auto *draw = dc.Draw();
	float s = 30.0f * scale;  // half-extent of the glyph box
	float lw = 1.9f * scale;  // Lucide outline stroke (half-thickness)
	auto line = [&](float x1, float y1, float x2, float y2) {
		DrawThickLine(dc, cx + x1, cy + y1, cx + x2, cy + y2, lw, color);
	};
	auto ring = [&](float r) {
		draw->DrawRoundRect(Bounds(cx - r, cy - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::OutlineMedium);
	};
	auto dot = [&](float x, float y, float r) {
		draw->DrawRoundRect(Bounds(cx + x - r, cy + y - r, r * 2.0f, r * 2.0f), r, color, RoundRectStyle::Filled);
	};
	// Lucide professional outline set, drawn procedurally:
	// history / gamepad-2 / folder / settings / info.
	switch ((XmbCategory)category) {
	case XmbCategory::Recent: {
		// history: open arc + arrowhead top-left + clock hands.
		float r = s * 0.80f;
		for (int k = 0; k < 28; k++) {
			float a0 = 2.35f + (float)k / 28.0f * 5.05f;
			float a1 = 2.35f + (float)(k + 1) / 28.0f * 5.05f;
			line(std::cos(a0) * r, std::sin(a0) * r, std::cos(a1) * r, std::sin(a1) * r);
		}
		line(-r * 1.02f, -r * 0.72f, -r * 1.02f, -r * 1.18f);
		line(-r * 1.02f, -r * 1.18f, -r * 0.56f, -r * 1.18f);
		line(0.0f, 0.0f, 0.0f, -r * 0.55f);
		line(0.0f, 0.0f, r * 0.42f, r * 0.18f);
		break;
	}
	case XmbCategory::Games: {
		// gamepad-2: pill body, D-pad plus left, three buttons right.
		draw->DrawRoundRect(Bounds(cx - s * 1.05f, cy - s * 0.55f, s * 2.10f, s * 1.10f), s * 0.55f, color, RoundRectStyle::OutlineMedium);
		line(-s * 0.72f, 0.0f, -s * 0.34f, 0.0f);
		line(-s * 0.53f, -s * 0.19f, -s * 0.53f, s * 0.19f);
		dot(s * 0.52f, -s * 0.22f, 3.4f * scale);
		dot(s * 0.76f, s * 0.02f, 3.4f * scale);
		dot(s * 0.28f, s * 0.02f, 3.4f * scale);
		break;
	}
	case XmbCategory::Browse: {
		// folder: tabbed outline.
		line(-s * 0.95f, s * 0.62f, -s * 0.95f, -s * 0.55f);
		line(-s * 0.95f, -s * 0.55f, -s * 0.28f, -s * 0.55f);
		line(-s * 0.28f, -s * 0.55f, -s * 0.02f, -s * 0.28f);
		line(-s * 0.02f, -s * 0.28f, s * 0.95f, -s * 0.28f);
		line(s * 0.95f, -s * 0.28f, s * 0.95f, s * 0.62f);
		line(s * 0.95f, s * 0.62f, -s * 0.95f, s * 0.62f);
		break;
	}
	case XmbCategory::Settings: {
		// settings: 8-tooth gear outline + hub ring.
		float rOut = s * 0.88f, rIn = s * 0.70f;
		float prevX = 0.0f, prevY = 0.0f;
		for (int k = 0; k <= 32; k++) {
			float ang = (float)(k % 32) / 32.0f * 6.2831853f;
			float rr = (k % 4 == 1 || k % 4 == 2) ? rOut : rIn;
			float x = std::cos(ang) * rr, y = std::sin(ang) * rr;
			if (k > 0) {
				line(prevX, prevY, x, y);
			}
			prevX = x;
			prevY = y;
		}
		ring(s * 0.34f);
		break;
	}
	case XmbCategory::About: {
		// info: ring + dot + stem.
		float r = s * 0.80f;
		ring(r);
		dot(0.0f, -r * 0.42f, 3.2f * scale);
		line(0.0f, -r * 0.10f, 0.0f, r * 0.48f);
		break;
	}
	case XmbCategory::More: {
		// Ellipsis: three dots. (Only the dead category bar would
		// draw this; the home's More tab is text, per preview.)
		dot(-s * 0.55f, 0.0f, 4.0f * scale);
		dot(0.0f, 0.0f, 4.0f * scale);
		dot(s * 0.55f, 0.0f, 4.0f * scale);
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
	// Inactive while a settings page is drilled open (REQ 11): a
	// stray tap in the corner must do nothing. Backing out to the
	// pages list re-activates the door.
	if (IsDrilled()) {
		return false;
	}
	// More draws no door (preview), so its corner is inert too.
	if (state_->category == (int)XmbCategory::More) {
		return false;
	}
	float dx = x - (bounds_.x2() - 44.0f);
	float dy = y - (bounds_.y2() - 46.0f);
	return dx * dx + dy * dy < 36.0f * 36.0f;
}

int XmbView::HitCategory(float x, float y) const {
	if (y < bounds_.y || y > bounds_.y + 64.0f) {
		return -1;
	}
	// Left tabs Terbaru / Game / More (approx widths, generous
	// targets). Terbaru's zone is unchanged; Game's right edge
	// moved 290 -> 275 only so it cannot swallow the drawn More
	// label that now follows it.
	if (x < bounds_.x + 170.0f) return (int)XmbCategory::Recent;
	if (x < bounds_.x + 275.0f) return (int)XmbCategory::Games;
	if (x < bounds_.x + 385.0f) return (int)XmbCategory::More;
	// Right icons, right to left: clock (inert), PPSSPP, gear, search.
	float right = bounds_.x2() - 40.0f;
	if (x > right - 70.0f) return -1;              // clock
	if (x > right - 122.0f) return (int)XmbCategory::About;
	if (x > right - 174.0f) return (int)XmbCategory::Settings;
	if (x > right - 226.0f) return (int)XmbCategory::Browse;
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
		if (cat == (int)XmbCategory::Settings) {
			// Gear = the modern settings (pill tabs + card grid),
			// never the old in-place drill list.
			if (callbacks_.openSettingsScreen) {
				pendingCallback_ = callbacks_.openSettingsScreen;
			}
			return true;
		}
		if (cat >= 0) {
			SetCategory(cat);
			return true;
		}
		if (IsPs5Home()) {
			int btn = HitHomeButton(input.x, input.y);
			int sel = state_->rowSel[state_->category];
			if (btn == 1 && sel >= 0 && sel < (int)rows_[state_->category].size() &&
					rows_[state_->category][sel].kind == Row::Kind::Game) {
				pendingActivation_ = true;
				pendingCategory_ = state_->category;
				pendingRow_ = sel;
				pendingInfo_ = false;
				return true;
			}
			if (btn == 2 && sel >= 0 && sel < (int)rows_[state_->category].size() &&
					rows_[state_->category][sel].kind == Row::Kind::Game) {
				pendingActivation_ = true;
				pendingCategory_ = state_->category;
				pendingRow_ = sel;
				pendingInfo_ = true;
				return true;
			}
			int cover = HitHomeCover(input.x, input.y);
			if (cover >= 0) {
				// Tap cover = select only, never launch.
				pressRow_ = cover;
				pressCategory_ = state_->category;
				pressStart_ = now;
				pressOnInfo_ = false;
				pressStartY_ = input.y;
				pressStartScroll_ = coverPos_[state_->category];
				dragScrolling_ = false;
				dragVelY_ = 0.0f;
				dragLastY_ = input.x;
				dragLastTime_ = now;
				SetSelection(state_->category, cover);
				return true;
			}
			// Non-game rows fall through to the plain list below.
			if (sel < (int)rows_[state_->category].size() &&
					rows_[state_->category][sel].kind == Row::Kind::Game) {
				return true;
			}
		}
		if (state_->category == (int)XmbCategory::More) {
			int moreRow = HitMore(input.x, input.y);
			if (moreRow < 0) {
				return true;
			}
			pressRow_ = moreRow;
			pressCategory_ = state_->category;
			pressStart_ = now;
			pressOnInfo_ = false;
			pressStartY_ = input.y;
			dragScrolling_ = false;
			moreFocusVisible_ = false;
			SetSelection(state_->category, moreRow);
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
		if (pressCategory_ == (int)XmbCategory::More && pressRow_ >= 0) {
			// More rows are tap-only: no list scroll to track, and
			// a wandering finger must not cancel the tap as a drag.
			return true;
		}
		if (IsPs5Home() && pressRow_ >= 0 && pressCategory_ == state_->category) {
			float dx = input.x - dragLastY_;
			if (std::fabs(input.x - pressStartY_) > 0.0f) {}
			// dragLastY_ holds last X on the home (see DOWN).
			float startX = pressStartScroll_;
			(void)startX;
			coverPos_[state_->category] = std::clamp(
				coverPos_[state_->category] - dx / 122.0f, 0.0f,
				(float)std::max(0, (int)rows_[state_->category].size() - 1));
			dragLastY_ = input.x;
			if (std::fabs(dx) > 2.0f) dragScrolling_ = true;
			SetSelection(state_->category, (int)std::lround(coverPos_[state_->category]));
			return true;
		}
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
			if (IsPs5Home() && cat <= (int)XmbCategory::Games &&
					row >= 0 && row < (int)rows_[cat].size() &&
					rows_[cat][row].kind == Row::Kind::Game && !info) {
				// Cover tap/drag only selects; Mainkan launches.
				pressRow_ = -1;
				dragScrolling_ = false;
				return true;
			}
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
		if (cat == (int)XmbCategory::More) {
			// Left column, or out to Game from the left column.
			moreFocusVisible_ = true;
			int sel = state_->rowSel[cat];
			if (sel >= 4) SetSelection(cat, sel - 4);
			else SetCategory((int)XmbCategory::Games);
		}
		else if (IsPs5Home()) { SetSelection(cat, state_->rowSel[cat] - 1); suppressFollow_[cat] = false; }
		else SetCategory(std::max(0, cat - 1));
		return true;
	case NKCODE_DPAD_RIGHT:
		if (cat == (int)XmbCategory::More) {
			moreFocusVisible_ = true;
			int sel = state_->rowSel[cat];
			if (sel < 4) SetSelection(cat, sel + 4);
		}
		else if (IsPs5Home()) { SetSelection(cat, state_->rowSel[cat] + 1); suppressFollow_[cat] = false; }
		else SetCategory(std::min(XMB_CATEGORY_COUNT - 1, cat + 1));
		return true;
	case NKCODE_DPAD_UP:
		if (cat == (int)XmbCategory::More) {
			// Stay inside the column (rows 0-3 / 4-7).
			moreFocusVisible_ = true;
			int sel = state_->rowSel[cat];
			SetSelection(cat, (sel / 4) * 4 + std::max(0, sel % 4 - 1));
		} else {
			SetSelection(cat, state_->rowSel[cat] - 1);
		}
		suppressFollow_[cat] = false;
		return true;
	case NKCODE_DPAD_DOWN:
		if (cat == (int)XmbCategory::More) {
			moreFocusVisible_ = true;
			int sel = state_->rowSel[cat];
			SetSelection(cat, (sel / 4) * 4 + std::min(3, sel % 4 + 1));
		} else {
			SetSelection(cat, state_->rowSel[cat] + 1);
		}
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
