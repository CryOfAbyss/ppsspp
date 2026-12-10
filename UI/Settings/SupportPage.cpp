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
#include <memory>

#include "Common/Render/DrawBuffer.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/System/System.h"
#include "Common/UI/Context.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "UI/SettingsPage.h"
#include "UI/Settings/MainSettingsPages.h"

// PPSSPP Classic fork: the "Support Kami" page. It holds no settings
// at all - the Sociabuzz logo banner, one line of text and a single
// link row that opens the team's Sociabuzz page in the browser,
// through the same System_LaunchUrl path the stock screens use for
// external links (the Download game guide, www.ppsspp.org). No
// webview, no amounts.

namespace {

// PPSSPP Classic fork: the page's banner - the official Sociabuzz
// logo (the white wordmark sociabuzz.com itself serves), shipped in
// the support_ui asset pack and loaded through ManagedTexture, the
// same route as the per-game overlay art. Drawn aspect-fit and
// centered, at most 44 dp tall. While the texture is still loading
// the banner stays empty; the description and the link row below
// carry the page meanwhile.
class SupportLogoView : public UI::View {
public:
	SupportLogoView() : UI::View(new UI::LinearLayoutParams(UI::FILL_PARENT, 56.0f)) {}

	void Draw(UIContext &dc) override {
		if (!tex_) {
			tex_ = std::make_unique<ManagedTexture>(dc.GetDrawContext(), "support_ui/sociabuzz_logo.png");
		}
		Draw::Texture *texture = tex_->GetTexture();
		if (!texture) {
			return;
		}
		float tw = (float)texture->Width();
		float th = (float)texture->Height();
		if (tw <= 0.0f || th <= 0.0f) {
			return;
		}
		float scale = std::min((bounds_.w - 24.0f) / tw, 44.0f / th);
		if (scale <= 0.0f) {
			return;
		}
		float w = tw * scale;
		float h = th * scale;
		Bounds tb(bounds_.x + (bounds_.w - w) * 0.5f, bounds_.y + (bounds_.h - h) * 0.5f, w, h);
		dc.Flush();
		dc.GetDrawContext()->BindTexture(0, texture);
		dc.Draw()->DrawTexRect(tb, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFF);
		dc.Flush();
		dc.RebindTexture();
	}

private:
	std::unique_ptr<ManagedTexture> tex_;
};

}  // namespace

void BuildSupportSettings(SettingsPage *page) {
	using namespace UI;

	page->Header();

	// PPSSPP Classic fork: the logo banner (see SupportLogoView).
	// No text: the Cari search skips nameless items, and the link
	// row below is the page's searchable entry.
	page->Custom(SettingText::Raw(""), [](UI::ViewGroup *parent) -> UI::View * {
		return parent->Add(new SupportLogoView());
	});

	// PPSSPP Classic fork: what this page is for, in one line.
	page->Description(SettingText::Raw("Dukung pengembangan PPSSPP Classic lewat Sociabuzz."));

	// PPSSPP Classic fork: the one link. Opens externally.
	page->Choice(SettingText::Raw("Sociabuzz (cryofabyss_team)")).OnClick([](UI::EventParams &e) {
		System_LaunchUrl(LaunchUrlType::BROWSER_URL, "https://sociabuzz.com/cryofabyss_team");
	}).SearchLabel("Sociabuzz (cryofabyss_team)");
}
