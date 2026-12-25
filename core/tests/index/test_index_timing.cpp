// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The elementary-stream time base of chapter 6 §6.2.6 after the #1539 ruling: H.264 VUI timing whatever
// fixed_frame_rate_flag says (Info SYN-H264-0108 when it is 0), the H.265 VPS fallback, the [0.1, 1000] fps
// plausibility range (Warning SYN-GEN-0106) and the frame-count base with the assumed rate of
// ovt/cxx/model/frame_rate.hpp. Synthetic Annex B streams are written bit by bit; the x264 case uses the committed
// core/tests/data/container_stream/h264.264 (x264 defaults: timing_info_present_flag 1, fixed_frame_rate_flag 0).

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
namespace idx = ovt::index;
using Bytes = std::vector<uint8_t>;

constexpr std::array<uint8_t, 32> kHash = {7};

// Writes RBSP bits and emits NAL unit bytes with emulation prevention after the `header_bytes` NAL header bytes.
class BitWriter {
 public:
  void u(uint32_t bits, uint64_t v) {
    for (uint32_t i = bits; i-- > 0;) {
      bit(((v >> i) & 1U) != 0);
    }
  }
  void flag(bool b) { bit(b); }
  void ue(uint32_t v) {
    const uint64_t code = uint64_t{v} + 1;
    uint32_t len = 0;
    while ((code >> (len + 1)) != 0) {
      ++len;
    }
    u(len, 0);
    u(len + 1, code);
  }
  void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * int64_t{v})); }
  void trailing() {  // rbsp_trailing_bits / byte_alignment: bit 1 then zeros to the byte boundary
    bit(true);
    while (n_ % 8 != 0) {
      bit(false);
    }
  }
  [[nodiscard]] Bytes nal() const {
    Bytes out;
    unsigned zeros = 0;
    for (const uint8_t b : out_) {
      if (zeros >= 2 && b <= 3) {
        out.push_back(0x03);
        zeros = 0;
      }
      out.push_back(b);
      zeros = b == 0 ? zeros + 1 : 0;
    }
    return out;
  }

 private:
  void bit(bool b) {
    if (n_ % 8 == 0) {
      out_.push_back(0);
    }
    if (b) {
      out_.back() = static_cast<uint8_t>(out_.back() | (0x80U >> (n_ % 8)));
    }
    ++n_;
  }
  Bytes out_;
  uint64_t n_ = 0;
};

void annexb(Bytes& stream, const Bytes& nal) {
  stream.insert(stream.end(), {0x00, 0x00, 0x00, 0x01});
  stream.insert(stream.end(), nal.begin(), nal.end());
}

// Slice data stand-in: no 00 00 0x pattern, then rbsp_slice_trailing_bits.
void slice_data(Bytes& nal) {
  nal.insert(nal.end(), 16, 0x55);
  nal.push_back(0x80);
}

// ---- H.264 ------------------------------------------------------------------------------------------------------

struct H264Timing {
  bool present = true;
  uint32_t num_units_in_tick = 1;
  uint32_t time_scale = 50;
  bool fixed_frame_rate = false;
};

Bytes h264_sps(const H264Timing& t, bool vui, bool frame_mbs_only = true) {
  BitWriter w;
  w.u(8, 0x67);            // nal_ref_idc 3, nal_unit_type 7
  w.u(8, 77);              // profile_idc Main
  w.u(8, 0);               // constraint flags
  w.u(8, 30);              // level_idc
  w.ue(0);                 // seq_parameter_set_id
  w.ue(0);                 // log2_max_frame_num_minus4
  w.ue(2);                 // pic_order_cnt_type: output order = decode order
  w.ue(1);                 // max_num_ref_frames
  w.flag(false);           // gaps_in_frame_num_value_allowed_flag
  w.ue(1);                 // pic_width_in_mbs_minus1
  w.ue(1);                 // pic_height_in_map_units_minus1
  w.flag(frame_mbs_only);  // frame_mbs_only_flag
  if (!frame_mbs_only) {
    w.flag(false);  // mb_adaptive_frame_field_flag
  }
  w.flag(true);   // direct_8x8_inference_flag
  w.flag(false);  // frame_cropping_flag
  w.flag(vui);    // vui_parameters_present_flag
  if (vui) {
    w.flag(false);      // aspect_ratio_info_present_flag
    w.flag(false);      // overscan_info_present_flag
    w.flag(false);      // video_signal_type_present_flag
    w.flag(false);      // chroma_loc_info_present_flag
    w.flag(t.present);  // timing_info_present_flag
    if (t.present) {
      w.u(32, t.num_units_in_tick);
      w.u(32, t.time_scale);
      w.flag(t.fixed_frame_rate);
    }
    w.flag(false);  // nal_hrd_parameters_present_flag
    w.flag(false);  // vcl_hrd_parameters_present_flag
    w.flag(false);  // pic_struct_present_flag
    w.flag(false);  // bitstream_restriction_flag
  }
  w.trailing();
  return w.nal();
}

Bytes h264_pps() {
  BitWriter w;
  w.u(8, 0x68);   // nal_ref_idc 3, nal_unit_type 8
  w.ue(0);        // pic_parameter_set_id
  w.ue(0);        // seq_parameter_set_id
  w.flag(false);  // entropy_coding_mode_flag
  w.flag(false);  // bottom_field_pic_order_in_frame_present_flag
  w.ue(0);        // num_slice_groups_minus1
  w.ue(0);        // num_ref_idx_l0_default_active_minus1
  w.ue(0);        // num_ref_idx_l1_default_active_minus1
  w.flag(false);  // weighted_pred_flag
  w.u(2, 0);      // weighted_bipred_idc
  w.se(0);        // pic_init_qp_minus26
  w.se(0);        // pic_init_qs_minus26
  w.se(0);        // chroma_qp_index_offset
  w.flag(true);   // deblocking_filter_control_present_flag
  w.flag(false);  // constrained_intra_pred_flag
  w.flag(false);  // redundant_pic_cnt_present_flag
  w.trailing();
  return w.nal();
}

// An IDR I slice (idr_pic_id `id`): every picture is its own IDR, so output order is decode order.
Bytes h264_idr(uint32_t id) {
  BitWriter w;
  w.u(8, 0x65);   // nal_ref_idc 3, nal_unit_type 5
  w.ue(0);        // first_mb_in_slice
  w.ue(7);        // slice_type I
  w.ue(0);        // pic_parameter_set_id
  w.u(4, 0);      // frame_num
  w.ue(id);       // idr_pic_id
  w.flag(false);  // no_output_of_prior_pics_flag
  w.flag(false);  // long_term_reference_flag
  w.se(0);        // slice_qp_delta
  w.ue(1);        // disable_deblocking_filter_idc
  w.trailing();
  Bytes nal = w.nal();
  slice_data(nal);
  return nal;
}

// One I field of a PAFF pair: the top field is an IDR (idr_pic_id `id`), the bottom field a non-IDR reference I
// field with the same frame_num, so the two make one complementary reference field pair.
Bytes h264_field(bool bottom, uint32_t id) {
  BitWriter w;
  w.u(8, bottom ? 0x61 : 0x65);  // nal_ref_idc 3, nal_unit_type 1 / 5
  w.ue(0);                       // first_mb_in_slice
  w.ue(7);                       // slice_type I
  w.ue(0);                       // pic_parameter_set_id
  w.u(4, 0);                     // frame_num
  w.flag(true);                  // field_pic_flag
  w.flag(bottom);                // bottom_field_flag
  if (!bottom) {
    w.ue(id);       // idr_pic_id
    w.flag(false);  // no_output_of_prior_pics_flag
    w.flag(false);  // long_term_reference_flag
  } else {
    w.flag(false);  // adaptive_ref_pic_marking_mode_flag
  }
  w.se(0);  // slice_qp_delta
  w.ue(1);  // disable_deblocking_filter_idc
  w.trailing();
  Bytes nal = w.nal();
  slice_data(nal);
  return nal;
}

// A PAFF stream without VUI: `pairs` field pairs, each a top IDR field and a bottom I field.
Bytes h264_paff_stream(uint32_t pairs) {
  Bytes stream;
  annexb(stream, h264_sps({}, /*vui=*/false, /*frame_mbs_only=*/false));
  annexb(stream, h264_pps());
  for (uint32_t i = 0; i < pairs; ++i) {
    annexb(stream, h264_field(false, i % 2));
    annexb(stream, h264_field(true, i % 2));
  }
  return stream;
}

Bytes h264_stream(const H264Timing& t, bool vui = true, uint32_t pictures = 4) {
  Bytes stream;
  annexb(stream, h264_sps(t, vui));
  annexb(stream, h264_pps());
  for (uint32_t i = 0; i < pictures; ++i) {
    annexb(stream, h264_idr(i % 2));
  }
  return stream;
}

// ---- H.265 ------------------------------------------------------------------------------------------------------

void h265_ptl(BitWriter& w) {  // profile_tier_level(1, 0): Main, level 3
  w.u(2, 0);                   // general_profile_space
  w.flag(false);               // general_tier_flag
  w.u(5, 1);                   // general_profile_idc
  w.u(32, 0x60000000);         // general_profile_compatibility_flag[1], [2]
  w.flag(true);                // general_progressive_source_flag
  w.flag(false);               // general_interlaced_source_flag
  w.flag(false);               // general_non_packed_constraint_flag
  w.flag(true);                // general_frame_only_constraint_flag
  w.u(32, 0);                  // general_reserved_zero_43bits (32 + 11) and general_inbld_flag
  w.u(12, 0);
  w.u(8, 90);  // general_level_idc
}

struct VpsTiming {
  bool present = false;
  uint32_t num_units_in_tick = 0;
  uint32_t time_scale = 0;
};

Bytes h265_vps(const VpsTiming& t) {
  BitWriter w;
  w.u(16, 0x4001);  // nal_unit_type 32, nuh_layer_id 0, nuh_temporal_id_plus1 1
  w.u(4, 0);        // vps_video_parameter_set_id
  w.flag(true);     // vps_base_layer_internal_flag
  w.flag(true);     // vps_base_layer_available_flag
  w.u(6, 0);        // vps_max_layers_minus1
  w.u(3, 0);        // vps_max_sub_layers_minus1
  w.flag(true);     // vps_temporal_id_nesting_flag
  w.u(16, 0xFFFF);  // vps_reserved_0xffff_16bits
  h265_ptl(w);
  w.flag(true);       // vps_sub_layer_ordering_info_present_flag
  w.ue(1);            // vps_max_dec_pic_buffering_minus1[0]
  w.ue(0);            // vps_max_num_reorder_pics[0]
  w.ue(0);            // vps_max_latency_increase_plus1[0]
  w.u(6, 0);          // vps_max_layer_id
  w.ue(0);            // vps_num_layer_sets_minus1
  w.flag(t.present);  // vps_timing_info_present_flag
  if (t.present) {
    w.u(32, t.num_units_in_tick);
    w.u(32, t.time_scale);
    w.flag(false);  // vps_poc_proportional_to_timing_flag
    w.ue(0);        // vps_num_hrd_parameters
  }
  w.flag(false);  // vps_extension_flag
  w.trailing();
  return w.nal();
}

// An SPS of a 64x64 4:2:0 picture without VUI (so no SPS timing).
Bytes h265_sps() {
  BitWriter w;
  w.u(16, 0x4201);  // nal_unit_type 33
  w.u(4, 0);        // sps_video_parameter_set_id
  w.u(3, 0);        // sps_max_sub_layers_minus1
  w.flag(true);     // sps_temporal_id_nesting_flag
  h265_ptl(w);
  w.ue(0);        // sps_seq_parameter_set_id
  w.ue(1);        // chroma_format_idc
  w.ue(64);       // pic_width_in_luma_samples
  w.ue(64);       // pic_height_in_luma_samples
  w.flag(false);  // conformance_window_flag
  w.ue(0);        // bit_depth_luma_minus8
  w.ue(0);        // bit_depth_chroma_minus8
  w.ue(4);        // log2_max_pic_order_cnt_lsb_minus4
  w.flag(true);   // sps_sub_layer_ordering_info_present_flag
  w.ue(1);        // sps_max_dec_pic_buffering_minus1[0]
  w.ue(0);        // sps_max_num_reorder_pics[0]
  w.ue(0);        // sps_max_latency_increase_plus1[0]
  w.ue(0);        // log2_min_luma_coding_block_size_minus3
  w.ue(1);        // log2_diff_max_min_luma_coding_block_size
  w.ue(0);        // log2_min_luma_transform_block_size_minus2
  w.ue(1);        // log2_diff_max_min_luma_transform_block_size
  w.ue(0);        // max_transform_hierarchy_depth_inter
  w.ue(0);        // max_transform_hierarchy_depth_intra
  w.flag(false);  // scaling_list_enabled_flag
  w.flag(false);  // amp_enabled_flag
  w.flag(false);  // sample_adaptive_offset_enabled_flag
  w.flag(false);  // pcm_enabled_flag
  w.ue(0);        // num_short_term_ref_pic_sets
  w.flag(false);  // long_term_ref_pics_present_flag
  w.flag(false);  // sps_temporal_mvp_enabled_flag
  w.flag(false);  // strong_intra_smoothing_enabled_flag
  w.flag(false);  // vui_parameters_present_flag
  w.flag(false);  // sps_extension_present_flag
  w.trailing();
  return w.nal();
}

Bytes h265_pps() {
  BitWriter w;
  w.u(16, 0x4401);  // nal_unit_type 34
  w.ue(0);          // pps_pic_parameter_set_id
  w.ue(0);          // pps_seq_parameter_set_id
  w.flag(false);    // dependent_slice_segments_enabled_flag
  w.flag(false);    // output_flag_present_flag
  w.u(3, 0);        // num_extra_slice_header_bits
  w.flag(false);    // sign_data_hiding_enabled_flag
  w.flag(false);    // cabac_init_present_flag
  w.ue(0);          // num_ref_idx_l0_default_active_minus1
  w.ue(0);          // num_ref_idx_l1_default_active_minus1
  w.se(0);          // init_qp_minus26
  w.flag(false);    // constrained_intra_pred_flag
  w.flag(false);    // transform_skip_enabled_flag
  w.flag(false);    // cu_qp_delta_enabled_flag
  w.se(0);          // pps_cb_qp_offset
  w.se(0);          // pps_cr_qp_offset
  w.flag(false);    // pps_slice_chroma_qp_offsets_present_flag
  w.flag(false);    // weighted_pred_flag
  w.flag(false);    // weighted_bipred_flag
  w.flag(false);    // transquant_bypass_enabled_flag
  w.flag(false);    // tiles_enabled_flag
  w.flag(false);    // entropy_coding_sync_enabled_flag
  w.flag(false);    // pps_loop_filter_across_slices_enabled_flag
  w.flag(false);    // deblocking_filter_control_present_flag
  w.flag(false);    // pps_scaling_list_data_present_flag
  w.flag(false);    // lists_modification_present_flag
  w.ue(0);          // log2_parallel_merge_level_minus2
  w.flag(false);    // slice_segment_header_extension_present_flag
  w.flag(false);    // pps_extension_present_flag
  w.trailing();
  return w.nal();
}

// An IDR_W_RADL I slice segment: every picture is its own IDR.
Bytes h265_idr() {
  BitWriter w;
  w.u(16, 0x2601);  // nal_unit_type 19
  w.flag(true);     // first_slice_segment_in_pic_flag
  w.flag(false);    // no_output_of_prior_pics_flag
  w.ue(0);          // slice_pic_parameter_set_id
  w.ue(2);          // slice_type I
  w.se(0);          // slice_qp_delta
  w.trailing();     // byte_alignment()
  Bytes nal = w.nal();
  slice_data(nal);
  return nal;
}

Bytes h265_stream(const VpsTiming& t, uint32_t pictures = 3) {
  Bytes stream;
  annexb(stream, h265_vps(t));
  annexb(stream, h265_sps());
  annexb(stream, h265_pps());
  for (uint32_t i = 0; i < pictures; ++i) {
    annexb(stream, h265_idr());
  }
  return stream;
}

// ---- indexing ---------------------------------------------------------------------------------------------------

Bytes index_annexb(fb::Codec codec, std::span<const uint8_t> stream) {
  idx::StreamIndexBuilder b(idx::BuilderOptions{codec});
  ovt::syntax::scan_annexb(
      stream, 0, ovt::syntax::kNoContainerSample,
      [&b](const ovt::syntax::ScannedUnit& u) {
        idx::UnitInput in;
        in.file_offset = u.file_offset;
        in.bytes = u.bytes;
        in.prefix_span = u.prefix_span;
        in.sample_index = u.container_sample_index;
        b.add_unit(in);
      },
      [&b](const ovt::syntax::ScanDiagnostic& d) { b.add_scan_diagnostic(d); });
  const flatbuffers::DetachedBuffer out = b.finish(kHash);
  return {out.data(), out.data() + out.size()};
}

const fb::StreamIndex& root(const Bytes& index) {
  return *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
}

struct Diag {
  fb::Severity severity;
  std::string code;
  std::string message;
};

std::vector<Diag> diags(const fb::StreamIndex& si) {
  std::vector<Diag> out;
  if (si.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *si.diagnostics()) {
      out.push_back({d->severity(), d->code()->str(), d->message()->str()});
    }
  }
  return out;
}

std::vector<std::string> codes(const fb::StreamIndex& si) {
  std::vector<std::string> out;
  for (const Diag& d : diags(si)) {
    out.push_back(d.code);
  }
  return out;
}

// Every frame's time base, and the pts in display order.
void check_timing(const fb::StreamIndex& si, int32_t num, int32_t den, int64_t step) {
  REQUIRE(si.frames() != nullptr);
  REQUIRE(si.frames()->size() > 1);
  for (const fb::FrameInfo* f : *si.frames()) {
    INFO("decode_index " << f->id()->decode_index());
    CHECK(f->timebase_num() == num);
    CHECK(f->timebase_den() == den);
    CHECK(f->pts() == int64_t{f->id()->display_index()} * step);
  }
}

double fps_of(const fb::FrameInfo& f, int64_t step) {
  return static_cast<double>(f.timebase_den()) / (static_cast<double>(f.timebase_num()) * static_cast<double>(step));
}

// The frame-count base: 1/1 with SYN-GEN-0104, which the consumers time at the assumed 25 fps.
void check_frame_count_base(const fb::StreamIndex& si) {
  check_timing(si, 1, 1, 1);
  CHECK(ovt::model::has_frame_count_base(si));
  const fb::FrameInfo& f = *si.frames()->Get(0);
  const ovt::model::TimeBase tb = ovt::model::effective_time_base(true, f.timebase_num(), f.timebase_den());
  CHECK(tb.assumed);
  CHECK(tb.num == 1);
  CHECK(tb.den == 25);
}

std::filesystem::path fixture(const char* name) {
  return std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name;
}

Bytes read_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

// (a) of the #1539 ruling.
TEST_CASE("index timing: an x264 raw stream with fixed_frame_rate_flag 0 gets 1/50, 25 fps and SYN-H264-0108 (#1539)",
          "[index][timing][fast]") {
  SECTION("the committed x264 stream") {
    const Bytes stream = read_file(fixture("h264.264"));
    const Bytes index = index_annexb(fb::Codec::H264, stream);
    const fb::StreamIndex& si = root(index);
    check_timing(si, 1, 50, 2);
    CHECK(fps_of(*si.frames()->Get(0), 2) == 25.0);
    const std::vector<Diag> d = diags(si);
    REQUIRE(d.size() == 1);
    CHECK(d[0].severity == fb::Severity::Info);
    CHECK(d[0].code == "SYN-H264-0108");
    CHECK(d[0].message == "VUI timing without fixed_frame_rate_flag; nominal frame rate assumed");
    CHECK_FALSE(ovt::model::has_frame_count_base(si));
  }
  SECTION("a synthetic stream: the flag changes only the diagnostic") {
    const Bytes nominal = index_annexb(fb::Codec::H264, h264_stream({.fixed_frame_rate = false}));
    check_timing(root(nominal), 1, 50, 2);
    CHECK(codes(root(nominal)) == std::vector<std::string>{"SYN-H264-0108"});
    const Bytes fixed = index_annexb(fb::Codec::H264, h264_stream({.fixed_frame_rate = true}));
    check_timing(root(fixed), 1, 50, 2);
    CHECK(codes(root(fixed)).empty());
  }
  SECTION("the bounds of the plausibility range are kept: 0.1 fps and 1000 fps") {
    const Bytes slow = index_annexb(fb::Codec::H264, h264_stream({.num_units_in_tick = 5, .time_scale = 1}));
    check_timing(root(slow), 5, 1, 2);
    const Bytes fast = index_annexb(fb::Codec::H264, h264_stream({.num_units_in_tick = 1, .time_scale = 2000}));
    check_timing(root(fast), 1, 2000, 2);
  }
}

// (b) of the #1539 ruling, at the index (the playback and `ovt index` halves are in the app and CLI tests).
TEST_CASE("index timing: a stream without VUI timing keeps 1/1 and SYN-GEN-0104, assumed at 25 fps (#1539)",
          "[index][timing][fast]") {
  SECTION("no VUI") {
    const Bytes index = index_annexb(fb::Codec::H264, h264_stream({}, /*vui=*/false));
    check_frame_count_base(root(index));
    const std::vector<Diag> d = diags(root(index));
    REQUIRE(d.size() == 1);
    CHECK(d[0].severity == fb::Severity::Info);
    CHECK(d[0].code == "SYN-GEN-0104");
    CHECK(d[0].message == ovt::model::kFrameCountBaseMessage);
  }
  SECTION("VUI without timing_info") {
    const Bytes index = index_annexb(fb::Codec::H264, h264_stream({.present = false}));
    check_frame_count_base(root(index));
    CHECK(codes(root(index)) == std::vector<std::string>{"SYN-GEN-0104"});
  }
  SECTION("a 1/1 time base without SYN-GEN-0104 is not the frame-count base") {
    CHECK_FALSE(ovt::model::is_frame_count_base(false, 1, 1));
    const ovt::model::TimeBase tb = ovt::model::effective_time_base(false, 1, 1);
    CHECK_FALSE(tb.assumed);
    CHECK(tb.den == 1);
  }
}

// Reviewer question Q1 on #1549: in the frame-count base a slot is a frame, so a field pair shares one slot and an
// untimed PAFF stream runs at 25 frames (50 fields) a second, as FFmpeg's raw H.264 reader does.
TEST_CASE("index timing: an untimed PAFF stream counts field pairs, so it runs at 25 frames a second (#1539)",
          "[index][timing][fast]") {
  constexpr uint32_t kPairs = 25;
  const Bytes index = index_annexb(fb::Codec::H264, h264_paff_stream(kPairs));
  const fb::StreamIndex& si = root(index);
  CHECK(codes(si) == std::vector<std::string>{"SYN-GEN-0104"});
  CHECK(ovt::model::has_frame_count_base(si));
  REQUIRE(si.frames()->size() == 2 * kPairs);
  REQUIRE(si.display_order()->size() == kPairs);  // one display slot per pair (§6.2.5)
  for (uint32_t i = 0; i < si.frames()->size(); ++i) {
    const fb::FrameInfo& f = *si.frames()->Get(i);
    INFO("decode_index " << i);
    CHECK(f.structure() == (i % 2 == 0 ? fb::PictureStructure::TopField : fb::PictureStructure::BottomField));
    CHECK(f.timebase_num() == 1);
    CHECK(f.timebase_den() == 1);
    CHECK(f.pts() == int64_t{i / 2});  // both fields of a pair carry the pair's slot
  }
  // At the assumed rate the last pair starts (kPairs - 1) / 25 s after the first: 25 pairs, not 25 fields, a second.
  const fb::FrameInfo& last = *si.frames()->Get(2 * kPairs - 1);
  const ovt::model::TimeBase tb = ovt::model::effective_time_base(true, last.timebase_num(), last.timebase_den());
  CHECK(static_cast<double>(last.pts()) * static_cast<double>(tb.num) / static_cast<double>(tb.den) ==
        static_cast<double>(kPairs - 1) / 25.0);
}

// (c) of the #1539 ruling.
TEST_CASE("index timing: zero or absurd timing falls back to 1/1 with SYN-GEN-0104 and SYN-GEN-0106 (#1539)",
          "[index][timing][fast]") {
  const auto check_fallback = [](const H264Timing& t, const std::string& message) {
    const Bytes index = index_annexb(fb::Codec::H264, h264_stream(t));
    const fb::StreamIndex& si = root(index);
    check_frame_count_base(si);
    const std::vector<Diag> d = diags(si);
    REQUIRE(d.size() == 2);
    CHECK(d[0].code == "SYN-GEN-0104");
    CHECK(d[1].severity == fb::Severity::Warning);
    CHECK(d[1].code == "SYN-GEN-0106");
    CHECK(d[1].message == message);
  };
  SECTION("time_scale 0") {
    check_fallback({.num_units_in_tick = 1, .time_scale = 0}, "implausible stream timing (1/0); frame-count time base");
  }
  SECTION("num_units_in_tick 0") {
    check_fallback({.num_units_in_tick = 0, .time_scale = 50},
                   "implausible stream timing (0/50); frame-count time base");
  }
  SECTION("a derived 1e6 fps") {
    check_fallback({.num_units_in_tick = 1, .time_scale = 2000000},
                   "implausible stream timing (1/2000000); frame-count time base");
  }
  SECTION("below 0.1 fps") {
    check_fallback({.num_units_in_tick = 6, .time_scale = 1}, "implausible stream timing (6/1); frame-count time base");
  }
  SECTION("above INT32_MAX") {
    check_fallback({.num_units_in_tick = 0x80000000U, .time_scale = 0xFFFFFFFFU},
                   "implausible stream timing (2147483648/4294967295); frame-count time base");
  }
}

// (d) of the #1539 ruling.
TEST_CASE("index timing: H.265 without SPS VUI timing takes the VPS timing (#1539)", "[index][timing][fast]") {
  SECTION("VPS timing 1/30") {
    const Bytes index =
        index_annexb(fb::Codec::H265, h265_stream({.present = true, .num_units_in_tick = 1, .time_scale = 30}));
    const fb::StreamIndex& si = root(index);
    REQUIRE(si.frames()->size() == 3);
    check_timing(si, 1, 30, 1);
    CHECK(fps_of(*si.frames()->Get(0), 1) == 30.0);
    CHECK(codes(si).empty());
  }
  SECTION("no VPS timing either: the frame-count base") {
    const Bytes index = index_annexb(fb::Codec::H265, h265_stream({}));
    check_frame_count_base(root(index));
    CHECK(codes(root(index)) == std::vector<std::string>{"SYN-GEN-0104"});
  }
  SECTION("implausible VPS timing: the fallback with SYN-GEN-0106") {
    const Bytes index =
        index_annexb(fb::Codec::H265, h265_stream({.present = true, .num_units_in_tick = 1, .time_scale = 1000000}));
    check_frame_count_base(root(index));
    CHECK(codes(root(index)) == std::vector<std::string>{"SYN-GEN-0104", "SYN-GEN-0106"});
  }
}
