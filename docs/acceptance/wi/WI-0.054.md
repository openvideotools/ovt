# WI-0.054 acceptance record

Spec version: 1.0-rc120. The code was written in a cloud container without Android SDK, NDK or emulator (Linux
x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, 2026-12-25); CI compiles the APK and runs the instrumented tests on its API 36
x86_64 emulator. Device runs are recorded below as they are made. Spec question #1625: the Googlebooks stand in for the
Chromebook, and the right-button press line is the AT2 "context menu event".

## Automated tests (named in the pull request)

| Acceptance test | Test |
| --- | --- |
| 1 and 3, resize without recreation (emulator, display-size change) | `WindowResizeTest.resizeKeepsTheActivityAndReachesTheShell` |
| 2, right-click and wheel reach Qt and are logged (emulator, injected mouse) | `WindowResizeTest.rightClickAndWheelReachQt` |
| 2, which events log which line (desktop, offscreen) | `ovt_tests_app_pointer_log` (both cases) |
| keyboard pass-through (§13.4.7 Input) | `HardwareKeysTest.keymapShortcutsEscapeAndCtrlOReachQt` (WI-A.453c, unchanged) |

`WindowResizeTest` changes the display size with `wm size`, which reaches `onConfigurationChanged` with the same
configuration changes (screenSize, smallestScreenSize, screenLayout) as a free-form resize. The real free-form runs are
the manual records below.

## Test 3: emulator in free-form mode

Machine: Mac Mini (arm64 emulator, API 36), `-feature FreeformWindowManagement`. The debug APK installed.

```sh
tools/android/freeform_resize.sh --out build/freeform
```

Expect `PASS: resized without recreation`: one `OVT: lifecycle onCreate count=1` line and at least one
`OVT: window resized to …` line. If `am task resize` is missing on that image, rerun with `--manual 30` and drag a
corner. Record: pending.

## Tests 1 and 2: Lenovo Googlebook 15 (x86_64) and Dell XPS Googlebook (arm64)

Install the CI debug APK of the matching ABI over Wi-Fi debugging, then:

```sh
tools/android/freeform_resize.sh --out build/googlebook --manual 30 --serial <device>
adb -s <device> logcat -c
# right-click in the Syntax panel, then scroll with two fingers on the trackpad
adb -s <device> logcat -d | grep -E "OVT: Qt (context menu|wheel)"
```

Expect the PASS line, then `OVT: Qt context menu request (right button) to …` (and the menu opens) and
`OVT: Qt wheel …`. Also check that the picture and the panels fill the window after each resize. Record: pending.
