# WI-A.460 acceptance record (parts a and b)

Device runs on the Mac Mini, 2026-12-30 (rounds 6 to 8, then the Fold run of the hint-rule classes on main 0444d57), by
the Mini's Remote Control session. Each round applied this
work item's patch stack with `git am` on `858528d6`: the part a commits of PR #1948 (the round 8 stack carries all of
them, including the shell-report fix), with part b (WI-A.460b) on top. Arm64 FOSS debug APKs were built with
`assembleFossDebug` and `assembleFossDebugAndroidTest`, and each class list ran through
`tools/android/instrumented.sh --classes`. `<serial>` stands for a device serial.

- **Pixel Fold**, Android 17 (API 37): unfolded (inner display 2208 × 1840 px, 841 dp wide, the two-pane class) and
  folded (outer display, 411 dp, single pane).
- **Emulator** `ovt-api36-arm64` (API 36) on SwiftShader (`-gpu swiftshader_indirect`, since host GPU mode did not
  boot it). The size was set with `wm size 1080x2400` (540 dp, single pane) and checked again before each class.
  **Results from the emulator that depend on the picture path are not proven on SwiftShader.** That covered AT4's zoom
  case, which opens and decodes a clip; the Fold run below proves it on a real GPU. Layout, insets, keys and
  lifecycle results don't depend on it.

The QML acceptance tests run in CI (`tst_player_shell.qml`, `tst_a11y.qml`); the PR bodies' tables (#1948, #1979)
name them. Part b's AT1 and AT2 are QML tests (`test_stripTapSelectsTheFrame`, `test_transportKeyButtonsMoveAsNavigate`).

## Pixel Fold, unfolded and folded

| Class | Round | Unfolded | Folded |
|---|---|---|---|
| WindowInsetsTest (incl. `playerTopBarKeepsClearOfTheInsetsAndTakesTaps`, `systemBarIconsFollowTheAppTheme`) | 8 | 5/5 pass | 5/5 pass |
| RecreationTest | 6 | 7/7 pass | 7/7 pass |
| HdrSurfaceGeometryTest | 6 | 5/5 pass | 5/5 pass |
| SiblingSurfaceTest | 6 | 3/3 pass | 3/3 pass |

## The hint-rule classes

BackHandlingTest, HardwareKeysTest, WindowResizeTest, StateRestoreTest and PlayerLayoutTest (WI-A.460b) use
`ImmersiveHintRule`. For each test the rule changes the secure setting `immersive_mode_confirmations`, then restores
it, so that Android's one-time "Viewing full screen" hint does not take the key focus.

### Pixel Fold, 2026-12-30, main 0444d57 (the owner's OK for the setting change)

Built from main 0444d57 (parts a and b merged), FOSS debug arm64, installed over the existing app with `install -r`.
Before the run `immersive_mode_confirmations` was present and empty, and no `wm size` override was set. After every
class, and at the end, it read the same (empty), and no size override was left.

| Class | AT | Unfolded | Folded |
|---|---|---|---|
| PlayerLayoutTest (`systemBarsHideWithTheControls`, WI-A.460b AT3) | b3 | 1/1 pass | 1/1 pass |
| HardwareKeysTest (incl. `keymapShortcutsReachQtInThePlayerWithTheControlsHidden`) | keys | 3/3 pass | 3/3 pass |
| BackHandlingTest (incl. `backInThePlayerLayout`) | 5 | 2/2 pass | 2/2 pass |
| WindowResizeTest (incl. `layoutSwitchKeepsTheZoomAndFit` on the Fold's GPU, so the zoom case's picture path is proven here) | 4 | 4/4 pass | 4/4 pass |
| StateRestoreTest `recreationKeepsThePlayerState`, `recreationRestoresFrameAndSelection` | 4, 5 | 2/2 pass | 2/2 pass |

StateRestoreTest's third case, `dontKeepActivitiesBackgroundAndResume` (WI-A.455), was not run: it needs "Don't keep
activities" turned on and a reboot, and it failed at its own precondition check, as designed. It belongs to WI-A.455
and has no player-layout case.

### Emulator, rounds 6 and 7

| Case | AT | Round | Result |
|---|---|---|---|
| `WindowResizeTest#layoutSwitchKeepsTheZoomAndFit` (zoom 2, then fit, kept across panels and back; opens a decoded clip, picture path not proven on SwiftShader) | 4 | 7 | pass |
| `WindowResizeTest`, the other three cases (incl. `crossing1200DpSwitchesThePlayerLayout`) | 4 | 7 | 3/3 pass |
| `StateRestoreTest#recreationKeepsThePlayerState` (run with `adb shell am instrument -w -e class …#recreationKeepsThePlayerState`) | 4, 5 | 7 | pass |
| BackHandlingTest (incl. `backInThePlayerLayout`) | 5 | 6 | 2/2 pass |
| HardwareKeysTest (incl. `keymapShortcutsReachQtInThePlayerWithTheControlsHidden`) | keys | 6 | 3/3 pass |
| PlayerLayoutTest (WI-A.460b AT3, at 540 dp) | b3 | 8 | 1/1 pass |

In round 6, a WindowResizeTest that ran earlier may have reset the window size, so the width that round's
BackHandlingTest and HardwareKeysTest ran at is not certain; the Fold run above settles both. Also on the emulator,
WindowInsetsTest passed 5/5 at 540 dp in round 8. At 1280 dp it passed with its player case skipped, as intended,
because the player applies only below 1200 dp.

## By hand on the Fold

Round 6: a plain launch from the launcher (the player is the default), then `syn_h264_gop60_1080p.mp4`.

- One tap showed the top bar. The debug build's Debug handle sat above the bottom bar with a gap.
- Acceptance test 3, unfolded and folded: with the clip playing and the screen untouched, the controls and the status
  bar were hidden at about 5 s. Paused, after a tap, the controls were still shown at 7 s (unfolded).
- Panels, the View menu, and View ▸ Player layout from the compact Menu switched between the layouts both ways.
- Not done: unfolded landscape, because it needs a rotation setting changed on the Fold.

Round 8, unfolded, in the app's light theme (set with View ▸ Theme, so no device setting changed): the status bar
icons were dark over the panel layout and light over the player.
