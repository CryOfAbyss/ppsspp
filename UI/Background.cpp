#include <algorithm>
#include <cmath>
#include "Common/GPU/thin3d.h"
#include "Common/Data/Text/I18n.h"
#include "Common/Math/geom2d.h"
#include "Common/Math/curves.h"
#include "Common/Data/Random/Rng.h"
#include "Common/Data/Color/RGBAUtil.h"
#include "Common/UI/Context.h"
#include "Common/UI/UI.h"
#include "Common/File/Path.h"
#include "Common/File/FileUtil.h"
#include "Common/TimeUtil.h"
#include "Common/Render/ManagedTexture.h"
#include "Common/System/System.h"
#include "Common/System/Display.h"
#include "Common/System/Request.h"
#include "Core/ConfigValues.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/Util/RecentFiles.h"
#include "UI/Background.h"
#include "UI/GameInfoCache.h"


#ifdef _MSC_VER
#pragma execution_character_set("utf-8")
#endif

static Draw::Texture *bgTexture;

// PPSSPP Classic: the UI background is static - a flat fill of the
// theme's background colour (Midnight Navy #0C1B33 in the Default theme)
// with a fine grain texture over it. The stock animated backgrounds
// (Waves, floating symbols, recent games, ...) are gone: the
// iBackgroundAnimation setting no longer affects the background.
// The grain tile is generated procedurally at startup (see
// CreateGrainTexture below): very sparse, very low-alpha speckles
// ("Grain 6%" strength: ~2% of pixels at ~5% alpha), identical on
// every launch, drawn tiled over the flat
// colour, so the result is a still, slightly textured navy backdrop.
// Text and panels are drawn after this, unaffected.
static Draw::Texture *grainTexture;
static bool bgTextureInited = false;  // Separate variable because init could fail.

static void DrawGrainTexture(UIContext &dc, float alpha) {
	if (!grainTexture) {
		return;
	}
	const Bounds bounds = dc.GetBounds();
	const uint32_t color = whiteAlpha(alpha);

	dc.Flush();
	dc.GetDrawContext()->BindTexture(0, grainTexture);

	// The tile is 256x256; draw it in 256-unit tiles across the screen,
	// cropping the UVs on the right/bottom edges.
	const float tileSize = 256.0f;
	for (float x = bounds.x; x < bounds.x2(); x += tileSize) {
		for (float y = bounds.y; y < bounds.y2(); y += tileSize) {
			const float w = std::min(tileSize, bounds.x2() - x);
			const float h = std::min(tileSize, bounds.y2() - y);
			dc.Draw()->DrawTexRect(Bounds(x, y, w, h), 0.0f, 0.0f, w / tileSize, h / tileSize, color);
		}
	}

	dc.Flush();
	dc.RebindTexture();
}

// PPSSPP Classic: builds the grain tile in memory. A deterministic
// xorshift PRNG scatters faint white and black speckles over a fully
// transparent 256x256 tile. Generating it here, instead of shipping a
// PNG through a Gradle unpack step, keeps the Android build script
// free of fork-specific asset plumbing for the theme.
static Draw::Texture *CreateGrainTexture(Draw::DrawContext *draw) {
	const int size = 256;
	std::vector<uint32_t> pixels(size * size, 0x00000000u);
	uint32_t state = 0x9E3779B9u;  // fixed seed: same tile every launch
	for (size_t i = 0; i < pixels.size(); i++) {
		// xorshift32
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		const uint32_t bucket = state % 100;
		if (bucket < 1) {
			pixels[i] = 0x0CFFFFFFu;  // very faint white speckle (alpha 12/255, ~5%)
		} else if (bucket < 2) {
			pixels[i] = 0x0A000000u;  // very faint black speckle (alpha 10/255, ~4%)
		}
	}
	Draw::TextureDesc desc{};
	desc.type = Draw::TextureType::LINEAR2D;
	desc.format = Draw::DataFormat::R8G8B8A8_UNORM;
	desc.width = size;
	desc.height = size;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.initData.push_back((const uint8_t *)pixels.data());
	desc.tag = "GrainTexture";
	return draw->CreateTexture(desc);
}

void UIBackgroundInit(UIContext &dc) {
	const Path bgPng = GetSysDirectory(DIRECTORY_SYSTEM) / "background.png";
	const Path bgJpg = GetSysDirectory(DIRECTORY_SYSTEM) / "background.jpg";
	if (File::Exists(bgPng) || File::Exists(bgJpg)) {
		const Path &bgFile = File::Exists(bgPng) ? bgPng : bgJpg;
		bgTexture = CreateTextureFromFile(dc.GetDrawContext(), bgFile.c_str(), ImageFileType::DETECT, true);
	}
	if (!grainTexture) {
		grainTexture = CreateGrainTexture(dc.GetDrawContext());
	}
}

void UIBackgroundShutdown() {
	if (bgTexture) {
		bgTexture->Release();
		bgTexture = nullptr;
	}
	if (grainTexture) {
		grainTexture->Release();
		grainTexture = nullptr;
	}
	bgTextureInited = false;
}

void DrawBackground(UIContext &dc, float alpha, Lin::Vec3 focus) {
	if (!bgTextureInited) {
		UIBackgroundInit(dc);
		bgTextureInited = true;
	}

	uint32_t bgColor = whiteAlpha(alpha);

	if (bgTexture != nullptr) {
		// A user-supplied background image (background.png/jpg in the
		// SYSTEM directory) still wins, drawn statically as before.
		dc.Flush();
		dc.Begin();
		dc.GetDrawContext()->BindTexture(0, bgTexture);
		dc.Draw()->DrawTexRect(dc.GetBounds(), 0, 0, 1, 1, bgColor);

		dc.Flush();
		dc.RebindTexture();
	} else {
		// PPSSPP Classic: static background - the theme's background
		// colour as a flat fill, plus the grain texture. No animation
		// is drawn here anymore, whatever iBackgroundAnimation says.
		dc.Begin();
		dc.FillRect(UI::Drawable(bgColor & dc.GetTheme().backgroundColor), dc.GetBounds());
		dc.Flush();
		DrawGrainTexture(dc, alpha);
	}
}

uint32_t GetBackgroundColorWithAlpha(const UIContext &dc) {
	return colorAlpha(colorBlend(dc.GetTheme().backgroundColor, 0, 0.5f), 0.72f);  // 0.72 = 183 = B7
}

enum class BackgroundFillMode {
	Stretch = 0,
	AdaptiveCropToScreen = 1,
	FitToScreen = 2,
};

void DrawBackgroundTexture(UIContext &dc, Draw::Texture *texture, Lin::Vec3 focus, float alpha) {
	dc.GetDrawContext()->BindTexture(0, texture);
	uint32_t color = whiteAlpha(std::clamp(alpha, 0.0f, 1.0f)) & 0xFFc0c0c0;

	// TODO: Make this configurable?
	const BackgroundFillMode mode = BackgroundFillMode::AdaptiveCropToScreen;

	const Bounds screenBounds = dc.GetBounds();
	float imageW = screenBounds.w;
	float imageH = screenBounds.h;
	float imageAspect = (float)texture->Width() / (float)texture->Height();

	float squash = imageAspect / screenBounds.AspectRatio();

	// Allow a lot of leeway for the image aspect - let it stretch a bit, and only then start cropping.
	const float aspectLeeway = 0.5f;
	if (mode == BackgroundFillMode::AdaptiveCropToScreen && squash >= 0.6f && squash < 1.7f) {
		imageAspect = screenBounds.AspectRatio();
	}

	// Fit the image into the screen bounds according to the fill mode.
	if (imageAspect > screenBounds.AspectRatio()) {
		// Image is wider than screen.
		if (mode == BackgroundFillMode::AdaptiveCropToScreen) {
			// Crop width.
			imageW = screenBounds.h * imageAspect;
		} else if (mode == BackgroundFillMode::FitToScreen) {
			// Fit height.
			imageH = screenBounds.w / imageAspect;
		}
	} else {
		// Image is taller than screen.
		if (mode == BackgroundFillMode::AdaptiveCropToScreen) {
			// Crop height.
			imageH = screenBounds.w / imageAspect;
		} else if (mode == BackgroundFillMode::FitToScreen) {
			// Fit width.
			imageW = screenBounds.h / imageAspect;
		}
	}

	Bounds finalImageBounds = Bounds::FromCenterWH(screenBounds.centerX(), screenBounds.centerY(), imageW, imageH);

	dc.Draw()->DrawTexRect(finalImageBounds, 0, 0, 1, 1, color);
	dc.Flush();
	dc.RebindTexture();
}

void DrawGameBackground(UIContext &dc, const Path &gamePath, Lin::Vec3 focus, float alpha) {
	using namespace Draw;
	using namespace UI;
	dc.Flush();

	std::shared_ptr<GameInfo> ginfo;
	if (!gamePath.empty()) {
		ginfo = g_gameInfoCache->GetInfo(dc.GetDrawContext(), gamePath, GameInfoFlags::PIC1);
	}

	GameInfoTex *pic = (ginfo && ginfo->Ready(GameInfoFlags::PIC1)) ? ginfo->GetPIC1() : nullptr;
	if (pic && pic->texture) {
		float alphaMul = ease((time_now_d() - pic->timeLoaded) * 3.0f);
		DrawBackgroundTexture(dc, pic->texture, focus, alpha * alphaMul);
	} else {
		::DrawBackground(dc, 1.0f, focus);
		dc.RebindTexture();
		dc.Flush();
	}
}
