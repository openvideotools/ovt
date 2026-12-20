// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.111b: H.264 seq_parameter_set_3davc_extension() (J.7.3.2.1.5, with depth_ranges(), 3dv_acquisition_element()
// and vsp_param() of J.7.3.2.13) and slice_header_in_3davc_extension() (J.7.3.3.4), clause letters of H.264
// (08/2021). No 3D-AVC stream is in the corpus and no open parser reads these structures, so the oracle is a writer
// that follows the syntax tables (WI-4.111 acceptance test 3): every parsed value equals the writer's input.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "index/builder_internal.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/rbsp.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/pps.hpp"
#include "ovt/cxx/syntax/h264/slice_header.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/h264/subset_sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "syntax/common/syntax_node_buffer.h"

namespace {

using ovt::BitReader;
using ovt::ParseError;
using ovt::syntax::SyntaxBuilder;
using ovt::syntax::SyntaxNodeData;
namespace h264 = ovt::syntax::h264;

// ---- writer and harness (as in test_syntax_h264_svc_mvc.cpp) ------------------------------------------------------

/// Writes spec descriptors MSB first; nal_bytes() adds emulation prevention.
class BitWriter {
 public:
  void u(unsigned n, uint64_t v) {
    for (unsigned i = n; i-- > 0;) {
      bits_.push_back(((v >> i) & 1U) != 0);
    }
  }
  void flag(bool v) { u(1, v ? 1 : 0); }
  void ue(uint32_t v) {
    const uint64_t code = uint64_t{v} + 1;
    unsigned len = 0;
    while ((code >> len) > 1) {
      ++len;
    }
    u(len, 0);
    u(len + 1, code);
  }
  void ues(std::initializer_list<uint32_t> vs) {
    for (const uint32_t v : vs) {
      ue(v);
    }
  }
  void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * int64_t{v})); }
  void nal(unsigned ref_idc, unsigned type) { u(8, (ref_idc << 5U) | type); }
  void trailing() {
    u(1, 1);
    while (bits_.size() % 8 != 0) {
      u(1, 0);
    }
  }
  [[nodiscard]] size_t bits() const noexcept { return bits_.size(); }
  [[nodiscard]] std::vector<uint8_t> nal_bytes() const {
    std::vector<uint8_t> out;
    unsigned zeros = 0;
    for (size_t i = 0; i < bits_.size(); i += 8) {
      uint8_t b = 0;
      for (size_t k = i; k < i + 8 && k < bits_.size(); ++k) {
        b = static_cast<uint8_t>(b | (bits_[k] ? 0x80U >> (k - i) : 0U));
      }
      if (zeros >= 2 && b <= 3) {
        out.push_back(3);
        zeros = 0;
      }
      out.push_back(b);
      zeros = b == 0 ? zeros + 1 : 0;
    }
    return out;
  }

 private:
  std::vector<bool> bits_;
};

/// seq_parameter_set_data() of a 176x144 4:2:0 stream, frame_num u(4), pic_order_cnt_type 0 with
/// pic_order_cnt_lsb u(6), 4 references; profile 139 has the chroma / bit-depth block.
void write_sps_data(BitWriter& w, uint32_t profile_idc, uint32_t id) {
  w.u(8, profile_idc);
  w.u(16, 30);  // constraint flags, level_idc
  w.ue(id);
  if (profile_idc == 139) {
    w.ues({1, 0, 0});  // chroma_format_idc, bit depths
    w.u(2, 0);
  }
  w.ues({0, 0, 2, 4});
  w.flag(false);
  w.ues({10, 8});
  w.u(4, 0b1100);  // frame_mbs_only_flag, direct_8x8_inference_flag, no cropping, no VUI
}

struct PpsOpts {
  uint32_t id = 0;
  uint32_t sps_id = 0;
  bool weighted_pred = false;
  bool deblocking_control = false;
};

/// CAVLC, one slice group, one reference by default, pic_init_qp 26.
std::vector<uint8_t> make_pps(const PpsOpts& o) {
  BitWriter w;
  w.nal(3, 8);
  w.ues({o.id, o.sps_id});
  w.u(2, 0);
  w.ues({0, 0, 0});
  w.flag(o.weighted_pred);
  w.u(2, 0);
  w.ues({0, 0, 0});  // pic_init_qp_minus26, pic_init_qs_minus26, chroma_qp_index_offset as se(0)
  w.flag(o.deblocking_control);
  w.u(2, 0);
  w.trailing();
  return w.nal_bytes();
}

void collect_diags(const SyntaxNodeData* n, std::vector<std::string>& out) {
  for (const auto* d = n->first_diag; d != nullptr; d = d->next) {
    out.emplace_back(d->code);
  }
  for (const SyntaxNodeData* c = n->first_child; c != nullptr; c = c->next_sibling) {
    collect_diags(c, out);
  }
}

const SyntaxNodeData* find_node(const SyntaxNodeData* n, std::string_view name) {
  if (n == nullptr || (n->name == name && !n->array_element)) {
    return n;
  }
  for (const SyntaxNodeData* c = n->first_child; c != nullptr; c = c->next_sibling) {
    if (const SyntaxNodeData* hit = find_node(c, name); hit != nullptr) {
      return hit;
    }
  }
  return nullptr;
}

struct Parsed {
  std::optional<h264::SliceHeader> slice;
  std::optional<ParseError> error;
  ovt::syntax::SyntaxNodeBuffer tree;
  std::vector<std::string> diags;
  [[nodiscard]] const SyntaxNodeData* node(std::string_view name) const { return find_node(tree.root(), name); }
};

/// Subset SPS (with Sps::subset, as the index keeps it) and PPS store.
class Sets {
 public:
  void add(const std::vector<uint8_t>& nal) {
    const auto rbsp = ovt::rbsp_from_nal(nal).rbsp;
    BitReader br(rbsp);
    SyntaxBuilder b(br);
    if (h264::parse_nal_header(br, b).nal_unit_type == 8) {
      pps_.push_back(std::make_unique<h264::Pps>(h264::parse_pps(br, b, sets_.subset_sps)));
      sets_.pps.entries.at(pps_.back()->pic_parameter_set_id) = pps_.back().get();
      return;
    }
    auto subset = std::make_shared<h264::SubsetSps>(h264::parse_subset_sps(br, b));
    sps_.push_back(std::make_unique<h264::Sps>(subset->sps));
    sps_.back()->subset = subset;
    sets_.subset_sps.entries.at(sps_.back()->seq_parameter_set_id) = sps_.back().get();
  }

  [[nodiscard]] Parsed parse(const std::vector<uint8_t>& nal, bool recording = true) const {
    Parsed p;
    const auto rbsp = ovt::rbsp_from_nal(nal).rbsp;
    BitReader br(rbsp);
    SyntaxBuilder b(br);
    b.set_recording(recording);
    try {
      const h264::NalHeader h = h264::parse_nal_header(br, b);
      p.slice = h264::parse_slice_layer(br, b, h, sets_);
    } catch (const ParseError& e) {
      p.error = e;
    }
    p.tree = b.finish();
    if (p.tree.root() != nullptr) {
      collect_diags(p.tree.root(), p.diags);
    }
    return p;
  }

 private:
  std::vector<std::unique_ptr<h264::Sps>> sps_;
  std::vector<std::unique_ptr<h264::Pps>> pps_;
  h264::ParameterSets sets_;
};

// The H.264 dispatch of the builder over Annex B bytes, keeping the module-internal unit and frame records.
std::unique_ptr<ovt::index::BuilderCore> index_bytes(std::span<const uint8_t> data) {
  auto core = std::make_unique<ovt::index::BuilderCore>();
  const std::unique_ptr<ovt::index::CodecDispatch> dispatch = ovt::index::make_h264_dispatch();
  ovt::syntax::scan_annexb(data, 0, ovt::syntax::kNoContainerSample, [&](const ovt::syntax::ScannedUnit& u) {
    ovt::index::UnitRec rec;
    rec.file_offset = u.file_offset;
    rec.length = u.bytes.size();
    rec.prefix_span = u.prefix_span;
    core->units.push_back(std::move(rec));
    dispatch->on_unit(*core, static_cast<uint32_t>(core->units.size() - 1), u.bytes);
  });
  dispatch->end_of_stream(*core);
  core->finish_frame();
  return core;
}

using Refs = std::vector<std::vector<uint32_t>>;

// ---- subset SPS (profile 139) -------------------------------------------------------------------------------------

struct MvcdView {
  uint32_t view_id = 0;
  bool depth = true;
  bool texture = true;
};

/// subset_seq_parameter_set_rbsp() up to the end of seq_parameter_set_mvcd_extension() and its VUI flags. A view with
/// depth (other than view 0) has anchor and non-anchor L0 lists {view 0's id}, empty L1 lists (I.7.3.2.1.5).
void write_mvcd_part(BitWriter& w, uint32_t id, const std::vector<MvcdView>& views) {
  w.nal(3, 15);
  write_sps_data(w, 139, id);
  w.u(1, 1);  // bit_equal_to_one
  w.ue(static_cast<uint32_t>(views.size() - 1));
  for (const MvcdView& v : views) {
    w.ue(v.view_id);
    w.flag(v.depth);
    w.flag(v.texture);
  }
  for (int pass = 0; pass < 2; ++pass) {  // anchor, then non-anchor
    for (size_t i = 1; i < views.size(); ++i) {
      if (views[i].depth) {
        w.ue(1);
        w.ue(views[0].view_id);
        w.ue(0);
      }
    }
  }
  w.ue(0);        // num_level_values_signalled_minus1
  w.u(8, 30);     // level_idc
  w.ue(0);        // num_applicable_ops_minus1
  w.u(3, 0);      // applicable_op_temporal_id
  w.ue(0);        // applicable_op_num_target_views_minus1
  w.ue(0);        // applicable_op_target_view_id
  w.flag(true);   // applicable_op_depth_flag
  w.flag(true);   // applicable_op_texture_flag
  w.ue(0);        // applicable_op_num_texture_views_minus1
  w.ue(1);        // applicable_op_num_depth_views
  w.flag(false);  // mvcd_vui_parameters_present_flag
  w.flag(false);  // texture_vui_parameters_present_flag
}

/// Views 0 (texture and depth), 3 (depth only) and 5 (texture only): NumDepthViews 2, AllViewsPairedFlag 0. The 3D-AVC
/// extension has 3dv_acquisition_idc 1 with both depth ranges and VSP parameters, reduced resolution, depth cropping,
/// two grid positions, view synthesis and the texture reference lists of view 5.
std::vector<uint8_t> make_full_subset_sps(uint32_t id) {
  BitWriter w;
  write_mvcd_part(w, id, {{0, true, true}, {3, true, false}, {5, false, true}});
  w.ue(1);       // 3dv_acquisition_idc
  w.ue(0);       // view_id_3dv[0]
  w.ue(3);       // view_id_3dv[1]
  w.flag(true);  // z_near_flag
  w.flag(true);  // z_far_flag
  // ZNear: element_equal_flag 0, two entries with a 10-bit mantissa.
  w.flag(false);
  w.u(5, 9);
  w.flag(false);
  w.u(7, 31);
  w.u(10, 0x2AB);
  w.flag(true);
  w.u(7, 30);
  w.u(10, 5);
  // ZFar: element_equal_flag 1, one entry with a 32-bit mantissa.
  w.flag(true);
  w.u(5, 31);
  w.flag(false);
  w.u(7, 40);
  w.u(32, 0xDEADBEEF);
  // vsp_param( 2, 2, 0 ): i = 1, j = 0.
  w.ue(7);
  w.ue(0);
  w.ue(300);
  w.ue(2);
  w.flag(true);  // reduced_resolution_flag
  for (const uint32_t v : {4U, 3U, 2U, 1023U, 31U, 0U}) {
    w.ue(v);
  }
  w.flag(true);  // depth_frame_cropping_flag
  for (const uint32_t v : {1U, 2U, 3U, 4U}) {
    w.ue(v);
  }
  w.ue(2);  // grid_pos_num_views
  w.ue(0);
  w.se(-3);
  w.se(4);
  w.ue(3);
  w.se(5);
  w.se(-6);
  w.flag(false);  // slice_header_prediction_flag
  w.flag(true);   // seq_view_synthesis_flag
  w.flag(true);   // alc_sps_enable_flag
  w.flag(false);  // enable_rle_skip_flag
  // !AllViewsPairedFlag: texture lists of view order index 2 (view 5) only.
  w.ue(2);
  w.ue(0);
  w.ue(3);
  w.ue(0);
  w.ue(1);
  w.ue(0);
  w.ue(1);
  w.ue(3);
  w.flag(false);  // additional_extension2_flag
  w.trailing();
  return w.nal_bytes();
}

/// Views 0 and 3, both with texture and depth (AllViewsPairedFlag 1), 3dv_acquisition_idc 0, no reduced resolution,
/// cropping or grid positions; `prediction` sets slice_header_prediction_flag.
std::vector<uint8_t> make_paired_subset_sps(uint32_t id, bool prediction) {
  BitWriter w;
  write_mvcd_part(w, id, {{0, true, true}, {3, true, true}});
  w.ue(0);  // 3dv_acquisition_idc
  w.ue(0);
  w.ue(3);
  w.flag(false);  // reduced_resolution_flag
  w.flag(false);  // depth_frame_cropping_flag
  w.ue(0);        // grid_pos_num_views
  w.flag(prediction);
  w.flag(false);  // seq_view_synthesis_flag
  w.flag(false);  // alc_sps_enable_flag
  w.flag(true);   // enable_rle_skip_flag
  w.flag(false);  // additional_extension2_flag
  w.trailing();
  return w.nal_bytes();
}

struct Avc3dHeader {
  unsigned ref_idc = 3;
  uint32_t view_idx = 1;
  bool depth = false;
  bool non_idr = true;
  uint32_t temporal_id = 0;
};

void write_3davc_header(BitWriter& w, const Avc3dHeader& h) {
  w.nal(h.ref_idc, 21);
  w.flag(true);  // avc_3d_extension_flag
  w.u(8, h.view_idx);
  w.flag(h.depth);
  w.flag(h.non_idr);
  w.u(3, h.temporal_id);
  w.flag(!h.non_idr);  // anchor_pic_flag
  w.flag(true);        // inter_view_flag
}

/// Subset SPS 1 (full), 2 (paired, predicted), 3 (paired); PPS 1 → 1 with weighted prediction and deblocking control,
/// PPS 2 → 2 with weighted prediction, PPS 3 → 3.
Sets make_sets() {
  Sets s;
  s.add(make_full_subset_sps(1));
  s.add(make_paired_subset_sps(2, true));
  s.add(make_paired_subset_sps(3, false));
  s.add(make_pps({.id = 1, .sps_id = 1, .weighted_pred = true, .deblocking_control = true}));
  s.add(make_pps({.id = 2, .sps_id = 2, .weighted_pred = true}));
  s.add(make_pps({.id = 3, .sps_id = 3}));
  return s;
}

h264::SubsetSps parse_subset(const std::vector<uint8_t>& nal, Parsed& out) {
  const auto rbsp = ovt::rbsp_from_nal(nal).rbsp;
  BitReader br(rbsp);
  SyntaxBuilder b(br);
  (void)h264::parse_nal_header(br, b);
  h264::SubsetSps s = h264::parse_subset_sps(br, b);
  CHECK(br.bit_pos() == rbsp.size() * 8);  // consumed through rbsp_trailing_bits()
  out.tree = b.finish();
  collect_diags(out.tree.root(), out.diags);
  return s;
}

}  // namespace

TEST_CASE("h264_3davc_subset_sps: AT3 every element of seq_parameter_set_3davc_extension() round-trips",
          "[syntax][h264][3davc][fast]") {
  Parsed p;
  const h264::SubsetSps s = parse_subset(make_full_subset_sps(1), p);
  CHECK(p.diags.empty());  // no SYN-H264-0071
  CHECK(p.node("subset_sps_extension") == nullptr);
  CHECK(p.node("seq_parameter_set_3davc_extension") != nullptr);
  CHECK(p.node("depth_ranges") != nullptr);
  CHECK(p.node("3dv_acquisition_element") != nullptr);
  CHECK(p.node("vsp_param") != nullptr);
  REQUIRE(s.extension == h264::SubsetSpsExtension::Mvcd3dAvc);
  CHECK(s.mvc.view_id == std::vector<uint32_t>{0, 3, 5});
  CHECK(s.mvc.NumDepthViews == 2);
  CHECK(s.mvc.level_values.at(0).ops.at(0).num_depth_views == 1);
  const h264::Sps3dAvcExtension& x = s.avc_3d;
  CHECK(x.acquisition_idc == 1);
  CHECK(x.view_id == std::vector<uint32_t>{0, 3});
  REQUIRE(x.z_near_flag);
  CHECK_FALSE(x.z_near.element_equal_flag);
  CHECK(x.z_near.mantissa_len_minus1 == 9);
  CHECK(x.z_near.sign0 == std::vector<bool>{false, true});
  CHECK(x.z_near.exponent0 == std::vector<uint32_t>{31, 30});
  CHECK(x.z_near.mantissa0 == std::vector<uint32_t>{0x2AB, 5});
  REQUIRE(x.z_far_flag);
  CHECK(x.z_far.element_equal_flag);
  CHECK(x.z_far.mantissa_len_minus1 == 31);
  CHECK(x.z_far.sign0 == std::vector<bool>{false});
  CHECK(x.z_far.exponent0 == std::vector<uint32_t>{40});
  CHECK(x.z_far.mantissa0 == std::vector<uint32_t>{0xDEADBEEF});
  REQUIRE(x.vsp_param.size() == 1);
  CHECK((x.vsp_param[0].i == 1 && x.vsp_param[0].j == 0));
  CHECK(x.vsp_param[0].disparity_diff_wji == 7);
  CHECK(x.vsp_param[0].disparity_diff_oji == 0);
  CHECK(x.vsp_param[0].disparity_diff_wij == 300);
  CHECK(x.vsp_param[0].disparity_diff_oij == 2);
  CHECK(x.reduced_resolution_flag);
  CHECK(x.depth_pic_width_in_mbs_minus1 == 4);
  CHECK(x.depth_pic_height_in_map_units_minus1 == 3);
  CHECK(x.depth_hor_mult_minus1 == 2);
  CHECK(x.depth_ver_mult_minus1 == 1023);
  CHECK(x.depth_hor_rsh == 31);
  CHECK(x.depth_ver_rsh == 0);
  CHECK(x.depth_frame_cropping_flag);
  CHECK(x.depth_frame_crop_left_offset == 1);
  CHECK(x.depth_frame_crop_right_offset == 2);
  CHECK(x.depth_frame_crop_top_offset == 3);
  CHECK(x.depth_frame_crop_bottom_offset == 4);
  CHECK(x.grid_pos_view_id == std::vector<uint32_t>{0, 3});
  CHECK(x.grid_pos_x == std::vector<int32_t>{-3, 5});
  CHECK(x.grid_pos_y == std::vector<int32_t>{4, -6});
  CHECK_FALSE(x.slice_header_prediction_flag);
  CHECK(x.seq_view_synthesis_flag);
  CHECK(x.alc_sps_enable_flag);
  CHECK_FALSE(x.enable_rle_skip_flag);
  CHECK_FALSE(x.AllViewsPairedFlag);
  // View order index 1 (view 3, depth only) keeps the MVCD extension's lists; index 2 (view 5) has its own.
  CHECK(x.anchor_ref_l0 == Refs{{}, {0}, {0, 3}});
  CHECK(x.anchor_ref_l1 == Refs{{}, {}, {}});
  CHECK(x.non_anchor_ref_l0 == Refs{{}, {0}, {0}});
  CHECK(x.non_anchor_ref_l1 == Refs{{}, {}, {3}});
  CHECK_FALSE(s.additional_extension2_flag);

  SECTION("paired views: no texture lists, the MVCD lists inferred") {
    Parsed q;
    const h264::SubsetSps t = parse_subset(make_paired_subset_sps(2, true), q);
    CHECK(q.diags.empty());
    CHECK(t.avc_3d.AllViewsPairedFlag);
    CHECK(t.avc_3d.acquisition_idc == 0);
    CHECK(q.node("depth_ranges") == nullptr);
    CHECK(t.avc_3d.depth_hor_mult_minus1 == 1);  // inferred (J.7.4.2.1.5)
    CHECK(t.avc_3d.slice_header_prediction_flag);
    CHECK(t.avc_3d.enable_rle_skip_flag);
    CHECK(t.avc_3d.anchor_ref_l0 == Refs{{}, {0}});
    CHECK(t.avc_3d.non_anchor_ref_l1 == Refs{{}, {}});
  }
  SECTION("no depth views: only the ALC and RLE flags") {
    BitWriter w;
    write_mvcd_part(w, 4, {{0, false, true}, {1, false, true}});
    w.flag(true);   // alc_sps_enable_flag
    w.flag(false);  // enable_rle_skip_flag
    // AllViewsPairedFlag 0: texture lists of view order index 1.
    w.ue(1);
    w.ue(0);
    w.ue(0);
    w.ue(0);
    w.ue(0);
    w.flag(false);
    w.trailing();
    Parsed q;
    const h264::SubsetSps t = parse_subset(w.nal_bytes(), q);
    CHECK(q.diags.empty());
    CHECK(t.mvc.NumDepthViews == 0);
    CHECK(t.avc_3d.alc_sps_enable_flag);
    CHECK(t.avc_3d.anchor_ref_l0 == Refs{{}, {0}});
    CHECK(t.avc_3d.non_anchor_ref_l0 == Refs{{}, {}});
  }
}

TEST_CASE("h264_3davc_slice_header: AT3 slice_header_in_3davc_extension() round-trips", "[syntax][h264][3davc][fast]") {
  const Sets s = make_sets();

  SECTION("texture P slice: lists, weights, marking, deblocking, dmvp_flag and slice_vsp_flag") {
    BitWriter w;
    write_3davc_header(w, {.view_idx = 1, .temporal_id = 2});
    w.ue(0);       // first_mb_in_slice
    w.ue(5);       // slice_type P
    w.ue(1);       // pic_parameter_set_id
    w.u(4, 3);     // frame_num
    w.u(6, 6);     // pic_order_cnt_lsb
    w.flag(true);  // num_ref_idx_active_override_flag
    w.ue(1);
    w.flag(true);  // ref_pic_list_modification_flag_l0
    w.ue(4);       // modification_of_pic_nums_idc 4
    w.ue(0);       // abs_diff_view_idx_minus1
    w.ue(3);
    w.ue(0);  // luma_log2_weight_denom
    w.ue(0);  // chroma_log2_weight_denom
    for (int i = 0; i < 2; ++i) {
      w.flag(false);
      w.flag(false);
    }
    w.flag(false);  // adaptive_ref_pic_marking_mode_flag
    w.se(-2);       // slice_qp_delta
    w.ue(0);        // disable_deblocking_filter_idc
    w.se(1);
    w.se(-1);
    w.flag(true);  // dmvp_flag
    w.flag(true);  // slice_vsp_flag (seq_view_synthesis_flag); 3dv_acquisition_idc 1: no dps_id
    const size_t header_end = w.bits();
    w.trailing();
    w.u(8, 0xA5);
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    const h264::SliceHeader& sh = *p.slice;
    CHECK(sh.avc_3d);
    CHECK(sh.uses_subset_sps);
    CHECK(sh.seq_parameter_set_id == 1);
    CHECK_FALSE(sh.IdrPicFlag);
    CHECK(sh.frame_num == 3);
    CHECK(sh.pic_order_cnt_lsb == 6);
    CHECK(sh.num_ref_idx_l0_active_minus1 == 1);
    CHECK(sh.ref_pic_list_modification.mvc);
    REQUIRE(sh.ref_pic_list_modification.ops_l0.size() == 1);
    CHECK(sh.ref_pic_list_modification.ops_l0[0].modification_of_pic_nums_idc == 4);
    CHECK(sh.has_pred_weight_table);
    CHECK(sh.has_dec_ref_pic_marking);
    CHECK(sh.SliceQPY == 24);
    CHECK(sh.slice_alpha_c0_offset_div2 == 1);
    CHECK(sh.slice_beta_offset_div2 == -1);
    const h264::Avc3dSliceHeaderExtension& e = sh.avc_3d_ext;
    CHECK_FALSE(e.predicted);
    CHECK_FALSE(e.DepthFlag);
    CHECK(e.dmvp_flag);
    CHECK(e.slice_vsp_flag);
    CHECK_FALSE(e.depth_weighted_pred_flag);
    CHECK(e.dps_id == 0);
    CHECK(sh.header_bits == header_end);
    CHECK(p.node("slice_header_in_3davc_extension") != nullptr);
    CHECK(p.node("slice_layer_extension_bytes") == nullptr);
    CHECK(p.node("slice_data") != nullptr);
    CHECK(p.diags.empty());  // no SYN-H264-0070
    const Parsed quiet = s.parse(w.nal_bytes(), false);
    REQUIRE(quiet.slice.has_value());
    CHECK(quiet.slice->header_bits == header_end);
  }
  SECTION("depth B slice: depth_weighted_pred_flag and dps_id (3dv_acquisition_idc 0)") {
    BitWriter w;
    write_3davc_header(w, {.ref_idc = 0, .view_idx = 1, .depth = true});
    w.ue(0);
    w.ue(1);  // slice_type B
    w.ue(3);
    w.u(4, 2);
    w.u(6, 4);
    w.flag(true);   // direct_spatial_mv_pred_flag
    w.flag(false);  // num_ref_idx_active_override_flag
    w.flag(false);  // ref_pic_list_modification_flag_l0
    w.flag(false);  // ref_pic_list_modification_flag_l1
    w.se(0);
    w.flag(true);  // depth_weighted_pred_flag
    w.ue(17);      // dps_id
    const size_t header_end = w.bits();
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    const h264::SliceHeader& sh = *p.slice;
    CHECK(sh.direct_spatial_mv_pred_flag);
    CHECK_FALSE(sh.has_dec_ref_pic_marking);
    CHECK(sh.avc_3d_ext.DepthFlag);
    CHECK(sh.avc_3d_ext.depth_weighted_pred_flag);
    CHECK_FALSE(sh.avc_3d_ext.dmvp_flag);
    CHECK(sh.avc_3d_ext.dps_id == 17);
    CHECK(sh.header_bits == header_end);
    CHECK(p.diags.empty());
  }
  SECTION("IDR I slice: idr_pic_id, no 3D-AVC tail") {
    BitWriter w;
    write_3davc_header(w, {.view_idx = 2, .non_idr = false});
    w.ue(0);
    w.ue(7);  // slice_type I
    w.ue(1);
    w.u(4, 0);
    w.ue(5);  // idr_pic_id
    w.u(6, 0);
    w.flag(false);  // no_output_of_prior_pics_flag
    w.flag(true);   // long_term_reference_flag
    w.se(0);
    w.ue(1);  // disable_deblocking_filter_idc 1: no offsets
    const size_t header_end = w.bits();
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    CHECK(p.slice->IdrPicFlag);
    CHECK(p.slice->idr_pic_id == 5);
    CHECK(p.slice->dec_ref_pic_marking.long_term_reference_flag);
    CHECK(p.slice->disable_deblocking_filter_idc == 1);
    CHECK(p.slice->header_bits == header_end);
    CHECK(p.diags.empty());
  }
  SECTION("predicted slice header: the pre_*_src branch") {
    BitWriter w;
    write_3davc_header(w, {.ref_idc = 2, .view_idx = 1, .depth = true});
    w.ue(0);
    w.ue(0);  // slice_type P
    w.ue(2);
    w.u(2, 2);     // pre_slice_header_src
    w.u(2, 0);     // pre_ref_lists_src: the lists follow
    w.flag(true);  // num_ref_idx_active_override_flag
    w.ue(2);
    w.flag(false);  // ref_pic_list_modification_flag_l0
    w.u(2, 1);      // pre_pred_weight_table_src: taken from another slice
    w.u(2, 0);      // pre_dec_ref_pic_marking_src: the marking follows
    w.flag(true);   // adaptive_ref_pic_marking_mode_flag
    w.ue(1);
    w.ue(0);
    w.ue(0);
    w.se(3);  // slice_qp_delta
    const size_t header_end = w.bits();
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    const h264::SliceHeader& sh = *p.slice;
    const h264::Avc3dSliceHeaderExtension& e = sh.avc_3d_ext;
    CHECK(e.predicted);
    CHECK(e.pre_slice_header_src == 2);
    CHECK(e.pre_ref_lists_src == 0);
    CHECK(e.pre_pred_weight_table_src == 1);
    CHECK(e.pre_dec_ref_pic_marking_src == 0);
    CHECK(sh.num_ref_idx_l0_active_minus1 == 2);
    CHECK_FALSE(sh.has_pred_weight_table);
    REQUIRE(sh.has_dec_ref_pic_marking);
    CHECK(sh.dec_ref_pic_marking.mmco.size() == 1);
    CHECK(sh.SliceQPY == 29);
    CHECK(sh.frame_num == 0);  // Table J-1: from another slice, so not set here
    CHECK(sh.header_bits == header_end);
    CHECK(p.diags.empty());
  }
  SECTION("pre_slice_header_src 0 is an Error, parsing continues") {
    BitWriter w;
    write_3davc_header(w, {.ref_idc = 0, .depth = true});
    w.ue(0);
    w.ue(2);  // I: no list, weight or marking sources
    w.ue(2);
    w.u(2, 0);
    w.se(0);
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    CHECK(p.diags == std::vector<std::string>{"SYN-H264-0002"});
  }
}

namespace {

std::vector<uint8_t> annexb(const std::vector<std::vector<uint8_t>>& units) {
  std::vector<uint8_t> out;
  for (const auto& u : units) {
    out.insert(out.end(), {0, 0, 0, 1});
    out.insert(out.end(), u.begin(), u.end());
  }
  return out;
}

/// A base slice (PPS 0 → SPS 0, frame_num u(4), pic_order_cnt_lsb u(6)).
std::vector<uint8_t> base_slice(bool idr, uint32_t frame_num, uint32_t poc_lsb) {
  BitWriter w;
  w.nal(3, idr ? 5 : 1);
  w.ue(0);
  w.ue(idr ? 7 : 5);
  w.ue(0);
  w.u(4, frame_num);
  if (idr) {
    w.ue(0);
  }
  w.u(6, poc_lsb);
  if (!idr) {
    w.flag(false);  // num_ref_idx_active_override_flag
    w.flag(false);  // ref_pic_list_modification_flag_l0
  }
  w.flag(false);  // no_output_of_prior_pics_flag / adaptive_ref_pic_marking_mode_flag
  if (idr) {
    w.flag(false);
  }
  w.se(0);
  w.trailing();
  return w.nal_bytes();
}

/// A texture slice of view order index 1 (PPS 3 → paired SPS 3).
std::vector<uint8_t> texture_slice(bool idr, uint32_t frame_num, uint32_t poc_lsb) {
  BitWriter w;
  write_3davc_header(w, {.view_idx = 1, .non_idr = !idr});
  w.ue(0);
  w.ue(idr ? 7 : 5);
  w.ue(3);
  w.u(4, frame_num);
  if (idr) {
    w.ue(0);
  }
  w.u(6, poc_lsb);
  if (!idr) {
    w.flag(false);
    w.flag(false);
  }
  w.flag(false);
  if (idr) {
    w.flag(false);
  }
  w.se(0);
  if (!idr) {
    w.flag(false);  // dmvp_flag
  }
  w.trailing();
  return w.nal_bytes();
}

/// A depth I slice of view order index `view_idx` with a predicted slice header (PPS 2 → SPS 2), `src` its
/// pre_slice_header_src.
std::vector<uint8_t> predicted_depth_slice(uint32_t view_idx, bool idr, uint32_t src) {
  BitWriter w;
  write_3davc_header(w, {.view_idx = view_idx, .depth = true, .non_idr = !idr});
  w.ue(0);
  w.ue(7);
  w.ue(2);
  w.u(2, src);
  w.u(2, 1);  // pre_dec_ref_pic_marking_src
  w.se(0);
  w.trailing();
  return w.nal_bytes();
}

}  // namespace

TEST_CASE("h264_3davc_layers: view components of a view share one layer frame", "[index][h264][3davc][fast]") {
  BitWriter sps;
  sps.nal(3, 7);
  write_sps_data(sps, 66, 0);
  sps.trailing();
  // Units 0..5: SPS 0, subset SPS 2 and 3, PPS 0, 2, 3. Access unit 1 (6..9): base IDR, the depth of view order index
  // 0 predicted from it (Table J-2 value 2), texture of index 1, its depth predicted from it (2). Access unit 2
  // (10..13): base P, depth of index 0 (2), then the depth of index 1 first, predicted from the previous depth (1),
  // and its texture.
  const std::vector<uint8_t> stream = annexb({
      sps.nal_bytes(),
      make_paired_subset_sps(2, true),
      make_paired_subset_sps(3, false),
      make_pps({.id = 0, .sps_id = 0}),
      make_pps({.id = 2, .sps_id = 2}),
      make_pps({.id = 3, .sps_id = 3}),
      base_slice(true, 0, 0),
      predicted_depth_slice(0, true, 2),
      texture_slice(true, 0, 0),
      predicted_depth_slice(1, true, 2),
      base_slice(false, 1, 4),
      predicted_depth_slice(0, false, 2),
      predicted_depth_slice(1, false, 1),
      texture_slice(false, 1, 4),
  });
  const auto core = index_bytes(stream);
  REQUIRE(core->frames.size() == 4);
  const auto& f = core->frames;
  CHECK(f[0].layer_id == 0);
  CHECK(f[0].units == std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7});  // the view 0 depth joins the base picture
  CHECK(f[1].layer_id == 1);
  CHECK(f[1].units == std::vector<uint32_t>{8, 9});
  CHECK(f[1].slice_count == 2);
  CHECK_FALSE(f[1].shown);
  CHECK(f[1].is_rap);
  CHECK(f[2].layer_id == 0);
  CHECK(f[2].poc == 4);
  CHECK(f[3].layer_id == 1);
  CHECK(f[2].units == std::vector<uint32_t>{10, 11});
  CHECK(f[3].units == std::vector<uint32_t>{12, 13});  // the depth starts the frame, its texture joins it
  CHECK(f[3].poc == 4);  // pic_order_cnt_lsb of the depth of index 0, itself from the base slice
  CHECK(core->units[7].layer_id == 0);
  CHECK(core->units[9].layer_id == 1);
  for (const auto& d : core->diagnostics) {
    CAPTURE(d.code, d.message);
    CHECK(d.code != "SYN-H264-0070");
    CHECK(d.severity < ovt::syntax::Severity::Error);
  }
}
