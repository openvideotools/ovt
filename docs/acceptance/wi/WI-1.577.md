# WI-1.577: Android instrumentation smoke (nightly)

Status: NOT Done. The emulator job is done. Steps 3b and 4 are WI-1.577b, and the device jobs are WI-1.577c
(needs the owner), per the #2053 ruling. Done when 1.577c lands.

| AT | State |
|---|---|
| 1. Emulator job, all tests pass, screenshot artefact uploaded | `android-nightly.yml` job `emulator` (SmokeTest + the whole of `instrumented_classes.txt`). Run record: see PR body (first dispatch run). |
| 2. Pixel Tablet: all tests pass and the SDR evidence of step 5 holds (#2053): DisplayCaps no HDR type, `hdrCapable` false, no BT2020 line, no RND-0050, no `NATIVE GL:` line | OWED. No self-hosted runner label exists; owner decision. |
| 3. `android-hdr` device, step 5, `dataspace=BT2020_PQ` | OWED. Same. |

Deviations: ruled in #2053.
`h264.mp4` from `core/tests/data/container_stream/` instead of recipe 29's multislice MP4). Follow-up #2054.

Device run, for whoever has the device (command, output, date, machine go below):

    ./gradlew -p android :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.SmokeTest
    adb logcat -d -s OVT_HDR
