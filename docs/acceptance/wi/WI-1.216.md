# WI-1.216 acceptance record

## Owed real-file runs

AT2 (Pixel Motion Photo) and AT3 (iPhone `.mov`) have synthetic in-memory tests that run on every CI platform. Their
real-file halves are `[needs-corpus][slow]` tests (`misc_pixel_motion_photo: ...`, `misc_iphone_hevc_mov: ...` in
`core/tests/container/decoders_uuid_qt_test.cpp`). Both corpus entries are `manual_download` maintainer captures with no
files in the manifest yet, so the tests skip everywhere (checked 2026-11-29 on the Mac Mini: not present).

Owed once the captures are placed in the corpus cache: run
`ovt_tests_container "[needs-corpus][uuid],[needs-corpus][qt]"` and record the command, output, date and machine here.

## AT1: `syn_mp4_piff` (recipe 69)

- Date: 2026-11-30 00:06 UTC. Head: 09702cd (PR #910). Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2, preset
  `macos-arm64-debug`.
- Corpus: generated in the pinned oracle image with `generate.py --only syn_mp4_piff --check` (rc 0), SHA-256
  `7de7797a62464b7914b26f92c46ba476145fab8ca6831fd0518a204e8a17a033`, equal to the manifest.
- Command: `OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=~/wi1216/corp ctest --preset macos-arm64-debug -R syn_mp4_piff
  --output-on-failure`.
- Result: `syn_mp4_piff: the PIFF uuid nodes carry their descriptions and CNT-6010` Passed 1/1 (2 assertions).
  Full log: `mini-910-wi1216-at1-20261130T000636Z.txt` (project files).
- Rerun at b09f723 (2026-11-30 00:07 UTC, same machine and corpus) after the test was strengthened (no Error
  diagnostics on any PIFF node, `default_IV_size` in {8, 16}, KID text, `sample_count > 0`): Passed 1/1 under
  `OVT_REQUIRE_CORPORA=1`, 31 assertions. Log: `mini-910-wi1216-at1-rerun-20261130T000750Z.txt` (project files).
