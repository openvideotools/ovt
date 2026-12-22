#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Halve ``bit_rate_value_minus1`` in the VUI HRD parameters of every H.265 SPS of an Annex B stream (WI-4.470 AT3).

    hevc_halve_bit_rate.py in.bit out.bit

The "patched copy" of chapter 14 §14.11 phase 4: the CPB then drains at half the declared rate, so a conformant
stream such as ``jctvc_HRD_A_Fujitsu_3`` underflows (``DEC-HRD-0011``). For every ``bit_rate_value_minus1`` of the
NAL and VCL ``sub_layer_hrd_parameters()`` the new value is ``(v + 1) // 2 - 1`` (so BitRate = (v + 1) << (6 +
bit_rate_scale) is halved, rounded down; a value of 0 stays 0). The SPS is parsed up to the VUI (H.265 §7.3.2.2.1,
E.2.1, E.2.2) and re-written with ``se``/``ue`` re-coded, emulation prevention and ``rbsp_trailing_bits`` restored.
Every other bit and every other NAL unit is copied. Exit 0 ok, 2 bad input (no SPS with HRD parameters included).
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from bitstream import (
    BitReader,
    escape,
    h265_type,
    join_annexb,
    payload_bits,
    split_annexb,
    unescape,
    with_trailing_bits,
)

NAL_SPS = 33


def _profile_tier_level(r: BitReader, max_sub_layers_minus1: int) -> None:
    r.u(88)  # general profile space .. general_reserved/inbld bits
    r.u(8)  # general_level_idc
    profile, level = [], []
    for _ in range(max_sub_layers_minus1):
        profile.append(r.u(1))
        level.append(r.u(1))
    if max_sub_layers_minus1 > 0:
        for _ in range(max_sub_layers_minus1, 8):
            r.u(2)
    for i in range(max_sub_layers_minus1):
        if profile[i]:
            r.u(88)
        if level[i]:
            r.u(8)


def _scaling_list_data(r: BitReader) -> None:
    for size_id in range(4):
        for matrix_id in range(0, 6, 3 if size_id == 3 else 1):
            if not r.u(1):  # scaling_list_pred_mode_flag
                r.ue()  # scaling_list_pred_matrix_id_delta
            else:
                if size_id > 1:
                    r.se()  # scaling_list_dc_coef_minus8
                for _ in range(min(64, 1 << (4 + (size_id << 1)))):
                    r.se()  # scaling_list_delta_coef


def _st_ref_pic_set(r: BitReader, idx: int, sets: list[tuple[list[int], list[int]]]) -> None:
    """Parses st_ref_pic_set(idx) and appends its (DeltaPocS0, DeltaPocS1); eqs. 7-61 and 7-62 drop dPoc == 0."""
    if idx != 0 and r.u(1):  # inter_ref_pic_set_prediction_flag
        s0, s1 = sets[idx - 1]
        delta_rps = (1 - 2 * r.u(1)) * (r.ue() + 1)  # delta_rps_sign, abs_delta_rps_minus1
        use_delta = []
        for _ in range(len(s0) + len(s1) + 1):
            used = r.u(1)  # used_by_curr_pic_flag
            use_delta.append(1 if used else r.u(1))  # use_delta_flag
        n0, n = len(s0), len(s0) + len(s1)
        neg = [d for j in reversed(range(len(s1))) if (d := s1[j] + delta_rps) < 0 and use_delta[n0 + j]]
        neg += [delta_rps] if delta_rps < 0 and use_delta[n] else []
        neg += [d for j in range(n0) if (d := s0[j] + delta_rps) < 0 and use_delta[j]]
        pos = [d for j in reversed(range(n0)) if (d := s0[j] + delta_rps) > 0 and use_delta[j]]
        pos += [delta_rps] if delta_rps > 0 and use_delta[n] else []
        pos += [d for j in range(len(s1)) if (d := s1[j] + delta_rps) > 0 and use_delta[n0 + j]]
        sets.append((neg, pos))
        return
    negative, positive = r.ue(), r.ue()
    s0, s1, poc = [], [], 0
    for _ in range(negative):
        poc -= r.ue() + 1  # delta_poc_s0_minus1
        r.u(1)  # used_by_curr_pic_s0_flag
        s0.append(poc)
    poc = 0
    for _ in range(positive):
        poc += r.ue() + 1  # delta_poc_s1_minus1
        r.u(1)  # used_by_curr_pic_s1_flag
        s1.append(poc)
    sets.append((s0, s1))


def _hrd_parameters(r: BitReader, max_sub_layers_minus1: int, spans: list[tuple[int, int]]) -> None:
    nal, vcl = r.u(1), r.u(1)
    sub_pic = 0
    if nal or vcl:
        sub_pic = r.u(1)
        if sub_pic:
            r.u(8 + 5 + 1 + 5)
        r.u(4 + 4)  # bit_rate_scale, cpb_size_scale
        if sub_pic:
            r.u(4)
        r.u(5 + 5 + 5)
    for _ in range(max_sub_layers_minus1 + 1):
        fixed_general = r.u(1)
        fixed_cvs = 1 if fixed_general else r.u(1)
        low_delay = 0
        if fixed_cvs:
            r.ue()  # elemental_duration_in_tc_minus1
        else:
            low_delay = r.u(1)
        cpb_cnt = 0 if low_delay else r.ue()
        for present in (nal, vcl):
            if not present:
                continue
            for _ in range(cpb_cnt + 1):
                start = r.pos
                r.ue()  # bit_rate_value_minus1
                spans.append((start, r.pos))
                r.ue()  # cpb_size_value_minus1
                if sub_pic:
                    r.ue()
                    r.ue()
                r.u(1)  # cbr_flag


def _vui(r: BitReader, max_sub_layers_minus1: int, spans: list[tuple[int, int]]) -> None:
    if r.u(1) and r.u(8) == 255:  # aspect_ratio_info_present_flag, aspect_ratio_idc
        r.u(32)
    if r.u(1):  # overscan_info_present_flag
        r.u(1)
    if r.u(1):  # video_signal_type_present_flag
        r.u(3 + 1)
        if r.u(1):  # colour_description_present_flag
            r.u(24)
    if r.u(1):  # chroma_loc_info_present_flag
        r.ue()
        r.ue()
    r.u(3)  # neutral_chroma_indication_flag, field_seq_flag, frame_field_info_present_flag
    if r.u(1):  # default_display_window_flag
        for _ in range(4):
            r.ue()
    if r.u(1):  # vui_timing_info_present_flag
        r.u(64)
        if r.u(1):  # vui_poc_proportional_to_timing_flag
            r.ue()
        if r.u(1):  # vui_hrd_parameters_present_flag
            _hrd_parameters(r, max_sub_layers_minus1, spans)


def hrd_bit_rate_spans(rbsp: bytes) -> list[tuple[int, int]]:
    """Bit spans [start, end) of every bit_rate_value_minus1 of the SPS RBSP (after the 2-byte NAL header)."""
    r = BitReader(rbsp)
    r.u(4)  # sps_video_parameter_set_id
    max_sub = r.u(3)
    r.u(1)  # sps_temporal_id_nesting_flag
    _profile_tier_level(r, max_sub)
    r.ue()  # sps_seq_parameter_set_id
    if r.ue() == 3:  # chroma_format_idc
        r.u(1)
    r.ue()
    r.ue()  # pic_width/height_in_luma_samples
    if r.u(1):  # conformance_window_flag
        for _ in range(4):
            r.ue()
    r.ue()
    r.ue()  # bit_depth_luma/chroma_minus8
    log2_poc = r.ue() + 4
    ordering_present = r.u(1)
    for _ in range(max_sub + 1 if ordering_present else 1):
        r.ue()
        r.ue()
        r.ue()
    for _ in range(6):
        r.ue()  # log2_min_luma_coding_block_size_minus3 .. max_transform_hierarchy_depth_intra
    if r.u(1) and r.u(1):  # scaling_list_enabled_flag, sps_scaling_list_data_present_flag
        _scaling_list_data(r)
    r.u(2)  # amp_enabled_flag, sample_adaptive_offset_enabled_flag
    if r.u(1):  # pcm_enabled_flag
        r.u(8)
        r.ue()
        r.ue()
        r.u(1)
    num_sets = r.ue()
    sets: list[tuple[list[int], list[int]]] = []
    for i in range(num_sets):
        _st_ref_pic_set(r, i, sets)
    if r.u(1):  # long_term_ref_pics_present_flag
        for _ in range(r.ue()):
            r.u(log2_poc + 1)  # lt_ref_pic_poc_lsb_sps, used_by_curr_pic_lt_sps_flag
    r.u(2)  # sps_temporal_mvp_enabled_flag, strong_intra_smoothing_enabled_flag
    spans: list[tuple[int, int]] = []
    if r.u(1):  # vui_parameters_present_flag
        _vui(r, max_sub, spans)
    return spans


def _ue_bits(value: int) -> str:
    code = format(value + 1, "b")
    return "0" * (len(code) - 1) + code


def halve_sps(nal: bytes) -> tuple[bytes, int]:
    """The SPS NAL unit (header included) with every bit_rate_value_minus1 halved, and how many were changed."""
    header, rbsp = nal[:2], unescape(nal[2:])
    spans = hrd_bit_rate_spans(rbsp)
    if not spans:
        return nal, 0
    r = BitReader(rbsp)
    total = payload_bits(rbsp)
    out, cursor = [], 0
    for start, end in spans:
        r.pos = start
        value = r.ue()
        out.append(r.bits(cursor, start))
        out.append(_ue_bits((value + 1) // 2 - 1 if value > 0 else 0))
        cursor = end
    out.append(r.bits(cursor, total))
    return header + escape(with_trailing_bits("".join(out))), len(spans)


def rewrite(data: bytes) -> tuple[bytes, int]:
    """The stream with every SPS patched, and the number of bit_rate_value_minus1 values changed."""
    nals, count = split_annexb(data), 0
    for nal in nals:
        if h265_type(nal.data) == NAL_SPS:
            nal.data, changed = halve_sps(nal.data)
            count += changed
    return join_annexb(nals), count


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args(argv)
    try:
        out, count = rewrite(args.input.read_bytes())
    except (ValueError, IndexError) as error:
        print(f"{args.input}: {error}", file=sys.stderr)
        return 2
    if count == 0:
        print(f"{args.input}: no SPS with HRD parameters", file=sys.stderr)
        return 2
    args.output.write_bytes(out)
    print(f"{args.output}: halved {count} bit_rate_value_minus1")
    return 0


if __name__ == "__main__":
    sys.exit(main())
