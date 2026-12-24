# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of the oracle normalisers in tests/oracles/normalize/ (chapter 14 §14.4, WI-0.555).

Fixtures under fixtures/oracles/ are oracle output: captured where the oracle runs in a plain container
(FFmpeg trace_headers, extract_mvs), otherwise written from the oracle's own printf formats (each fixture's
first line says which). Every normaliser runs as `python -I <script>` the way the oracle image calls it.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import math
import subprocess
import types
import sys
from pathlib import Path
from typing import Any

import pytest

REPO = Path(__file__).resolve().parents[2]
NORM = REPO / "tests" / "oracles" / "normalize"
FIX = Path(__file__).resolve().parent / "fixtures" / "oracles"
sys.path.insert(0, str(NORM))

import canon  # noqa: E402
import gen_cbs_names  # noqa: E402

# (script, fixture, extra args, family): every normaliser of this WI with every fixture (acceptance test 3).
CASES = [
    ("trace_headers", "trace_headers_av1.txt", ["--codec", "av1"], "syntax-elements"),
    ("trace_headers", "trace_headers_h264.txt", ["--codec", "h264"], "syntax-elements"),
    ("trace_headers", "trace_headers_h265.txt", ["--codec", "hevc"], "syntax-elements"),
    ("jm_trace", "jm_trace_skip.txt", [], "block-grid"),
    ("ffmpeg_mvs", "ffmpeg_mvs_h264.csv", [], "block-grid"),
    ("ffmpeg_mvs", "ffmpeg_qp_10bit.csv", ["--qp", "--bit-depth", "10"], "block-grid"),
    ("hm_grid", "hm_cu_dump_16x8.json", [], "block-grid"),
    ("hm_grid", "hm_cu_dump_16x8.json", ["--syntax"], "block-grid"),
    ("aom_inspect", "aom_inspect_8x8.json", [], "block-grid"),
    ("mp4box_diso", "mp4box_diso_tiny.xml", [], "box-tree"),
    ("mp4box_diso", "mp4box_diso_frag.xml", [], "box-tree"),
    ("mp4box_dts", "mp4box_dts.txt", [], "sample-table"),
    ("mp4box_dnal", "mp4box_dnal.xml", [], "nal-list"),
    ("mp4ff_info", "mp4ff_info_frag.txt", [], "box-tree"),
    ("mediainfo_trace", "mediainfo_trace_frag.xml", [], "box-tree"),
    ("mediainfo_trace", "mediainfo_hdr10.json", ["--hdr"], "header-struct"),
    ("mp4boxjs", "mp4boxjs_tiny.json", [], "box-tree"),
    ("ffmetrics", "ffmetrics_psnr.txt", [], "scores"),
    ("ffmetrics", "vmaf_v061.json", [], "scores"),
    ("vmaf_json", "vmaf_v061.json", [], "scores"),
    ("x264_ssim", "x264_ssim.txt", [], "scores"),
    ("daala", "daala_psnrhvs.txt", ["--metric", "psnr_hvs"], "scores"),
    ("daala", "daala_ciede.txt", ["--metric", "ciede2000"], "scores"),
    ("uvq", "uvq_1p5.json", [], "scores"),
    ("uvq", "uvq_1p0.json", [], "scores"),
    pytest.param(
        "bd_reference",
        "bd_rd_4pt.json",
        [],
        "scores",
        marks=pytest.mark.skipif(importlib.util.find_spec("bjontegaard") is None, reason="oracle image only"),
    ),
    ("nits_reference", "nits_pq_4x2.y4m", [], "scores"),
]


def run(script: str, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, "-I", str(NORM / f"{script}.py"), *args], capture_output=True, text=True, check=False
    )


def normalise(script: str, fixture: str, *args: str) -> Any:
    proc = run(script, str(FIX / fixture), *args)
    assert proc.returncode == 0, proc.stderr
    return json.loads(proc.stdout)


@pytest.mark.parametrize(
    ("script", "fixture", "args", "family"),
    CASES,
    ids=[f"{c[0]}-{c[1]}" if isinstance(c, tuple) else "bd_reference-bd_rd_4pt.json" for c in CASES],
)
def test_output_matches_family_schema_and_is_deterministic(
    script: str, fixture: str, args: list[str], family: str
) -> None:
    first = run(script, str(FIX / fixture), *args)
    assert first.returncode == 0, first.stderr
    assert canon.validate(json.loads(first.stdout), family) == []
    assert run(script, str(FIX / fixture), *args).stdout == first.stdout  # §0.7.5 determinism


def test_every_family_has_a_schema() -> None:
    for family in canon.FAMILIES:
        assert canon.load_schema(family)["type"] in ("array", "object")


# -- trace_headers (§14.4.1) -------------------------------------------------------------------------------


def test_av1_seq_profile_is_at_payload_bit_0() -> None:
    """WI-0.555 acceptance test 1: OBU header and obu_size bits are subtracted."""
    doc = normalise("trace_headers", "trace_headers_av1.txt", "--codec", "av1")
    profiles = [e for e in doc if e["name"] == "seq_profile"]
    assert profiles and all(e["bit_offset"] == 0 for e in profiles)
    header = {e["name"]: e["bit_offset"] for e in doc if e["unit"] == profiles[0]["unit"] and e["bit_offset"] < 0}
    assert header["obu_forbidden_bit"] == -16 and header["obu_size"] == -8


def test_h26x_offsets_count_from_the_nal_header() -> None:
    doc = normalise("trace_headers", "trace_headers_h264.txt", "--codec", "h264")
    first = [e for e in doc if e["unit"] == 0]
    assert [(e["name"], e["bit_offset"], e["bit_length"]) for e in first[:4]] == [
        ("forbidden_zero_bit", 0, 1),
        ("nal_ref_idc", 1, 2),
        ("nal_unit_type", 3, 5),
        ("profile_idc", 8, 8),
    ]
    assert doc == sorted(doc, key=lambda e: (e["unit"], e["bit_offset"]))
    assert not any(e["name"] in ("rbsp_stop_one_bit", "rbsp_alignment_zero_bit") for e in doc)
    hevc = normalise("trace_headers", "trace_headers_h265.txt", "--codec", "h265")
    assert next(e for e in hevc if e["name"] == "vps_video_parameter_set_id")["bit_offset"] == 16


def test_extradata_is_skipped_unless_asked() -> None:
    plain = normalise("trace_headers", "trace_headers_h264.txt", "--codec", "h264")
    full = normalise("trace_headers", "trace_headers_h264.txt", "--codec", "h264", "--include-extradata")
    assert max(e["unit"] for e in full) == max(e["unit"] for e in plain) + 2  # SPS + PPS of the avcC


def test_inferred_elements_are_dropped() -> None:
    doc = normalise("trace_headers", "trace_headers_av1.txt", "--codec", "av1")
    assert all(e["bit_length"] > 0 for e in doc)
    assert "tile_cols_log2" not in {e["name"] for e in doc}  # printed with an empty bit string


def test_unmapped_cbs_name_fails(tmp_path: Path) -> None:
    trace = tmp_path / "t.txt"
    trace.write_text(
        "[trace_headers @ 0x1] 0           forbidden_zero_bit       0 = 0\n"
        "[trace_headers @ 0x1] 1           not_a_cbs_name          11 = 3\n",
        encoding="utf-8",
    )
    proc = run("trace_headers", str(trace), "--codec", "h264")
    assert proc.returncode == canon.EXIT_INPUT and "not_a_cbs_name" in proc.stderr


def test_cbs_known_names_come_from_the_read_macros() -> None:
    src = (
        "flag(constraint_set3_flag); u(8, level_idc, 0, 255); ues(offset_for_ref_frame[i], 0, 1, 1, i);"
        ' fc(4, obu_type, 0, 15); cbs_av1_read_leb128(ctx, rw, "obu_size", &v);'
    )
    assert gen_cbs_names.names_in(src) == {
        "constraint_set3_flag",
        "level_idc",
        "offset_for_ref_frame",
        "obu_type",
        "obu_size",
    }


# -- JM trace (§14.4.3) ------------------------------------------------------------------------------------


def test_jm_skipped_macroblocks_become_p_skip() -> None:
    """WI-0.555 acceptance test 2: every MB without mb_type and every address gap is P_Skip."""
    frames = normalise("jm_trace", "jm_trace_skip.txt")["frames"]
    p_frame = frames[1]
    assert [m["mb_addr"] for m in p_frame["mbs"]] == [0, 1, 2, 3]
    assert [m["mb_type"] for m in p_frame["mbs"]] == ["P_Skip", "P_Skip", 0, "P_Skip"]
    assert p_frame["mbs"][2]["mvd_l0"] == [[-1, 1]] and p_frame["mbs"][2]["ref_idx_l0"] == [0]
    assert p_frame["slices"] == [
        {"first_mb_in_slice": 0, "slice_type": 5, "slice_qp_delta": 0, "num_ref_idx_active": [1, 0]}
    ]


def test_jm_qp_accumulates_mb_qp_delta() -> None:
    i_frame = normalise("jm_trace", "jm_trace_skip.txt")["frames"][0]
    assert [m["qp"] for m in i_frame["mbs"]] == [24, 23, 23, 23]  # 26 + 0 - 2, then -1
    assert i_frame["mbs"][2]["intra4x4_pred_mode"] == [-1] * 16


def test_jm_pcm_macroblock_keeps_the_running_qp(tmp_path: Path) -> None:
    """I_PCM has QP_Y = QP_Y,PRED; the MBs after it keep accumulating from there, not from 0."""
    lines = (FIX / "jm_trace_skip.txt").read_text(encoding="utf-8").splitlines()
    out, mb = [], -1
    for line in lines:
        if line.startswith("*********** POC: 0 "):
            mb += 1
        if mb == 2 and "intra4x4_pred_mode" in line:
            continue  # MB 2 of the I frame becomes an I_PCM macroblock
        if mb == 2 and "mb_qp_delta" in line:
            line = "@200   pcm_sample_luma                                                1 ( 77)"
        out.append(line)
    trace = tmp_path / "pcm.txt"
    trace.write_text("\n".join(out) + "\n", encoding="utf-8")
    mbs = normalise("jm_trace", str(trace))["frames"][0]["mbs"]
    assert [m["qp"] for m in mbs] == [24, 23, 23, 23]
    assert mbs[2]["pcm"] == 1 and "mb_qp_delta" not in mbs[2]


# -- ffmpeg_mvs (§14.4.3a) ---------------------------------------------------------------------------------


def test_ffmpeg_mvs_rect_and_units() -> None:
    frames = normalise("ffmpeg_mvs", "ffmpeg_mvs_h264.csv")["frames"]
    assert [f["frame"] for f in frames] == [1, 2]  # framenum counts from 1; the I frame has no rows
    mv = next(m for m in frames[0]["mvs"] if m["x"] == 16)
    assert mv == {"list": 0, "x": 16, "y": 0, "w": 16, "h": 16, "mv_x": 48, "mv_y": 16}  # 12/4 px = 48/16


def test_ffmpeg_qp_subtracts_qp_bd_offset() -> None:
    frames = normalise("ffmpeg_mvs", "ffmpeg_qp_10bit.csv", "--qp", "--bit-depth", "10")["frames"]
    assert [b["qp"] for b in frames[0]["qp_blocks"]] == [12, 14]
    assert frames[1]["qp_blocks"][0]["qp"] == 24


# -- HM grid (§14.4.4) -------------------------------------------------------------------------------------


def test_hm_grid_mapping() -> None:
    f = normalise("hm_grid", "hm_cu_dump_16x8.json")["frames"][0]
    fields = f["fields"]
    assert (f["w4"], f["h4"], f["poc"]) == (4, 2, 4)
    assert fields["pred"][:4] == [1, 1, 3, 3]
    assert fields["mv0_x"][2] == -24 and fields["mv0_y"][2] == 12  # quarter-pel x4
    assert fields["intra_mode_y"][:4] == [26, 26, -1, -1]
    assert fields["cbf"][0] == 0b101 and fields["tx_log2_w"][0] == 3


def _hm_grid_422(tmp_path: Path, chroma: list[int], luma: list[int]) -> Path:
    doc = json.loads((FIX / "hm_cu_dump_16x8.json").read_text(encoding="utf-8"))
    frame = doc["frames"][0]
    frame["chroma_format"] = 2
    frame["cells"]["getIntraDir_chroma"] = chroma
    frame["cells"]["getIntraDir_luma"] = luma
    path = tmp_path / "x422.json"
    path.write_text(json.dumps(doc), encoding="utf-8")
    return path


def test_hm_grid_intra_mode_c_is_raw_for_4_2_0() -> None:
    # WI-4.596 (#1247): without the 4:2:2 mapping the chroma value stays as HM stores it, DM_CHROMA_IDX included.
    fields = normalise("hm_grid", "hm_cu_dump_16x8.json")["frames"][0]["fields"]
    assert fields["intra_mode_c"] == [36, 36, -1, -1, 36, 36, -1, -1]


def test_hm_grid_intra_mode_c_follows_table_8_3_for_4_2_2(tmp_path: Path) -> None:
    # Cells 0, 1 and 4, 5 are intra (the CU of cell 0 is 2x2 cells, origin cell 0); 2, 3, 6, 7 are inter.
    path = _hm_grid_422(tmp_path, chroma=[34, 6, 1, 1, 36, 36, 1, 1], luma=[34, 26, 1, 1, 26, 26, 1, 1])
    proc = run("hm_grid", str(path))
    assert proc.returncode == 0, proc.stderr
    # 34 -> 31 and 6 -> 3 (Table 8-3); DM resolves to the luma mode at the CU origin (34), then maps to 31.
    assert json.loads(proc.stdout)["frames"][0]["fields"]["intra_mode_c"] == [31, 3, -1, -1, 31, 31, -1, -1]


def test_hm_grid_table_8_3_endpoints_and_fixed_points() -> None:
    sys.path.insert(0, str(NORM))
    import hm_grid  # noqa: PLC0415

    table = hm_grid.TABLE_8_3
    assert len(table) == 35
    assert table[0] == 0 and table[1] == 1 and table[10] == 10 and table[26] == 26 and table[34] == 31
    assert table[11] == 12 and table[14] == 17  # the entries a first draft had wrong (#1247)
    assert all(a <= b for a, b in zip(table, table[1:], strict=False))  # the mapping is monotonic


def test_hm_grid_422_refuses_an_unmappable_chroma_mode(tmp_path: Path) -> None:
    path = _hm_grid_422(tmp_path, chroma=[35, 6, 1, 1, 36, 36, 1, 1], luma=[34, 26, 1, 1, 26, 26, 1, 1])
    assert run("hm_grid", str(path)).returncode == canon.EXIT_INPUT


def test_hm_grid_syntax() -> None:
    # WI-2.165: the prediction-unit syntax as signalled, -1 on cells that are not inter.
    fields = normalise("hm_grid", "hm_cu_dump_16x8.json", "--syntax")["frames"][0]["fields"]
    assert fields["inter"][:4] == [0, 0, 1, 1]
    assert fields["merge_flag"][:4] == [-1, -1, 1, 1]
    assert fields["merge_idx"][2] == 2 and fields["inter_dir"][2] == 1
    assert fields["ref_idx_l0"][:4] == [-1, -1, 0, 0]
    assert fields["merge_flag"][6] == 0 and fields["mvp_l0"][6] == 1  # AMVP
    assert (fields["mvd_l0_x"][6], fields["mvd_l0_y"][6]) == (-2, 1)  # quarter samples as signalled
    assert fields["cbf"][0] == 0b101 and fields["transform_skip_y"][0] == 1
    assert set(fields) == {
        "inter",
        "merge_flag",
        "merge_idx",
        "inter_dir",
        "ref_idx_l0",
        "ref_idx_l1",
        "mvp_l0",
        "mvp_l1",
        "mvd_l0_x",
        "mvd_l0_y",
        "mvd_l1_x",
        "mvd_l1_y",
        "cbf",
        "transform_skip_y",
    }


def test_hm_grid_syntax_needs_the_pu_getters(tmp_path: Path) -> None:
    doc = json.loads((FIX / "hm_cu_dump_16x8.json").read_text(encoding="utf-8"))
    del doc["frames"][0]["cells"]["getMvd_L1_y"]
    path = tmp_path / "x.json"
    path.write_text(json.dumps(doc), encoding="utf-8")
    assert run("hm_grid", str(path)).returncode == 0
    assert run("hm_grid", "--syntax", str(path)).returncode == canon.EXIT_INPUT


def test_hm_grid_refuses_unknown_getter(tmp_path: Path) -> None:
    doc = json.loads((FIX / "hm_cu_dump_16x8.json").read_text(encoding="utf-8"))
    doc["frames"][0]["cells"]["getSomethingNew"] = [0] * 8
    path = tmp_path / "x.json"
    path.write_text(json.dumps(doc), encoding="utf-8")
    assert run("hm_grid", str(path)).returncode == canon.EXIT_INPUT


# -- libaom inspect (§14.4.5) ------------------------------------------------------------------------------


def test_aom_inspect_layers_and_symbols() -> None:
    frames = normalise("aom_inspect", "aom_inspect_8x8.json")["frames"]
    inter = frames[1]
    assert (inter["w4"], inter["h4"]) == (2, 2)
    assert inter["fields"]["mv0_x"] == [-12] * 4 and inter["fields"]["mv0_y"] == [4] * 4  # 1/8 -> 1/16
    assert inter["fields"]["RefFrame0"] == [1] * 4 and inter["fields"]["qp"] == [120] * 4
    assert inter["header"]["frame_type"] == 1
    # [0,0],[1,24,1],[3,9,2],[1,1],[2,30,1]: sums per (x4, y4, name)
    assert inter["symbols"] == [
        {"x4": 0, "y4": 0, "name": "read_intra_frame_y_mode", "bits_x8": 24, "count": 1},
        {"x4": 0, "y4": 0, "name": "read_skip_txfm", "bits_x8": 9, "count": 2},
        {"x4": 1, "y4": 1, "name": "read_mv", "bits_x8": 30, "count": 1},
    ]
    intra = frames[0]["symbols"]
    assert intra[0] == {"x4": 0, "y4": 0, "name": "read_intra_frame_y_mode", "bits_x8": 56, "count": 2}


def test_aom_inspect_refuses_a_changed_key_set(tmp_path: Path) -> None:
    text = (FIX / "aom_inspect_8x8.json").read_text(encoding="utf-8")
    path = tmp_path / "x.json"
    path.write_text(text.replace('"seg_id"', '"segment_id"'), encoding="utf-8")
    proc = run("aom_inspect", str(path))
    assert proc.returncode == canon.EXIT_INPUT and "segment_id" in proc.stderr


# -- ISOBMFF oracles (§14.4.6-§14.4.9) ---------------------------------------------------------------------
# tiny.mp4: 3 frames of 64x64 libx264, moov at the end; frag.mp4: the same remuxed with
# -movflags frag_keyframe+empty_moov; hdr.mp4: 2 frames of x265 Main 10 with HDR10 SEI. Captured with GPAC
# 2.2.1, mp4ff-info v0.48.0, MediaInfo 24.01 and, for mp4boxjs_tiny.json, a stand-in for WI-0.564's
# mp4boxjs_dump.mjs written to §14.4.9 (mp4box 1.x). The MediaInfo trace drops its "Second pass" NAL block
# and the MediaInfo JSON drops Encoded_Library_Settings; the rest is byte-exact.


def by_path(doc: list[dict[str, Any]]) -> dict[str, dict[str, Any]]:
    return {b["path"]: b for b in doc}


def test_diso_paths_index_repeated_siblings_and_map_fields() -> None:
    boxes = by_path(normalise("mp4box_diso", "mp4box_diso_frag.xml"))
    assert "moof[2]/traf/trun" in boxes and "mdat[1]" in boxes and "moov/trak" in boxes
    assert "moov/udta/meta/ilst/\u00a9too" in boxes  # GPAC Type "A9too"
    trun = boxes["moof[1]/traf/trun"]["fields"]
    assert trun["sample_count"] == 2 and trun["data_offset"] == 128
    assert trun["entries"] == [
        {"sample_composition_time_offset": 512, "sample_size": 2314},
        {"sample_composition_time_offset": 512, "sample_size": 972},
    ]
    assert boxes["moov/trak/tkhd"]["fields"]["width"] == 64 << 16  # 16.16 fixed point as the raw integer
    avcc = boxes["moov/trak/mdia/minf/stbl/stsd/avc1/avcC"]["fields"]
    assert avcc["lengthSizeMinusOne"] == 3 and avcc["pictureParameterSetNALUnit"] == ["68ce0f1920"]
    assert all("offset" not in b for b in boxes.values())  # -diso prints no offsets


def test_diso_tiny_entries() -> None:
    boxes = by_path(normalise("mp4box_diso", "mp4box_diso_tiny.xml"))
    stbl = "moov/trak/mdia/minf/stbl/"
    assert boxes["ftyp"]["fields"]["compatible_brands"] == ["isom", "iso2", "avc1", "mp41"]
    assert boxes[stbl + "stsz"]["fields"]["entries"] == [{"entry_size": s} for s in (2314, 972, 2404)]
    assert boxes[stbl + "ctts"]["fields"]["entries"] == [{"sample_count": 3, "sample_offset": 512}]


def test_gpac_fourcc_and_unknown_box(tmp_path: Path) -> None:
    import mp4box_diso

    assert mp4box_diso.gpac_fourcc("A9too") == "\u00a9too" and mp4box_diso.gpac_fourcc("url ") == "url "
    assert mp4box_diso.gpac_fourcc("00000001") == "\x00\x00\x00\x01"
    xml = tmp_path / "u.xml"
    xml.write_text('<IsoMediaFile><UnknownBox Size="16" Type="abcd" Version="0" Foo="1"/></IsoMediaFile>')
    assert normalise("mp4box_diso", str(xml)) == [{"path": "abcd", "size": 16}]


def test_dts_rows_and_track_filter(tmp_path: Path) -> None:
    rows = normalise("mp4box_dts", "mp4box_dts.txt")
    assert rows[1] == {"i": 1, "dts": 512, "cts": 1024, "size": 972, "offset": 2362, "sync": 0}
    assert [r["sync"] for r in rows] == [1, 0, 1]
    two = tmp_path / "two.txt"
    text = (FIX / "mp4box_dts.txt").read_text()
    two.write_text(text + text.replace("track ID 1", "track ID 2"))
    assert {r["track"] for r in normalise("mp4box_dts", str(two))} == {1, 2}
    assert len(normalise("mp4box_dts", str(two), "--track", "2")) == 3
    two.write_text(text.replace("CTS\tSize", "Size\tCTS"))
    assert run("mp4box_dts", str(two)).returncode == canon.EXIT_INPUT


def test_mp4box_dnal_rows_per_track_config_and_sample(tmp_path: Path) -> None:
    """WI-1.571b: the -dnal configuration record is row i = -1, each sample one row; SampleCount is checked."""
    rows = normalise("mp4box_dnal", "mp4box_dnal.xml")
    assert [(r["track"], r["i"]) for r in rows] == [(1, -1), (1, 0), (1, 1), (3, 0)]  # no row for an empty config
    assert rows[0]["nals"] == [{"type": 7, "size": 26}, {"type": 8, "size": 6}]
    assert rows[1]["nals"] == [{"type": 6, "size": 50}, {"type": 5, "size": 173532}]  # SEI payloads are not units
    assert rows[3]["nals"] == [{"type": 32, "size": 24}, {"type": 19, "size": 17105}]
    bad = tmp_path / "bad.xml"
    bad.write_text((FIX / "mp4box_dnal.xml").read_text().replace('SampleCount="2"', 'SampleCount="3"'))
    assert run("mp4box_dnal", str(bad)).returncode == canon.EXIT_INPUT


def test_mp4ff_agrees_with_gpac_on_tree_and_shared_fields() -> None:
    gpac = by_path(normalise("mp4box_diso", "mp4box_diso_frag.xml"))
    mp4ff = by_path(normalise("mp4ff_info", "mp4ff_info_frag.txt"))
    assert {(p, b["size"]) for p, b in mp4ff.items()} == {(p, b["size"]) for p, b in gpac.items()}
    for path, box in mp4ff.items():
        theirs = gpac[path].get("fields", {})
        shared = set(box.get("fields", {})) & set(theirs)
        assert {k: box["fields"][k] for k in shared} == {k: theirs[k] for k in shared}, path
    assert mp4ff["moov/trak/mdia/minf/stbl/stsd/avc1/pasp"]["fields"] == {"hSpacing": 1, "vSpacing": 1}
    assert mp4ff["moof[1]/traf/trun"]["fields"]["first_sample_flags"] == 0x02000000
    assert mp4ff["mfra/tfra"]["fields"]["entries"] == gpac["mfra/tfra"]["fields"]["entries"]


def test_mp4ff_skips_descriptor_hex_and_bare_pair_lines(tmp_path: Path) -> None:
    """Lines mp4ff-info v0.48.0 prints for esds descriptors, parameter-set hex dumps and sgpd (WI-0.564)."""
    text = (
        "[moov] size=100\n"
        "  [trak] size=90\n"
        "    [esds] size=61 version=0 flags=000000\n"
        '      Descriptor "tag=3 ES" size=2+44\n'
        "       - EsID: 0\n"
        "    [sgpd] size=44 version=1 flags=000000\n"
        "       groupingType: seig\n"
        "       - defaultLength: 20\n"
        "     - SPS_33 complete: 1\n"
        "      4201010160000003\n"
    )
    path = tmp_path / "x.txt"
    path.write_text(text, encoding="utf-8")
    boxes = by_path(normalise("mp4ff_info", str(path)))
    assert {"moov", "moov/trak", "moov/trak/esds", "moov/trak/sgpd"} <= set(boxes)


def test_mp4ff_elst_entries_with_the_comma_after_media_time(tmp_path: Path) -> None:
    """mp4ff-info v0.48.0 prints `mediaTime=N,` in elst rows; the comma is not part of the value (WI-1.571b)."""
    text = (
        "[moov] size=100\n"
        "  [trak] size=90\n"
        "    [edts] size=36\n"
        "      [elst] size=28 version=0 flags=000000\n"
        "      - entry[1]: segmentDuration=20000 mediaTime=1024, mediaRateInteger=1 mediaRateFraction=0\n"
        "      - entry[2]: segmentDuration=500 mediaTime=-1, mediaRateInteger=1 mediaRateFraction=0\n"
    )
    path = tmp_path / "x.txt"
    path.write_text(text, encoding="utf-8")
    elst = by_path(normalise("mp4ff_info", str(path)))["moov/trak/edts/elst"]
    assert elst["fields"]["entries"] == [
        {"segment_duration": 20000, "media_time": 1024, "media_rate_integer": 1, "media_rate_fraction": 0},
        {"segment_duration": 500, "media_time": -1, "media_rate_integer": 1, "media_rate_fraction": 0},
    ]


def test_mediainfo_offsets_and_header_length() -> None:
    boxes = by_path(normalise("mediainfo_trace", "mediainfo_trace_frag.xml"))
    gpac = by_path(normalise("mp4box_diso", "mp4box_diso_frag.xml"))
    assert {p.replace("?", "\u00a9"): b["size"] for p, b in boxes.items()} == {p: b["size"] for p, b in gpac.items()}
    moofs = [e["moof_offset"] for e in gpac["mfra/tfra"]["fields"]["entries"]]
    assert [boxes["moof[1]"]["offset"], boxes["moof[2]"]["offset"]] == moofs  # two oracles, one offset
    assert boxes["moov/mvhd"] == {"path": "moov/mvhd", "offset": 36, "size": 108, "header_length": 8}


def test_mediainfo_hdr_units(tmp_path: Path) -> None:
    hdr = normalise("mediainfo_trace", "mediainfo_hdr10.json", "--hdr")["hdr"]
    assert (hdr["primaries"], hdr["transfer"], hdr["matrix"], hdr["full_range"]) == (9, 16, 9, 0)
    assert hdr["mdcv_primaries"] == [[34000, 16000], [13250, 34500], [7500, 3000]]  # R, G, B
    assert hdr["mdcv_white_point"] == [15635, 16450]
    assert (hdr["mdcv_max_luminance"], hdr["mdcv_min_luminance"], hdr["max_cll"], hdr["max_fall"]) == (
        10000000,
        1,
        1000,
        400,
    )
    doc = json.loads((FIX / "mediainfo_hdr10.json").read_text())
    video = doc["media"]["track"][1]
    video["MasteringDisplay_ColorPrimaries"] = (
        "R: x=0.680000 y=0.320000, G: x=0.265000 y=0.690000, B: x=0.150000 y=0.060000, White point: x=0.312700 y=0.329000"
    )
    path = tmp_path / "mi.json"
    path.write_text(json.dumps(doc))
    again = normalise("mediainfo_trace", str(path), "--hdr")["hdr"]
    assert again["mdcv_primaries"] == hdr["mdcv_primaries"] and again["mdcv_white_point"] == hdr["mdcv_white_point"]
    video["transfer_characteristics"] = "Something new"
    path.write_text(json.dumps(doc))
    assert run("mediainfo_trace", str(path), "--hdr").returncode == canon.EXIT_INPUT


def test_mp4boxjs_offsets_and_fullbox_header_length() -> None:
    boxes = by_path(normalise("mp4boxjs", "mp4boxjs_tiny.json"))
    gpac = by_path(normalise("mp4box_diso", "mp4box_diso_tiny.xml"))
    assert all(gpac[p]["size"] == b["size"] for p, b in boxes.items())  # mp4box.js lists a subset
    assert boxes["moov/mvhd"]["offset"] == 5746 and boxes["moov/mvhd"]["header_length"] == 8  # hdr_size 12
    assert boxes["moov/trak/mdia/mdhd"]["fields"]["language"] == "und"
    assert boxes["moov/trak/tkhd"]["fields"]["track_ID"] == gpac["moov/trak/tkhd"]["fields"]["track_ID"]


def test_mp4boxjs_sample_entry_header_length_drops_the_fixed_part(tmp_path: Path) -> None:
    """§8.9.2 rule 2 (#226, WI-1.571): a sample entry's 8 fixed bytes are fields, a uuid's usertype is header (#1321)."""
    dump = [
        {"path": "moov", "start": 0, "size": 200, "hdr_size": 8, "type": "moov"},
        {
            "path": "moov/stsd",
            "start": 8,
            "size": 192,
            "hdr_size": 12,
            "type": "stsd",
            "fields": {"version": 0, "flags": 0},
        },
        {"path": "moov/stsd/avc1", "start": 24, "size": 120, "hdr_size": 16, "type": "avc1"},
        {"path": "moov/stsd/avc1/uuid", "start": 110, "size": 34, "hdr_size": 24, "type": "uuid", "uuid": "a2-b3"},
        {"path": "moov/stsd/mp4a", "start": 144, "size": 56, "hdr_size": 16, "type": "mp4a"},
    ]
    path = tmp_path / "dump.json"
    path.write_text(json.dumps(dump), encoding="utf-8")
    boxes = by_path(normalise("mp4boxjs", str(path)))
    assert boxes["moov/stsd"]["header_length"] == 8  # FullBox: -4
    assert boxes["moov/stsd/avc1"]["header_length"] == 8 and boxes["moov/stsd/mp4a"]["header_length"] == 8  # -8
    assert boxes["moov/stsd/avc1/uuid"]["header_length"] == 24  # not an entry: the usertype stays


def test_mp4ff_times_are_1904_seconds(tmp_path: Path) -> None:
    """mp4ff prints mvhd/tkhd/mdhd times as UTC ISO 8601 and every time before 1970 as "0" (WI-1.571)."""
    text = (
        "[moov] size=100\n"
        "  [mvhd] size=108 version=0 flags=000000\n"
        "   - creation time: 2016-10-12T19:06:38Z\n"
        "   - modification time: 0\n"
        "   - timeScale: 600\n"
    )
    path = tmp_path / "x.txt"
    path.write_text(text, encoding="utf-8")
    fields = by_path(normalise("mp4ff_info", str(path)))["moov/mvhd"]["fields"]
    assert fields["creation_time"] == 3559143998  # 1476299198 Unix seconds + 2082844800
    assert "modification_time" not in fields  # "0" is no value
    assert canon.field_value("1970-01-01T00:00:00Z", "mp4time") == canon.MP4_EPOCH_OFFSET
    with pytest.raises(canon.NormalizeError):
        canon.field_value("yesterday", "mp4time")


def test_box_paths_rejects_a_depth_jump() -> None:
    with pytest.raises(canon.NormalizeError):
        canon.box_paths([(0, "moov", {}), (2, "mvhd", {})])


# -- metric oracles (§14.4.10-§14.4.15) -------------------------------------------------------------------
# ffmetrics_psnr.txt: FFmpeg 6.1.1 psnr stats_file (testsrc2 64x48 vs its libx264 -qp 30 re-encode), trailing
# blanks removed. The other metric fixtures are written from the tools' printf formats: libvmaf 3.0.0
# src/output.c (JSON), Daala tools/dump_psnrhvs.c and dump_ciede2000.py at the pinned commit, google/uvq
# uvq_inference.py at the pinned commit (the result dictionaries of uvq1p5.py / uvq1p0.py), the x264_ssim line
# of §14.4.12; nits_pq_4x2.y4m is a hand-made 4x2 C420p10 file.


def test_ffmpeg_psnr_stats_and_inf(tmp_path: Path) -> None:
    doc = normalise("ffmetrics", "ffmetrics_psnr.txt")
    assert [f["i"] for f in doc["frames"]] == [0, 1, 2] and "pooled" not in doc
    assert doc["frames"][0]["psnr_y"] == 40.91 and doc["frames"][0]["mse_avg"] == 5.48
    same = tmp_path / "same.txt"
    same.write_text("n:1 mse_avg:0.00 mse_y:0.00 psnr_avg:inf psnr_y:inf \nn:3 mse_avg:0.00 mse_y:0.00 psnr_avg:inf\n")
    assert run("ffmetrics", str(same)).returncode == canon.EXIT_INPUT  # frame 2 missing
    same.write_text("n:1 mse_avg:0.00 mse_y:0.00 psnr_avg:inf psnr_y:inf \n")
    assert normalise("ffmetrics", str(same))["frames"][0]["psnr_y"] == "inf"


def test_vmaf_json_drops_null_fps_and_aggregate() -> None:
    doc = normalise("vmaf_json", "vmaf_v061.json")
    assert set(doc) == {"frames", "pooled"} and "psnr_cb" not in doc["frames"][1]
    assert doc["frames"][1]["vmaf"] == 90.877402 and doc["pooled"]["vmaf"]["harmonic_mean"] == 91.070722
    assert normalise("ffmetrics", "vmaf_v061.json") == doc  # the libvmaf filter log goes the same way


def test_x264_ssim_planes() -> None:
    frames = normalise("x264_ssim", "x264_ssim.txt")["frames"]
    assert frames[2] == {"i": 2, "ssim_x264_y": 1.0, "ssim_x264_u": 1.0, "ssim_x264_v": 1.0}
    assert frames[0]["ssim_x264_y"] == 0.986532  # %.9f rounded to the canonical 6 decimals


def test_daala_psnrhvs_and_ciede(tmp_path: Path) -> None:
    doc = normalise("daala", "daala_psnrhvs.txt", "--metric", "psnr_hvs")
    assert doc["frames"][1]["psnr_hvs_cr"] == 40.889 and doc["pooled"]["psnr_hvs_y"] == {"total": 37.5757}
    ciede = normalise("daala", "daala_ciede.txt", "--metric", "ciede2000")
    assert [f["i"] for f in ciede["frames"]] == [0, 1] and ciede["pooled"]["ciede2000"] == {"mean": 38.421}
    luma = tmp_path / "y.txt"
    luma.write_text("00000000:  37.6402\n00000001:  37.5121\nTotal: 37.5757\n")
    assert normalise("daala", str(luma), "--metric", "psnr_hvs")["frames"][0] == {"i": 0, "psnr_hvs_y": 37.6402}


def test_uvq_versions() -> None:
    v15 = normalise("uvq", "uvq_1p5.json")
    assert [f["i"] for f in v15["frames"]] == [0, 25] and v15["pooled"]["uvq"] == {"mean": 3.812573}
    v10 = normalise("uvq", "uvq_1p0.json")
    assert v10["frames"] == [] and v10["pooled"]["uvq"]["compression_content_distortion"] == 3.84338


def test_bd_reference_methods(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """The plumbing with a stand-in package; the real one runs in the oracle image (CASES row)."""
    import bd_reference

    calls: list[tuple[str, str, int]] = []

    def fake(kind: str) -> Any:
        def call(ra: list[float], da: list[float], rt: list[float], dt: list[float], method: str) -> float:
            calls.append((kind, method, len(ra)))
            return float("nan") if method == "akima" and kind == "psnr" else -1.5

        return call

    monkeypatch.setitem(sys.modules, "bjontegaard", types.SimpleNamespace(bd_rate=fake("rate"), bd_psnr=fake("psnr")))
    args = argparse.Namespace(input=str(FIX / "bd_rd_4pt.json"))
    doc = bd_reference.convert(args)
    assert doc["pooled"] == {
        "bd_rate": {m: -1.5 for m in bd_reference.METHODS},
        "bd_psnr_y": {"cubic": -1.5, "pchip": -1.5},
    }
    six = json.loads((FIX / "bd_rd_4pt.json").read_text())
    for c in ("anchor", "test"):
        six[c]["rate"] += [800.0, 500.0]
        six[c]["dist"] += [34.0, 33.0]
    (tmp_path / "six.json").write_text(json.dumps(six))
    calls.clear()
    doc = bd_reference.convert(argparse.Namespace(input=str(tmp_path / "six.json")))
    assert "cubic" not in doc["pooled"]["bd_rate"] and {m for _, m, _ in calls} == {"pchip", "akima"}
    assert canon.validate(doc, "scores") == []


def pq(nits: float) -> float:
    """ST 2084 inverse EOTF, independent of nits_reference.py."""
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    y = (nits / 10000) ** m1
    return ((c1 + c2 * y) / (1 + c3 * y)) ** m2


def test_nits_reference(tmp_path: Path) -> None:
    doc = normalise("nits_reference", "nits_pq_4x2.y4m")
    assert doc["frames"][0] == {"i": 0, "max_cll_nits": 10000.0, "fall_nits": 2500.0}
    assert doc["pooled"] == {"max_cll_nits": {"max": 10000.0}, "fall_nits": {"max": 2500.0}}
    assert normalise("nits_reference", "nits_pq_4x2.y4m", "--frame", "1")["frames"] == [
        {"i": 1, "max_cll_nits": 0.0, "fall_nits": 0.0}
    ]
    code = 64 + round(876 * pq(1000.0))  # grey near 1000 cd/m2, limited range
    e = (code - 64) / 876
    p = e ** (1 / 78.84375)
    nits = 10000 * (max(p - 0.8359375, 0) / (18.8515625 - 18.6875 * p)) ** (1 / 0.1593017578125)
    body = b"FRAME\n" + bytes(2 * 8).replace(b"\0\0", code.to_bytes(2, "little")) + (512).to_bytes(2, "little") * 4
    grey = tmp_path / "grey.y4m"
    grey.write_bytes(b"YUV4MPEG2 W4 H2 F25:1 C420p10\n" + body)
    frame = normalise("nits_reference", str(grey))["frames"][0]
    assert math.isclose(frame["max_cll_nits"], nits, abs_tol=1e-6) and 990 < nits < 1010
    full = normalise("nits_reference", str(grey), "--full-range")["frames"][0]
    assert full["max_cll_nits"] < frame["max_cll_nits"]  # code/1023 < (code-64)/876 for this code


@pytest.mark.parametrize(
    ("header", "ok"),
    [
        (b"C420", True),
        (b"C420jpeg", True),
        (b"C420mpeg2", True),
        (b"C420paldv", True),
        (b"C422", True),
        (b"C444", True),
        (b"C420p10", True),
        (b"C444p12", True),
        (b"", True),  # no C tag: Y4M default is 420jpeg
        (b"Cmono", False),
        (b"C420foo", False),
    ],
)
def test_nits_reference_y4m_colour_tags(tmp_path: Path, header: bytes, ok: bool) -> None:
    tag = header.decode()
    depth = int(tag.rsplit("p", 1)[1]) if tag[-2:].isdigit() and "p" in tag[-4:] else 8
    size = 2 if depth > 8 else 1
    chroma = {"C422": 4, "C444": 8}.get(tag[:4], 2)
    path = tmp_path / "t.y4m"
    path.write_bytes(b"YUV4MPEG2 W4 H2 F25:1 " + header + b"\nFRAME\n" + bytes(size * (8 + 2 * chroma)))
    if ok:
        assert len(normalise("nits_reference", str(path))["frames"]) == 1
    else:
        proc = run("nits_reference", str(path))
        assert proc.returncode != 0 and "unsupported Y4M colour space" in proc.stderr


# -- canon (§14.4.0) ---------------------------------------------------------------------------------------


def test_dumps_is_sorted_and_rounds_floats() -> None:
    text = canon.dumps({"b": [1, 2], "a": {"y": 0.1234567, "x": float("inf")}, "c": [{"k": 1}]})
    assert (
        text == '{\n "a": {\n  "x": "inf",\n  "y": 0.123457\n },\n "b": [1,2],\n "c": [\n  {\n   "k": 1\n  }\n ]\n}\n'
    )


def test_validator_reports_violations() -> None:
    bad = [{"unit": -1, "name": "x", "bit_offset": 0, "bit_length": 0, "value": 1.5, "extra": 1}]
    errors = canon.validate(bad, "syntax-elements")
    assert any("minimum" in e for e in errors) and any("extra" in e for e in errors)
    assert any("integer|string" in e for e in errors)
    assert canon.validate({"frames": [{"i": 0, "psnr_y": "inf"}]}, "scores") == []
    assert canon.validate({"frames": [{"i": 0, "psnr_y": "big"}]}, "scores") != []


def test_validate_cli(tmp_path: Path) -> None:
    good = tmp_path / "good.json"
    good.write_text('[{"i": 0, "dts": 0, "cts": 0, "size": 10, "offset": 40, "sync": 1}]', encoding="utf-8")
    cli = [sys.executable, "-I", str(NORM / "canon.py"), "--validate", "sample-table"]
    assert subprocess.run([*cli, str(good)], check=False).returncode == 0
    good.write_text('[{"i": 0}]', encoding="utf-8")
    assert subprocess.run([*cli, str(good)], capture_output=True, check=False).returncode == canon.EXIT_SCHEMA


def test_fourcc_values_keep_their_trailing_spaces() -> None:
    """`qt  ` and `url ` are four-character codes; other values are still stripped (#1446)."""
    assert canon.field_value("qt  ") == "qt  "
    assert canon.field_value(" url \n") == "url "
    assert canon.field_value("VideoHandler  ") == "VideoHandler"
    assert canon.field_value(" 42 ") == 42
    assert canon.field_value("123 ") == 123  # four characters, but a number: converted on the stripped text
    assert canon.field_value("0x1f") == 31
    assert canon.field_value("abc ", "str") == "abc "
