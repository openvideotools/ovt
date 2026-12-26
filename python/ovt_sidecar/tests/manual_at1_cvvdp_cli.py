# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""WI-4.305 acceptance tests 1 and 2 at the adapter level (record: docs/acceptance/wi/WI-4.305.md).

Makes two 10-frame BT.2020 PQ clips with a noisy copy each (FFV1, 4:4:4 10-bit), one graded to 900 cd/m² and one
to 4000 cd/m², then for each:

* the ``cvvdp`` command's score: ``cvvdp --test test.mkv --ref ref.mkv -c tests/fixtures --display ovt_pq_1000``,
  the display file carrying pq_1000's photometry and standard_hdr_pq's ambient light and geometry (#1514), computed
  through the same ``predict_video_source`` call the command makes, at full precision;
* the sidecar's score: the frames decoded by ColorVideoVDP's own reader, PQ-decoded to absolute linear light (what
  OVT's ``linear_light`` domain delivers, chapter 9 §9.2.5), sent over the protocol to ``python -m ovt_sidecar.cvvdp``
  with OVT's ``pq_1000`` display model by the test suite's fake host (``test_protocol._cvvdp_score``).

``python manual_at1_cvvdp_cli.py <workdir>`` prints a JSON summary. Needs ``pip install ./python/ovt_sidecar[cvvdp]``
and ffmpeg. Not a pytest module (it is not named test_*): the clip and the CPU run take about half a minute.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
os.environ["PYTHONPATH"] = str(HERE.parent) + os.pathsep + os.environ.get("PYTHONPATH", "")

import pycvvdp  # noqa: E402
import torch  # noqa: E402
from pycvvdp.display_model import pq2lin, vvdp_display_photo_eotf  # noqa: E402
from pycvvdp.video_source_file import video_source_file  # noqa: E402
from test_protocol import _cvvdp_score  # noqa: E402

W, H, F, FPS = 960, 540, 10, 24


def pq(lin):
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    y = (np.clip(lin, 0, 10000) / 10000) ** m1
    return ((c1 + c2 * y) / (1 + c3 * y)) ** m2


def make_clip(path, frames):
    cmd = [
        "ffmpeg",
        "-v",
        "error",
        "-y",
        "-f",
        "rawvideo",
        "-pix_fmt",
        "gbrp16le",
        "-s",
        f"{W}x{H}",
        "-r",
        str(FPS),
        "-i",
        "-",
        "-vf",
        "scale=out_color_matrix=bt2020:out_range=tv,format=yuv444p10le",
        "-c:v",
        "ffv1",
        "-color_primaries",
        "bt2020",
        "-color_trc",
        "smpte2084",
        "-colorspace",
        "bt2020nc",
        "-color_range",
        "tv",
        str(path),
    ]
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    assert p.stdin is not None
    for fr in frames:
        p.stdin.write(fr.tobytes())
    p.stdin.close()
    assert p.wait() == 0


def make_pair(workdir, peak):
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    rng = np.random.default_rng(5)
    ref, test = [], []
    for f in range(F):
        lum = 0.05 * np.exp(np.log(peak / 0.05) * ((xx + 8 * f) % W) / W)  # 0.05 cd/m² to the peak, moving
        ring = 0.5 + 0.5 * np.sin((xx - W / 2) ** 2 / 4000 + (yy - H / 2) ** 2 / 4000 + f * 0.3)
        v = pq(np.stack([lum * (0.6 + 0.4 * ring), lum * (0.8 + 0.2 * (1 - ring)), lum * (0.5 + 0.5 * ring * yy / H)]))
        t = np.clip(v + rng.normal(0, 0.01, v.shape) * (yy / H > 0.3), 0, 1)
        ref.append(np.round(v * 65535).astype("<u2")[[1, 2, 0]])  # gbrp plane order G, B, R
        test.append(np.round(t * 65535).astype("<u2")[[1, 2, 0]])
    make_clip(workdir / "ref.mkv", ref)
    make_clip(workdir / "test.mkv", test)


class _PqDecode(vvdp_display_photo_eotf):
    def forward(self, V):  # absolute linear light: no clip, no black level, no reflection
        return pq2lin(V)


def score(workdir, peak):
    workdir.mkdir(parents=True, exist_ok=True)
    make_pair(workdir, peak)
    test_file, ref_file = str(workdir / "test.mkv"), str(workdir / "ref.mkv")
    fixtures = [str(HERE / "fixtures")]
    cli = pycvvdp.cvvdp(display_name="ovt_pq_1000", config_paths=fixtures, device="cpu", quiet=True)
    with torch.no_grad():
        cli_jod, _ = cli.predict_video_source(
            video_source_file(test_file, ref_file, display_photometry="ovt_pq_1000", config_paths=fixtures)
        )
    vs = video_source_file(
        test_file, ref_file, display_photometry=_PqDecode(10000, source_colorspace="BT.2020-PQ", EOTF="PQ")
    )
    cpu = torch.device("cpu")
    ref_lin = torch.stack([vs.get_reference_frame(f, cpu, "RGB2020")[0, :, 0] for f in range(F)], dim=1)[None]
    test_lin = torch.stack([vs.get_test_frame(f, cpu, "RGB2020")[0, :, 0] for f in range(F)], dim=1)[None]
    peak_nits = float(torch.maximum(ref_lin.max(), test_lin.max()))
    per_frame, maps, seq = _cvvdp_score(f"ovt-at1-{os.getpid()}", ref_lin, test_lin, F)  # asserts exit status 0
    bh, bw = maps[0].shape
    return {
        "dir": workdir.name,
        "clip": f"{F} frames {W}x{H} BT.2020 PQ 4:4:4 10-bit, graded to {peak} cd/m², decoded peak {peak_nits:.1f}",
        "cvvdp_command_jod": float(cli_jod),
        "sidecar_finish_jod": seq,
        "abs_diff": abs(seq - float(cli_jod)),
        "within_1e-3": abs(seq - float(cli_jod)) <= 1e-3,
        "per_frame_jod": [round(v, 4) for v in per_frame],
        "map": {
            "blocks_w": bw,
            "blocks_h": bh,
            "block_size": 16,
            "max": float(max(m.max() for m in maps)),
            "all_finite": bool(all(np.isfinite(m).all() for m in maps)),
        },
    }


def main(workdir):
    runs = [score(workdir / f"peak{peak}", peak) for peak in (900, 4000)]
    print(json.dumps(runs, indent=1))
    (workdir / "cli_reference.json").write_text(json.dumps(runs))  # manual_at_cvvdp_c_api.py's reference scores
    return 0 if all(r["within_1e-3"] for r in runs) else 1


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1] if len(sys.argv) > 1 else "at1-work")))
