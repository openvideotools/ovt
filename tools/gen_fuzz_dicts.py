#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Generate the libFuzzer dictionaries of core/tests/fuzz/dictionaries/ (chapter 14 §14.6, WI-0.569b).

    python3 -I tools/gen_fuzz_dicts.py            # (re)write every dictionary
    python3 -I tools/gen_fuzz_dicts.py --check    # exit 1 when a committed file differs from the generator

One file per fuzz binary, named ``ovt_fuzz_<target>.dict``: libFuzzer and OSS-Fuzz (``$OUT/<fuzzer>.dict``) find a
dictionary by the binary's name, and a family that shares one dictionary gets one generated copy per target, never a
symlink. The §14.6 table names the content (``isobmff.dict``, ``h264.dict``, ...); TARGETS below maps each content to
the targets of the rows that name it:

* ``isobmff``: every fourcc of the box registry (``core/src/container/isobmff/box_registry.gen.cpp``, generated from
  MP4RA and the MPEG conformance JSON by ``tools/gen_box_registry.py``);
* ``h264``: start codes, the emulation prevention pattern and every NAL header byte (``nal_ref_idc`` x
  ``nal_unit_type``, ITU-T H.264 §7.3.1);
* ``h265``: start codes, the emulation prevention pattern and the two-byte NAL header of every ``nal_unit_type``
  with ``nuh_layer_id`` 0 and ``nuh_temporal_id_plus1`` 1 (ITU-T H.265 §7.3.1.2);
* ``av1``: the OBU header byte of every defined ``obu_type``, with and without ``obu_has_size_field`` and
  ``obu_extension_flag`` (AV1 §5.3.1);
* ``y4m``, ``yuview``, ``json``: short static keyword lists (the Y4M header tags, the YUView CSV directives the
  importer reads, JSON punctuation and literals).

The output is deterministic (sorted, no timestamps).
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "core" / "tests" / "fuzz" / "dictionaries"
REGISTRY = ROOT / "core" / "src" / "container" / "isobmff" / "box_registry.gen.cpp"

# §14.6 dictionary content -> the fuzz targets (ovt_fuzz_<target>) of the rows that name it.
# SPEC-ASSUMPTION(#1497): §14.6 names targets that are not built under those names (fuzz_syntax_h264_nal, ...); each
# row maps to the built targets that exercise its entry point.
TARGETS: dict[str, tuple[str, ...]] = {
    "isobmff": ("container_isobmff",),
    "h264": ("h264_units",),  # fuzz_syntax_h264_nal; the sps/pps/slice/sei row names no dictionary
    "h265": ("h265_units", "h265_ps", "h265_slice", "h265_sei", "h265_aud"),
    "av1": ("av1_obus", "syntax_av1", "syntax_av1_frame_header", "syntax_av1_frame_header2"),
    "y4m": ("y4m",),
    "yuview": ("yuview_csv",),
    "json": ("metrics_jobspec", "normalization_config"),
}

START_CODES = [b"\x00\x00\x01", b"\x00\x00\x00\x01", b"\x00\x00\x03"]
AV1_OBU_TYPES = (1, 2, 3, 4, 5, 6, 7, 8, 15)  # sequence header ... tile list, padding
Y4M = ["YUV4MPEG2 ", "FRAME", "C420", "C420jpeg", "C420paldv", "C420mpeg2", "C422", "C444", "C444alpha", "Cmono"]
Y4M += ["C420p10", "C422p10", "C444p10", "C420p12", "Ip", "It", "Ib", "Im", "A1:1", "A0:0", "F30:1", "F30000:1001"]
Y4M += ["XCOLORRANGE=FULL", "XCOLORRANGE=LIMITED", " W", " H", " F", " I", " A", " C", " X", "\n"]
YUVIEW = ["%;syntax-version;v1.2", "%;seq-specs;", "%;type;", "%;mapColor;", "%;defaultRange;", "%;vectorColor;"]
YUVIEW += [";map", ";range", ";vector", ";lines", ";jet", ";heat", ";hot", ";cool", ";gray", "\n", ";"]
JSON = ["{", "}", "[", "]", ":", ",", '"', "true", "false", "null", "0", "-1", "1e9", "0.5", '""', "\\u0000"]


def registry_fourccs(path: Path = REGISTRY) -> list[bytes]:
    """The distinct fourccs of the generated box registry, as their four bytes (Latin-1, `\\251nam` = A9 6E 61 6D)."""
    text = path.read_text("utf-8")
    out: set[bytes] = set()
    for m in re.finditer(r'^\s*\{"((?:[^"\\]|\\[0-7]{3}|\\.)*)",', text, re.MULTILINE):
        raw = re.sub(r"\\([0-7]{3})", lambda o: chr(int(o.group(1), 8)), m.group(1))
        raw = re.sub(r"\\(.)", r"\1", raw)
        b = raw.encode("latin-1")
        if len(b) == 4:
            out.add(b)
    if not out:
        raise SystemExit(f"{path}: no registry rows found")
    return sorted(out)


def h264_tokens() -> list[bytes]:
    return START_CODES + [bytes([(ref << 5) | t]) for ref in range(4) for t in range(1, 24)]


def h265_tokens() -> list[bytes]:
    return START_CODES + [bytes([t << 1, 0x01]) for t in range(64)]


def av1_tokens() -> list[bytes]:
    return [bytes([(t << 3) | flags]) for t in AV1_OBU_TYPES for flags in (0x00, 0x02, 0x04, 0x06)]


def tokens(content: str) -> list[bytes]:
    if content == "isobmff":
        return registry_fourccs()
    if content == "h264":
        return h264_tokens()
    if content == "h265":
        return h265_tokens()
    if content == "av1":
        return av1_tokens()
    words = {"y4m": Y4M, "yuview": YUVIEW, "json": JSON}[content]
    return [w.encode("utf-8") for w in words]


def escape(token: bytes) -> str:
    """libFuzzer dictionary value: printable ASCII as is, everything else (and `"` and `\\`) as \\xNN."""
    return "".join(chr(c) if 0x20 <= c < 0x7F and c not in (0x22, 0x5C) else f"\\x{c:02X}" for c in token)


def render(content: str, target: str) -> str:
    lines = [
        "# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors",
        "# SPDX-License-Identifier: LGPL-2.1-or-later",
        f"# libFuzzer dictionary of ovt_fuzz_{target} ({content}, chapter 14 §14.6). Generated by",
        "# tools/gen_fuzz_dicts.py: do not edit; fuzz_dicts_check fails when this file differs.",
    ]
    seen: set[bytes] = set()
    n = 0
    for tok in tokens(content):
        if tok in seen or not tok:
            continue
        seen.add(tok)
        lines.append(f'kw{n}="{escape(tok)}"')
        n += 1
    return "\n".join(lines) + "\n"


def expected() -> dict[str, str]:
    return {f"ovt_fuzz_{t}.dict": render(content, t) for content, targets in TARGETS.items() for t in targets}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--check", action="store_true", help="compare instead of writing; exit 1 on a difference")
    ap.add_argument("--out", type=Path, default=OUT_DIR, help="dictionary directory")
    args = ap.parse_args(argv)
    want = expected()
    if args.check:
        have = {p.name for p in args.out.glob("*.dict")} if args.out.is_dir() else set()
        bad = sorted(
            n for n, body in want.items() if not (args.out / n).is_file() or (args.out / n).read_text("utf-8") != body
        )
        stray = sorted(have - set(want))
        for n in bad:
            print(f"{args.out / n}: differs from tools/gen_fuzz_dicts.py (run it to regenerate)", file=sys.stderr)
        for n in stray:
            print(f"{args.out / n}: no target in tools/gen_fuzz_dicts.py TARGETS", file=sys.stderr)
        return 1 if bad or stray else 0
    args.out.mkdir(parents=True, exist_ok=True)
    for name, body in want.items():
        (args.out / name).write_text(body, "utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
