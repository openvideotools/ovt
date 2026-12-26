# WI-A.453a acceptance record (part a of the §16.2.6 split of WI-A.453)

Machines: cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, `QT_QPA_PLATFORM=offscreen`).
Date: 2026-12-01. The device halves are owed (see the end).

## Test 1: a pinch on a frame zooms about the centroid

Automated: `app/tests/qml/tst_touch.qml::test_at1_pinchZoomsAboutCentroid` (synthetic two-finger touch events on the
Picture panel; the image point under the centroid moves by at most 1 pixel) and the `TouchHandlers` unit tests
(`test_handlers_pinchReportsZoomAboutCentroid`, `_longPress600ms`, `_shortTapIsNoLongPress`, `_twoFingerTap`).
The `TouchHandlers.qml` handler tests were also run on their own in this container against Qt 6.4.2:

```console
$ QT_QPA_PLATFORM=offscreen qmltestrunner -input tst_touchhandlers.qml -import <dir with TouchHandlers.qml>
Totals: 6 passed, 0 failed, 0 skipped, 0 blacklisted   (twice)
```

The panel tests need the full `OvtStudio` module and run in `ctest --preset pr -R ovt_tests_app_qml` in CI.

## Test 2: a right-click on the picture opens the context menu

Automated: `tst_touch.qml::test_at2_rightClickOpensContextMenu` (right button), `test_twoFingerTapOpensContextMenu`,
`test_shiftF10OpensContextMenu` (keyboard), `test_menuProbeEntryPinsProbe`; device keyboard route:
`app/tests/scripts/test_desktop_idioms.py` (`OVT_IDIOMS_TARGET=adb`).
Owed on a Chromebook with a mouse (neither the test IPC nor `adb shell input` can press the secondary button): right-click
the picture and record the result here. The menu's "Details" entry is disabled until blocks can be hit-tested
(§11.4.4 / §11.5.3, rc63).

## Test 3: every touch target is at least 48 dp at 900 dp width (Picture panel only in part a)

Automated: `tst_touch.qml::test_at3_touchTargets48dip` runs the Picture panel with `OvtStyle.touch = true` and
`Platform.widthDp = 900` and checks every visible button and combo box. The shell-wide scan (every panel open) is owed
on the device; `app/tests/a11y/test_a11y.cpp` does not exist yet, so the check lives in the QML test.

## Owed

- WI-A.453b: the 48 dp scan over every other panel once `app/tests/a11y/test_a11y.cpp` exists, and touch gestures for
  the panels that get wheel zoom. Test 3 belongs to both parts; WI-A.453 is Done only when every panel passes.
- Owed hardware evidence: emulator and Chromebook runs of the pinch, long-press and two-finger tap with real touch input.
- A mouse right-click on a Chromebook (test 2).

## WI-A.453b acceptance record (part b of the §16.2.6 split of WI-A.453)

Machines: cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, `QT_QPA_PLATFORM=offscreen`).
Date: 2026-12-05. Only `qmllint` (syntax) ran in this container: the application module needs the vcpkg dependencies,
so the tests below ran in CI (`ctest --preset pr -R "ovt_tests_app_(qml|a11y)"`). The device halves are owed.

### Test 1: every touch target is at least 48 dp at 900 dp width (every panel but Picture)

Automated: `app/tests/a11y/tst_a11y.qml::test_at1_every_panel_has_48dip_targets` (runner `app/tests/a11y/test_a11y.cpp`,
ctest `ovt_tests_app_a11y`). It opens each dock panel (Bookmarks, Diagnostics, Display caps, HDR, Hex, Ref graph,
Statistics, Syntax, Timeline, Unit list) at 900 dp with `OvtStyle.touch = true` and checks every visible button, combo
box, spin box and text field. The panels get their size from `OvtStyle.hitHeight()` / `hitWidth()`, which raise a
control's implicit size to the hit target and never below its natural size. The Picture panel is `tst_touch.qml`
(part a), so with this part AT3 of WI-A.453 covers every panel. Known limit: the scan opens the panels without a file,
so list delegates are covered by their `hitHeight` rule and not by the scan.

### Test 2: a pinch on the Timeline zooms about the centroid

Automated: `tst_timeline.qml::test_at2_pinchZoomsAboutCentroid` (synthetic two-finger touch events; the frame under the
centroid moves by at most 2 positions), `test_twoFingerDragPans` (two-finger drag = Shift+wheel) and
`tst_ref_graph.qml::test_twoFingerDragScrolls` (the Ref graph has a wheel scroll and no zoom, so only the two-finger
drag is mirrored). The Statistics charts and the other scope panels have no wheel zoom, so they get no gesture.

### Owed (part b)

- Emulator pinch run (Timeline, Ref graph drag) and Chromebook mouse right-click (WI-A.453 tests 1 and 2): need real touch
  input and a mouse; not producible in the cloud.
- Shell-wide 48 dp scan on the device with every panel open and a file loaded (`test_desktop_idioms.py`).

## WI-A.453c touch chrome: Pixel Fold record

Date: 2026-12-23. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, inner display
2208 × 1840 px at density 2.625 = 841 × 701 dp, Android 17, debug APK with the touch chrome as of Fold runs v3 to v11
(2026-12-23). This PR's final form was not run on the Fold: it is moved onto main after WI-1.469, whose working
toolbar controls (frame box, Dec/Disp, zoom, compare mode) now sit in the compact row and the "⋯" overflow menu
(automated in `tst_a11y`, `test_shell_chrome_has_48dip_targets`). The automated ATs (AT1 to AT4) are the QML cases
named in the PR body; this record adds the device run of AT4 ("File ▸ Open Recent → document reopened").

| Check | Command or action | Result |
|---|---|---|
| Layout at 841 dp | cold start, `logcat -s OVT default qml` | `rootWidth=0 641 841`, `layout two widthDp=841`: compact "☰ Menu" and the "⋯" overflow |
| Portrait and fold/unfold | rotate; fold, unfold | `rootWidth=701`; `411` then `841`, no relaunch |
| Menus cascade on touch | tap ☰ Menu, then File, View, Help, Compare | each submenu opens beside its parent, inside the system bars (screenshots `fold-v3-1223-5-*.png`) |
| AT4 on the device | tap ☰ Menu ▸ File ▸ Open Recent, then the first entry | the entry's document reopened (`fd=1 shell_opens=1`; `fold-v7-1223-5-recent.png`, `-5-reopened.png`) |
| Escape closes the Keyboard map | "?" then Escape on a hardware keyboard | `OVT: Escape closes the Keyboard map` (`fold-v11-1223-r-esc.png`) |

Owed (unchanged): the emulator pinch run, the Chromebook right-click and the shell-wide 48 dp scan listed above.

## WI-A.453c touch chrome: Pixel Fold check of the merged form (#1460)

Date: 2026-12-24. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded (841 × 701 dp),
Android 17, debug APK of #1460's head 315a9ef. Folded was not checked. 10 of 10 cold starts were clean.

| Step | Action | Result |
|---|---|---|
| 1 | cold start | pass: `layout two widthDp=841`, "☰ Menu" and "⋯", the toolbar row fits (`fold-1460-1-start.png`) |
| 2 | tap ⋯ | pass: every item about 126 px (48 dp); Zoom + took the picture from 34 % to 50 %; Compare mode ▸ lists the seven modes (`fold-1460-2-*.png`) |
| 3 | ☰ Menu ▸ File, View, Help, Compare | pass: each submenu opens beside its parent (`fold-1460-3-*.png`) |
| 4 | ☰ Menu ▸ File ▸ Open Recent ▸ first entry | pass: the document reopened |
| 5 | hardware "?" then Escape | fail on #1460 alone: "?" opened nothing, because the key forwarding (#1366, below) was not in that build |
| 6 | rotate | pass: portrait and back, same pid (`fold-1460-6-portrait.png`) |
| 7 | Play/Pause with a file open | pass: the picture moves (`fold-1460-7-playing.png`) |

Step 5 is the hardware-keys part below. The ⋯ menu's Zoom + and compare mode are also automated in
`tst_navigate.qml::test_overflowMenuRunsZoomAndCompare`. Found during this check and tracked in #1468: in Side by side,
"Swap A/B" and "Find first mismatch" overlap the Picture header's plane buttons; Escape doesn't close "Open as"; a
compare mode with one file open changes nothing visible.

## WI-A.453c hardware keys (#1366): Pixel Fold record

Date: 2026-12-23. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, Android 17,
debug APK with the key forwarding as of Fold runs v10 and v11; started with the display dozing (no wake loop). This
PR's final form (v13: the Qt 6.8.x pin on `OvtQtKeys.java` and `key_input.cpp`, no typed characters in the log) was
compiled (Mac Mini assembleFossDebug) but not run on the Fold.

Run on the Mac Mini, not in CI (the emulator job only compiles the instrumented tests):
`./gradlew -p android :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HardwareKeysTest`:
1 test, 0 failures (2.78 s). The log shows each injected key with `focus=QtWindow` and the route it took:

```text
OVT: key action=0 code=76 meta=0x41 ... focus=QtWindow ... aheadOfNativeView=false
OVT: key action=0 code=111 meta=0x0 ... focus=QtWindow ...
OVT: Escape closes the Keyboard map
OVT: shell asks for the document picker
```

(The run's build also logged the typed character, and every key's code. Both are gone since: a debug APK now logs
the code only of a key that types nothing (Escape, arrows, Ctrl+O), and "printable key" for one that types a
character, AltGr and dead keys included, so the "?" line above reads `key action=0 printable key ...`.) "?"
(Shift+/, and a bare device-0 event) opens the Keyboard map, Escape closes it, Ctrl+O waits under the dialog and
then starts the document picker. Before the native-view fix (v10, same day) the system's 16 KB dialog left the key
focus on a debug-overlay Button and Escape never reached Qt; the overlay's buttons are touch-only now, and they still
work by touch (Open file… opens `PickActivity`, Details toggles; Export info… does nothing with no file open, as
designed: it needs `OvtSession.current`).

## WI-A.453c hardware keys: Pixel Fold check of the merged form (#1472)

Date: 2026-12-24. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, Android 17,
debug APK of #1472 at 29fce9f, whose Android code is the merged form's (the later commits change only lint, a C++
test helper on macOS and the record). Screenshot `fold-1472-keyboard-map.png`.

| Check | Result |
|---|---|
| "?" after a cold start, and again mid-session | the Keyboard map opens; Escape closes it (`OVT: Escape closes the Keyboard map`) both times |
| Ctrl+O | starts the document picker; Back returns to the app |
| debug overlay DETAILS by touch | works |
| volume keys; Back with nothing open | as on the launcher; Back as before |
| key log | "a" logs `printable key`, Escape logs its code |

Not checked: AltGr+Q → "@" (adb's virtual keyboard has no AltGr layer; `KeyLogTest` and the display-density case
cover the rule), and `HardwareKeysTest` on this build. With a panel tab's Detach/Close menu open, "?" goes to that
popup and opens no map, which is ordinary popup behaviour.

## WI-A.453d Back: Pixel Fold record

Date: 2026-12-23. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, Android 17,
debug APK with Back as of Fold run v11 (callback always enabled, #1392). This PR's final form, moved onto main after
the touch chrome (#1460) and the keys (#1472), was not run on the Fold.

Automated: `BackHandlingTest.backClosesTheOpenDialogThenBackgroundsWithoutFinishing` (AT1, AT2; instrumented, run on
the Mac Mini, not in CI), 1 test, 0 failures (3.35 s), and `tst_android_shell.qml`
(`test_backClosesTheTopmostPopupThenTheDrawer`, AT1 for the menu and the drawer; `test_popupsCloseOnTheReleaseOutside`:
the Back gesture's first touch reaches Qt and is then cancelled, so a popup that closed on that press was gone before
Back arrived). The instrumented run's stages:

```text
OVT: Back goes to the shell
OVT: Back closes the topmost popup
OVT: Back moves the task to the background (moved=true)
OVT-TEST: PAUSED MainActivity@…
OVT-TEST: STOPPED MainActivity@…
OVT-TEST: teardown finishes the Activity
```

By hand (the system's own Back gesture and `adb shell input keyevent BACK`):

| Launch | Back with | Result |
|---|---|---|
| home screen | nothing open | `moved=true`, launcher in focus, MainActivity STOPPED, `finishing=false`, same pid, no `onDestroy` |
| `am start` | nothing open | the same (before #1392 the system finished this one) |
| home screen | Keyboard map open (gesture) | the map closes, MainActivity RESUMED (`fold-v11-1223-r-gmap.png`) |
| home screen | ☰ Menu open (gesture) | the menu closes, MainActivity RESUMED (`fold-v11-1223-r-gmenu.png`) |

Owed:

- AT3 on the device: done on the merged form, see the next section.
- Chromebook (freeform window): with nothing open, Back minimises the window (`moveTaskToBack(true)`, #1392) rather
  than closing the app; restoring it from the shelf shows the same file, panels and selection. Record the result here.

## WI-A.453d Back: Pixel Fold check of the merged form (#1491)

Date: 2026-12-24. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, Android 17,
debug APK of #1491's head e8097a5 (the native build line names that commit), installed as an update with no data
cleared. Touch was injected with `adb shell input`, not a finger; the predictive-back preview animation was not
watched, only the end state.

| Step | Result |
|---|---|
| launcher start, Back with nothing open | launcher in focus, same pid, no `onDestroy`; `OVT: Back moves the task to the background (moved=true)` |
| `am start`, Back with nothing open | the same warm (pid kept) and cold after a force-stop (pid kept), no `onDestroy` |
| ☰ Menu open, edge-swipe Back | only the menu closes, MainActivity keeps the focus (`fold-1491-b3a.png`, `fold-1491-b3b.png`) |
| Keyboard map open, edge-swipe Back | only the map closes, the same (`fold-1491-b4a.png`, `fold-1491-b4b.png`) |
| AT3: predictive back started over the open menu, then cancelled | the menu stays open, no `OVT:` line, focus unchanged |

The two popup steps log `OVT: Back goes to the shell`, then `qml: OVT: Back closes the topmost popup`. As a control for
AT3, the same injected gesture lifted at x=380 instead of cancelled closes the menu, so the cancelled run is meaningful.

## Touch follow-ups from the Fold checks (#1468)

Three things the Fold checks found, all of which the desktop shows too, so the tests run in CI
(`ctest --preset pr -R ovt_tests_app_qml`):

| Finding | Fix | Automated |
|---|---|---|
| In Side by side, Swap A/B and Find first mismatch ran under the YUV/Y/U/V buttons | the compare controls take a second header row when the two rows do not fit, and scroll sideways when that row is still too narrow | `tst_picture.qml::test_compareControlsNeverOverlapThePlanes` (900, 520 and 300 px) |
| Escape did not close Open as (also on the desktop) | a window shortcut closes it, as in the Keyboard map | `tst_open.qml::test_escapeClosesOpenAs` |
| With one file open a compare mode did nothing | the modes other than Single are disabled until a reference is open (menus, C / Shift+C, the toolbar combo with the reason in its tooltip, the "⋯" submenu with the reason in its title) | `tst_navigate.qml::test_toolbarPictureControls`, `test_overflowMenuRunsZoomAndCompare` |

Owed on the Fold: open the Picture panel unfolded in Side by side, and the folded screen, and check that nothing
overlaps; Escape on a hardware keyboard closes Open as; the compare submenu reads "Compare mode (open a reference
first)" with one file.

## Pixel Fold check of #1492 and the on-device 48 dp check

Date: 2026-12-24. Machine: Mac Mini runner with a Pixel Fold over adb (`adb -s <serial>`), unfolded, Android 17,
2208 × 1840 px at density 420 (48 dp = 126 px). Debug APK of #1492's head 5193108 (the native build line names it),
installed as an update with no data cleared. Clips: `core/tests/data/container_stream/h264.mp4` as A and `hevc.mp4`
as B, opened through the Android file picker. Touch and keys were injected with `adb shell input`.

| Step | Result |
|---|---|
| "⋯" with one file | pass: "Compare mode (open a reference first)" is greyed, and a tap opens nothing |
| second file | pass: "Open as" shows |
| Escape (`input keyevent KEYCODE_ESCAPE`) | pass: the dialog closes (`qml: OVT: Escape closes Open as`), still one file |
| Reference (B) | pass: two files open; Swap A/B and Find first mismatch appear |
| Side by side | layout pass: the planes on the first header row, the compare controls on the second, no overlap; B's picture was not shown, because no code decodes a second file into the compare view yet (WI-2.486c) |
| scroll the compare row | not needed: the row fits unfolded |

The 48 dp check on the device used the five layout presets plus the ☰, "⋯" and context menus. Sizes were measured
from screenshots, because `uiautomator dump` lists no Qt controls. Under 48 dp, and fixed in this PR:

| Control | Measured | Fix | Automated |
|---|---|---|---|
| Dismiss on the two first-run banners | 25 dp tall | the touch hit size | `tst_a11y.qml::test_first_run_banners_have_48dip_targets` |
| SpinBox step arrows (Syntax Unit, the "⋯" frame box, every other spin box) | about 24 × 12 dp each | `OvtSpinBox`: on touch, − at the left and + at the right, each full height and 48 dp wide | `tst_a11y.qml` panel and chrome scans now check a spin box's step buttons |
| Picture context menu entries | 28 dp | the touch hit size | `tst_touch.qml::test_at3_contextMenuEntries48dip` |

Why CI's `test_a11y` passed before: it checks each control's own bounds. The SpinBox box was 48 dp, while its
arrows are separate items drawn inside it. The banners sit outside every panel and the three bars it scans. The
context menu only exists once it is opened, and neither scan opened it.

Not misses:

- The checkboxes (Mean line, Reference arrows, the Dec/Disp check in "⋯") draw a 13 dp box, but the whole control,
  box and label, is the hit area, and it is 48 dp (`hitHeight`/`hitWidth`, covered by the scans).
- The controls measured at 123–124 px (47 dp) border to border have 48 dp bounds. The style draws the border 1 px
  inside.
- At or above 48 dp: the toolbar row, the panel tabs, the ☰ and "⋯" menu entries, and the overlay buttons.

The debug overlay, a native view in debug builds only, covers the right half of "Difference" in the compare submenu.
Release builds have no overlay.

`test_desktop_idioms.py` over adb: `test_shift_f10_opens_the_context_menu` failed, because
`AdbBackend.focus_picture()` tapped nothing, so the focus object was QQuickRootItem. Tapping the picture by hand and
then sending Shift+F10 opened the menu (`OVT: idiom pictureContextMenu opened`). The script now taps the picture
(`OVT_IDIOMS_PICTURE_TAP`, or by default a point at 30 % of the width and 40 % of the height) and waits for
`OVT: idiom picture focused`. The device run of the fixed script, and of the new touch sizes, is owed.

### Re-run on the Fold at c127ba2 (#1498's first head)

Date: 2026-12-24, on the same machine and device, installed as an update.

| Check | Result |
|---|---|
| banner Dismiss | pass: 48 × 80 dp (was 25 dp tall); a tap removes the banner |
| frame box in "⋯" | pass: − and + are 48 dp each, the field is 101 dp; 0 → 1 → 2 → 1 |
| Picture context menu | pass: 48 dp entries (were 28 dp) |
| Syntax "Unit" box | fail: the steps are 48 dp and step by 1, but the box came after the unit's name, so it moved with every unit, and at unit 3 (`#3 slice_layer_without_partitioning_rbsp (IDR)`) the field and + were off the right edge. The field was 24 dp, too narrow for 3 or 4 digits |
| long press on the picture | pins the pixel probe and opens no menu. This is the specified behaviour (WI-A.453 notes, §11.4.4): until block hit-testing exists, long press pins the probe, and right-click, two-finger tap and Shift+F10 open the menu |
| `test_desktop_idioms.py` over adb | fail: the default tap point (30 %/40 % of the screen) landed on the Picture header in the Analyze layout; with `OVT_IDIOMS_PICTURE_TAP=700,1000` it passed twice in a row |

Not tested: numbers of 1000 or more. Also seen: the text `RND-0002 renderer init failed: overlays: overlay passes
need libplacebo's Vulkan backend` over the picture (the GLES path of Android, outside this WI).

Fixed after the re-run:

- The unit box comes first and the name after it, elided.
- On a narrow panel the buttons take a second row.
- `OvtSpinBox` keeps room for four digits on touch.
- Automated: `tst_syntax.qml::test_touch_unit_box_stays_put_with_a_long_unit_name`, at 760 px with a long name. Before
  the fix it failed with Copy JSON ending at 813 of 760 px.
- The app logs the picture's rect in screen pixels (`OVT: idiom picture rect px=x,y,w,h`, Android only), and the
  script taps its centre (`test_adb_tap_point_is_the_centre_of_the_last_picture_rect`).

The device re-run of these two fixes is owed.

### Re-run on the Fold at cb1fc47

Date: 2026-12-25, on the same machine and device, installed as an update, with no phone settings changed. The native
build line names cb1fc47.

| Check | Result |
|---|---|
| Syntax "Unit" box | pass: the field is 53 dp wide and − and + are 48 dp high. Over five taps (0 → 1 → 2 → 3 → 2 → 1) the box stayed at exactly the same position, also at unit 3 (`fold-1498b-2-unit-steps.png`, `fold-1498b-2-unit-3.png`) |
| long unit names | cosmetic fail: at units 1 and 3 the name pushed the Filter box off the right edge and was cut without an ellipsis; at unit 2 a short name was elided although there was room |
| `test_desktop_idioms.py`, no `OVT_IDIOMS_PICTURE_TAP` | fail in the normal flow and on every second run. The tap point was right (Shift+F10 alone passed once, right after a fresh launch and file open), but the rect line was written only on layout, and each `logcat -c` removed it: the fixture of the skipped plane test, `pick_file.py` and any earlier run |
| rect line volume | 0 new lines in 58 s of use |

Fixed after this run:

- The name takes at most 260 px before its ellipsis, and the Filter keeps at least 120 px. The rows stack when both
  don't fit beside the buttons. `test_touch_unit_box_stays_put_with_a_long_unit_name` now also runs at 841, 1100 and
  1400 px and checks a short name. On cb1fc47's layout it fails with "1100: filter 81".
- The app logs the rect again whenever it comes to the front, and the script keeps the newest rect it has read for the
  rest of the session (`test_adb_tap_point_is_the_centre_of_the_last_picture_rect`).

One short Fold run of the script is owed, and it can follow the merge.

After the reviewer's delta on c36ea38:

- The "OVT: idiom" log lines are written only by debug builds: `Platform.isDebugBuild`, which is a debuggable APK
  on Android and a build without `NDEBUG` elsewhere. The debug APK the device runs use still writes them.
- The Syntax buttons are a Flow, so they wrap on a narrow dock. `test_desktop_tool_rows_fit_the_default_dock_widths`
  runs the desktop layout at 307 px (the default right area of a 1280 px window), 461 px (the Syntax preset) and
  1280 px. Before the Flow, the one-line buttons made the tool area 565 px wide at 307 px.
- The name's width is rounded up to a whole pixel, so a name that fits is not elided. This was the "short name
  elided although there's room" seen at cb1fc47.

## Emulator pinch run and the gesture fixes (#1522, #1523, #1524)

AT1 and the two-finger drag need two pointers, which `adb shell input` cannot send to the Fold, so section 3 of the
run file ran on the Mac Mini's arm64 Android emulator: phone image, 1080×2400 px, density 420, the debug APK at
cb1fc47 (#1498), `a453-a.mp4` open. Touch went in through `adb -s <serial> emu event send`, protocol B, one slot per
finger. That image has no `BTN_TOUCH` and no `SYN_REPORT` alias (`EV_SYN:0:0` instead), its touch range is 0..32767,
and the pinch registered only with `ABS_MT_PRESSURE` and `ABS_MT_TOUCH_MAJOR` set and 100 ms between steps.
Screenshots `emu-1492-*.png` (project files).

| Step | Gesture | Result |
| --- | --- | --- |
| 3.1 | Picture: pinch about C = (810,1420), fingers 200 → 600 px apart, 10 steps | FAIL: zoom Fit 1678 % → 3595 %, but the spot under C moved from (808,1424) to (721,1429): −87 px, 8.1 % of the 1074 px panel (limit 5 %) |
| 3.2 | Timeline: the same pinch | PASS: bars 125 → 250 px, frame #2 stayed under C. It also left a range selection, "range: 1–1" |
| 3.3 | Timeline: two fingers 150 px apart, both 200 px to the left | FAIL: no pan, bars 250 → 213 px, range now "2–2" |
| — | View menu and its Panels submenu | Text drawn about three times too large, labels over the shortcuts |

Which of these come from the app, checked offscreen against Qt 6.8.3 (the APK's Qt) with the same gestures:

- **3.1 is an app bug (#1522).** While only the first finger is down, its synthesized mouse drag starts the Picture
  panel's one-finger pan. `TouchHandlers.multiTouch` should have stopped it, but it counted the PinchHandler's passive
  grabs, and with Qt 6.8.3 that count is 1 while two fingers are down. So the pan from before the second finger stays,
  and the pinch then magnifies it. The run's numbers match: two solo steps of 20 px × the zoom gain of 2.14 ≈ 86 px,
  and the zoom (×2.14 rather than ×3) is that of a pinch that began 280 px apart. Late registration of the second
  injected finger made it worse, but real fingers land apart too. Offscreen, 30 px of solo movement left 30 image px
  of drift at 100 %.
- **The range in 3.2 and 3.3 is an app bug (#1523).** The first finger's synthesized drag reaches `TimelineChart`
  and sets a range before the pinch takes the touch.
- **3.3's zoom-out and missing pan come from the injection.** Offscreen, the same drag from the start of the view pans
  to later frames and keeps the zoom. The likely cause is the two slots arriving in separate frames, which makes the
  finger spacing jitter.
- **The menu text is an app bug that depends on the device (#1524).** The Fold draws the same menu at the normal size.
  On Android the shell is an Item in a plain window, so a Menu (parented to the window's overlay) doesn't inherit the
  shell's `font.pixelSize`. It takes the Qt Quick Controls default, which is the platform font. A Menu inside a Page
  with `font.pixelSize: 13` in a plain Qt 6.8.3 window resolves to 12 px, and to 13 px once the application font is
  set.

Fixes:

- `TouchHandlers.qml` counts fingers with two PointHandlers (passive grabs).
- When the second finger lands, the Picture panel undoes the one-finger pan (`takeBackOneFingerPan`), and
  `TimelineChart.multiTouch` ends the first finger's press and puts back the range from before it.
- `Platform::applyAppFont()` makes OvtStyle.fontSize (13 px) the application font in `main()`.

| Check | Test (Qt 6.8.3 offscreen; also passes on Qt 6.4) | Without the fix |
| --- | --- | --- |
| Pinch with the second finger 30 px late keeps the centroid point within one image pixel | `tst_touch::test_at1_pinchWithALateSecondFingerZoomsAboutCentroid` | fails: x 910 → 940 |
| A pinch and a two-finger drag keep the range (10–20, then none) | `tst_timeline::test_twoFingerGesturesLeaveTheRangeAlone` | fails |
| A late second finger takes back the range the first one started, and the drag then pans | `tst_timeline::test_lateSecondFingerTakesTheRangeBack` | fails: range 17–19 |
| A second finger that lands and lifts at once takes the pan back; the first finger then pans no more until lifted; the next one-finger drag pans | `tst_touch::test_briefSecondFingerTakesBackThePanUntilTheFirstLifts` | fails |
| The same on the Timeline: the range goes back, the first finger selects nothing and its lift is no click; the next one-finger drag selects | `tst_timeline::test_briefSecondFingerTakesBackTheRangeUntilTheFirstLifts` | fails: range 112–135 |
| 3.3's drag pans and keeps the zoom | `tst_timeline::test_twoFingerDragFromTheStartPansWithoutZooming` | passes (injection) |
| The Android shell's menus use OvtStyle.fontSize | `tst_android_shell::test_menuTextUsesTheAppFontSize` | fails: 12 vs 13 |

Still owed for AT1: the pinch of section 3 again, on the emulator or the Fold, with a build that has these fixes.

## Device run after #1527 (main fd468a4)

One debug APK (`assembleFossDebug`, arm64-v8a) of main `fd468a4` (#1527), installed with `adb install -r` on the
Pixel Fold `<serial>` (inner display) and the Mac Mini's arm64 emulator (API 36 phone image, 1080×2400, density 420).
Run on 2026-12-25 from `device-run-after-1527.md`. Screenshots `emu-1527-*.png` and `emu-1527-getevent-drag.txt` are in
the project files. On the emulator, both injected fingers went into every frame, with `ABS_MT_PRESSURE` and
`ABS_MT_TOUCH_MAJOR` set and 100 ms between steps.

| Step | Result | Evidence |
| --- | --- | --- |
| 0 | PASS on both | The native build line names `fd468a4`. On the emulator, `am start -W` brought the app up where `monkey` didn't |
| 1.1 Fold idioms script (owed for #1498) | PASS | `test_logcat_marker_format`, `test_adb_tap_point_is_the_centre_of_the_last_picture_rect` passed (3 passed, 1 skipped) |
| 1.2 | PASS | `test_shift_f10_opens_the_context_menu` passed. Logcat: `OVT: idiom picture rect px=3,788,1288,433`, `OVT: idiom picture focused`, `OVT: idiom pictureContextMenu opened` |
| 1.3 | PASS | The plane test skips on adb, by design |
| 2.1 emulator settings | values | `font_scale` 1.0, density 420 |
| 2.2–2.3 menu text (#1524) | PASS | View menu and Panels submenu text are the size of the menu bar's; labels and shortcuts sit side by side (`emu-1527-view-menu.png`, `emu-1527-view-panels.png`) |
| 3.1 Picture pinch (AT1) | PASS | C = (810,1420), fingers 200 → 600 px, Fit 1678 % → 3595 %. The picture column under C stayed at 810 px (0 %; the run before #1527: −87 px, 8.1 %). The right finger's last two steps were clamped at the screen edge |
| 3.1b Picture pinch, second finger late (#1522) | PASS | Finger 1 moved 40 px before finger 2 landed. 1678 % → 3914 %, the column under C moved +26 px (2.4 % of the panel; limit 5 %) |
| 3.2 Timeline pinch (WI-A.453b AT2) | PASS | Bars 123.5 → 248 px, the frame under C stayed frame 2, and "No range selected" before and after (#1523) |
| 3.3 Timeline two-finger drag | FAIL on the first try, PASS on two repeats | The first drag after 3.2 didn't pan, and the bars went 248 → 213 px about the left edge, with no range. Repeat 1 (getevent recorded: both slots and one SYN_REPORT per frame) panned one frame with the width unchanged. Repeat 2 after another pinch (bars 297 px) panned one frame with the width unchanged |
| 3.4 Reference graph drag | NOT RUN | The Reference graph tab showed "Index in progress…" for about 3 minutes. That isn't indexing: the panel was never registered in the shell, so its placeholder text stays (#1565) |

Seen as well:

- On the emulator, menu submenu arrows and checked-item ticks draw as black squares. The Fold draws them correctly
  (#1566).
- The debug-only native bar ("OPEN FILE…", "EXPORT INFO…", "DETAILS") covers the bottom tabs on a phone (#1567).
- The RND-0002 text over the zoomed picture is #1501.

Follow-up on 3.3: the run's bar widths in a 640 px visible plot (2.2 to 2.6 frames, below the viewport's 4-frame
minimum) show that the Timeline chart was laid out wider than its panel. Offscreen, a 246 px panel had a 592 px chart
(#1568). #1571 wraps the controls so that the chart fits, and logs `OVT: timeline gesture start|end first= count=
width= panel=` in debug builds. A second candidate, found in review: a drag that starts soon after a pinch arrives as
a synthesized double-click, and the chart's double-click fits it. #1571 also ignores a double-click that a two-finger
gesture made, on the Timeline and the Picture, and logs `OVT: timeline fit (double-click)`. Offscreen on Qt 6.4, the
drag test without a wait fails like 3.3 when that rule is off; on Qt 6.8.3 offscreen it doesn't reproduce.

**WI-A.453 status:** AT1 (3.1, 3.1b) passes on the emulator, and so does WI-A.453b AT2 (3.2). WI-A.453 stays not Done
while 3.3 (to re-run with #1571 and its log) and 3.4 (after #1565) are open, along with Karl's list in the run file
(folded Fold, Chromebook mouse and Back, AltGr).

## Device run of steps 3.3 and 3.4 (main 1b5336c, after #1571 and #1580)

One debug APK (`assembleFossDebug`, arm64-v8a) of main `1b5336ccfe1f45fb2563febdaac14ae02c51bb47` (#1580 registers the
Reference Graph panel, #1565), installed with `adb install -r` on the Mac Mini's arm64 emulator (API 36 phone image,
1080×2400, density 420). Run on 2026-12-25 from `device-run-3.3-3.4.md`, with `a453-a.mp4` (12 frames). Touch went in
through `adb emu event send`, both slots in every frame, as in the run above. C = (320,1650) on the chart. The gesture
and fit lines are logged at debug level, so the log was captured with `-s qml:D` (the run file said `qml:I`, which
catches none of them). Screenshots `emu-3334-*.png`, `emu-3334-qml.log` and the `emu-3334-getevent-*.txt` files are in
the project files.

| Step | Result | Evidence |
| --- | --- | --- |
| 0 | PASS | The native build line names `1b5336c`; the clip opened |
| 1 layout (#1568) | PASS | The controls wrap onto 3 lines inside the panel, and the chart's right border is inside it (x≈643 of 645). First gesture line: `width=243.0 panel=244.6` (`emu-3334-timeline.png`) |
| 3.3 slow, 5 cycles (double-tap fit, pinch, 1 s, drag) | PASS, 5 of 5 | Every cycle: pinch `first=0.000 count=12.000` → `first=3.553 count=4.800`; drag `first=3.553` → `first=4.757`, `count` 4.800 and `width` 243.0 unchanged. No range appeared. Bars about 107 px after the drag (`emu-3334-drag-1..5.png`) |
| 3.3 fast, 5 cycles (drag straight after the pinch) | PASS, 5 of 5 | The drag went down 19 to 34 ms after the pinch's up frame, slot 0 at C−50. It panned the same way every time. No `fit (double-click)` line, and no `… ignored` line, between the pinch start and the drag end; each cycle's own double-tap wrote exactly one `fit` line (`emu-3334-fast-1..5.png`) |
| 3.4 Reference graph shown | PASS | Row T0, frames 0 to 12 with reference arcs, and "DPB after #5: 3 frames", not "Index in progress…" (`emu-3334-refgraph.png`) |
| 3.4 two-finger drag scrolls the graph | NOT TESTABLE | The whole 13-frame graph (about 150 px) fits in the 1070 px panel's ±64-frame window, so there is nothing to scroll. A pinch didn't zoom it either; the Reference graph has no zoom (§11.3.11: wheel scrolls), see #1588 (`emu-3334-refgraph-pinch.png`, `emu-3334-refgraph-drag.png`). To re-run with a clip longer than the window: `device-run-3.4-long.md` |

Seen as well: the debug-only native bar still covers the right three bottom tabs (#1567).

The fast variant doesn't show the synthesized double-click on Qt 6.8.3 either (no `… ignored` line). Both #1571 fixes
were in this build, so this run shows that 3.3 now passes. It doesn't tell which of the two fixes made the difference.

**WI-A.453 status:** AT1 (3.1, 3.1b), WI-A.453b AT2 (3.2) and 3.3 pass on the emulator. WI-A.453 stays not Done while
the 3.4 scroll check (with a longer clip) is open, along with Karl's list in the run file (folded Fold, Chromebook mouse
and Back, AltGr).

## Device run of the 3.4 scroll check with a 300-frame clip (main 1b5336c)

The same APK as the 1b5336c run above, on the same emulator, on 2026-12-25, from `device-run-3.4-long.md`. Clip:
corpus `syn_h264_gop60_1080p.mp4` (sha256 matches `tests/corpora/manifest.json`; 300 frames, an IDR every 60).
Two fingers 150 px apart, moved together 400 px in 10 steps, as in the 3.3 run. Edges were read from the IDR nodes'
positions (±2 frames). Screenshots `emu-34long-*.png` and `emu-34long-qml.log` are in the project files.

| Step | Result | Evidence |
| --- | --- | --- |
| Graph shown | PASS, with bug 1 | Left / right edge 0 / ≈80: nodes 12.08 px apart, so about 81 of the window's 129 columns fit in the panel |
| Drag 400 px left, then right | Scroll PASS, selection FAIL | Left edge 0 → 21 → 0. The graph moved about 254 px. Each drag selected the frame under the first finger's down point (#34, #52) |
| Drag right at the start | Clamp PASS | No move. The selection changed again (#34) |
| Drag left until the clamp | Clamp PASS at 171, with bug 1 | Left edge 26, 51, 79, 106, 134, 162, 171, 171, 171 (21 to 28 frames per drag). At the clamp the right edge is ≈251, so frames 252 to 299 were never visible. Each drag changed the selection |
| One-finger tap on a node | Selection PASS, menu FAIL | Frame 222 selected and the Timeline followed, but the tap also opened the graph's context menu |

Also seen: a hover tooltip stayed over the toolbar after each drag.

All of these are #1595, and this PR fixes them. The tool row and the DPB strip are now Flows, so the graph fits its
panel. A node is selected on release, and not when the press moved or a second finger landed. The right-click
TapHandler takes mouse, touchpad and stylus only, and a two-finger tap or a long-press opens the menu on touch. The drag
scrolls one frame per column width. The tooltip hides while a finger is down. Offscreen on Qt 6.8.3, a plain touch tap
opened the menu before the fix, so bug 3 wasn't the injection. The 3.4 scroll check is to run again after this PR merges.

**WI-A.453 status:** not Done. The 3.4 scroll check is owed after this PR, along with Karl's list.

## Emulator runs of #1614 (heads 8ff4d86 and cf1797e)

Two runs on the Mac Mini's arm64 emulator (API 36 phone image, 1080×2400, density 420) on 2026-12-25, from
`device-run-3.4-long.md` with the 300-frame clip, each with the debug APK of the PR head (`adb install -r`; the
native line names the SHA). Touch as in the runs above; long-press = `input swipe x y x y 800`, tap = `input tap`.
Reports `wi-a453-run-1614-result.md` and `wi-a453-run-1614b-result.md`, screenshots `1614-*` and `1614b-*`, in the
project files.

At `8ff4d86` (the #1595 and #1602 fixes):

| Step | Result | Evidence |
| --- | --- | --- |
| 1.3 graph shown | PASS | Edges 0 / 128: nodes 7.43 px apart, so all 129 columns fit (12.08 px before) |
| 2.1–2.3 drag left, right, right at the start | PASS | 48 / 176, back to ≈1, then 0 (clamp). The selection stayed #0: no `frame=` line during any drag |
| 2.4 drag left until it stops | PASS | Left edge 48, 96, 144, 171, 171, 171. At the clamp the right edge is frame 299 |
| 2.5 tap a node | PASS | Frame 253 selected (the Timeline follows), and no context menu opened |
| 2.6.1 long-press a graph node | PASS | Its menu opened ("Copy graph as SVG", "Copy frame list"); the long-press also selected the node |
| 2.6.2 Syntax row: tap, then long-press | PASS | The tap selected `nal_unit` with no menu; the long-press opened the row menu |
| 2.6.3 dock tab: tap, then long-press | PASS | A tap made the Syntax tab current with no Detach / Close menu (also on the current tab); the long-press opened it |

Seen as well: with both first-run banners up, the Syntax panel had no room for rows (#1616); after the long-press, the
wrapped "DPB after #257" strip took the graph's height (#1617, fixed in #1614's third commit).

At `cf1797e` (adds the #1617 fix), only the steps the DPB strip touches:

| Step | Result | Evidence |
| --- | --- | --- |
| 1.3 graph shown | PASS | Edges 0 / 128, frame 0 selected |
| 2.5 tap a node | PASS | Frame 82 selected, no menu |
| 2.5 chip row | PASS | After frame 257 was tapped, its 4-frame DPB stayed on one line and the graph stayed visible. A one-finger swipe scrolled the row to #257 without changing the selection, and tapping a chip selected its frame |
| 2.6.1 long-press a graph node | PASS | The menu opened, and the graph stayed visible with it open |

The debug-only native bar still covers the bottom tabs (#1567).

**WI-A.453 status:** the 3.4 scroll check and the touch context menus pass on the emulator. WI-A.453 stays not Done
while Karl's list in the run file is open (folded Fold, Chromebook mouse and Back, AltGr).
