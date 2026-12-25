# Sidecar metrics

This is the WI-4.305 developer guide to the sidecar protocol of chapter 9 §9.7. A sidecar is a research
metric that OVT runs as a child process. It talks JSON Lines and reads frames from POSIX shared memory,
which keeps Python, PyTorch, Octave and their licences out of `libovt-core`. The host is
`core/src/metrics/sidecar/` (WI-4.304). The reference Python package is `python/ovt_sidecar/` (wheel
`ovt-sidecar`, GPL-3.0-or-later).

## Running the ColorVideoVDP sidecar

```sh
python3 -m pip install "./python/ovt_sidecar[cvvdp]"   # cvvdp 0.5.8 (MIT) and PyTorch
export OVT_SIDECAR_PATH=$PWD/python/ovt_sidecar/manifests   # or install to <prefix>/share/ovt/sidecars/
```

Licences: `[cvvdp]` installs ColorVideoVDP (MIT) and PyTorch (Apache-2.0, BSD and other permissive licences)
from PyPI on the user's machine. On Linux the default PyTorch wheel pulls NVIDIA's CUDA libraries (`nvidia-*`
packages, NVIDIA's proprietary licence). A CPU-only PyTorch installed first avoids them:
`python3 -m pip install torch --index-url https://download.pytorch.org/whl/cpu`. OVT bundles none of these.

The host reads `cvvdp.ovt-sidecar.json` and starts `python3 -m ovt_sidecar.cvvdp` with the restricted
environment of §9.7.1, so the `python3` on `PATH` must have `ovt-sidecar` installed. A virtual environment works
when its `bin/` comes first on `PATH`, or with `PYTHONPATH`, because `PYTHON*` variables reach the child.
`python3 -m pytest python/ovt_sidecar/tests` runs the protocol tests; the ColorVideoVDP case skips without it.

Scoring through `ovt metrics -m cvvdp` needs the job to register discovered sidecars as metric ids. That
belongs to the metric job's scoring loop, not to this package (see the WI-4.305 PR, spec question #1513).

## Writing an adapter

Subclass `ovt_sidecar.base.SidecarMetric` and hand it to `ovt_sidecar.run()`:

| Method | When | Returns |
|---|---|---|
| `load()` | once, before the handshake; `run()` sends `{"status":"loading"}` every 5 s meanwhile | — |
| `descriptor()` | handshake | the `MetricDescriptor` as JSON (FlatBuffer field names: `id`, `kind`, `domain`, `outputs`, …) |
| `capabilities()` | handshake | `{"shm":["posix"],"domains":[…],"map":bool}`; `max_width`/`max_height` optional |
| `configure(msg)` | the host's `configure` | raise `ConfigureError(code, message)` to refuse; the host fails the metric with `OVT_E_PLUGIN` |
| `score(ref, dist)` | every frame pair, in display order; `self.current` is the `score` message | `(values, map)`: a list of floats (NaN allowed) and a `(blocks_h, blocks_w)` float32 array or `None` |
| `finish()` | once at the end | the sequence-level values, or `None` |

`ref` and `dist` are `ovt_sidecar.FrameView` objects. `planes[i]` is a NumPy array copied out of the host's
object, and `rgb()` stacks three planes as CHW float32. An exception in `score()` becomes that frame's
`{"error":…}` reply. The host records NaN and a `VQ-SIDE-0005` warning, and the third error in a row fails
the metric (`VQ-SIDE-0006`, #1351).

Rules that the helpers already enforce, and that an adapter must not undo:

* **stdout belongs to the protocol.** `run()` moves file descriptor 1 to stderr before `load()`, so `print()`
  and library progress bars reach the OVT log. Any non-JSON line on the real stdout fails the metric
  (`VQ-SIDE-0003`).
* **Never unlink host objects.** Frames are opened read-only and the map read-write. The host creates and
  unlinks them all (§9.7.4). `multiprocessing.shared_memory` is not used, because its resource tracker
  unlinks segments at exit.
* **The map** is `ceil(W/16) × ceil(H/16)` float32 blocks, row-major from the top-left block, with no header.
  The reply's `"map"` field repeats the URL the host sent, or is `null` (#1351).
* **NaN** goes out as JSON `null`, because JSON has no NaN.

## Frame layout

Every frame object starts with the 64-byte `ovt_ShmFrameHeader` of §9.7.3. Byte 60 is `chroma_format`
(#1351: 0 4:0:0, 1 4:2:0, 2 4:2:2, 3 4:4:4). Plane offsets and strides are in bytes. Linear-light frames
are three float32 planes R, G, B in absolute cd/m², in the reference's primaries (`geometry.color.primaries`).
Code-value frames are uint8 or uint16 (little-endian) by `bit_depth`, with chroma subsampled by
`chroma_format`.

## ColorVideoVDP adapter

`ovt_sidecar/cvvdp/` drives ColorVideoVDP's own frame loop (`read_block_of_frames`, then
`process_block_of_frames`) one frame per `score`. It does what `cvvdp.predict_video_source` does with one
frame per block (CPU and MPS) and `temp_padding = "replicate"`, the defaults of the `cvvdp` command. Because
it relies on those internals, `cvvdp` is pinned to 0.5.8. `test_cvvdp_sequence_jod_equals_cvvdp` checks every
upgrade.

| Output | Value |
|---|---|
| `score` reply | the frame's JOD: channel and band pooling of that frame only, no pooling over time |
| `score` map | the frame's `raw` heat map (`1 − JOD/10` per pixel), averaged over 16 × 16 blocks; `heatmap: false` turns it off |
| `finish` reply | the sequence JOD, pooled over all frames as ColorVideoVDP pools a video; one frame is scored as an image |

**Display model.** OVT's display model is the single source of truth (§9.7.5). The adapter sets
ColorVideoVDP's photometry to photometric input (`EOTF = "linear"`), so ColorVideoVDP applies no EOTF of its
own. Peak and black are OVT's `peak_nits` and `black_nits`, with black at least 0.005 cd/m², the floor that
ColorVideoVDP's PQ path clips to. The viewing geometry and the ambient light come from a ColorVideoVDP
display, chosen per OVT preset. The `display` option can pick another ColorVideoVDP display for those two, but it
never changes peak, black or EOTF (#1514). Other photometry needs another OVT display model:

| OVT preset | ColorVideoVDP display |
|---|---|
| `pq_1000`, `pq_4000`, `pq_10000` | `standard_hdr_pq` |
| `hlg_1000` | `standard_hdr_hlg` |
| `bt1886_100` | `standard_4k` |
| `custom` | by EOTF: PQ `standard_hdr_pq`, HLG `standard_hdr_hlg`, else `standard_4k` |

The adapter logs the effective display with its numbers, for example `cvvdp display=pq_1000 (peak 1000 cd/m²,
black 0.005 cd/m², contrast 200000:1, ambient+geometry from standard_hdr_pq)`. Which result field carries it is
open (#1514).

Other options: `heatmap` (default true) and `device` (`auto`, `cpu`, `mps`, `cuda`). Frames must arrive in
display order, because the temporal filters depend on the order. A frame out of order is a frame error.
