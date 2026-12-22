# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/hevc_halve_bit_rate.py (WI-4.470 AT3): the patched copy equals an SPS written with halved values."""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import hevc_halve_bit_rate as halve  # noqa: E402
from bitstream import (  # noqa: E402
    BitReader,
    BitWriter,
    escape,
    h265_type,
    split_annexb,
    unescape,
    with_trailing_bits,
)


def sps_nal(rates: tuple[int, int], max_sub: int = 0, sub_pic: bool = False) -> bytes:
    """An H.265 SPS NAL unit whose NAL and VCL HRDs carry bit_rate_value_minus1 = `rates` (one CPB each)."""
    w = BitWriter()
    w.u(4, 0)
    w.u(3, max_sub)
    w.u(1, 1)
    w.u(88, 1 << 80)  # general profile / tier / compatibility flags
    w.u(8, 93)  # general_level_idc
    for _ in range(max_sub):
        w.u(1, 1)  # sub_layer_profile_present_flag
        w.u(1, 1)  # sub_layer_level_present_flag
    if max_sub:
        for _ in range(max_sub, 8):
            w.u(2, 0)
    for _ in range(max_sub):
        w.u(88, 0)
        w.u(8, 90)
    w.ue(0)  # sps_seq_parameter_set_id
    w.ue(1)  # chroma_format_idc
    w.ue(416)
    w.ue(240)
    w.u(1, 0)  # conformance_window_flag
    w.ue(0)
    w.ue(0)
    w.ue(4)  # log2_max_pic_order_cnt_lsb_minus4
    w.u(1, 1)  # sub_layer_ordering_info_present_flag
    for _ in range(max_sub + 1):
        w.ue(4)
        w.ue(2)
        w.ue(0)
    for value in (0, 3, 0, 3, 2, 2):
        w.ue(value)
    w.u(1, 0)  # scaling_list_enabled_flag
    w.u(2, 0b11)  # amp, sao
    w.u(1, 0)  # pcm_enabled_flag
    w.ue(3)  # num_short_term_ref_pic_sets
    w.ue(1)  # set 0: one negative picture
    w.ue(0)
    w.ue(0)
    w.u(1, 1)
    w.u(1, 1)  # set 1: inter_ref_pic_set_prediction_flag
    w.u(1, 0)  # delta_rps_sign
    w.ue(0)  # abs_delta_rps_minus1
    w.u(1, 1)  # used_by_curr_pic_flag[0]
    w.u(1, 0)  # used_by_curr_pic_flag[1]
    w.u(1, 1)  # use_delta_flag[1]
    w.u(1, 1)  # set 2: inter, deltaRps = +1; set 1 is {+1} (set 0 {-1} + 1 gave dPoc 0, dropped by eq. 7-61)
    w.u(1, 0)
    w.ue(0)
    w.u(1, 1)  # used_by_curr_pic_flag[0]
    w.u(1, 0)  # used_by_curr_pic_flag[1]
    w.u(1, 1)  # use_delta_flag[1]
    w.u(1, 1)  # long_term_ref_pics_present_flag
    w.ue(1)
    w.u(8, 5)  # lt_ref_pic_poc_lsb_sps (log2_max_poc_lsb = 8)
    w.u(1, 1)
    w.u(2, 0b11)  # temporal mvp, strong intra smoothing
    w.u(1, 1)  # vui_parameters_present_flag
    w.u(1, 1)  # aspect_ratio_info_present_flag
    w.u(8, 255)
    w.u(32, 0x00010001)
    w.u(1, 0)  # overscan
    w.u(1, 1)  # video_signal_type_present_flag
    w.u(4, 5)
    w.u(1, 1)
    w.u(24, 0x010101)
    w.u(1, 0)  # chroma_loc_info_present_flag
    w.u(3, 0)
    w.u(1, 0)  # default_display_window_flag
    w.u(1, 1)  # vui_timing_info_present_flag
    w.u(64, (1001 << 32) | 60000)
    w.u(1, 0)  # vui_poc_proportional_to_timing_flag
    w.u(1, 1)  # vui_hrd_parameters_present_flag
    w.u(1, 1)  # nal_hrd_parameters_present_flag
    w.u(1, 1)  # vcl_hrd_parameters_present_flag
    w.u(1, int(sub_pic))
    if sub_pic:
        w.u(19, 0)
    w.u(8, 0x24)  # bit_rate_scale, cpb_size_scale
    if sub_pic:
        w.u(4, 1)
    w.u(15, 0)
    for _ in range(max_sub + 1):
        w.u(1, 0)  # fixed_pic_rate_general_flag
        w.u(1, 0)  # fixed_pic_rate_within_cvs_flag
        w.u(1, 0)  # low_delay_hrd_flag
        w.ue(0)  # cpb_cnt_minus1
        for rate in rates:  # the NAL, then the VCL sub_layer_hrd_parameters()
            w.ue(rate)
            w.ue(7000 + max_sub)  # cpb_size_value_minus1 never changes
            if sub_pic:
                w.ue(3)
                w.ue(4)
            w.u(1, 1)
    bits = "".join(w.bits)
    return bytes([0x42, 0x01]) + escape(with_trailing_bits(bits))


def rates_of(nal: bytes) -> list[int]:
    rbsp = unescape(nal[2:])
    return [BitReader(rbsp, start).ue() for start, _ in halve.hrd_bit_rate_spans(rbsp)]


@pytest.mark.parametrize("max_sub,sub_pic", [(0, False), (2, False), (0, True), (1, True)])
def test_halved_sps_equals_an_sps_written_with_halved_values(max_sub: int, sub_pic: bool) -> None:
    rates = (1561, 1000)
    out, count = halve.halve_sps(sps_nal(rates, max_sub, sub_pic))
    assert count == 2 * (max_sub + 1)
    expected = sps_nal(((rates[0] + 1) // 2 - 1, (rates[1] + 1) // 2 - 1), max_sub, sub_pic)
    assert out == expected
    assert rates_of(out) == [780, 499] * (max_sub + 1)


def test_zero_stays_zero_and_the_stream_round_trips() -> None:
    start = b"\x00\x00\x00\x01"
    stream = start + sps_nal((0, 1)) + start + bytes([0x40, 0x01, 0x0C]) + start + bytes([0x26, 0x01, 0xAF])
    out, count = halve.rewrite(stream)
    assert count == 2
    nals = split_annexb(out)
    assert [h265_type(n.data) for n in nals] == [33, 32, 19]
    assert rates_of(nals[0].data) == [0, 0]
    assert nals[1].data == bytes([0x40, 0x01, 0x0C]) and nals[2].data == bytes([0x26, 0x01, 0xAF])


def test_a_stream_without_hrd_parameters_is_refused(tmp_path: Path) -> None:
    src = tmp_path / "in.bit"
    src.write_bytes(b"\x00\x00\x00\x01" + bytes([0x40, 0x01, 0x0C]))
    assert halve.main([str(src), str(tmp_path / "out.bit")]) == 2
    assert not (tmp_path / "out.bit").exists()
