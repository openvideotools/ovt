#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""``hm_cu_dump`` JSON -> ``block-grid`` (chapter 14 §14.4.4, WI-0.555).

``hm_cu_dump`` (WI-0.563) walks every CTU's ``TComDataCU`` after each picture and prints, per 4x4 unit in
raster order, the raw HM getter values: ``{"frames": [{"poc", "w4", "h4", "log2_ctu_size",
"cells": {"<getter>": [int per cell]}}]}`` (getter keys as in ``hm_grid_map.json``, one list per
component/list, e.g. ``getMv_L0_x``, ``getCbf_Cb``). This script applies the §14.4.4 mapping to the OVT
``CellGrid`` fields ``pred, qp, intra_mode_y, intra_mode_c, mv0_x, mv0_y, mv1_x, mv1_y, ref0, ref1,
tx_log2_w, tx_log2_h, cbf``:

* ``pred`` (``PredKind``): ``getIPCMFlag`` -> PCM 5, ``getSkipFlag`` -> Skip 3, ``MODE_INTRA`` (1) ->
  Intra 1, ``MODE_INTER`` (0) -> Inter 2.
* ``intra_mode_y`` = ``getIntraDir`` luma (identity) for intra cells, -1 otherwise. ``intra_mode_c`` = ``getIntraDir``
  chroma likewise, except for 4:2:2 frames (``chroma_format`` 2): chapter 06 §6.2 defines it as ``IntraPredModeC``
  after the 4:2:2 mode mapping of H.265 Table 8-3, so the value goes through ``TABLE_8_3`` and a derived-mode value
  (``DM_CHROMA_IDX`` 36, which HM stores raw) is first resolved to the luma mode at the origin of its CU (WI-4.596,
  #1247). Other chroma formats keep the raw value, 36 included; a consumer resolves it.
* MVs ×4 (1/4 -> 1/16 luma sample), 0 where the list is unused; ``ref0/ref1`` = HM ``refIdx`` (-1 none).
  The comparer maps OVT's ``ref0`` through ``FrameAnalysis.refs[i].name == "L0[refIdx]"``.
* ``tx_log2_w = tx_log2_h = log2_ctu_size − getDepth − getTransformIdx`` (square HEVC transforms).
* ``cbf`` = ``getCbf_Y | getCbf_Cb << 1 | getCbf_Cr << 2`` (each 0/1 at the TU leaf).

Frames keep the dump's order (decode order); ``frame`` is the 0-based position.

``--syntax`` (WI-2.165) emits instead the prediction-unit syntax as signalled, for the libde265 patch-0002 fields
(chapter 07 §7.6.2): ``inter`` (1 for inter and skip cells), ``merge_flag``, ``merge_idx``, ``inter_dir``
(``getInterDir``: 1 L0, 2 L1, 3 both), ``ref_idx_l0/l1``, ``mvp_l0/l1`` (``getMVPIdx``), ``mvd_l0_x`` ...
``mvd_l1_y`` (``getMvd``, quarter samples as signalled, not ×4), plus ``cbf`` as above and
``transform_skip_y``. Every PU field is -1 on cells that are not inter, so the file compresses well; the comparer
reads them at each prediction unit's origin.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import canon  # noqa: E402

# SPEC-ASSUMPTION(#93): hm_cu_dump prints raw getter values; the HM -> CellGrid mapping lives here.
# SPEC-ASSUMPTION(#1247): intra_mode_c of a 4:2:2 frame goes through Table 8-3 (Reviewer D's ruling); the chapter 14
# §14.4.4 row says so once the spec pass lands.
MODE_INTRA = 1
DM_CHROMA_IDX = 36  # HM's marker for "chroma mode derived from luma", stored raw by getIntraDir
CHROMA_FORMAT_422 = 2
# H.265 Table 8-3 (ChromaArrayType = 2): modeIdc -> IntraPredModeC, for modeIdc 0..34. Not taken from HM or from the
# plugin. Checked against two independent decoders' tables, read from the shipped binaries (FFmpeg 6.1.1 libavcodec
# `tab_mode_idx`, libde265 1.0.14), which agree with each other, and with the plugin (HM-18's
# `g_chroma422IntraAngleMappingTable`) on the entries that Sony_2 exercises; the first draft of this table had 11 -> 11 and 14 -> 16 (#1247).
TABLE_8_3 = (0, 1, 2, 2, 2, 2, 3, 5, 7, 8, 10, 12, 13, 15, 17, 18, 19, 20, 21, 22, 23, 23, 24, 24, 25, 25, 26, 27, 27, 28, 28, 29, 29, 30, 31)  # fmt: skip


def chroma_mode_422(chroma: int, luma_at_cu_origin: int, index: int) -> int:
    """IntraPredModeC of one intra cell of a 4:2:2 frame (Table 8-3), resolving DM_CHROMA_IDX through the luma mode."""
    mode_idc = luma_at_cu_origin if chroma == DM_CHROMA_IDX else chroma
    if not 0 <= mode_idc < len(TABLE_8_3):
        raise canon.NormalizeError(f"cell {index}: chroma intra mode {chroma} (luma {luma_at_cu_origin}) is not 0..34")
    return TABLE_8_3[mode_idc]


def convert_frame(index: int, src: dict[str, Any], hm_map: dict[str, Any]) -> dict[str, Any]:
    try:
        w4, h4, log2_ctu, cells = src["w4"], src["h4"], src["log2_ctu_size"], src["cells"]
    except KeyError as exc:
        raise canon.NormalizeError(f"frame {index}: missing key {exc}") from exc
    allowed = set(hm_map["copy"]) | set(hm_map["mv_quarter"]) | set(hm_map["derived_from"]) | set(hm_map["ignored"])
    unknown = set(cells) - allowed
    if unknown:
        raise canon.NormalizeError(f"frame {index}: getters not in hm_grid_map.json: {sorted(unknown)}")
    missing = (set(allowed) - set(hm_map["ignored"])) - set(cells)
    if missing:
        raise canon.NormalizeError(f"frame {index}: missing getters {sorted(missing)}")
    n = w4 * h4
    for key, values in cells.items():
        if len(values) != n:
            raise canon.NormalizeError(f"frame {index}: {key} has {len(values)} cells, expected {n}")

    def col(key: str) -> list[int]:
        return [int(v) for v in cells[key]]

    fields: dict[str, list[int]] = {out: col(key) for key, out in hm_map["copy"].items()}
    for key, (out, ref) in hm_map["mv_quarter"].items():
        fields[out] = [4 * v if r >= 0 else 0 for v, r in zip(col(key), col(ref))]
    pred = []
    for mode, skip, pcm in zip(col("getPredictionMode"), col("getSkipFlag"), col("getIPCMFlag")):
        pred.append(5 if pcm else 3 if skip else 1 if mode == MODE_INTRA else 2)
    fields["pred"] = pred
    for key, out in (("getIntraDir_luma", "intra_mode_y"), ("getIntraDir_chroma", "intra_mode_c")):
        fields[out] = [v if p == 1 else -1 for v, p in zip(col(key), pred)]
    if src.get("chroma_format") == CHROMA_FORMAT_422:
        luma, chroma, depth = col("getIntraDir_luma"), col("getIntraDir_chroma"), col("getDepth")
        out_c = []
        for i, p in enumerate(pred):
            if p != 1:
                out_c.append(-1)
                continue
            size4 = 1 << (log2_ctu - 2 - depth[i])  # CU side in 4x4 units; CUs are aligned to their size
            origin = (i // w4 // size4 * size4) * w4 + i % w4 // size4 * size4
            out_c.append(chroma_mode_422(chroma[i], luma[origin], i))
        fields["intra_mode_c"] = out_c
    tx = [log2_ctu - d - t for d, t in zip(col("getDepth"), col("getTransformIdx"))]
    fields["tx_log2_w"] = tx
    fields["tx_log2_h"] = list(tx)
    fields["cbf"] = [y | cb << 1 | cr << 2 for y, cb, cr in zip(col("getCbf_Y"), col("getCbf_Cb"), col("getCbf_Cr"))]
    result: dict[str, Any] = {"frame": index, "w4": w4, "h4": h4, "fields": fields}
    if "poc" in src:
        result["poc"] = src["poc"]
    return result


# --syntax: output field -> hm_cu_dump getter, kept on inter cells only (-1 elsewhere).
SYNTAX_FIELDS = {
    "merge_flag": "getMergeFlag",
    "merge_idx": "getMergeIndex",
    "inter_dir": "getInterDir",
    "ref_idx_l0": "getRefIdx_L0",
    "ref_idx_l1": "getRefIdx_L1",
    "mvp_l0": "getMVPIdx_L0",
    "mvp_l1": "getMVPIdx_L1",
    "mvd_l0_x": "getMvd_L0_x",
    "mvd_l0_y": "getMvd_L0_y",
    "mvd_l1_x": "getMvd_L1_x",
    "mvd_l1_y": "getMvd_L1_y",
}


def convert_syntax(index: int, src: dict[str, Any], hm_map: dict[str, Any]) -> dict[str, Any]:
    grid = convert_frame(index, src, hm_map)  # validates the getters and the cell counts
    cells = src["cells"]
    missing = (set(SYNTAX_FIELDS.values()) | {"getTransformSkip_Y"}) - set(cells)
    if missing:
        raise canon.NormalizeError(f"frame {index}: --syntax needs the getters {sorted(missing)}")
    inter = [1 if p in (2, 3) else 0 for p in grid["fields"]["pred"]]
    fields: dict[str, list[int]] = {"inter": inter}
    for out, key in SYNTAX_FIELDS.items():
        fields[out] = [int(v) if i else -1 for v, i in zip(cells[key], inter)]
    fields["cbf"] = grid["fields"]["cbf"]
    fields["transform_skip_y"] = [int(v) for v in cells["getTransformSkip_Y"]]
    grid["fields"] = fields
    return grid


def add_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--syntax", action="store_true", help="emit the prediction-unit syntax (WI-2.165)")


def convert(args: argparse.Namespace) -> dict[str, Any]:
    doc = canon.read_json(args.input)
    if not isinstance(doc, dict) or not isinstance(doc.get("frames"), list):
        raise canon.NormalizeError('expected {"frames": [...]} from hm_cu_dump')
    hm_map = canon.load_map("hm_grid_map")
    one = convert_syntax if getattr(args, "syntax", False) else convert_frame
    return {"frames": [one(i, f, hm_map) for i, f in enumerate(doc["frames"])]}


if __name__ == "__main__":
    sys.exit(canon.run("block-grid", __doc__.splitlines()[0], convert, add_args))
