// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Application module of OVT Studio for Android and ChromeOS (chapter 13 §13.4.2; WI-0.050).
//
// Native code: the Qt Gradle plugin (QtBuild below, §13.4.3) configures the whole repository with the Qt kit's
// qt-cmake as a multi-ABI build (one CMake configure per ABI, QT_ANDROID_BUILD_ALL_ABIS), builds the `aar` target
// and adds the resulting AAR (Qt's Java classes, the native libraries of every ABI, QML modules and assets) to this
// module. AGP's own externalNativeBuild is therefore not used: it would compile the same CMake project a second
// time without androiddeployqt (SPEC-ASSUMPTION(#355): §13.4.2 lists both).
//
// Outputs: `assembleFossDebug` writes one APK per ABI (splits below); `bundlePlayRelease` writes the AAB, unsigned
// until WI-0.056 adds the release signing configuration.

import com.android.build.api.variant.FilterConfiguration
import com.github.jk1.license.render.JsonReportRenderer
import com.github.jk1.license.render.ReportRenderer
import org.gradle.api.artifacts.component.ModuleComponentIdentifier
import org.gradle.process.ExecOperations
import org.jetbrains.kotlin.gradle.dsl.JvmTarget
import java.util.Properties
import javax.inject.Inject

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.qt)
    alias(libs.plugins.license.report)
}

// ---- Inputs ------------------------------------------------------------------------------------------------------

// The repository root: android/ is one level below it.
val ovtRoot: File = rootDir.parentFile

val localProperties =
    Properties().apply {
        val file = rootDir.resolve("local.properties")
        if (file.isFile) file.inputStream().use { load(it) }
    }

// A setting from -P/gradle.properties, then the environment variable, then android/local.properties.
fun setting(
    name: String,
    environmentVariable: String? = null,
): String? {
    val value =
        providers.gradleProperty(name).orNull
            ?: environmentVariable?.let { System.getenv(it) }
            ?: localProperties.getProperty(name)
    return value?.trim()?.takeIf { it.isNotEmpty() }
}

val ovtProductName = setting("ovt.productName") ?: "OVT Studio"
val ovtApplicationId = setting("ovt.applicationId") ?: "org.openvideotools.studio"
val ovtAbis = (setting("ovt.abis") ?: "arm64-v8a;x86_64").split(';').map { it.trim() }.filter { it.isNotEmpty() }
val ovtNativeBuildType = setting("ovt.nativeBuildType") ?: "RelWithDebInfo"

// versionName and versionCode from /VERSION (chapter 13 §13.8 item 1): MAJOR*1_000_000 + MINOR*10_000 + PATCH*100
// + abiIndex, with arm64-v8a = 1, x86_64 = 2 and 0 for the AAB.
val ovtVersion = ovtRoot.resolve("VERSION").readText().trim()
val ovtVersionParts =
    Regex("""^(\d+)\.(\d+)\.(\d+)""")
        .find(ovtVersion)
        ?.groupValues
        ?.drop(1)
        ?.map(String::toInt)
        ?: throw GradleException("VERSION: expected MAJOR.MINOR.PATCH, found '$ovtVersion'")
val ovtVersionCodeBase = ovtVersionParts[0] * 1_000_000 + ovtVersionParts[1] * 10_000 + ovtVersionParts[2] * 100
val ovtAbiIndex = mapOf("arm64-v8a" to 1, "x86_64" to 2)

// Machine paths: written to local.properties by tools/bootstrap_android.sh (sdk.dir, qt.dir).
val sdkDir = setting("sdk.dir", "ANDROID_SDK_ROOT") ?: System.getenv("ANDROID_HOME")?.takeIf { it.isNotEmpty() }
val ndkDir = sdkDir?.let { "$it/ndk/${libs.versions.ndk.get()}" }
// QT_ROOT_DIR as tools/install_qt.py prints it (<dest>/6.8.3): android_arm64_v8a, android_x86_64 and the host kit.
val qtDir = setting("qt.dir", "QT_ROOT_DIR")
val qtHostKit =
    when {
        System.getProperty("os.name").startsWith("Mac") -> "macos"
        System.getProperty("os.arch") in setOf("aarch64", "arm64") -> "gcc_arm64"
        else -> "gcc_64"
    }

// aqtinstall names the kits android_arm64_v8a and android_x86_64.
fun qtKitDir(abi: String): String = "$qtDir/android_${abi.replace('-', '_')}"

// ---- Android -----------------------------------------------------------------------------------------------------

android {
    namespace = "org.openvideotools.studio"
    compileSdk =
        libs.versions.compileSdk
            .get()
            .toInt()
    buildToolsVersion = libs.versions.buildTools.get()
    ndkVersion = libs.versions.ndk.get()

    defaultConfig {
        applicationId = ovtApplicationId
        minSdk =
            libs.versions.minSdk
                .get()
                .toInt()
        targetSdk =
            libs.versions.compileSdk
                .get()
                .toInt() // 36 (D5); the yearly target-level rule of §13.4.2
        versionCode = ovtVersionCodeBase // AAB: abiIndex 0; the per-ABI APKs get theirs in androidComponents below
        versionName = ovtVersion
        resValue("string", "app_name", ovtProductName)
        // Instrumentation tests (src/androidTest, WI-A.450 on): ./gradlew :app:connectedFossDebugAndroidTest.
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        // No ndk.abiFilters: AGP rejects them next to splits.abi, and the Qt build produces only ovt.abis anyway.
    }

    // One APK per ABI for GitHub releases and the F-Droid repository; the Play AAB ignores splits (§13.4.2).
    splits {
        abi {
            isEnable = true
            reset()
            include(*ovtAbis.toTypedArray())
            isUniversalApk = false
        }
    }

    // `play` (Play Store AAB; Play Feature Delivery for the codec pack arrives with WI-0.053) and `foss` (F-Droid and
    // GitHub APKs, no Google libraries). Neither adds a dependency yet.
    flavorDimensions += "distribution"
    productFlavors {
        create("foss") { dimension = "distribution" }
        create("play") { dimension = "distribution" }
    }

    // WI-0.053: the on-demand codec pack (Play Feature Delivery); present only when settings.gradle.kts included it.
    if (rootProject.findProject(":codecpack") != null) {
        dynamicFeatures += setOf(":codecpack")
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            isShrinkResources = false
            // WI-0.056 adds signing.gradle.kts with the release key from CI secrets; until then release is unsigned.
            signingConfig = signingConfigs.findByName("release")
        }
        debug {
            applicationIdSuffix = ".debug"
        }
    }

    packaging {
        jniLibs {
            // Compressed .so files that the installer extracts to ApplicationInfo.nativeLibraryDir
            // (extractNativeLibs=true). Qt 6.8's QtLoader looks for its libraries only in that directory and stops
            // with "The native libraries directory is null or empty" when they stay inside the APK; loading straight
            // from the APK needs Qt >= 6.9 (QtLoader.isUncompressedNativeLibs). SPEC-ASSUMPTION(#547): §13.4.2 says
            // useLegacyPackaging = false.
            useLegacyPackaging = true
            keepDebugSymbols += "**/libovt_plugin_*.so"
        }
    }

    // #1624: notices the native build writes for the app's assets (licenses/libaom/: libaom's LICENSE, PATENTS and the
    // x86inc ISC text; android/app/src/main/cpp/CMakeLists.txt). QtBuildTask, which every variant's preBuild waits
    // for, produces them, in the build tree of the first ABI (the top of qt_generated/<repository dir name>).
    sourceSets {
        getByName("main") {
            assets.srcDir(layout.buildDirectory.dir("qt_generated/${ovtRoot.name}/android_assets"))
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin {
    compilerOptions { jvmTarget.set(JvmTarget.JVM_17) }
}

// #1624: the AV1 clip that AnalysisPluginTest analyses on the emulator (64x48, 8 frames, 1.5 KB, made by
// core/tests/data/container_stream/make_container_fixtures.sh) goes into the test APK's assets, never the app's.
abstract class OvtAndroidTestAssets : DefaultTask() {
    @get:InputFiles
    @get:PathSensitive(PathSensitivity.NAME_ONLY)
    abstract val clips: ConfigurableFileCollection

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @TaskAction
    fun copy() {
        val out = outputDir.get().asFile
        out.deleteRecursively()
        out.mkdirs()
        clips.files.forEach { it.copyTo(out.resolve(it.name)) }
    }
}

val ovtAndroidTestAssets by tasks.registering(OvtAndroidTestAssets::class) {
    clips.from(ovtRoot.resolve("core/tests/data/container_stream/av1.mp4"))
    outputDir.set(layout.buildDirectory.dir("generated/ovt/androidTestAssets"))
}

androidComponents {
    onVariants { variant ->
        variant.outputs.forEach { output ->
            val abi = output.filters.find { it.filterType == FilterConfiguration.FilterType.ABI }?.identifier
            if (abi != null) {
                val index = ovtAbiIndex[abi] ?: throw GradleException("no versionCode abiIndex for ABI $abi")
                output.versionCode.set(ovtVersionCodeBase + index)
            }
        }
        variant.androidTest
            ?.sources
            ?.assets
            ?.addGeneratedSourceDirectory(ovtAndroidTestAssets) { it.outputDir }
    }
}

// ---- Qt (§13.4.3) ------------------------------------------------------------------------------------------------

// The plugin runs `<kit>/bin/qt-cmake -S <repository> -B app/build/qt_generated/<repository dir name>` and then
// `ninja aar`. Without qtKitDir it picks the first android_* kit under qtPath as the primary ABI and builds the
// others through QT_ANDROID_BUILD_ALL_ABIS; QT_PATH_ANDROID_ABI_<abi> below names every kit explicitly.
// The SDK and NDK arguments come first: the plugin searches extraCMakeArguments for them by substring.
val qtCMakeArguments =
    listOf(
        "-DANDROID_SDK_ROOT=$sdkDir",
        "-DANDROID_NDK_ROOT=$ndkDir",
        "-DANDROID_PLATFORM=android-${libs.versions.minSdk.get()}",
        "-DANDROID_STL=c++_shared",
        "-DCMAKE_BUILD_TYPE=$ovtNativeBuildType",
        "-DQT_HOST_PATH=$qtDir/$qtHostKit",
        "-DQT_ANDROID_ABIS=${ovtAbis.joinToString(";")}",
        // The QML root is loaded by URL in MainActivity, so no generated QtQuickViewContent classes are needed.
        "-DQT_ANDROID_GENERATE_JAVA_QTQUICKVIEW_CONTENTS=OFF",
        // Toolchain chain of every ABI build: Qt's qt.toolchain.cmake -> cmake/toolchains/android-vcpkg.cmake (the
        // -ovt triplet from ANDROID_ABI) -> vcpkg -> the pinned NDK's android.toolchain.cmake.
        "-DQT_CHAINLOAD_TOOLCHAIN_FILE=$ovtRoot/cmake/toolchains/android-vcpkg.cmake",
        "-DVCPKG_CHAINLOAD_TOOLCHAIN_FILE=$ndkDir/build/cmake/android.toolchain.cmake",
        // §13.4.2: GUI shell on, CLI off. The renderer is in the APK since WI-A.403 (the Picture panel's EMBEDDED
        // mode). #1624 bundles the AV1 analysis plugin (libovt_plugin_aom.so in nativeLibraryDir, §13.4.6 item
        // 1a; packaged by android/app/src/main/cpp/CMakeLists.txt). The FFmpeg and libde265 analysis plugins stay out
        // of the base APK: they belong to the codec pack (§13.4.6 item 3), never to this module.
        "-DOVT_BUILD_GUI=ON",
        "-DOVT_BUILD_CLI=OFF",
        "-DOVT_BUILD_TESTS=OFF",
        "-DOVT_BUILD_PYTHON=OFF",
        "-DOVT_BUILD_RENDER=ON",
        "-DOVT_BUILD_PLUGIN_AOM=ON",
        "-DOVT_BUILD_PLUGIN_DE265=OFF",
        "-DOVT_BUILD_PLUGIN_FFMPEG=OFF",
        "-DOVT_BUILD_PLUGIN_HM=OFF",
        "-DOVT_BUILD_METRIC_XPSNR=OFF",
        "-DOVT_PRODUCT_NAME=$ovtProductName",
        // #1628: the heading of the APK's THIRD_PARTY_NOTICES.md (ovt_notices, which the Android build runs).
        "-DOVT_NOTICES_ARTIFACT=android",
    ) +
        ovtAbis.map { "-DQT_PATH_ANDROID_ABI_$it=${qtKitDir(it)}" }

// The secondary-ABI builds start from Qt's own arguments; these are the user settings they must see as well.
val qtForwardedVariables =
    listOf(
        "ANDROID_PLATFORM",
        "ANDROID_STL",
        "QT_CHAINLOAD_TOOLCHAIN_FILE",
        "VCPKG_CHAINLOAD_TOOLCHAIN_FILE",
        "OVT_BUILD_GUI",
        "OVT_BUILD_CLI",
        "OVT_BUILD_TESTS",
        "OVT_BUILD_PYTHON",
        "OVT_BUILD_RENDER",
        "OVT_BUILD_PLUGIN_AOM",
        "OVT_BUILD_PLUGIN_DE265",
        "OVT_BUILD_PLUGIN_FFMPEG",
        "OVT_BUILD_PLUGIN_HM",
        "OVT_BUILD_METRIC_XPSNR",
        "OVT_PRODUCT_NAME",
        "OVT_NOTICES_ARTIFACT",
    )

QtBuild {
    qtPath = file(qtDir ?: "qt-dir-not-set")
    projectPath = ovtRoot
    // The SDK's CMake package ships ninja next to cmake; otherwise the plugin searches PATH.
    sdkDir?.let { "$it/cmake/${libs.versions.cmake.get()}/bin" }?.takeIf { file("$it/ninja").exists() }?.let {
        ninjaPath = it
    }
    // Groovy compiles the String[] property's setter as varargs (setExtraCMakeArguments(String...)), which Kotlin does
    // not treat as a property setter: call it with the spread operator.
    setExtraCMakeArguments(
        *(qtCMakeArguments + "-DQT_ANDROID_MULTI_ABI_FORWARD_VARS=${qtForwardedVariables.joinToString(";")}")
            .toTypedArray(),
    )
}

// Fails early, with the fix, when the machine is not set up (otherwise the plugin stops with a bare null path).
val ovtCheckAndroidSetup by tasks.registering {
    group = "ovt"
    description = "Checks that the Android SDK, the pinned NDK and the Qt for Android kits are installed."
    val requiredDirs =
        buildMap {
            put("Android SDK (sdk.dir / ANDROID_SDK_ROOT)", sdkDir)
            put("NDK ${libs.versions.ndk.get()}", ndkDir)
            put("Qt host kit ($qtHostKit)", qtDir?.let { "$it/$qtHostKit" })
            ovtAbis.forEach { abi -> put("Qt for Android kit $abi", qtDir?.let { qtKitDir(abi) }) }
        }
    doLast {
        val missing = requiredDirs.filter { (_, path) -> path == null || !File(path).isDirectory }
        if (missing.isNotEmpty()) {
            throw GradleException(
                missing.entries.joinToString(
                    separator = "\n",
                    prefix = "Android build host not set up; run tools/bootstrap_android.sh (chapter 13 §13.9.1):\n",
                ) { (what, path) -> "  missing $what: ${path ?: "not configured"}" },
            )
        }
    }
}

// The plugin hooks only the task names of a single-variant project (assembleDebug, compileDebugKotlin, ...); with
// the foss/play flavours none of those exist, so every variant's preBuild waits for the Qt build instead.
tasks.named("QtBuildTask") { dependsOn(ovtCheckAndroidSetup) }
tasks.named("preBuild") { dependsOn("QtBuildTask") }
// QtBuildTask declares projectPath (the repository root) as an @InputDirectory, and that tree holds this project's
// build/ directory, so every task writing under build/ counts as a producer of its input. Gradle accepts that as long
// as the two are ordered (MissingTaskDependencyDetector: any order in either direction), so the native build goes
// first. Tasks that do not hang off preBuild, such as buildKotlinToolingMetadata, otherwise fail validation.
val ovtNativeBuildDeps = setOf("QtBuildTask", ovtCheckAndroidSetup.name)
tasks.matching { it.name !in ovtNativeBuildDeps }.configureEach { mustRunAfter("QtBuildTask") }

// ---- Dependencies ------------------------------------------------------------------------------------------------

dependencies {
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.androidx.activity.ktx)
    testImplementation(libs.junit)
    androidTestImplementation(libs.androidx.test.core)
    androidTestImplementation(libs.androidx.test.runner)
    androidTestImplementation(libs.androidx.test.ext.junit)
    // The AAR of the Qt build. Qt writes it next to the ovt_studio target, in app/android-build-ovt_studio/ of the
    // build tree, not at the top where the plugin's own dependency looks (SPEC-ASSUMPTION(#355)). A
    // fileTree is resolved when the classpath is, after preBuild -> QtBuildTask has produced the file.
    implementation(
        fileTree(layout.buildDirectory.dir("qt_generated/${ovtRoot.name}/app/android-build-ovt_studio")) {
            include("ovt_studio.aar")
        },
    )
}

// Input of the licence gate (chapter 15 §15.4.2: --gradle android/app/build/reports/dependency-license/index.json).
licenseReport {
    configurations = arrayOf("fossReleaseRuntimeClasspath", "playReleaseRuntimeClasspath")
    renderers = arrayOf<ReportRenderer>(JsonReportRenderer("index.json"))
}

// #1628: the notices of the Java and Kotlin libraries in the APK, assets/licenses/THIRD_PARTY_NOTICES_JVM.md (the
// native ones are THIRD_PARTY_NOTICES.md, from the CMake target ovt_notices). The jk1 report above goes through the
// licence gate (tools/license_policy.toml maps its licence names to SPDX ids and fails on one it does not allow), and
// gen_notices.py --gradle writes each library with the full text of its licence from LICENSES/, failing with
// E-NOTICE-MISSING when a text is missing. Apache-2.0 §4(d) also asks for a library's own NOTICE file: the task opens
// every jar and AAR of the same release runtime classpaths (an AAR's classes.jar and libs/*.jar too), copies each
// NOTICE file it finds into the notices verbatim, and fails when one of them is not in the written file. The APK's own
// META-INF/NOTICE* may be dropped by AGP's packaging, so the notices file is where they live.
// Python >= 3.11 (tomllib): ovt.python, else python3 on PATH.
val ovtPython = setting("ovt.python", "OVT_PYTHON") ?: "python3"
val ovtNoticeClasspaths = listOf("fossReleaseRuntimeClasspath", "playReleaseRuntimeClasspath")

abstract class OvtJvmNotices : DefaultTask() {
    @get:InputFile
    @get:PathSensitive(PathSensitivity.NONE)
    abstract val licenseReport: RegularFileProperty

    @get:InputFiles
    @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val toolInputs: ConfigurableFileCollection

    /** "group:module" of each library artefact, in the order of [libraryFiles]. */
    @get:Input
    abstract val libraryIds: ListProperty<String>

    @get:InputFiles
    @get:PathSensitive(PathSensitivity.NAME_ONLY)
    abstract val libraryFiles: ListProperty<RegularFile>

    @get:Input
    abstract val python: Property<String>

    @get:Input
    abstract val version: Property<String>

    @get:Internal
    abstract val repositoryRoot: DirectoryProperty

    @get:Internal
    abstract val reportDir: DirectoryProperty

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @get:Inject
    abstract val exec: ExecOperations

    private val noticeName = Regex("(?i)^(META-INF/)?NOTICE(\\.(txt|md))?$")

    /** NOTICE files of one zip (jar or AAR) as (path, text); an AAR's nested jars are read as well. */
    private fun notices(
        name: String,
        bytes: () -> java.io.InputStream,
        nested: Boolean,
    ): List<Pair<String, String>> {
        val found = mutableListOf<Pair<String, String>>()
        java.util.zip.ZipInputStream(bytes()).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                if (entry.isDirectory) continue
                val path = entry.name
                if (noticeName.matches(path)) {
                    found += (if (name.isEmpty()) path else "$name!/$path") to zip.readBytes().toString(Charsets.UTF_8)
                } else if (nested && path.endsWith(".jar") && (path == "classes.jar" || path.startsWith("libs/"))) {
                    val inner = zip.readBytes()
                    found += notices(path, { inner.inputStream() }, false)
                }
            }
        }
        return found
    }

    private fun json(text: String): String {
        val out = StringBuilder("\"")
        for (c in text) {
            when {
                c == '"' -> out.append("\\\"")
                c == '\\' -> out.append("\\\\")
                c < ' ' -> out.append("\\u%04x".format(c.code))
                else -> out.append(c)
            }
        }
        return out.append('"').toString()
    }

    @TaskAction
    fun generate() {
        val root = repositoryRoot.get().asFile
        val out = outputDir.get().asFile.resolve("licenses")
        out.deleteRecursively()
        out.mkdirs()
        val reports = reportDir.get().asFile
        reports.mkdirs()

        val byLibrary = sortedMapOf<String, MutableSet<Pair<String, String>>>()
        libraryIds.get().zip(libraryFiles.get()).forEach { (id, file) ->
            val f = file.asFile
            if (f.name.endsWith(".jar") || f.name.endsWith(".aar")) {
                val found = notices("", { f.inputStream() }, f.name.endsWith(".aar"))
                if (found.isNotEmpty()) byLibrary.getOrPut(id) { sortedSetOf(compareBy({ it.first }, { it.second })) } += found
            }
        }
        val noticesJson = reports.resolve("jar_notices.json")
        noticesJson.writeText(
            byLibrary.entries.joinToString(",\n", "{\n", "\n}\n") { (id, list) ->
                json(id) + ": [" + list.joinToString(", ") { "{\"path\": ${json(it.first)}, \"text\": ${json(it.second)}}" } + "]"
            },
        )
        val count = byLibrary.values.sumOf { it.size }
        logger.lifecycle(
            "ovtJvmNotices: $count NOTICE file(s) in ${libraryIds.get().size} library artefacts" +
                byLibrary.entries.joinToString("") { (id, list) -> "\n  $id: " + list.joinToString(", ") { it.first } },
        )

        val gateReport = reports.resolve("gradle_license_gate_report.json")
        exec.exec {
            commandLine(
                python.get(),
                "-I",
                root.resolve("tools/license_gate.py").path,
                "--policy",
                root.resolve("tools/license_policy.toml").path,
                "--gradle",
                licenseReport.get().asFile.path,
                "--require-all",
                "--report",
                gateReport.path,
            )
        }
        val notices = out.resolve("THIRD_PARTY_NOTICES_JVM.md")
        exec.exec {
            commandLine(
                python.get(),
                "-I",
                root.resolve("tools/gen_notices.py").path,
                "--gradle",
                "--report",
                gateReport.path,
                "--versions",
                root.resolve("third_party/VERSIONS.md").path,
                "--spdx-texts",
                root.resolve("LICENSES").path,
                "--jar-notices",
                noticesJson.path,
                "--artifact",
                "android",
                "--version",
                version.get(),
                "--out",
                notices.path,
            )
        }
        // Every NOTICE file found must be in the written notices (line ends and surrounding blank lines aside).
        val written = notices.readText()
        val absent =
            byLibrary.flatMap { (id, list) ->
                list.filter { (_, text) -> text.replace("\r\n", "\n").replace('\r', '\n').trim() !in written }.map { "$id ${it.first}" }
            }
        if (absent.isNotEmpty()) {
            throw GradleException("#1628: NOTICE files missing from ${notices.name}: ${absent.joinToString()}")
        }
    }
}

val ovtJvmNotices by tasks.registering(OvtJvmNotices::class) {
    dependsOn("generateLicenseReport")
    licenseReport.set(layout.buildDirectory.file("reports/dependency-license/index.json"))
    toolInputs.from(
        ovtRoot.resolve("tools/license_gate.py"),
        ovtRoot.resolve("tools/gen_notices.py"),
        ovtRoot.resolve("tools/versions_to_cmake.py"),
        ovtRoot.resolve("tools/license_policy.toml"),
        ovtRoot.resolve("third_party/VERSIONS.md"),
        ovtRoot.resolve("LICENSES"),
    )
    // The libraries of both release classpaths (our own modules aside), as the jk1 report lists them.
    val libraries =
        ovtNoticeClasspaths
            .map { name -> configurations.named(name).flatMap { it.incoming.artifacts.resolvedArtifacts } }
            .reduce { a, b -> a.zip(b) { x, y -> x + y } }
            .map { all ->
                all
                    .mapNotNull { a ->
                        (a.id.componentIdentifier as? ModuleComponentIdentifier)?.let { "${it.group}:${it.module}" to a.file }
                    }.distinctBy { it.second }
            }
    libraryIds.set(libraries.map { list -> list.map { it.first } })
    libraryFiles.set(libraries.map { list -> list.map { layout.projectDirectory.file(it.second.path) } })
    python.set(ovtPython)
    version.set(ovtVersion)
    repositoryRoot.set(ovtRoot)
    reportDir.set(layout.buildDirectory.dir("reports/ovt"))
    outputDir.set(layout.buildDirectory.dir("generated/ovt/jvmNotices"))
}

androidComponents {
    onVariants { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(ovtJvmNotices) { it.outputDir }
    }
}
