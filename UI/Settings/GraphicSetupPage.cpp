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

#include "Common/BitSet.h"
#include "Common/Data/Text/I18n.h"
#include "Common/GPU/thin3d.h"
#include "Common/System/NativeApp.h"
#include "Common/UI/PopupScreens.h"
#include "Common/UI/ScreenManager.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/Instance.h"
#include "Core/System.h"
#include "UI/SettingsPage.h"
#include "UI/Settings/MainSettingsPages.h"

// PPSSPP Classic fork: simplified graphics setup page ("Graphic Setup",
// Indonesian group labels on purpose). It gathers the graphics settings
// players actually touch from the stock Graphics and Speed Hacks pages
// into three tidy groups, bound to the very same config keys - nothing
// here persists a key of its own, and the stock Graphics page stays
// untouched with every advanced option.

// PPSSPP Classic fork: the two backend helpers below mirror the stock
// Graphics page (UI/Settings/GraphicsPage.cpp), so the backend choice
// behaves exactly the same here: backends the device cannot use are
// hidden, and changing the backend offers a restart, because a new
// backend only takes effect after one.

// Asking about Vulkan can load its driver, so that's done last, and only when it decides the answer.
static bool GraphicSetupHasBackendChoice() {
	int count = 0;
	for (GPUBackend backend : { GPUBackend::OPENGL, GPUBackend::DIRECT3D11, GPUBackend::METAL }) {
		if (g_Config.IsBackendEnabled(backend)) {
			count++;
		}
	}
	return count >= 2 || (count == 1 && g_Config.IsBackendEnabled(GPUBackend::VULKAN));
}

static void GraphicSetupOnRenderingBackend(SettingsPageHost *host) {
	// It only makes sense to show the restart prompt if the backend was actually changed.
	if (g_Config.iGPUBackend != (int)GetGPUBackend()) {
		host->RestartOrDo([]() {
			g_Config.iGPUBackend = (int)GetGPUBackend();
		});
	}
}

void BuildGraphicSetupSettings(SettingsPage *page) {
	using namespace UI;
	SettingsPageHost *host = page->Host();
	Draw::DrawContext *draw = host->PageScreenManager()->getDrawContext();

	page->Header(SettingText::Raw("Performa"));

	// PPSSPP Classic fork: frame skipping, mirrored from the stock Speed
	// Hacks page: greyed out while Auto FrameSkip is on, and the numeric
	// choices are shown untranslated.
	page->Setting(&g_Config.iFrameSkip).EnabledFunc([] {
		return !g_Config.bAutoFrameSkip;
	}).Setup([](View *view) {
		PopupMultiChoice *choice = static_cast<PopupMultiChoice *>(view);
		choice->SetChoicesUntranslated(1, choice->NumChoices() - 1);
	});

	page->Setting(&g_Config.bAutoFrameSkip);

	// PPSSPP Classic fork: duplicate frames, with the stock page's
	// availability rule, and a hint about what it costs on low-end GPUs.
	page->Setting(&g_Config.bRenderDuplicateFrames).EnabledFunc([] {
		return !g_Config.bSkipBufferEffects && g_Config.iFrameSkip == 0;
	}).Hint(SettingText::Raw("Gerakan terasa lebih mulus di perangkat kencang, tetapi menambah beban GPU. Matikan di perangkat kelas bawah."));

	// PPSSPP Classic fork: VSync, mirrored from the stock Graphics page,
	// including its availability rule: the option is only offered when the
	// device supports more than one present mode and one of them is
	// IMMEDIATE (non-synchronized). Without IMMEDIATE, VSync cannot be
	// turned off at all: FrameTiming::ComputePresentMode, which runs
	// every frame, forces g_Config.bVSync back to true
	// (Core/FrameTiming.cpp), so an always-visible checkbox here could
	// never be switched off. The OnChange recreates the surface so the
	// new present mode takes effect, exactly like on the stock page.
	if (CountSetBits((u32)draw->GetDeviceCaps().presentModesSupported) > 1) {
		// Immediate means non-synchronized, tearing.
		if (draw->GetDeviceCaps().presentModesSupported & Draw::PresentMode::IMMEDIATE) {
			page->Setting(&g_Config.bVSync).OnChange([](UI::EventParams &e) {
				NativeResized();  // TODO: Remove
			});
		}
	}

	page->Header(SettingText::Raw("Kualitas Gambar"));

	page->Setting(&g_Config.iInternalResolution).EnabledFunc([] {
		return !g_Config.bSoftwareRendering && !g_Config.bSkipBufferEffects;
	});

#if !PPSSPP_PLATFORM(UWP)
	// PPSSPP Classic fork: the backend choice, presented exactly like on
	// the stock Graphics page (see the helpers above), plus a short hint.
	page->Setting(&g_Config.iGPUBackend).EnabledFunc([] { return GraphicSetupHasBackendChoice(); }).Setup([host](View *view) {
		PopupMultiChoice *renderingBackendChoice = static_cast<PopupMultiChoice *>(view);
		renderingBackendChoice->SetPreOpenCallback([host](UI::PopupMultiChoice *choice) {
			// Don't filter until the last possible moment, since it involves trying to initialize Vulkan, if we were
			// started in OpenGL mode on Android.
			choice->HideChoice(1);
			choice->OnChoice.Add([host](UI::EventParams &) {
				GraphicSetupOnRenderingBackend(host);
			});

			if (!g_Config.IsBackendEnabled(GPUBackend::OPENGL))
				choice->HideChoice((int)GPUBackend::OPENGL);
			if (!g_Config.IsBackendEnabled(GPUBackend::DIRECT3D11))
				choice->HideChoice((int)GPUBackend::DIRECT3D11);
			if (!g_Config.IsBackendEnabled(GPUBackend::VULKAN))
				choice->HideChoice((int)GPUBackend::VULKAN);
			if (!g_Config.IsBackendEnabled(GPUBackend::METAL))
				choice->HideChoice((int)GPUBackend::METAL);
		});

		if (!IsFirstInstance()) {
			// If we're not the first instance, can't save the setting, and it requires a restart, so...
			renderingBackendChoice->SetEnabled(false);
		}
	}).Hint(SettingText::Raw("Backend baru berlaku setelah aplikasi dimulai ulang."));
#endif

	page->Setting(&g_Config.iTexFiltering).Disabled(&g_Config.bSoftwareRendering);
	page->Setting(&g_Config.iAnisotropyLevel).Disabled(&g_Config.bSoftwareRendering);

	page->Header(SettingText::Raw("Tampilan"));

	// PPSSPP Classic fork: the FPS counter is one bit of the status-flag
	// mask, bound the same way as on the stock Graphics page (which uses
	// a BitCheckBox for it). The fork's CryOfAbyssTEAM watermark follows
	// this same bit.
	page->Custom(SettingText::Raw("Tampilkan FPS"), [](UI::ViewGroup *parent) -> UI::View * {
		return parent->Add(new BitCheckBox(&g_Config.iShowStatusFlags, (int)ShowStatusFlags::FPS_COUNTER, "Tampilkan FPS"));
	}).SearchLabel("Tampilkan FPS");

	// PPSSPP Classic fork: everything not gathered here still lives on
	// the full Graphics page.
	page->Description(SettingText::Raw("Pengaturan lanjutan tetap tersedia di halaman Grafis."));
}
