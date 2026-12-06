# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/trace_diff.py (chapter 7 WI-1.126): the OVT, FFmpeg and JM trace normalisers, the diff and the
alignment to a golden that the `syntax_trace_golden_*` CTest entries use."""

from __future__ import annotations

import json
import re
import subprocess
import sys
from collections.abc import Sequence
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools"
FIX = Path(__file__).resolve().parent / "fixtures"
TRACE = FIX / "trace_diff"
sys.path.insert(0, str(TOOLS))

import trace_diff  # noqa: E402
from trace_diff import Element  # noqa: E402


def run(*args: str, stdin: str | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, "-I", str(TOOLS / "trace_diff.py"), *args],
        capture_output=True,
        text=True,
        input=stdin,
        check=False,
    )


def golden_from_ffmpeg(tmp_path: Path) -> Path:
    out = tmp_path / "golden.json"
    proc = run(
        "normalise",
        "--format",
        "ffmpeg",
        "--codec",
        "h264",
        str(TRACE / "small.trace_headers.txt"),
        "-o",
        str(out),
    )
    assert proc.returncode == 0, proc.stderr
    return out


# --------------------------------------------------------------------------------- acceptance tests 1 and 2


def test_identical_traces_exit_0(tmp_path: Path) -> None:
    golden = golden_from_ffmpeg(tmp_path)
    proc = run("diff", "--codec", "h264", str(golden), str(golden))
    assert proc.returncode == 0
    assert proc.stdout == ""


def test_one_bit_position_mismatch_exits_1_and_names_element_and_both_positions(
    tmp_path: Path,
) -> None:
    golden = golden_from_ffmpeg(tmp_path)
    doc = json.loads(golden.read_text())
    victim = next(e for e in doc if e["name"] == "frame_num" and e["unit"] == 2)
    original = victim["bit_offset"]
    victim["bit_offset"] = original + 1
    other = tmp_path / "other.json"
    other.write_text(json.dumps(doc))
    proc = run("diff", "--codec", "h264", str(golden), str(other))
    assert proc.returncode == 1
    assert f"frame_num: bit_offset {original} (A) vs {original + 1} (B)" in proc.stdout
    assert "unit 2" in proc.stdout


def test_report_is_limited_to_20_mismatches(tmp_path: Path) -> None:
    golden = golden_from_ffmpeg(tmp_path)
    doc = json.loads(golden.read_text())
    for e in doc[:30]:
        e["value"] += 1
    other = tmp_path / "other.json"
    other.write_text(json.dumps(doc))
    proc = run("diff", str(golden), str(other), "--codec", "h264")
    assert proc.returncode == 1
    assert proc.stdout.splitlines()[0].startswith("30 mismatch(es)")
    assert len(proc.stdout.splitlines()) == 21
    assert len(run("diff", "--limit", "3", "--codec", "h264", str(golden), str(other)).stdout.splitlines()) == 4


def test_unreadable_input_is_exit_3(tmp_path: Path) -> None:
    assert (
        run(
            "diff",
            "--codec",
            "h264",
            str(tmp_path / "missing.json"),
            str(tmp_path / "missing.json"),
        ).returncode
        == 3
    )


# ------------------------------------------------------------------------------------------ OVT normaliser


def test_ovt_trace_aligns_to_the_ffmpeg_golden_exactly(tmp_path: Path) -> None:
    """The committed one-picture stream: OVT's trace under the golden's spelling is the golden, byte for byte."""
    golden = golden_from_ffmpeg(tmp_path)
    proc = run(
        "normalise",
        "--format",
        "ovt",
        "--codec",
        "h264",
        "--golden",
        str(golden),
        str(TRACE / "small.ovt_trace.txt"),
    )
    assert proc.returncode == 0, proc.stderr
    assert proc.stdout == golden.read_text()
    assert "mismatch" not in proc.stderr


def test_ovt_trace_without_golden_keeps_ovt_names_and_drops_derived_lines() -> None:
    text = (TRACE / "small.ovt_trace.txt").read_text()
    elements = trace_diff.normalise_ovt(text, "h264")
    names = {e.name for e in elements}
    assert "profile_idc" in names
    assert not any(n.startswith("->") or "IdrPicFlag" in n for n in names)
    assert [e.unit for e in elements] == sorted(e.unit for e in elements)
    assert max(e.unit for e in elements) == 2  # SPS, PPS, IDR slice


def test_pictures_cuts_before_the_prefix_of_picture_n_plus_1() -> None:
    text = (TRACE / "small.ovt_trace.txt").read_text()
    assert max(e.unit for e in trace_diff.normalise_ovt(text + text, "h264")) == 5
    assert max(e.unit for e in trace_diff.normalise_ovt(text + text, "h264", pictures=1)) == 2


def units(codec: str, spec: list[tuple[int, dict[str, int]]]) -> list[trace_diff.OvtUnit]:
    return [
        trace_diff.OvtUnit(
            t,
            [(i * 8, n, "1", v) for i, (n, v) in enumerate({"nal_unit_type": t, **fields}.items())],
        )
        for t, fields in spec
    ]


def test_cut_pictures_keeps_the_access_unit_prefix_of_the_next_picture_out_h264() -> None:
    seq = units(
        "h264",
        [(9, {}), (7, {}), (8, {}), (5, {"first_mb_in_slice": 0}), (1, {"first_mb_in_slice": 4}), (6, {}),
         (1, {"first_mb_in_slice": 0}), (9, {}), (1, {"first_mb_in_slice": 0})],
    )  # fmt: skip
    assert len(trace_diff.cut_pictures("h264", seq, 1)) == 5  # the AUD..SEI of picture 2 and its slice are cut
    assert len(trace_diff.cut_pictures("h264", seq, 2)) == 7  # AUD before picture 3 is cut
    assert len(trace_diff.cut_pictures("h264", seq, 3)) == 9  # fewer pictures than asked: everything


def test_cut_pictures_h265() -> None:
    seq = units(
        "h265",
        [(32, {}), (33, {}), (34, {}), (19, {"first_slice_segment_in_pic_flag": 1}),
         (19, {"first_slice_segment_in_pic_flag": 0}), (35, {}), (1, {"first_slice_segment_in_pic_flag": 1})],
    )  # fmt: skip
    assert len(trace_diff.cut_pictures("h265", seq, 1)) == 5


def test_av1_offsets_move_to_the_first_payload_bit() -> None:
    text = "\n".join(
        [
            "[ovt] Unit 0  type 1 (OBU_SEQUENCE_HEADER)  offset 0x00000002  length 12  temporal_id 0",
            "[ovt] ---- OBU header ----  (AV1 5.3.2)",
            "[ovt]      0  obu_forbidden_bit                                                0 = 0",
            "[ovt]      1  obu_type                                                      0001 = 1 (OBU_SEQUENCE_HEADER)",
            "[ovt]      5  obu_extension_flag                                               0 = 0",
            "[ovt]      6  obu_has_size_field                                               1 = 1",
            "[ovt]      7  obu_reserved_1bit                                                0 = 0",
            "[ovt]      8  obu_size                                                  00001010 = 10",
            "[ovt]     16  seq_profile                                                   000 = 0",
        ]
    )
    by_name = {e.name: e.bit_offset for e in trace_diff.normalise_ovt(text, "av1")}
    assert by_name == {
        "obu_forbidden_bit": -16,
        "obu_type": -15,
        "obu_extension_flag": -11,
        "obu_has_size_field": -10,
        "obu_reserved_1bit": -9,
        "obu_size": -8,
        "seq_profile": 0,
    }


def test_ovt_names_in_the_ignore_list_and_unrecognised_lines_are_dropped() -> None:
    text = "\n".join(
        [
            "[ovt] Unit 0  type 1 (x)  offset 0x0  length 1  temporal_id 0",
            "[ovt]      0  forbidden_zero_bit                                               0 = 0",
            "[ovt]      1  rbsp_stop_one_bit                                                1 = 1",
            "[ovt]      2  slice_data                                                      -- = --",
            "[ovt] !! WARN SYN-H264-0007 something",
            "[ovt]      2  -> Derived = 3",
        ]
    )
    assert [e.name for e in trace_diff.normalise_ovt(text, "h264")] == ["forbidden_zero_bit"]


def test_element_before_the_first_unit_is_an_error() -> None:
    proc = run(
        "normalise",
        "--format",
        "ovt",
        "--codec",
        "h264",
        "-",
        stdin="[ovt]      0  forbidden_zero_bit  0 = 0\n",
    )
    assert proc.returncode == 3
    assert "before the first Unit" in proc.stderr


# --------------------------------------------------------------------------------------- golden alignment


def e(unit: int, name: str, offset: int, length: int, value: object) -> Element:
    return Element(unit, name, offset, length, value)


def test_split_cbs_read_matches_one_ovt_element() -> None:
    golden = [
        e(0, "general_reserved_zero_35bits", 124, 24, 0),
        e(0, "general_reserved_zero_35bits", 148, 11, 5),
    ]
    ovt = [e(0, "general_reserved_zero_35bits", 124, 35, 5)]
    assert trace_diff.project_onto_golden(ovt, golden, "h265") == golden


def test_a_wider_ovt_read_that_the_golden_does_not_tile_is_a_mismatch() -> None:
    """Only a read the golden's elements tile exactly is a split; a 35-bit read over one 24-bit element is not."""
    golden = [e(0, "general_reserved_zero_35bits", 124, 24, 0)]
    ovt = [e(0, "general_reserved_zero_35bits", 124, 35, 5)]
    assert trace_diff.project_onto_golden(ovt, golden, "h265") == [e(0, "general_reserved_zero_35bits", 124, 35, 5)]


def test_missing_and_extra_elements_make_the_projection_differ() -> None:
    golden = [e(0, "a_flag", 0, 1, 1), e(0, "b_flag", 1, 1, 0)]
    ovt = [e(0, "a_flag", 0, 1, 1), e(0, "c_flag", 5, 1, 1)]
    out = trace_diff.project_onto_golden(ovt, golden, "h264")
    assert out == [
        golden[0],
        e(0, "b_flag", 1, 1, trace_diff.MISSING),
        e(0, "c_flag", 5, 1, 1),
    ]


def test_subscripts_and_cbs_renames_match_by_base_name() -> None:
    golden = [
        e(0, "gaps_in_frame_num_allowed_flag", 9, 1, 0),
        e(0, "offset_for_ref_frame[1]", 10, 3, 4),
    ]
    ovt = [
        e(0, "gaps_in_frame_num_value_allowed_flag", 9, 1, 0),
        e(0, "offset_for_ref_frame[0]", 10, 3, 4),
    ]
    assert trace_diff.project_onto_golden(ovt, golden, "h264") == golden


def test_byte_array_is_one_collapsed_element_compared_on_offset_and_length() -> None:
    golden = [
        e(0, "uuid_iso_iec_11578[0]", 64, 8, 9),
        e(0, "uuid_iso_iec_11578[1]", 72, 8, 7),
        e(0, "x_flag", 80, 1, 1),
    ]
    same = [
        e(0, "uuid_iso_iec_11578[0]", 64, 16, trace_diff.BYTES_VALUE),
        e(0, "x_flag", 80, 1, 1),
    ]
    assert trace_diff.project_onto_golden(same, golden, "h264") == golden
    short = [
        e(0, "uuid_iso_iec_11578[0]", 64, 8, trace_diff.BYTES_VALUE),
        e(0, "x_flag", 80, 1, 1),
    ]
    out = trace_diff.project_onto_golden(short, golden, "h264")
    assert out[0].value == trace_diff.MISSING
    assert trace_diff.project_onto_golden([golden[2]], golden, "h264")[0].value == trace_diff.MISSING


def test_ovt_byte_array_length_is_the_distance_to_the_next_line() -> None:
    text = "\n".join(
        [
            "[ovt] Unit 0  type 6 (sei_rbsp)  offset 0x0  length 1  temporal_id 0",
            "[ovt]     40  uuid_iso_iec_11578[0]                                           -- = dc45 (x264)",
            "[ovt]    168  -> DC45",
            "[ovt]    168  user_data_payload_byte[0]                                       -- = --",
            "[ovt]    200  rbsp_stop_one_bit                                                1 = 1",
            "[ovt]    201  slice_data                                                      -- = --",
        ]
    )
    got = [(x.name, x.bit_offset, x.bit_length) for x in trace_diff.normalise_ovt(text, "h264")]
    assert got == [
        ("uuid_iso_iec_11578[0]", 40, 128),
        ("user_data_payload_byte[0]", 168, 32),
    ]


def test_t35_terminal_provider_codes_join_the_itu_t_t35_payload_byte_array() -> None:
    # syn_h265_hdr10plus unit 5: ovt reads the provider codes out of the leading payload bytes (WI-1.120); CBS
    # prints every byte after the country code as itu_t_t35_payload_byte (nightly 47640836069).
    text = "\n".join(
        [
            "[ovt] Unit 0  type 39 (prefix_sei_rbsp)  offset 0x0  length 69  temporal_id 0",
            "[ovt]     16  last_payload_type_byte                                   00000100 = 4",
            "[ovt]     24  last_payload_size_byte                                   01000000 = 64",
            "[ovt]     32  itu_t_t35_country_code                                   10110101 = 181",
            "[ovt]     40  itu_t_t35_terminal_provider_code                 0000000000111100 = 60",
            "[ovt]     56  itu_t_t35_terminal_provider_oriented_code        0000000000000001 = 1",
            "[ovt]     72  itu_t_t35_payload_byte[0]                                      -- = --",
            "[ovt]    544  rbsp_stop_one_bit                                               1 = 1",
        ]
    )
    ovt = trace_diff.normalise_ovt(text, "h265")
    assert [(trace_diff.base_name(x.name), x.bit_offset, x.bit_length) for x in ovt][3:] == [
        ("itu_t_t35_payload_byte", 40, 504)
    ]
    golden = [
        e(0, "last_payload_type_byte", 16, 8, 4),
        e(0, "last_payload_size_byte", 24, 8, 64),
        e(0, "itu_t_t35_country_code", 32, 8, 181),
        *(e(0, f"itu_t_t35_payload_byte[{i}]", 32 + 8 * i, 8, i) for i in range(1, 64)),
    ]
    assert trace_diff.project_onto_golden(ovt, golden, "h265") == golden


def test_a_wrong_position_is_reported_with_both_positions(tmp_path: Path) -> None:
    golden = golden_from_ffmpeg(tmp_path)
    text = (TRACE / "small.ovt_trace.txt").read_text().replace("      8  profile_idc ", "      9  profile_idc ", 1)
    proc = run(
        "normalise",
        "--format",
        "ovt",
        "--codec",
        "h264",
        "--golden",
        str(golden),
        "-",
        stdin=text,
    )
    assert proc.returncode == 1  # a mismatch is reported on stderr and fails the test
    assert "profile_idc" in proc.stderr


# ------------------------------------------------------------------------------------------ other formats


def test_jm_trace_adds_8_and_maps_names() -> None:
    text = (FIX / "oracles" / "jm_trace_skip.txt").read_text()
    elements = trace_diff.normalise_jm(text, "h264")
    first = elements[0]
    assert (
        first.unit,
        first.name,
        first.bit_offset,
        first.bit_length,
        first.value,
    ) == (0, "profile_idc", 8, 8, 66)
    assert any(x.name == "constraint_set0_flag" and x.bit_offset == 16 for x in elements)  # JM's constrained_set0_flag
    assert any(x.name == "first_mb_in_slice" and x.unit == 2 and x.bit_offset == 8 for x in elements)
    assert not any(x.name in ("mb_type", "mb_skip_flag") for x in elements)


def test_ffmpeg_normaliser_is_the_wi_0_555_one() -> None:
    elements = trace_diff.normalise_ffmpeg((FIX / "oracles" / "trace_headers_h264.txt").read_text(), "h264")
    assert elements[0].name == "forbidden_zero_bit"
    assert {e.unit for e in elements} >= {0, 1}


# ------------------------------------------------------------------------------------------- name tables


def spec_words() -> set[str]:
    """Every identifier of chapter 7 and Appendix C, with the spec's shorthands expanded: `constraint_set0..5_flag`
    and `num_ref_idx_l0/l1_default_active_minus1`."""
    text = "".join(
        (REPO / "docs" / "spec" / f).read_text(encoding="utf-8")
        for f in ("07-bitstream-and-decoders.md", "90-appendices.md")
    )
    words = set(re.findall(r"[A-Za-z_][A-Za-z0-9_]*", text))
    for stem, first, last, tail in re.findall(r"\b([a-z_]+?)(\d)\.\.(\d)(_[a-z_]+)", text):
        words |= {f"{stem}{n}{tail}" for n in range(int(first), int(last) + 1)}
    for head, tail in re.findall(r"\b([a-z_]+)_l0/l1((?:_[a-z_0-9]+)?)", text):
        words |= {f"{head}_l0{tail}", f"{head}_l1{tail}"}
    words |= {w[:-2] + "l1" for w in words if w.endswith("_l0")}  # the spec writes the l1 twin of a list-0 element once
    return words


def test_every_mapped_name_exists_in_the_spec() -> None:
    """Acceptance of WI-1.126 step 2: a name the tables map to must be a spec name (chapter 7 or Appendix C), so a
    typo cannot hide a parser difference."""
    words = spec_words()
    ovt = json.loads((TOOLS / "trace_names.json").read_text(encoding="utf-8"))
    jm = json.loads((TOOLS / "trace_names_jm.json").read_text(encoding="utf-8"))
    mapped = {n for per_codec in ovt["ovt"].values() for n in per_codec.values()}
    mapped |= {n for per_codec in ovt["cbs"].values() for n in per_codec.values()}
    mapped |= set(jm["names"].values())
    mapped |= {n for names in ovt["opaque_sei"].values() for n in names}
    assert mapped
    assert sorted(n for n in mapped if n not in words) == []


@pytest.mark.parametrize("codec", ["h264", "h265", "av1"])
def test_byte_arrays_are_names_cbs_prints(codec: str) -> None:
    """The byte arrays are matched on the golden's (CBS) spelling, so each must be a name CBS can print."""
    cbs = json.loads((REPO / "tests" / "oracles" / "normalize" / "cbs_name_map.json").read_text(encoding="utf-8"))
    ovt = json.loads((TOOLS / "trace_names.json").read_text(encoding="utf-8"))
    known = set(cbs["known"][codec]) | set(cbs["rename"].get(codec, {}))
    assert sorted(n for n in ovt["byte_arrays"][codec] if n not in known) == []


def test_name_tables_have_the_documented_shape() -> None:
    ovt = json.loads((TOOLS / "trace_names.json").read_text(encoding="utf-8"))
    assert set(ovt["ovt"]) == set(ovt["byte_arrays"]) == set(ovt["cbs"]) == {"h264", "h265", "av1"}
    jm = json.loads((TOOLS / "trace_names_jm.json").read_text(encoding="utf-8"))
    assert all(re.match(r"^(SPS|PPS|SH): ", label) for label in jm["names"])


@pytest.mark.parametrize("codec", ["h264", "h265"])
def test_byte_array_names_are_not_cbs_renames(codec: str) -> None:
    """A byte-array name that cbs_name_map.json renames would be skipped under the wrong spelling."""
    cbs = json.loads((REPO / "tests" / "oracles" / "normalize" / "cbs_name_map.json").read_text(encoding="utf-8"))
    ovt = json.loads((TOOLS / "trace_names.json").read_text(encoding="utf-8"))
    assert not set(ovt["byte_arrays"][codec]) & set(cbs["rename"].get(codec, {}))


def test_byte_arrays_split_where_the_first_subscript_changes_and_cbs_extra_renames_apply() -> None:
    golden = [e(0, f"picture_md5[{c}][{i}]", 40 + 128 * c + 8 * i, 8, i) for c in range(2) for i in range(16)]
    golden.append(e(0, "scaling_list_delta_coeff[0][0][0]", 400, 7, -7))
    ovt = [
        e(0, "picture_md5[0]", 40, 128, trace_diff.BYTES_VALUE),
        e(0, "picture_md5[1]", 168, 128, trace_diff.BYTES_VALUE),
        e(0, "scaling_list_delta_coef[0][0][0]", 400, 7, -7),
    ]
    assert trace_diff.project_onto_golden(ovt, golden, "h265") == golden


def test_ovt_picture_md5_is_spelled_like_the_goldens() -> None:
    lines = ["[ovt] Unit 0  type 39 (prefix_sei)  offset 0x00000004  length 60  temporal_id 0"]
    lines += [f"[ovt]  {40 + 128 * c:4}  picture_md5[0][{c}]    -- = " + "00" * 16 for c in range(3)]
    lines.append("[ovt]    424  rbsp_stop_one_bit    1 = 1")
    names = [e.name for e in trace_diff.normalise_ovt("\n".join(lines), "h265")]
    assert names[:3] == ["picture_md5[0][0]", "picture_md5[1][0]", "picture_md5[2][0]"]


def test_an_opaque_sei_manifest_matches_the_goldens_payload_bytes() -> None:
    """CBS does not know SEI type 200 and prints payload_byte[i]; ovt prints the spec name sei_manifest as one array."""
    lines = ["[ovt] Unit 0  type 39 (PREFIX_SEI_NUT)  offset 0x00000004  length 22  temporal_id 0"]
    lines += [
        "[ovt]     32  sei_manifest[0]    -- = " + "a6" * 17,
        "[ovt]    168  rbsp_stop_one_bit    1 = 1",
    ]
    golden = [e(0, f"payload_byte[{i}]", 32 + 8 * i, 8, 166) for i in range(17)]
    ovt = trace_diff.normalise_ovt("\n".join(lines), "h265")
    out = trace_diff.project_onto_golden(ovt, golden, "h265")
    assert [x for x in out if x.unit == 0 and x.bit_offset == 32][0].value == 166
    assert not [x for x in out if x.value == trace_diff.MISSING]


# ---- WI-1.126c: container input, golden traced from *_mp4toannexb output (#953 item 1)


def nal(unit: int, nal_type: int, *payload: tuple[str, int, int, int]) -> list[Element]:
    """One H.265 unit: its nal_unit_type element and payload elements (name, offset, length, value)."""
    return [
        e(unit, "nal_unit_type", 1, 6, nal_type),
        *(e(unit, n, o, ln, v) for n, o, ln, v in payload),
    ]


VPS = (("vps_video_parameter_set_id", 16, 4, 0),)
SPS = (("sps_seq_parameter_set_id", 16, 1, 0),)
PPS = (("pps_pic_parameter_set_id", 16, 1, 0),)
IDR = (("first_slice_segment_in_pic_flag", 16, 1, 1),)
TRAIL = (
    ("first_slice_segment_in_pic_flag", 16, 1, 1),
    ("slice_pic_order_cnt_lsb", 20, 8, 1),
)


def test_repeated_sample_entry_parameter_sets_match_the_single_ovt_copy(
    tmp_path: Path,
) -> None:
    """hvc1: the filter repeats the hvcC sets before the second IRAP; ovt syntax <mp4> prints them once."""
    golden_units = [
        (32, VPS),
        (33, SPS),
        (34, PPS),
        (19, IDR),
        (1, TRAIL),
        (32, VPS),
        (33, SPS),
        (34, PPS),
        (19, IDR),
    ]
    golden = [x for u, (t, p) in enumerate(golden_units) for x in nal(u, t, *p)]
    ovt_units = [(32, VPS), (33, SPS), (34, PPS), (19, IDR), (1, TRAIL), (19, IDR)]
    ovt = [x for u, (t, p) in enumerate(ovt_units) for x in nal(u, t, *p)]
    mapping, repeats = trace_diff.match_container_units(ovt, golden, "h265")
    assert repeats == {5, 6, 7}
    assert mapping == {0: 0, 1: 1, 2: 2, 3: 3, 4: 4, 5: 8}
    path = tmp_path / "golden.json"
    path.write_text(json.dumps(trace_diff.to_document(golden)), encoding="utf-8")
    assert trace_diff.align(ovt, str(path), "h265", container=True) == golden


def test_hev1_sample_entry_copy_before_in_band_sets_is_a_repeat() -> None:
    """hev1: the filter puts the hvcC sets before the sample, which carries the same sets in band (unit 3..5)."""
    golden_units = [
        (32, VPS),
        (33, SPS),
        (34, PPS),
        (39, ()),
        (32, VPS),
        (33, SPS),
        (34, PPS),
        (19, IDR),
    ]
    golden = [x for u, (t, p) in enumerate(golden_units) for x in nal(u, t, *p)]
    ovt_units = [(39, ()), (32, VPS), (33, SPS), (34, PPS), (19, IDR)]
    ovt = [x for u, (t, p) in enumerate(ovt_units) for x in nal(u, t, *p)]
    mapping, repeats = trace_diff.match_container_units(ovt, golden, "h265")
    assert repeats == {
        4,
        5,
        6,
    }  # the in-band copies; the hvcC copies match OVT's in-band sets, all identical
    assert mapping == {0: 3, 1: 0, 2: 1, 3: 2, 4: 7}


def test_avcc_sets_after_the_sei_of_the_first_sample_match_ovt_sets_before_it() -> None:
    """h264_mp4toannexb puts the avcC sets right before the IDR slice, after the sample's SEI; ovt feeds them first."""
    sei = (("last_payload_type_byte", 8, 8, 5),)
    sps = (("seq_parameter_set_id", 32, 1, 0),)
    pps = (("pic_parameter_set_id", 8, 1, 0),)
    idr = (("first_mb_in_slice", 8, 1, 0),)
    golden = [x for u, (t, p) in enumerate([(6, sei), (7, sps), (8, pps), (5, idr)]) for x in nal(u, t, *p)]
    ovt = [x for u, (t, p) in enumerate([(7, sps), (8, pps), (6, sei), (5, idr)]) for x in nal(u, t, *p)]
    mapping, repeats = trace_diff.match_container_units(ovt, golden, "h264")
    assert repeats == set()
    assert mapping == {0: 1, 1: 2, 2: 0, 3: 3}


def test_a_repeat_must_be_an_exact_copy_of_a_matched_unit(tmp_path: Path) -> None:
    """A second SPS that differs from the first is not a repeat: the alignment falls back to unit order and fails."""
    other_sps = (("sps_seq_parameter_set_id", 16, 1, 1),)
    golden_units = [
        (32, VPS),
        (33, SPS),
        (34, PPS),
        (19, IDR),
        (33, other_sps),
        (19, IDR),
    ]
    golden = [x for u, (t, p) in enumerate(golden_units) for x in nal(u, t, *p)]
    ovt_units = [(32, VPS), (33, SPS), (34, PPS), (19, IDR), (19, IDR)]
    ovt = [x for u, (t, p) in enumerate(ovt_units) for x in nal(u, t, *p)]
    mapping, repeats = trace_diff.match_container_units(ovt, golden, "h265")
    assert repeats == set()
    assert mapping == {u: u for u in range(5)}
    path = tmp_path / "golden.json"
    path.write_text(json.dumps(trace_diff.to_document(golden)), encoding="utf-8")
    with pytest.raises(trace_diff.MismatchError):
        trace_diff.align(ovt, str(path), "h265", container=True)


def test_a_slice_is_never_a_repeat() -> None:
    """Only parameter sets may stay unmatched: an extra golden slice makes the alignment fail."""
    golden = [x for u, (t, p) in enumerate([(19, IDR), (19, IDR), (1, TRAIL)]) for x in nal(u, t, *p)]
    ovt = [x for u, (t, p) in enumerate([(19, IDR), (1, TRAIL)]) for x in nal(u, t, *p)]
    _mapping, repeats = trace_diff.match_container_units(ovt, golden, "h265")
    assert repeats == set()


def test_container_flag_is_accepted_by_the_ovt_command() -> None:
    proc = run("ovt", "--codec", "h265", "--container", "--", sys.executable, "-c", "print('')")
    assert proc.returncode == 0, proc.stderr
    assert json.loads(proc.stdout) == []


# ---- WI-1.126c: H.265 extensions chapter 7 §7.3.5 keeps opaque (chapter 14 §14.4.1, #663, #992 item 2)


def test_vps_extension_bits_are_one_collapsed_element_that_may_end_with_the_trailing_bits() -> None:
    """CBS prints vps_extension() as one-bit extension_data elements; ovt prints one opaque node to the unit's end."""
    lines = [
        "[ovt] Unit 0  type 32 (VPS_NUT)  offset 0x0  length 6  temporal_id 0",
        "[ovt]     16  vps_extension_flag                                               1 = 1",
        "[ovt]     17  vps_extension                                                   -- = --",
    ]
    golden = [e(0, "vps_extension_flag", 16, 1, 1)] + [e(0, "extension_data", 17 + i, 1, i % 2) for i in range(20)]
    ovt = trace_diff.normalise_ovt("\n".join(lines), "h265")
    assert ovt[-1] == e(0, "extension_data", 17, 31, trace_diff.BYTES_VALUE)  # 48 bits of NAL unit, from bit 17
    assert trace_diff.project_onto_golden(ovt, golden, "h265") == golden
    shorter = [e(0, "vps_extension_flag", 16, 1, 1)] + [e(0, "extension_data", 17 + i, 1, 0) for i in range(40)]
    assert trace_diff.project_onto_golden(ovt, shorter, "h265") != shorter  # ovt's node must cover the run


def coverage_trace(diagnostic: bool) -> str:
    lines = [
        "[ovt] Unit 0  type 34 (PPS_NUT)  offset 0x0  length 9  temporal_id 0",
        "[ovt]     49  pps_extension_present_flag                                       1 = 1",
        "[ovt]     50  pps_multilayer_extension                                        -- = --",
        "[ovt]     64  -> Log2ParMrgLevel = 2",
    ]
    if diagnostic:
        lines.append("[ovt] !! WARN SYN-H265-0004 pps_multilayer_extension() (F.7.3.2.3.4) not parsed in phase 1")
    return "\n".join(lines)


COVERAGE_GOLDEN = [
    e(0, "pps_extension_present_flag", 49, 1, 1),
    e(0, "poc_reset_info_present_flag", 50, 1, 1),
    e(0, "pps_infer_scaling_list_flag", 51, 1, 0),
    e(0, "num_ref_loc_offsets", 52, 1, 0),
]


def test_a_coverage_only_extension_echoes_the_golden_elements_inside_it() -> None:
    ovt = trace_diff.normalise_ovt(coverage_trace(True), "h265")
    assert trace_diff.project_onto_golden(ovt, COVERAGE_GOLDEN, "h265") == COVERAGE_GOLDEN
    late = [COVERAGE_GOLDEN[0], *(x._replace(bit_offset=x.bit_offset + 1) for x in COVERAGE_GOLDEN[1:])]
    assert trace_diff.project_onto_golden(ovt, late, "h265") != late  # the node must start at a golden element


def test_a_coverage_only_extension_needs_syn_h265_0004() -> None:
    ovt = trace_diff.normalise_ovt(coverage_trace(False), "h265")
    assert trace_diff.project_onto_golden(ovt, COVERAGE_GOLDEN, "h265") != COVERAGE_GOLDEN


# ------------------------------------------------------------------------------------------------ AV1 (WI-1.126d)

AV1_HEADER = [
    "[ovt]      0  obu_forbidden_bit                                                0 = 0",
    "[ovt]      1  obu_type                                                      {t:04b} = {t}",
    "[ovt]      5  obu_extension_flag                                               0 = 0",
    "[ovt]      6  obu_has_size_field                                               1 = 1",
    "[ovt]      7  obu_reserved_1bit                                                0 = 0",
    "[ovt]      8  obu_size                                                  00000000 = 0",
]


def av1_unit(index: int, obu_type: int, offset: int, length: int, body: list[str] | None = None) -> list[str]:
    names = {1: "OBU_SEQUENCE_HEADER", 2: "OBU_TEMPORAL_DELIMITER", 3: "OBU_FRAME_HEADER", 6: "OBU_FRAME"}
    head = f"[ovt] Unit {index}  type {obu_type} ({names[obu_type]})  offset 0x{offset:08X}  length {length}"
    return [head, *(line.format(t=obu_type) for line in AV1_HEADER), *(body or [])]


def test_av1_pictures_counts_temporal_units() -> None:
    lines: list[str] = []
    for tu in range(3):
        lines += av1_unit(2 * tu, 2, 100 * tu, 2) + av1_unit(2 * tu + 1, 6, 100 * tu + 2, 10)
    text = "\n".join(lines)
    assert max(e.unit for e in trace_diff.normalise_ovt(text, "av1")) == 5
    assert max(e.unit for e in trace_diff.normalise_ovt(text, "av1", pictures=2)) == 3  # cut before TD 3
    assert max(e.unit for e in trace_diff.normalise_ovt(text, "av1", pictures=5)) == 5  # fewer TUs: everything


def test_av1_temporal_delimiter_added_per_sample_when_the_trace_has_none() -> None:
    # Matroska samples: SH + frame in sample 1 (contiguous), a frame header and a frame in samples 2 and 3 (gaps).
    lines = av1_unit(0, 1, 0x299, 13) + av1_unit(1, 6, 0x2A6, 100) + av1_unit(2, 3, 0x311, 3) + av1_unit(3, 6, 0x320, 5)
    units = trace_diff.av1_add_temporal_delimiters(trace_diff.parse_ovt("\n".join(lines)))
    assert [trace_diff.nal_type_of("av1", u) for u in units] == [2, 1, 6, 2, 3, 2, 6]
    elements = trace_diff.normalise_ovt("\n".join(lines), "av1", pictures=2)
    assert max(e.unit for e in elements) == 4  # TD SH F | TD FH ; the third sample is cut
    td = [e for e in elements if e.unit == 0]
    assert [(e.name, e.bit_offset, e.value) for e in td][1] == ("obu_type", -15, 2)


def test_av1_trace_with_temporal_delimiters_is_left_alone() -> None:
    lines = av1_unit(0, 2, 0, 2) + av1_unit(1, 6, 10, 10) + av1_unit(2, 6, 40, 10)
    units = trace_diff.parse_ovt("\n".join(lines))
    assert trace_diff.av1_add_temporal_delimiters(units) == units


def test_av1_unit_line_offsets_and_derived_values_are_parsed() -> None:
    body = [
        "[ovt]     49  increment_tile_cols_log2                                         0 = 0",
        "[ovt]     51  -> TileCols = 1, TileRows = 1, TileColsLog2 = 0, TileRowsLog2 = 0, NumTiles = 1",
    ]
    (unit,) = trace_diff.parse_ovt("\n".join(av1_unit(0, 6, 0x2C, 75, body)))
    assert (unit.offset, unit.length) == (0x2C, 75)
    assert unit.derived["TileColsLog2"] == 0 and unit.derived["NumTiles"] == 1


def spelled(elements: Sequence[tuple[int, str, str, int | None]], derived: dict[str, int] | None = None) -> list[tuple]:
    unit = trace_diff.OvtUnit(6, list(elements), 0, 10, derived or {})
    return trace_diff.av1_cbs_spelling([unit])[0].elements


def test_av1_unary_runs_are_one_cbs_element() -> None:
    tiles = [(49, "increment_tile_cols_log2", "1", 1), (50, "increment_tile_cols_log2", "0", 0),
             (51, "increment_tile_rows_log2", "0", 0)]  # fmt: skip
    assert spelled(tiles, {"TileColsLog2": 2, "TileRowsLog2": 1}) == [
        (49, "tile_cols_log2", "10", 2),
        (51, "tile_rows_log2", "0", 1),
    ]
    subexp = [(257, "subexp_more_bits[1][2]", "1", 1), (258, "subexp_more_bits[1][2]", "1", 1),
              (259, "subexp_more_bits[1][2]", "0", 0), (260, "subexp_more_bits[1][3]", "0", 0)]  # fmt: skip
    assert spelled(subexp) == [(257, "subexp_more_bits[1][2]", "110", 2), (260, "subexp_more_bits[1][3]", "0", 0)]


def test_av1_lr_unit_shift_and_tx_mode_follow_cbs() -> None:
    assert spelled([(198, "lr_unit_shift", "1", 1), (199, "lr_unit_extra_shift", "1", 1)]) == [
        (198, "lr_unit_shift", "11", 2)
    ]
    seq = trace_diff.OvtUnit(1, [(62, "use_128x128_superblock", "1", 1)], 0, 10, {})
    frame = trace_diff.OvtUnit(6, [(198, "lr_unit_shift", "0", 0), (200, "tx_mode_select", "1", 1)], 10, 10, {})
    assert trace_diff.av1_cbs_spelling([seq, frame])[1].elements == [
        (198, "lr_unit_shift", "0", 1),
        (200, "tx_mode", "1", 2),
    ]


def test_av1_byte_alignment_and_trailing_bits_are_not_compared() -> None:
    golden = [Element(0, "tx_mode", 120, 1, 2), Element(0, "zero_bit", 121, 1, 0), Element(0, "zero_bit", 122, 1, 0)]
    ovt = [Element(0, "tx_mode", 120, 1, 2)]
    assert trace_diff.project_onto_golden(ovt, golden, "av1") == golden
    text = "\n".join(
        av1_unit(0, 1, 0, 3, ["[ovt]     16  trailing_zero_bits                                      0000000 = 0"])
    )
    assert "trailing_zero_bits" not in {e.name for e in trace_diff.normalise_ovt(text, "av1")}


# ------------------------------------------------------------- AV1 follow-up: nightly syn_av1 failures of #991


def test_an_ns_scalar_printed_without_bits_keeps_its_value_and_length() -> None:
    body = [
        "[ovt]     16  subexp_more_bits[1][2]                                           1 = 1",
        "[ovt]     17  subexp_final_bits[1][2]                                         -- = 281",
        "[ovt]     27  subexp_more_bits[1][3]                                           0 = 0",
    ]
    elements = trace_diff.normalise_ovt("\n".join(av1_unit(0, 6, 0, 40, body)), "av1")
    final = next(e for e in elements if e.name.startswith("subexp_final_bits"))
    assert (final.bit_offset, final.bit_length, final.value) == (17 - 16, 10, 281)


def test_a_byte_array_with_an_all_digit_hex_value_stays_a_byte_array() -> None:
    text = "\n".join(
        [
            "[ovt] Unit 0  type 6 (sei_rbsp)  offset 0x0  length 8  temporal_id 0",
            "[ovt]     40  user_data_payload_byte[0]                                       -- = 1234",
            "[ovt]     56  rbsp_stop_one_bit                                                1 = 1",
        ]
    )
    (unit,) = trace_diff.parse_ovt(text)
    assert unit.elements[0] == (40, "user_data_payload_byte[0]", "x" * 16, None)


def test_av1_mp4_samples_back_to_back_take_their_temporal_units_from_the_sample_index() -> None:
    # MP4: contiguous samples (no gaps), so only the sample index tells TU 1 (SH, frame) from TU 2 (frame).
    lines = av1_unit(0, 1, 0x30, 13) + av1_unit(1, 6, 0x3D, 100) + av1_unit(2, 6, 0xA1, 50)
    units = trace_diff.parse_ovt("\n".join(lines))
    assert [u.number for u in units] == [0, 1, 2]
    by_offsets = trace_diff.av1_add_temporal_delimiters(units)
    assert [trace_diff.nal_type_of("av1", u) for u in by_offsets] == [2, 1, 6, 6]  # one sample: wrong for MP4
    by_samples = trace_diff.av1_add_temporal_delimiters(units, {0: 0, 1: 0, 2: 1})
    assert [trace_diff.nal_type_of("av1", u) for u in by_samples] == [2, 1, 6, 2, 6]


def test_av1_obu_without_size_field_is_compared_with_one() -> None:
    # Annex B: an OBU_FRAME with obu_has_size_field 0 and 200 payload bytes (Unit length 201) -> obu_size 2 bytes.
    head = "[ovt] Unit 0  type 6 (OBU_FRAME)  offset 0x00000003  length 201  temporal_id 0"
    lines = [
        head,
        "[ovt]      0  obu_forbidden_bit                                                0 = 0",
        "[ovt]      1  obu_type                                                      0110 = 6",
        "[ovt]      5  obu_extension_flag                                               0 = 0",
        "[ovt]      6  obu_has_size_field                                               0 = 0",
        "[ovt]      7  obu_reserved_1bit                                                0 = 0",
        "[ovt]      8  show_existing_frame                                              0 = 0",
    ]
    elements = trace_diff.normalise_ovt("\n".join(lines), "av1")  # unit 0 is the temporal delimiter added
    got = [(e.name, e.bit_offset, e.bit_length, e.value) for e in elements if e.unit == 1]
    assert got == [
        ("obu_forbidden_bit", -24, 1, 0),
        ("obu_type", -23, 4, 6),
        ("obu_extension_flag", -19, 1, 0),
        ("obu_has_size_field", -18, 1, 1),
        ("obu_reserved_1bit", -17, 1, 0),
        ("obu_size", -16, 16, 200),
        ("show_existing_frame", 0, 1, 0),
    ]
    assert trace_diff.leb128_length(127) == 1 and trace_diff.leb128_length(128) == 2
