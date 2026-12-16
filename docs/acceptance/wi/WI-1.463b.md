# WI-1.463b acceptance record

Spec version: 1.0-rc90. HDR monitor window (chapter 11 §11.10), split from WI-1.463 (§16.2.6, #702).

## Test 1: View ▸ HDR monitor window opens a second window showing the current frame; `→` updates it within one frame

Automated (Linux CI `gui` job and every platform that builds the PictureHost):

- Following within one frame: `WI-1.463b AT1: the HDR monitor window's host follows the main window's picture within
  one frame` in `app/tests/picture/test_picture_host.cpp` (binary `ovt_tests_app_picture`, xvfb + lavapipe on Linux,
  Metal on macOS). Two `PictureHost` items in two render-controlled windows, each on its own RHI; the monitor's host
  follows the main one (`PictureHost.follow`). A new picture in the main window's host (what a step does) is in the
  monitor's host in the same event-loop turn, and the monitor's next rendered frame shows it: the mirrored ramp is
  bright on the left and dark on the right, and at most 0.1 % of the pixels differ from the main window's frame (±1
  per channel for dithering).
- The window: `HdrMonitor::test_viewMenuOpensSecondWindow` and `HdrMonitor::test_closingTheWindowUnchecks` in
  `app/tests/qml/tst_hdr_monitor.qml` (the checkable View entry opens a second `ApplicationWindow` holding a Picture
  panel bound to the main window's `Selection`, with no Welcome page; closing the window unchecks the entry).
- Following the main window's host: `WI-1.463b AT1 (state): the monitor follows the first main-window Picture host
  alive` in `app/tests/models/test_hdr_monitor_window.cpp`.

**Deferred real-file run** (SPEC-ASSUMPTION(#1079)): no work item feeds decoded frames to the Picture panel yet
(WI-1.456 step 1 names WI-2.171 for it, and the WI-2.171 parts are core and plugin only). Once that feed lands, on any
desktop:

1. Start `ovt-studio` and open `syn_h264_gop60_1080p` (or any corpus stream).
2. View ▸ HDR monitor window. Expected: a second window titled "HDR monitor" shows the frame the main window shows.
3. Press `→` in the main window's Timeline a few times. Expected: the monitor window shows each new frame together
   with the main window (no visible lag of more than one frame).

Record date, machine, commit and observations.

## Test 2: monitor window on an XDR display, main window on an SDR display, `Ctrl+H` in the monitor window

Automated halves:

- Only the focused window's request changes: `WI-1.463b AT2 (state): Ctrl+H in the monitor window toggles only the
  monitor's request` (`ovt_tests_app_models`) and `HdrMonitor::test_ctrlHAppliesToTheFocusedWindow` (`tst_hdr_monitor.qml`):
  the monitor window's Ctrl+H sets `HdrMonitor.hdrOutput`, never `HdrView.hdrOutput`, and is refused while the
  monitor's display is SDR (R-ARCH-2); the main window's Ctrl+H on its SDR display changes nothing.
- Two NATIVE hosts switch independently: `WI-1.463b AT2 (automated half): only the focused monitor window's host goes
  NATIVE` in `app/tests/models/test_native_surface_host.cpp` (`ovt_tests_app_native_host`, test backend): the monitor
  window's host creates its child window on the monitor window and targets ScRgbLinear16F; the main window's host
  stays EMBEDDED and publishes no target change.
- The monitor's display is probed when its window becomes active or changes screen: `WI-1.463b step 2: the monitor's
  display is probed when its window becomes active or changes screen` (`ovt_tests_app_models`).

**Deferred manual record** (needs a macOS XDR display and a second, SDR display, §16.5.3; not held for the PR, per the
coordinator). Steps:

1. `cmake --preset macos-arm64-debug && cmake --build --preset macos-arm64-debug --target ovt_studio`.
2. Start `OVT Studio.app` with the main window on the SDR display and open an HDR file (`syn_h265_main10_pq_hdr`).
3. View ▸ HDR monitor window; drag the new window to the XDR display and click into it.
4. Press `Ctrl+H` with the monitor window focused. Expected: the monitor window's picture is a native child window
   (its surface reports `active_encoding() == ScRgbLinear16F`: the Display Capabilities panel for the monitor window,
   or the stderr log, has no `RND-0002`), while the main window's status bar still reads `SDR`, its toolbar "HDR
   output" button stays unlit, and its picture stays tone-mapped (EMBEDDED, `Srgb8`). The FR-HDR-007 `Tone-mapped`
   badge half of this line is checked once the badge exists (SPEC-ASSUMPTION(#1079): no work item builds it yet).
5. Press `Ctrl+H` again in the monitor window. Expected: it goes back to the SDR texture; the main window is unchanged.
6. Close the monitor window and reopen it from the View menu. Expected: it reappears on the XDR display at the same
   place and size (step 3 of the work item).

Record date, machine (model, macOS version, both displays), commit and the observations of steps 4–6.
