# WI-A.452c acceptance record: Container as JSON through a SAF write descriptor

Date: 2026-12-30. Machine: Mac Mini (Apple silicon), Android emulator `ovt-api36-arm64` (API 36, SwiftShader), `wm size
2560x1600`. Base: main f642b77 + the WI-A.452c patch (v3). Run report: `wi-A.452c-mini-result-v3.md` in the project files.

## AT1: bytes through SAF equal the desktop export

File: `syn_h264_gop60_1080p.mp4` (6 867 071 bytes), opened on the emulator with:

```sh
adb -s emulator-5554 shell am start -a android.intent.action.VIEW \
  -d content://media/external/file/33 -t video/mp4 --grant-read-uri-permission \
  -n org.openvideotools.studio.debug/org.openvideotools.studio.MainActivity
```

1. Device: File ▸ Export ▸ Container as JSON…; the picker suggested
   `syn_h264_gop60_1080p_container.json` in Downloads; SAVE.
   `adb -s emulator-5554 pull /sdcard/Download/syn_h264_gop60_1080p_container.json dev_container_v3.json`
   gave 908 442 bytes.
2. Desktop reference: `ctree_json syn_h264_gop60_1080p.mp4 host_container.json` (a 20-line C helper making the desktop export's
   calls: `ovt_container_tree()` → `ovt_fb_to_json(…, "ContainerTree", pretty=1)`, macOS libovt_core fe66a85; no
   container or schema change between fe66a85 and f642b77) gave 908 442 bytes.
3. `cmp dev_container_v3.json host_container.json` → no output, exit 0. `shasum -a 256` of both:
   `18a1c1bbf8da31b971427311592ffc07e518e790065bc67bfe9c0dbc33a4c5a0`.

Result: pass. Also: `SafFlowsTest` 11 tests pass; under File ▸ Export only Container as JSON… is enabled
(spec #1964).

Not recorded: the "Exported container JSON" status note was not seen in screenshots 1 s and 7 s after SAVE (#1962).
