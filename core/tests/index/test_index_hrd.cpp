// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.112: HRD buffer model and HrdTrace builder (chapter 7 §7.4.8; C API ovt_index_hrd_trace() of ovt/hrd.h).
// Acceptance tests 1–7; the `ovt hrd` wrapper (chapter 12 §12.2.21) is WI-4.543, so tests 1, 2, 5 and 6 run through
// the C API with the options its flags map onto. Spec questions: #858 (missing pic_timing), #859 (test 4 mutator).
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "index/hrd_model.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/syntax/h265/nal_header.hpp"
#include "ovt/cxx/syntax/h265/sps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "ovt/hrd.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
namespace idx = ovt::index;
using Bytes = std::vector<uint8_t>;

// ---- helpers --------------------------------------------------------------------------------------------------

// A committed seed of the index_builder fuzz target without its selector byte.
Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  b.erase(b.begin());
  return b;
}

// The module objects are linked without ovt_buffer_free(); a buffer is a new[] array (core/src/api/buffer.cpp).
Bytes take(ovt_Buffer& buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out(buf.data, buf.data + buf.size);
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

// A container and a stream with a built index over in-memory bytes (the name is the sniffer's extension hint) or
// over a file.
struct Opened {
  Opened(std::span<const uint8_t> bytes, const std::string& name) {
    memory.file = std::make_unique<ovt::io::MemoryFile>(bytes, name);
    open(&memory);
  }
  explicit Opened(const std::filesystem::path& path) {
    REQUIRE(ovt_file_open(path.string().c_str(), &disk) == OVT_OK);
    open(disk);
  }
  ~Opened() {
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(disk);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  void open(ovt_File* file) {
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &buf) == OVT_OK);
    index = take(buf);
  }
  [[nodiscard]] const fb::StreamIndex& root() const { return *flatbuffers::GetRoot<fb::StreamIndex>(index.data()); }
  // The file the index was built from.
  [[nodiscard]] const ovt::io::RandomAccessFile& raf() const { return disk != nullptr ? *disk->file : *memory.file; }

  ovt_File memory;
  ovt_File* disk = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  Bytes index;
};

ovt_HrdOptions options(int sched_sel_idx = 0, bool nal = true, int64_t override_ticks = -1) {
  ovt_HrdOptions o{};
  o.struct_size = sizeof(ovt_HrdOptions);
  o.sched_sel_idx = sched_sel_idx;
  o.nal_hrd = nal ? 1 : 0;
  o.initial_removal_delay_override = override_ticks;
  return o;
}

// Runs ovt_index_hrd_trace() and verifies the buffer as an HrdTrace.
Bytes trace_of(ovt_Stream* stream, const ovt_HrdOptions* opts, ovt_status expected = OVT_OK) {
  ovt_Buffer buf{nullptr, 0};
  const ovt_status status = ovt_index_hrd_trace(stream, opts, &buf);
  INFO("status " << ovt_status_string(status));
  REQUIRE(status == expected);
  if (status != OVT_OK) {
    CHECK(buf.data == nullptr);
    CHECK(buf.size == 0);
    return {};
  }
  Bytes out = take(buf);
  flatbuffers::Verifier verifier(out.data(), out.size());
  REQUIRE(verifier.VerifyBuffer<fb::HrdTrace>(nullptr));
  return out;
}

const fb::HrdTrace& hrd(const Bytes& trace) {
  return *flatbuffers::GetRoot<fb::HrdTrace>(trace.data());
}

std::vector<std::string> codes(const fb::HrdTrace& t) {
  std::vector<std::string> out;
  if (t.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *t.diagnostics()) {
      out.emplace_back(d->code()->str());
    }
  }
  return out;
}

// Writes RBSP bits and emits NAL unit bytes with emulation prevention (H.264 §7.4.1.1).
class BitWriter {
 public:
  void u(uint32_t bits, uint64_t v) {
    for (uint32_t i = bits; i-- > 0;) {
      bit(((v >> i) & 1U) != 0);
    }
  }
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
  void align_one() {  // bit 1 then zeros to the byte boundary (rbsp_trailing_bits / payload alignment)
    bit(true);
    while (n_ % 8 != 0) {
      bit(false);
    }
  }
  [[nodiscard]] bool aligned() const { return n_ % 8 == 0; }
  void bytes(std::span<const uint8_t> b) {
    for (const uint8_t x : b) {
      u(8, x);
    }
  }
  [[nodiscard]] const Bytes& rbsp() const { return out_; }
  // The NAL unit: byte 0 is the header, emulation prevention after it.
  [[nodiscard]] Bytes nal() const {
    Bytes out;
    unsigned zeros = 0;
    for (size_t i = 0; i < out_.size(); ++i) {
      const uint8_t b = out_[i];
      if (i > 0 && zeros >= 2 && b <= 3) {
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

// The parameters of the synthetic H.264 stream: 2 Mbit/s CBR, CPB 2 Mbit, tc = 1/30 s = 3000 ticks, 24-bit delays.
constexpr uint64_t kBitRate = 2000000;
constexpr uint64_t kCpbSize = 2000000;
constexpr uint32_t kTimeScale = 30;
constexpr uint64_t kTc = 3000;

// A Main-profile SPS (2x2 macroblocks, pic_order_cnt_type 2, log2_max_frame_num 4) with VUI timing and NAL HRD.
Bytes sps_hrd(bool cbr = true, bool vcl_too = false) {
  BitWriter w;
  w.u(8, 0x67);  // nal_ref_idc 3, nal_unit_type 7
  w.u(8, 77);    // profile_idc Main
  w.u(8, 0);
  w.u(8, 30);  // level_idc
  w.ue(0);     // seq_parameter_set_id
  w.ue(0);     // log2_max_frame_num_minus4
  w.ue(2);     // pic_order_cnt_type
  w.ue(1);     // max_num_ref_frames
  w.u(1, 0);   // gaps_in_frame_num_value_allowed_flag
  w.ue(1);     // pic_width_in_mbs_minus1
  w.ue(1);     // pic_height_in_map_units_minus1
  w.u(1, 1);   // frame_mbs_only_flag
  w.u(1, 1);   // direct_8x8_inference_flag
  w.u(1, 0);   // frame_cropping_flag
  w.u(1, 1);   // vui_parameters_present_flag
  w.u(1, 0);   // aspect_ratio_info_present_flag
  w.u(1, 0);   // overscan_info_present_flag
  w.u(1, 0);   // video_signal_type_present_flag
  w.u(1, 0);   // chroma_loc_info_present_flag
  w.u(1, 1);   // timing_info_present_flag
  w.u(32, 1);  // num_units_in_tick
  w.u(32, kTimeScale);
  w.u(1, 1);  // fixed_frame_rate_flag
  const auto hrd = [&] {
    w.ue(0);                                         // cpb_cnt_minus1
    w.u(4, 0);                                       // bit_rate_scale
    w.u(4, 0);                                       // cpb_size_scale
    w.ue(static_cast<uint32_t>(kBitRate / 64 - 1));  // bit_rate_value_minus1: BitRate = (v + 1) << 6
    w.ue(static_cast<uint32_t>(kCpbSize / 16 - 1));  // cpb_size_value_minus1: CpbSize = (v + 1) << 4
    w.u(1, cbr ? 1 : 0);                             // cbr_flag
    w.u(5, 23);                                      // initial_cpb_removal_delay_length_minus1
    w.u(5, 23);                                      // cpb_removal_delay_length_minus1
    w.u(5, 23);                                      // dpb_output_delay_length_minus1
    w.u(5, 24);                                      // time_offset_length
  };
  w.u(1, 1);  // nal_hrd_parameters_present_flag
  hrd();
  w.u(1, vcl_too ? 1 : 0);  // vcl_hrd_parameters_present_flag
  if (vcl_too) {
    hrd();
  }
  w.u(1, 0);  // low_delay_hrd_flag
  w.u(1, 0);  // pic_struct_present_flag
  w.u(1, 0);  // bitstream_restriction_flag
  w.align_one();
  return w.nal();
}

Bytes pps_plain() {
  BitWriter w;
  w.u(8, 0x68);  // nal_ref_idc 3, nal_unit_type 8
  w.ue(0);       // pic_parameter_set_id
  w.ue(0);       // seq_parameter_set_id
  w.u(1, 0);     // entropy_coding_mode_flag
  w.u(1, 0);     // bottom_field_pic_order_in_frame_present_flag
  w.ue(0);       // num_slice_groups_minus1
  w.ue(0);       // num_ref_idx_l0_default_active_minus1
  w.ue(0);       // num_ref_idx_l1_default_active_minus1
  w.u(1, 0);     // weighted_pred_flag
  w.u(2, 0);     // weighted_bipred_idc
  w.se(0);       // pic_init_qp_minus26
  w.se(0);       // pic_init_qs_minus26
  w.se(0);       // chroma_qp_index_offset
  w.u(1, 1);     // deblocking_filter_control_present_flag
  w.u(1, 0);     // constrained_intra_pred_flag
  w.u(1, 0);     // redundant_pic_cnt_present_flag
  w.align_one();
  return w.nal();
}

// One sei_message() of payloadType `type` with the bits of `payload` (byte-aligned by the writer).
void sei_message(BitWriter& w, uint32_t type, const Bytes& payload) {
  w.u(8, type);
  w.u(8, payload.size());
  w.bytes(payload);
}

// An SEI NAL unit with a buffering_period (when `initial_delay` >= 0; one delay pair per HRD present) and a
// pic_timing.
Bytes sei_timing(int64_t initial_delay, uint64_t initial_offset, uint64_t cpb_removal_delay, bool vcl_too,
                 uint64_t dpb_delay = 0) {
  BitWriter w;
  w.u(8, 0x06);
  if (initial_delay >= 0) {
    BitWriter bp;
    bp.ue(0);  // seq_parameter_set_id
    for (int hrd = 0; hrd < (vcl_too ? 2 : 1); ++hrd) {
      bp.u(24, static_cast<uint64_t>(initial_delay));
      bp.u(24, initial_offset);
    }
    if (!bp.aligned()) {
      bp.align_one();
    }
    sei_message(w, 0, bp.rbsp());
  }
  BitWriter pt;
  pt.u(24, cpb_removal_delay);
  pt.u(24, dpb_delay);
  sei_message(w, 1, pt.rbsp());
  w.align_one();  // rbsp_trailing_bits
  return w.nal();
}

// A slice NAL unit of `payload_bytes` bytes in all (header included): an IDR I slice or a P slice.
Bytes slice(bool idr, uint32_t frame_num, size_t payload_bytes) {
  BitWriter w;
  w.u(8, idr ? 0x65 : 0x41);  // nal_ref_idc 3 / 2, nal_unit_type 5 / 1
  w.ue(0);                    // first_mb_in_slice
  w.ue(idr ? 7 : 5);          // slice_type I / P
  w.ue(0);                    // pic_parameter_set_id
  w.u(4, frame_num);
  if (idr) {
    w.ue(0);  // idr_pic_id
  } else {
    w.u(1, 0);  // num_ref_idx_active_override_flag
    w.u(1, 0);  // ref_pic_list_modification_flag_l0
  }
  if (idr) {
    w.u(1, 0);  // no_output_of_prior_pics_flag
    w.u(1, 0);  // long_term_reference_flag
  } else {
    w.u(1, 0);  // adaptive_ref_pic_marking_mode_flag
  }
  w.se(0);  // slice_qp_delta
  w.ue(1);  // disable_deblocking_filter_idc
  w.align_one();
  Bytes out = w.nal();
  REQUIRE(out.size() < payload_bytes);
  out.resize(payload_bytes - 1, 0x55);  // slice_data() stand-in: no 00 00 0x pattern
  out.push_back(0x80);                  // rbsp_slice_trailing_bits
  return out;
}

// CpbSize of the stream under acceptance test 4's mutator (set by the test before the mutator runs).
uint64_t kCpbSizeOf = 0;  // NOLINT(*-avoid-non-const-global-variables)

struct SyntheticAu {
  int64_t initial_delay = -1;  // >= 0: carries a buffering_period with this initial_cpb_removal_delay
  uint64_t initial_offset = 0;
  uint64_t cpb_removal_delay = 0;
  size_t slice_bytes = 200;
};

// SPS, PPS, then one access unit (SEI + slice) per entry; the first slice is the IDR.
Bytes synthetic_h264(const std::vector<SyntheticAu>& aus, bool cbr = true, bool vcl_too = false) {
  Bytes stream;
  annexb(stream, sps_hrd(cbr, vcl_too));
  annexb(stream, pps_plain());
  uint32_t frame_num = 0;
  for (size_t i = 0; i < aus.size(); ++i) {
    annexb(stream, sei_timing(aus[i].initial_delay, aus[i].initial_offset, aus[i].cpb_removal_delay, vcl_too));
    annexb(stream, slice(i == 0, frame_num, aus[i].slice_bytes));
    frame_num = (frame_num + 1) % 16;
  }
  return stream;
}

// The two-period stream of acceptance test 7: period 2 starts at access unit 5 with cpb_removal_delay 10.
std::vector<SyntheticAu> two_periods() {
  std::vector<SyntheticAu> aus;
  aus.push_back({.initial_delay = 45000, .initial_offset = 0, .cpb_removal_delay = 0});
  for (uint64_t d = 1; d <= 4; ++d) {
    aus.push_back({.cpb_removal_delay = d});
  }
  aus.push_back({.initial_delay = 45000, .initial_offset = 0, .cpb_removal_delay = 10});
  aus.push_back({.cpb_removal_delay = 1});
  aus.push_back({.cpb_removal_delay = 2});
  return aus;
}

}  // namespace

// ---- arithmetic -----------------------------------------------------------------------------------------------

TEST_CASE("hrd: muldiv64 is exact with 128-bit intermediates and rounds to nearest", "[index][hrd][fast]") {
  CHECK(idx::muldiv64(300000, 90000, 2000000) == 13500);
  CHECK(idx::muldiv64(1, 90000, 60) == 1500);
  CHECK(idx::muldiv64(1001, 90000, 60000) == 1502);  // 1501.5 rounds up
  CHECK(idx::muldiv64(1, 1, 3) == 0);
  CHECK(idx::muldiv64(2, 1, 3) == 1);
  CHECK(idx::muldiv64(UINT64_C(0xFFFFFFFFFFFFFFFF), 90000, 90000) == UINT64_C(0xFFFFFFFFFFFFFFFF));
  CHECK(idx::muldiv64(UINT64_C(1) << 40, UINT64_C(1) << 40, UINT64_C(1) << 40) == (UINT64_C(1) << 40));
  CHECK(idx::muldiv64_ceil(1, 1, 3) == 1);
  CHECK(idx::muldiv64_ceil(3, 1, 3) == 1);
  CHECK(idx::muldiv64_ceil(0, 7, 3) == 0);
  CHECK(idx::muldiv64_ceil(40750, 30, 90000) == 14);  // 13.58 frames of 3000 ticks
}

// ---- acceptance test 3: the hand-computed golden ------------------------------------------------------------------

TEST_CASE("hrd: the 5-access-unit hand trace is reproduced tick for tick", "[index][hrd][fast][golden]") {
  std::ifstream in(std::filesystem::path(OVT_GOLDEN_HRD_DIR) / "hand_trace_cbr.json");
  REQUIRE(in.good());
  const nlohmann::json doc = nlohmann::json::parse(in);
  const nlohmann::json& hp = doc.at("hrd_parameters");
  idx::HrdParams params;
  params.bit_rate = hp.at("bit_rate_bps").get<uint64_t>();
  params.cpb_size = hp.at("cpb_size_bits").get<uint64_t>();
  params.cbr = hp.at("cbr").get<bool>();
  params.low_delay = hp.at("low_delay_hrd").get<bool>();
  params.num_units_in_tick = hp.at("num_units_in_tick").get<uint32_t>();
  params.time_scale = hp.at("time_scale").get<uint32_t>();
  params.cpb_removal_delay_bits = hp.at("cpb_removal_delay_length_minus1").get<uint32_t>() + 1;

  idx::HrdModel model;
  for (const nlohmann::json& a : doc.at("access_units")) {
    idx::HrdAuInput au;
    au.decode_index = a.at("decode_index").get<uint32_t>();
    au.bits = a.at("bits").get<uint64_t>();
    au.params = params;
    au.buffering_period = a.at("buffering_period").get<bool>();
    if (au.buffering_period) {
      au.initial_cpb_removal_delay = a.at("initial_cpb_removal_delay").get<uint64_t>();
      au.initial_cpb_removal_delay_offset = a.at("initial_cpb_removal_delay_offset").get<uint64_t>();
    }
    au.pic_timing = true;
    au.cpb_removal_delay = a.at("cpb_removal_delay").get<uint32_t>();
    model.add(au);
  }
  const idx::HrdResult r = model.finish();
  const nlohmann::json& expected = doc.at("trace");
  REQUIRE(r.points.size() == expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    INFO("access unit " << i);
    const nlohmann::json& e = expected[i];
    CHECK(r.points[i].decode_index == e.at("decode_index").get<uint32_t>());
    CHECK(r.points[i].init_arrival_time_90k == e.at("init_arrival_time_90k").get<uint64_t>());
    CHECK(r.points[i].final_arrival_time_90k == e.at("final_arrival_time_90k").get<uint64_t>());
    CHECK(r.points[i].removal_time_90k == e.at("removal_time_90k").get<uint64_t>());
    CHECK(r.points[i].cpb_fullness_bits == e.at("cpb_fullness_bits").get<uint64_t>());
    CHECK(r.points[i].overflow == e.at("overflow").get<bool>());
    CHECK(r.points[i].underflow == e.at("underflow").get<bool>());
  }
  CHECK(r.underflow_count == doc.at("underflow_count").get<uint32_t>());
  CHECK(r.overflow_count == doc.at("overflow_count").get<uint32_t>());
  CHECK(r.diagnostics.size() == r.underflow_count + r.overflow_count);
}

// ---- the model over hand-made inputs
// ---------------------------------------------------------------------------------

TEST_CASE("hrd: cpb_removal_delay unwraps modulo 2^length and the override replaces the initial delay",
          "[index][hrd][fast]") {
  idx::HrdParams params;
  params.bit_rate = kBitRate;
  params.cpb_size = kCpbSize;
  params.cbr = true;
  params.num_units_in_tick = 1;
  params.time_scale = kTimeScale;
  params.cpb_removal_delay_bits = 4;  // wraps at 16
  idx::HrdModel model(/*initial_removal_delay_override=*/9000);
  idx::HrdAuInput au;
  au.params = params;
  au.bits = 8000;
  au.buffering_period = true;
  au.initial_cpb_removal_delay = 45000;
  au.pic_timing = true;
  model.add(au);
  au.buffering_period = false;
  for (uint32_t d = 1; d <= 20; ++d) {
    au.decode_index = d;
    au.cpb_removal_delay = d % 16;
    model.add(au);
  }
  const idx::HrdResult r = model.finish();
  REQUIRE(r.points.size() == 21);
  CHECK(r.points[0].removal_time_90k == 9000);  // the override, not 45000
  for (uint32_t d = 1; d <= 20; ++d) {
    INFO("access unit " << d);
    CHECK(r.points[d].removal_time_90k == 9000 + d * kTc);  // 17 .. 20 unwrapped past the 4-bit wrap
  }
  CHECK(r.underflow_count == 0);
  CHECK(r.overflow_count == 0);
}

TEST_CASE("hrd: low_delay_hrd_flag delays a big picture's removal by whole ticks instead of underflowing",
          "[index][hrd][fast]") {
  idx::HrdParams params;
  params.bit_rate = kBitRate;
  params.cpb_size = kCpbSize;
  params.cbr = false;
  params.low_delay = true;
  params.num_units_in_tick = 1;
  params.time_scale = kTimeScale;
  idx::HrdModel model;
  idx::HrdAuInput au;
  au.params = params;
  au.bits = 1000000;  // 45000 ticks of arrival at 2 Mbit/s
  au.buffering_period = true;
  au.initial_cpb_removal_delay = 20000;
  au.initial_cpb_removal_delay_offset = 1000;
  au.pic_timing = true;
  model.add(au);
  const idx::HrdResult r = model.finish();
  REQUIRE(r.points.size() == 1);
  CHECK(r.points[0].final_arrival_time_90k == 45000);
  // t_r = t_r,n + tc * Ceil((t_af - t_r,n) / tc) = 20000 + 3000 * Ceil(25000 / 3000) = 20000 + 27000
  CHECK(r.points[0].removal_time_90k == 47000);
  CHECK_FALSE(r.points[0].underflow);
  CHECK(r.underflow_count == 0);
  CHECK(r.diagnostics.empty());
}

TEST_CASE("hrd: a pic_timing before the first buffering_period is DEC-HRD-0002 and the trace starts at the period",
          "[index][hrd][fast]") {
  idx::HrdParams params;
  params.bit_rate = kBitRate;
  params.cpb_size = kCpbSize;
  params.cbr = true;
  params.num_units_in_tick = 1;
  params.time_scale = kTimeScale;
  idx::HrdModel model;
  idx::HrdAuInput au;
  au.params = params;
  au.bits = 8000;
  au.pic_timing = true;
  au.cpb_removal_delay = 1;
  model.add(au);  // AU 0: no buffering period yet
  au.decode_index = 1;
  model.add(au);
  au.decode_index = 2;
  au.buffering_period = true;
  au.initial_cpb_removal_delay = 30000;
  model.add(au);
  const idx::HrdResult r = model.finish();
  REQUIRE(r.points.size() == 1);
  CHECK(r.points[0].decode_index == 2);
  CHECK(r.points[0].removal_time_90k == 30000);
  REQUIRE(r.diagnostics.size() == 1);  // once for the gap, not per access unit
  CHECK(r.diagnostics[0].code == "DEC-HRD-0002");
  CHECK(r.diagnostics[0].severity == fb::Severity::Error);
}

TEST_CASE("hrd: H.265 AuCpbRemovalDelayVal is au_cpb_removal_delay_minus1 + 1 and sub-picture HRD is DEC-HRD-0003",
          "[index][hrd][fast]") {
  idx::HrdParams params;
  params.bit_rate = kBitRate;
  params.cpb_size = kCpbSize;
  params.cbr = true;
  params.num_units_in_tick = 1;
  params.time_scale = kTimeScale;
  params.sub_pic_hrd = true;
  idx::HrdModel model;
  idx::HrdAuInput au;
  au.params = params;
  au.bits = 8000;
  au.buffering_period = true;
  au.initial_cpb_removal_delay = 30000;
  au.pic_timing = true;
  au.cpb_removal_delay_is_minus1 = true;
  model.add(au);
  au.buffering_period = false;
  au.decode_index = 1;
  au.cpb_removal_delay = 0;  // AuCpbRemovalDelayVal 1
  model.add(au);
  const idx::HrdResult r = model.finish();
  REQUIRE(r.points.size() == 2);
  CHECK(r.points[1].removal_time_90k == 30000 + kTc);
  REQUIRE(r.diagnostics.size() == 1);
  CHECK(r.diagnostics[0].code == "DEC-HRD-0003");
  CHECK(r.diagnostics[0].severity == fb::Severity::Info);
}

// ---- the C API over the synthetic H.264 stream -----------------------------------------------------------------

TEST_CASE("hrd: acceptance test 7 — the first access unit of a subsequent period recurses on the previous period",
          "[index][hrd][fast]") {
  const Bytes stream = synthetic_h264(two_periods());
  Opened o(stream, "two_periods.h264");
  REQUIRE(o.root().frames()->size() == 8);
  const ovt_HrdOptions opts = options();
  const Bytes trace = trace_of(o.stream, &opts);
  const fb::HrdTrace& t = hrd(trace);
  REQUIRE(t.frame() != nullptr);
  REQUIRE(t.frame()->size() == 8);
  const auto removal = [&](uint32_t n) { return t.frame()->Get(n)->removal_time_90k(); };
  CHECK(removal(0) == 45000);
  CHECK(removal(4) == 45000 + 4 * kTc);
  CHECK(removal(5) == removal(0) + 30000);  // 10 * tc from access unit 0, not from access unit 4
  CHECK(removal(6) == removal(5) + kTc);
  CHECK(removal(7) == removal(5) + 2 * kTc);
  CHECK(t.bit_rate_bps() == kBitRate);
  CHECK(t.cpb_size_bits() == kCpbSize);
  CHECK(t.sched_sel_idx() == 0);
  CHECK(t.nal_hrd());
  CHECK(t.cbr());
  CHECK_FALSE(t.low_delay_hrd());
  CHECK(t.conformance_type() == 2);
  CHECK(t.overflow_count() == 0);
  CHECK(t.underflow_count() == 0);
  CHECK(codes(t).empty());
  // CBR (item 2): every access unit starts arriving when the previous one has arrived; type II counts the whole
  // access unit including start codes, which is FrameInfo.size_bytes (chapter 7 §7.4.2 S7).
  for (uint32_t n = 0; n < 8; ++n) {
    INFO("access unit " << n);
    const fb::HrdPoint* p = t.frame()->Get(n);
    CHECK(p->decode_index() == n);
    if (n > 0) {
      CHECK(p->init_arrival_time_90k() == t.frame()->Get(n - 1)->final_arrival_time_90k());
    }
    const uint64_t bytes = o.root().frames()->Get(n)->size_bytes();
    CHECK(bytes > 204);
    CHECK(p->final_arrival_time_90k() - p->init_arrival_time_90k() == idx::muldiv64(bytes * 8, 90000, kBitRate));
    CHECK(p->cpb_fullness_bits() > 0);
    CHECK_FALSE(p->overflow());
    CHECK_FALSE(p->underflow());
  }
  // Determinism (chapter 0 §0.7.5): the same call gives the same bytes.
  CHECK(trace_of(o.stream, &opts) == trace);
  // NULL options are the defaults.
  CHECK(trace_of(o.stream, nullptr) == trace);
}

TEST_CASE("hrd: type I counts VCL and filler units only and needs the VCL HRD", "[index][hrd][fast]") {
  SECTION("NAL HRD only: --type vcl is SYN-HRD-0001 (OVT_E_UNSUPPORTED)") {
    const Bytes stream = synthetic_h264(two_periods());
    Opened o(stream, "nal_only.h264");
    const ovt_HrdOptions vcl = options(0, false);
    (void)trace_of(o.stream, &vcl, OVT_E_UNSUPPORTED);
  }
  SECTION("both HRDs: type I counts the slice NAL units without start codes") {
    const Bytes stream = synthetic_h264(two_periods(), true, true);
    Opened o(stream, "both.h264");
    const ovt_HrdOptions vcl = options(0, false);
    const Bytes trace = trace_of(o.stream, &vcl);
    const fb::HrdTrace& t = hrd(trace);
    CHECK_FALSE(t.nal_hrd());
    CHECK(t.conformance_type() == 1);
    REQUIRE(t.frame()->size() == 8);
    for (uint32_t n = 0; n < 8; ++n) {
      const fb::HrdPoint* p = t.frame()->Get(n);
      CHECK(p->final_arrival_time_90k() - p->init_arrival_time_90k() ==
            idx::muldiv64(uint64_t{200} * 8, 90000, kBitRate));
    }
  }
}

TEST_CASE("hrd: --initial-removal-delay replaces every buffering period's initial_cpb_removal_delay",
          "[index][hrd][fast]") {
  const Bytes stream = synthetic_h264(two_periods());
  Opened o(stream, "override.h264");
  const ovt_HrdOptions opts = options(0, true, 9000);
  const Bytes trace = trace_of(o.stream, &opts);
  const fb::HrdTrace& t = hrd(trace);
  REQUIRE(t.frame()->size() == 8);
  CHECK(t.frame()->Get(0)->removal_time_90k() == 9000);
  CHECK(t.frame()->Get(5)->removal_time_90k() == 9000 + 10 * kTc);
}

// The size mutator of acceptance test 4: b(0) raised above CpbSize (SPEC-ASSUMPTION(#859): doubling the first
// access unit of the x264 VBR encode leaves it far below CpbSize and its final arrival far before its removal, so
// nothing is violated; the mutation that provokes a report is one past the CPB size).
void raise_first_above_cpb(std::vector<uint64_t>& bits) {
  bits.at(0) = std::max(bits.at(0) * 2, kCpbSizeOf + 8);
}

TEST_CASE("hrd: a first access unit raised above CpbSize in a VBR stream is reported for that access unit",
          "[index][hrd][fast]") {
  std::vector<SyntheticAu> aus = two_periods();
  aus[0].slice_bytes = 100000;  // 0.8 Mbit: within CpbSize and arrived (36000 ticks) before its removal at 45000
  const Bytes stream = synthetic_h264(aus, /*cbr=*/false);
  Opened o(stream, "vbr.h264");
  const fb::StreamIndex& index = o.root();
  const idx::HrdOptions opts;
  const Bytes plain = idx::build_hrd_trace(index, o.raf(), opts, true);
  CHECK_FALSE(hrd(plain).cbr());
  CHECK(hrd(plain).overflow_count() == 0);
  CHECK(hrd(plain).underflow_count() == 0);
  kCpbSizeOf = hrd(plain).cpb_size_bits();
  const Bytes mutated = idx::build_hrd_trace(index, o.raf(), opts, true, raise_first_above_cpb);
  const fb::HrdTrace& t = hrd(mutated);
  const std::vector<std::string> c = codes(t);
  REQUIRE_FALSE(c.empty());
  CHECK((c[0] == "DEC-HRD-0010" || c[0] == "DEC-HRD-0011"));
  // The first report names access unit 0, the mutated one (the CPB state carries over to the following access
  // units, which are flagged as the model finds them).
  CHECK(t.diagnostics()->Get(0)->message()->str().find("access unit 0") != std::string::npos);
  // 2 Mbit + 8 bits take 90000 ticks to arrive at 2 Mbit/s, past the removal at 45000: an underflow.
  CHECK(t.frame()->Get(0)->underflow());
  CHECK(c[0] == "DEC-HRD-0011");
  CHECK(t.overflow_count() + t.underflow_count() == c.size());
}

TEST_CASE("hrd: ovt_index_hrd_trace argument checks", "[index][hrd][fast]") {
  const Bytes stream = synthetic_h264(two_periods());
  Opened o(stream, "args.h264");
  ovt_Buffer buf{nullptr, 0};
  CHECK(ovt_index_hrd_trace(nullptr, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_index_hrd_trace(o.stream, nullptr, nullptr) == OVT_E_INVALID_ARG);
  ovt_HrdOptions small = options();
  small.struct_size = sizeof(uint32_t);
  CHECK(ovt_index_hrd_trace(o.stream, &small, &buf) == OVT_E_INVALID_ARG);
  const ovt_HrdOptions negative = options(-1);
  CHECK(ovt_index_hrd_trace(o.stream, &negative, &buf) == OVT_E_INVALID_ARG);
  const ovt_HrdOptions bad_override = options(0, true, -2);
  CHECK(ovt_index_hrd_trace(o.stream, &bad_override, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);
  // sched_sel_idx beyond cpb_cnt_minus1 (0) is unsupported, not an argument error.
  const ovt_HrdOptions sched1 = options(1);
  (void)trace_of(o.stream, &sched1, OVT_E_UNSUPPORTED);
  // An unbuilt index.
  ovt_Stream* fresh = nullptr;
  REQUIRE(ovt_stream_open(o.container, 0, &fresh) == OVT_OK);
  CHECK(ovt_index_hrd_trace(fresh, nullptr, &buf) == OVT_E_INVALID_ARG);
  ovt_stream_close(fresh);
}

// ---- committed seeds: x264 CBR with filler, AV1, H.264 without HRD -------------------------------------------------

TEST_CASE("hrd: the x264 CBR seed with filler data gives a clean type II trace", "[index][hrd][fast]") {
  const Bytes stream = seed("seed_s_h264_cbr_hrd_filler.bin");
  Opened o(stream, "cbr_filler.h264");
  const ovt_HrdOptions opts = options();
  const Bytes trace = trace_of(o.stream, &opts);
  const fb::HrdTrace& t = hrd(trace);
  REQUIRE(t.frame() != nullptr);
  CHECK(t.frame()->size() == o.root().frames()->size());
  CHECK(t.cbr());
  CHECK(t.bit_rate_bps() == 99968);  // 100 kbit/s quantised to the bit_rate_scale step: (1561 + 1) << 6
  CHECK(t.overflow_count() == 0);
  CHECK(t.underflow_count() == 0);
  for (uint32_t n = 1; n < t.frame()->size(); ++n) {
    CHECK(t.frame()->Get(n)->init_arrival_time_90k() == t.frame()->Get(n - 1)->final_arrival_time_90k());
    CHECK(t.frame()->Get(n)->removal_time_90k() > t.frame()->Get(n - 1)->removal_time_90k());
  }
  CHECK(trace_of(o.stream, &opts) == trace);
}

TEST_CASE(
    "hrd: AV1 is OVT_E_UNSUPPORTED (DEC-HRD-0001) and an H.264 stream without hrd_parameters is "
    "OVT_E_UNSUPPORTED (SYN-HRD-0001)",
    "[index][hrd][fast]") {
  SECTION("AV1 OBU") {
    const Bytes stream = seed("seed_0_altref_gop.bin");
    Opened o(stream, "altref.obu");
    (void)trace_of(o.stream, nullptr, OVT_E_UNSUPPORTED);
  }
  SECTION("H.264 baseline without VUI") {
    const Bytes stream = seed("seed_s_h264_baseline.bin");
    Opened o(stream, "baseline.h264");
    (void)trace_of(o.stream, nullptr, OVT_E_UNSUPPORTED);
  }
}

// ---- acceptance tests 1, 2, 4, 5 and 6 over the synthetic corpus ---------------------------------------------------

TEST_CASE("hrd: acceptance test 1 — x264 --nal-hrd cbr: no overflow, no underflow, back-to-back arrival",
          "[index][hrd][fast][needs-corpus]") {
  Opened o(ovt::test::corpus_or_skip("syn_h264_hrd_cbr"));
  const ovt_HrdOptions opts = options();  // ovt hrd --type nal
  const Bytes trace = trace_of(o.stream, &opts);
  const fb::HrdTrace& t = hrd(trace);
  REQUIRE(t.frame() != nullptr);
  CHECK(t.frame()->size() == o.root().frames()->size());
  CHECK(t.cbr());
  CHECK(t.overflow_count() == 0);
  CHECK(t.underflow_count() == 0);
  CHECK(codes(t).empty());
  for (uint32_t n = 1; n < t.frame()->size(); ++n) {
    INFO("access unit " << n);
    CHECK(t.frame()->Get(n)->init_arrival_time_90k() == t.frame()->Get(n - 1)->final_arrival_time_90k());
  }
}

TEST_CASE("hrd: acceptance test 2 — x265 --hrd CBR: no overflow, no underflow, 3 Mbit/s within the scale step",
          "[index][hrd][fast][needs-corpus]") {
  Opened o(ovt::test::corpus_or_skip("syn_h265_hrd_cbr"));
  const ovt_HrdOptions opts = options();
  const Bytes trace = trace_of(o.stream, &opts);
  const fb::HrdTrace& t = hrd(trace);
  REQUIRE(t.frame() != nullptr);
  CHECK(t.frame()->size() == o.root().frames()->size());
  CHECK(t.overflow_count() == 0);
  CHECK(t.underflow_count() == 0);
  // bit_rate_scale from the first SPS of the stream (hrd_parameters() of its VUI).
  const fb::StreamIndex& index = o.root();
  const auto sps_unit = std::ranges::find_if(*index.units(), [](const fb::Unit* u) { return u->type() == 33; });
  REQUIRE(sps_unit != index.units()->end());
  ovt_Buffer rbsp{nullptr, 0};
  REQUIRE(ovt_stream_unit_bytes(o.stream, (*sps_unit)->index(), nullptr, &rbsp) == OVT_OK);
  const Bytes sps_rbsp = take(rbsp);
  ovt::BitReader br(sps_rbsp);
  ovt::syntax::SyntaxBuilder sb(br);
  sb.set_recording(false);
  const auto nal = ovt::syntax::h265::parse_nal_header(br, sb);
  const ovt::syntax::h265::Sps sps = ovt::syntax::h265::parse_sps(br, sb, nal.nuh_layer_id);
  REQUIRE(sps.vui.has_value());
  REQUIRE(sps.vui->hrd_parameters.has_value());
  const uint64_t step = uint64_t{1} << (6U + sps.vui->hrd_parameters->bit_rate_scale);
  const auto rate = static_cast<int64_t>(t.bit_rate_bps());
  INFO("bit_rate_bps " << rate << " step " << step);
  CHECK(std::abs(rate - 3000000) <= static_cast<int64_t>(step));
}

TEST_CASE(
    "hrd: acceptance test 4 — x264 --nal-hrd vbr with b(0) raised above CpbSize reports DEC-HRD-0010 or "
    "DEC-HRD-0011 for access unit 0",
    "[index][hrd][fast][needs-corpus]") {
  Opened o(ovt::test::corpus_or_skip("syn_h264_hrd_vbr"));
  const fb::StreamIndex& index = o.root();
  const idx::HrdOptions opts;
  const Bytes plain_bytes = idx::build_hrd_trace(index, o.raf(), opts, true);
  const fb::HrdTrace& plain = hrd(plain_bytes);
  CHECK_FALSE(plain.cbr());
  CHECK(plain.overflow_count() == 0);
  CHECK(plain.underflow_count() == 0);
  REQUIRE(plain.frame()->size() >= 2);
  // Doubling alone (the literal acceptance line) violates nothing in this encode; see SPEC-ASSUMPTION(#859).
  const Bytes doubled =
      idx::build_hrd_trace(index, o.raf(), opts, true, [](std::vector<uint64_t>& bits) { bits.at(0) *= 2; });
  if (!codes(hrd(doubled)).empty()) {
    CHECK(hrd(doubled).diagnostics()->Get(0)->message()->str().find("access unit 0") != std::string::npos);
  }
  kCpbSizeOf = plain.cpb_size_bits();
  const Bytes mutated = idx::build_hrd_trace(index, o.raf(), opts, true, raise_first_above_cpb);
  const fb::HrdTrace& t = hrd(mutated);
  const std::vector<std::string> c = codes(t);
  REQUIRE_FALSE(c.empty());
  CHECK((c[0] == "DEC-HRD-0010" || c[0] == "DEC-HRD-0011"));
  CHECK(t.diagnostics()->Get(0)->message()->str().find("access unit 0") != std::string::npos);
  CHECK((t.frame()->Get(0)->overflow() || t.frame()->Get(0)->underflow()));
  CHECK(t.overflow_count() + t.underflow_count() == c.size());
}

TEST_CASE("hrd: acceptance tests 5 and 6 — AV1 and an H.264 stream without hrd_parameters are OVT_E_UNSUPPORTED",
          "[index][hrd][fast][needs-corpus]") {
  SECTION("syn_av1_gop60_1080p: DEC-HRD-0001") {
    Opened o(ovt::test::corpus_or_skip("syn_av1_gop60_1080p"));
    (void)trace_of(o.stream, nullptr, OVT_E_UNSUPPORTED);
  }
  SECTION("syn_h264_gop60_1080p: SYN-HRD-0001") {
    Opened o(ovt::test::corpus_or_skip("syn_h264_gop60_1080p"));
    (void)trace_of(o.stream, nullptr, OVT_E_UNSUPPORTED);
  }
}
