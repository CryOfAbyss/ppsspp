#include <algorithm>
#include <string_view>

#include "Common/File/Path.h"
#include "Common/File/DirListing.h"
#include "Common/File/FileUtil.h"
#include "Common/File/VFS/VFS.h"
#include "Common/StringUtils.h"
#include "Common/System/System.h"
#include "Common/Log.h"
#include "Core/Util/PathUtil.h"
#include "Core/Util/DarwinFileSystemServices.h"
#include "Core/Config.h"
#include "Common/VR/PPSSPPVR.h"

bool HasParentDirComponent(std::string_view path) {
	for (size_t i = 0; i < path.size(); ) {
		size_t end = path.find_first_of("/\\", i);
		size_t len = end == std::string_view::npos ? path.size() - i : end - i;
		if (len == 2 && path[i] == '.' && path[i + 1] == '.')
			return true;
		if (end == std::string_view::npos)
			break;
		i = end + 1;
	}
	return false;
}

bool HasPathTraversal(std::string_view path) {
	if (path.find_first_of("/\\") != std::string_view::npos)
		return true;
	return path == "." || path == "..";
}

bool IsSafePathComponent(std::string_view name) {
	// The trailing dot check also catches "." and "..".
	if (name.empty() || name.back() == ' ' || name.back() == '.') {
		return false;
	}
	for (unsigned char c : name) {
		if (c < 0x20 || c == 0x7F || c == '/' || c == '\\' || c == ':') {
			return false;
		}
	}
	return true;
}

Path FindConfigFile(const Path &searchPath, std::string_view baseFilename, bool *exists) {
	// Don't search for an absolute path.
	if (baseFilename.size() > 1 && baseFilename[0] == '/') {
		Path path(baseFilename);
		*exists = File::Exists(path);
		return path;
	}
#ifdef _WIN32
	// Handle paths starting with a drive letter.
	if (baseFilename.size() > 3 && baseFilename[1] == ':' && (baseFilename[2] == '/' || baseFilename[2] == '\\')) {
		Path path(baseFilename);
		*exists = File::Exists(path);
		return path;
	}
#endif

	Path filename = searchPath / baseFilename;
	if (File::Exists(filename)) {
		*exists = true;
		return filename;
	}
	*exists = false;
	// Make sure at least the directory it's supposed to be in exists.
	Path parent = filename.NavigateUp();

	// We try to create the path and ignore if it fails (already exists).
	if (parent != GetSysDirectory(DIRECTORY_SYSTEM)) {
		File::CreateFullPath(parent);
	}
	return filename;
}

// The custom shader and theme directories are lower case for legacy reasons, which is confusing
// since every other directory is upper case - and on a case sensitive file system, like the one
// iOS uses, the case actually matters. So we prefer the upper case name now, but keep using a
// lower case directory that already exists, so nobody has to move their files.
static Path PreferUpperCaseDir(const Path &parent, const char *upperCase, const char *lowerCase) {
	const Path upper = parent / upperCase;
	// Android's shared storage is case-insensitive, so either spelling is found as the upper case one. And
	// on content URIs, each Exists is a call to the storage provider.
	if (parent.Type() == PathType::CONTENT_URI || File::Exists(upper)) {
		return upper;
	}
	const Path lower = parent / lowerCase;
	if (File::Exists(lower)) {
		return lower;
	}
	return upper;
}

Path GetPSPFolderOf(const Path &memStickDirectory) {
	if (!strcasecmp(memStickDirectory.GetFilename().c_str(), "PSP")) {
		// Let's strip this off, to easily allow choosing a root directory named "PSP" on Android.
		return memStickDirectory;
	}
	return memStickDirectory / "PSP";
}

Path GetSysDirectory(PSPDirectories directoryType) {
	const Path &memStickDirectory = g_Config.memStickDirectory;
	const Path pspDirectory = GetPSPFolderOf(memStickDirectory);

	switch (directoryType) {
	case DIRECTORY_PSP:
		return pspDirectory;
	case DIRECTORY_CHEATS:
		return pspDirectory / "Cheats";
	case DIRECTORY_GAME:
		return pspDirectory / "GAME";
	case DIRECTORY_SAVEDATA:
		return pspDirectory / "SAVEDATA";
	case DIRECTORY_SCREENSHOT:
		return pspDirectory / "SCREENSHOT";
	case DIRECTORY_SYSTEM:
		return pspDirectory / "SYSTEM";
	case DIRECTORY_PAUTH:
		return memStickDirectory / "PAUTH";  // This one's at the root...
	case DIRECTORY_EXDATA:
		return memStickDirectory / "EXDATA";  // This one's traditionally at the root...
	case DIRECTORY_DUMP:
		return pspDirectory / "SYSTEM/DUMP";
	case DIRECTORY_SAVESTATE:
		return pspDirectory / "PPSSPP_STATE";
	case DIRECTORY_CACHE:
		return pspDirectory / "SYSTEM/CACHE";
	case DIRECTORY_TEXTURES:
		return pspDirectory / "TEXTURES";
	case DIRECTORY_PLUGINS:
		return pspDirectory / "PLUGINS";
	case DIRECTORY_APP_CACHE:
		if (!g_Config.appCacheDirectory.empty()) {
			return g_Config.appCacheDirectory;
		}
		return pspDirectory / "SYSTEM/CACHE";
	case DIRECTORY_VIDEO:
		return pspDirectory / "VIDEO";
	case DIRECTORY_AUDIO:
		return pspDirectory / "AUDIO";
	case DIRECTORY_CUSTOM_SHADERS:
		return PreferUpperCaseDir(pspDirectory, "SHADERS", "shaders");
	case DIRECTORY_CUSTOM_THEMES:
		return PreferUpperCaseDir(pspDirectory, "THEMES", "themes");
	case DIRECTORY_CUSTOM_OVERLAYS:
		return PreferUpperCaseDir(pspDirectory, "OVERLAYS", "overlays");
	case DIRECTORY_NAND:
		return pspDirectory / "NAND";

	case DIRECTORY_MEMSTICK_ROOT:
		return g_Config.memStickDirectory;
		// Just return the memory stick root if we run into some sort of problem.
	default:
		ERROR_LOG(Log::FileSystem, "Unknown directory type.");
		return g_Config.memStickDirectory;
	}
}

bool CreateSysDirectories() {
#if PPSSPP_PLATFORM(ANDROID)
	const bool createNoMedia = true;
#else
	const bool createNoMedia = false;
#endif

	Path pspDir = GetSysDirectory(DIRECTORY_PSP);
	INFO_LOG(Log::IO, "Creating '%s' and subdirs:", pspDir.c_str());
	// One listing says which are there already. On Android content URIs, asking about each one is a call to the
	// storage provider, and this runs at every startup.
	std::vector<File::FileInfo> listing;
	if (!File::GetFilesInDir(pspDir, &listing)) {
		File::CreateFullPath(pspDir);
		if (!File::Exists(pspDir)) {
			INFO_LOG(Log::IO, "Not a workable memstick directory (%s). Giving up for now", pspDir.c_str());
			return false;
		}
	}
	auto exists = [&](const Path &path) {
		std::string name;
		if (!pspDir.ComputePathTo(path, name) || name.find('/') != std::string::npos) {
			// Deeper than the listing.
			return File::Exists(path);
		}
		return std::any_of(listing.begin(), listing.end(), [&](const File::FileInfo &f) {
			return f.isDirectory && f.name == name;
		});
	};

	// Create the default directories that a real PSP creates. Good for homebrew so they can
	// expect a standard environment. Skipping THEME though, that's pointless.
	static const PSPDirectories sysDirs[] = {
		DIRECTORY_CHEATS,
		DIRECTORY_SAVEDATA,
		DIRECTORY_SAVESTATE,
		DIRECTORY_GAME,
		DIRECTORY_SYSTEM,
		DIRECTORY_TEXTURES,
		DIRECTORY_PLUGINS,
		DIRECTORY_CACHE,
	};

	for (auto dir : sysDirs) {
		Path path = GetSysDirectory(dir);
		if (exists(path)) {
			// With its .nomedia, from when it was created.
			continue;
		}
		File::CreateFullPath(path);
		if (createNoMedia) {
			// Create a nomedia file in each specified subdirectory.
			File::CreateEmptyFile(path / ".nomedia");
		}
	}

	// PPSSPP Classic fork: bundle CWCheat files for the target games,
	// written into the Cheats folder when it is set up. All ship
	// disabled (_C0); the player enables them per game in the pause
	// menu's Cheats screen. Existing files are never overwritten, so
	// changes the player makes (the cheat screen writes the on/off
	// state back to the file) survive app updates.
	// Codes: PPSSPP forums 60 FPS master list (see STAGE4_NOTES.md);
	// the Juiced 2 [USA] file is owner-requested, from the public
	// CWCheat database (etherealgames mirror / libretro cheat db).
	{
		struct BundledCheat {
			const char *fileName;
			std::string_view contents;
		};
		static const char juicedEliminatorCheats[] =
			"// Bundled by PPSSPP Classic (Rebuild by CryOfAbyssTEAM): 60 FPS patch from the PPSSPP forums 60 FPS master list.\n"
			"_S ULUS-10090\n"
			"_G Juiced Eliminator [USA]\n"
			"_C0 60 FPS\n"
			"_L 0x201AEB74 0x00000000\n";
		static const char mcLARemixCheats[] =
			"// Bundled by PPSSPP Classic (Rebuild by CryOfAbyssTEAM): codes from the PPSSPP forums 60 FPS master list.\n"
			"// Midnight Club L.A. Remix is a native 60 FPS game: \"60 FPS [Default]\" restores/forces the original 60 FPS values, \"30 FPS\" caps it for weak hardware.\n"
			"_S ULUS-10383\n"
			"_G Midnight Club L.A. Remix [USA]\n"
			"_C0 60 FPS [Default]\n"
			"_L 0xE005003C 0x10003800\n"
			"_L 0x10003800 0x0000003C\n"
			"_L 0x50003450 0x00000018\n"
			"_L 0x00003804 0x00000000\n"
			"_L 0x202ACFEC 0x0E2AB395\n"
			"_L 0x202ACFF4 0x8F84A258\n"
			"_C0 30 FPS\n"
			"_L 0xE009001E 0x10003800\n"
			"_L 0x10003800 0x0000001E\n"
			"_L 0x20003804 0x0E2AB395\n"
			"_L 0x20003808 0x00000000\n"
			"_L 0x2000380C 0x0E2F232A\n"
			"_L 0x20003810 0x00000000\n"
			"_L 0x20003814 0x0A2AB3FE\n"
			"_L 0x20003818 0x8F84A258\n"
			"_L 0x202ACFEC 0x0A200E01\n"
			"_L 0x202ACFF4 0x00000000\n"
			"// Gameplay codes below: public CWCheat database [US] page for ULUS-10383 (etherealgames mirror / libretro cheat db); 'Unlock prototype cheats' from Silent's reverse-engineering write-up - it un-gates the game's built-in cheat passwords (cars, all, parts, cities, allcash, cash). Verified 2026-12-07, see MCLA_CHEAT_HUNT.md.\n"
			"_C0 Unlock prototype cheats\n"
			"_L 0x20067094 0x00000000\n"
			"_C0 Unlimited Nitro (LA)\n"
			"_L 0x204D9E40 0x00040064\n"
			"_L 0x204DA6B0 0x00040064\n"
			"_L 0x204DA6E0 0x00040064\n"
			"_L 0x20E91D28 0x00040064\n"
			"_C0 Max/Infinite Nitro (Press X+Square)\n"
			"_L 0x200D8E3C 0x00000000\n"
			"_L 0x200D8E44 0x00000000\n"
			"_L 0x217FF418 0x0000C000\n"
			"_L 0x200D8E3C 0x3C013F80\n"
			"_L 0x200D8E44 0xAE4101B0\n"
			"_L 0xD2000000 0x00000000\n"
			"_C0 Inf. Nitro\n"
			"_L 0x6042F2C8 0x00000005\n"
			"_L 0x00000001 0x00000222\n"
			"_C0 Max/Infinite Cash\n"
			"_L 0x20526FC0 0x05F5E0FF\n"
			"_C0 Infinite Cash\n"
			"_L 0x20526FC0 0x77359400\n"
			"_C0 Ca$h 9,555,000 (LA)\n"
			"_L 0x20526FC0 0x0091CC38\n"
			"_C0 Inf. In-The-Zone v2\n"
			"_L 0x604DA4C0 0x00000005\n"
			"_L 0x00020001 0x00000108\n"
			"_C0 Max Rep: Legend Status\n"
			"_L 0x2056A470 0x00004E20\n"
			"_L 0x2056A474 0x00004E20\n"
			"_C0 Disable AI\n"
			"_L 0x20351FBC 0xA2700001\n"
			"_L 0x217AE9E8 0x00000001\n"
			"_L 0x20351FBC 0xA2600001\n"
			"_L 0xD2000000 0x00000000\n"
			"_C0 Unlimited Damage (LA)\n"
			"_L 0x214757A4 0x00000000\n"
			"_L 0x214757A8 0x00000000\n"
			"_L 0x21431244 0x00000000\n"
			"_L 0x21431248 0x00000000\n"
			"_C0 Infinite Car Health v2\n"
			"_L 0x604D665C 0x00000000\n"
			"_L 0x00020001 0x00000024\n"
			"_C0 Draw distance FIX\n"
			"_L 0x200AAB00 0xAC800000\n"
			"_C0 Draw distance NO-FIX [Default]\n"
			"_L 0x200AAB00 0xAC850000\n";
		static const char juiced2USACheats[] =
			"// Bundled by PPSSPP Classic (Rebuild by CryOfAbyssTEAM): owner-requested codes for Juiced 2 HIN [USA], from the public CWCheat database.\\n"
			"// Cash writes the canonical profile cash slot with exactly 999999 (0x000F423F). The two NOS variants use different mechanisms; use the one that works.\\n"
			"_S ULUS-10312\n"
			"_G Juiced 2: Hot Import Nights [USA]\n"
			"_C0 Cash 999,999\n"
			"_L 0x21543D8C 0x000F423F\n"
			"_C0 Unlimited NOS\n"
			"_L 0x2020F29C 0x00000000\n"
			"_C0 Unlimited NOS (Alt)\n"
			"_L 0x20CB8ADC 0x75948456\n"
			"_C0 99 Prototype Points\n"
			"_L 0x21544334 0x00000063\n"
			"_C0 99 Visual Points\n"
			"_L 0x01544326 0x00000063\n";
		static const char legoBatmanCheats[] =
			"// Bundled by PPSSPP Classic (Rebuild by CryOfAbyssTEAM): codes for LEGO Batman [USA] (ULUS-10380) from the public CWCheat database (etherealgames mirror / libretro cheat db), converted to PPSSPP code format preserving the original write sizes; the general extras (Infinite Health, Extra Hearts, Immune To Freeze, Score Multiplier x10, Unlock All Data, Have All Minikits) are from the libretro US cheat file. Verified 2026-12-07.\n"
			"_S ULUS-10380\n"
			"_G LEGO Batman: The Videogame [US]\n"
			"_C0 Infinite Studs\n"
			"_L 0x20563DC0 0x3B9AC9FF\n"
			"_C0 Max Studs\n"
			"_L 0x203C2000 0x3B9AC9FF\n"
			"_C0 Credits\n"
			"_L 0x20563DC0 0xEE6B2800\n"
			"_C0 Infinite Health\n"
			"_L 0x20335E78 0x00001D01\n"
			"_C0 Extra Hearts\n"
			"_L 0x20335EDC 0x00001C01\n"
			"_C0 Immune To Freeze\n"
			"_L 0x20335E24 0x00001A01\n"
			"_C0 Score Multiplier x10\n"
			"_L 0x20335D60 0x00001301\n"
			"_C0 Extra Suits\n"
			"_L 0x00563FFC 0x000000FF\n"
			"_C0 Extras Purchased & Unlocked\n"
			"_L 0x20563D88 0xFFFFFFFF\n"
			"_L 0x20563DA8 0xFFFFFFFF\n"
			"_C0 Unlock All Data\n"
			"_L 0x20563D70 0xFFFFFFFF\n"
			"_L 0x20563D74 0xFFFFFFFF\n"
			"_C0 Have All Minikits\n"
			"_L 0x203C1D14 0x0000000A\n"
			"_L 0x203C1D18 0x0000000A\n"
			"_L 0x203C1D1C 0x0000000A\n"
			"_C0 Robin Infinite Attract Suit Pieces\n"
			"_L 0x0056EC94 0x00000063\n"
			"_C0 Alfred\n"
			"_L 0x00563EC7 0x00000003\n"
			"_C0 Bane\n"
			"_L 0x00563ECD 0x00000003\n"
			"_C0 Batgirl\n"
			"_L 0x00563EB6 0x00000003\n"
			"_C0 Batman\n"
			"_L 0x00563EB4 0x00000003\n"
			"_C0 Bat-Tank\n"
			"_L 0x00563FD5 0x00000003\n"
			"_C0 Bruce Wayne\n"
			"_L 0x00563ECC 0x00000003\n"
			"_C0 Bruce Wayne's Private Jet\n"
			"_L 0x00563FC3 0x00000003\n"
			"_C0 Catwoman\n"
			"_L 0x00563EB8 0x00000003\n"
			"_C0 Catwoman (Classic)\n"
			"_L 0x00563EB9 0x00000003\n"
			"_C0 Catwoman's Motorcycle\n"
			"_L 0x00563FC4 0x00000003\n"
			"_C0 Clayface\n"
			"_L 0x00563EC3 0x00000003\n"
			"_C0 Clown Goon\n"
			"_L 0x00563EEC 0x00000003\n"
			"_C0 Commissioner Gordon\n"
			"_L 0x00563ECF 0x00000003\n"
			"_C0 Fishmonger\n"
			"_L 0x00563F7F 0x00000003\n"
			"_C0 Freeze Girl\n"
			"_L 0x00563EEF 0x00000003\n"
			"_C0 Garbage Truck\n"
			"_L 0x00563FCF 0x00000003\n"
			"_C0 Goon Helicopter\n"
			"_L 0x00563FCC 0x00000003\n"
			"_C0 Harbor Helicopter\n"
			"_L 0x00563FB5 0x00000003\n"
			"_C0 Harley Quinn\n"
			"_L 0x00563EBF 0x00000003\n"
			"_C0 Harley Quinn's Hammer Truck\n"
			"_L 0x00563F81 0x00000003\n"
			"_C0 Hero 1\n"
			"_L 0x00563EFD 0x00000003\n"
			"_C0 Hero 2\n"
			"_L 0x00563EFE 0x00000003\n"
			"_C0 Hush\n"
			"_L 0x00563EBC 0x00000003\n"
			"_C0 Joker Goon\n"
			"_L 0x00563EEA 0x00000003\n"
			"_C0 Joker Henchman\n"
			"_L 0x00563EEB 0x00000003\n"
			"_C0 Killer Croc\n"
			"_L 0x00563EC2 0x00000003\n"
			"_C0 Killer Moth\n"
			"_L 0x00563ECE 0x00000003\n"
			"_C0 Mad Hatter\n"
			"_L 0x00563ED5 0x00000003\n"
			"_C0 Mad Hatter's Glider\n"
			"_L 0x00563FD6 0x00000003\n"
			"_C0 Mad Hatter's Steamboat\n"
			"_L 0x00563FD2 0x00000003\n"
			"_C0 Man-Bat\n"
			"_L 0x00563EC4 0x00000003\n"
			"_C0 Military Policeman\n"
			"_L 0x00563EE6 0x00000003\n"
			"_C0 Mr. Freeze\n"
			"_L 0x00563ECA 0x00000003\n"
			"_C0 Mr. Freeze's Iceberg\n"
			"_L 0x00563FD1 0x00000003\n"
			"_C0 Mr. Freeze's Kart\n"
			"_L 0x00563F86 0x00000003\n"
			"_C0 Nightwing\n"
			"_L 0x00563EC5 0x00000003\n"
			"_C0 Penguin Goon\n"
			"_L 0x00563EE7 0x00000003\n"
			"_C0 Penguin Goon Submarine\n"
			"_L 0x00563F74 0x00000003\n"
			"_C0 Penguin Henchman\n"
			"_L 0x00563EE8 0x00000003\n"
			"_C0 Penguin Minion\n"
			"_L 0x00563EDD 0x00000003\n"
			"_C0 Poison Ivy\n"
			"_L 0x00563EC9 0x00000003\n"
			"_C0 Poison Ivy Goon\n"
			"_L 0x00563EF8 0x00000003\n"
			"_C0 Police Bike\n"
			"_L 0x00563FCE 0x00000003\n"
			"_C0 Police Boat\n"
			"_L 0x00563F52 0x00000003\n"
			"_C0 Police Car\n"
			"_L 0x00563FCD 0x00000003\n"
			"_C0 Police Helicopter\n"
			"_L 0x00563FC6 0x00000003\n"
			"_C0 Police Marksman\n"
			"_L 0x00563EF7 0x00000003\n"
			"_C0 Police Officer\n"
			"_L 0x00563EF4 0x00000003\n"
			"_C0 Police Van\n"
			"_L 0x00563FD3 0x00000003\n"
			"_C0 Police Watercraft\n"
			"_L 0x00563F85 0x00000003\n"
			"_C0 Ra's al Ghul\n"
			"_L 0x00563EC6 0x00000003\n"
			"_C0 Riddler Goon\n"
			"_L 0x00563EED 0x00000003\n"
			"_C0 Riddler Henchman\n"
			"_L 0x00563EEE 0x00000003\n"
			"_C0 Riddler's Jet\n"
			"_L 0x00563FD0 0x00000003\n"
			"_C0 Robin\n"
			"_L 0x00563EB5 0x00000003\n"
			"_C0 Robin's Submarine\n"
			"_L 0x00563FC1 0x00000003\n"
			"_C0 S.W.A.T.\n"
			"_L 0x00563EF6 0x00000003\n"
			"_C0 Sailor\n"
			"_L 0x00563EE1 0x00000003\n"
			"_C0 Scientist\n"
			"_L 0x00563EDF 0x00000003\n"
			"_C0 Security Guard\n"
			"_L 0x00563EE4 0x00000003\n"
			"_C0 The Joker\n"
			"_L 0x00563EBD 0x00000003\n"
			"_C0 The Joker (Tropical)\n"
			"_L 0x00563EBE 0x00000003\n"
			"_C0 The Joker's Van\n"
			"_L 0x00563FCA 0x00000003\n"
			"_C0 The Penguin\n"
			"_L 0x00563EC0 0x00000003\n"
			"_C0 The Riddler\n"
			"_L 0x00563EC1 0x00000003\n"
			"_C0 The Scarecrow\n"
			"_L 0x00563EC8 0x00000003\n"
			"_C0 Two-Face\n"
			"_L 0x00563EBB 0x00000003\n"
			"_C0 Two-Face's Armored Truck\n"
			"_L 0x00563F7A 0x00000003\n"
			"_C0 Yeti\n"
			"_L 0x00563EF1 0x00000003\n"
			"_C0 Zoo Sweeper\n"
			"_L 0x00563EFA 0x00000003\n";
		static const BundledCheat bundledCheats[] = {
			{ "ULUS10090.ini", juicedEliminatorCheats },
			{ "ULUS10383.ini", mcLARemixCheats },
			{ "ULUS10312.ini", juiced2USACheats },
			{ "ULUS10380.ini", legoBatmanCheats },
		};
		const Path cheatsDir = GetSysDirectory(DIRECTORY_CHEATS);
		for (const BundledCheat &cheat : bundledCheats) {
			const Path cheatPath = cheatsDir / cheat.fileName;
			if (File::Exists(cheatPath)) {
				continue;
			}
			FILE *f = File::OpenCFile(cheatPath, "wb");
			if (f) {
				fwrite(cheat.contents.data(), 1, cheat.contents.size(), f);
				fclose(f);
				INFO_LOG(Log::IO, "Wrote bundled cheat file '%s'", cheatPath.c_str());
			}
		}

		// PPSSPP Classic fork: place the bundled CWCheat database in
		// the Cheats folder as cheat.db - the exact path the cheat
		// screen's "Import from PSP/Cheats/cheat.db" action reads
		// (GetGlobalCheatFilePath in UI/CwCheatScreen.cpp), so every
		// game in the database is one tap away with zero file
		// management. Bundle v2 (2026-12-27) is USA + Japan:
		// USA ULUS/UCUS/NPUH/NPUG/NPUZ/NPUX (753 games, 33250
		// cheats) plus Japan ULJM/ULJS/NPJH/UCJS/NPJG/UCJB/NPJB/
		// UCJM/NPJJ/ALJS/UCJX/NPXP (1023 games, 31163 cheats),
		// 1776 games / 64413 cheats total, all default OFF (_C0),
		// filtered from CWCheat-Database-Plus by Saramagrean -
		// the database PPSSPP's own metadata points to. It
		// ships as the APK asset assets/cheat.db (the repo assets/
		// folder is packaged into the APK, compressed); on Android
		// the asset VFS is registered before NativeInit runs
		// (android/jni/app-android.cpp), and CreateSysDirectories is
		// only called from NativeInit's PostLoadConfig onwards, so
		// g_VFS can read it here. On platforms without the asset
		// this simply skips.
		//
		// Install/upgrade rule: write when cheat.db is missing, when
		// it is still the pre-marker bundled database (exactly 64241
		// bytes), or when it carries a bundled marker that is not
		// the current one - the v1 USA-only bundle
		// (CryOfAbyssTEAM-USA-CHEATDB v1) auto-upgrades to v2
		// (CryOfAbyssTEAM-CHEATDB v2). A database the player
		// downloaded in-app or edited themselves (no bundled
		// marker, other size) is never clobbered, and neither is a
		// current v2 file. Bump the isCurrent marker together with
		// the bundled cheat.db header on every bundle upgrade.
		const Path cheatDbPath = cheatsDir / "cheat.db";
		bool installCheatDb = !File::Exists(cheatDbPath);
		if (!installCheatDb) {
			FILE *existing = File::OpenCFile(cheatDbPath, "rb");
			if (existing) {
				char head[256] = {};
				size_t headSize = fread(head, 1, sizeof(head) - 1, existing);
				fseek(existing, 0, SEEK_END);
				long existingSize = ftell(existing);
				fclose(existing);
				std::string_view headView(head, headSize);
				const bool hasMarker = headView.find("CryOfAbyssTEAM-USA-CHEATDB") != std::string_view::npos ||
					headView.find("CryOfAbyssTEAM-CHEATDB") != std::string_view::npos;
				const bool isCurrent = headView.find("CryOfAbyssTEAM-CHEATDB v2") != std::string_view::npos;
				installCheatDb = (hasMarker && !isCurrent) || existingSize == 64241;
			}
		}
		if (installCheatDb) {
			size_t cheatDbSize = 0;
			uint8_t *cheatDbData = g_VFS.ReadFile("cheat.db", &cheatDbSize);
			if (cheatDbData) {
				FILE *f = File::OpenCFile(cheatDbPath, "wb");
				if (f) {
					fwrite(cheatDbData, 1, cheatDbSize, f);
					fclose(f);
					INFO_LOG(Log::IO, "Wrote bundled cheat database '%s'", cheatDbPath.c_str());
				}
				delete[] cheatDbData;
			}
		}
	}
	return true;
}

Path GetGameConfigFilePath(const Path &searchPath, std::string_view gameId, bool *exists) {
	std::string_view ppssppIniFilename = IsVREnabled() ? "_ppssppvr.ini" : "_ppsspp.ini";
	std::string iniFileName = join(gameId, ppssppIniFilename);
	Path iniFileNameFull = FindConfigFile(searchPath, iniFileName, exists);
	return iniFileNameFull;
}

// On iOS, the path to the app documents directory changes on each launch.
// Example path:
// /var/mobile/Containers/Data/Application/0E0E89DE-8D8E-485A-860C-700D8BC87B86/Documents/PSP/GAME/SuicideBarbie
// The GUID part changes on each launch.
bool TryUpdateSavedPath(Path *path) {
#if PPSSPP_PLATFORM(IOS) && !defined(__LIBRETRO__)
	// DEBUG_LOG(Log::Loader, "Original path: %s", path->c_str());
	std::string pathStr = path->ToString();
	if (startsWith(pathStr, "/private/var/mobile/Containers/Data/Application/")) {
		// For in-application files only, strip off the /private prefix if present - it's sometimes there, sometimes not.
		pathStr = pathStr.substr(8);
	}

	const std::string_view applicationRoot = "/var/mobile/Containers/Data/Application/";
	if (startsWith(pathStr, applicationRoot)) {
		size_t documentsPos = pathStr.find("/Documents/");
		if (documentsPos == std::string::npos) {
			return false;
		}
		std::string memstick = g_Config.memStickDirectory.ToString();
		size_t memstickDocumentsPos = memstick.find("/Documents");  // Note: No trailing slash, or we won't find it.
		*path = Path(memstick.substr(0, memstickDocumentsPos) + pathStr.substr(documentsPos));
	}

	if (File::Exists(*path)) {
		return true;
	}

	// Still doesn't exist? Maybe got de-authorized
	// Try to "unlock" the path before the file loader hits it
	Path newFilename = DarwinFileSystemServices::reauthorizeBookmarkByPath(*path);
	if (!newFilename.empty()) {
		INFO_LOG(Log::UI, "Bookmark rename: %s -> %s", path->c_str(), newFilename.c_str());
		*path = newFilename;
		return true;
	}
	
	// Path can't be auto-updated.
#endif
	return false;
}

Path GetFailedBackendsDir() {
	Path failedBackendsDir;
	if (System_GetPropertyBool(SYSPROP_SUPPORTS_PERMISSIONS)) {
		failedBackendsDir = GetSysDirectory(DIRECTORY_APP_CACHE);
	} else {
		failedBackendsDir = GetSysDirectory(DIRECTORY_SYSTEM);
	}
	return failedBackendsDir;
}

std::string GetFriendlyPath(Path path, const Path &rootMatch, std::string_view rootDisplay) {
	const Path &root = rootMatch.empty() ? g_Config.memStickDirectory : rootMatch;

	// Show relative to memstick root if there.
	if (path.StartsWith(root)) {
		std::string p;
		if (root.ComputePathTo(path, p)) {
			return join(rootDisplay, p);
		}
		std::string str = path.ToString();
		if (root.size() < str.length()) {
			return join(rootDisplay, str.substr(root.size()));
		} else {
			return std::string(rootDisplay);
		}
	}

// On iOS and tvOS, HOME is the app's container.
#if !PPSSPP_PLATFORM(ANDROID) && (PPSSPP_PLATFORM(LINUX) || PPSSPP_PLATFORM(MAC) || PPSSPP_PLATFORM(IOS))
	std::string str = path.ToString();
	char *home = getenv("HOME");
	if (home != nullptr && !strncmp(str.c_str(), home, strlen(home))) {
		return "~" + str.substr(strlen(home));
	}
#endif
	return path.ToVisualString();
}

Path GetDefaultDesktopMemStickDirectory() {
	const char *home = getenv("HOME");
#if PPSSPP_PLATFORM(MAC)
	return Path(home ? home : ".") / ".config/ppsspp";
#else
	std::string config;
	if (getenv("XDG_CONFIG_HOME") != nullptr) {
		config = getenv("XDG_CONFIG_HOME");
	} else if (home) {
		config = home + std::string("/.config");
	} else {
		// Just in case.
		config = "./config";
	}
	return Path(config) / "ppsspp";
#endif
}
