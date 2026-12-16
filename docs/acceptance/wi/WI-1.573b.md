# WI-1.573b acceptance record

`bench_index_h264_1h_1080p`, `bench_index_h265_10min_1080p` and `bench_index_av1_10min_1080p` live in
`tests/perf/core/bench_index.cpp` (binary `bench_index`). The budgets are the §14.9.3 rows already in
`tests/perf/budgets.json`.

## Status

**The M1/Mac Mini budget run is owed** (acceptance tests 1 and 2): it needs the generated corpus files
`syn_h264_1h_1080p`, `syn_h265_10min_1080p` and `syn_av1_10min_1080p` (recipe 27, `local_only`), which the cloud
session cannot produce. Until the run is recorded below, WI-1.573b and therefore WI-1.573 are not Done.

Command for the Mini (release preset, corpora in `$OVT_CORPORA_DIR`, `OVT_REQUIRE_CORPORA=1` so a missing file fails):

```sh
OVT_REQUIRE_CORPORA=1 tools/perf_run.py --hardware m1-air-8gb   # then tools/perf_compare.py
```

## What was run so far (harness check only, not a budget input)

Linux x86-64 container, debug build, no corpus file: the H.264 benchmark runs on its generated stand-in (an MP4 of
108 000 one-slice 1080p samples with a real SPS/PPS and valid slice headers, IDR every 30th frame; `corpus=0`) and
the index has 108 000 frames. The H.265 and AV1 benchmarks have no stand-in and report SKIPPED without their corpus
file (an error under `OVT_REQUIRE_CORPORA=1`).

```console
$ OVT_PERF_MIN_TIME=0.01 OVT_PERF_REPETITIONS=2 build/linux-x64-debug/tests/perf/core/bench_index
bench_index_h264_1h_1080p/...repeats:2_median   2417 ms   corpus=0 frames=108k
bench_index_h265_10min_1080p/...                SKIPPED: corpus entry syn_h265_10min_1080p not fetched
bench_index_av1_10min_1080p/...                 SKIPPED: corpus entry syn_av1_10min_1080p not fetched
```

(Debug build; the number says nothing about the 2 000 ms budget on M1 in a release build.)

## Mini record

Pending: the run above is not yet recorded.
