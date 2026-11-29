// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.111a: H.264 slice_header_in_scalable_extension() (G.7.3.3.4), MVC slice headers against the subset SPS and
// layer_id indexing (chapter 7 §7.3.4 rows 1, 22, 23, 24, §7.3.9). No open parser reads SVC slice headers (FFmpeg's
// CBS and GStreamer skip them), so their expected values are the BitWriter's inputs, written from the G.7.3.3.4 table.
// The acceptance tests run on jvt_MVCNV_1 (MVCDS1 is not in the corpus) and jvt_SVCBST_1 ([slow][needs-corpus]).

#include <fmt/format.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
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
#include "syntax/golden/syntax_golden.h"
#include "test_support/corpus.h"

namespace {

using ovt::BitReader;
using ovt::ParseError;
using ovt::syntax::SyntaxBuilder;
using ovt::syntax::SyntaxNodeData;
namespace h264 = ovt::syntax::h264;
namespace idx = ovt::index;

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
  void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * int64_t{v})); }
  void nal(unsigned ref_idc, unsigned type) {
    u(1, 0);
    u(2, ref_idc);
    u(5, type);
  }
  void trailing() {
    u(1, 1);
    while (bits_.size() % 8 != 0) {
      u(1, 0);
    }
  }
  [[nodiscard]] size_t bits() const noexcept { return bits_.size(); }
  [[nodiscard]] std::vector<uint8_t> nal_bytes() const {
    std::vector<uint8_t> raw((bits_.size() + 7) / 8, 0);
    for (size_t i = 0; i < bits_.size(); ++i) {
      if (bits_[i]) {
        raw[i / 8] = static_cast<uint8_t>(raw[i / 8] | (0x80U >> (i % 8)));
      }
    }
    std::vector<uint8_t> out;
    unsigned zeros = 0;
    for (const uint8_t b : raw) {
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

// ---- parameter sets ---------------------------------------------------------------------------------------------

/// seq_parameter_set_data() of a 176x144 4:2:0 stream with pic_order_cnt_type 0 (log2 lsb 6) and 4 references; the
/// chroma / bit-depth block is written for the profiles that have it (83, 118 here).
void write_sps_data(BitWriter& w, uint32_t profile_idc, uint32_t id) {
  w.u(8, profile_idc);
  w.u(8, 0);
  w.u(8, 30);
  w.ue(id);
  if (profile_idc == 83) {
    w.ue(1);  // chroma_format_idc
    w.ue(0);
    w.ue(0);
    w.flag(false);
    w.flag(false);
  }
  w.ue(0);  // log2_max_frame_num_minus4
  w.ue(0);  // pic_order_cnt_type
  w.ue(2);  // log2_max_pic_order_cnt_lsb_minus4
  w.ue(4);  // max_num_ref_frames
  w.flag(false);
  w.ue(10);
  w.ue(8);
  w.flag(true);  // frame_mbs_only_flag
  w.flag(true);
  w.flag(false);
  w.flag(false);  // vui_parameters_present_flag
}

std::vector<uint8_t> make_sps(uint32_t id) {
  BitWriter w;
  w.nal(3, 7);
  write_sps_data(w, 66, id);
  w.trailing();
  return w.nal_bytes();
}

struct SvcSpsOpts {
  bool inter_layer_deblocking = true;
  uint32_t ess_idc = 2;
  bool tcoeff = true;  // seq_tcoeff_level_prediction_flag, adaptive_tcoeff_level_prediction_flag
  bool restriction = false;
};

/// A subset SPS (profile 83) with seq_parameter_set_svc_extension(); ESS idc 1 writes offsets 2, -2, 4, -4.
std::vector<uint8_t> make_svc_subset_sps(uint32_t id, const SvcSpsOpts& o) {
  BitWriter w;
  w.nal(3, 15);
  write_sps_data(w, 83, id);
  w.flag(o.inter_layer_deblocking);
  w.u(2, o.ess_idc);
  w.flag(true);  // chroma_phase_x_plus1_flag
  w.u(2, 1);     // chroma_phase_y_plus1
  if (o.ess_idc == 1) {
    w.flag(false);  // seq_ref_layer_chroma_phase_x_plus1_flag
    w.u(2, 2);      // seq_ref_layer_chroma_phase_y_plus1
    w.se(2);
    w.se(-2);
    w.se(4);
    w.se(-4);
  }
  w.flag(o.tcoeff);
  if (o.tcoeff) {
    w.flag(true);
  }
  w.flag(o.restriction);
  w.flag(false);  // svc_vui_parameters_present_flag
  w.flag(false);  // additional_extension2_flag
  w.trailing();
  return w.nal_bytes();
}

struct PpsOpts {
  uint32_t id = 0;
  uint32_t sps_id = 0;
  bool weighted_pred = false;
  bool deblocking_control = false;
};

std::vector<uint8_t> make_pps(const PpsOpts& o) {
  BitWriter w;
  w.nal(3, 8);
  w.ue(o.id);
  w.ue(o.sps_id);
  w.flag(false);  // entropy_coding_mode_flag
  w.flag(false);
  w.ue(0);  // num_slice_groups_minus1
  w.ue(0);
  w.ue(0);
  w.flag(o.weighted_pred);
  w.u(2, 0);
  w.se(0);
  w.se(0);
  w.se(0);
  w.flag(o.deblocking_control);
  w.flag(false);
  w.flag(false);
  w.trailing();
  return w.nal_bytes();
}

// ---- NAL units with extension headers ---------------------------------------------------------------------------

struct SvcHeader {
  unsigned ref_idc = 3;
  bool idr = false;
  bool no_inter_layer_pred = false;
  uint32_t dependency_id = 1;
  uint32_t quality_id = 0;
  uint32_t temporal_id = 0;
  bool use_ref_base_pic = false;
};

void write_svc_header(BitWriter& w, unsigned type, const SvcHeader& h) {
  w.nal(h.ref_idc, type);
  w.flag(true);  // svc_extension_flag
  w.flag(h.idr);
  w.u(6, 0);
  w.flag(h.no_inter_layer_pred);
  w.u(3, h.dependency_id);
  w.u(4, h.quality_id);
  w.u(3, h.temporal_id);
  w.flag(h.use_ref_base_pic);
  w.flag(false);  // discardable_flag
  w.flag(true);   // output_flag
  w.u(2, 3);
}

// ---- syntax harness ---------------------------------------------------------------------------------------------

const SyntaxNodeData* find_node(const SyntaxNodeData* n, std::string_view name) {
  if (n == nullptr) {
    return nullptr;
  }
  if (n->name == name && !n->array_element) {
    return n;
  }
  for (const SyntaxNodeData* c = n->first_child; c != nullptr; c = c->next_sibling) {
    if (const SyntaxNodeData* hit = find_node(c, name); hit != nullptr) {
      return hit;
    }
  }
  return nullptr;
}

void collect_diags(const SyntaxNodeData* n, std::vector<std::string>& out) {
  for (const auto* d = n->first_diag; d != nullptr; d = d->next) {
    out.emplace_back(d->code);
  }
  for (const SyntaxNodeData* c = n->first_child; c != nullptr; c = c->next_sibling) {
    collect_diags(c, out);
  }
}

struct Parsed {
  h264::NalHeader header;
  std::optional<h264::SliceHeader> slice;
  std::optional<ParseError> error;
  ovt::syntax::SyntaxNodeBuffer tree;
  std::vector<std::string> diags;
  [[nodiscard]] const SyntaxNodeData* node(std::string_view name) const { return find_node(tree.root(), name); }
};

/// A PPS / SPS / subset SPS store with the subset SPS's whole RBSP in Sps::subset, as the index keeps it;
/// `as_subset` stores a plain SPS in the subset table without one.
class Sets {
 public:
  void add(const std::vector<uint8_t>& nal, bool as_subset = false) {
    const auto rbsp = ovt::rbsp_from_nal(nal).rbsp;
    BitReader br(rbsp);
    SyntaxBuilder b(br);
    const auto h = h264::parse_nal_header(br, b);
    if (h.nal_unit_type == 8) {
      pps_.push_back(std::make_unique<h264::Pps>(h264::parse_pps(br, b, sets_.sps)));
      sets_.pps.entries.at(pps_.back()->pic_parameter_set_id) = pps_.back().get();
    } else if (h.nal_unit_type == 15) {
      auto subset = std::make_shared<h264::SubsetSps>(h264::parse_subset_sps(br, b));
      sps_.push_back(std::make_unique<h264::Sps>(subset->sps));
      sps_.back()->subset = subset;
      sets_.subset_sps.entries.at(sps_.back()->seq_parameter_set_id) = sps_.back().get();
    } else {
      sps_.push_back(std::make_unique<h264::Sps>(h264::parse_sps(br, b)));
      (as_subset ? sets_.subset_sps : sets_.sps).entries.at(sps_.back()->seq_parameter_set_id) = sps_.back().get();
    }
  }

  [[nodiscard]] Parsed parse(const std::vector<uint8_t>& nal, bool recording = true) const {
    Parsed p;
    const auto rbsp = ovt::rbsp_from_nal(nal).rbsp;
    BitReader br(rbsp);
    SyntaxBuilder b(br);
    b.set_recording(recording);
    try {
      p.header = h264::parse_nal_header(br, b);
      p.slice = h264::parse_slice_layer(br, b, p.header, sets_);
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

}  // namespace

TEST_CASE("h264_svc_slice_header: every branch of G.7.3.3.4 with quality_id 0", "[syntax][h264][svc][fast]") {
  Sets s;
  s.add(make_svc_subset_sps(1, {}));  // deblocking control, ESS idc 2, adaptive tcoeff, no restriction
  s.add(make_pps({.id = 1, .sps_id = 1, .weighted_pred = true, .deblocking_control = true}));
  BitWriter w;
  write_svc_header(w, 20, {.ref_idc = 2, .dependency_id = 2, .use_ref_base_pic = true});
  w.ue(3);  // first_mb_in_slice
  w.ue(0);  // slice_type EP
  w.ue(1);  // pic_parameter_set_id
  w.u(4, 5);
  w.u(6, 10);
  w.flag(true);  // num_ref_idx_active_override_flag
  w.ue(1);
  w.flag(false);  // ref_pic_list_modification_flag_l0
  w.flag(false);  // base_pred_weight_table_flag: pred_weight_table() follows
  w.ue(0);        // luma_log2_weight_denom
  w.ue(0);        // chroma_log2_weight_denom
  for (int i = 0; i < 2; ++i) {
    w.flag(false);
    w.flag(false);
  }
  w.flag(false);  // adaptive_ref_pic_marking_mode_flag
  w.flag(true);   // store_ref_base_pic_flag
  w.flag(true);   // adaptive_ref_base_pic_marking_mode_flag
  w.ue(1);        // memory_management_base_control_operation 1
  w.ue(2);
  w.ue(0);
  w.se(-3);  // slice_qp_delta
  w.ue(2);   // disable_deblocking_filter_idc
  w.se(1);
  w.se(-1);
  w.ue(18);  // ref_layer_dq_id
  w.ue(4);   // disable_inter_layer_deblocking_filter_idc
  w.se(2);
  w.se(-2);
  w.flag(true);  // constrained_intra_resampling_flag
  w.flag(false);
  w.u(2, 2);
  w.se(8);
  w.se(-8);
  w.se(16);
  w.se(-16);
  w.flag(false);  // slice_skip_flag
  w.flag(false);  // adaptive_base_mode_flag
  w.flag(true);   // default_base_mode_flag: no motion prediction flags
  w.flag(false);  // adaptive_residual_prediction_flag
  w.flag(true);   // default_residual_prediction_flag
  w.flag(true);   // tcoeff_level_prediction_flag
  w.u(4, 1);
  w.u(4, 9);
  const size_t header_end = w.bits();
  w.trailing();
  w.u(8, 0xA5);
  const Parsed p = s.parse(w.nal_bytes());
  REQUIRE_FALSE(p.error.has_value());
  REQUIRE(p.slice.has_value());
  const h264::SliceHeader& sh = *p.slice;
  CHECK(sh.svc);
  CHECK(sh.uses_subset_sps);
  CHECK(sh.first_mb_in_slice == 3);
  CHECK(sh.frame_num == 5);
  CHECK(sh.pic_order_cnt_lsb == 10);
  CHECK(sh.num_ref_idx_l0_active_minus1 == 1);
  CHECK(sh.has_pred_weight_table);
  CHECK(sh.has_dec_ref_pic_marking);
  CHECK(sh.SliceQPY == 23);
  CHECK(sh.disable_deblocking_filter_idc == 2);
  CHECK(sh.slice_alpha_c0_offset_div2 == 1);
  const h264::SvcSliceHeaderExtension& e = sh.svc_ext;
  CHECK(e.DQId == 32);
  CHECK_FALSE(e.base_pred_weight_table_flag);
  CHECK(e.store_ref_base_pic_flag);
  REQUIRE(e.has_dec_ref_base_pic_marking);
  REQUIRE(e.dec_ref_base_pic_marking.ops.size() == 1);
  CHECK(e.dec_ref_base_pic_marking.ops[0].difference_of_base_pic_nums_minus1 == 2);
  CHECK(e.has_ref_layer_dq_id);
  CHECK(e.ref_layer_dq_id == 18);
  CHECK(e.disable_inter_layer_deblocking_filter_idc == 4);
  CHECK(e.inter_layer_slice_alpha_c0_offset_div2 == 2);
  CHECK(e.inter_layer_slice_beta_offset_div2 == -2);
  CHECK(e.constrained_intra_resampling_flag);
  CHECK_FALSE(e.ref_layer_chroma_phase_x_plus1_flag);
  CHECK(e.ref_layer_chroma_phase_y_plus1 == 2);
  CHECK(e.scaled_ref_layer_left_offset == 8);
  CHECK(e.scaled_ref_layer_bottom_offset == -16);
  CHECK_FALSE(e.slice_skip_flag);
  CHECK(e.default_base_mode_flag);
  CHECK_FALSE(e.adaptive_motion_prediction_flag);
  CHECK(e.default_residual_prediction_flag);
  CHECK(e.tcoeff_level_prediction_flag);
  CHECK(e.scan_idx_start == 1);
  CHECK(e.scan_idx_end == 9);
  CHECK(sh.header_bits == header_end);
  CHECK(p.node("slice_header_in_scalable_extension") != nullptr);
  CHECK(p.node("slice_layer_extension_rbsp") != nullptr);
  CHECK(p.node("dec_ref_base_pic_marking") != nullptr);
  CHECK(p.node("slice_data") != nullptr);
  CHECK(p.diags.empty());

  SECTION("recording off reads the same bits") {
    const Parsed q = s.parse(w.nal_bytes(), false);
    REQUIRE(q.slice.has_value());
    CHECK(q.slice->header_bits == header_end);
  }
}

TEST_CASE("h264_svc_slice_header: quality_id > 0, slice skip and inferred values", "[syntax][h264][svc][fast]") {
  Sets s;
  s.add(make_svc_subset_sps(1, {.inter_layer_deblocking = false, .ess_idc = 1, .tcoeff = false}));
  s.add(make_pps({.id = 1, .sps_id = 1, .weighted_pred = true}));
  SECTION("quality refinement with slice_skip_flag: no ref lists, marking, ref layer or scan indices") {
    BitWriter w;
    write_svc_header(w, 20, {.ref_idc = 1, .dependency_id = 1, .quality_id = 2});
    w.ue(0);
    w.ue(5);  // EP
    w.ue(1);
    w.u(4, 1);
    w.u(6, 2);
    w.se(0);       // slice_qp_delta
    w.flag(true);  // slice_skip_flag
    w.ue(98);      // num_mbs_in_slice_minus1
    const size_t header_end = w.bits();
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    const h264::SvcSliceHeaderExtension& e = p.slice->svc_ext;
    CHECK(e.DQId == 18);
    CHECK_FALSE(p.slice->has_dec_ref_pic_marking);
    CHECK_FALSE(p.slice->has_pred_weight_table);
    CHECK_FALSE(e.has_ref_layer_dq_id);
    CHECK(e.slice_skip_flag);
    CHECK(e.num_mbs_in_slice_minus1 == 98);
    CHECK(e.scan_idx_end == 15);
    // ESS idc 1: the scaled reference layer offsets and chroma phases come from the subset SPS (G.7.4.3.4).
    CHECK(e.scaled_ref_layer_left_offset == 2);
    CHECK(e.scaled_ref_layer_top_offset == -2);
    CHECK(e.scaled_ref_layer_right_offset == 4);
    CHECK(e.scaled_ref_layer_bottom_offset == -4);
    CHECK_FALSE(e.ref_layer_chroma_phase_x_plus1_flag);
    CHECK(e.ref_layer_chroma_phase_y_plus1 == 2);
    CHECK(p.slice->header_bits == header_end);
  }
  SECTION("no inter-layer prediction: pred_weight_table() without base_pred_weight_table_flag, no SVC tail") {
    BitWriter w;
    write_svc_header(w, 20, {.ref_idc = 0, .no_inter_layer_pred = true, .dependency_id = 1});
    w.ue(0);
    w.ue(0);  // EP
    w.ue(1);
    w.u(4, 1);
    w.u(6, 2);
    w.flag(false);
    w.flag(false);
    w.ue(1);  // luma_log2_weight_denom
    w.ue(1);
    w.flag(false);
    w.flag(false);
    w.se(0);
    w.u(4, 0);
    w.u(4, 15);
    w.trailing();
    const Parsed p = s.parse(w.nal_bytes());
    REQUIRE_FALSE(p.error.has_value());
    REQUIRE(p.slice.has_value());
    CHECK(p.slice->has_pred_weight_table);
    CHECK(p.slice->pred_weight_table.luma_log2_weight_denom == 1);
    CHECK(p.node("base_pred_weight_table_flag") == nullptr);
    CHECK(p.node("slice_skip_flag") == nullptr);
    CHECK(p.node("scan_idx_end") != nullptr);
  }
}

TEST_CASE("h264_svc_slice_header: errors", "[syntax][h264][svc][fast]") {
  Sets s;
  s.add(make_svc_subset_sps(1, {.restriction = true}));
  s.add(make_sps(2), true);
  s.add(make_pps({.id = 1, .sps_id = 1}));
  s.add(make_pps({.id = 2, .sps_id = 2}));
  auto header = [](uint32_t slice_type, uint32_t pps_id) {
    BitWriter w;
    write_svc_header(w, 20, {.ref_idc = 0, .no_inter_layer_pred = true});
    w.ue(0);
    w.ue(slice_type);
    w.ue(pps_id);
    w.u(4, 0);
    w.u(6, 0);
    w.trailing();
    return w.nal_bytes();
  };
  SECTION("SP and SI slice types are not SVC slice types") {
    for (const uint32_t t : {3U, 4U, 8U, 9U}) {
      const Parsed p = s.parse(header(t, 1));
      REQUIRE(p.error.has_value());
      CHECK(p.error->code == "SYN-H264-0002");
      CHECK_THAT(p.error->what(), Catch::Matchers::ContainsSubstring("EP, EB, EI"));
    }
  }
  SECTION("a subset SPS without the SVC extension") {
    const Parsed p = s.parse(header(2, 2));
    REQUIRE(p.error.has_value());
    CHECK(p.error->code == "SYN-H264-0002");
    CHECK_THAT(p.error->what(), Catch::Matchers::ContainsSubstring("no seq_parameter_set_svc_extension()"));
  }
  SECTION("a missing PPS") {
    const Parsed p = s.parse(header(2, 7));
    REQUIRE(p.error.has_value());
    CHECK(p.error->code == "SYN-H264-0010");
  }
  SECTION("parse_slice_header_in_scalable_extension() rejects a unit without the SVC header") {
    BitWriter w;
    w.nal(3, 1);
    w.ue(0);
    w.trailing();
    const auto rbsp = ovt::rbsp_from_nal(w.nal_bytes()).rbsp;
    BitReader br(rbsp);
    SyntaxBuilder b(br);
    const auto h = h264::parse_nal_header(br, b);
    h264::ParameterSets empty;
    CHECK_THROWS_AS(h264::parse_slice_header_in_scalable_extension(br, b, h, empty), ParseError);
  }
}

// ---- index ------------------------------------------------------------------------------------------------------

namespace {

// The H.264 dispatch of the builder over Annex B bytes, keeping the module-internal unit and frame records.
std::unique_ptr<idx::BuilderCore> index_bytes(std::span<const uint8_t> data) {
  auto core = std::make_unique<idx::BuilderCore>();
  const std::unique_ptr<idx::CodecDispatch> dispatch = idx::make_h264_dispatch();
  ovt::syntax::scan_annexb(data, 0, ovt::syntax::kNoContainerSample, [&](const ovt::syntax::ScannedUnit& u) {
    idx::UnitRec rec;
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

// `skip` drops the fuzz seeds' selector byte.
std::unique_ptr<idx::BuilderCore> index_file(const std::filesystem::path& path, size_t skip = 0) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  const std::vector<uint8_t> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(data.size() > skip);
  return index_bytes(std::span<const uint8_t>(data).subspan(skip));
}

}  // namespace

TEST_CASE("h264_layers: SVC dependency layers get their own frames, base frames the prefix temporal_id",
          "[index][h264][svc][fast]") {
  // The stream of the fuzz seed: SPS 0, PPS 0, an SVC subset SPS 1, PPS 1 (units 0..3); prefix (dependency_id 0)
  // and IDR slice (4, 5); NAL 20: quality_id 1 of dependency 0 (6), dependency 1 slices at MB 0 and 50 (7, 8) and its
  // quality_id 1 (9); then a non-reference prefix with temporal_id 2, P slice and dependency 1 slice (10..12).
  const auto core = index_file(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / "seed_6_h264_svc_layers.bin", 1);
  REQUIRE(core->frames.size() == 4);
  const auto& f = core->frames;
  CHECK(f[0].layer_id == 0);
  CHECK(f[0].units == std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6});
  CHECK(f[0].shown);
  CHECK(f[1].layer_id == 1);
  CHECK(f[1].units == std::vector<uint32_t>{7, 8, 9});
  CHECK(f[1].slice_count == 3);
  CHECK_FALSE(f[1].shown);
  CHECK(f[1].type == ovt::fb::FrameType::I);
  CHECK(f[1].is_rap);
  CHECK(f[2].layer_id == 0);
  CHECK(f[2].temporal_id == 2);  // acceptance test 2: from the prefix NAL
  CHECK(f[2].units == std::vector<uint32_t>{10, 11});
  CHECK(f[3].layer_id == 1);
  CHECK(f[3].temporal_id == 2);
  CHECK(f[3].type == ovt::fb::FrameType::P);
  CHECK(core->units[4].layer_id == 0);
  CHECK(core->units[11].temporal_id == 2);
  CHECK(core->units[12].layer_id == 1);
  for (const auto& d : core->diagnostics) {
    CHECK(d.code != "SYN-H264-0070");
    CHECK(d.severity < ovt::syntax::Severity::Error);
  }
  // The base layer keeps its own picture order: the POC chain and display order skip layer 1.
  CHECK(f[2].poc == 4);
  CHECK(f[3].poc == 4);
}

TEST_CASE("h264_layers: MVC non-base views get layer_id = view order index", "[index][h264][mvc][fast]") {
  // The stream of the fuzz seed: SPS 0, PPS 0, an MVC subset SPS 1 with view order 3, 7, 5, PPS 1 (units 0..3);
  // anchor access unit: prefix (view 3), IDR slice, NAL 20 views 7 and 5 (4..7); then prefix, P slice, view 7 at MB 0
  // and 50, view 5 (8..12), all temporal_id 1.
  const auto core = index_file(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / "seed_7_h264_mvc_views.bin", 1);
  REQUIRE(core->frames.size() == 6);
  const auto& f = core->frames;
  const std::vector<uint8_t> layers{0, 1, 2, 0, 1, 2};
  for (size_t i = 0; i < f.size(); ++i) {
    CAPTURE(i);
    CHECK(f[i].layer_id == layers[i]);
    CHECK(f[i].shown == (layers[i] == 0));
    CHECK(f[i].temporal_id == (i < 3 ? 0 : 1));
  }
  CHECK(f[4].units == std::vector<uint32_t>{10, 11});
  CHECK(core->units[4].layer_id == 0);  // the prefix of the base view (view_id 3)
  CHECK(core->units[6].layer_id == 1);
  CHECK(core->units[7].layer_id == 2);
  CHECK(f[1].is_rap);
}

namespace {

// A wi4111-gst-slice-probe.c line without epb; GStreamer zero-fills the num_ref_idx of lists the slice type lacks.
std::string gst_line(uint32_t unit, const h264::NalHeader& h, const h264::SliceHeader& sh) {
  const uint64_t nal_header_bits = h.nal_unit_type == 20 ? 32 : 8;
  return fmt::format(
      "{} type={} view_id={} first_mb={} slice_type={} pps={} frame_num={} field={:d} bottom={:d} idr_pic_id={} "
      "poc_lsb={} dpoc_bottom={} dpoc0={} dpoc1={} redundant={} direct_spatial={:d} l0={} l1={} qp_delta={} "
      "dbf_idc={} alpha={} beta={} header_bits={}",
      unit, h.nal_unit_type, h.has_mvc_extension ? h.mvc.view_id : 0, sh.first_mb_in_slice, sh.slice_type,
      sh.pic_parameter_set_id, sh.frame_num, sh.field_pic_flag, sh.bottom_field_flag, sh.idr_pic_id,
      sh.pic_order_cnt_lsb, sh.delta_pic_order_cnt_bottom, sh.delta_pic_order_cnt[0], sh.delta_pic_order_cnt[1],
      sh.redundant_pic_cnt, sh.direct_spatial_mv_pred_flag,
      sh.slice_type_mod5 == h264::kSliceI || sh.slice_type_mod5 == h264::kSliceSI ? 0 : sh.num_ref_idx_l0_active_minus1,
      sh.slice_type_mod5 == h264::kSliceB ? sh.num_ref_idx_l1_active_minus1 : 0, sh.slice_qp_delta,
      sh.disable_deblocking_filter_idc, sh.slice_alpha_c0_offset_div2, sh.slice_beta_offset_div2,
      sh.header_bits - nal_header_bits);
}

std::string strip_epb(std::string_view line) {
  return std::string(line.substr(0, line.rfind(" epb=")));
}

}  // namespace

TEST_CASE("h264_layers: AT1 jvt_MVCNV_1 NAL 20 headers equal GStreamer's", "[syntax][h264][mvc][slow][needs-corpus]") {
  // tests/golden/h264/jvt_MVCNV_1.gst-slices.txt.gz: /mnt/project-files/wi-4.111/wi4111-gst-slice-probe.c run with
  // GStreamer 1.24 on the Mac Mini. FFmpeg's trace_headers, which the work item names, does not decompose NAL 14, 15
  // or 20 (FFmpeg 6.1.1), so GStreamer is the open oracle for MVC slice headers (SPEC-ASSUMPTION(#851)).
  std::ifstream in(ovt::test::corpus_or_skip("jvt_MVCNV_1"), std::ios::binary);
  REQUIRE(in.good());
  const std::vector<uint8_t> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  std::vector<std::string> ours;
  Sets sets;
  const auto units = ovt::test::syntax_golden::annexb_units(data);
  for (uint32_t unit = 0; unit < units.size(); ++unit) {
    const std::vector<uint8_t> nal(units[unit].begin(), units[unit].end());
    const uint32_t type = nal.empty() ? 0U : (nal[0] & 0x1FU);
    if (type == 7 || type == 8 || type == 15) {
      sets.add(nal);
    } else if (type == 1 || type == 5 || type == 20) {
      const Parsed p = sets.parse(nal, false);
      ours.push_back(p.slice ? gst_line(unit, p.header, *p.slice)
                             : fmt::format("{} type={} error={}", unit, type, p.error ? p.error->code : "none"));
    }
  }
  std::vector<std::string> theirs;
  std::istringstream golden(ovt::test::syntax_golden::read_text(std::filesystem::path(OVT_GOLDEN_H264_DIR) /
                                                                "jvt_MVCNV_1.gst-slices.txt.gz"));
  for (std::string line; std::getline(golden, line);) {
    if (!line.empty() && line[0] != '#') {
      theirs.push_back(strip_epb(line));
    }
  }
  REQUIRE(ours.size() == theirs.size());
  size_t differ = 0;
  size_t nal20 = 0;
  for (size_t i = 0; i < ours.size(); ++i) {
    nal20 += ours[i].find(" type=20 ") != std::string::npos ? 1U : 0U;
    if (ours[i] != theirs[i] && ++differ <= 5) {
      UNSCOPED_INFO("OVT       " << ours[i] << "\nGStreamer " << theirs[i]);
    }
  }
  CHECK(nal20 > 0);
  CHECK(differ == 0);
}

TEST_CASE("h264_layers: AT1 jvt_MVCNV_1 layer_id is the view order index", "[index][h264][mvc][slow][needs-corpus]") {
  const auto core = index_file(ovt::test::corpus_or_skip("jvt_MVCNV_1"));
  size_t base = 0;
  size_t other = 0;
  for (const idx::FrameRec& f : core->frames) {
    for (const uint32_t u : f.units) {
      const idx::UnitRec& r = core->units[u];
      if (r.type == 1 || r.type == 5 || r.type == 20) {
        CHECK(r.layer_id == f.layer_id);
        CHECK((r.type == 20) == (f.layer_id > 0));
      }
    }
    (f.layer_id == 0 ? base : other) += 1;
  }
  CHECK(base > 0);
  CHECK(other > 0);
  for (const idx::DiagRec& d : core->diagnostics) {
    CAPTURE(d.message);
    CHECK(d.severity < ovt::syntax::Severity::Error);
  }
}

TEST_CASE("h264_layers: AT2 jvt_SVCBST_1 frame temporal_id equals the prefix NAL's",
          "[index][h264][svc][slow][needs-corpus]") {
  const auto core = index_file(ovt::test::corpus_or_skip("jvt_SVCBST_1"));
  size_t checked = 0;
  for (const idx::FrameRec& f : core->frames) {
    for (const uint32_t u : f.units) {
      const idx::UnitRec& r = core->units[u];
      if (r.type == 14 && u + 1 < core->units.size() && core->units[u + 1].frame == f.decode_index) {
        CHECK(f.temporal_id == r.temporal_id);
        ++checked;
      }
      if (r.type == 20) {
        CHECK(f.temporal_id == r.temporal_id);
      }
    }
  }
  CHECK(checked > 0);
  for (const idx::DiagRec& d : core->diagnostics) {
    CAPTURE(d.message);
    CHECK(d.code != "SYN-H264-0070");
  }
}
