# WI-1.239 acceptance record

Machine: cloud container (Linux x86_64, Ubuntu 24.04, GCC 13, `linux-x64-debug` with system dependencies and Google
Benchmark 1.8.3). Date: 2026-11-29. Spec version: see the PR body.

Both acceptance lines judge a median against a budget on the `m1-air-8gb` reference (chapter 14 §14.9.2) and, for
test 1, on the corpus file `syn_h264_1h_1080p.mp4` (recipe 27, `local_only`). Neither exists in this container, so the
budget verdicts are owed to the first `perf-nightly` run on that runner (the workflow stays off until the runner is
registered, `OVT_PERF_RUNNERS`). What this record shows is that the four benchmarks build, run through the harness
(`tools/perf_run.py`), emit the metric each budget row names, and fall back to a generated stand-in of the same shape
when the corpus file is absent.

| Benchmark | Budget row (`tests/perf/budgets.json`) | Metric emitted | Added by |
| --- | --- | --- | --- |
| `bench_container_open_moov_1h` | `real_time_ms <= 150` | `real_time_ms` | WI-1.204 (already on `main`) |
| `bench_container_sample_table_1h` | `real_time_ms <= 200` | `real_time_ms` | WI-1.218b (already on `main`) |
| `bench_container_fragments_3600` | `real_time_ms <= 500` | `real_time_ms` | this WI |
| `bench_demux_packets_1h` | `packets_per_s >= 50000` | counter `packets_per_s` | this WI |

The recipes `syn_mp4_frag_3600` (31) and `syn_heif_1000items` (32) and the container budget rows were already in
`tests/corpora/synthetic/recipes.json` and `tests/perf/budgets.json`, so this WI changes neither.

## Test 2: `bench_container_fragments_3600` on `syn_mp4_frag_3600`

Stand-in file: `ftyp`, `moov` with `mvex/trex`, 3 600 `moof` + `mdat` pairs of 30 samples (the timeline FlatBuffer is
705 784 bytes, i.e. all 3 600 fragments were built).

```console
$ python3 -I tools/perf_run.py --build-dir <build> --filter '^bench_(container_fragments_3600|demux_packets_1h)$' \
    --hardware-id m1-air-8gb --min-time 0.05 --repetitions 3 --compare
perf_compare: m1-air-8gb: 2 benchmarks, 2 budget limits checked, 0 over budget, 0 regressions
```

Debug build, container CPU, stand-in input: median 104 ms (budget 500 ms on the reference, release build, corpus file).

## Test 1: `bench_demux_packets_1h` on `syn_h264_1h_1080p.mp4`

Stand-in file: one `avc1` track of 108 000 samples of 1 000 bytes, sparse `mdat`. The benchmark reads 108 000 packets
per iteration (counter `packets=108k`); debug build median several hundred thousand packets/s (budget 50 000 on the reference).
The stand-in's zero-filled samples are not decodable, which only matters to the stream probe (its log is silenced); a
corpus run is what the budget is judged on.

## Reference record (owed)

The `m1-air-8gb` medians on the corpus files (`corpus=1`) are to be added here after the first `perf-nightly` run on the
reference runner. WI-1.239 is not Done until they are.
