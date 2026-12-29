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

#include "ppsspp_config.h"

#include <cstdlib>
#include <functional>

using namespace std::placeholders;

#include "Common/System/NativeApp.h"
#include "Common/Render/TextureAtlas.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/File/FileUtil.h"
#include "Common/File/VFS/VFS.h"
#include "Common/Log/LogManager.h"
#include "Common/UI/Root.h"
#include "Common/UI/UI.h"
#include "Common/UI/Context.h"
#include "Common/UI/Tween.h"
#include "Common/UI/View.h"
#include "Common/UI/AsyncImageFileView.h"
#include "Common/UI/ScreenManager.h"
#include "Common/VR/PPSSPPVR.h"

#include "Common/Data/Text/I18n.h"
#include "Common/Input/InputState.h"
#include "Common/Log.h"
#include "Common/System/Display.h"
#include "Common/System/System.h"
#include "Common/System/Request.h"
#include "Common/System/OSD.h"
#include "Common/Profiler/Profiler.h"
#include "Common/Math/curves.h"
#include "Common/StringUtils.h"
#include "Common/TimeUtil.h"

#ifndef MOBILE_DEVICE
#include "Core/AVIDump.h"
#endif
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/CoreTiming.h"
#include "Core/CoreParameter.h"
#include "Core/Core.h"
#include "Core/KeyMap.h"
#include "Core/MemFault.h"
#include "Core/Reporting.h"
#include "Core/Util/PathUtil.h"
#include "Core/System.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/GPUState.h"
#include "GPU/GPUCommon.h"
#include "Core/MIPS/MIPS.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/Debugger/SymbolMap.h"
#include "Core/RetroAchievements.h"
#include "Core/SaveState.h"
#include "Core/Screenshot.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HW/Display.h"

#include "UI/BackgroundAudio.h"
#include "UI/GamepadEmu.h"
#include "UI/MCLAOverlay.h"
#include "UI/JU2Overlay.h"
// PPSSPP Classic fork: Juiced Eliminator overlay (ULUS10090).
#include "UI/JEOverlay.h"
// PPSSPP Classic fork: SEGA Rally Revo overlay (ULUS10311).
#include "UI/SROverlay.h"
#include "UI/GTOverlay.h"
// PPSSPP Classic fork: God of War: Ghost of Sparta overlay (UCUS98737).
#include "UI/GOWOverlay.h"

#include "Core/ELF/ParamSFO.h"

// PPSSPP Classic fork: Final Fantasy Type-0 (English Patched v2 merged
// NPJH50443/50444, plus the Japanese ULJM05900/05901 discs it is built
// from). Layout 2 only gets one L+R combo; Layout 1 stays default.
static bool IsFFType0Game() {
	if (!g_paramSFO.IsValid()) return false;
	const std::string id = g_paramSFO.GetValueString("DISC_ID");
	return id == "NPJH50443" || id == "NPJH50444" || id == "ULJM05900" || id == "ULJM05901";
}

// PPSSPP Classic fork: which per-game Layout 2 khusus store the
// booted game uses (Config::iLayout2SpecialStore). Games without a
// special Layout 2 return 0 = the global Layout 2 profile, so they
// never follow a special game's edits, and special games never
// follow each other. Racing specials keep their own overlay stores
// and also return 0 here (their stock profile is unused in-game).
static int Layout2SpecialStoreForGame() {
	if (IsTheWarriorsGame()) return 1;
	if (IsTekken6Game()) return 2;
	if (IsGuitarHeroGame()) return 3;
	if (IsGodOfWarGame()) return 4;
	if (IsFFType0Game()) return 5;
	return 0;
}
#include "UI/PauseScreen.h"
#include "UI/LoadStateConfirmScreen.h"
#include "UI/MainScreen.h"
#include "UI/Background.h"
#include "UI/EmuScreen.h"
#include "UI/ImposeHome.h"
#include "UI/GameBootAnimation.h"
#include "UI/DevScreens.h"
#include "UI/GameInfoCache.h"
#include "Core/Util/DarwinFileSystemServices.h"
#include "UI/BaseScreens.h"
#include "UI/ControlMappingScreen.h"
#include "UI/DisplayLayoutScreen.h"
#include "UI/GameSettingsScreen.h"
#include "UI/MiscViews.h"
#include "UI/ProfilerDraw.h"
#include "UI/DiscordIntegration.h"
#include "UI/ChatScreen.h"
#include "UI/DebugOverlay.h"

#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#include "Windows/MainWindow.h"
#endif

#ifndef MOBILE_DEVICE
static AVIDump avi;
#endif

class FadingChatButton : public UI::ChoiceWithValueDisplay {
public:
	using UI::ChoiceWithValueDisplay::ChoiceWithValueDisplay;

	void Draw(UIContext &dc) override {
		float opacity = g_Config.bShowTouchControls ? GamepadGetOpacity() : 1.0f;
		dc.Draw()->PushAlpha(opacity);
		UI::ChoiceWithValueDisplay::Draw(dc);
		dc.Draw()->PopAlpha();
	}
};

// Touch only: a controller's input is the game's, even while it's shown on a TV. Outlined, since the item
// background doesn't show on the black screen it's on.
class TouchOnlyButton : public UI::Button {
public:
	using UI::Button::Button;
	bool CanBeFocused() const override { return false; }
	void Draw(UIContext &dc) override {
		UI::Button::Draw(dc);
		dc.Draw()->DrawRoundRect(bounds_, dc.GetTheme().choiceRoundRadius * 0.5f, 0xFF808080, RoundRectStyle::OutlineThin, roundCorners_);
	}
};

// Handles control rotation due to internal screen rotation.
void EmuScreen::UpdatePSPButtons(uint32_t bitsToSet, uint32_t bitsToClear) {
	if (!IsOnTop()) {
		// Auto-release inputs
		bitsToSet = 0;
	}
	__CtrlUpdateButtons(bitsToSet, bitsToClear);
}

void EmuScreen::SetPSPAnalog(int iInternalScreenRotation, int stick, float x, float y) {
	if (!IsOnTop()) {
		x = 0.0f;
		y = 0.0f;
	}

	switch (iInternalScreenRotation) {
	case ROTATION_LOCKED_HORIZONTAL:
		// Standard rotation. No change.
		break;
	case ROTATION_LOCKED_HORIZONTAL180:
		x = -x;
		y = -y;
		break;
	case ROTATION_LOCKED_VERTICAL:
	{
		float new_y = y;
		x = -y;
		y = new_y;
		break;
	}
	case ROTATION_LOCKED_VERTICAL180:
	{
		float new_y = -x;
		x = y;
		y = new_y;
		break;
	}
	default:
		break;
	}
	__CtrlSetAnalogXY(stick, x, y);
}

EmuScreen::EmuScreen(const Path &filename, const Path &mountIso, std::optional<bool> umdAutoboot)
	: gamePath_(filename), mountIso_(mountIso), umdAutoboot_(umdAutoboot), imposeHome_(std::make_unique<ImposeHomeScreen>()) {
	saveStateSlot_ = SaveState::GetCurrentSlot();
	g_controlMapper.AddListener(this);

	_dbg_assert_(coreState == CORE_POWERDOWN);

	OnDevMenu.Handle(this, &EmuScreen::OnDevTools);

	// Usually, we don't want focus movement enabled on this screen, so disable on start.
	// Only if you open chat or dev tools do we want it to start working.
	UI::EnableFocusMovement(false);
}

bool EmuScreen::bootAllowStorage(const Path &filename) {
	// No permissions needed.  The easy life.
	if (filename.Type() == PathType::HTTP)
		return true;

	if (!System_GetPropertyBool(SYSPROP_SUPPORTS_PERMISSIONS))
		return true;

	PermissionStatus status = System_GetPermissionStatus(SYSTEM_PERMISSION_STORAGE);
	switch (status) {
	case PERMISSION_STATUS_UNKNOWN:
		System_AskForPermission(SYSTEM_PERMISSION_STORAGE);
		return false;

	case PERMISSION_STATUS_DENIED:
		if (!bootPending_) {
			screenManager()->switchScreen(new MainScreen());
		}
		return false;

	case PERMISSION_STATUS_PENDING:
		// Keep waiting.
		return false;

	case PERMISSION_STATUS_GRANTED:
		return true;
	}

	_assert_(false);
	return false;
}

void EmuScreen::ProcessGameBoot(const Path &filename) {
	if (!bootPending_ && !readyToFinishBoot_) {
		// Nothing to do.
		return;
	}

	if (!root_) {
		// Views not created yet, wait until they are. Not sure if this can actually happen
		// but crash reports seem to indicate it.
		return;
	}

	// Check permission status first, in case we came from a shortcut.
	if (!bootAllowStorage(filename)) {
		return;
	}

	if (Achievements::IsBlockingExecution()) {
		// Keep waiting.
		return;
	}

	if (readyToFinishBoot_) {
		if (gameBoot_ && gameBoot_->IsPlaying()) {
			// The game waits for the PSP's intro to finish, as on a PSP.
			return;
		}
		// Finish booting.
		bootComplete();
		readyToFinishBoot_ = false;
		return;
	}

	std::string error_string = "(unknown error)";
	const BootState state = PSP_InitUpdate(&error_string);

	if (state == BootState::Off && screenManager()->topScreen() != this) {
		// Don't kick off a new boot if we're not on top.
		return;
	}

	switch (state) {
	case BootState::Booting:
		// Keep trying.
		return;
	case BootState::Failed:
		// Failure.
		_dbg_assert_(!error_string.empty());
		g_BackgroundAudio.SetGame(Path());
		bootPending_ = false;
		errorMessage_ = error_string;
		ERROR_LOG(Log::Boot, "Boot failed: %s", errorMessage_.c_str());
		ERROR_LOG(Log::System, "[SESSION] Launch FAILED | file %s | error: %s", filename.c_str(), error_string.c_str());
		return;
	case BootState::Complete:
		// Done booting!
		g_BackgroundAudio.SetGame(Path());
		bootPending_ = false;
		errorMessage_.clear();

		if (PSP_CoreParameter().startBreak) {
			coreState = CORE_STEPPING_CPU;
			// Gives the debugger's cpu.stepping a reason, and makes it one even after a reset.
			Core_ReportBreakWithoutRunning(BreakReason::BreakOnBoot, currentMIPS ? currentMIPS->pc : 0);
			System_Notify(SystemNotification::DEBUG_MODE_CHANGE);
		} else {
			coreState = CORE_RUNNING_CPU;
		}
		// A reset boots with the same parameters, and a game.reset with break=true only means that one.
		PSP_CoreParameter().startBreak = !g_Config.bAutoRun;

		Achievements::Initialize();

		readyToFinishBoot_ = true;
		return;
	case BootState::Off:
#ifdef DARWIN_CLOUD_DOWNLOADS
	{
		// The loader would block until it's downloaded, without a word.
		std::string error;
		const CloudFileState cloudState = waitedForCloudDownload_ ? DarwinCloudDownloadState(gamePath_, &error) : DarwinStartCloudDownload(gamePath_, &error);
		switch (cloudState) {
		case CloudFileState::Downloading:
			waitedForCloudDownload_ = true;
			return;
		case CloudFileState::Busy:
		case CloudFileState::Failed:
			waitedForCloudDownload_ = false;
			bootPending_ = false;
			errorMessage_ = error;
			return;
		case CloudFileState::Cancelled:
			waitedForCloudDownload_ = false;
			bootPending_ = false;
			screenManager()->switchScreen(new MainScreen());
			return;
		case CloudFileState::Local:
			if (waitedForCloudDownload_) {
				waitedForCloudDownload_ = false;
				g_gameInfoCache->Forget(gamePath_);
			}
			DropCloudLaunch();
			break;
		}
	}
#endif
		// Gotta start the boot process! Continue below.
		break;
	}

	if (!g_Config.bShaderCache) {
		// Only developers should ever see this.
		g_OSD.Show(OSDType::MESSAGE_WARNING, "Shader cache is disabled (developer)");
	}

	if (!g_Config.bHardwareTransform) {
		// Only developers should ever see this.
		g_OSD.Show(OSDType::MESSAGE_WARNING, "Hardware transform is disabled (developer)");
	}

	if (!g_Config.bFastMemory) {
		// Only developers should ever see this.
		g_OSD.Show(OSDType::MESSAGE_WARNING, "Fast memory is disabled (developer)");
	}

	if (g_Config.bTiltInputEnabled && g_Config.iTiltInputType != 0 && System_GetPropertyBool(SYSPROP_HAS_ACCELEROMETER)) {
		auto co = GetI18NCategory(I18NCat::CONTROLS);
		auto di = GetI18NCategory(I18NCat::DIALOG);
		g_OSD.Show(OSDType::MESSAGE_INFO, ApplySafeSubstitutions("%1: %2", co->T("Tilt control"), di->T("Enabled")), "", "I_CONTROLLER", 2.5f, "tilt");
	}

	// The PSP's game start intro, while the game boots: for games not started from the XMB (which
	// plays it itself), not the XMB itself, and not on a reset.
	if (g_Config.bGameBootAnimation && !bootIsReset_ && !launchedFromVSH_ && vshmainArgs_.empty() &&
		!equalsNoCase(filename.GetFilename(), "vshmain.prx") && filename.GetFileExtension() != ".ppdmp" &&
		filename.GetFileExtension() != ".ppst" && GameBootAnimation::Available()) {
		if (!gameBoot_) {
			gameBoot_ = std::make_unique<GameBootAnimation>();
		}
		gameBoot_->Start();
	}

	currentMIPS = &mipsr4k;

	CoreParameter coreParam{};
	coreParam.cpuCore = (CPUCore)g_Config.iCpuCore;
	coreParam.bUseVertexDecoderJit = System_GetPropertyBool(SYSPROP_CAN_JIT);
	coreParam.gpuCore = GPUCORE_GLES;
	switch (GetGPUBackend()) {
	case GPUBackend::DIRECT3D11:
		coreParam.gpuCore = GPUCORE_DIRECTX11;
		break;
	case GPUBackend::OPENGL:
		coreParam.gpuCore = GPUCORE_GLES;
		break;
#if !PPSSPP_PLATFORM(UWP)
	case GPUBackend::VULKAN:
		coreParam.gpuCore = GPUCORE_VULKAN;
		break;
#endif
	case GPUBackend::METAL:
		coreParam.gpuCore = GPUCORE_METAL;
		break;
	}

	// Preserve the existing graphics context.
	coreParam.graphicsContext = PSP_CoreParameter().graphicsContext;
	coreParam.enableSound = g_Config.bEnableSound;
	coreParam.fileToStart = filename;
	coreParam.mountIso = mountIso_;
	coreParam.umdAutoboot = umdAutoboot_;
	coreParam.launchedFromVSH = launchedFromVSH_;
	coreParam.vshmainArgs = vshmainArgs_;
	coreParam.mountRoot = g_Config.mountRoot;
	coreParam.startBreak = !g_Config.bAutoRun;
	coreParam.updateRecent = !g_emuScreenAutomation.noRecent;
	coreParam.headLess = false;
#ifdef _DEBUG
	if (filename.GetFileExtension() == ".ppst") {
		// Runs without the game, for debugging graphics in games we don't have. See docs/debugging.md.
		coreParam.bootFromState = true;
		// Release builds can't boot it, and share the list.
		coreParam.updateRecent = false;
	}
#endif

	if (g_Config.iInternalResolution == 0) {
		coreParam.renderWidth = g_display.pixel_xres;
		coreParam.renderHeight = g_display.pixel_yres;
	} else {
		if (g_Config.iInternalResolution < 0)
			g_Config.iInternalResolution = 1;
		coreParam.renderWidth = 480 * g_Config.iInternalResolution;
		coreParam.renderHeight = 272 * g_Config.iInternalResolution;
	}
	coreParam.pixelWidth = g_display.pixel_xres;
	coreParam.pixelHeight = g_display.pixel_yres;

	stockLayoutCreatedPreBoot_ = false;

	// PSP_InitStart can't really fail anymore, unless it's called at the wrong time. It just starts the loader thread.
	if (!PSP_InitStart(coreParam)) {
		bootPending_ = false;
		ERROR_LOG(Log::Boot, "InitStart ProcessGameBoot error: %s", errorMessage_.c_str());
		ERROR_LOG(Log::System, "[SESSION] Launch FAILED | file %s | error: PSP_InitStart failed", filename.c_str());
		return;
	}

	_dbg_assert_(loadingViewVisible_);
	_dbg_assert_(loadingViewColor_);

	if (gameBoot_ && gameBoot_->IsPlaying()) {
		showLoadingViewAfterGameBoot_ = true;
	} else {
		ShowLoadingView();
	}

	screenManager()->getDrawContext()->ResetStats();

	System_PostUIMessage(UIMessage::GAME_SELECTED, filename.c_str());
}

void EmuScreen::ShowLoadingView() {
	if (loadingViewColor_) {
		loadingViewColor_->Divert(0xFFFFFFFF, 0.75f);
	}
	if (loadingViewVisible_) {
		loadingViewVisible_->Divert(UI::V_VISIBLE, 0.75f);
	}
}

// Only call this on successful boot.
void EmuScreen::bootComplete() {
	__DisplayListenFlip([](void *userdata) {
		EmuScreen *scr = (EmuScreen *)userdata;
		scr->HandleFlip();
	}, (void *)this);

	// Initialize retroachievements, now that we're on the right thread.
	if (g_Config.bAchievementsEnable) {
		std::string errorString;
		Achievements::SetGame(PSP_CoreParameter().fileToStart, PSP_CoreParameter().fileType, PSP_LoadedFile());
	}

	// We don't want to boot with the wrong game specific config, so wait until info is ready.
	// TODO: Actually, we read this info again during bootup, so this is not really necessary.
	auto sc = GetI18NCategory(I18NCat::SCREEN);
	auto dev = GetI18NCategory(I18NCat::DEVELOPER);

	if (g_paramSFO.IsValid()) {
		g_Discord.SetPresenceGame(SanitizeString(g_paramSFO.GetValueString("TITLE"), StringRestriction::NoLineBreaksOrSpecials));
		std::string gameTitle = SanitizeString(g_paramSFO.GetValueString("TITLE"), StringRestriction::NoLineBreaksOrSpecials, 0, 32);
		std::string id = g_paramSFO.GetValueString("DISC_ID");
		extraAssertInfoStr_ = id + " " + gameTitle;
		SetExtraAssertInfo(extraAssertInfoStr_.c_str());
		SaveState::Rescan(SaveState::GetGamePrefix(g_paramSFO));
	} else {
		g_Discord.SetPresenceGame(sc->T("Untitled PSP game"));
	}

	UpdateUIState(UISTATE_INGAME);
	System_Notify(SystemNotification::BOOT_DONE);
	System_Notify(SystemNotification::DISASSEMBLY);

	NOTICE_LOG(Log::Boot, "Booted %s...", PSP_CoreParameter().fileToStart.c_str());

	// PPSSPP Classic fork: session lines for the auto log
	// (PSP/SYSTEM/CryOfAbyssTEAM.log), modelled on the Nostalgia
	// PS1 app's session logging: what game, from what file, with
	// the settings actually in force - plus the UI anomaly check.
	{
		// Every special-UI game intentionally uses the Dual Layout
		// (Layout 2 khusus) now, racing overlays included.
		const bool specialUi = false;
		if (stockLayoutCreatedPreBoot_ && specialUi) {
			// The startup-flash failure mode: stock controls were
			// created (and drawn) before this game's identity was
			// known, even though the game uses a special UI.
			ERROR_LOG(Log::System, "[UI-ANOMALY] Stock Dual Layout was created before the game identity was known, on a special-UI game (%s) - startup flash of stock controls", g_paramSFO.GetValueString("DISC_ID").c_str());
		}
		stockLayoutCreatedPreBoot_ = false;

		const char *touchUi = IsGodOfWarGame() ? "Dual Layout: GoW Layout 2 khusus"
			: IsTheWarriorsGame() ? "Dual Layout: The Warriors Layout 2 khusus"
			: IsTekken6Game() ? "Dual Layout: Tekken 6 Layout 2 khusus"
			: IsGuitarHeroGame() ? "Dual Layout: Guitar Hero Layout 2 khusus"
			: IsFFType0Game() ? "Dual Layout: FF Type-0 Layout 2 combo L+R"
			: IsSegaRallyGame() ? "Dual Layout: SEGA Rally Revo Layout 2 khusus"
			: IsJuicedEliminatorGame() ? "Dual Layout: Juiced Eliminator Layout 2 khusus"
			: IsJuiced2Game() ? "Dual Layout: Juiced 2 Layout 2 khusus"
			: IsMCLARemixGame() ? "Dual Layout: MCLA Layout 2 khusus" : "stock Dual Layout";
		const char *backend = g_Config.bSoftwareRendering ? "Software"
			: GetGPUBackend() == GPUBackend::VULKAN ? "Vulkan"
			: GetGPUBackend() == GPUBackend::OPENGL ? "OpenGL"
			: GetGPUBackend() == GPUBackend::DIRECT3D11 ? "Direct3D11" : "Metal";
		std::string title = g_paramSFO.IsValid()
			? SanitizeString(g_paramSFO.GetValueString("TITLE"), StringRestriction::NoLineBreaksOrSpecials) : std::string();
		NOTICE_LOG(Log::System, "[SESSION] Launch | '%s' | %s | %s | %lld bytes",
			title.c_str(), g_paramSFO.GetValueString("DISC_ID").c_str(),
			PSP_CoreParameter().fileToStart.c_str(),
			(long long)File::GetFileSize(PSP_CoreParameter().fileToStart));
		NOTICE_LOG(Log::System, "[SESSION] Settings | backend %s | resScale %d | texFilter %d | aniso %d | frameskip %d auto %d | texReplace %d | vsync %d | fpsCounter %d | touchUI %s",
			backend, g_Config.iInternalResolution, g_Config.iTexFiltering, g_Config.iAnisotropyLevel,
			g_Config.iFrameSkip, g_Config.bAutoFrameSkip ? 1 : 0, g_Config.bReplaceTextures ? 1 : 0,
			g_Config.bVSync ? 1 : 0, g_Config.iShowStatusFlags != 0 ? 1 : 0, touchUi);
		NOTICE_LOG(Log::System, "[SESSION] Started OK | %s", g_paramSFO.GetValueString("DISC_ID").c_str());
	}
	bool stateLoadStarted = false;
	if (PSP_CoreParameter().bootFromState) {
		// On a reset too, there's nothing else to run.
		stateLoadStarted = SaveState::Load(PSP_CoreParameter().fileToStart, -1, [this](SaveState::Status status, std::string_view message, std::string_view metadata) {
			SetAutomationReady();
			ShowMessageAfterSaveStateAction(status, message, metadata);
		});
	} else if (!Achievements::HardcoreModeActive() && !bootIsReset_) {
		// Don't auto-load savestates in hardcore mode.
		stateLoadStarted = AutoLoadSaveState();
	}
	if (!stateLoadStarted) {
		SetAutomationReady();
	}

#ifndef MOBILE_DEVICE
	if (g_Config.bFirstRun) {
		g_OSD.Show(OSDType::MESSAGE_INFO, sc->T("PressESC", "Press ESC to open the pause menu"));
	}
#endif

#if !PPSSPP_PLATFORM(UWP)
	if (GetGPUBackend() == GPUBackend::OPENGL) {
		const char *renderer = gl_extensions.model;
		if (strstr(renderer, "Chainfire3D") != 0) {
			g_OSD.Show(OSDType::MESSAGE_WARNING, sc->T("Chainfire3DWarning", "WARNING: Chainfire3D detected, may cause problems"), 10.0f);
		} else if (strstr(renderer, "GLTools") != 0) {
			g_OSD.Show(OSDType::MESSAGE_WARNING, sc->T("GLToolsWarning", "WARNING: GLTools detected, may cause problems"), 10.0f);
		}

		if (g_Config.bGfxDebugOutput) {
			g_OSD.Show(OSDType::MESSAGE_WARNING, "WARNING: GfxDebugOutput is enabled via ppsspp.ini. Things may be slow.", 10.0f);
		}
	}
#endif

	if (Core_GetPowerSaving()) {
		auto sy = GetI18NCategory(I18NCat::SYSTEM);
#ifdef __ANDROID__
		g_OSD.Show(OSDType::MESSAGE_WARNING, sy->T("WARNING: Android battery save mode is on"), 2.0f, "core_powerSaving");
#else
		g_OSD.Show(OSDType::MESSAGE_WARNING, sy->T("WARNING: Battery save mode is on"), 2.0f, "core_powerSaving");
#endif
	}

	if (g_Config.bStereoRendering) {
		auto gr = GetI18NCategory(I18NCat::GRAPHICS);
		auto di = GetI18NCategory(I18NCat::DIALOG);
		// Stereo rendering is experimental, so let's notify the user it's being used.
		// Carefully reuse translations for this rare warning.
		g_OSD.Show(OSDType::MESSAGE_WARNING, std::string(gr->T("Stereo rendering")) + ": " + std::string(di->T("Enabled")));
	}

	if (g_Config.b3DCameraHacks && System_GetPropertyInt(SYSPROP_DEVICE_TYPE) != DEVICE_TYPE_VR) {
		// They change how games look, so say they're on.
		auto gr = GetI18NCategory(I18NCat::GRAPHICS);
		auto di = GetI18NCategory(I18NCat::DIALOG);
		g_OSD.Show(OSDType::MESSAGE_WARNING, std::string(gr->T("3D camera hacks")) + ": " + std::string(di->T("Enabled")));
	}

	saveStateSlot_ = SaveState::GetCurrentSlot();

	if (loadingViewColor_)
		loadingViewColor_->Divert(0x00FFFFFF, 0.2f);
	if (loadingViewVisible_)
		loadingViewVisible_->Divert(UI::V_INVISIBLE, 0.2f);

	std::string gameID = g_paramSFO.GetValueString("DISC_ID");
	g_Config.TimeTracker().Start(gameID);

	bootIsReset_ = false;

	// Upload any overlay art that finished decoding during boot, so
	// the first controls already draw the real PNGs.
	PreloadSpecialOverlayTextures();
	// Reset views in case controls are in a different place.
	RequestRecreateViews("boot-complete");
}

EmuScreen::~EmuScreen() {
	// PPSSPP Classic fork: session line for the auto log - the
	// emulation screen is being torn down (exit to menu / app exit)
	// without a boot failure having been recorded for this session.
	NOTICE_LOG(Log::System, "[SESSION] Exit | %s | emulation screen closed (clean exit)", g_paramSFO.GetValueString("DISC_ID").c_str());
	g_controlMapper.RemoveListener(this);

	std::string gameID = g_paramSFO.GetValueString("DISC_ID");
	g_Config.TimeTracker().Stop(gameID);

	if (bootPending_) {
		// We quit during boot (maybe from the background). PSP_Shutdown below waits for the loader thread.
		ERROR_LOG(Log::G3D, "Quit during boot");
		bootPending_ = false;
	}

	// TODO: We need to somehow handle exit callbacks here, too.

	Achievements::UnloadGame();
	PSP_Shutdown(true);

	// If achievements are disabled in the global config, let's shut it down here.
	if (!g_Config.bAchievementsEnable) {
		Achievements::Shutdown();
	}

	_dbg_assert_(coreState == CORE_POWERDOWN);

	System_PostUIMessage(UIMessage::GAME_SELECTED, "");

	g_OSD.ClearAchievementStuff();

	SetExtraAssertInfo(nullptr);
	SetAssertCancelCallback(nullptr, nullptr);

	g_logManager.DisableOutput(LogOutput::RingBuffer);

#ifndef MOBILE_DEVICE
	if (g_Config.bDumpFrames && startDumping_)
	{
		avi.Stop();
		g_OSD.Show(OSDType::MESSAGE_INFO, "AVI Dump stopped.", 2.0f);
		startDumping_ = false;
	}
#endif

	if (GetUIState() == UISTATE_EXIT)
		g_Discord.ClearPresence();
	else
		g_Discord.SetPresenceMenu();

	// This makes sure that the recents list is updated, among other things.
	g_Config.Save("exitGame");
}

void EmuScreen::dialogFinished(const Screen *dialog, DialogResult result) {
	std::string_view tag = dialog->tag();
	if (tag == "TextEditPopup") {
		// Chat message finished.
		return;
	}

	// Returning to the PauseScreen, unless we're stepping, means we should go back to controls.
	UI::EnableFocusMovement(false);

	// TODO: improve the way with which we got commands from PauseMenu.
	// DR_CANCEL/DR_BACK means clicked on "continue", DR_OK means clicked on "back to menu",
	// DR_YES means a message sent to PauseMenu by System_PostUIMessage.
	// Other popups shown over the game finish with DR_OK too, which says nothing about leaving.
	const bool pauseExit = tag == "GamePause" && result == DR_OK;
	if ((pauseExit || quit_) && !bootPending_) {
		leaveGame();
		quit_ = false;
	} else {
		RequestRecreateViews(std::string("dialog-finished:") + std::string(tag));
	}

	SetExtraAssertInfo(extraAssertInfoStr_.c_str());
}

void EmuScreen::focusChanged(ScreenFocusChange focusChange) {
	UIScreen::focusChanged(focusChange);

	std::string gameID = g_paramSFO.GetValueString("DISC_ID");
	if (gameID.empty()) {
		// startup or shutdown
		return;
	}
	switch (focusChange) {
	case ScreenFocusChange::FOCUS_LOST_TOP:
		g_Config.TimeTracker().Stop(gameID);
		break;
	case ScreenFocusChange::FOCUS_BECAME_TOP:
		g_Config.TimeTracker().Start(gameID);
		break;
	}
}

void EmuScreen::sendMessage(UIMessage message, const char *value) {
	// External commands, like from the Windows UI.
	// This happens on the main thread.
	if (message == UIMessage::REQUEST_GAME_PAUSE && screenManager()->topScreen() == this) {
		screenManager()->push(new GamePauseScreen(gamePath_, bootPending_));
	} else if (message == UIMessage::REQUEST_GAME_STOP && value && !strcmp(value, "confirm")) {
		// From a menu or shortcut (like Ctrl+W): ask the way the pause screen's Exit does.
		if (!bootPending_) {
			ConfirmAndStopGame(screenManager());
		}
	} else if (message == UIMessage::REQUEST_GAME_STOP) {
		// We will push MainScreen in update().
		if (bootPending_) {
			WARN_LOG(Log::Loader, "Can't stop during a pending boot");
			return;
		}
		// Give the game a chance to run its registered exit callback before tearing things down.
		// If the dispatch took, we keep running emulation; ActionAfterExitCallback (or a direct
		// sceKernelExitGame from inside the callback) flips coreState to CORE_POWERDOWN, and
		// checkPowerDown() then switches us to MainScreen as usual. Pressing stop again while
		// the callback is in flight, or stopping a non-running core, falls through to immediate shutdown.
		if (coreState == CORE_RUNNING_CPU && !__KernelIsExitCallbackPending() && __KernelInvokeRegisteredExitCallback()) {
			INFO_LOG(Log::Loader, "REQUEST_GAME_STOP: running exit callback before shutdown.");
		} else {
			// No callback (or already in flight, or core not running) - the destructor will take care of shutting down.
			leaveGame();
		}
	} else if (message == UIMessage::REQUEST_GAME_RESET && value && !strcmp(value, "confirm")) {
		// From a menu or shortcut (like Ctrl+B on Windows): ask the way the pause screen does.
		if (!bootPending_) {
			ConfirmAndResetGame(screenManager());
		}
	} else if (message == UIMessage::REQUEST_GAME_RESET) {
		if (bootPending_) {
			WARN_LOG(Log::Loader, "Can't reset during a pending boot");
			return;
		}
		Achievements::UnloadGame();
		PSP_Shutdown(true);
		UI::EnableFocusMovement(false);

		// Restart the boot process
		bootPending_ = true;
		bootIsReset_ = true;
		RequestRecreateViews("game-reset", true);
		_dbg_assert_(coreState == CORE_POWERDOWN);
		if (!PSP_InitStart(PSP_CoreParameter())) {
			bootPending_ = false;
			WARN_LOG(Log::Loader, "Error resetting");
			screenManager()->switchScreen(new MainScreen());
			return;
		}
	} else if (message == UIMessage::REQUEST_GAME_BOOT) {
		INFO_LOG(Log::Loader, "EmuScreen received REQUEST_GAME_BOOT: %s", value);

		// Waiting for iCloud to download a game hasn't started anything, so another game can replace it.
		if (bootPending_ && !waitedForCloudDownload_) {
			ERROR_LOG(Log::Loader, "Can't boot a new game during a pending boot");
			return;
		}
		// TODO: Ignore or not if it's the same game that's already running?
		if (gamePath_ == Path(value)) {
			WARN_LOG(Log::Loader, "Game already running, ignoring");
			return;
		}

		// TODO: Create a path first and
		Path newGamePath(value);

		// When running from a state without its game, another state is likely from another game, so boot that one.
		if (newGamePath.GetFileExtension() == ".ppst" && !PSP_CoreParameter().bootFromState) {
			// TODO: Should verify that it's for the correct game....
			INFO_LOG(Log::Loader, "New game is a save state - just load it.");
			SaveState::Load(newGamePath, -1, [](SaveState::Status status, std::string_view message, std::string_view metadata) {
				Core_Resume();
				System_Notify(SystemNotification::DISASSEMBLY);
			});
		} else {
			Achievements::UnloadGame();
			if (PSP_GetBootState() != BootState::Off) {
				PSP_Shutdown(true);
			}
			waitedForCloudDownload_ = false;

			// OK, now pop any open settings screens and stuff that are running above us.
			// Otherwise, we can get strange results with game-specific settings.
			screenManager()->cancelScreensAbove(this);

			bootPending_ = true;
			bootIsReset_ = false;
			gamePath_ = newGamePath;
			mountIso_.clear();
			umdAutoboot_.reset();
			launchedFromVSH_.reset();
			vshmainArgs_.clear();
		}
	} else if (message == UIMessage::CONFIG_LOADED) {
		// In case we need to position touch controls differently.
		RequestRecreateViews("config-loaded", true);
	} else if (message == UIMessage::SHOW_CONTROL_MAPPING && screenManager()->topScreen() == this) {
		UpdateUIState(UISTATE_PAUSEMENU);
		screenManager()->push(new ControlMappingScreen(gamePath_));
	} else if (message == UIMessage::SHOW_DISPLAY_LAYOUT_EDITOR && screenManager()->topScreen() == this) {
		UpdateUIState(UISTATE_PAUSEMENU);
		screenManager()->push(new DisplayLayoutScreen(gamePath_));
	} else if (message == UIMessage::SHOW_SETTINGS && screenManager()->topScreen() == this) {
		UpdateUIState(UISTATE_PAUSEMENU);
		screenManager()->push(new GameSettingsScreen(gamePath_));
	} else if (message == UIMessage::REQUEST_GPU_DUMP_NEXT_FRAME) {
		if (gpu)
			gpu->DumpNextFrame();
	} else if (message == UIMessage::REQUEST_CLEAR_JIT) {
		if (!bootPending_) {
			currentMIPS->ClearJitCacheDeferred();
			if (PSP_IsInited()) {
				currentMIPS->UpdateCore((CPUCore)g_Config.iCpuCore);
			}
		}
	} else if (message == UIMessage::WINDOW_MINIMIZED) {
		if (!strcmp(value, "true")) {
			gstate_c.skipDrawReason |= SKIPDRAW_WINDOW_MINIMIZED;
		} else {
			gstate_c.skipDrawReason &= ~SKIPDRAW_WINDOW_MINIMIZED;
		}
	} else if (message == UIMessage::SHOW_CHAT_SCREEN) {
		if (g_Config.bEnableNetworkChat && !g_Config.bShowImDebugger) {
			// The chat menu is there whenever chat is enabled, also with the button set to None.
			if (!chatMenu_)
				RequestRecreateViews("chat-menu-create", true);

			if (System_GetPropertyInt(SYSPROP_DEVICE_TYPE) == DEVICE_TYPE_DESKTOP) {
				// temporary workaround for hotkey its freeze the ui when open chat screen using hotkey and native keyboard is enable
				if (g_Config.bBypassOSKWithKeyboard) {
					// TODO: Make translatable.
					g_OSD.Show(OSDType::MESSAGE_INFO, "Disable \"Use system native keyboard\" to use chat hotkey", 2.0f, "chatHotKey");
				} else {
					OpenChat(true);
				}
			} else {
				OpenChat(false);
			}
		} else if (!g_Config.bEnableNetworkChat) {
			if (chatMenu_) {
				RequestRecreateViews("chat-menu-remove", true);
			}
		}
	} else if (message == UIMessage::APP_RESUMED && screenManager()->topScreen() == this) {
		if (System_GetPropertyInt(SYSPROP_DEVICE_TYPE) == DEVICE_TYPE_TV) {
			// A TV has no built-in back button, so this is the fallback way to get into the menu.
			// Don't do it on the first resume though, in case we launch directly into emuscreen, like from a frontend - see #18926
			if (!equals(value, "first")) {
				screenManager()->push(new GamePauseScreen(gamePath_, bootPending_));
			}
		}
	} else if (message == UIMessage::REQUEST_PLAY_SOUND) {
		if (g_Config.bAchievementsSoundEffects && g_Config.bEnableSound) {
			float achievementVolume = Volume100ToMultiplier(g_Config.iAchievementVolume);
			// TODO: Handle this some nicer way.
			if (!strcmp(value, "achievement_unlocked")) {
				g_BackgroundAudio.SFX().Play(UI::UISound::ACHIEVEMENT_UNLOCKED, achievementVolume);
			}
			if (!strcmp(value, "leaderboard_submitted")) {
				g_BackgroundAudio.SFX().Play(UI::UISound::LEADERBOARD_SUBMITTED, achievementVolume);
			}
		}
	}
}

// TODO: We should replace the "fpsLimit" system with a speed factor.
static void ShowFpsLimitNotice() {
	int percent = 100;

	switch (PSP_CoreParameter().fpsLimit) {
	case FPSLimit::CUSTOM1:
		percent = g_Config.iAltSpeedPercent1;
		break;
	case FPSLimit::CUSTOM2:
		percent = g_Config.iAltSpeedPercent2;
		break;
	default:
		break;
	}

	// Now display it.

	char temp[51];
	snprintf(temp, sizeof(temp), "%d%%", percent);
	g_OSD.Show(OSDType::STATUS_ICON, temp, "", "I_FAST_FORWARD", 1.5f, "altspeed");
	g_OSD.SetFlags("altspeed", OSDMessageFlags::Transparent);
}

// NOTE: This is unsynchronized! We should have as little as possible in here.
void EmuScreen::OnVKey(VirtKey virtualKeyCode, bool down) {
	if (!IsOnTop())
		return;
	std::lock_guard<std::mutex> lock(queuedVirtKeysLock_);
	queuedVirtKeys_.push_back(std::make_pair(virtualKeyCode, down));
}

void EmuScreen::ProcessQueuedVKeys() {
	std::vector<std::pair<VirtKey, bool>> dequeued;
	{
		std::lock_guard<std::mutex> lock(queuedVirtKeysLock_);
		dequeued = std::move(queuedVirtKeys_);
		queuedVirtKeys_.clear();
	}

	for (auto iter : dequeued) {
		ProcessVKey(iter.first, iter.second);
	}
}

// Synchronized processing of virtkeys.
void EmuScreen::ProcessVKey(VirtKey virtKey, bool down) {
	auto mc = GetI18NCategory(I18NCat::MAPPABLECONTROLS);
	auto sc = GetI18NCategory(I18NCat::SCREEN);

	switch (virtKey) {
	case VIRTKEY_PAUSE:
		// Note: We don't check NetworkWarnUserIfOnlineAndCantSpeed, because we can keep
		// running in the background of the menu.
		if (down) {
			pauseTrigger_ = true;
		}
		break;

	case VIRTKEY_SCREENSHOT:
		if (down) {
			TakeUserScreenshot();
		}
		break;

	case VIRTKEY_CREATE_FRAME_DUMP:
		if (down) {
			if (!gpu) {
				return;
			}
			// Not opened right away, which would interrupt the game.
			gpu->GetRecorder()->RecordNextFrame([](const Path &dumpPath) {
				OnFrameDumpCreated(dumpPath, false);
			});
		}
		break;

	case VIRTKEY_TOGGLE_TILT:
		if (down) {
			g_Config.bTiltInputEnabled = !g_Config.bTiltInputEnabled;
			if (!g_Config.bTiltInputEnabled) {
				// Reset whatever got tilted.
				switch (g_Config.iTiltInputType) {
				case TILT_ANALOG:
					__CtrlSetAnalogXY(CTRL_STICK_LEFT, 0, 0);
					break;
				case TILT_ANALOG_RIGHT:
					__CtrlSetAnalogXY(CTRL_STICK_RIGHT, 0, 0);
					break;
				case TILT_ACTION_BUTTON:
					__CtrlUpdateButtons(0, CTRL_CROSS | CTRL_CIRCLE | CTRL_SQUARE | CTRL_TRIANGLE);
					break;
				case TILT_DPAD:
					__CtrlUpdateButtons(0, CTRL_UP | CTRL_DOWN | CTRL_LEFT | CTRL_RIGHT);
					break;
				case TILT_TRIGGER_BUTTONS:
					__CtrlUpdateButtons(0, CTRL_LTRIGGER | CTRL_RTRIGGER);
					break;
				}
			}
		}
		break;
	case VIRTKEY_OPENCHAT:
		if (down) {
			if (g_Config.bEnableNetworkChat && !g_Config.bShowImDebugger) {
				UI::EventParams e{};
				g_controlMapper.ForceReleaseVKey(VIRTKEY_OPENCHAT);
				// The key press that opens the chat also arrives as a character, right after.
				ignoreCharsUntil_ = time_now_d() + 0.2;
				OpenChat(true);
			}
		}
		break;

	case VIRTKEY_AXIS_SWAP_TOGGLE:
		if (down) {
			g_controlMapper.ToggleSwapAxes();
			g_OSD.Show(OSDType::MESSAGE_INFO, mc->T("AxisSwap"));  // best string we have.
		}
		break;

	case VIRTKEY_DEVMENU:
		if (down) {
			UI::EventParams e{};
			OnDevMenu.Trigger(e);
		}
		break;

	case VIRTKEY_TOGGLE_MOUSE:
		if (down) {
			g_Config.bMouseControl = !g_Config.bMouseControl;
		}
		break;

	case VIRTKEY_TEXTURE_DUMP:
		if (down) {
			g_Config.bSaveNewTextures = !g_Config.bSaveNewTextures;
			if (g_Config.bSaveNewTextures) {
				g_OSD.Show(OSDType::MESSAGE_SUCCESS, sc->T("saveNewTextures_true", "Textures will now be saved to your storage"), 2.0, "savetexturechanged");
			} else {
				g_OSD.Show(OSDType::MESSAGE_INFO, sc->T("saveNewTextures_false", "Texture saving was disabled"), 2.0, "savetexturechanged");
			}
			System_PostUIMessage(UIMessage::GPU_CONFIG_CHANGED);
		}
		break;

	case VIRTKEY_TEXTURE_REPLACE:
		if (down) {
			g_Config.bReplaceTextures = !g_Config.bReplaceTextures;
			if (g_Config.bReplaceTextures) {
				g_OSD.Show(OSDType::MESSAGE_SUCCESS, sc->T("replaceTextures_true", "Texture replacement enabled"), 2.0, "replacetexturechanged");
			} else {
				g_OSD.Show(OSDType::MESSAGE_INFO, sc->T("replaceTextures_false", "Textures are no longer being replaced"), 2.0, "replacetexturechanged");
			}
			System_PostUIMessage(UIMessage::GPU_CONFIG_CHANGED);
		}
		break;

	case VIRTKEY_MUTE_TOGGLE:
		if (down) {
			g_Config.bEnableSound = !g_Config.bEnableSound;
		}
		break;

	// These change the layout the game is shown with, which on a TV isn't the device orientation's.
	case VIRTKEY_SCREEN_ROTATION_VERTICAL:
		if (down) {
			DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GameLayoutOrientation());
			config.iInternalScreenRotation = ROTATION_LOCKED_VERTICAL;
		}
		break;
	case VIRTKEY_SCREEN_ROTATION_VERTICAL180:
		if (down) {
			DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GameLayoutOrientation());
			config.iInternalScreenRotation = ROTATION_LOCKED_VERTICAL180;
		}
		break;
	case VIRTKEY_SCREEN_ROTATION_HORIZONTAL:
		if (down) {
			DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GameLayoutOrientation());
			config.iInternalScreenRotation = ROTATION_LOCKED_HORIZONTAL;
		}
		break;
	case VIRTKEY_SCREEN_ROTATION_HORIZONTAL180:
		if (down) {
			DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GameLayoutOrientation());
			config.iInternalScreenRotation = ROTATION_LOCKED_HORIZONTAL180;
		}
		break;

	case VIRTKEY_TOGGLE_WLAN:
		if (down) {
			// Let's not allow the user to toggle wlan while connected, could get confusing.
			if (!g_netInited) {
				auto n = GetI18NCategory(I18NCat::NETWORKING);
				auto di = GetI18NCategory(I18NCat::DIALOG);
				g_Config.bEnableWlan = !g_Config.bEnableWlan;
				if (g_Config.bEnableWlan) {
					System_RequestLocalNetworkPermission();
				}
				// Try to avoid adding more strings so we piece together a message from existing ones.
				g_OSD.Show(OSDType::MESSAGE_INFO, StringFromFormat(
					"%s: %s", n->T_cstr("Enable networking"), g_Config.bEnableWlan ? di->T_cstr("Enabled") : di->T_cstr("Disabled")), 2.0, "toggle_wlan");
			}
		}
		break;

	// VIRTKEY_TOGGLE_FULLSCREEN is handled by GlobalListener in NativeApp.cpp, so it also works in the menus.

	case VIRTKEY_TOGGLE_TOUCH_CONTROLS:
		if (down) {
			if (g_Config.bShowTouchControls) {
				// This just messes with opacity if enabled, so you can touch the screen again to bring them back.
				if (GamepadGetOpacity() < 0.01f) {
					GamepadTouch();
				} else {
					GamepadResetTouch();
				}
			} else {
				// If touch controls are disabled though, they'll get enabled.
				g_Config.bShowTouchControls = true;
				RequestRecreateViews("touch-controls-enabled");
				GamepadTouch();
			}
		}
		break;

	case VIRTKEY_REWIND:
		if (down) {
			if (!Achievements::WarnUserIfHardcoreModeActive(false) && !NetworkWarnUserIfOnlineAndCantSavestate() && !bootPending_) {
				if (SaveState::CanRewind()) {
					SaveState::Rewind(&ShowMessageAfterSaveStateAction);
				} else {
					g_OSD.Show(OSDType::MESSAGE_WARNING, sc->T("norewind", "No rewind save states available"), 2.0, "norewind");
				}
			}
		}
		break;

	case VIRTKEY_PAUSE_NO_MENU:
		if (down) {
			if (!NetworkWarnUserIfOnlineAndCantSpeed()) {
				// We re-use debug break/resume to implement pause/resume without a menu.
				if (coreState == CORE_STEPPING_CPU) {  // should we check reason?
					Core_Resume();
				} else {
					Core_Break(BreakReason::UIPause);
				}
			}
		}
		break;

	case VIRTKEY_EXIT_APP:
		if (down) {
			if (!bootPending_) {
				std::string confirmExitMessage = GetConfirmExitMessage();
				if (!confirmExitMessage.empty()) {
					auto di = GetI18NCategory(I18NCat::DIALOG);
					auto mm = GetI18NCategory(I18NCat::MAINMENU);
					confirmExitMessage += '\n';
					confirmExitMessage += di->T("Are you sure you want to exit?");
					screenManager()->push(new UI::MessagePopupScreen(di->T("Exit"), confirmExitMessage, di->T("Yes"), di->T("No"), [](bool result) {
						if (result) {
							System_ExitApp();
						}
					}));
				} else {
					System_ExitApp();
				}
			}
		}
		break;

	case VIRTKEY_FRAME_ADVANCE:
		if (down) {
			// Can't do this reliably in an async fashion, so we just set a variable.
			// Is this used by anyone? There's no user-friendly way to resume, other than PAUSE_NO_MENU or the debugger.
			if (!NetworkWarnUserIfOnlineAndCantSpeed()) {
				if (Core_IsStepping()) {
					Core_Resume();
					frameStep_ = true;
				} else {
					Core_Break(BreakReason::FrameAdvance);
				}
			}
		}
		break;

	case VIRTKEY_SPEED_TOGGLE:
		if (down) {
			if (!NetworkWarnUserIfOnlineAndCantSpeed()) {
				// Cycle through enabled speeds.
				if (PSP_CoreParameter().fpsLimit == FPSLimit::NORMAL && g_Config.iAltSpeedPercent1 >= 0) {
					PSP_CoreParameter().fpsLimit = FPSLimit::CUSTOM1;
				} else if (PSP_CoreParameter().fpsLimit == FPSLimit::CUSTOM1 && g_Config.iAltSpeedPercent2 >= 0) {
					PSP_CoreParameter().fpsLimit = FPSLimit::CUSTOM2;
				} else if (PSP_CoreParameter().fpsLimit == FPSLimit::CUSTOM1 || PSP_CoreParameter().fpsLimit == FPSLimit::CUSTOM2) {
					PSP_CoreParameter().fpsLimit = FPSLimit::NORMAL;
				}

				ShowFpsLimitNotice();
			}
		}
		break;

	case VIRTKEY_RESET_EMULATION:
		if (down) {
			// Asks first, like the menus' Reset.
			System_PostUIMessage(UIMessage::REQUEST_GAME_RESET, "confirm");
		}
		break;

#ifndef MOBILE_DEVICE
	case VIRTKEY_RECORD:
		if (down) {
			if (g_Config.bDumpFrames == g_Config.bDumpAudio) {
				g_Config.bDumpFrames = !g_Config.bDumpFrames;
				g_Config.bDumpAudio = !g_Config.bDumpAudio;
			} else {
				// This hotkey should always toggle both audio and video together.
				// So let's make sure that's the only outcome even if video OR audio was already being dumped.
				if (g_Config.bDumpFrames) {
					AVIDump::Stop();
					AVIDump::Start(PSP_CoreParameter().renderWidth, PSP_CoreParameter().renderHeight);
					g_Config.bDumpAudio = true;
				} else {
					WAVDump::Reset();
					g_Config.bDumpFrames = true;
				}
			}
		}
		break;
#endif

	case VIRTKEY_SAVE_STATE:
		if (down) {
			if (!Achievements::WarnUserIfHardcoreModeActive(true) && !NetworkWarnUserIfOnlineAndCantSavestate() && !bootPending_) {
				SaveState::SaveSlot(SaveState::GetGamePrefix(g_paramSFO), g_Config.iCurrentStateSlot, &ShowMessageAfterSaveStateAction);
			}
		}
		break;
	case VIRTKEY_LOAD_STATE:
		if (down) {
			if (!Achievements::WarnUserIfHardcoreModeActive(false) && !NetworkWarnUserIfOnlineAndCantSavestate() && !bootPending_) {
				if (g_Config.bConfirmLoadState) {
					std::string prefix = SaveState::GetGamePrefix(g_paramSFO);
					int slot = g_Config.iCurrentStateSlot;
					screenManager()->push(new LoadStateConfirmScreen(prefix, slot, [prefix, slot](bool result) {
						if (result) {
							SaveState::LoadSlot(prefix, slot, &ShowMessageAfterSaveStateAction);
						}
					}));
				} else {
					SaveState::LoadSlot(SaveState::GetGamePrefix(g_paramSFO), g_Config.iCurrentStateSlot, &ShowMessageAfterSaveStateAction);
				}
			}
		}
		break;
	case VIRTKEY_PREVIOUS_SLOT:
		if (down) {
			if (!Achievements::WarnUserIfHardcoreModeActive(true) && !NetworkWarnUserIfOnlineAndCantSavestate()) {
				SaveState::PrevSlot();
				System_PostUIMessage(UIMessage::SAVESTATE_DISPLAY_SLOT);
			}
		}
		break;
	case VIRTKEY_NEXT_SLOT:
		if (down) {
			if (!Achievements::WarnUserIfHardcoreModeActive(true) && !NetworkWarnUserIfOnlineAndCantSavestate()) {
				SaveState::NextSlot();
				System_PostUIMessage(UIMessage::SAVESTATE_DISPLAY_SLOT);
			}
		}
		break;
	case VIRTKEY_FASTFORWARD:
		if (down && !NetworkWarnUserIfOnlineAndCantSpeed() && !bootPending_) {
			/*
			// This seems like strange behavior. Commented it out.
			if (coreState == CORE_STEPPING_CPU) {
				Core_Resume();
			}
			*/
			PSP_CoreParameter().fastForward = true;
		} else {
			PSP_CoreParameter().fastForward = false;
		}
		break;

	case VIRTKEY_SPEED_CUSTOM1:
		if (down && !NetworkWarnUserIfOnlineAndCantSpeed()) {
			if (PSP_CoreParameter().fpsLimit == FPSLimit::NORMAL) {
				PSP_CoreParameter().fpsLimit = FPSLimit::CUSTOM1;
				ShowFpsLimitNotice();
			}
		} else {
			if (PSP_CoreParameter().fpsLimit == FPSLimit::CUSTOM1) {
				PSP_CoreParameter().fpsLimit = FPSLimit::NORMAL;
				ShowFpsLimitNotice();
			}
		}
		break;
	case VIRTKEY_SPEED_CUSTOM2:
		if (down && !NetworkWarnUserIfOnlineAndCantSpeed()) {
			if (PSP_CoreParameter().fpsLimit == FPSLimit::NORMAL) {
				PSP_CoreParameter().fpsLimit = FPSLimit::CUSTOM2;
				ShowFpsLimitNotice();
			}
		} else {
			if (PSP_CoreParameter().fpsLimit == FPSLimit::CUSTOM2) {
				PSP_CoreParameter().fpsLimit = FPSLimit::NORMAL;
				ShowFpsLimitNotice();
			}
		}
		break;

	case VIRTKEY_RAPID_FIRE:
		__CtrlSetRapidFire(down, g_Config.iRapidFireInterval);
		break;

	default:
		break;
	}
}

void EmuScreen::OnVKeyAnalog(VirtKey virtualKeyCode, float value) {
	if (!IsOnTop())
		return;

	if (virtualKeyCode != VIRTKEY_SPEED_ANALOG) {
		return;
	}

	// We only handle VIRTKEY_SPEED_ANALOG here.

	// Xbox controllers need a pretty big deadzone here to not leave behind small values
	// on occasion when releasing the trigger. Still feels right.
	static constexpr float DEADZONE_THRESHOLD = 0.2f;
	static constexpr float DEADZONE_SCALE = 1.0f / (1.0f - DEADZONE_THRESHOLD);

	FPSLimit &limitMode = PSP_CoreParameter().fpsLimit;
	// If we're using an alternate speed already, let that win.
	if (limitMode != FPSLimit::NORMAL && limitMode != FPSLimit::ANALOG)
		return;
	// Don't even try if the limit is invalid.
	if (g_Config.iAnalogAltSpeedPercent <= 0)
		return;

	// Apply a small deadzone (against the resting position.)
	value = std::max(0.0f, (value - DEADZONE_THRESHOLD) * DEADZONE_SCALE);

	// If target is above 60, value is how much to speed up over 60.  Otherwise, it's how much slower.
	// So normalize the target.
	int target = AltSpeedPercentToFps(g_Config.iAnalogAltSpeedPercent) - 60;
	PSP_CoreParameter().analogFpsLimit = 60 + (int)(target * value);

	// If we've reset back to normal, turn it off.
	limitMode = PSP_CoreParameter().analogFpsLimit == 60 ? FPSLimit::NORMAL : FPSLimit::ANALOG;
}

InputMode EmuScreen::PassInputToMapper() const {
	const bool chatMenuOpen = chatMenu_ && chatMenu_->GetVisibility() == UI::V_VISIBLE;
	if (chatMenuOpen) {
		return InputMode::None;
	}

	return InputMode::Keyboard | InputMode::Mouse | InputMode::Other | InputMode::ImDebuggerToggle;
}

bool EmuScreen::key(const KeyInput &key) {
	// Any key skips the PSP's intro.
	if (gameBoot_ && gameBoot_->IsPlaying()) {
		if (key.flags & KeyInputFlags::DOWN) {
			gameBoot_->Stop();
		}
		return true;
	}
	// Don't type the chat hotkey into the chat it just opened.
	if ((key.flags & KeyInputFlags::CHAR) && time_now_d() < ignoreCharsUntil_) {
		return true;
	}
	bool retval = UIScreen::key(key);

	if (!retval && (key.flags & KeyInputFlags::DOWN) != 0 && UI::IsEscapeKey(key)) {
		if (chatMenu_)
			chatMenu_->Close();
		if (chatButton_)
			chatButton_->SetVisibility(UI::V_VISIBLE);
		UI::EnableFocusMovement(false);
		return true;
	}

	return retval;
}

bool EmuScreen::touch(const TouchInput &touch) {
	System_Notify(SystemNotification::ACTIVITY);

	// A tap skips the PSP's intro.
	if (gameBoot_ && gameBoot_->IsPlaying()) {
		if (touch.flags & TouchInputFlags::DOWN) {
			gameBoot_->Stop();
		}
		return true;
	}

	bool ignoreGamepad = false;

	if (chatMenu_ && chatMenu_->GetVisibility() == UI::V_VISIBLE) {
		// Avoid pressing touch button behind the chat
		if (chatMenu_->Contains(touch.x, touch.y)) {
			ignoreGamepad = true;
		}
	}

	if (touch.flags & TouchInputFlags::DOWN) {
		if (!g_Config.bShowImDebugger && !ignoreGamepad) {
			// This just prevents the gamepad from timing out.
			GamepadTouch();
		}
	}

	if (g_Config.bMouseControl && !(touch.flags & TouchInputFlags::UP) && (touch.flags & TouchInputFlags::MOUSE)) {
		// don't do anything as the mouse pointer is hidden in this case.
		// But we let touch-up events through to avoid getting stuck if the user toggles mouse control.
	} else {
		// Handle closing the chat menu if touched outside it.
		if (chatMenu_ && chatMenu_->GetVisibility() == UI::V_VISIBLE) {
			// Avoid pressing touch button behind the chat
			if (!chatMenu_->Contains(touch.x, touch.y)) {
				if ((touch.flags & TouchInputFlags::DOWN) != 0) {
					chatMenu_->Close();
					if (chatButton_)
						chatButton_->SetVisibility(UI::V_VISIBLE);
					UI::EnableFocusMovement(false);
				}
			}
		}
		return UIScreen::touch(touch);
	}
	return false;
}

// TODO: Shouldn't actually need bounds for this, Anchor can center too.
static UI::AnchorLayoutParams *AnchorInCorner(const Bounds &bounds, int corner, float xOffset, float yOffset) {
	using namespace UI;
	switch ((ScreenEdgePosition)g_Config.iChatButtonPosition) {
	case ScreenEdgePosition::BOTTOM_LEFT:   return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, xOffset, NONE, NONE, yOffset, Centering::Both);
	case ScreenEdgePosition::BOTTOM_CENTER: return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, bounds.centerX(), NONE, NONE, yOffset, Centering::Both);
	case ScreenEdgePosition::BOTTOM_RIGHT:  return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, NONE, NONE, xOffset, yOffset, Centering::Both);
	case ScreenEdgePosition::TOP_LEFT:      return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, xOffset, yOffset, NONE, NONE, Centering::Both);
	case ScreenEdgePosition::TOP_CENTER:    return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, bounds.centerX(), yOffset, NONE, NONE, Centering::Both);
	case ScreenEdgePosition::TOP_RIGHT:     return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, NONE, yOffset, xOffset, NONE, Centering::Both);
	case ScreenEdgePosition::CENTER_LEFT:   return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, xOffset, bounds.centerY(), NONE, NONE, Centering::Both);
	case ScreenEdgePosition::CENTER_RIGHT:  return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, NONE, bounds.centerY(), xOffset, NONE, Centering::Both);
	default: return new AnchorLayoutParams(WRAP_CONTENT, WRAP_CONTENT, xOffset, NONE, NONE, yOffset, Centering::Both);
	}
}

// PPSSPP Classic fork: recreation guard + overlay art preload (see
// EmuScreen.h). The signature covers everything CreateViews() bakes
// into the touch-control root; if none of it changed, the existing
// root is kept instead of being torn down and rebuilt (which made
// special-overlay controls flicker through their procedural
// fallback while their PNG art re-decoded).
std::string EmuScreen::TouchControlsSignature() {
	if (!screenManager() || !screenManager()->getUIContext()) {
		return std::string();
	}
	const DeviceOrientation orientation = GetDeviceOrientation();
	const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
	g_Config.iLayout2SpecialStore = Layout2SpecialStoreForGame();
	const TouchControlConfig &touch = g_Config.GetTouchControlsConfig(orientation);
	const TouchControlConfig &touch2 = g_Config.GetTouchControlsConfig2(orientation);
	const DisplayLayoutConfig &display = g_Config.GetDisplayLayoutConfig(orientation);

	std::string sig;
	auto addRaw = [&sig](const void *data, size_t size) {
		sig.append(static_cast<const char *>(data), size);
		sig.push_back('|');
	};
	auto addInt = [&addRaw](long long value) { addRaw(&value, sizeof(value)); };
	auto addFloat = [&addRaw](float value) { addRaw(&value, sizeof(value)); };
	auto addStr = [&sig](const std::string &value) {
		sig += value;
		sig.push_back('|');
	};
	auto addPos = [&](const ConfigTouchPos &pos) {
		addFloat(pos.x);
		addFloat(pos.y);
		addFloat(pos.scale);
		addInt(pos.show ? 1 : 0);
	};
	auto addTouchConfig = [&](const TouchControlConfig &config) {
		const ConfigTouchPos *positions[] = {
			&config.touchActionButtonCenter, &config.touchDpad,
			&config.touchActionTriangle, &config.touchActionCircle,
			&config.touchActionSquare, &config.touchActionCross,
			&config.touchDpadUp, &config.touchDpadDown,
			&config.touchDpadLeft, &config.touchDpadRight,
			&config.touchStartKey, &config.touchSelectKey,
			&config.touchHomeKey, &config.touchFastForwardKey,
			&config.touchLKey, &config.touchRKey,
			&config.touchAnalogStick, &config.touchRightAnalogStick,
			&config.touchPauseKey,
			// The Warriors Layout 2 combos: position/scale/show are
			// baked into the pad, so an editor/visibility change must
			// recreate it on return from pause.
			&config.touchWarriorsDive, &config.touchWarriorsStrong,
			&config.touchWarriorsHoldCircle, &config.touchWarriorsRage,
			&config.touchWarriorsShoulder, &config.touchWarriorsSpray,
			&config.touchWarriorsGrapple, &config.touchWarriorsSquareSquareCross,
			&config.touchTekken6Combo1, &config.touchTekken6Combo2, &config.touchTekken6Combo3, &config.touchTekken6Combo4,
			&config.touchGuitarHeroGreen, &config.touchGuitarHeroRed, &config.touchGuitarHeroYellow, &config.touchGuitarHeroBlue, &config.touchGuitarHeroOrange,
		};
		for (const ConfigTouchPos *pos : positions) {
			addPos(*pos);
		}
		for (const ConfigTouchPos &pos : config.touchCustom) {
			addPos(pos);
		}
		addFloat(config.fActionButtonSpacing);
		addFloat(config.fDpadSpacing);
		addFloat(config.fLeftStickHeadScale);
		addFloat(config.fRightStickHeadScale);
		addInt(config.bHideStickBackground ? 1 : 0);
		addInt(config.bShowTouchCircle ? 1 : 0);
		addInt(config.bShowTouchCross ? 1 : 0);
		addInt(config.bShowTouchTriangle ? 1 : 0);
		addInt(config.bShowTouchSquare ? 1 : 0);
	};

	addInt(bootPending_ ? 1 : 0);
	addStr(gamePath_.ToString());
	addStr(g_paramSFO.IsValid() ? g_paramSFO.GetValueString("DISC_ID") : std::string("(unknown)"));
	addInt((int)orientation);
	addInt((int)LayoutMode());
	addFloat(bounds.x);
	addFloat(bounds.y);
	addFloat(bounds.w);
	addFloat(bounds.h);
	addTouchConfig(touch);
	addTouchConfig(touch2);
	addPos(g_Config.touchLayoutSwitchKey);
	for (const ConfigCustomButton &button : g_Config.CustomButton) {
		addRaw(&button.key, sizeof(button.key));
		addInt(button.image);
		addInt(button.shape);
		addInt(button.toggle ? 1 : 0);
		addInt(button.repeat ? 1 : 0);
	}
	// Both gesture zones are baked into the controls (GamepadEmuView
	// adds a GestureGamepad per enabled zone), so hash both.
	for (const GestureControlConfig &gesture : g_Config.gestureControls) {
		addInt(gesture.bGestureControlEnabled ? 1 : 0);
		addInt(gesture.iSwipeUp);
		addInt(gesture.iSwipeDown);
		addInt(gesture.iSwipeLeft);
		addInt(gesture.iSwipeRight);
		addFloat(gesture.fSwipeSensitivity);
		addFloat(gesture.fSwipeSmoothing);
		addInt(gesture.iDoubleTapGesture);
		addInt(gesture.iAnalogGesture);
		addFloat(gesture.fAnalogGestureSensitivity);
	}
	addInt(g_Config.bShowTouchControls ? 1 : 0);
	addInt(g_Config.iTouchButtonStyle);
	addInt(g_Config.bAutoCenterTouchAnalog ? 1 : 0);
	addInt(g_Config.bDisableDpadDiagonals ? 1 : 0);
	addInt(g_Config.bStickyTouchDPad ? 1 : 0);
	addInt(g_Config.bTouchGliding ? 1 : 0);
	addInt(g_Config.bRightAnalogCustom ? 1 : 0);
	addInt(g_Config.bRightAnalogDisableDiagonal ? 1 : 0);
	addInt(g_Config.iRightAnalogUp);
	addInt(g_Config.iRightAnalogDown);
	addInt(g_Config.iRightAnalogLeft);
	addInt(g_Config.iRightAnalogRight);
	addInt(g_Config.iRightAnalogPress);
	addInt(g_Config.bShowDeveloperMenu ? 1 : 0);
	addInt(g_Config.bEnableNetworkChat ? 1 : 0);
	addInt(g_Config.iChatButtonPosition);
	addInt(g_Config.iExternalDisplay);
	addStr(g_Config.sLanguageIni);
	addStr(g_Config.sThemeName);
	addInt(display.bEnableCardboardVR ? 1 : 0);
	addInt(display.iInternalScreenRotation);
	addInt(display.bRotateControlsWithScreen ? 1 : 0);
	addInt(display.bIgnoreScreenInsets ? 1 : 0);
	addStr(display.sOverlay);

	// Special-overlay layout editor overrides live in their own INI
	// files; include their contents so an editor session still
	// recreates (and applies) on return from pause.
	const char *overlayLayoutFiles[] = {
		"mcla_layout.ini", "ju2_layout.ini", "je_layout.ini", "gow_layout.ini", "sr_layout.ini", "gt_layout.ini", "opacity_layout2.ini",
	};
	for (const char *name : overlayLayoutFiles) {
		size_t size = 0;
		uint8_t *data = File::ReadLocalFile(GetSysDirectory(DIRECTORY_SYSTEM) / name, &size);
		addInt(data ? (long long)size : -1);
		if (data) {
			addRaw(data, size);
			std::free(data);
		}
	}
	return sig;
}

void EmuScreen::RequestRecreateViews(std::string_view reason, bool force) {
	if (root_ && !force && screenManager() && screenManager()->getUIContext()) {
		// Normalize config defaults the same way CreateViews() does,
		// so the signature is comparable with the stored one.
		const DeviceOrientation orientation = GetDeviceOrientation();
		const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());
		g_Config.iLayout2SpecialStore = Layout2SpecialStoreForGame();
		InitPadLayout(&g_Config.GetTouchControlsConfig(orientation), orientation, bounds.w, bounds.h);
		InitPadLayout(&g_Config.GetTouchControlsConfig2(orientation), orientation, bounds.w, bounds.h);
		InitLayoutSwitchPos(bounds.w, bounds.h);
		const std::string sig = TouchControlsSignature();
		if (!sig.empty() && sig == lastTouchControlsSignature_) {
			NOTICE_LOG(Log::System, "[UI] Touch controls kept (unchanged) | reason %.*s | game %s",
				(int)reason.size(), reason.data(),
				g_paramSFO.IsValid() ? g_paramSFO.GetValueString("DISC_ID").c_str() : "(unknown)");
			return;
		}
	}
	pendingRecreateReason_ = std::string(reason);
	UIScreen::RecreateViews();
}

void EmuScreen::RecreateViews() {
	// Base-class/external requests (orientation or layout-mode
	// change in UIScreen::update, ScreenManager, ...). The guard
	// still applies: those changes alter the signature.
	RequestRecreateViews("external/orientation/layout");
}

void EmuScreen::PreloadSpecialOverlayTextures() {
	if (!screenManager() || !screenManager()->getDrawContext()) {
		return;
	}
	Draw::DrawContext *draw = screenManager()->getDrawContext();
	// Stock/dual art is tiny; keep the whole v3 stock set warm so
	// the in-game controls and the layout editor preview show the
	// real art on their first frame instead of the atlas outline
	// fallback while PNGs decode one by one.
	static const char *stockArt[] = {
		"orig_ui/BUTTON_FAST_FORWARD.png",
		"orig_ui/BUTTON_HOME.png",
		"orig_ui/BUTTON_L.png",
		"orig_ui/BUTTON_O.png",
		"orig_ui/BUTTON_R.png",
		"orig_ui/BUTTON_SELECT.png",
		"orig_ui/BUTTON_SETTINGS.png",
		"orig_ui/BUTTON_SQUARE.png",
		"orig_ui/BUTTON_START.png",
		"orig_ui/BUTTON_TRIANGLE.png",
		"orig_ui/BUTTON_X.png",
		"orig_ui/DPAD_DOWN.png",
		"orig_ui/DPAD_LEFT.png",
		"orig_ui/DPAD_RIGHT.png",
		"orig_ui/DPAD_UP.png",
		"orig_ui/STICK_BASE.png",
		"orig_ui/STICK_NUB.png",
	};
	for (const char *path : stockArt) {
		PreloadCachedTouchArtTexture(draw, path);
	}
	PreloadCachedTouchArtTexture(draw, "dual_ui/BUTTON_UI.png");

	std::string gameId;
	if (g_paramSFO.IsValid()) {
		gameId = g_paramSFO.GetValueString("DISC_ID");
	} else if (g_gameInfoCache) {
		// Boot still pending: the game was picked from the XMB, so
		// its PARAM_SFO is normally already cached. Starting the
		// PNG decode now means the art is ready when bootComplete()
		// creates the first controls - no fallback flicker at entry.
		std::shared_ptr<GameInfo> info = g_gameInfoCache->GetInfo(nullptr, gamePath_, GameInfoFlags::PARAM_SFO);
		if (info && info->Ready(GameInfoFlags::PARAM_SFO)) {
			gameId = info->id;
		}
	}
	if (gameId == "UCUS98737") {
		for (const char *path : {"gow2_ui/BLOCK.png", "gow2_ui/THERA.png", "gow2_ui/HEAVY.png", "gow2_ui/LIGHT.png",
				"gow2_ui/GRAB.png", "gow2_ui/JUMP.png", "gow2_ui/HYPERION.png", "gow2_ui/CYCLONE.png", "gow2_ui/TARTARUS.png"}) {
			PreloadCachedTouchArtTexture(draw, path);
		}
	} else if (gameId == "ULUS10213" || gameId == "ULES00483") {
		for (const char *path : {"warriors_ui/DIVE.png", "warriors_ui/STRONG.png", "warriors_ui/HOLD_CIRCLE.png",
				"warriors_ui/RAGE.png", "warriors_ui/SHOULDER.png", "warriors_ui/SPRAY.png", "warriors_ui/GRAPPLE.png", "warriors_ui/SQUARE_SQUARE_CROSS.png"}) {
			PreloadCachedTouchArtTexture(draw, path);
		}
	} else if (gameId == "ULUS10466") {
		for (const char *path : {"tekken6_ui/COMBO1.png", "tekken6_ui/COMBO2.png", "tekken6_ui/COMBO3.png", "tekken6_ui/COMBO4.png", "tekken6_ui/SQUARE.png", "tekken6_ui/TRIANGLE.png", "tekken6_ui/CROSS.png", "tekken6_ui/CIRCLE.png"}) {
			PreloadCachedTouchArtTexture(draw, path);
		}
	} else if (gameId == "GUIT01367" || IsGuitarHeroGame()) {
		for (const char *path : {"guitarhero_ui/GREEN.png", "guitarhero_ui/RED.png", "guitarhero_ui/YELLOW.png", "guitarhero_ui/BLUE.png", "guitarhero_ui/ORANGE.png"}) {
			PreloadCachedTouchArtTexture(draw, path);
		}
	} else if (gameId == "NPJH50443" || gameId == "NPJH50444" || gameId == "ULJM05900" || gameId == "ULJM05901") {
		PreloadCachedTouchArtTexture(draw, "ff_ui/COMBO_LR.png");
	} else if (gameId == "ULUS10383" || gameId == "ULES01144" || gameId == "ULJS00180") {
		PreloadMCLAOverlayTextures(draw);
	} else if (gameId == "ULUS10312") {
		PreloadJU2OverlayTextures(draw);
	} else if (gameId == "ULUS10090") {
		PreloadJEOverlayTextures(draw);
	} else if (gameId == "ULUS10311") {
		PreloadSROverlayTextures(draw);
	} else if (IsGranTurismoGame()) {
		PreloadGTOverlayTextures(draw);
	}
}

void EmuScreen::CreateViews() {
	using namespace UI;

	auto di = GetI18NCategory(I18NCat::DIALOG);
	auto dev = GetI18NCategory(I18NCat::DEVELOPER);
	auto sc = GetI18NCategory(I18NCat::SCREEN);

	const DeviceOrientation deviceOrientation = GetDeviceOrientation();

	g_Config.iLayout2SpecialStore = Layout2SpecialStoreForGame();
	TouchControlConfig &touch = g_Config.GetTouchControlsConfig(deviceOrientation);
	TouchControlConfig &touch2 = g_Config.GetTouchControlsConfig2(deviceOrientation);

	const Bounds &bounds = GetLayoutBounds(*screenManager()->getUIContext());

	InitPadLayout(&touch, deviceOrientation, bounds.w, bounds.h);
	InitPadLayout(&touch2, deviceOrientation, bounds.w, bounds.h);
	// PPSSPP Classic fork: default position of the "UI" layout-switch
	// button (no-op once the user has moved it in the layout editor).
	InitLayoutSwitchPos(bounds.w, bounds.h);
	lastTouchControlsSignature_ = TouchControlsSignature();

	// PPSSPP Classic fork (Stage 3.3): Midnight Club: L.A. Remix gets a
	// custom touch overlay; every other game keeps the stock pad layout.
	// Pre-boot this runs with an invalid paramSFO, so the Is*Game()
	// checks below cannot know yet whether this game uses a special
	// UI - and creating the stock layout here made it flash on screen
	// during boot on special-UI games, until bootComplete()'s
	// RecreateViews() replaced it (device report on God of War: Ghost
	// of Sparta). So while a boot is pending, NO touch controls are
	// created at all: the root stays an empty layout (the loading
	// background/spinner added below still show), and the first
	// controls created - by bootComplete()'s RecreateViews(), when
	// DISC_ID is known - are the right ones for the game.
	const char *touchUiKind = "stock Dual Layout";
	bool createdStockLayout = false;
	if (bootPending_) {
		PreloadSpecialOverlayTextures();
		touchUiKind = "deferred (boot pending, no controls yet)";
		root_ = new AnchorLayout(new LayoutParams(FILL_PARENT, FILL_PARENT));
	} else if (IsGodOfWarGame() || IsFFType0Game() || IsMCLARemixGame() || IsJuiced2Game() || IsJuicedEliminatorGame() || IsSegaRallyGame() || IsGranTurismoGame() || IsTheWarriorsGame() || IsTekken6Game() || IsGuitarHeroGame()) {
		// PPSSPP Classic fork: Layout 1 = stock default untouched,
		// Layout 2 = per-game special (GoW icons + combos, FF Type-0
		// combo L+R, MCLA/Juiced 2/Juiced Eliminator own overlay).
		// UI button flips. Pause menu stays original for all.
		const SpecialLayout2 special = IsGodOfWarGame() ? SpecialLayout2::GodOfWar
			: IsTheWarriorsGame() ? SpecialLayout2::TheWarriors
			: IsTekken6Game() ? SpecialLayout2::Tekken6
			: IsGuitarHeroGame() ? SpecialLayout2::GuitarHero
			: IsFFType0Game() ? SpecialLayout2::FFType0
			: IsMCLARemixGame() ? SpecialLayout2::MCLA
			: IsJuiced2Game() ? SpecialLayout2::Juiced2
			: IsSegaRallyGame() ? SpecialLayout2::SegaRally
			: IsGranTurismoGame() ? SpecialLayout2::GranTurismo
			: SpecialLayout2::JuicedEliminator;
		touchUiKind = special == SpecialLayout2::GodOfWar ? "Dual Layout: GoW Layout 2 khusus"
			: special == SpecialLayout2::TheWarriors ? "Dual Layout: The Warriors Layout 2 khusus"
			: special == SpecialLayout2::Tekken6 ? "Dual Layout: Tekken 6 Layout 2 khusus"
			: special == SpecialLayout2::GuitarHero ? "Dual Layout: Guitar Hero Layout 2 khusus"
			: special == SpecialLayout2::FFType0 ? "Dual Layout: FF Type-0 Layout 2 combo L+R"
			: special == SpecialLayout2::MCLA ? "Dual Layout: MCLA Layout 2 khusus"
			: special == SpecialLayout2::Juiced2 ? "Dual Layout: Juiced 2 Layout 2 khusus"
			: special == SpecialLayout2::SegaRally ? "Dual Layout: SEGA Rally Revo Layout 2 khusus"
			: special == SpecialLayout2::GranTurismo ? "Dual Layout: Gran Turismo Layout 2 khusus"
			: "Dual Layout: Juiced Eliminator Layout 2 khusus";
		createdStockLayout = true;
		root_ = CreateDualPadLayout(touch, touch2, bounds.w, bounds.h, &pauseTrigger_, &g_controlMapper, special);
	} else {
		// PPSSPP Classic fork: stock controls with the dual-layout
		// "UI" switch (Layout 1 / Layout 2), for all other games.
		createdStockLayout = true;
		root_ = CreateDualPadLayout(touch, touch2, bounds.w, bounds.h, &pauseTrigger_, &g_controlMapper);
		if (!g_paramSFO.IsValid()) {
			// Identity not known yet - bootComplete() checks this
			// flag and logs a [UI-ANOMALY] if the game turns out to
			// use a special UI (the startup-flash failure mode).
			stockLayoutCreatedPreBoot_ = true;
		}
	}
	// PPSSPP Classic fork: [UI] instrumentation for the auto log -
	// which touch-control view exists for this screen, and (as an
	// anomaly) if the stock view ever coexists with an overlay-UI
	// game. Log lines carry the log manager's timestamps.
	NOTICE_LOG(Log::System, "[UI] Touch controls created: %s | game %s | bootPending %d | reason %s",
		touchUiKind, g_paramSFO.IsValid() ? g_paramSFO.GetValueString("DISC_ID").c_str() : "(unknown)", bootPending_ ? 1 : 0, pendingRecreateReason_.c_str());
	// All special-UI games now use the Dual Layout intentionally
	// (Layout 2 khusus), so no anomaly here.
	if (g_Config.bShowDeveloperMenu) {
		Button *devMenuButton = root_->Add(new Button(dev->T("DevMenu"), new AnchorLayoutParams(12, 12, NONE, NONE)));
		devMenuButton->OnClick.Handle(this, &EmuScreen::OnDevTools);
		devMenuButton->SetRoundCorners();
	}

	LinearLayout *buttons = new LinearLayout(Orientation::ORIENT_HORIZONTAL, new AnchorLayoutParams(bounds.centerX(), NONE, NONE, 60, Centering::Both));
	buttons->SetSpacing(20.0f);
	root_->Add(buttons);

	resumeButton_ = buttons->Add(new Button(dev->T("Resume")));
	resumeButton_->OnClick.Add([](UI::EventParams &) {
		if (coreState == CoreState::CORE_RUNTIME_ERROR) {
			// Force it!
			Memory::MemFault_IgnoreLastCrash();
			Core_ResetException();
			coreState = CoreState::CORE_RUNNING_CPU;
		}
	});
	resumeButton_->SetVisibility(V_GONE);

	resetButton_ = buttons->Add(new Button(di->T("Reset")));
	resetButton_->OnClick.Add([](UI::EventParams &) {
		if (coreState == CoreState::CORE_RUNTIME_ERROR) {
			System_PostUIMessage(UIMessage::REQUEST_GAME_RESET);
		}
	});
	resetButton_->SetVisibility(V_GONE);

	backButton_ = buttons->Add(new Button(di->T("Back")));
	backButton_->OnClick.Add([this](UI::EventParams &) {
		this->pauseTrigger_ = true;
	});
	backButton_->SetVisibility(V_GONE);

	auto rp = GetI18NCategory(I18NCat::REPORTING);
	reportCrashButton_ = buttons->Add(new Button(rp->T("Report crash")));
	reportCrashButton_->OnClick.Add([this](UI::EventParams &) {
		if (crashSeen_ && !crashReported_) {
			Reporting::ReportCrash(Core_GetExceptionInfo(), true);
			crashReported_ = true;
			auto rp = GetI18NCategory(I18NCat::REPORTING);
			g_OSD.Show(OSDType::MESSAGE_SUCCESS, rp->T("Crash report sent"));
		}
	});
	reportCrashButton_->SetVisibility(V_GONE);

	reportCrashBlocked_ = root_->Add(new TextView(rp->T("CrashReportCheatsPlugins", "Cheats and plugins can change the game's code in unpredictable ways, so crashes with them enabled can't be reported."),
		ALIGN_HCENTER | FLAG_WRAP_TEXT, true, new AnchorLayoutParams(bounds.w - 40.0f, WRAP_CONTENT, bounds.centerX(), NONE, NONE, 10.0f, Centering::Horizontal)));
	reportCrashBlocked_->SetShadow(true);
	reportCrashBlocked_->SetVisibility(V_GONE);

	buttons->SetRoundCorners();

	cardboardDisableButton_ = root_->Add(new Button(sc->T("Cardboard VR OFF"), new AnchorLayoutParams(bounds.centerX(), NONE, NONE, 30, Centering::Both)));
	DeviceOrientation orientation = GetDeviceOrientation();
	cardboardDisableButton_->OnClick.Add([deviceOrientation](UI::EventParams &) {
		DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(deviceOrientation);
		config.bEnableCardboardVR = false;
	});
	cardboardDisableButton_->SetVisibility(V_GONE);
	cardboardDisableButton_->SetScale(0.65f);  // make it smaller - this button can be in the way otherwise.

	// Under "Playing on TV" (drawGameOnOutputMessage), for anyone who didn't expect the game to move there.
	auto gr = GetI18NCategory(I18NCat::GRAPHICS);
	auto ms = GetI18NCategory(I18NCat::MAINSETTINGS);
	LinearLayout *playHere = root_->Add(new LinearLayout(ORIENT_VERTICAL, new AnchorLayoutParams(bounds.w - 40.0f, WRAP_CONTENT, bounds.centerX(), bounds.centerY() + 40.0f, NONE, NONE, Centering::Horizontal)));
	playHere->SetSpacing(10.0f);
	// In a row of its own, so it's as wide as its text (a vertical layout makes it as wide as itself).
	LinearLayout *playHereRow = playHere->Add(new LinearLayout(ORIENT_HORIZONTAL, new LinearLayoutParams(FILL_PARENT, WRAP_CONTENT)));
	playHereRow->SetContentGravity(Gravity::G_HCENTER);
	Button *playHereButton = playHereRow->Add(new TouchOnlyButton(di->T("Play on this screen"), new LinearLayoutParams(WRAP_CONTENT, WRAP_CONTENT)));
	playHereButton->SetRoundCorners();
	playHereButton->OnClick.Add([](UI::EventParams &) {
		g_Config.iExternalDisplay = (int)ExternalDisplayMode::MIRROR;
		g_Config.Save("EmuScreen::PlayOnThisScreen");
		System_Notify(SystemNotification::EXTERNAL_DISPLAY_CHANGED);
	});
	TextView *playHereHint = playHere->Add(new TextView(ApplySafeSubstitutions(di->T("PlayOnThisScreenHint", "You can change this back in %1 settings, under %2."), ms->T("Graphics"), gr->T("External display")),
		ALIGN_HCENTER | FLAG_WRAP_TEXT, true, new LinearLayoutParams(FILL_PARENT, WRAP_CONTENT)));
	playHereHint->SetTextColor(0xFF808080);
	playHereView_ = playHere;
	playHereView_->SetVisibility(V_GONE);

	chatButton_ = nullptr;
	chatMenu_ = nullptr;
	if (g_Config.bEnableNetworkChat) {
		if (g_Config.iChatButtonPosition != 8) {
			auto n = GetI18NCategory(I18NCat::NETWORKING);
			AnchorLayoutParams *layoutParams = AnchorInCorner(bounds, g_Config.iChatButtonPosition, 80.0f, 50.0f);
			chatButton_ = root_->Add(new FadingChatButton(&newChatMessages_, n->T("Chat"), layoutParams));
			chatButton_->OnClick.Add([this](UI::EventParams &e) {
				// Really, the check here should be "has a hard keyboard".
				bool focus = System_GetPropertyInt(SYSPROP_DEVICE_TYPE) == DEVICE_TYPE_DESKTOP;
				OpenChat(focus);
			});
		}
		chatMenu_ = root_->Add(new ChatMenu(GetRequesterToken(), screenManager()->getUIContext()->GetBounds(), screenManager(), new LayoutParams(FILL_PARENT, FILL_PARENT)));
		chatMenu_->SetVisibility(UI::V_GONE);
	}

	saveStatePreview_ = new AsyncImageFileView(Path(), IS_FIXED, new AnchorLayoutParams(bounds.centerX(), 100, NONE, NONE, Centering::Both));
	saveStatePreview_->SetFixedSize(160, 90);
	saveStatePreview_->SetColor(0x90FFFFFF);
	saveStatePreview_->SetVisibility(V_GONE);
	saveStatePreview_->SetCanBeFocused(false);
	root_->Add(saveStatePreview_);

	GameInfoBGView *loadingBG = root_->Add(new GameInfoBGView(gamePath_, new AnchorLayoutParams(FILL_PARENT, FILL_PARENT)));

	static const ImageID symbols[4] = {
		ImageID("I_CROSS"),
		ImageID("I_CIRCLE"),
		ImageID("I_SQUARE"),
		ImageID("I_TRIANGLE"),
	};

	Spinner *loadingSpinner = root_->Add(new Spinner(symbols, ARRAY_SIZE(symbols), new AnchorLayoutParams(NONE, NONE, 70, 70, Centering::Both)));
	loadingSpinner_ = loadingSpinner;

	// The same spinner in the same place, without the background.
	saveStateSpinner_ = root_->Add(new Spinner(symbols, ARRAY_SIZE(symbols), new AnchorLayoutParams(NONE, NONE, 70, 70, Centering::Both)));
	saveStateSpinner_->SetColor(alphaMul(0xFFFFFFFF, 0.7f));
	saveStateSpinner_->SetVisibility(V_GONE);

	loadingBG->SetTag("LoadingBG");
	loadingSpinner->SetTag("LoadingSpinner");

	loadingViewColor_ = loadingSpinner->AddTween(new CallbackColorTween(0x00FFFFFF, 0x00FFFFFF, 0.2f, &bezierEaseInOut));
	loadingViewColor_->SetCallback([loadingBG, loadingSpinner](View *v, uint32_t c) {
		loadingBG->SetColor(c & 0xFFC0C0C0);
		loadingSpinner->SetColor(alphaMul(c, 0.7f));
	});
	loadingViewColor_->Persist();

	// We start invisible here, in case of recreated views.
	loadingViewVisible_ = loadingSpinner->AddTween(new VisibilityTween(UI::V_INVISIBLE, UI::V_INVISIBLE, 0.2f, &bezierEaseInOut));
	loadingViewVisible_->Persist();
	loadingViewVisible_->Finish.Add([loadingBG, loadingSpinner](EventParams &p) {
		loadingBG->SetVisibility(p.v->GetVisibility());

		// If we just became invisible, flush BGs since we don't need them anymore.
		// Saves some VRAM for the game, but don't do it before we fade out...
		if (p.v->GetVisibility() == V_INVISIBLE) {
			g_gameInfoCache->FlushBGs();
			// And we can go away too.  This means the tween will never run again.
			loadingBG->SetVisibility(V_GONE);
			loadingSpinner->SetVisibility(V_GONE);
		}
	});
	// Will become visible along with the loadingView.
	loadingBG->SetVisibility(V_INVISIBLE);
}

void EmuScreen::deviceLost() {
	// A boot in progress only creates the GPU from PSP_InitUpdate, which doesn't run while the device is lost.
	CachedTouchArtTexturesDeviceLost();
	UIScreen::deviceLost();
	imposeHome_->DeviceLost();
	if (gameBoot_) {
		gameBoot_->DeviceLost();
	}
}

void EmuScreen::deviceRestored(Draw::DrawContext *draw) {
	CachedTouchArtTexturesDeviceRestored(draw);
	UIScreen::deviceRestored(draw);
}

void EmuScreen::OnDevTools(UI::EventParams &params) {
	DevMenuScreen *devMenu = new DevMenuScreen(gamePath_, I18NCat::DEVELOPER);
	if (params.v)
		devMenu->SetPopupOrigin(params.v);
	screenManager()->push(devMenu);
}

void EmuScreen::OpenChat(bool focus) {
	if (!chatMenu_ && g_Config.bEnableNetworkChat) {
		// Opened in update(), once the views have been recreated with one.
		RequestRecreateViews("chat-open", true);
		openChatAfterCreate_ = true;
		openChatFocus_ = focus;
		return;
	}
	if (chatButton_ != nullptr && chatButton_->GetVisibility() == UI::V_VISIBLE) {
		chatButton_->SetVisibility(UI::V_GONE);
	}
	if (chatMenu_ != nullptr) {
		chatMenu_->SetVisibility(UI::V_VISIBLE);
		// Not here: this can run from the control mapper's own key handler, under its lock.
		releaseMapperInput_ = true;

		if (focus) {
			// Drop keys and stick directions held in-game, or they'd start moving the focus.
			UI::EnableFocusMovement(false);
			UI::EnableFocusMovement(true);
			root_->SetDefaultFocusView(chatMenu_);

			chatMenu_->SetFocus(UI::FocusFlags::CAUSE_FORCED);
			UI::View *focused = UI::GetFocusedView();
			if (focused) {
				root_->SubviewFocused(focused);
			}
		}
	}
}

// To avoid including proAdhoc.h, which includes a lot of stuff.
int GetChatMessageCount();

ViewLayoutMode EmuScreen::LayoutMode() const {
	return TouchControlsLayoutMode();
}

void EmuScreen::update() {
	// The emulated system asking for a reboot: the XMB starting a game, or a game going back to it.
	BootRequest request;
	if (coreState == CORE_POWERDOWN && PSP_GetBootState() == BootState::Complete && !bootPending_ && PSP_TakeBootRequest(&request)) {
		Achievements::UnloadGame();
		PSP_Shutdown(true);
		screenManager()->cancelScreensAbove(this);
		bootPending_ = true;
		bootIsReset_ = false;
		gamePath_ = request.fileToStart;
		mountIso_ = request.mountIso;
		// Coming back to the XMB mustn't auto-start the disc again.
		umdAutoboot_.reset();
		launchedFromVSH_ = request.launchedFromVSH;
		vshmainArgs_ = request.vshmainArgs;
		RequestRecreateViews("boot-request", true);
	}

	if (gameBoot_) {
		gameBoot_->Update();
	}
	// The intro ended or was skipped: if the game is still loading, say so.
	if (showLoadingViewAfterGameBoot_ && !(gameBoot_ && gameBoot_->IsPlaying())) {
		showLoadingViewAfterGameBoot_ = false;
		if (bootPending_) {
			ShowLoadingView();
		}
	}

	// The HOME button's quit screen.
	const bool gameRunning = PSP_IsInited() && !bootPending_ && coreState == CORE_RUNNING_CPU && !PSP_HasBootRequest();
	if (gameRunning) {
		g_Config.TimeTracker().Update();
	}
	if (imposeHome_->Update(gameRunning, IsOnTop()) == ImposeHomeScreen::Action::LEAVE_GAME) {
		leaveGame();
	}

	using namespace UI;

	// This is where views are recreated.
	UIScreen::update();

	// Chat was asked for before its menu existed (chat enabled with the game already running).
	if (openChatAfterCreate_ && chatMenu_) {
		openChatAfterCreate_ = false;
		OpenChat(openChatFocus_);
	}

	if (releaseMapperInput_) {
		// Otherwise a stick let go inside the chat would stay pushed for the game.
		g_controlMapper.ReleaseAll();
		releaseMapperInput_ = false;
	}

	// Only once a savestate operation has taken a while, or it'd flash up on every quick save.
	if (SaveState::IsBusy()) {
		if (saveStateBusySince_ < 0.0) {
			saveStateBusySince_ = time_now_d();
		}
	} else {
		saveStateBusySince_ = -1.0;
	}
	const bool showSaveStateSpinner = saveStateBusySince_ >= 0.0 && time_now_d() - saveStateBusySince_ > 0.25 && loadingSpinner_->GetVisibility() != V_VISIBLE;
	saveStateSpinner_->SetVisibility(showSaveStateSpinner ? V_VISIBLE : V_GONE);

	resumeButton_->SetVisibility(coreState == CoreState::CORE_RUNTIME_ERROR && Memory::MemFault_MayBeResumable() ? V_VISIBLE : V_GONE);
	playHereView_->SetVisibility(gameOnOutput_ ? V_VISIBLE : V_GONE);
	resetButton_->SetVisibility(coreState == CoreState::CORE_RUNTIME_ERROR ? V_VISIBLE : V_GONE);
	backButton_->SetVisibility(coreState == CoreState::CORE_RUNTIME_ERROR ? V_VISIBLE : V_GONE);

	// The same condition as drawing the crash screen.
	const bool crashed = (coreState == CoreState::CORE_RUNTIME_ERROR || coreState == CoreState::CORE_STEPPING_CPU) && Core_GetExceptionInfo().type != MIPSExceptionType::NONE;
	if (crashed && !crashSeen_) {
		crashSeen_ = true;
		crashReported_ = Reporting::CrashAlreadyReported(Core_GetExceptionInfo());
		if (Reporting::IsEnabled()) {
			Reporting::ReportCrash(Core_GetExceptionInfo(), false);
			crashReported_ = true;
		}
	} else if (!crashed) {
		crashSeen_ = false;
	}
	// With cheats or plugins, the button stays up but disabled, to say why there's no report.
	const bool reportBlocked = Reporting::CheatsOrPluginsInEffect();
	const bool showReportButton = crashed && !crashReported_ && !Reporting::CrashReportsOff() && (reportBlocked || Reporting::CanReportCrashManually());
	reportCrashButton_->SetVisibility(showReportButton ? V_VISIBLE : V_GONE);
	reportCrashButton_->SetEnabled(!reportBlocked);
	reportCrashBlocked_->SetVisibility(showReportButton && reportBlocked ? V_VISIBLE : V_GONE);

	if (chatButton_ && chatMenu_) {
		if (chatMenu_->GetVisibility() != V_GONE) {
			chatMessages_ = GetChatMessageCount();
			newChatMessages_ = 0;
		} else {
			int diff = GetChatMessageCount() - chatMessages_;
			// Cap the count at 50.
			newChatMessages_ = diff > 50 ? 50 : diff;
		}
	}

	// Simply forcibly update to the current screen size every frame. Doesn't cost much.
	// If bounds is set to be smaller than the actual pixel resolution of the display, respect that.
	// TODO: Should be able to use g_dpi_scale here instead. Might want to store the dpi scale in the UI context too.

#ifndef _WIN32
	const Bounds &bounds = screenManager()->getUIContext()->GetBounds();
	PSP_CoreParameter().pixelWidth = g_display.pixel_xres * bounds.w / g_display.dp_xres;
	PSP_CoreParameter().pixelHeight = g_display.pixel_yres * bounds.h / g_display.dp_yres;
#endif

	if (PSP_IsInited()) {
		UpdateUIState(coreState != CORE_RUNTIME_ERROR ? UISTATE_INGAME : UISTATE_EXCEPTION);
	}

	if (!errorMessage_.empty()) {
		auto err = GetI18NCategory(I18NCat::ERRORS);
		auto di = GetI18NCategory(I18NCat::DIALOG);
		std::string errLoadingFile = GetFriendlyPath(gamePath_) + "\n\n";
		errLoadingFile.append(err->T("Error loading file", "Could not load game"));
		errLoadingFile.append("\n");
		errLoadingFile.append(errorMessage_);

		// Can't really use the MessagePopupScreen here because we don't have a good looking background.
		screenManager()->push(new PromptScreen(gamePath_, errLoadingFile, di->T("OK"), ""));
		errorMessage_.clear();
		quit_ = true;
		return;
	}

	if (g_controlMapper.PollPauseTrigger()) {
		pauseTrigger_ = true;
	}

	// --pause-screen-after
	if (g_emuScreenAutomation.pauseScreenAfter >= 0.0 && g_emuScreenAutomation.readyTime != 0.0 && g_emuScreenAutomation.screenshotClockStart == 0.0 &&
		time_now_d() - g_emuScreenAutomation.readyTime >= g_emuScreenAutomation.pauseScreenAfter && screenManager()->topScreen() == this) {
		g_emuScreenAutomation.screenshotClockStart = time_now_d();
		pauseTrigger_ = true;
	}

	if (pauseTrigger_) {
		pauseTrigger_ = false;
		screenManager()->push(new GamePauseScreen(gamePath_, bootPending_));
	}

	if (!PSP_IsInited())
		return;

	double now = time_now_d();

	DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GetDeviceOrientation());
	g_controlMapper.UpdateConfig(config);

	if (saveStatePreview_ && !bootPending_) {
		int currentSlot = SaveState::GetCurrentSlot();
		if (saveStateSlot_ != currentSlot) {
			saveStateSlot_ = currentSlot;

			const std::string gamePrefix = SaveState::GetGamePrefix(g_paramSFO);

			Path fn;
			if (SaveState::HasSaveInSlot(gamePrefix, currentSlot)) {
				fn = SaveState::GenerateSaveSlotPath(gamePrefix, currentSlot, SaveState::SCREENSHOT_EXTENSION);
			}

			saveStatePreview_->SetFilename(fn);
			if (!fn.empty()) {
				saveStatePreview_->SetVisibility(UI::V_VISIBLE);
				saveStatePreviewShownTime_ = now;
			} else {
				saveStatePreview_->SetVisibility(UI::V_GONE);
			}
		}

		if (saveStatePreview_->GetVisibility() == UI::V_VISIBLE) {
			double endTime = saveStatePreviewShownTime_ + 2.0;
			float alpha = clamp_value((endTime - now) * 4.0, 0.0, 1.0);
			saveStatePreview_->SetColor(colorAlpha(0x00FFFFFF, alpha));

			if (now - saveStatePreviewShownTime_ > 2) {
				saveStatePreview_->SetVisibility(UI::V_GONE);
			}
		}
	}
}

bool EmuScreen::checkPowerDown() {
	// This is for handling things like sceKernelExitGame().
	// Also for REQUEST_STOP.
	if (coreState == CORE_POWERDOWN && PSP_GetBootState() == BootState::Complete && !bootPending_) {
		if (PSP_HasBootRequest()) {
			// Not powering down: update() boots what it asks for.
			return false;
		}
		INFO_LOG(Log::System, "SELF-POWERDOWN!");
		leaveGame();
		return true;
	}
	return false;
}

void EmuScreen::leaveGame() {
	// Switch screens even when exiting, so the game gets shut down the usual way.
	screenManager()->switchScreen(new MainScreen());
	if (g_Config.bPauseMenuExitsEmulator) {
		INFO_LOG(Log::System, "Game ended, exiting (--pause-menu-exit)");
		System_ExitApp();
	}
}

ScreenRenderRole EmuScreen::renderRole(bool isTop) const {
	auto CanBeBackground = [this, isTop]() -> bool {
		if (skipBufferEffects_) {
			return isTop || (g_Config.bTransparentBackground && ShouldRunBehind());
		}

		if (!g_Config.bTransparentBackground && !isTop) {
			if (ShouldRunBehind() || screenManager()->topScreen()->wantBrightBackground())
				return true;
			return false;
		}

		if (!PSP_IsInited() && !bootPending_) {
			return false;
		}

		return true;
	};

	ScreenRenderRole role = ScreenRenderRole::MUST_BE_FIRST;
	if (CanBeBackground()) {
		role |= ScreenRenderRole::CAN_BE_BACKGROUND;
	}
	return role;
}

// In place of the game, while it's on another output.
void EmuScreen::drawGameOnOutputMessage() {
	UIContext &dc = *screenManager()->getUIContext();
	auto di = GetI18NCategory(I18NCat::DIALOG);
	const Bounds &bounds = dc.GetBounds();
	dc.Begin();
	// The same grey as the hint under "Play on this screen".
	dc.DrawText(dc.GetTheme().uiFont, di->T("Playing on TV"), bounds.centerX(), bounds.centerY(), 0xFF808080, ALIGN_CENTER);
	dc.Flush();
}

void EmuScreen::darken() {
	if (screenManager()->topScreen()->wantBrightBackground()) {
		return;
	}

	UIContext &dc = *screenManager()->getUIContext();
	uint32_t color = GetBackgroundColorWithAlpha(dc);
	dc.Begin();
	dc.RebindTexture();
	dc.FillRect(UI::Drawable(color), dc.GetBounds());
	dc.Flush();
}

void EmuScreen::HandleFlip() {
	Achievements::FrameUpdate();

	// This video dumping stuff is bad. Or at least completely broken with frameskip..
#ifndef MOBILE_DEVICE
	if (g_Config.bDumpFrames && !startDumping_) {
		auto sy = GetI18NCategory(I18NCat::SYSTEM);
		avi.Start(PSP_CoreParameter().renderWidth, PSP_CoreParameter().renderHeight);
		g_OSD.Show(OSDType::MESSAGE_INFO, sy->T("AVI Dump started."), 1.0f);
		startDumping_ = true;
	}
	if (g_Config.bDumpFrames && startDumping_) {
		avi.AddFrame();
	} else if (!g_Config.bDumpFrames && startDumping_) {
		auto sy = GetI18NCategory(I18NCat::SYSTEM);
		avi.Stop();
		g_OSD.Show(OSDType::MESSAGE_INFO, sy->T("AVI Dump stopped."), 3.0f, "avi_dump");
		Path lastFilename = avi.LastFilename();
		g_OSD.SetClickCallback("avi_dump", [lastFilename]() {
			System_ShowFileInFolder(lastFilename);
		});
		startDumping_ = false;
	}
#endif
}

bool EmuScreen::ShouldRunEmulation(ScreenRenderMode mode) const {
	if (!(mode & ScreenRenderMode::TOP) && !ShouldRunBehind() && strcmp(screenManager()->topScreen()->tag(), "DevMenu") != 0) {
		return false;
	}
	return true;
}

// The GPU only applies a changed Skip Buffer Effects setting in BeginHostFrame, so while emulation is
// paused it can still be in non-buffered mode. Then it draws directly to the backbuffer, which isn't
// bound yet in PreRender.
static bool GPUIsBuffered() {
	FramebufferManagerCommon *framebufferManager = gpu->GetFramebufferManagerCommon();
	return !framebufferManager || framebufferManager->UseBufferedRendering();
}

ScreenRenderFlags EmuScreen::PreRender(ScreenRenderMode mode) {
	// If a boot is in progress, update it.
	ProcessGameBoot(gamePath_);

	if (PSP_IsInited() && !ShouldRunEmulation(mode) && !Achievements::IsBlockingExecution()) {
		// Paused under a screen on top, like the pause menu. A state loaded from there should be in
		// place before the game resumes, not a few frames into it, so savestate operations still run.
		SaveState::Process(false);
	}

	using namespace Draw;
	// The software renderer always renders buffered, so it can't run inside the backbuffer pass. Check the GPU that's running: deleting the game config can change bSoftwareRendering mid-game.
	skipBufferEffects_ = g_Config.bSkipBufferEffects && PSP_CoreParameter().gpuCore != GPUCORE_SOFTWARE;
	UpdateGameOutput();
	if (!skipBufferEffects_ && PSP_IsInited()) {
		if (ShouldRunEmulation(mode)) {
			// We need to run emulation here, and perform all the normal render passes.
			return RunEmulation(false);
		} else if (gpu && GPUIsBuffered()) {
			// Need to check for gpu here, we might be in reset.
			const DisplayLayoutConfig &displayLayoutConfig = GameLayoutConfig();
			// We run just the post shaders.
			gpu->PrepareCopyDisplayToOutput(displayLayoutConfig);
			// Screens on top like reporting might want to take screenshots of existing framebuffers.
			ScreenshotNotifyPostGameRender(screenManager()->getDrawContext());
		}
	}
	return ScreenRenderFlags::NONE;
}

// Sends the game to a Game output, if there is one. Not in non-buffered mode, which draws straight
// into the backbuffer during emulation.
static DeviceOrientation OutputOrientation(int width, int height) {
	return height > width * 1.1f ? DeviceOrientation::Portrait : DeviceOrientation::Landscape;
}

bool GetGameOutputOrientation(ScreenManager *screenManager, DeviceOrientation *orientation) {
	const OutputDisplay *output = screenManager->FindOutput(OutputRole::Game);
	if (!output || !output->swapchain) {
		return false;
	}
	int width, height;
	screenManager->getDrawContext()->GetFramebufferDimensions(output->swapchain, &width, &height);
	*orientation = OutputOrientation(width, height);
	return true;
}

void EmuScreen::UpdateGameOutput() {
	const OutputDisplay *output = screenManager()->FindOutput(OutputRole::Game);
	gameOnOutput_ = output && gpu && !skipBufferEffects_ && GPUIsBuffered();
	if (!gpu) {
		return;
	}
	if (!gameOnOutput_) {
		gpu->SetPresentationOutput(nullptr);
		return;
	}
	OutputParams params;
	screenManager()->getDrawContext()->GetFramebufferDimensions(output->swapchain, &params.pixelWidth, &params.pixelHeight);
	params.orientation = OutputOrientation(params.pixelWidth, params.pixelHeight);
	gameOutputOrientation_ = params.orientation;
	gpu->SetPresentationOutput(&params);
}

DeviceOrientation EmuScreen::GameLayoutOrientation() const {
	return gameOnOutput_ ? gameOutputOrientation_ : GetDeviceOrientation();
}

const DisplayLayoutConfig &EmuScreen::GameLayoutConfig() const {
	return g_Config.GetDisplayLayoutConfig(GameLayoutOrientation());
}

Bounds EmuScreen::PSPScreenBounds() const {
	const DisplayLayoutConfig &config = GameLayoutConfig();
	FRect frame = GetScreenFrame(config.bIgnoreScreenInsets, g_display.pixel_xres, g_display.pixel_yres);
	FRect rc;
	CalculateDisplayOutputRect(config, &rc, 480.0f, 272.0f, frame, config.iInternalScreenRotation);
	return Bounds(rc.x * g_display.dpi_scale_x, rc.y * g_display.dpi_scale_y, rc.w * g_display.dpi_scale_x, rc.h * g_display.dpi_scale_y);
}

bool EmuScreen::renderOutput(const OutputDisplay &output) {
	if (output.role != OutputRole::Game || !gameOnOutput_ || !PSP_IsInited()) {
		return false;
	}
	gpu->CopyDisplayToOutput(GameLayoutConfig());
	return true;
}

ScreenRenderFlags EmuScreen::render(ScreenRenderMode mode) {
	// Moved from update, because we want it to be possible for booting to happen even when the screen
	// is in the background, like when choosing Reset from the pause menu.

	using namespace Draw;

	DrawContext *draw = screenManager()->getDrawContext();
	if (!draw) {
		return ScreenRenderFlags::NONE;  // shouldn't really happen but I've seen a suspicious stack trace..
	}

	ScreenRenderFlags screenRenderFlags = ScreenRenderFlags::NONE;

	if (mode & ScreenRenderMode::TOP) {
		System_Notify(SystemNotification::KEEP_SCREEN_AWAKE);
	}

	const DisplayLayoutConfig &displayLayoutConfig = GameLayoutConfig();
	// We might have a bad viewport after RunEmulation, reset.
	Viewport viewport{0.0f, 0.0f, (float)g_display.pixel_xres, (float)g_display.pixel_yres, 0.0f, 1.0f};

	if (!skipBufferEffects_ && !ShouldRunEmulation(mode)) {
		if (gameOnOutput_) {
			drawGameOnOutputMessage();
		} else if (gpu) {
			gpu->CopyDisplayToOutput(displayLayoutConfig);
		}
		draw->SetViewport(viewport);
		draw->SetScissorRect(0, 0, g_display.pixel_xres, g_display.pixel_yres);
		darken();
		return screenRenderFlags;
	}

	if (!PSP_IsInited() || readyToFinishBoot_) {
		// It's possible this might be set outside PSP_RunLoopFor().
		// In this case, we need to double check it here.
		if (mode & ScreenRenderMode::TOP) {
			checkPowerDown();
		}
		draw->SetViewport(viewport);
		draw->SetScissorRect(0, 0, g_display.pixel_xres, g_display.pixel_yres);
		renderUI();
		return screenRenderFlags;
	}

	if (skipBufferEffects_) {
		// In skip buffer effects mode, we run emulation *after* the backbuffer bind.
		screenRenderFlags = RunEmulation(true);
	}

	draw->SetViewport(viewport);

	ProcessQueuedVKeys();

	const bool skipBufferEffects = skipBufferEffects_;

	// Gotta copy the output at some point. Also this is where we take the screenshot if needed.
	if (gameOnOutput_) {
		drawGameOnOutputMessage();
	} else if (gpu) {
		gpu->CopyDisplayToOutput(displayLayoutConfig);
	}

	// Reset the viewport. Needed in case Cardboard or something similar was enabled.
	draw->SetViewport(viewport);

	Draw::BackendState state = draw->GetCurrentBackendState();

	if (!(mode & ScreenRenderMode::TOP)) {
		// We're in run-behind mode, but we don't want to draw chat, debug UI and stuff. We do draw the imdebugger though.
		// So, darken and bail here.
		// Reset viewport/scissor to be sure.
		draw->SetViewport(viewport);
		draw->SetScissorRect(0, 0, g_display.pixel_xres, g_display.pixel_yres);
		darken();
		return screenRenderFlags;
	}

	// NOTE: We don't check for powerdown if we're not the top screen.
	checkPowerDown();

	if (hasVisibleUI()) {
		if (clearColor_) {
			// This is used on the exception bluescreen for example.
			draw->Clear(Draw::Aspect::COLOR_BIT, clearColor_, 0.0f, 0);
		}
		cardboardDisableButton_->SetVisibility(displayLayoutConfig.bEnableCardboardVR ? UI::V_VISIBLE : UI::V_GONE);
		renderUI();
	}

	if (chatMenu_ && (chatMenu_->GetVisibility() == UI::V_VISIBLE)) {
		SetVRAppMode(VRAppMode::VR_DIALOG_MODE);
	} else {
		SetVRAppMode(screenManager()->topScreen() == this ? VRAppMode::VR_GAME_MODE : VRAppMode::VR_DIALOG_MODE);
	}

	// renderImDebugger();
	return screenRenderFlags;
}

bool EmuScreen::AllowFocusMovement() const {
	if (chatMenu_ && chatMenu_->GetVisibility() == UI::V_VISIBLE) {
		return true;
	}
	// We have just a game controller and possibly a chat and debug button. Don't allow focus movement.
	return false;
}

ScreenRenderFlags EmuScreen::RunEmulation(bool skipBufferEffects) {
	using namespace Draw;
	ScreenRenderFlags flags = ScreenRenderFlags::NONE;

	g_OSD.NudgeIngameNotifications();

	const DisplayLayoutConfig &displayLayoutConfig = GameLayoutConfig();
	__DisplaySetDisplayLayoutConfig(displayLayoutConfig);

	DrawContext *draw = screenManager()->getDrawContext();
	const Draw::Viewport viewport{0.0f, 0.0f, (float)g_display.pixel_xres, (float)g_display.pixel_yres, 0.0f, 1.0f};

	PSP_UpdateDebugStats((DebugOverlay)g_Config.iDebugOverlay == DebugOverlay::DEBUG_STATS || g_Config.bLogFrameDrops);
	clearColor_ = 0;
	bool blockedExecution = Achievements::IsBlockingExecution();
	if (!blockedExecution) {
		// We process savestates before running the frame.
		SaveState::Process();

		// A savestate that failed to load halfway leaves a reset as the only option. Do it before the frame
		// draws anything: the GPU can't shut down while its pipelines are bound in the open backbuffer pass.
		if (SaveState::PollRestartNeeded() && !bootPending_) {
			Achievements::UnloadGame();
			PSP_Shutdown(true);

			// Restart the boot process
			bootPending_ = true;
			bootIsReset_ = true;
			RequestRecreateViews("savestate-restart", true);
			_dbg_assert_(coreState == CORE_POWERDOWN);
			if (!PSP_InitStart(PSP_CoreParameter())) {
				bootPending_ = false;
				WARN_LOG(Log::Loader, "Error resetting");
				screenManager()->switchScreen(new MainScreen());
			}
			return flags;
		}

		if (gpu) {
			gpu->BeginHostFrame(displayLayoutConfig);
		}

		// Freeze-frame functionality (loads a savestate on every frame). It's a savestate load
		// like any other, so it's banned in hardcore mode - and checked here rather than only
		// where it's toggled, since hardcore mode can come up after the fact, once the game
		// has been identified.
		if (Achievements::HardcoreModeActive()) {
			PSP_CoreParameter().freezeNext = false;
			PSP_CoreParameter().frozen = false;
		} else if (coreState == CORE_STEPPING_GE || coreState == CORE_RUNNING_GE) {
			// A display list stopped in the GE debugger still belongs to the sceGe call that started
			// it. Loading over that, or saving it mid-list, leaves them out of step. SaveState::Process()
			// waits this out too.
		} else if (PSP_CoreParameter().freezeNext) {
			PSP_CoreParameter().frozen = true;
			PSP_CoreParameter().freezeNext = false;
			SaveState::SaveToRam(freezeState_);
		} else if (PSP_CoreParameter().frozen) {
			std::string errorString;
			if (CChunkFileReader::ERROR_NONE != SaveState::LoadFromRam(freezeState_, &errorString)) {
				ERROR_LOG(Log::SaveState, "Failed to load freeze state (failure at %s). Unfreezing.", errorString.c_str());
				PSP_CoreParameter().frozen = false;
			}
		}

		PSP_RunLoopWhileState();

		// Hopefully, after running, coreState is now CORE_NEXTFRAME
		switch (coreState) {
		case CORE_NEXTFRAME:
			// Reached the end of the frame while running at full blast, all good. Set back to running for the next frame
			coreState = frameStep_ ? CORE_STEPPING_CPU : CORE_RUNNING_CPU;
			flags |= ScreenRenderFlags::HANDLED_THROTTLING;
			break;
		case CORE_STEPPING_CPU:
		case CORE_STEPPING_GE:
		case CORE_RUNTIME_ERROR:
		{
			// If there's an exception, display information.
			const MIPSExceptionInfo &info = Core_GetExceptionInfo();
			if (info.type != MIPSExceptionType::NONE) {
				// Clear to blue background screen
				bool dangerousSettings = !Reporting::IsSupported();
				clearColor_ = dangerousSettings ? 0xFF900050 : 0xFF900000;
			} else {
				// If we're stepping, it's convenient not to clear the screen entirely, so we copy display to output.
				// This won't work in non-buffered, but that's fine.
				if (PSP_IsInited()) {
					gpu->SetCurFramebufferDirty(true);
				}
			}
			break;
		}
		default:
			// Didn't actually reach the end of the frame, ran out of the blockTicks cycles.
			// In this case we need to bind and wipe the backbuffer, at least.
			// It's possible we never ended up outputted anything - make sure we have the backbuffer cleared
			// So, we don't set framebufferBound here.

			// However, let's not cause a UI sleep in the mainloop.
			flags |= ScreenRenderFlags::HANDLED_THROTTLING;
			break;
		}

		if (gpu) {
			// Run post processing and other passes.
			gpu->PrepareCopyDisplayToOutput(displayLayoutConfig);
			gpu->EndHostFrame();

			// The right time to run this
			if (ScreenshotNotifyPostGameRender(draw) && skipBufferEffects) {
				// Need to restore the backbuffer render pass, it probably got destroyed.
				draw->BindFramebufferAsRenderTarget(draw->GetPrimarySwapchain(), {RPAction::CLEAR, RPAction::CLEAR, RPAction::CLEAR, 0xFF000000}, "BackBuffer");
			}
		}
	}

	if (frameStep_) {
		frameStep_ = false;
		if (coreState == CORE_RUNNING_CPU) {
			Core_Break(BreakReason::FrameAdvance, 0);
		}
	}

	return flags;
}

bool EmuScreen::hasVisibleUI() {
	if (gameBoot_ && gameBoot_->IsPlaying())
		return true;
	if (imposeHome_->IsVisible())
		return true;
	// "Play on this screen".
	if (gameOnOutput_)
		return true;
	// Regular but uncommon UI.
	if (saveStatePreview_->GetVisibility() != UI::V_GONE || loadingSpinner_->GetVisibility() == UI::V_VISIBLE || saveStateSpinner_->GetVisibility() == UI::V_VISIBLE)
		return true;
	if (!g_OSD.IsEmpty() || g_Config.bShowTouchControls || g_Config.iShowStatusFlags != 0)
		return true;
	DisplayLayoutConfig &config = g_Config.GetDisplayLayoutConfig(GetDeviceOrientation());
	if (config.bEnableCardboardVR || g_Config.bEnableNetworkChat)
		return true;
	if (g_Config.bShowGPOLEDs)
		return true;
	// Debug UI.
	if ((DebugOverlay)g_Config.iDebugOverlay != DebugOverlay::OFF || g_Config.bShowDeveloperMenu)
		return true;

	// Exception information.
	if (coreState == CORE_RUNTIME_ERROR || coreState == CORE_STEPPING_CPU) {
		return true;
	}

	return false;
}

void EmuScreen::renderUI() {
	using namespace Draw;

	DrawContext *draw = screenManager()->getDrawContext();
	UIContext *ctx = screenManager()->getUIContext();
	ctx->BeginFrame();
	// This sets up some important states but not the viewport.
	ctx->Begin();

	if (imposeHome_->IsVisible() && PSP_IsInited()) {
		// Over the PSP screen, wherever the layout puts it.
		imposeHome_->Draw(*ctx, PSPScreenBounds());
	}

	if (gameBoot_ && gameBoot_->IsPlaying()) {
		// With the movie where the PSP's screen goes.
		gameBoot_->Draw(*ctx, PSPScreenBounds());
	}

	if (root_) {
		UI::LayoutViewHierarchy(*ctx, RootMargins(), root_, LayoutMode(), UseImmersiveMode());
		root_->Draw(*ctx);
	}

	if (PSP_IsInited()) {
		if ((DebugOverlay)g_Config.iDebugOverlay == DebugOverlay::CONTROL) {
			DrawControlMapperOverlay(ctx, ctx->GetLayoutBounds(ViewLayoutMode::ApplyInsets, UseImmersiveMode()), g_controlMapper);
		}
		if (g_Config.iShowStatusFlags) {
			// Top right, so it can't skip the side insets like the controls can.
			DrawFPS(ctx, ctx->GetLayoutBounds(ViewLayoutMode::ApplyInsets, UseImmersiveMode()));
		}
	}

	if ((DebugOverlay)g_Config.iDebugOverlay == DebugOverlay::FRAME_PROFILE && PSP_IsInited()) {
		DrawProfile(*ctx);
	}

	if (g_Config.bShowGPOLEDs) {
		// Draw a vertical strip of LEDs at the right side of the screen.
		const float ledSize = 24.0f;
		const float spacing = 4.0f;
		const float height = 8 * ledSize + 7 * spacing;
		const float x = ctx->GetBounds().w - spacing - ledSize;
		const float y = (ctx->GetBounds().h - height) * 0.5f;
		ctx->FillRect(UI::Drawable(0xFF000000), Bounds(x - spacing, y - spacing, ledSize + spacing * 2, height + spacing * 2));
		for (int i = 0; i < 8; i++) {
			int bit = (g_GPOBits >> i) & 1;
			uint32_t color = 0xFF30FF30;
			if (!bit) {
				color = darkenColor(darkenColor(color));
			}
			Bounds ledBounds(x, y + (spacing + ledSize) * i, ledSize, ledSize);
			ctx->FillRect(UI::Drawable(color), ledBounds);
		}
		ctx->Flush();
	}

	if (coreState == CORE_RUNTIME_ERROR || coreState == CORE_STEPPING_CPU) {
		const MIPSExceptionInfo &info = Core_GetExceptionInfo();
		if (info.type != MIPSExceptionType::NONE) {
			DrawCrashDump(ctx, gamePath_);
		} else {
			// We're somehow in ERROR or STEPPING without a crash dump. This case is what lead
			// to the bare "Resume" and "Reset" buttons without a crash dump before, in cases
			// where we were unable to ignore memory errors.
		}
	}

	ctx->Flush();
}

void EmuScreen::SetAutomationReady() {
	if (g_emuScreenAutomation.readyTime != 0.0) {
		return;
	}
	g_emuScreenAutomation.readyTime = time_now_d();
	if (g_emuScreenAutomation.pauseScreenAfter < 0.0) {
		g_emuScreenAutomation.screenshotClockStart = g_emuScreenAutomation.readyTime;
	}
}

bool EmuScreen::AutoLoadSaveState() {
	if (autoLoadFailed_) {
		return false;
	}

	int autoSlot = -1;

	std::string gamePrefix = SaveState::GetGamePrefix(g_paramSFO);

	int autoLoadMode = g_Config.iAutoLoadSaveState;
	if (g_emuScreenAutomation.loadNewestState) {
		autoLoadMode = (int)AutoLoadSaveState::NEWEST;
	}

	//check if save state has save, if so, load
	switch (autoLoadMode) {
	case (int)AutoLoadSaveState::OFF: // "AutoLoad Off"
		return false;
	case (int)AutoLoadSaveState::OLDEST: // "Oldest Save"
		autoSlot = SaveState::GetOldestSlot(gamePrefix);
		break;
	case (int)AutoLoadSaveState::NEWEST: // "Newest Save"
		autoSlot = SaveState::GetNewestSlot(gamePrefix);
		break;
	default: // try the specific save state slot specified
		autoSlot = (SaveState::HasSaveInSlot(gamePrefix, g_Config.iAutoLoadSaveState - 3)) ? (g_Config.iAutoLoadSaveState - 3) : -1;
		break;
	}

	if (autoLoadMode && autoSlot != -1) {
		SaveState::LoadSlot(gamePrefix, autoSlot, [this, autoSlot](SaveState::Status status, std::string_view message, std::string_view metadata) {
			SetAutomationReady();
			if (status == SaveState::Status::FAILURE) {
				autoLoadFailed_ = true;
			}
			if (g_emuScreenAutomation.loadNewestState) {
				// Taking screenshots: keep the messages out of them.
				if (status == SaveState::Status::FAILURE) {
					ERROR_LOG(Log::SaveState, "--load-newest-state: Failed to load slot %d: %.*s", autoSlot, STR_VIEW(message));
				}
				return;
			}
			ShowMessageAfterSaveStateAction(status, message, metadata);
			if (status != SaveState::Status::FAILURE) {
				auto sy = GetI18NCategory(I18NCat::SYSTEM);
				std::string msg = std::string(sy->T("Auto load savestate")) + ": " + StringFromFormat("%d", autoSlot);
				g_OSD.Show(OSDType::MESSAGE_SUCCESS, msg, 2.0f, "autoload");
			}
		});
		g_Config.iCurrentStateSlot = autoSlot;
		return true;
	}
	if (g_emuScreenAutomation.loadNewestState) {
		WARN_LOG(Log::SaveState, "--load-newest-state: This game has no savestates");
	}
	return false;
}

void EmuScreen::resized() {
	RequestRecreateViews("resized");
}

EmuScreenAutomation g_emuScreenAutomation;

bool MustRunBehind() {
	return IsNetworkConnected();
}

bool ShouldRunBehind() {
	// Enforce run-behind if ad-hoc connected
	return g_Config.bRunBehindPauseMenu || MustRunBehind();
}
