# WI-4.213 acceptance record

AT1 on the real file `heif_heic_grid` (Nokia `C007.heic`). Mac Mini, Apple M4, macOS 15.8.2, 2026-12-01 07:10 UTC,
PR #934 at c9330f48952262f78440495daffa589d3b56272d.
Full record: `mini-934-wi4213-at1-20261201T071047Z.txt` (project files).

```console
$ OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=~/wi1214/corp build/macos-arm64-debug/core/tests/container/ovt_tests_container \
    "heif_heic_grid: the Nokia grid image lists a grid over four hvc1 tiles (AT1)"
All tests passed (13 assertions in 1 test case)
```

AT1 (in-memory grid) and AT2 (AVIF without `pixi`, CNT-8012) are automated tests named in the PR body.
