# WI-0.054 acceptance record

Spec version: 1.0-rc120. The code was written in a cloud container without Android SDK, NDK or emulator (Linux
x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, 2026-12-25); CI compiles the APK and runs the instrumented tests on its API 36
x86_64 emulator. Device runs are recorded below as they are made. Spec question #1625 (ruled in
comment 8074039193): the Lenovo Googlebook 15 is the AT1/AT2 device in place of the Chromebook, the Dell XPS
Googlebook is an extra run, and the AT2 record must show both the log line and the menu opening.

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

Expect `PASS: resized without recreation`: one `OVT: lifecycle onCreate count=1` line and a new
`OVT: window resized to …` line after each of the two resizes, with two different sizes. The script picks both sizes
above the manifest minimum (800x600 dp) at the device's density and overrides the display size with `wm size` when
the display can't hold them. On exit, also after a failure, it resets the display size and puts
`enable_freeform_support` and `force_resizable_activities` back to their earlier values. If `am task resize` is missing
on that image, rerun with `--manual 30` and drag a corner.

### Run 1: 2026-12-25 about 19:02 UTC, head 03f87d5, PASS with a weakness

Mac Mini, AVD `ovt-api36-arm64` (API 36, 1080x2400, density 420), `-feature FreeformWindowManagement`, arm64-v8a
`assembleFossDebug`. Output:

```text
am task resize 12 100 100 1300 900: ok
am task resize 12 200 150 1000 1100: ok
onCreate lines: 1 (want 1); resize lines: 1 (want >= 1)
12-25 11:02:41.265  6869  6869 I OVT     : OVT: lifecycle onCreate count=1 recreated=false
12-25 11:02:47.073  6869  6869 I OVT     : OVT: window resized to 800x600 dp without recreation (onCreate count=1, multiWindow=true)
PASS: resized without recreation
```

No `FATAL EXCEPTION` or `Fatal signal`; `dumpsys activity` showed the task in `mode=freeform`. Weakness: both
requested sizes (1200x800 and 800x950 px) were below the task minimum of 2100x1575 px (800x600 dp at 420 dpi), so both
clamped to 800x600 dp and only the first resize changed the window. The script now chooses two sizes above the minimum
and requires a resize line for each.

### Run 2: 2026-12-25 about 21:38 UTC, head a1910b7, PASS

Same Mac Mini AVD and command; APK built from a1910b7 (native line `"commit":"a1910b7"`). Output:

```text
density 420, display 1080x2400 px, minimum 2100x1575 px
display too small for two sizes above the minimum: wm size 2730x2400
am task resize 30 105 105 2415 1890: ok
am task resize 30 105 105 2625 2100: ok
onCreate lines: 1 (want 1); resize lines: 2, distinct sizes: 2 (want >= 2)
12-25 13:38:16.742  9483  9483 I OVT     : OVT: lifecycle onCreate count=1 recreated=false
12-25 13:38:22.842  9483  9483 I OVT     : OVT: window resized to 880x680 dp without recreation (onCreate count=1, multiWindow=true)
12-25 13:38:23.148  9483  9483 I OVT     : OVT: window resized to 960x760 dp without recreation (onCreate count=1, multiWindow=true)
PASS: resized without recreation
```

No `FATAL EXCEPTION` or `Fatal signal`. Two more complete runs gave the same two sizes and PASS. Settings, read with
`settings get global` and `wm size`:

| When | enable_freeform_support | force_resizable_activities | wm size |
| --- | --- | --- | --- |
| Before | 0 | 0 | Physical 1080x2400, no override |
| During a run (6 s in) | 1 | 1 | Override 2730x2400 |
| After a complete run | 0 | 0 | Physical 1080x2400, no override |
| After Ctrl-C to the script's process group, 6 s in | 0 | 0 | Physical 1080x2400, no override |

The same script code is on 719978b (only docs and a main merge since a1910b7); reviewer C accepted the run for that
head (PR comment 8079935190).

## Tests 1 and 2: Lenovo Googlebook 15 (x86_64); Dell XPS Googlebook (arm64) optional extra

Install the CI debug APK of the matching ABI over Wi-Fi debugging, then:

```sh
tools/android/freeform_resize.sh --out build/googlebook --manual 30 --serial <device>
adb -s <device> logcat -c
# right-click in the Syntax panel, then scroll with two fingers on the trackpad
adb -s <device> logcat -d | grep -E "OVT: Qt (context menu|wheel)"
```

Expect the PASS line, then `OVT: Qt context menu request (right button) to …` (and the menu opens) and
`OVT: Qt wheel …`. Attach a screenshot that shows the context menu open over the Syntax panel. Also check that the
picture and the panels fill the window after each resize. Record: pending.
