// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// H.264 slice_header_in_scalable_extension() (G.7.3.3.4 of H.264 (08/2021)): chapter 7 §7.3.4 row 22, WI-4.111; and
// slice_header_in_3davc_extension() (J.7.3.3.4), WI-4.111b. Element order follows the syntax tables line by line; the
// elements they share with slice_header() (§7.3.3) are read by the helpers of slice_header.cpp. SVC slice types are
// EP, EB and EI (slice_type 0, 1, 2, 5, 6, 7; G.7.4.3).

#include <fmt/format.h>

#include <string>
#include <string_view>

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/pps.hpp"
#include "ovt/cxx/syntax/h264/slice_header.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/h264/subset_sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "syntax/h264/h264_internal.h"
#include "syntax/h264/slice_header_internal.h"

namespace ovt::syntax::h264 {

namespace {

// pred_weight_table() with base_pred_weight_table_flag, dec_ref_pic_marking() with store_ref_base_pic_flag and
// dec_ref_base_pic_marking(): the `if (quality_id == 0)` block of G.7.3.3.4.
void read_quality0_block(BitReader& br, SyntaxBuilder& b, const NalHeader& nal, const detail::Active& a,
                         bool slice_header_restriction_flag, SliceHeader& sh) {
  detail::read_ref_idx_counts(br, b, a, sh);
  sh.ref_pic_list_modification = parse_ref_pic_list_modification(br, b, sh.slice_type, sh.num_ref_idx_l0_active_minus1,
                                                                 sh.num_ref_idx_l1_active_minus1, false);
  const uint32_t t = sh.slice_type_mod5;
  SvcSliceHeaderExtension& e = sh.svc_ext;
  if ((a.pps.weighted_pred_flag && t == kSliceP) || (a.pps.weighted_bipred_idc == 1 && t == kSliceB)) {
    if (!nal.svc.no_inter_layer_pred_flag) {
      e.base_pred_weight_table_flag = b.read_flag("base_pred_weight_table_flag");
    }
    if (nal.svc.no_inter_layer_pred_flag || !e.base_pred_weight_table_flag) {
      sh.has_pred_weight_table = true;
      sh.pred_weight_table = parse_pred_weight_table(br, b, sh.slice_type, a.sps.ChromaArrayType,
                                                     sh.num_ref_idx_l0_active_minus1, sh.num_ref_idx_l1_active_minus1);
    }
  }
  if (nal.nal_ref_idc == 0) {
    return;
  }
  sh.has_dec_ref_pic_marking = true;
  sh.dec_ref_pic_marking = parse_dec_ref_pic_marking(br, b, sh.IdrPicFlag, a.sps.max_num_ref_frames);
  if (!slice_header_restriction_flag) {
    e.store_ref_base_pic_flag = b.read_flag("store_ref_base_pic_flag");
    if ((nal.svc.use_ref_base_pic_flag || e.store_ref_base_pic_flag) && !nal.svc.idr_flag) {
      e.has_dec_ref_base_pic_marking = true;
      e.dec_ref_base_pic_marking = detail::parse_dec_ref_base_pic_marking(br, b);
    }
  }
}

// ref_layer_dq_id … scaled_ref_layer_bottom_offset: the `if (!no_inter_layer_pred_flag && quality_id == 0)` block.
void read_ref_layer(BitReader& br, SyntaxBuilder& b, const SvcSpsExtension& x, uint32_t chroma_array_type,
                    SvcSliceHeaderExtension& e) {
  e.has_ref_layer_dq_id = true;
  e.ref_layer_dq_id = b.read_ue("ref_layer_dq_id");
  // G.7.4.3.4: ref_layer_dq_id is less than DQId.
  detail::check_range(b, "ref_layer_dq_id", e.ref_layer_dq_id, 0, int64_t{e.DQId} - 1, "H.264 G.7.4.3.4");
  if (x.inter_layer_deblocking_filter_control_present_flag) {
    e.disable_inter_layer_deblocking_filter_idc = b.read_ue("disable_inter_layer_deblocking_filter_idc");
    detail::require_range(br, "disable_inter_layer_deblocking_filter_idc", e.disable_inter_layer_deblocking_filter_idc,
                          0, 6);
    if (e.disable_inter_layer_deblocking_filter_idc != 1) {
      e.inter_layer_slice_alpha_c0_offset_div2 = b.read_se("inter_layer_slice_alpha_c0_offset_div2");
      detail::require_range(br, "inter_layer_slice_alpha_c0_offset_div2", e.inter_layer_slice_alpha_c0_offset_div2, -6,
                            6);
      e.inter_layer_slice_beta_offset_div2 = b.read_se("inter_layer_slice_beta_offset_div2");
      detail::require_range(br, "inter_layer_slice_beta_offset_div2", e.inter_layer_slice_beta_offset_div2, -6, 6);
    }
  }
  e.constrained_intra_resampling_flag = b.read_flag("constrained_intra_resampling_flag");
  if (x.extended_spatial_scalability_idc == 2) {
    if (chroma_array_type > 0) {
      e.ref_layer_chroma_phase_x_plus1_flag = b.read_flag("ref_layer_chroma_phase_x_plus1_flag");
      e.ref_layer_chroma_phase_y_plus1 = static_cast<uint32_t>(b.read_u("ref_layer_chroma_phase_y_plus1", 2));
      detail::check_range(b, "ref_layer_chroma_phase_y_plus1", e.ref_layer_chroma_phase_y_plus1, 0, 2,
                          "H.264 G.7.4.3.4");
    }
    e.scaled_ref_layer_left_offset = b.read_se("scaled_ref_layer_left_offset");
    e.scaled_ref_layer_top_offset = b.read_se("scaled_ref_layer_top_offset");
    e.scaled_ref_layer_right_offset = b.read_se("scaled_ref_layer_right_offset");
    e.scaled_ref_layer_bottom_offset = b.read_se("scaled_ref_layer_bottom_offset");
  }
}

// slice_skip_flag … tcoeff_level_prediction_flag: the `if (!no_inter_layer_pred_flag)` block.
void read_inter_layer_modes(SyntaxBuilder& b, const SvcSpsExtension& x, SvcSliceHeaderExtension& e) {
  e.slice_skip_flag = b.read_flag("slice_skip_flag");
  if (e.slice_skip_flag) {
    e.num_mbs_in_slice_minus1 = b.read_ue("num_mbs_in_slice_minus1");
  } else {
    e.adaptive_base_mode_flag = b.read_flag("adaptive_base_mode_flag");
    if (!e.adaptive_base_mode_flag) {
      e.default_base_mode_flag = b.read_flag("default_base_mode_flag");
    }
    if (!e.default_base_mode_flag) {
      e.adaptive_motion_prediction_flag = b.read_flag("adaptive_motion_prediction_flag");
      if (!e.adaptive_motion_prediction_flag) {
        e.default_motion_prediction_flag = b.read_flag("default_motion_prediction_flag");
      }
    }
    e.adaptive_residual_prediction_flag = b.read_flag("adaptive_residual_prediction_flag");
    if (!e.adaptive_residual_prediction_flag) {
      e.default_residual_prediction_flag = b.read_flag("default_residual_prediction_flag");
    }
  }
  if (x.adaptive_tcoeff_level_prediction_flag) {
    e.tcoeff_level_prediction_flag = b.read_flag("tcoeff_level_prediction_flag");
  }
}

// The subset SPS's seq_parameter_set_svc_extension(); throws when the active subset SPS has none.
const SvcSpsExtension& svc_extension_of(const BitReader& br, const Sps& sps) {
  if (sps.subset == nullptr || sps.subset->extension != SubsetSpsExtension::Svc) {
    throw ParseError{std::string{detail::kRangeCode},
                     fmt::format("slice_header_in_scalable_extension: subset SPS {} has no "
                                 "seq_parameter_set_svc_extension() (profile_idc {})",
                                 sps.seq_parameter_set_id, sps.profile_idc),
                     br.bit_pos()};
  }
  return sps.subset->svc;
}

// first_mb_in_slice, slice_type and pic_parameter_set_id with the J.7.4.3.4 (§7.4.3) IDR check, then activation.
detail::Active read_3davc_slice_start(BitReader& br, SyntaxBuilder& b, const NalHeader& nal, const ParameterSets& sets,
                                      SliceHeader& sh) {
  sh.first_mb_in_slice = b.read_ue("first_mb_in_slice");
  sh.slice_type = b.read_ue("slice_type");
  detail::require_range(br, "slice_type", sh.slice_type, 0, 9);
  sh.slice_type_mod5 = static_cast<SliceType>(sh.slice_type % 5);
  sh.slice_type_name = slice_type_name(sh.slice_type);
  b.set_enum(sh.slice_type_name);
  if (sh.IdrPicFlag && sh.slice_type_mod5 != kSliceI && sh.slice_type_mod5 != kSliceSI) {
    b.diag(Severity::Error, detail::kRangeCode,
           fmt::format("slice_type = {} ({}) in an IDR picture", sh.slice_type, sh.slice_type_name), "H.264 7.4.3",
           true);
  }
  sh.pic_parameter_set_id = b.read_ue("pic_parameter_set_id");
  return detail::activate(br, b, nal, sets, sh);
}

// pre_<name>_src u(2) of the predicted branch.
uint32_t read_pre_src(SyntaxBuilder& b, std::string_view name) {
  return static_cast<uint32_t>(b.read_u(name, 2));
}

// The `avc_3d_extension_flag && slice_header_prediction_flag != 0` branch of J.7.3.3.4: the elements of Table J-1
// whose pre_*_src is not 0 come from another slice (Table J-2) and keep their defaults here.
void read_predicted_3davc(BitReader& br, SyntaxBuilder& b, const NalHeader& nal, const detail::Active& a,
                          SliceHeader& sh) {
  Avc3dSliceHeaderExtension& e = sh.avc_3d_ext;
  e.predicted = true;
  e.pre_slice_header_src = read_pre_src(b, "pre_slice_header_src");
  // J.7.4.3.4: pre_slice_header_src shall not be 0.
  detail::check_range(b, "pre_slice_header_src", e.pre_slice_header_src, 1, 3, "H.264 J.7.4.3.4");
  const uint32_t t = sh.slice_type_mod5;
  if (t == kSliceP || t == kSliceSP || t == kSliceB) {
    e.pre_ref_lists_src = read_pre_src(b, "pre_ref_lists_src");
    if (e.pre_ref_lists_src == 0) {
      sh.num_ref_idx_l0_active_minus1 = a.pps.num_ref_idx_l0_default_active_minus1;
      sh.num_ref_idx_l1_active_minus1 = a.pps.num_ref_idx_l1_default_active_minus1;
      sh.num_ref_idx_active_override_flag = b.read_flag("num_ref_idx_active_override_flag");
      if (sh.num_ref_idx_active_override_flag) {
        sh.num_ref_idx_l0_active_minus1 = b.read_ue("num_ref_idx_l0_active_minus1");
        detail::require_range(br, "num_ref_idx_l0_active_minus1", sh.num_ref_idx_l0_active_minus1, 0, kMaxRefIdx - 1);
        if (t == kSliceB) {
          sh.num_ref_idx_l1_active_minus1 = b.read_ue("num_ref_idx_l1_active_minus1");
          detail::require_range(br, "num_ref_idx_l1_active_minus1", sh.num_ref_idx_l1_active_minus1, 0, kMaxRefIdx - 1);
        }
      }
      sh.ref_pic_list_modification = parse_ref_pic_list_modification(
          br, b, sh.slice_type, sh.num_ref_idx_l0_active_minus1, sh.num_ref_idx_l1_active_minus1, true);
    }
  }
  if ((a.pps.weighted_pred_flag && (t == kSliceP || t == kSliceSP)) ||
      (a.pps.weighted_bipred_idc == 1 && t == kSliceB)) {
    e.pre_pred_weight_table_src = read_pre_src(b, "pre_pred_weight_table_src");
    if (e.pre_pred_weight_table_src == 0) {
      sh.has_pred_weight_table = true;
      sh.pred_weight_table = parse_pred_weight_table(br, b, sh.slice_type, a.sps.ChromaArrayType,
                                                     sh.num_ref_idx_l0_active_minus1, sh.num_ref_idx_l1_active_minus1);
    }
  }
  // SPEC-ASSUMPTION(#873): the weighted-prediction block closes before `if( nal_ref_idc != 0 )`; the J.7.3.3.4 table
  // lacks that closing brace.
  if (nal.nal_ref_idc != 0) {
    e.pre_dec_ref_pic_marking_src = read_pre_src(b, "pre_dec_ref_pic_marking_src");
    if (e.pre_dec_ref_pic_marking_src == 0) {
      sh.has_dec_ref_pic_marking = true;
      sh.dec_ref_pic_marking = parse_dec_ref_pic_marking(br, b, sh.IdrPicFlag, a.sps.max_num_ref_frames);
    }
  }
  sh.slice_qp_delta = b.read_se("slice_qp_delta");
  const int64_t qp = 26 + int64_t{a.pps.pic_init_qp_minus26} + sh.slice_qp_delta;
  detail::require_range(br, "SliceQPY", qp, -static_cast<int64_t>(a.sps.QpBdOffsetY), 51);
  sh.SliceQPY = static_cast<int32_t>(qp);
  b.derived("SliceQPY", sh.SliceQPY);
}

// depth_weighted_pred_flag … dps_id: the nal_unit_type 21 tail of the non-predicted branch (P, B, SP slices).
void read_3davc_tail(BitReader& br, SyntaxBuilder& b, const Sps3dAvcExtension& x, SliceHeader& sh) {
  Avc3dSliceHeaderExtension& e = sh.avc_3d_ext;
  if (e.DepthFlag) {
    e.depth_weighted_pred_flag = b.read_flag("depth_weighted_pred_flag");
  } else {
    e.dmvp_flag = b.read_flag("dmvp_flag");
    if (x.seq_view_synthesis_flag) {
      e.slice_vsp_flag = b.read_flag("slice_vsp_flag");
    }
  }
  if (x.acquisition_idc != 1 && (e.depth_weighted_pred_flag || e.dmvp_flag)) {
    e.dps_id = b.read_ue("dps_id");
    detail::require_range(br, "dps_id", e.dps_id, 0, 63);
  }
}

}  // namespace

SliceHeader parse_slice_header_in_scalable_extension(BitReader& br, SyntaxBuilder& b, const NalHeader& nal,
                                                     const ParameterSets& sets) {
  if (nal.nal_unit_type != 20 || !nal.has_svc_extension) {
    throw ParseError{std::string{detail::kRangeCode},
                     fmt::format("slice_header_in_scalable_extension() is not defined for nal_unit_type {} without "
                                 "the SVC extension header",
                                 nal.nal_unit_type),
                     br.bit_pos()};
  }
  SliceHeader sh;
  sh.svc = true;
  SvcSliceHeaderExtension& e = sh.svc_ext;
  e.DQId = (nal.svc.dependency_id << 4U) + nal.svc.quality_id;
  sh.IdrPicFlag = nal.svc.idr_flag;  // G.7.4.1.1: IdrPicFlag is idr_flag for nal_unit_type 20
  const auto start = br.mark();
  auto scope = b.scoped("slice_header_in_scalable_extension", "H.264 G.7.3.3.4");
  b.derived("DQId", e.DQId);
  sh.first_mb_in_slice = b.read_ue("first_mb_in_slice");
  sh.slice_type = b.read_ue("slice_type");
  detail::require_range(br, "slice_type", sh.slice_type, 0, 9);
  sh.slice_type_mod5 = static_cast<SliceType>(sh.slice_type % 5);
  // G.7.4.3: EP, EB and EI only.
  if (sh.slice_type_mod5 == kSliceSP || sh.slice_type_mod5 == kSliceSI) {
    throw ParseError{std::string{detail::kRangeCode},
                     fmt::format("slice_type out of range (slice_type = {}, allowed EP, EB, EI)", sh.slice_type),
                     br.bit_pos()};
  }
  sh.slice_type_name = slice_type_name(sh.slice_type);
  b.set_enum(sh.slice_type_name);
  if (sh.IdrPicFlag && sh.slice_type_mod5 != kSliceI) {
    b.diag(Severity::Error, detail::kRangeCode,
           fmt::format("slice_type = {} ({}) in an IDR picture", sh.slice_type, sh.slice_type_name), "H.264 G.7.4.3",
           true);
  }
  sh.pic_parameter_set_id = b.read_ue("pic_parameter_set_id");
  const detail::Active a = detail::activate(br, b, nal, sets, sh);
  const SvcSpsExtension& x = svc_extension_of(br, a.sps);
  // Inferred values that come from the subset SPS (G.7.4.3.4).
  e.ref_layer_chroma_phase_x_plus1_flag = x.seq_ref_layer_chroma_phase_x_plus1_flag;
  e.ref_layer_chroma_phase_y_plus1 = x.seq_ref_layer_chroma_phase_y_plus1;
  if (x.extended_spatial_scalability_idc == 1) {
    e.scaled_ref_layer_left_offset = x.seq_scaled_ref_layer_left_offset;
    e.scaled_ref_layer_top_offset = x.seq_scaled_ref_layer_top_offset;
    e.scaled_ref_layer_right_offset = x.seq_scaled_ref_layer_right_offset;
    e.scaled_ref_layer_bottom_offset = x.seq_scaled_ref_layer_bottom_offset;
  }
  e.tcoeff_level_prediction_flag = x.seq_tcoeff_level_prediction_flag;
  detail::read_picture_id(br, b, a, sh);
  detail::derive_picture(b, a.sps, sh);
  const bool quality0 = nal.svc.quality_id == 0;
  if (quality0) {
    read_quality0_block(br, b, nal, a, x.slice_header_restriction_flag, sh);
  }
  // G.7.4.3.4 allows disable_deblocking_filter_idc 0..6 in an SVC slice.
  detail::read_qp_and_filter(br, b, a, sh, 6);
  const bool inter_layer = !nal.svc.no_inter_layer_pred_flag;
  if (inter_layer && quality0) {
    read_ref_layer(br, b, x, a.sps.ChromaArrayType, e);
  }
  if (inter_layer) {
    read_inter_layer_modes(b, x, e);
  }
  if (!x.slice_header_restriction_flag && !e.slice_skip_flag) {
    e.scan_idx_start = static_cast<uint32_t>(b.read_u("scan_idx_start", 4));
    e.scan_idx_end = static_cast<uint32_t>(b.read_u("scan_idx_end", 4));
    // G.7.4.3.4: scan_idx_end >= scan_idx_start.
    detail::check_range(b, "scan_idx_end", e.scan_idx_end, e.scan_idx_start, 15, "H.264 G.7.4.3.4");
  }
  sh.header_bits = br.bit_pos();
  sh.span = br.span_since(start);
  return sh;
}

SliceHeader parse_slice_header_in_3davc_extension(BitReader& br, SyntaxBuilder& b, const NalHeader& nal,
                                                  const ParameterSets& sets) {
  if (nal.nal_unit_type != 21 || !nal.has_3davc_extension) {
    throw ParseError{std::string{detail::kRangeCode},
                     fmt::format("slice_header_in_3davc_extension() is not defined for nal_unit_type {} without the "
                                 "3D-AVC extension header",
                                 nal.nal_unit_type),
                     br.bit_pos()};
  }
  SliceHeader sh;
  sh.avc_3d = true;
  Avc3dSliceHeaderExtension& e = sh.avc_3d_ext;
  e.DepthFlag = nal.avc_3d.depth_flag;       // (7-2)
  sh.IdrPicFlag = !nal.avc_3d.non_idr_flag;  // J.7.4.1.1: the semantics of the MVC non_idr_flag
  const auto start = br.mark();
  auto scope = b.scoped("slice_header_in_3davc_extension", "H.264 J.7.3.3.4");
  b.derived("DepthFlag", e.DepthFlag ? 1 : 0);
  const detail::Active a = read_3davc_slice_start(br, b, nal, sets, sh);
  static const Sps3dAvcExtension kAbsent;
  const Sps3dAvcExtension& x = a.sps.subset != nullptr && a.sps.subset->extension == SubsetSpsExtension::Mvcd3dAvc
                                   ? a.sps.subset->avc_3d
                                   : kAbsent;
  if (x.slice_header_prediction_flag) {
    read_predicted_3davc(br, b, nal, a, sh);
  } else {
    detail::read_picture_id(br, b, a, sh);
    detail::derive_picture(b, a.sps, sh);
    detail::read_ref_idx_counts(br, b, a, sh);
    sh.ref_pic_list_modification = parse_ref_pic_list_modification(
        br, b, sh.slice_type, sh.num_ref_idx_l0_active_minus1, sh.num_ref_idx_l1_active_minus1, true);
    const uint32_t t = sh.slice_type_mod5;
    sh.has_pred_weight_table = (a.pps.weighted_pred_flag && (t == kSliceP || t == kSliceSP)) ||
                               (a.pps.weighted_bipred_idc == 1 && t == kSliceB);
    if (sh.has_pred_weight_table) {
      sh.pred_weight_table = parse_pred_weight_table(br, b, sh.slice_type, a.sps.ChromaArrayType,
                                                     sh.num_ref_idx_l0_active_minus1, sh.num_ref_idx_l1_active_minus1);
    }
    sh.has_dec_ref_pic_marking = nal.nal_ref_idc != 0;
    if (sh.has_dec_ref_pic_marking) {
      sh.dec_ref_pic_marking = parse_dec_ref_pic_marking(br, b, sh.IdrPicFlag, a.sps.max_num_ref_frames);
    }
    detail::read_qp_and_filter(br, b, a, sh, 2);
    if (t != kSliceI && t != kSliceSI) {
      read_3davc_tail(br, b, x, sh);
    }
  }
  sh.header_bits = br.bit_pos();
  sh.span = br.span_since(start);
  return sh;
}

}  // namespace ovt::syntax::h264
