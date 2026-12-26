# WI-4.305 record: ColorVideoVDP sidecar against the `cvvdp` command

Machine: Claude Code cloud container, Ubuntu 24.04.5 LTS, x86_64, 4 vCPU, no GPU (ColorVideoVDP on the CPU).
Date: 2026-12-25. Software: cvvdp 0.5.8, PyTorch 2.16.0, NumPy 2.5.5, Python 3.13, FFmpeg 6.1.1.
Base: main 223b627 (adapter level); main f51a278 with WI-4.304c (#1594) and WI-4.305b (end to end).

**Status: AT1 and AT2 pass, at the adapter level and end to end through OVT's public C API.** `ovt metrics -m
cvvdp` (WI-3.530) does not exist yet, so the end-to-end run goes through `ovt_metrics_job_*`, the API that command
will call (#1513, WI-4.304c). Reading the maps back through `ovt_metrics_map` waits for WI-3.316.

Command:

```sh
python3 -m pip install "./python/ovt_sidecar[cvvdp]"
python3 python/ovt_sidecar/tests/manual_at1_cvvdp_cli.py /tmp/at1e    # JSON summary; exits 0 when both pass
cvvdp --test /tmp/at1e/peak900/test.mkv --ref /tmp/at1e/peak900/ref.mkv \
      -c python/ovt_sidecar/tests/fixtures --display ovt_pq_1000 --device cpu -q   # cross-check: 9.6894
```

The script makes two 10-frame BT.2020 PQ clips, one graded to 900 cd/m² and one to 4000 cd/m². Each has a
noisy copy, and all are FFV1 files, 4:4:4 10-bit, 960×540 at 24 fps. For each clip it computes two scores:

- **The reference score.** This is the `cvvdp` command's computation (`predict_video_source`) with the display
  file `tests/fixtures/display_models.json`, entry `ovt_pq_1000`. The entry carries pq_1000's photometry (PQ,
  peak 1000 cd/m², black 0.005 cd/m²) plus `standard_hdr_pq`'s ambient light and geometry, as #1514 rules.
- **The sidecar's score.** ColorVideoVDP's reader decodes the same frames, and the script PQ-decodes them to
  absolute linear light. Then the test suite's fake host sends them over the protocol to
  `python -m ovt_sidecar.cvvdp`, with display model `pq_1000`.

| Clip | Decoded peak | Command (reference) | Sidecar `finish` | Difference | AT1 (≤ 1e-3) |
|---|---|---|---|---|---|
| graded to 900 cd/m² | 1246.1 cd/m² | 9.689362 (`cvvdp` prints 9.6894) | 9.689337 | 2.5e-5 | pass |
| graded to 4000 cd/m² | 5621.1 cd/m² | 9.656698 (`cvvdp` prints 9.6567) | 9.656674 | 2.4e-5 | pass |

**AT2 (the map at B = 16).** Every `score` reply named the map object it was given. The maps are 60 × 34 blocks
of 16 × 16 px, all finite, with a maximum of 0.0773 for the 900 cd/m² clip and 0.1323 for the 4000 cd/m² clip.
The sidecar's stderr carried `cvvdp display=pq_1000 (peak 1000 cd/m², black 0.005 cd/m², contrast 200000:1,
ambient+geometry from standard_hdr_pq)`, which the script asserts.

A second run (`/tmp/at1f`) gave the same numbers to the last digit. It exited 0 and left no `/dev/shm/ovt-*`
object behind.

Where the remaining 2.5e-5 comes from: in the command, ColorVideoVDP's PQ path adds the display's black level
(1000/200000 = 0.005 cd/m²) on top of the clipped signal. In the sidecar's photometric input mode, the black
level is only a floor. The automated case `test_cvvdp_sequence_jod_equals_cvvdp` compares the two at identical
photometry, and they are bit-identical.

Caveats of the adapter-level run (the end-to-end section below lifts the first two):

- `ovt metrics` is not in this run (#1513). The frames reach the sidecar from a fake host that does what
  `SidecarHost` does, not from OVT's normaliser, so both sides use ColorVideoVDP's own YUV→RGB conversion.
- Storing the map as a `MapBlob` belongs to WI-4.304c, and reading it through `ovt_metrics_map` to WI-3.316.
- Not run on macOS with MPS or on CUDA. The adapter steps one frame at a time, as ColorVideoVDP does on the CPU
  and MPS. On CUDA, `predict_video_source` batches frames instead, and that path was not compared.

## End to end through the C API (WI-4.304c, #1513)

Command, after the adapter-level script has made the clips in `/tmp/at1h`:

```sh
python3 python/ovt_sidecar/tests/manual_at_cvvdp_c_api.py build/linux-x64-debug/core/libovt_core.so "$(command -v flatc)" /tmp/at1h
```

The script converts each FFV1 pair to Y4M (`yuv444p10le`). It then writes the shipped `cvvdp` manifest into a
scratch `$OVT_SIDECAR_PATH`, with `exec` pointing at the running interpreter. A scratch `$XDG_CACHE_HOME` keeps the
descriptor cache out of the home directory. Through `libovt_core`, it calls `ovt_metrics_list_descriptors`, then
`ovt_metrics_job_create` / `_run` / `_results`. Each job has `metrics: [{"id": "cvvdp", "options": {"device": "cpu"}}]`,
`normalize.display_model.preset = "pq_1000"` and `normalize.colour.assume_unknown_as` = BT.2020 / PQ / BT.2020 NCL /
limited, because Y4M carries no colour description. OVT's own decoder and normaliser make the linear-light frames
here, not ColorVideoVDP's reader. `flatc` turns the size-prefixed `OVTR` report into JSON.

- `cvvdp` is listed before any job runs (no handshake on listing, #1585).
- `MetricsResult.engine` is `cvvdp 0.5.8 display=pq_1000 (peak 1000 cd/m², black 0.005 cd/m², contrast 200000:1,
  ambient+geometry from standard_hdr_pq)`: the effective display, as #1514 asks, through the configure reply's
  `engine` (#1520).
- `frames_scored = 10` for both clips. Every frame has a map blob `cvvdp/all/<decode:06>/16` (AT2: block size 16).

| Clip | `cvvdp` command | `MetricsResult.sequence` through the C API | Difference | AT1 (≤ 1e-3) |
|---|---|---|---|---|
| graded to 900 cd/m² | 9.689362 | 9.689336 | 2.6e-5 | pass |
| graded to 4000 cd/m² | 9.656698 | 9.656672 | 2.6e-5 | pass |

The difference is the adapter level's black-level term (see above). OVT's decoder and normaliser make the frames
here, yet the sequence JOD matches the adapter level's `finish` to 1e-6.

| Clip | Per-frame JOD through the C API (10 frames) | Same as the adapter level? | Pooled mean |
|---|---|---|---|
| graded to 900 cd/m² | 9.5001 9.5586 9.6454 9.7707 9.7500 9.7608 9.7734 9.7737 9.7702 9.7716 | yes, all 10 to 4 decimals | 9.707454 |
| graded to 4000 cd/m² | 9.4898 9.5506 9.6412 9.7709 9.6903 9.6979 9.7175 9.7063 9.7144 9.6986 | yes, all 10 to 4 decimals | 9.667768 |

The script's exit status is the pass line. It exits 0 only when, for both clips:

- the sequence JOD is within 1e-3 of the command's score, read from `cli_reference.json`, which the adapter-level
  script writes into the work directory;
- every frame's `map_blob_id` is `cvvdp/all/<decode:06>/16`;
- the engine starts with `cvvdp <installed version> display=pq_1000 (`.

Two runs gave byte-identical JSON. Both exited 0 and left no `/dev/shm/ovt-*` object behind. The maps are stored as
`MapBlob`s and covered at the MetricJob level by WI-4.304c's `test_metrics_sidecar_job.cpp`; reading them back
through `ovt_metrics_map` waits for WI-3.316.

`SPEC-ASSUMPTION(#1655)`: C ruled (comment 8082099182) that this C API run stands in for `ovt metrics -m cvvdp`. The
CLI's own check moves to WI-3.530 as a new acceptance line: the same sequence JOD within 1e-6. The `ovt_metrics_map`
read-back moves to WI-3.316. Issue #1655 proposes the three WI edits.

Caveat: this end-to-end run is Linux on the CPU only. AT1 also names MPS on macOS, and that was not run, either here or
at the adapter level. On CUDA, `predict_video_source` batches frames, a path that was not compared.
