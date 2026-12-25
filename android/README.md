# android/

Gradle project of the Android/ChromeOS shell (chapter 13 §13.4; WI-0.050): `app/` with the Kotlin `MainActivity`,
which embeds the Qt Quick UI through `QtQuickView`, the `HdrSurfaceView` sibling (stub until WI-0.052) and the JNI
glue `app/src/main/cpp/ovt_jni.cpp`. Licence: GPL-3.0-or-later (the Gradle wrapper files are Apache-2.0).

Set up a build host once, then build:

```sh
tools/bootstrap.sh --no-qt && tools/bootstrap_android.sh   # SDK packages, Qt for Android kits, local.properties
cd android
./gradlew :app:assembleFossDebug     # app/build/outputs/apk/foss/debug/: one APK per ABI (arm64-v8a, x86_64)
./gradlew :app:bundlePlayRelease     # app/build/outputs/bundle/playRelease/: the AAB (unsigned until WI-0.056)
```

The native code is built by the Qt Gradle plugin, which configures the repository root with the Qt kit's
`qt-cmake` for every ABI and packages the result as an AAR (see the header of `app/build.gradle.kts`).

## Third-party notices (#1628)

The APK carries its notices under `assets/licenses/`:

- `THIRD_PARTY_NOTICES.md` for the native libraries (the CMake target `ovt_notices`, which the native build runs);
- `THIRD_PARTY_NOTICES_JVM.md` for the Java and Kotlin libraries of that variant's runtime classpath, debug-only ones
  included (the Gradle task `ovt<Variant>JvmNotices`: the jk1 report through `tools/license_gate.py --gradle`, the
  licence texts from `LICENSES/`, and every NOTICE file the libraries' jars and AARs ship);
- `libaom/` for the AV1 plugin.

The build fails when a licence text is missing. `ovtCheck<Variant>NativeLibs` (run by `assemble<Variant>`) lists every
`.so` in the APKs and fails on one that is neither OVT's own nor covered by a row of `THIRD_PARTY_NOTICES.md` (the NDK's
`libc++_shared.so` included, #1645). `ThirdPartyNoticesTest` checks the files on the emulator.

## Plugins and the codec pack (WI-0.053)

The base APK bundles one analysis plugin, the AV1 one (`libovt_plugin_aom.so`, libaom with inspection; #1624), in
both ABIs; it lands in the app's `nativeLibraryDir`. `AnalysisPluginTest` (emulator, run by the
android-emulator-smoke job) checks that it loads and that an AV1 clip gives block data. The FFmpeg and libde265
analysis plugins (H.264, H.265) are codec-pack only.

`PluginStore.kt` collects the plugin directories in the order of chapter 13 §13.4.6 (the app's `nativeLibraryDir`, the
codec pack's directory when its signing certificate matches the app's, else `ANA-PLG-0003` in logcat tag `OVT`, then
the W^X copies of user plugins when "Allow user plugins" is on) and `MainActivity` hands them to
`ovt_plugins_add_search_path`. The `:codecpack` module exists only with `-Povt.codecPack=true` (or
`OVT_ANDROID_CODEC_PACK=ON`); the test-only `libovt_plugin_stub.so` needs `-Povt.codecPackStub=true` as well and the
build refuses to put it in a release.

```sh
./gradlew :app:testFossDebugUnitTest                                                         # host tests, no device
./gradlew :app:connectedFossDebugAndroidTest -Povt.codecPack=true -Povt.codecPackStub=true   # emulator
```

### The H.264/H.265 codec pack for your own devices (#1624, not for distribution)

H.264 and H.265 are patent-pool codecs, so this pack is built only for the owner's own devices: never for a store,
a GitHub or F-Droid release, or a CI artefact. The build refuses release and bundle tasks while it is on. Build the
app and the pack in **one run on one machine**, so both carry that machine's debug key (the app loads the pack's
plugins only when the signatures match, else `ANA-PLG-0003`):

```sh
./gradlew -Povt.codecPackFoss=true :app:assembleFossDebug :codecpackfoss:assembleDebug
```

The APKs are `app/build/outputs/apk/foss/debug/app-foss-<abi>-debug.apk` and
`codecpackfoss/build/outputs/apk/debug/codecpackfoss-debug.apk` (both ABIs). Copy the two files to the device by any
private route (a USB stick, your own Drive, a local share; never a public link), open the app's APK in Files first and
then the pack's, and allow installs from Files when Android asks. A device with an app from another machine's build
needs that app uninstalled first (the keys differ). `adb install` of the same two files works as well, for logged
tests. The pack shows up as "OVT codec pack (H.264/H.265, not for distribution)" in the app list and has no icon.
