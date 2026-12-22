# WI-1.125 acceptance record

Spec version: 1.0-rc100. Part a (AT2 to AT4, automated) merged as #717. This record covers acceptance test 1 for part b
(#735). That test is hardware-bound: hosted CI does not run `bench_index` on the corpus file.

## Acceptance test 1: one hour of 1080p H.264, wall time and memory

- **Benchmark:** `bench_index_h264_1h_1080p` in WI-1.573b's `bench_index` (#1050; it is the only benchmark of that
  name, per the coordinator ruling of 2026-12-13). Memory is measured as peak RSS (owner ruling, 2026-12-03).
  On 2026-12-21 the owner raised the RSS target from 200 MB to 350 MB and the wall-time budget from 2000 ms to
  3000 ms (spec 1.0-rc100).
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

- **Wall time:** median 2022 ms (max 2210 ms) against the budget of 3000 ms (owner's decision 2026-12-21, spec
  1.0-rc100, chapter 14 §14.9.3; it was 2000 ms). Result: **PASS**.
- **Peak RSS:** median 329 MB (max 341 MB) against the target of 350 MB (owner, 2026-12-21; it was 200 MB).
  Result: **PASS**. The peak physical footprint is 189 MB. On macOS, `ru_maxrss` also counts freed malloc memory
  that the kernel has not reclaimed yet.

### Earlier runs on the same machine (for comparison)

| commit | change | wall median (ms) | max RSS median (MB) | footprint median (MB) | load (1-min) |
|---|---|---|---|---|---|
| ff501cc | before the pread change | 2860 | 535 | 129 | 106 to 155 |
| ff501cc + recycling A/B | pread block recycling (first version) | 2241 | 314 | 187 | 106 to 155 |
| ff501cc + mmap A/B | mmap allocator for the index buffer (not adopted) | 2696 | 498 | 138 | 106 to 155 |
