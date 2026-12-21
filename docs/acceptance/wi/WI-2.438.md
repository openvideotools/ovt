# WI-2.438 acceptance record

Overlay performance benchmarks (`bench_overlay_*`) and budget enforcement.

Machine: Mac mini (Apple M4, `Mac16,10`), macOS 15.8.2, AppleClang 17.0.0.17000604, MoltenVK 1.2.11, preset
`macos-arm64-release`. The Mini stands in for `m1-air-8gb` (coordinator ruling 2026-12-20; there is no M1 Air
runner), so the budgets are read with `--budget-key m1-air-8gb`.
Date: 2026-12-21. Spec version: 1.0-rc103. Commit: main `ef9b3bc` (the benchmark code of PR #1112, #1142 and the
tools fix of #1171 is all on it or in the PR that carries this record).

Fixtures (sha256, from the oracle image): `fa_4k_dense.bin` 9ea1544a…3a1f, `synthetic_8k_mv.fb` d1360c83…3f9c.

**Load.** The machine was not idle: the 5-minute load average was 24 to 27 (three CI runners were busy). The owner
accepted these loaded numbers instead of an idle rerun (see "Owner decision" below). An earlier run at head `4ad2d55` (5-min load 22.6) gave `bench_overlay_build` 12.006 ms and
`bench_overlay_build_grid` 15.49 ms; the benchmark baselines were changed after it (pass 74), so the run on `ef9b3bc`
below is the record.

## Test 1: `bench_overlay_4k_mv_arrows` and `bench_overlay_build` on `fa_4k_dense.bin`

```console
$ python3 -I tools/perf_run.py --build-dir build/macos-arm64-release --filter '^bench_overlay'
$ python3 -I tools/perf_compare.py <results dir> --budgets tests/perf/budgets.json --budget-key m1-air-8gb
```

(`--budget-key` alone checks nothing; since #1171 it is a usage error without `--budgets`.) Median of 5 repetitions:

| Benchmark | Result | Budget | Verdict |
|---|---|---|---|
| `bench_overlay_build` (time minus the `layers = 0` build of the same frame, grid tree and selection rects excluded) | 9.449 ms (mean 9.565, sd 0.445) | ≤ 12 ms | pass |
| `bench_overlay_build_grid` (grid tree plus selection rects, empty `FrameAnalysis` subtracted; `empty_build_ms` 0.003) | 12.275 ms (mean 12.580, sd 1.242) | ≤ 15.5 ms (= 12.275 × 1.25 rounded up to 0.5 ms; row added with this record) | pass |
| `bench_overlay_4k_mv_arrows` | p50 9.117 ms, p95 17.711 ms, p99 32.558 ms | p95 ≤ 16 ms | **over by 1.7 ms (11 %)** |

`gpu_time=null` on every row (`pl_timer` timestamps are hidden, #304); the frame time includes the GPU.

Result: `bench_overlay_build` and `bench_overlay_build_grid` pass; `bench_overlay_4k_mv_arrows` misses its p95 budget
on a loaded machine. See "Owner decision".

## Test 2: `synthetic_8k_mv.fb` at a 4K viewport (R-8K-1)

- Automated: `render_test_8k_budget: culled MV instances at a 4K viewport stay within 48 MB (R-8K-1, AT2)`
  (fast lane, CPU only; passes on hosted Linux CI).
- On the Mini: `bench_overlay_8k_culled` 18.192 ms; 1 182 368 of 2 073 600 instances survive the cull, which is about
  37.9 MB of instance textures (≤ 48 MB).

Result: pass.

## Owner decision

Karl, 2026-12-21 (message `cmsg_01EBZHj6StVj5FRpWPiWj6Wp6L4XY4RrpWMPNFUK7v9fz3`): "Let's just accept the busy-machine
numbers -- those are close enough that I'm willing to let it slide."

This accepts the loaded run in place of an idle rerun, including the 17.7 ms `bench_overlay_4k_mv_arrows` p95. It is an
exception for this record, not a budget change: `tests/perf/budgets.json` keeps p95 ≤ 16 ms, so the nightly
reference-hardware run can still report it. Worth rechecking when the Mini is idle.
