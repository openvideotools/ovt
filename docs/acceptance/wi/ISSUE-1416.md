# Issue #1416 record: Android launch crash fix (#1418), Pixel Fold check

Machine: Pixel Fold, Android device on the Mac Mini's USB (debug APK, no serial recorded). Date: 2026-12-24.
Build: main bcdf4be (contains #1418 and #1410). Command: `adb logcat -s OVT default qml AndroidRuntime`. Steps are
those of Reviewer D's comment on #1418. Full log: `fold-1418-1223-log.txt` in the project files.

**Status: no regression seen on the Fold. #1416 is not closed: the crash still happens on the emulator (see Caveats).**

What the fix is: `MainActivity` no longer restarts on locale, layoutDirection, fontScale, mcc, mnc and colorMode
changes, so Qt 6.8.3's `QtEmbeddedDelegate` cannot be left holding a destroyed Activity (#1416).

| Step | Result |
|---|---|
| 1. Cold start, inner screen open | One `DisplayCaps(...)` line, one "Qt started", one "QML root ready", no `FATAL EXCEPTION`. |
| 2. Fold and unfold, 5 cycles | Same pid, no relaunch, no crash. Four `OVT: configuration changed` lines in the log, all with `colorMode=0xa`. |
| 3. HDR capability change (detach/attach) | **Not exercised.** No `display HDR capability changed` line appeared, so the re-attach path was not run on a device. |
| 4. Force the flip with `cmd display set-user-disabled-hdr-types 1 2 3 4`, then restore | The command changes the setting but not `colorMode` on this phone (still `0xa`), so it cannot trigger step 3. |
| 5. Font scale 1.3 and app language `de` (per-app locale; the system locale can't be set over adb) | Both arrive as `configuration changed` (`fontScale=1.3`, `locales=[de,en_US]`), no relaunch, no crash. Restored afterwards. |

Caveats:

- **The original crash was never reproduced on the Fold.** It was seen on the emulator in CI, during a cold start.
  This record shows that the new code paths don't break the Fold. It doesn't prove the cause.
- **The crash is not fully fixed.** On 2026-12-24 #1454's `android-emulator-smoke` (head 7feb110, which contains
  #1418) crashed with the same `QtDisplayManager.setApplicationDisplayMetrics` NPE. The log shows a relaunch of
  MainActivity with no `OVT: configuration changed` line, so the recreation there is not one of the changes #1418
  covers. Follow-up: issue #1464.
- The harness's `onCreate` counts (7, 7, 6 in steps 2 and 5) are not usable: they are not stable between steps and the
  log has one `Qt started` and one `DisplayCaps` line only. The same pid and the absence of a second start-up are the
  evidence of no relaunch.
