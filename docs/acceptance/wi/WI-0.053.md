# WI-0.053 acceptance record

Spec version: 1.0-rc95. Author's machine: cloud container (no Android SDK, NDK or emulator), so no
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

## Manual records still owed (emulator)

Run on the `x86_64` API 34 emulator with `-Povt.codecPack=true -Povt.codecPackStub=true`:

1. `./gradlew :app:connectedFossDebugAndroidTest --tests '*PluginStoreInstrumentedTest'`; paste the result here.
2. Acceptance test 1, same key: build and install the sibling package `org.openvideotools.studio.debug.codecpack`
   signed with the debug key, start the app, run `adb logcat -d -s OVT | grep "plugin path added"` (the codec pack
   directory must be listed after the app's own).
3. Acceptance test 1, different key: install the same package signed with another key, start the app, and run
   `adb logcat -d -s OVT | grep ANA-PLG-0003` (one line; the pack's directory must not be listed).

Command, output, date and machine to be filled in by whoever runs it.

A skipped instrumented test (the stub is missing, which means the build lacked `-Povt.codecPackStub=true`) is not a pass.
CI runs `:app:testFossDebugUnitTest` and compiles `PluginStoreInstrumentedTest` in the `android-build` job.
