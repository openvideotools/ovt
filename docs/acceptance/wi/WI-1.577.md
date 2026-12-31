# WI-1.577: Android instrumentation smoke (nightly)

Status: part done (emulator job). Device jobs owed.

| AT | State |
|---|---|
| 1. Emulator job, all tests pass, screenshot artefact uploaded | `android-nightly.yml` job `emulator` (SmokeTest + the whole of `instrumented_classes.txt`). Run record: see PR body (first dispatch run). |
| 2. Pixel Tablet: all tests pass, `dataspace=SRGB` | OWED. No self-hosted runner label exists; owner decision. |
| 3. `android-hdr` device, step 5, `dataspace=BT2020_PQ` | OWED. Same. |

Deviations: spec question #2053 (`OVT_OPEN_URI`, `frameReady`, `hexHighlight` do not exist; steps 3b and 4 not automated;
`h264.mp4` from `core/tests/data/container_stream/` instead of recipe 29's multislice MP4). Follow-up #2054.

Device run, for whoever has the device (command, output, date, machine go below):

    ./gradlew -p android :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.SmokeTest
    adb logcat -d -s OVT_HDR
