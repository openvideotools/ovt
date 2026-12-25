#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Writes tiny H.264 streams for #1521 and #1538 that no encoder version changes.

I pictures are all I_PCM, P and B pictures all skipped macroblocks (CAVLC, Main profile, 64x64, no VUI and so no
bitstream_restriction). Pictures are frames or fields (PAFF), in any decode order and with any POC.

usage: gen_h264_reorder.py [--fmo-pps] OUT SPEC
  SPEC is a comma-separated list of pictures in decode order, each <kind><structure>:<poc lsb>:fn=<frame_num>
  followed by optional :ref=0 (non-reference), :idr and :rp (a recovery point SEI before it). kind is I, P or B;
  structure is t (top field), b (bottom field) or f (frame).
  --fmo-pps (#1538) adds a second PPS, id 1, with two interleaved slice groups (FMO, slice_group_map_type 0, run
  length 1) and writes the stream as Extended profile, which allows FMO. A P frame with :fmo refers to it, as two
  slices of skipped macroblocks, one per slice group.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass

WIDTH, HEIGHT = 64, 64  # frame size; a field is WIDTH x HEIGHT/2
LOG2_FRAME_NUM, LOG2_POC_LSB = 4, 6
SLICE_TYPE = {"I": 7, "P": 5, "B": 6}  # the "all slices of the picture have this type" values
I_PCM = 25


class BitWriter:
    """Big-endian bit writer with the H.264 Exp-Golomb codes (§9.1)."""

    def __init__(self) -> None:
        self.bits: list[int] = []

    def u(self, n: int, v: int) -> None:
        self.bits.extend((v >> i) & 1 for i in range(n - 1, -1, -1))

    def ue(self, v: int) -> None:
        n = (v + 1).bit_length()
        self.u(n - 1, 0)
        self.u(n, v + 1)

    def se(self, v: int) -> None:
        self.ue(2 * v - 1 if v > 0 else -2 * v)

    def align_zero(self) -> None:
        while len(self.bits) % 8:
            self.bits.append(0)

    def trailing(self) -> None:
        self.bits.append(1)
        self.align_zero()

    def data(self) -> bytes:
        return bytes(int("".join(map(str, self.bits[i : i + 8])), 2) for i in range(0, len(self.bits), 8))


def nal(ref_idc: int, nal_type: int, rbsp: bytes) -> bytes:
    """An Annex B NAL unit with emulation prevention bytes."""
    out = bytearray([(ref_idc << 5) | nal_type])
    zeros = 0
    for b in rbsp:
        if zeros >= 2 and b <= 3:
            out.append(3)
            zeros = 0
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return b"\x00\x00\x00\x01" + bytes(out)


def sps(profile_idc: int) -> bytes:
    w = BitWriter()
    w.u(8, profile_idc)  # Main (77), or Extended (88) with --fmo-pps
    w.u(8, 0)  # constraint flags
    w.u(8, 30)  # level_idc 3.0
    w.ue(0)  # seq_parameter_set_id
    w.ue(LOG2_FRAME_NUM - 4)
    w.ue(0)  # pic_order_cnt_type
    w.ue(LOG2_POC_LSB - 4)
    w.ue(2)  # max_num_ref_frames
    w.u(1, 0)  # gaps_in_frame_num_value_allowed_flag
    w.ue(WIDTH // 16 - 1)
    w.ue(HEIGHT // 32 - 1)  # pic_height_in_map_units_minus1 (map units are MB pairs)
    w.u(1, 0)  # frame_mbs_only_flag: fields allowed
    w.u(1, 0)  # mb_adaptive_frame_field_flag
    w.u(1, 1)  # direct_8x8_inference_flag
    w.u(1, 0)  # frame_cropping_flag
    w.u(1, 0)  # vui_parameters_present_flag: no bitstream_restriction
    w.trailing()
    return nal(3, 7, w.data())


def pps(pps_id: int = 0, slice_groups: int = 1) -> bytes:
    w = BitWriter()
    w.ue(pps_id)  # pic_parameter_set_id
    w.ue(0)  # seq_parameter_set_id
    w.u(1, 0)  # entropy_coding_mode_flag: CAVLC
    w.u(1, 0)  # bottom_field_pic_order_in_frame_present_flag
    w.ue(slice_groups - 1)  # num_slice_groups_minus1
    if slice_groups > 1:
        w.ue(0)  # slice_group_map_type 0: interleaved
        for _ in range(slice_groups):
            w.ue(0)  # run_length_minus1: the groups take turns, one macroblock each
    w.ue(0)  # num_ref_idx_l0_default_active_minus1
    w.ue(0)  # num_ref_idx_l1_default_active_minus1
    w.u(1, 0)  # weighted_pred_flag
    w.u(2, 0)  # weighted_bipred_idc
    w.se(0)  # pic_init_qp_minus26
    w.se(0)  # pic_init_qs_minus26
    w.se(0)  # chroma_qp_index_offset
    w.u(1, 1)  # deblocking_filter_control_present_flag
    w.u(1, 0)  # constrained_intra_pred_flag
    w.u(1, 0)  # redundant_pic_cnt_present_flag
    w.trailing()
    return nal(3, 8, w.data())


def recovery_point_sei() -> bytes:
    payload = BitWriter()
    payload.ue(0)  # recovery_frame_cnt
    payload.u(1, 1)  # exact_match_flag
    payload.u(1, 0)  # broken_link_flag
    payload.u(2, 0)  # changing_slice_group_idc
    payload.align_zero()
    body = payload.data()
    w = BitWriter()
    w.u(8, 6)  # payloadType recovery_point
    w.u(8, len(body))
    for b in body:
        w.u(8, b)
    w.trailing()
    return nal(0, 6, w.data())


@dataclass
class Picture:
    kind: str
    structure: str
    poc_lsb: int
    frame_num: int
    ref: bool = True
    idr: bool = False
    recovery_point: bool = False
    fmo: bool = False


def slice_nal(pic: Picture, seed: int, group: int = 0, groups: int = 1) -> bytes:
    field = pic.structure != "f"
    mbs = (WIDTH // 16) * (HEIGHT // 16 // (2 if field else 1))
    w = BitWriter()
    w.ue(group)  # first_mb_in_slice: macroblock `group` is the first of its interleaved slice group
    w.ue(SLICE_TYPE[pic.kind])
    w.ue(1 if pic.fmo else 0)  # pic_parameter_set_id
    w.u(LOG2_FRAME_NUM, pic.frame_num)
    w.u(1, 1 if field else 0)  # field_pic_flag
    if field:
        w.u(1, 1 if pic.structure == "b" else 0)  # bottom_field_flag
    if pic.idr:
        w.ue(0)  # idr_pic_id
    w.u(LOG2_POC_LSB, pic.poc_lsb)
    if pic.kind == "B":
        w.u(1, 1)  # direct_spatial_mv_pred_flag
    if pic.kind in "PB":
        w.u(1, 0)  # num_ref_idx_active_override_flag
        w.u(1, 0)  # ref_pic_list_modification_flag_l0
    if pic.kind == "B":
        w.u(1, 0)  # ref_pic_list_modification_flag_l1
    if pic.ref:  # dec_ref_pic_marking()
        if pic.idr:
            w.u(1, 0)  # no_output_of_prior_pics_flag
            w.u(1, 0)  # long_term_reference_flag
        else:
            w.u(1, 0)  # adaptive_ref_pic_marking_mode_flag
    w.se(0)  # slice_qp_delta
    w.ue(1)  # disable_deblocking_filter_idc
    if pic.kind == "I":
        for m in range(mbs):
            w.ue(I_PCM)
            w.align_zero()  # pcm_alignment_zero_bit
            for i in range(384):  # 256 luma + 2 x 64 chroma samples, never 0
                w.u(8, ((seed * 37 + m * 11 + i * 3) & 0xFF) or 1)
    else:
        w.ue(mbs // groups)  # mb_skip_run over the whole picture, or over this slice group
    w.trailing()
    return nal(2 if pic.ref else 0, 5 if pic.idr else 1, w.data())


def parse(spec: str) -> list[Picture]:
    pictures = []
    for item in spec.split(","):
        head, lsb, *opts = item.split(":")
        pic = Picture(kind=head[0], structure=head[1], poc_lsb=int(lsb), frame_num=-1)
        for opt in opts:
            if opt == "idr":
                pic.idr = True
            elif opt == "rp":
                pic.recovery_point = True
            elif opt.startswith("fn="):
                pic.frame_num = int(opt[3:])
            elif opt == "ref=0":
                pic.ref = False
            elif opt == "fmo":
                pic.fmo = True
            else:
                raise SystemExit(f"unknown option {opt!r} in {item!r}")
        if pic.frame_num < 0:
            raise SystemExit(f"{item!r} has no fn=")
        pictures.append(pic)
    return pictures


def main() -> None:
    args = sys.argv[1:]
    fmo_pps = bool(args) and args[0] == "--fmo-pps"
    if fmo_pps:
        args = args[1:]
    if len(args) != 2:
        raise SystemExit(__doc__)
    pictures = parse(args[1])
    if any(p.fmo and (not fmo_pps or p.kind != "P" or p.structure != "f") for p in pictures):
        raise SystemExit(":fmo needs --fmo-pps and a P frame")
    out = bytearray(sps(88 if fmo_pps else 77) + pps())
    if fmo_pps:
        out += pps(pps_id=1, slice_groups=2)
    for seed, pic in enumerate(pictures):
        if pic.recovery_point:
            out += recovery_point_sei()
        groups = 2 if pic.fmo else 1
        for group in range(groups):
            out += slice_nal(pic, seed, group, groups)
    with open(args[0], "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
