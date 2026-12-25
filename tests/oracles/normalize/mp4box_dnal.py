#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""GPAC ``MP4Box -dnal <track> -std`` XML -> ``nal-list`` (chapter 14 §14.4.6, WI-1.571b).

GPAC prints one ``<NALUTrack trackID=.. SampleCount=..>`` element per dumped track: ``<NALUConfig>`` holds the
parameter-set arrays of the decoder configuration record (``<AVCSPSArray location="avcC">``, ``<HEVCVPSArray ...>``
...), ``<NALUSamples>`` one ``<Sample>`` per sample in decode order whose ``<NALU size=.. code=..>`` children are the
sample's NAL units in file order (``size`` without the length prefix, ``code`` = ``nal_unit_type``). The input may
hold several such dumps one after the other (one per track, as ``gen_isobmff.py`` writes them).

Each track becomes one row ``{track, i: -1, nals}`` for the configuration record (when it lists any unit) and one
row ``{track, i, nals: [{type, size}]}`` per sample, ``i`` 0-based. The parameter-set fields GPAC decodes are not
kept: the syntax goldens of chapter 14 §14.4.1 cover them.
"""

from __future__ import annotations

import argparse
import re
import sys
import xml.etree.ElementTree as ET  # noqa: S405 - oracle output of a pinned tool, no entity expansion needed
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import canon  # noqa: E402

# SPEC-ASSUMPTION(#1456): the nal-list family is not in chapter 14 §14.4.0 yet.
XML_DECL_RE = re.compile(r"<\?xml[^>]*\?>")


def nal(element: ET.Element, where: str) -> dict[str, int]:
    code = element.get("code")
    size = element.get("size")
    if code is None or size is None:
        raise canon.NormalizeError(f"{where}: NALU without code or size: {ET.tostring(element)[:120]!r}")
    return {"type": canon.to_int(code, f"{where} code"), "size": canon.to_int(size, f"{where} size")}


def convert(args: argparse.Namespace) -> list[dict[str, Any]]:
    text = XML_DECL_RE.sub("", canon.read_text(args.input))
    try:
        root = ET.fromstring(f"<dnal>{text}</dnal>")  # noqa: S314
    except ET.ParseError as exc:
        raise canon.NormalizeError(f"not -dnal XML: {exc}") from None
    tracks = root.findall("NALUTrack")
    if not tracks:
        raise canon.NormalizeError("no <NALUTrack> element")
    rows: list[dict[str, Any]] = []
    for track in tracks:
        track_id = canon.to_int(track.get("trackID", ""), "NALUTrack trackID")
        where = f"track {track_id}"
        config = track.find("NALUConfig")
        if config is not None:
            units = [nal(e, f"{where} config") for e in config.iter("NALU")]
            if units:
                rows.append({"track": track_id, "i": -1, "nals": units})
        samples = track.find("NALUSamples")
        elements = samples.findall("Sample") if samples is not None else []
        expected = track.get("SampleCount")
        if expected is not None and canon.to_int(expected, f"{where} SampleCount") != len(elements):
            raise canon.NormalizeError(f"{where}: SampleCount={expected} but {len(elements)} <Sample> elements")
        for i, sample in enumerate(elements):
            rows.append(
                {"track": track_id, "i": i, "nals": [nal(e, f"{where} sample {i}") for e in sample.findall("NALU")]}
            )
    return rows


if __name__ == "__main__":
    sys.exit(canon.run("nal-list", __doc__.splitlines()[0], convert))
