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
adb logcat -d -s OVT_CAPS_AT:I OVT_CAPS:I | grep -E 'OVT_CAPS_AT|display caps:'
```

`DisplayCapsProbeTest` logs one line per test: `OVT_CAPS_AT: AT<n> PASS|SKIPPED …`. A test that the display can't run
(AT1 on HDR, AT2 on SDR) is SKIPPED, never PASS.

Every change of the probed caps also logs one line. It used the `OVT_HDR` tag up to `de94c70`, which the device
records below show, and uses `OVT_CAPS` since, so that HdrSurfaceTest's RND-0050 counts never see it:

```text
OVT_CAPS display caps: hdr_capable=… supports_pq=… max_nits=… source="…" reason="…" detail="…"
```

The app check reads the shell's `hdrCapable` property, which WI-A.454a adds. Until then the PASS lines say `app=n/a`,
and the toggle is checked by eye: View ▸ HDR output is enabled, or greyed out.

## AT1: SDR panel → `hdr_capable == false`, no PQ/HLG, `reason == "display has no HDR mode"`, `source == "Display.Mode.supportedHdrTypes"`

- Test: `DisplayCapsProbeTest.at1SdrPanelIsNotHdrCapable`.
- Host test: `WI-4.458 AT1: an SDR panel (no HDR types) is not HDR capable`
  (render/tests/test_display_caps_android.cpp).
- The Pixel Tablet (D12) is not in the device pool. The SDR CI emulator (API 34+) stands in: CI runs the test on every
  PR (tools/android/instrumented_classes.txt).

Device record (emulator), 2026-12-27, Mac Mini, AVD ovt-api36-arm64 (`-gpu host`), API 36,
`google/sdk_gphone64_arm64/emu64a:16/BE2A.250530.026.F3/13894323:userdebug/dev-keys`, PR #1772 head `1bd6157`:

```text
OVT_HDR : display caps: hdr_capable=0 hdr_active=0 supports_pq=0 supports_hlg=0 max_nits=500.0 min_nits=0.0000 max_fall_nits=500.0 headroom=1.000 potential_headroom=1.000 source="Display.Mode.supportedHdrTypes" reason="display has no HDR mode" detail="Android 16 API 36; no HDR types"
OVT_CAPS_AT: AT1 PASS hdr_capable=0 pq=0 hlg=0 reason='display has no HDR mode' source=Display.Mode.supportedHdrTypes app=n/a
OVT_CAPS_AT: AT2 SKIPPED the display reports no HDR10 or HDR10+ (types [])
```

**AT1 PASS.** By eye, View ▸ HDR output is greyed out.

On that head the forced-types test failed. After release, the reason was the NATIVE path's "10-bit EGL window surface
unavailable on this GPU; SDR output", left over from the forced HDR attempt, instead of "display has no HDR mode". The
disabled state now overrides only the caps of a display that is HDR itself (`apply_hdr_disabled_to_android_caps`, host
test `WI-4.458: HDR output disabled by the NATIVE path overrides only an HDR display's caps`).

Rerun on the fixed head, 2026-12-27, Mac Mini, same AVD (`-gpu host`, API 36), #1772 head `35c37d3`
(`tools/android/instrumented.sh … --classes DisplayCapsProbeTest`, rc=0, 3 tests passed):

```text
OVT_CAPS: display caps: hdr_capable=0 hdr_active=0 supports_pq=0 supports_hlg=0 max_nits=500.0 min_nits=0.0000 max_fall_nits=500.0 headroom=1.000 potential_headroom=1.000 source="Display.Mode.supportedHdrTypes" reason="display has no HDR mode"
OVT_CAPS_AT: AT1 PASS hdr_capable=0 pq=0 hlg=0 reason='display has no HDR mode' source=Display.Mode.supportedHdrTypes app=n/a
OVT_CAPS_AT: AT2 SKIPPED the display reports no HDR10 or HDR10+ (types [])
OVT_CAPS: display caps: hdr_capable=1 hdr_active=0 supports_pq=1 supports_hlg=0 max_nits=500.0 potential_headroom=2.463 source="Display.Mode.supportedHdrTypes" reason=""
OVT_CAPS: display caps: hdr_capable=0 hdr_active=0 supports_pq=0 supports_hlg=0 max_nits=500.0 potential_headroom=1.000 source="Display.Mode.supportedHdrTypes" reason="display has no HDR mode"
OVT_CAPS_AT: FORCED PASS real hdr_capable=false forced hdr_capable=1 app=n/a
```

**AT1 PASS, FORCED PASS** (the forced report has an empty reason; the real caps and their reason are back 0.27 s
later). By eye, View ▸ HDR output is greyed out. CI's emulator job also runs the test.

## AT2: `android-hdr` (§14.9.2) → `supports_pq == true`, `max_nits > 203`

- Test: `DisplayCapsProbeTest.at2HdrPanelSupportsPqAbove203Nits`.
- Host test: `WI-4.458 AT2: an HDR10/HLG panel supports PQ with its peak luminance`.
- Devices: the Pixel Fold (HDR10/HLG panel) and the Lenovo Googlebook 15 (`chromebook-hdr`, standing in for
  `android-hdr`).

Device record (Fold), 2026-12-27, Mac Mini over USB, `google/felix/felix:17/CP2A.260705.006/15641320:user/release-keys`
(Android 17, API 37), inner display, PR #1772 head `1bd6157`: `rc=0`, `OK (3 tests)`.

```text
OVT_CAPS_AT: AT1 SKIPPED the display reports HDR types [2, 3, 4]; AT1 needs an SDR panel
OVT_CAPS_AT: AT2 PASS supports_pq=1 max_nits=1000.0 detail='Android 17 API 37; HDR10,HLG,HDR10+' app=n/a
OVT_CAPS_AT: FORCED PASS real hdr_capable=true forced hdr_capable=1 app=n/a
OVT_HDR : display caps: hdr_capable=1 hdr_active=0 supports_pq=1 supports_hlg=1 max_nits=1000.0 min_nits=0.0005 max_fall_nits=120.0 headroom=1.000 potential_headroom=4.926 source="Display.Mode.supportedHdrTypes" reason="" detail="Android 17 API 37; HDR10,HLG,HDR10+"
```

**AT2 PASS.**

By eye:

- View ▸ HDR output is **enabled**.
- Toggled on, it shows ✓ and the app logs `NATIVE GL: GL_VERSION OpenGL ES 3.2 v1.r54p3-…, r16 yes`.
- Toggled off again, there is no crash.

The 101 `display caps:` lines of the run are mostly hdrSdrRatio moving past the 5 % threshold (1.0 to about 7.5) while
the content changed. The outer screen was not tried.

Device record (Lenovo): _owed_. The same test and lines show whether ChromeOS/ARC passes HDR types and luminance
through.

## Re-probe hook (step 2): forced types → probe → app

- Test: `DisplayCapsProbeTest.forcedHdrTypesReachTheProbeAndTheApp`. It runs on every device. On the SDR emulator it is
  the probe-then-push order: SDR first, then a forced HDR10 report, then the app's toggle is enabled.
- Host tests: the `[android]` cases in render/tests/test_display_caps_android.cpp. They include `WI-4.458 T3: destroying
  a watcher waits for its callback in flight on another thread` (`[threads]`, for the TSan lane).
