# WI-1.460 acceptance record

Spec version: 1.0-rc118. WI-1.460 is split (§16.2.6): part a (#1268) is the box tree, part b (#1346) owns
acceptance test 2, part c (#1417) owns acceptance test 1, part d (#1440) and part f carry their own tests (#1433),
part e (#1479) is the Samples tab, and part g is the Edit list tab, split off from e on 2026-12-24 because it needs
`ovt_container_edit_list` from #1320 (WI-4.216b). WI-1.460 is not Done until part g has merged; part g carries no
acceptance test of its own (its automated cases are listed at the end).

## Test 1 (WI-1.460c): `syn_mp4_frag_cmaf`, Fragments lists every `moof` with correct base decode times. PASSED

Date: 2026-12-24. Machine: Mac mini M4 (the project's macOS runner), preset `macos-arm64-release`, build of main
35554e7 (contains #1346 and #1417).

Corpus: `syn_mp4_frag_cmaf` (chapter 14 §14.3.3 recipe 21), generated in the pinned oracle image; its SHA-256
`f54574dae10376b882f989017eb8219437a791a57757e4ff15edf62b108fe76a` matches the manifest. The clip is HEVC (`hvc1`).

A. Automated (`ovt_tests_app_models`, the WI-1.460c acceptance case on the real clip): 20 assertions in 1 test case
passed, and the 6 Container-tabs and Navigate cases passed.

B. Studio on the real display, Container panel, Fragments tab: three rows, `moof` 0/1/2 with sequence numbers 1/2/3,
base decode times 0/20/40 and 20 samples each. Clicking row 2 selects it; after switching to the Boxes tab,
`moof[1]` (offset 177499) is the current row.

## WI-1.460d test d-1: `syn_mp4_cenc`'s Encryption tab equals its `schm`, `tenc` and `pssh` boxes. PASSED

Date: 2026-12-24. Machine: Mac mini M4, preset `macos-arm64-release`, build of main ad3b0219ee8ca6d83d30ef55f75539971972cf83.

Corpus: `syn_mp4_cenc`, generated with `generate.py --only syn_mp4_cenc` in the pinned oracle image: 870,397 bytes,
SHA-256 `a05a3cceda575c3e57b92d86193033efc4a4de461a3dc490e0d324a0e35e6d75`, matching `manifest.json`.

Command: `OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=<scratch corpora> build/macos-arm64-release/app/tests/ovt_tests_app_models
"Container acceptance d-1*"`, exit 0. Output: `All tests passed (18 assertions in 1 test case)`.

## WI-1.460f test f-2: `syn_mp4_broken_stco_beyond_eof` validates to CNT-2007. PASSED

Date: 2026-12-24. Machine: Mac mini M4, preset `macos-arm64-release`, build of 0f962473654f4733eee1dbab8c7ba6468d949e1b
(#1465 head).

Corpus: `syn_mp4_broken_stco_beyond_eof`, generated in the pinned oracle image; SHA-256
`e753223342d2854964bdf098e011728cda54896cfca05182f2aedc42bc7700c8`, matching `manifest.json`.

Command: `OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=<scratch corpora> build/macos-arm64-release/app/tests/ovt_tests_app_models
"Container acceptance f-2: syn_mp4_broken_stco_beyond_eof validates to CNT-2007"`, exit 0. Output: `All tests passed
(4 assertions in 1 test case)`.

## Test 2 (WI-1.460b): clicking `tkhd.duration` highlights the field's bytes in Hex. PASSED

Date: 2026-12-24. Machine and build as for test 1.

A. Automated: `Container field…` and `Container acceptance 2: clicking tkhd.duration highlights the field's bytes in
Hex` passed (2/2); `tst_container.qml`: 5 passed.

B. Studio on the real display with `h264.mp4`: `tkhd` at offset 2036, `duration` = 480 (0.480 s), Bits 224:32. Hex
highlights exactly `00 00 01 E0` at 0x810, and the ribbon reads `moov/trak/tkhd/duration`. Scope Box narrows the
Hex view to 6 rows starting at 0x7F0.

## Part g (WI-1.460g): the Edit list tab. Automated cases, no acceptance test of its own

Date: 2026-12-25. Machine: cloud container (Ubuntu 24.04, GCC 13, Qt 6.4), preset `linux-x64-debug`, on main 1b5336c
(contains #1320, `ovt_container_edit_list`).

Command: `QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_models "[container]"`, exit 0:
24 passed, 3 skipped (corpus files not in the container). The four new cases are `Container Edit list tab: rows
equal ovt_container_edit_list on h264.mp4`, `… an empty edit, then a normal edit that skips samples at both ends`,
`… a track without elst shows the implicit edit over every sample` and `Container Edit list skips: …`.
`ovt_tests_app_qml`: 285 passed, 0 failed, including `tst_container.qml` `test_3c_edit_list_tab`.
