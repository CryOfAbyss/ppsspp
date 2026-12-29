import java.util.Base64
import java.util.zip.ZipInputStream

plugins {
	id("com.android.application")
	id("com.google.protobuf")
}

// Utility function used to get the git version
// All the below replaces the following "gladed.androidgitversion" config:
// configure<com.gladed.androidgitversion.AndroidGitVersionExtension> {
//   codeFormat = "MNNPPBBBB"
//   format = "%tag%%-count%%-branch%%-dirty%"
//   prefix = "v"  // Only tags beginning with v are considered.
//   untrackedIsDirty = false
// }

fun ProviderFactory.git(vararg args: String): String {
	val result = exec {
		commandLine("git", *args)
		isIgnoreExitValue = true
	}
	return result.standardOutput.asText.get().trim()
}

val gitTag = providers.git("describe", "--tags", "--match", "v*", "--abbrev=0")
	.ifEmpty { "v0.0.0" }
val commitsSinceTag = providers.git(
	"rev-list", "$gitTag..HEAD", "--count"
).toIntOrNull() ?: 0
val branchName = providers.git(
	"rev-parse", "--abbrev-ref", "HEAD"
).replace("/", "-")
val isDirty = providers.git("status", "--porcelain")
	.lineSequence()
	.any { it.isNotBlank() && !it.startsWith("??") } // untrackedIsDirty = false

val versionParts = gitTag
	.removePrefix("v")
	.split(".")
	.mapNotNull { it.toIntOrNull() }

// Ensure we have at least 3 components by padding with 0
val major = versionParts.getOrElse(0) { 0 }
val minor = versionParts.getOrElse(1) { 0 }
val patch = versionParts.getOrElse(2) { 0 }

val gitVersionName = if (commitsSinceTag == 0) gitTag else buildString {
	append(gitTag)
	append("-")
	append(commitsSinceTag)
	append("-")
	append(branchName)
	if (isDirty) append("-dirty")
}

val gitVersionCode =
	major * 100_000_000 +
		minor * 1000_000 +
		patch * 10_000 +
		commitsSinceTag

dependencies {
	// appcompat 1.8.0 and later need minSdk 23.
	implementation("androidx.appcompat:appcompat:1.7.1")
	implementation("androidx.documentfile:documentfile:1.1.0")
	// Keep the runtime and protoc versions in step.
	implementation("com.google.protobuf:protobuf-javalite:4.36.2")
	// Leak detection for debug builds, opt-in since its heap dumps freeze the app: ./gradlew -PleakCanary ...
	if (project.hasProperty("leakCanary")) {
		debugImplementation("com.squareup.leakcanary:leakcanary-android:2.14")
	}
}

protobuf {
	protoc {
		artifact = "com.google.protobuf:protoc:4.36.2"
	}

	generateProtoTasks {
		all().forEach { task ->
			task.builtins {
				register("java") {
					option("lite")
				}
			}
		}
	}
}

android {
	flavorDimensions.add("variant")
	namespace = "org.ppsspp.ppsspp"
	signingConfigs {
		// PPSSPP Classic fork: private release signing. When the
		// PPSSPP_SIGNING_KEYSTORE environment variable points at a
		// keystore (the GitHub Actions workflow sets it, together with
		// the password variables, from repository secrets), the debug
		// and optimized configs sign with that private keystore. When
		// the variable is absent, both fall back to the committed
		// debug.keystore, exactly as before - builds keep working
		// unchanged until the signing secrets are set up.
		val privateKeystore = System.getenv("PPSSPP_SIGNING_KEYSTORE")?.takeIf { it.isNotBlank() }
		getByName("debug") {
			if (privateKeystore != null) {
				storeFile = file(privateKeystore)
				storePassword = System.getenv("PPSSPP_SIGNING_STORE_PASS")
				keyAlias = System.getenv("PPSSPP_SIGNING_KEY_ALIAS")
				keyPassword = System.getenv("PPSSPP_SIGNING_KEY_PASS")
			} else {
				storeFile = file("debug.keystore")
			}
		}
		create("optimized") {
			if (privateKeystore != null) {
				storeFile = file(privateKeystore)
				storePassword = System.getenv("PPSSPP_SIGNING_STORE_PASS")
				keyAlias = System.getenv("PPSSPP_SIGNING_KEY_ALIAS")
				keyPassword = System.getenv("PPSSPP_SIGNING_KEY_PASS")
			} else {
				storeFile = file("debug.keystore")
			}
		}
		if (project.hasProperty("RELEASE_STORE_FILE")) {
			create("release") {
				storeFile = file(project.property("RELEASE_STORE_FILE") as String)
				storePassword = project.property("RELEASE_STORE_PASSWORD") as String
				keyAlias = project.property("RELEASE_KEY_ALIAS") as String
				keyPassword = project.property("RELEASE_KEY_PASSWORD") as String
			}
		}
	}

	compileSdk = 37
	ndkVersion = "29.0.14206865"

	compileOptions {
		sourceCompatibility = JavaVersion.VERSION_17
		targetCompatibility = JavaVersion.VERSION_17
	}

	lint {
		baseline = file("lint-baseline.xml")
	}

	defaultConfig {
		applicationId = "com.cryofabyssteam.ppsspp"
		// Access the git version info via the extension
		if (gitVersionName != "unknown") {
			println("INFO: Overriding Android Version Name, Code: $gitVersionName $gitVersionCode")
			versionName = gitVersionName
			versionCode = gitVersionCode
		} else {
			println("(not using these:) Android Version Name, Code: $gitVersionName $gitVersionCode")
		}
		file("versionname.txt").writeText(gitVersionName)
		file("versioncode.txt").writeText(gitVersionCode.toString())

		minSdk = 21
		targetSdk = 37
		if (project.hasProperty("ANDROID_VERSION_CODE") && project.hasProperty("ANDROID_VERSION_NAME")) {
			versionCode = (project.property("ANDROID_VERSION_CODE") as String).toInt()
			versionName = project.property("ANDROID_VERSION_NAME") as String
		}
		// PPSSPP Classic fork: this fork ships under its OWN release
		// version, not the upstream git-describe string computed above
		// (versionname.txt / versioncode.txt still carry the git values
		// for anything that reads them, and the native PPSSPP_GIT_VERSION
		// string is untouched). Scheme: versionName is "MAJOR.MINOR" and
		// versionCode = MAJOR*100 + MINOR (1.1 -> 101, 1.2 -> 102,
		// 2.0 -> 200). The versionCode history restarts with this scheme
		// because the applicationId changed to
		// com.cryofabyssteam.ppsspp in the same release - version codes
		// only ever compete within a single package name.
		versionName = "1.2"
		versionCode = 123
	}
	buildTypes {
		getByName("debug") {
			isDefault = true
			isMinifyEnabled = false
			isJniDebuggable = true
			signingConfig = signingConfigs.getByName("debug")
		}
		create("optimized") {
			isMinifyEnabled = false
			isJniDebuggable = true
			signingConfig = signingConfigs.getByName("debug")
		}
		getByName("release") {
			isMinifyEnabled = false
			if (project.hasProperty("RELEASE_STORE_FILE")) {
				println("RELEASE_STORE_FILE is set. Using as signing config.")
				signingConfig = signingConfigs.getByName("release")
			} else {
				println("WARNING: RELEASE_STORE_FILE is missing. Release builds will be unusable.")
			}
		}
	}
	externalNativeBuild {
		cmake {
			path = file("../CMakeLists.txt")
		}
	}
	packaging {
		jniLibs.useLegacyPackaging = true
	}
	sourceSets {
		getByName("main") {
			manifest.srcFile("AndroidManifest.xml")
			res.directories.add("res")
			java.directories.add("src")
			aidl.directories.add("src")
			resources.directories.add("src")
			assets.directories.add("../assets")
		}
		create("normal") {
			res.directories.add("normal/res")
		}
		create("gold") {
			res.directories.add("gold/res")
		}
		create("vr") {
			res.directories.add("normal/res")
			manifest.srcFile("VRManifest.xml")
		}
		create("legacy") {
			res.directories.add("legacy/res")
		}
	}
	productFlavors {
		create("normal") {
			isDefault = true
			applicationId = "com.cryofabyssteam.ppsspp"
			dimension = "variant"
			externalNativeBuild {
				cmake {
					arguments.addAll(listOf(
						"-DANDROID=true",
						"-DANDROID_PLATFORM=android-21",
						"-DANDROID_TOOLCHAIN=clang",
						"-DANDROID_CPP_FEATURES=",
						"-DANDROID_STL=c++_shared"
					))
				}
			}
			ndk {
				abiFilters.addAll(listOf("armeabi-v7a", "arm64-v8a")) // PPSSPP Classic fork: phones only, x86_64 dropped
				// debugSymbolLevel = "FULL"  // These don't actually help much in the Google Play crash report. We do still have symbols locally.
			}
		}
		create("gold") {
			applicationId = "org.ppsspp.ppssppgold"
			dimension = "variant"
			externalNativeBuild {
				cmake {
					arguments.addAll(listOf(
						"-DANDROID=true",
						"-DANDROID_PLATFORM=android-21",
						"-DANDROID_TOOLCHAIN=clang",
						"-DANDROID_CPP_FEATURES=",
						"-DANDROID_STL=c++_shared",
						"-DGOLD=TRUE"
					))
				}
			}
			ndk {
				abiFilters.addAll(listOf("armeabi-v7a", "arm64-v8a", "x86_64"))
				// debugSymbolLevel = "FULL"
			}
		}
		create("legacy") {
			applicationId = "org.ppsspp.ppsspplegacy"
			dimension = "variant"
			targetSdk = 29  // To avoid scoped storage, which is the point of the legacy APK
			externalNativeBuild {
				cmake {
					arguments.addAll(listOf(
						"-DANDROID=true",
						"-DANDROID_PLATFORM=android-21",
						"-DANDROID_TOOLCHAIN=clang",
						"-DANDROID_CPP_FEATURES=",
						"-DANDROID_STL=c++_shared",
						"-DANDROID_LEGACY=TRUE"
					))
				}
			}
			ndk {
				abiFilters.addAll(listOf("armeabi-v7a", "arm64-v8a"))
				// debugSymbolLevel = "FULL"
			}
		}
		create("vr") {
			applicationId = "org.ppsspp.ppssppvr"
			dimension = "variant"
			targetSdk = 29  // To avoid scoped storage, which doesn't work properly on Oculus
			externalNativeBuild {
				cmake {
					arguments.addAll(listOf(
						"-DANDROID=true",
						"-DANDROID_PLATFORM=android-21",
						"-DANDROID_TOOLCHAIN=clang",
						"-DANDROID_CPP_FEATURES=",
						"-DANDROID_STL=c++_shared",
						"-DOPENXR=TRUE",
						"-DANDROID_LEGACY=TRUE"
					))
				}
			}
			ndk {
				abiFilters.addAll(listOf("arm64-v8a"))
			}
		}
	}
	buildFeatures {
		aidl = true
		buildConfig = true
	}
}
androidComponents {
	beforeVariants(selector().all()) { variantBuilder ->
		// **FIXED**: Using simple "setOf"
		val enabledVariants = setOf(
			"normalDebug", "normalOptimized", "normalRelease",
			"goldDebug", "goldRelease",
			"vrDebug", "vrOptimized", "vrRelease",
			"legacyDebug", "legacyOptimized", "legacyRelease"
		)
		variantBuilder.enable = variantBuilder.name in enabledVariants
	}
}

/*
afterEvaluate {
	android.sourceSets.getByName("main").assets.srcDirs.forEach {
		println(it)
	}
}*/

// Use the below to get a lot of deprecation warnings.
// Not really useful to fix most of them though, as the old paths are often needed to support
// old Android versions.
/*
tasks.withType<JavaCompile> {
	options.compilerArgs.addAll(listOf("-Xlint:deprecation"))
}
*/

// PPSSPP Classic fork (Stage 3.3 v2 prep): the MC L.A. Remix button art
// is stored in the repo as base64 text (mcla_ui/pack.b64 in the repo
// root) because the fork's contribution pipe cannot carry binary files.
// Unpack it into assets/mcla_ui/ before the asset merge step so the
// PNGs ship inside the APK, where the overlay will load them via VFS.
tasks.register("unpackMclaUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root. (v1 used rootProject, which is NOT the
		// android dir in this build, so the pack was silently skipped
		// and the APK shipped without the art.)
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "mcla_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackMclaUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackMclaUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the Juiced 2 HIN button art
// (ju2_ui/pack.b64 in the repo root) - unpacked into assets/ju2_ui/ so
// the Juiced 2 overlay can load the PNGs via VFS.
tasks.register("unpackJu2UiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "ju2_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackJu2UiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackJu2UiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the Juiced Eliminator
// button art (je_ui/pack.b64 in the repo root) - unpacked into
// assets/je_ui/ so the Juiced Eliminator overlay can load the PNGs
// via VFS.
tasks.register("unpackJeUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "je_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackJeUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackJeUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the SEGA Rally Revo
// button art (sr_ui/pack.b64 in the repo root) - unpacked into
// assets/sr_ui/ so the SEGA Rally Revo overlay can load the PNGs
// via VFS.
tasks.register("unpackSrUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "sr_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackSrUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackSrUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

tasks.register("unpackGtUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "gt_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackGtUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackGtUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the God of War: Ghost of
// Sparta button art (gow_ui/pack.b64 in the repo root) - unpacked
// into assets/gow_ui/ so the God of War overlay can load the PNGs
// via VFS.
tasks.register("unpackGowUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "gow_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackGowUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackGowUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the Support Kami page's
// official Sociabuzz logo (support_ui/pack.b64 in the repo root) -
// unpacked into assets/support_ui/ so the XMB row icon and the
// Support page banner can load the PNG via VFS (ManagedTexture).
tasks.register("unpackSupportUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "support_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackSupportUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackSupportUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the redrawn STOCK touch
// control art (orig_ui/pack.b64 in the repo root) - unpacked into
// assets/orig_ui/ so the stock touch controls (GamepadEmu) and the
// touch layout editor can load the PNGs via VFS. Games with custom
// per-game overlays (MCLA/Juiced 2/Juiced Eliminator) keep their own
// art; this set covers every other game, in both Dual Layout slots.
tasks.register("unpackOrigUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "orig_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackOrigUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackOrigUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the Dual Layout switch
// button art (dual_ui/pack.b64 in the repo root) - unpacked into
// assets/dual_ui/ so the "UI" layout-switch button in GamepadEmu can
// load the owner's PNG via VFS.
tasks.register("unpackDualUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "dual_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackDualUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackDualUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: same treatment for the regenerated UI font
// atlases (font_ui/pack.b64 in the repo root). The pack contains
// font_atlas.zim/.meta and asciifont_atlas.zim/.meta, regenerated with
// the in-repo atlastool from M PLUS 1p (SIL Open Font License 1.1,
// see font_ui/MPLUS1P_LICENSE.txt) instead of Roboto Condensed; the full
// atlas keeps its CJK/Hebrew/Thai coverage from open Noto fonts. The
// entries land in assets/ root, overwriting the stock atlas files in
// the checkout before the asset merge step, so the APK ships the new
// UI font. Regeneration inputs are documented in font_atlasscript.txt
// and asciifont_atlasscript.txt.
tasks.register("unpackFontUiAssets") {
	doLast {
		// Anchor on this module's own directory (android/), whose parent
		// is the repo root (same fix as unpackMclaUiAssets).
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "font_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackFontUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackFontUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}


// PPSSPP Classic fork: The Warriors Layout 2 combo icon art
// (warriors_ui/pack.b64) - unpacked into assets/warriors_ui.
tasks.register("unpackWarriorsUiAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "warriors_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackWarriorsUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackWarriorsUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: The Tekken6 Layout 2 combo icon art
// (tekken6_ui/pack.b64) - unpacked into assets/tekken6_ui.
tasks.register("unpackTekken6UiAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "tekken6_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackTekken6UiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackTekken6UiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: FF Type-0 + GoW Layout 2 icon art
// (layout2_ui/pack.b64) - unpacked into assets/ff_ui + assets/gow2_ui.
tasks.register("unpackLayout2UiAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "layout2_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackLayout2UiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackLayout2UiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

// PPSSPP Classic fork: cheat USA+Jepang cheat.db (7,1 MB teks) terlalu
// besar untuk pipa kontribusi, disimpan zip+base64 cheat_db/pack.b64,
// di-unpack menimpa assets/cheat.db sebelum asset merge.
tasks.register("unpackCheatDbAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "cheat_db/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackCheatDbAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackCheatDbAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}


// PPSSPP Classic fork: owner app icon (app_icon/pack.b64 in the repo
// root, binary pipe limit) - unpacked over the normal flavour's
// launcher/banner/playstore/shortcut PNGs in the checkout before
// resource merge, so every density and the adaptive icon wear it.
tasks.register("unpackAppIconAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "app_icon/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackAppIconAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(repoRoot, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackAppIconAssets: unpacked $count files into ${repoRoot.absolutePath}")
	}
}


// PPSSPP Classic fork: the Guitar Hero Layout 2 fret art
// (guitarhero_ui/pack.b64) - unpacked into assets/guitarhero_ui.
tasks.register("unpackGuitarHeroUiAssets") {
	doLast {
		val repoRoot = projectDir.parentFile
		val packFile = File(repoRoot, "guitarhero_ui/pack.b64")
		if (!packFile.exists()) {
			throw GradleException("unpackGuitarHeroUiAssets: pack not found at ${packFile.absolutePath}")
		}
		val zipBytes = Base64.getMimeDecoder().decode(packFile.readText())
		val destDir = File(repoRoot, "assets")
		var count = 0
		ZipInputStream(zipBytes.inputStream()).use { zip ->
			var entry = zip.nextEntry
			while (entry != null) {
				if (!entry.isDirectory) {
					val outFile = File(destDir, entry.name)
					outFile.parentFile.mkdirs()
					outFile.outputStream().use { out -> zip.copyTo(out) }
					count++
				}
				zip.closeEntry()
				entry = zip.nextEntry
			}
		}
		println("unpackGuitarHeroUiAssets: unpacked $count files into ${destDir.absolutePath}")
	}
}

tasks.named("preBuild") { dependsOn("unpackMclaUiAssets", "unpackJu2UiAssets", "unpackJeUiAssets", "unpackSrUiAssets", "unpackGtUiAssets", "unpackGowUiAssets", "unpackSupportUiAssets", "unpackDualUiAssets", "unpackOrigUiAssets", "unpackFontUiAssets", "unpackLayout2UiAssets", "unpackWarriorsUiAssets", "unpackTekken6UiAssets", "unpackGuitarHeroUiAssets", "unpackCheatDbAssets", "unpackAppIconAssets") }

// PPSSPP Classic fork: name the built APK file after the rebuild,
// so downloads are recognizable (the workflow packages *.apk by
// glob, so the rename is safe). The app name on the phone is not
// affected - this is only the file name.
androidComponents {
	onVariants { variant ->
		for (output in variant.outputs) {
			output.outputFileName.set("PPSSPP-Rebuild-by-CryOfAbyssTEAM.apk")
		}
	}
}
