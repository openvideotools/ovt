# WI-1.125 acceptance record

Spec version: 1.0-rc98. Part a (AT2 to AT4, automated) merged as #717. This record covers acceptance test 1 for part b
(#735). That test is hardware-bound: hosted CI does not run `bench_index` on the corpus file.

## Acceptance test 1: one hour of 1080p H.264, wall time and memory

- **Benchmark:** `bench_index_h264_1h_1080p` in WI-1.573b's `bench_index` (#1050; it is the only benchmark of that
  name, per the coordinator ruling of 2026-12-13). Memory is measured as peak RSS (owner ruling, 2026-12-03).
- **Input:** `syn_h264_1h_1080p` (recipe 27, `tools/make_long_stream.sh`), 108 000 frames, about 2.5 GB, corpus
  file (`corpus=1`, `OVT_REQUIRE_CORPORA=1`).
- **Machine:** Mac Mini runner, Apple M4 (arm64), macOS 15, preset `macos-arm64-release`.
- **Command:** 5 fresh processes, each
  `OVT_REQUIRE_CORPORA=1 OVT_PERF_REPETITIONS=1 /usr/bin/time -l bench_index --benchmark_filter='^bench_index_h264_1h_1080p'`.

### 2026-12-21, commit a8a0473 (pread block buffers recycled through a pool)

Load: 1-minute 17 to 23, 5-minute 41 to 53 (moderate; the runner also hosts CI jobs).

| rep | wall (ms) | max RSS (MB) |
|---|---|---|
| 1 | 2210 | 325 |
| 2 | 2076 | 329 |
| 3 | 1884 | 341 |
| 4 | 1880 | 313 |
| 5 | 2022 | 339 |

Peak physical footprint (`time -l`): median 189 MB.

- **Wall time:** median 2022 ms against a budget of 2000 ms (CI: 2500 ms). The two quietest reps took 1880 to 1884
  ms. Result: **at budget**, within load noise. The CI limit passes.
- **Peak RSS:** median 329 MB against a budget of 200 MB. Result: **FAIL** under the peak-RSS measure. The peak
  physical footprint (189 MB) is within budget. On macOS, `ru_maxrss` also counts freed malloc memory that the
  kernel has not reclaimed yet. Whether AT1 is met is with the owner: either a ruling on which measure applies
  (physical footprint, or peak RSS on Linux), or an AT1 exception.

### Earlier runs on the same machine (for comparison)

| commit | change | wall median (ms) | max RSS median (MB) | footprint median (MB) | load (1-min) |
|---|---|---|---|---|---|
| ff501cc | before the pread change | 2860 | 535 | 129 | 106 to 155 |
| ff501cc + recycling A/B | pread block recycling (first version) | 2241 | 314 | 187 | 106 to 155 |
| ff501cc + mmap A/B | mmap allocator for the index buffer (not adopted) | 2696 | 498 | 138 | 106 to 155 |
