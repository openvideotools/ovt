# WI-4.213 acceptance record

## AT1 on a real file (`heif_heic_grid`, Nokia `C007.heic`)

Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2. Date: 2026-12-01 07:10 UTC. Commit: c9330f48952262f78440495daffa589d3b56272d
(PR #934). Run by the Mac Mini session; read-only.

```console
$ tools/fetch_corpora.py --cache-dir ~/wi1214/corp --sources heif
  cached      heif_heic_grid   (and the five AVIF entries)
$ cmake --preset macos-arm64-debug && cmake --build --preset macos-arm64-debug --target ovt_tests_container
$ OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=~/wi1214/corp build/macos-arm64-debug/core/tests/container/ovt_tests_container \
    "heif_heic_grid: the Nokia grid image lists a grid over four hvc1 tiles (AT1)"
All tests passed (13 assertions in 1 test case)
```

Full record: `mini-934-wi4213-at1-20261201T071047Z.txt` in the project files.

## Other acceptance lines

AT1 (in-memory grid file) and AT2 (AVIF without `pixi`, CNT-8012) are automated tests named in the PR body.
