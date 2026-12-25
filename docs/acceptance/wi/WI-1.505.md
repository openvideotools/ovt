# WI-1.505 acceptance record

Parts: a (#1176, merged) and b (#1186, merged). Spec version: 1.0-rc104.

AT2 and the in-process form of AT1 are automated tests in `cli/tests/test_index.cpp` (see the PR bodies). This
record covers AT1 on the reference stream, which is not committed: the recipe-27 `syn_h264_1h_1080p` file
(`tools/make_long_stream.sh`), run with `cli/tests/perf/index_1h_1080p.sh` from an optimised build.

## AT1

Given a file indexed once, When run again, Then the second run reads the cache (log line `cache hit`) and is
≥ 5× faster.

Commit: main ca7a17868b8301485bd7b5738f89d6e2f2e4f999 (#1176). Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2.
Started 2026-12-21T16:04:01Z. The machine was serving three busy CI runners (load averages 84.99 60.20 61.06 at the
start, 84.75 60.56 61.19 at the end); an idle run was tried but the runners never went idle.

This run predates #1186, so the script did not yet name the stream by its corpus-relative path (the path below is
replaced by `<corpora>`) and did not yet fail on a missing stream under `OVT_REQUIRE_CORPORA=1` (the stream was
present, so that made no difference here).

```console
$ cmake --preset macos-arm64-release -DOVT_BUILD_CLI=ON
$ cmake --build --preset macos-arm64-release --target ovt_cli
$ OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 sh cli/tests/perf/index_1h_1080p.sh \
    build/macos-arm64-release/cli/ovt "$OVT_CORPORA_DIR"
file:   <corpora>/syn_h264_1h_1080p/syn_h264_1h_1080p.264
host:   Darwin 24.6.0 arm64
date:   2026-12-21T16:04:05Z
summary: codec H264  frames 108000 (I 1800 / P 45000 / B 61200)  shown 108000  RAPs 1800  GOP 60/60/60
summary: bytes  I 91.2 MB (4%)  P 1.2 GB (49%)  B 1.2 GB (47%)  total 2.5 GB  avg 22.9 kB/frame
summary: temporal layers 1  max temporal_id 0  fields no  diagnostics 0
build:  3106.8 ms (budget 3000)
cached: 130.9 ms (budget 200)
speedup: 23.7x (needs >= 5)
FAIL: build over 3 s
$ echo $?
1
```

| Measure | Result | Limit |
|---|---|---|
| second run logs `cache hit` | yes (the script checks it before printing) | required |
| build (cold, empty cache) | 3106.8 ms | ≤ 3000 ms (§0.7.4, recorded, not gating) |
| cached run | 130.9 ms | ≤ 200 ms (FR-CLI-006) |
| speedup | 23.7× | ≥ 5× (AT1) |

Result: AT1 passed (cache hit, 23.7×). The script exited 1 only because the 3 s cold-build budget was missed by
3.6 % on the loaded machine. Karl accepted the loaded-machine numbers without an idle rerun (2026-12-21 19:12 UTC,
project message cmsg_01EBZHj6StVj5FRpWPiWj6Wp6L4XY4RrpWMPNFUK7v9fz3: "Let's just accept the busy-machine numbers --
those are close enough that I'm willing to let it slide.").
