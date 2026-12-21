# WI-1.505 acceptance record

Parts: a (#1176, merged) and b (#1186, merged). Spec version: 1.0-rc103.

AT2 and the in-process form of AT1 are automated tests in `cli/tests/test_index.cpp` (see the PR bodies). This
record covers AT1 on the reference stream, which is not committed: the recipe-27 `syn_h264_1h_1080p` file
(`tools/make_long_stream.sh`), run with `cli/tests/perf/index_1h_1080p.sh` from an optimised build.

## AT1

Given a file indexed once, When run again, Then the second run reads the cache (log line `cache hit`) and is
≥ 5× faster.

Date: 2026-12-21. Head: main ca7a178 (#1176). Machine: Mac Mini, Apple M4 (arm64), `macos-arm64-release`.
The machine was serving three CI runners during the run (not idle). An idle run was tried but the runners never
went idle.

| Measure | Result | Limit |
|---|---|---|
| second run logs `cache hit` | yes | required |
| build (cold, empty cache) | 3106.8 ms | ≤ 3000 ms (§0.7.4, recorded, not gating) |
| cached run | 130.9 ms | ≤ 200 ms (FR-CLI-006) |
| speedup | 23.7× | ≥ 5× (AT1) |

Result: AT1 passed (cache hit, 23.7×). The 3 s cold-build budget was missed by 3.6 % on the loaded machine.
Karl accepted the loaded-machine numbers without an idle rerun (2026-12-21 19:12 UTC, project message
cmsg_01EBZHj6StVj5FRpWPiWj6Wp6L4XY4RrpWMPNFUK7v9fz3: "Let's just accept the busy-machine numbers -- those are
close enough that I'm willing to let it slide.").
