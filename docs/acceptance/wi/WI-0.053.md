# WI-0.053 acceptance record

Spec version: 1.0-rc99. The code was written in a cloud container without Android SDK, NDK or emulator; CI
compiled it and the Mac Mini ran the emulator checks (Results below).

## What was checked in the container

- `gcc -std=c11 -Wall -Wextra -Werror -fsyntax-only -Icore/include android/codecpack/src/main/cpp/stub_plugin.c`
  compiles cleanly (the stub is a plain C plugin against the ABI header only).
- Repository lint and SPDX checks (see the pull request).

## Automated tests (named in the pull request)

| Acceptance test | Test |
| --- | --- |
| 1, signature rule (fake environment) | `PluginStoreTest.codecPackWithOtherKeyIsRejectedWithAnaPlg0003`, `appLibraryDirComesFirstThenMatchingCodecPack` |
| 2, toggle off / on (fake environment) | `PluginStoreTest.userPluginIsNotStagedWhileToggleIsOff`, `userPluginIsCopiedReadOnlyWhileToggleIsOn` |
| 2, toggle off / on (emulator, real `dlopen`) | `PluginStoreInstrumentedTest.userPluginLoadsOnlyWhileToggleIsOn` |

## Emulator procedure (WI-0.053b adds the sibling package and the script)

Run on an `x86_64` API 34 emulator (`adb devices` shows one), from the repository root. Paste command, output, date and
machine below; a skipped instrumented test is not a pass.

```sh
cd android
./gradlew --no-daemon -Povt.abis=arm64-v8a :app:assembleFossDebug :app:assembleFossDebugAndroidTest
./gradlew --no-daemon -Povt.abis=arm64-v8a -Povt.codecPackStub=true :codecpackstub:assembleDebug :codecpackstub:assembleOtherkey
cd ..
APP=$(find android/app/build/outputs/apk/foss/debug -name '*-arm64-v8a-*.apk' | head -n 1)
TEST=$(find android/app/build/outputs/apk/androidTest/foss/debug -name '*.apk' | head -n 1)
tools/android/codecpack_at1.sh --app "$APP" --test "$TEST" --pack android/codecpackstub/build/outputs/apk/debug/codecpackstub-debug.apk --expect same --out /tmp/at1
tools/android/codecpack_at1.sh --app "$APP" --test "$TEST" --pack android/codecpackstub/build/outputs/apk/otherkey/codecpackstub-otherkey.apk --expect different --out /tmp/at1
```

(`x86_64` instead of `arm64-v8a` on an x86_64 emulator.) AT2 on the emulator (real `dlopen`): the stub is found in the
installed same-key sibling package, so install it first; the test skips if it is missing.

```sh
adb uninstall org.openvideotools.studio.debug.codecpack || true   # AT1-different leaves the other-key pack installed
adb install -r android/codecpackstub/build/outputs/apk/debug/codecpackstub-debug.apk
cd android
./gradlew --no-daemon -Povt.abis=arm64-v8a :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.PluginStoreInstrumentedTest
```

## Results

Machine: Mac Mini (Apple silicon), Android emulator AVD `ovt-api36-arm64` (API 36, arm64-v8a, `-gpu host`), SDK cmake
3.30.5. Head: `da401da` (PR #1149). Date: 2026-12-21. Commands as above with `-Povt.abis=arm64-v8a`.

| Check | Result |
| --- | --- |
| `:codecpackstub:assembleDebug :codecpackstub:assembleOtherkey` (`-Povt.codecPackStub=true`) | BUILD SUCCESSFUL |
| AT1, same key (`codecpack_at1.sh --expect same`) | PASS: `OVT_AT1 : same PASS`, exit 0 |
| AT1, different key (`--expect different`) | PASS: `ANA-PLG-0003` "signing certificate differs", exit 0 |
| AT2, `PluginStoreInstrumentedTest.userPluginLoadsOnlyWhileToggleIsOn` | tests=1, failures=0, skipped=0 (0.063 s) |

The first AT2 attempt skipped: AT1-different leaves the other-key pack installed, so `adb install -r` of the same-key
pack failed with `INSTALL_FAILED_UPDATE_INCOMPATIBLE` and the stub was not found. The AT2 steps above now uninstall the
pack first; with that the test ran and passed. Full console output stays in the Mini run log.
