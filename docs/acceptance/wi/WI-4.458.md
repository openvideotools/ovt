# WI-4.458 acceptance record

Spec: 1.0-rc132. WI-4.458 is the native side of the Android `DisplayCaps` (chapter 10 §10.4.5).

- libovt-render's `display_probe()` answers from the report that Kotlin's `DisplayCaps` pushes through JNI
  (`OvtNative.setDisplayCaps`, forwarded by `ovt_jni.cpp` to `set_android_display()`).
- `watch_display()` re-probes the app's `DisplayCaps` (View ▸ HDR output) when that report changes the caps.

**WI-4.458 is not Done until the device rows below are filled in.**

## How to run (any device)

With the debug APK and its test APK built from the pull request head (`./gradlew :app:assembleFossDebug
:app:assembleFossDebugAndroidTest`) and adb connected:

```sh
printf 'org.openvideotools.studio.DisplayCapsProbeTest\n' > /tmp/caps-classes.txt
tools/android/instrumented.sh --apk <app.apk> --test-apk <androidTest.apk> --out <record dir> --classes /tmp/caps-classes.txt
adb logcat -d -s OVT_CAPS_AT:I OVT_HDR:I | grep -E 'OVT_CAPS_AT|display caps:'
```

`DisplayCapsProbeTest` logs one line per test: `OVT_CAPS_AT: AT<n> PASS|SKIPPED …`. A test that the display can't run
(AT1 on HDR, AT2 on SDR) is SKIPPED, never PASS.

Every change of the probed caps also logs one line:

```text
OVT_HDR display caps: hdr_capable=… supports_pq=… max_nits=… source="…" reason="…" detail="…"
```

The app check reads the shell's `hdrCapable` property, which WI-A.454a adds. Until then the PASS lines say `app=n/a`,
and the toggle is checked by eye: View ▸ HDR output is enabled, or greyed out.

## AT1: SDR panel → `hdr_capable == false`, no PQ/HLG, `reason == "display has no HDR mode"`, `source == "Display.Mode.supportedHdrTypes"`

- Test: `DisplayCapsProbeTest.at1SdrPanelIsNotHdrCapable`.
- Host test: `WI-4.458 AT1: an SDR panel (no HDR types) is not HDR capable`
  (render/tests/test_display_caps_android.cpp).
- The Pixel Tablet (D12) is not in the device pool. The SDR CI emulator (API 34+) stands in: CI runs the test on every
  PR (tools/android/instrumented_classes.txt).

Device record (emulator): _owed_ (image, API level, date, the `OVT_CAPS_AT: AT1` line, the `display caps:` line, HDR
output greyed out).

## AT2: `android-hdr` (§14.9.2) → `supports_pq == true`, `max_nits > 203`

- Test: `DisplayCapsProbeTest.at2HdrPanelSupportsPqAbove203Nits`.
- Host test: `WI-4.458 AT2: an HDR10/HLG panel supports PQ with its peak luminance`.
- Devices: the Pixel Fold (HDR10/HLG panel) and the Lenovo Googlebook 15 (`chromebook-hdr`, standing in for
  `android-hdr`).

Device record (Fold): _owed_ (build, date, the `OVT_CAPS_AT: AT2` line, the `display caps:` line, HDR output enabled).

Device record (Lenovo): _owed_. The same test and lines show whether ChromeOS/ARC passes HDR types and luminance
through.

## Re-probe hook (step 2): forced types → probe → app

- Test: `DisplayCapsProbeTest.forcedHdrTypesReachTheProbeAndTheApp`. It runs on every device. On the SDR emulator it is
  the probe-then-push order: SDR first, then a forced HDR10 report, then the app's toggle is enabled.
- Host tests: the `[android]` cases in render/tests/test_display_caps_android.cpp. They include `WI-4.458 T3: destroying
  a watcher waits for its callback in flight on another thread` (`[threads]`, for the TSan lane).
