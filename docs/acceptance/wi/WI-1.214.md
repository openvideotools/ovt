# WI-1.214 acceptance record

AT2 (manual; skipped on CI lanes): Mac Mini, Apple M4, macOS 15.8.2, preset `macos-arm64-debug`, ffprobe 8.0.1.
Date 2026-11-30 01:43 UTC, commit 73c288ec4a1dcecc3f257cee77419245c36cbc1e, spec 1.0-rc61. Result: PASS.

```console
$ python3 -I tests/corpora/synthetic/generate.py --only syn_avif_10bit --out /corpora --check   # pinned oracle image
9c0697066e76632e26d856012b44544ea0c6da0dda3ab62f028377aac28f1bc1  syn_avif_10bit   (matches the manifest, rc 0)
$ OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=<dir> ctest --preset macos-arm64-debug -R syn_avif_10bit
1/1 Test #284: syn_avif_10bit: av1C.high_bitdepth is 1 and ispe matches ffprobe (AT2) ...   Passed
$ ovt_tests_container "syn_avif_10bit*"
All tests passed (13 assertions in 1 test case)
```
