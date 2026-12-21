# WI-0.053 acceptance record

Spec version: 1.0-rc98. Author's machine: cloud container (no Android SDK, NDK or emulator), so no
Kotlin or JNI code was compiled or run there; CI and the Mac Mini do that.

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

## Manual records still owed (emulator; WI-0.053b adds the sibling package and the script)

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
adb install -r android/codecpackstub/build/outputs/apk/debug/codecpackstub-debug.apk
cd android
./gradlew --no-daemon -Povt.abis=arm64-v8a :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.PluginStoreInstrumentedTest
```

Results (command, output, date, machine): to be filled in by whoever runs it.
