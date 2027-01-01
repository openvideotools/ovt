# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""`ovt metrics` (chapter 12 §12.2.9, WI-3.530 part a) run through the built executable.

Run by CTest as `cli_metrics` (labels fast;cli) with $OVT_CLI = the built `ovt`. Every input is a small synthetic
Y4M written by the test (96×64, 8-bit 4:2:0, 6 frames), so nothing needs a corpus:
  AT2  --fail-below vmaf=99 on a visibly distorted pair exits 8
  AT3  one missing distorted among two exits 9 and result[1].status == "IO" (#2110 result shape)
  AT5  the WI-4.304c fake sidecar installed as manifest `fake_mse`: per-frame values equal psnr's mse_y, and
       `ovt metrics --list` names it
plus the #2110 json/fb/csv shapes, usage errors and determinism.

Standard library only (Python 3.11+).
"""

from __future__ import annotations

import csv
import io
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

OVT = os.environ.get("OVT_CLI", "")
ROOT = Path(__file__).resolve().parents[2]
SIDECAR_FAKE = ROOT / "core" / "tests" / "metrics" / "sidecar_fake.py"
W, H, FRAMES = 96, 64, 6


def write_y4m(path: Path, noise_seed: int | None, frames: int = FRAMES) -> None:
    """Luma from a per-frame pattern; `noise_seed` adds ±4 noise (None = the clean reference)."""
    out = bytearray(f"YUV4MPEG2 W{W} H{H} F25:1 Ip A1:1 C420jpeg\n".encode())
    noise = random.Random(noise_seed)
    for n in range(frames):
        pattern = random.Random(n)
        luma = bytearray(pattern.randrange(256) for _ in range(W * H))
        if noise_seed is not None:
            for i, v in enumerate(luma):
                luma[i] = (v + noise.randrange(9) - 4) % 256
        out += b"FRAME\n" + luma + bytes([128]) * (W * H // 2)
    path.write_bytes(bytes(out))


class MetricsCli(unittest.TestCase):
    tmp: tempfile.TemporaryDirectory[str]
    dir: Path

    @classmethod
    def setUpClass(cls) -> None:
        if not OVT:
            raise unittest.SkipTest("OVT_CLI is not set")
        cls.tmp = tempfile.TemporaryDirectory(prefix="ovt-metrics-")
        cls.dir = Path(cls.tmp.name)
        write_y4m(cls.dir / "ref.y4m", None)
        write_y4m(cls.dir / "dist.y4m", 1)
        write_y4m(cls.dir / "dist2.y4m", 2)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def ovt(self, *args: str, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[bytes]:
        full = {**os.environ, "OVT_LOG_LEVEL": "error", **(env or {})}
        return subprocess.run(
            [OVT, "metrics", "--no-cache", *args], cwd=self.dir, capture_output=True, timeout=300, env=full, check=False
        )

    def ovt_json(self, *args: str, env: dict[str, str] | None = None) -> tuple[int, dict]:
        p = self.ovt(*args, "-f", "json", env=env)
        return p.returncode, json.loads(p.stdout)

    def metric_ids(self) -> list[str]:
        code, doc = self.ovt_json("--list")
        self.assertEqual(code, 0)
        return [m["id"] for m in doc["result"]]

    # ---- the acceptance tests --------------------------------------------------------------------------------

    def test_at2_fail_below_exits_8(self) -> None:
        self.assertIn("vmaf", self.metric_ids())  # libvmaf is a required dependency: AT2 never skips
        p = self.ovt(
            "-r", "ref.y4m", "-d", "dist.y4m", "-m", "vmaf", "--align", "none", "--fail-below", "vmaf=99", "-f", "text"
        )
        self.assertEqual(p.returncode, 8, p.stderr.decode())
        self.assertIn(b"CLI-0015", p.stderr)
        self.assertIn(b"threshold not met: vmaf pooled mean", p.stderr)
        p = self.ovt("-r", "ref.y4m", "-d", "dist.y4m", "-m", "vmaf", "--align", "none", "--fail-below", "vmaf=1")
        self.assertEqual(p.returncode, 0, p.stderr.decode())

    def test_at3_missing_distorted_is_partial(self) -> None:
        code, doc = self.ovt_json("-r", "ref.y4m", "-d", "dist.y4m", "-d", "missing.y4m", "-m", "psnr")
        self.assertEqual(code, 9)
        self.assertEqual(doc["status"], "PARTIAL")
        self.assertEqual([r["distorted"] for r in doc["result"]], ["dist.y4m", "missing.y4m"])
        self.assertEqual(doc["result"][0]["status"], "OK")
        self.assertEqual(doc["result"][1]["status"], "IO")
        self.assertNotIn("report", doc["result"][1])
        codes = [d["code"] for d in doc["diagnostics"]]
        self.assertIn("CLI-0009", codes)
        self.assertIn("CLI-0005", codes)
        self.assertEqual(doc["input"]["path"], "ref.y4m")
        code, doc = self.ovt_json("-r", "ref.y4m", "-d", "dist.y4m", "-d", "missing.y4m", "--fail-below", "psnr=99")
        self.assertEqual(code, 9)  # exit 9 wins over 8; the CLI-0015 diagnostic is still written (#2110)
        self.assertIn("CLI-0015", [d["code"] for d in doc["diagnostics"]])

    def test_at5_sidecar_fake_mse(self) -> None:
        manifests = self.dir / "sidecars"
        manifests.mkdir(exist_ok=True)
        manifest = {
            "schema": 1,
            "id": "fake_mse",
            "exec": [sys.executable, "-I", str(SIDECAR_FAKE), "mse"],
            "handshake_timeout_s": 30,
            "frame_timeout_s": 30,
        }
        (manifests / "fake.ovt-sidecar.json").write_text(json.dumps(manifest))
        env = {"OVT_SIDECAR_PATH": str(manifests)}
        code, doc = self.ovt_json("--list", env=env)
        self.assertEqual(code, 0)
        self.assertIn("fake_mse", [m["id"] for m in doc["result"]])
        code, doc = self.ovt_json("-r", "ref.y4m", "-d", "dist.y4m", "-m", "fake_mse", "-m", "psnr", env=env)
        self.assertEqual(code, 0, doc["diagnostics"])
        results = {r["descriptor"]["id"]: r for r in doc["result"][0]["report"]["results"]}
        mse_y = results["psnr"]["descriptor"]["outputs"].index("mse_y")
        fake = [f["values"][0] for f in results["fake_mse"]["frames"]]
        want = [f["values"][mse_y] for f in results["psnr"]["frames"]]
        self.assertEqual(len(fake), FRAMES)
        for got, exp in zip(fake, want, strict=True):
            self.assertAlmostEqual(got, exp, places=9)

    # ---- the #2110 output shapes ------------------------------------------------------------------------------

    def test_json_report_is_the_export_document(self) -> None:
        code, doc = self.ovt_json("-r", "ref.y4m", "-d", "dist.y4m", "-d", "dist2.y4m", "-m", "psnr", "-m", "ssim")
        self.assertEqual(code, 0)
        self.assertEqual(doc["command"], "metrics")
        self.assertEqual(len(doc["result"]), 2)
        for entry, name in zip(doc["result"], ("dist.y4m", "dist2.y4m"), strict=True):
            report = entry["report"]
            self.assertEqual(report["ovt_metrics"], 1)
            self.assertEqual(report["spec"]["distorted"], [name])  # the JobSpec as given, nothing added (#1621)
            self.assertEqual([r["descriptor"]["id"] for r in report["results"]], ["psnr", "ssim"])
            self.assertEqual(report["distorted_name"], name)

    def test_raw_format_reads_headerless_yuv(self) -> None:
        for name in ("ref", "dist"):  # the same samples without the Y4M headers
            frames = (self.dir / f"{name}.y4m").read_bytes().split(b"FRAME\n")[1:]
            (self.dir / f"{name}.yuv").write_bytes(b"".join(frames))
        y4m = self.ovt("-r", "ref.y4m", "-d", "dist.y4m", "-m", "psnr", "-f", "csv")
        raw = self.ovt("-r", "ref.yuv", "-d", "dist.yuv", "-m", "psnr", "--raw-format", f"{W}x{H}:yuv420p", "-f", "csv")
        self.assertEqual(raw.returncode, 0, raw.stderr.decode())
        self.assertEqual(raw.stdout.replace(b"dist.yuv", b"dist.y4m"), y4m.stdout)

    def test_fb_has_one_record_per_successful_distorted(self) -> None:
        out = self.dir / "o.fb"
        dists = ("-d", "dist.y4m", "-d", "missing.y4m", "-d", "dist2.y4m")
        p = self.ovt("-r", "ref.y4m", *dists, "-m", "psnr", "-f", "fb", "-o", str(out))
        self.assertEqual(p.returncode, 9)
        data = out.read_bytes()
        self.assertEqual(data[:8], b"OVTFBS\x01\x00")
        ids, pos = [], 8
        while pos < len(data):
            (size,) = struct.unpack_from("<I", data, pos)
            ids.append(data[pos + 8 : pos + 12])
            pos += 4 + size
        self.assertEqual(ids, [b"OVTE", b"OVTR", b"OVTR"])

    def test_csv_chapter12_layout(self) -> None:
        p = self.ovt("-r", "ref.y4m", "-d", "dist.y4m", "-m", "psnr", "--pool", "mean,min", "-f", "csv")
        self.assertEqual(p.returncode, 0, p.stderr.decode())
        rows = list(csv.reader(io.StringIO(p.stdout.decode())))
        self.assertEqual(rows[0], ["distorted", "metric", "model", "display_index", "plane", "value"])
        body = rows[1:]
        frames = [r for r in body if r[3].isdigit()]
        outputs = sorted({r[4] for r in frames})
        self.assertIn("y", outputs)
        self.assertIn("mse_y", outputs)
        self.assertEqual(sorted({int(r[3]) for r in frames}), list(range(FRAMES)))
        kinds = [r[3] for r in body]
        last_frame = max(i for i, k in enumerate(kinds) if k.isdigit())
        first_pooled = kinds.index("pooled_mean")
        self.assertLess(last_frame, first_pooled)  # frames, then pooled rows, then the sequence values
        self.assertIn("pooled_min", kinds)
        self.assertGreater(kinds.index("sequence"), first_pooled)
        self.assertTrue(all(r[0] == "dist.y4m" and r[1] == "psnr" and r[2] == "" for r in body))

    # ---- usage errors and determinism --------------------------------------------------------------------------

    def test_usage_errors(self) -> None:
        cases = [
            (("-r", "ref.y4m", "-d", "dist.y4m", "-m", "no_such_metric"), b"no_such_metric"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "-f", "vmaf-json"), b"CLI-0006"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "--vmaf-json", "x.json"), b"CLI-0006"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "--fail-below", "vmaf"), b"--fail-below"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "-m", "psnr", "--fail-below", "ssim=0.5"), b"not requested"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "-m", "vmaf", "--fail-below", "vmaf.typo=93"), b"no output 'typo'"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "--opt", "psnr.x"), b"--opt"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "--frames", "1,3"), b"--frames"),
            (("-r", "ref.y4m", "-d", "dist.y4m", "--model", "path=/m.json"), b"--model"),
            (("-d", "dist.y4m", "-m", "psnr"), b"--reference"),
        ]
        for args, needle in cases:
            with self.subTest(args=args):
                p = self.ovt(*args)
                self.assertEqual(p.returncode, 2, p.stderr.decode())
                self.assertIn(needle, p.stderr)

    def test_json_is_deterministic(self) -> None:
        args = ("-r", "ref.y4m", "-d", "dist.y4m", "-m", "psnr", "-m", "ssim", "-f", "json", "--threads", "3")
        a, b = self.ovt(*args), self.ovt(*args)
        self.assertEqual(a.returncode, 0)
        self.assertEqual(a.stdout, b.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
