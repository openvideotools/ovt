# WI-1.214 acceptance record

Manual record for AT2 only. AT1 (the `heif_heic_grid` golden compare) and AT3 are automated tests named in the
PR body. AT2 needs the generated corpus file `syn_avif_10bit` and an `ffprobe` on the PATH, so it is skipped on
the CI lanes.

Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2. Preset `macos-arm64-debug`, target `ovt_tests_container`.
ffprobe 8.0.1 (Homebrew FFmpeg, the one on PATH).
Date: 2026-11-30 01:43 UTC. Commit: 73c288ec4a1dcecc3f257cee77419245c36cbc1e (head of PR #914).
Spec version: 1.0-rc61.

## AT2: av1C.high_bitdepth is 1 and ispe matches ffprobe: PASS

Corpus: `syn_avif_10bit` (recipe 70) generated in the pinned oracle image and checked against the manifest
(`--check` exit code 0, sha256 `9c0697066e76632e26d856012b44544ea0c6da0dda3ab62f028377aac28f1bc1`).

```console
$ docker run ... ovt-oracles:local python3 -I tests/corpora/synthetic/generate.py --only syn_avif_10bit --out /corpora --check
generate src_1080p_10bit.y4m
generate syn_avif_10bit
9c0697066e76632e26d856012b44544ea0c6da0dda3ab62f028377aac28f1bc1  syn_avif_10bit
$ OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=<corpus dir> ctest --preset macos-arm64-debug -R 'syn_avif_10bit' --output-on-failure
    Start 284: syn_avif_10bit: av1C.high_bitdepth is 1 and ispe matches ffprobe (AT2)
1/1 Test #284: syn_avif_10bit: av1C.high_bitdepth is 1 and ispe matches ffprobe (AT2) ...   Passed    0.07 sec
100% tests passed out of 1
$ ovt_tests_container "syn_avif_10bit*"
All tests passed (13 assertions in 1 test case)
```
