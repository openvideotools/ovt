# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""WI-4.305 acceptance tests 1 and 2 end to end, through OVT's public C API (record: docs/acceptance/wi/WI-4.305.md).

``manual_at1_cvvdp_cli.py <workdir>`` first makes the clips and the ``cvvdp`` command's scores. This script then
scores the same clips the way ``ovt metrics -m cvvdp`` will (WI-3.530, not built yet): ``libovt_core`` finds the
``cvvdp`` manifest on ``$OVT_SIDECAR_PATH``, decodes and normalises the frames to linear light with OVT's
``pq_1000`` display model, and drives ``python -m ovt_sidecar.cvvdp`` through ``ovt_metrics_job_*``. It prints the
report's ``cvvdp`` result as JSON: the engine string (#1520: it names the display really used, #1514), the
per-frame JOD, the pooled mean and the sequence JOD (`MetricsResult.sequence`, #1394).

``python manual_at_cvvdp_c_api.py <libovt_core.so> <flatc> <workdir>``. Needs ffmpeg and the cvvdp extra in the
running interpreter. Exits 0 only when both clips pass: the sequence JOD within 1e-3 of the command's score that the
first script left in ``<workdir>/cli_reference.json`` (AT1), every frame's map blob ``cvvdp/all/<decode:06>/16`` (AT2),
and an engine that names cvvdp's version and the pq_1000 display (#1514, #1520). SPEC-ASSUMPTION(#1655): the C API
stands in for ``ovt metrics`` (WI-3.530) and the map read-back through ``ovt_metrics_map`` is WI-3.316's. The FFV1 clips are converted to Y4M, which carries no colour description, so the job assumes
BT.2020 PQ limited range (``normalize.colour.assume_unknown_as``).
"""

import ctypes
import json
import os
import subprocess
import sys
import tempfile
from importlib.metadata import version
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]


class Buffer(ctypes.Structure):
    _fields_ = [("data", ctypes.POINTER(ctypes.c_uint8)), ("size", ctypes.c_size_t)]


def load_core(path):
    core = ctypes.CDLL(path)
    core.ovt_metrics_list_descriptors.argtypes = [ctypes.POINTER(Buffer)]
    core.ovt_metrics_job_create.argtypes = [ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    core.ovt_metrics_job_run.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    core.ovt_metrics_job_results.argtypes = [ctypes.c_void_p, ctypes.POINTER(Buffer)]
    core.ovt_metrics_job_release.argtypes = [ctypes.c_void_p]
    core.ovt_buffer_free.argtypes = [ctypes.POINTER(Buffer)]
    core.ovt_last_error.restype = ctypes.c_char_p
    return core


def take(core, buf):
    data = ctypes.string_at(buf.data, buf.size)
    core.ovt_buffer_free(ctypes.byref(buf))
    return data


def check(core, status, what):
    if status != 0:
        raise RuntimeError(f"{what}: status {status}: {core.ovt_last_error().decode(errors='replace')}")


def to_y4m(mkv, y4m):
    cmd = ["ffmpeg", "-v", "error", "-y", "-i", str(mkv), "-pix_fmt", "yuv444p10le", "-strict", "-1", str(y4m)]
    subprocess.run(cmd, check=True)


def report_json(flatc, report, scratch):
    raw = scratch / "report.bin"
    raw.write_bytes(report)
    schema = REPO / "core" / "schema" / "ovt_metrics.fbs"
    cmd = [flatc, "--json", "--strict-json", "--size-prefixed", "--raw-binary", "-I", str(schema.parent)]
    subprocess.run([*cmd, "-o", str(scratch), str(schema), "--", str(raw)], check=True)
    return json.loads((scratch / "report.json").read_text())


def score(core, flatc, clip_dir, scratch):
    ref, dist = scratch / f"{clip_dir.name}-ref.y4m", scratch / f"{clip_dir.name}-test.y4m"
    to_y4m(clip_dir / "ref.mkv", ref)
    to_y4m(clip_dir / "test.mkv", dist)
    spec = {
        "reference": str(ref),
        "distorted": str(dist),
        "metrics": [{"id": "cvvdp", "options": {"device": "cpu"}}],
        "normalize": {
            "colour": {"assume_unknown_as": {"primaries": 9, "transfer": 16, "matrix": 9, "full_range": 0}},
            "display_model": {"preset": "pq_1000"},
        },
    }
    job = ctypes.c_void_p()
    check(core, core.ovt_metrics_job_create(json.dumps(spec).encode(), None, None, ctypes.byref(job)), "create")
    try:
        check(core, core.ovt_metrics_job_run(job, None), "run")
        buf = Buffer()
        check(core, core.ovt_metrics_job_results(job, ctypes.byref(buf)), "results")
        report = take(core, buf)
    finally:
        core.ovt_metrics_job_release(job)
    (result,) = report_json(flatc, report, scratch)["results"]
    sequence = (result.get("sequence") or {}).get("values")
    frames = result["frames"]
    return {
        "clip": clip_dir.name,
        "id": result["descriptor"]["id"],
        "engine": result["engine"],
        "frames_scored": result.get("frames_scored"),
        "per_frame_jod": [round(f["values"][0], 4) for f in frames],
        "maps_ok": len(frames) == 10
        and all(f.get("map_blob_id") == f"cvvdp/all/{f['frame'].get('decode_index', 0):06d}/16" for f in frames),
        "pooled_mean_jod": result["pooled_mean"][0],
        "sequence_jod": sequence[0] if sequence else None,
    }


def verdict(run, reference):
    """AT1 (sequence JOD within 1e-3 of the command), AT2 (every map at B = 16) and the engine (#1514, #1520)."""
    engine_prefix = f"cvvdp {version('cvvdp')} display=pq_1000 ("
    run["cvvdp_command_jod"] = reference
    run["abs_diff"] = abs(run["sequence_jod"] - reference) if run["sequence_jod"] is not None else None
    run["at1_pass"] = run["abs_diff"] is not None and run["abs_diff"] <= 1e-3
    run["at2_pass"] = run["maps_ok"]
    run["engine_ok"] = run["engine"].startswith(engine_prefix)
    return run["at1_pass"] and run["at2_pass"] and run["engine_ok"] and run["frames_scored"] == 10


def main(lib, flatc, workdir):
    with tempfile.TemporaryDirectory(prefix="ovt-at-cvvdp-") as tmp:
        scratch = Path(tmp)
        manifests = scratch / "sidecars"
        manifests.mkdir()
        manifest = json.loads((REPO / "python/ovt_sidecar/manifests/cvvdp.ovt-sidecar.json").read_text())
        manifest["exec"] = [sys.executable, "-m", "ovt_sidecar.cvvdp"]  # this interpreter has the cvvdp extra
        manifest["env"] = {**manifest.get("env", {}), "PYTHONPATH": str(HERE.parent)}  # this checkout's package
        (manifests / "cvvdp.ovt-sidecar.json").write_text(json.dumps(manifest))
        os.environ["OVT_SIDECAR_PATH"] = str(manifests)
        os.environ["XDG_CACHE_HOME"] = str(scratch / "cache")  # the descriptor cache (#1585) stays in the scratch
        core = load_core(lib)
        buf = Buffer()
        check(core, core.ovt_metrics_list_descriptors(ctypes.byref(buf)), "list")
        listed = [d["id"] for d in json.loads(take(core, buf))]
        runs = [score(core, flatc, workdir / f"peak{peak}", scratch) for peak in (900, 4000)]
    references = {r["dir"]: r["cvvdp_command_jod"] for r in json.loads((workdir / "cli_reference.json").read_text())}
    passed = [verdict(r, references[r["clip"]]) for r in runs]
    print(json.dumps({"listed_cvvdp": "cvvdp" in listed, "runs": runs}, indent=1, ensure_ascii=False))
    return 0 if "cvvdp" in listed and all(passed) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2], Path(sys.argv[3])))
