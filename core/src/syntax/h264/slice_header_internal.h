// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The parts of H.264 slice_header() (§7.3.3, slice_header.cpp) that slice_header_in_scalable_extension()
// (G.7.3.3.4, svc_slice_header.cpp, WI-4.111) reads the same way, and dec_ref_base_pic_marking() (G.7.3.3.5,
// prefix_nal.cpp). Module-internal, not installed.

#ifndef OVT_SRC_SYNTAX_H264_SLICE_HEADER_INTERNAL_H
#define OVT_SRC_SYNTAX_H264_SLICE_HEADER_INTERNAL_H

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/pps.hpp"
#include "ovt/cxx/syntax/h264/prefix_nal.hpp"
#include "ovt/cxx/syntax/h264/slice_header.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"

namespace ovt::syntax::h264::detail {

/// The parameter sets a slice activated.
struct Active {
  const Pps& pps;
  const Sps& sps;
};

/// §7.3.8: pic_parameter_set_id (already in `sh`) selects the PPS, its seq_parameter_set_id the SPS (the subset SPS
/// for nal_unit_type 20 / 21). Throws ParseError SYN-H264-0010 when either is missing.
Active activate(BitReader& br, SyntaxBuilder& b, const NalHeader& nal, const ParameterSets& sets, SliceHeader& sh);
/// colour_plane_id … redundant_pic_cnt. Needs sh.IdrPicFlag.
void read_picture_id(BitReader& br, SyntaxBuilder& b, const Active& a, SliceHeader& sh);
/// MbaffFrameFlag … PictureStructure, after field_pic_flag is known.
void derive_picture(SyntaxBuilder& b, const Sps& sps, SliceHeader& sh);
/// direct_spatial_mv_pred_flag … num_ref_idx_l1_active_minus1 with the PPS defaults.
void read_ref_idx_counts(BitReader& br, SyntaxBuilder& b, const Active& a, SliceHeader& sh);
/// cabac_init_idc … slice_group_change_cycle. disable_deblocking_filter_idc ranges up to
/// `max_disable_deblocking_filter_idc`: 2 in slice_header() (§7.4.3), 6 in an SVC slice (G.7.4.3.4).
void read_qp_and_filter(BitReader& br, SyntaxBuilder& b, const Active& a, SliceHeader& sh,
                        uint32_t max_disable_deblocking_filter_idc);
/// dec_ref_base_pic_marking() (G.7.3.3.5). Throws ParseError SYN-H264-0002 on an operation above 2.
DecRefBasePicMarking parse_dec_ref_base_pic_marking(BitReader& br, SyntaxBuilder& b);

}  // namespace ovt::syntax::h264::detail

#endif  // OVT_SRC_SYNTAX_H264_SLICE_HEADER_INTERNAL_H
