# WI-2.489 acceptance record

Status: **part A pass; part B (rendered A/B overlay pair, manual pan check B7) owed**. Part a (`DualViewController`,
PR #1122) and part b (panes, padlock row, `PictureDecodeFeed.fileId`, interaction script, PR #1157) cover FR-GUI-021
together; the rendered pair needs someone at the Mac Mini's screen.

## Part A: automated, on the Mac Mini

Machine / date / commit: Apple M4 Mac Mini, macOS 15.8.2, 2026-12-21, #1157 head d1ec9c4 (debug, Qt 6.8.3,
`-DOVT_ENABLE_TEST_IPC=ON`).

```sh
<build>/app/tests/ovt_tests_app_models "[dual]"
QT_QPA_PLATFORM=offscreen python3 -m pytest app/tests/scripts/test_dual_view.py -v -rs \
  --ovt-studio "<build>/app/OVT Studio.app/Contents/MacOS/OVT Studio"
```

Output: `[dual]`: 13 cases, 112 assertions, all passed, 0 skipped. pytest: 3 passed (Split compare then Ctrl+D gives
Single and a disabled combo; zoom follows the lock; arrangement toggle), 0 skipped, 9.46 s.

A first run without `QT_QPA_PLATFORM=offscreen` failed all three: on a cocoa session over ssh the window never becomes
active, so no window shortcut fires. `conftest.py` now defaults to offscreen on every platform.

## Part B: manual, owed

See `/mnt/project-files/wi-2.489/at2-mini-run.md` part B (steps 1-7 and B7). Record the screenshot, the output and the date
here when done.
