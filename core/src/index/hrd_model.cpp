// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// HRD buffer model (chapter 7 §7.4.8, WI-4.112). The equations are H.264 (08/2021) §C.1.1 / §C.1.2 and H.265
// (09/2023) §C.2.2 / §C.2.3; every time is a 90 kHz tick, every product-quotient goes through muldiv64.

#include "index/hrd_model.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <utility>

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/rbsp.hpp"
#include "ovt/cxx/syntax/h264/nal_header.hpp"
#include "ovt/cxx/syntax/h264/sei.hpp"
#include "ovt/cxx/syntax/h264/sps.hpp"
#include "ovt/cxx/syntax/h265/hrd_parameters.hpp"
#include "ovt/cxx/syntax/h265/nal_header.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt/cxx/syntax/h265/sps.hpp"
#include "ovt/cxx/syntax/h265/vps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"

namespace ovt::index {

namespace {

__extension__ using u128 = unsigned __int128;  // the 128-bit intermediate of muldiv64

constexpr uint64_t kTicksPerSecond = 90000;
constexpr size_t kHeaderProbeBytes = 64;  // enough raw bytes for the NAL header and the first ue(v) elements

constexpr std::string_view kSpecRefTiming = "H.264 C.1 / H.265 C.1";
constexpr std::string_view kSpecRefConformance = "H.264 C.3 / H.265 C.3";

}  // namespace

// ---- arithmetic -----------------------------------------------------------------------------------------------

uint64_t muldiv64(uint64_t a, uint64_t b, uint64_t c) noexcept {
  const u128 product = static_cast<u128>(a) * b;
  const u128 q = (product + c / 2) / c;
  return q > std::numeric_limits<uint64_t>::max() ? std::numeric_limits<uint64_t>::max() : static_cast<uint64_t>(q);
}

uint64_t muldiv64_ceil(uint64_t a, uint64_t b, uint64_t c) noexcept {
  const u128 product = static_cast<u128>(a) * b;
  const u128 q = (product + (c - 1)) / c;
  return q > std::numeric_limits<uint64_t>::max() ? std::numeric_limits<uint64_t>::max() : static_cast<uint64_t>(q);
}

// ---- HrdModel ---------------------------------------------------------------------------------------------------

void HrdModel::diag(fb::Severity severity, std::string code, std::string message, std::string spec_ref) {
  result_.diagnostics.push_back(HrdDiagnostic{severity, std::move(code), std::move(message), std::move(spec_ref)});
}

uint64_t HrdModel::init_delay(const HrdAuInput& au) const {
  // Item 8: the override replaces initial_cpb_removal_delay of every buffering period; the offset is kept.
  return override_ >= 0 ? static_cast<uint64_t>(override_) : au.initial_cpb_removal_delay;
}

// tc × units in 90 kHz ticks: units × num_units_in_tick × 90000 / time_scale (one rounding).
uint64_t HrdModel::tc_ticks(const HrdParams& p, uint64_t units) {
  return muldiv64(units, uint64_t{p.num_units_in_tick} * kTicksPerSecond, p.time_scale);
}

// a + b, saturating at UINT64_MAX: muldiv64 saturates too, so a hostile stream (a 2^32 delay with tc = 2^32 / 1 s)
// pins the times at the ceiling instead of wrapping them around and running the arrivals backwards.
uint64_t sat_add(uint64_t a, uint64_t b) {
  return a > std::numeric_limits<uint64_t>::max() - b ? std::numeric_limits<uint64_t>::max() : a + b;
}

namespace {

// cpb_removal_delay wraps modulo 2^bits (§7.4.8 pitfalls); `prev` is the unwrapped value of the previous access unit
// counted from the same base. A value below the previous one modulo 2^bits is one wrap later.
uint64_t unwrap_delay(uint32_t raw, uint64_t prev, uint32_t bits) {
  if (bits >= 64) {
    return raw;
  }
  const uint64_t mod = uint64_t{1} << bits;
  const uint64_t base = prev - (prev % mod);
  const uint64_t v = sat_add(base, raw);
  return v < prev ? sat_add(v, mod) : v;
}

}  // namespace

void HrdModel::add(const HrdAuInput& au) {  // NOLINT(readability-function-cognitive-complexity)
  const HrdParams& p = au.params;
  if (p.sub_pic_hrd && !sub_pic_reported_) {
    sub_pic_reported_ = true;
    diag(fb::Severity::Info, "DEC-HRD-0003", "sub-picture HRD (decoding-unit level) not modelled", "H.265 E.2.2");
  }
  if (p.bit_rate == 0 || p.time_scale == 0) {
    return;  // no schedule: nothing to model for this access unit
  }
  const bool first = !started_;
  if (!au.buffering_period && (first || !au.pic_timing)) {
    // Before the first buffering period, or inside one without the CPB removal delay: the access unit is left out.
    if (!gap_reported_ && (au.pic_timing || !first)) {
      gap_reported_ = true;
      if (first) {
        diag(fb::Severity::Error, "DEC-HRD-0002", "pic_timing SEI without preceding buffering_period SEI",
             std::string(kSpecRefTiming));
      } else {
        // §7.4.8 (rc54): a run of access units without a pic_timing SEI inside a buffering period is left out of
        // the trace with one DEC-HRD-0002; the following access units continue from the period's n_b.
        diag(fb::Severity::Error, "DEC-HRD-0002",
             fmt::format("access unit {} carries no pic_timing SEI; left out of the trace", au.decode_index),
             std::string(kSpecRefTiming));
      }
    }
    return;
  }
  if (au.buffering_period && !first && !au.pic_timing) {
    // The first access unit of a subsequent buffering period needs cpb_removal_delay (item 4).
    if (!gap_reported_) {
      gap_reported_ = true;
      diag(fb::Severity::Error, "DEC-HRD-0002",
           fmt::format("access unit {} carries no pic_timing SEI; left out of the trace", au.decode_index),
           std::string(kSpecRefTiming));
    }
    return;
  }
  gap_reported_ = false;
  if (!result_.has_params) {
    result_.params = p;
    result_.has_params = true;
  }

  // ---- item 4: nominal removal time t_r,n(n) --------------------------------------------------------------
  const uint64_t delay_raw = unwrap_delay(au.cpb_removal_delay, prev_delay_, p.cpb_removal_delay_bits);
  const uint64_t delay_val = delay_raw + (au.cpb_removal_delay_is_minus1 ? 1 : 0);  // AuCpbRemovalDelayVal
  uint64_t t_rn = 0;
  if (first) {
    // The access unit that initialises the HRD.
    t_rn = init_delay(au);
  } else if (au.buffering_period) {
    // First access unit of a subsequent buffering period: the recursion is on the first access unit of the
    // previous period (t_rn_nb_ still holds t_r,n(n_b,prev) here). H.265 §C.2.3 concatenation_flag case: the base
    // is prevNonDiscardablePic and the delay is at least au_cpb_removal_delay_delta_minus1 + 1 and at least the
    // ticks needed so that the CPB has drained. CpbDelayOffset is 0: the whole stream is modelled, no RASL
    // picture is discarded.
    uint64_t base = t_rn_nb_;
    uint64_t tmp = delay_val;
    if (au.concatenation_flag) {
      base = have_non_discardable_ ? t_rn_non_discardable_ : t_rn_nb_;
      const uint64_t lower = uint64_t{au.au_cpb_removal_delay_delta_minus1} + 1;
      const uint64_t drained = sat_add(init_delay(au), prev_t_af_);
      uint64_t needed = 0;
      if (drained > prev_t_rn_) {
        needed = muldiv64_ceil(drained - prev_t_rn_, p.time_scale, kTicksPerSecond * p.num_units_in_tick);
      }
      tmp = std::max(lower, needed);
    }
    t_rn = sat_add(base, tc_ticks(p, tmp));
  } else {
    t_rn = sat_add(t_rn_nb_, tc_ticks(p, delay_val));
  }
  if (au.buffering_period) {
    t_rn_nb_prev_ = t_rn_nb_;
    t_rn_nb_ = t_rn;
    period_init_delay_ = init_delay(au);
    period_init_offset_ = au.initial_cpb_removal_delay_offset;
    prev_delay_ = 0;  // the following access units count from n_b
  } else {
    prev_delay_ = delay_raw;
  }

  // ---- items 1–3: arrival ---------------------------------------------------------------------------------
  uint64_t t_ai = 0;
  if (!first) {
    if (p.cbr) {
      t_ai = prev_t_af_;
    } else {
      // t_ai,earliest: the offset is left out for the first access unit of a subsequent buffering period.
      const uint64_t window =
          au.buffering_period ? period_init_delay_ : sat_add(period_init_delay_, period_init_offset_);
      const uint64_t earliest = t_rn > window ? t_rn - window : 0;
      t_ai = std::max(prev_t_af_, earliest);
    }
  }
  const uint64_t t_af = sat_add(t_ai, muldiv64(au.bits, kTicksPerSecond, p.bit_rate));

  // ---- item 5: removal time; item 6: fullness, overflow, underflow -----------------------------------------
  uint64_t t_r = t_rn;
  bool underflow = false;
  if (t_rn < t_af) {
    if (p.low_delay) {
      const uint64_t k = muldiv64_ceil(t_af - t_rn, p.time_scale, kTicksPerSecond * p.num_units_in_tick);
      t_r = sat_add(t_rn, tc_ticks(p, k));
    } else {
      underflow = true;
      ++result_.underflow_count;
      diag(fb::Severity::Error, "DEC-HRD-0011",
           fmt::format("CPB underflow at access unit {}: removal precedes final arrival by {} ticks", au.decode_index,
                       t_af - t_rn),
           std::string(kSpecRefConformance));
    }
  }
  pending_.push_back(Point{t_r, au.bits});
  std::erase_if(pending_, [t_af](const Point& m) { return m.removal <= t_af; });
  uint64_t fullness = 0;
  for (const Point& m : pending_) {
    fullness = sat_add(fullness, m.bits);
  }
  const bool overflow = fullness > p.cpb_size;
  if (overflow) {
    ++result_.overflow_count;
    diag(fb::Severity::Error, "DEC-HRD-0010",
         fmt::format("CPB overflow at access unit {} by {} bits", au.decode_index, fullness - p.cpb_size),
         std::string(kSpecRefConformance));
  }

  result_.points.push_back(HrdPointOut{au.decode_index, t_ai, t_af, t_r, fullness, overflow, underflow});
  if (au.non_discardable) {
    have_non_discardable_ = true;
    t_rn_non_discardable_ = t_rn;
  }
  prev_t_af_ = t_af;
  prev_t_rn_ = t_rn;
  started_ = true;
}

HrdResult HrdModel::finish() {
  return std::move(result_);
}

// ---- input extraction -----------------------------------------------------------------------------------------

namespace {

namespace h264 = ovt::syntax::h264;
namespace h265 = ovt::syntax::h265;

// The raw bytes of a unit (at most `max_len` of them); the holder keeps them alive.
std::span<const uint8_t> unit_bytes(const io::RandomAccessFile& file, const fb::Unit& unit, size_t max_len,
                                    io::RandomAccessFile::Holder& holder) {
  const fb::ByteSpan* span = unit.file_span();
  if (span == nullptr) {
    return {};
  }
  const uint64_t len = std::min<uint64_t>(span->length(), max_len);
  holder = file.view(span->offset(), static_cast<size_t>(len));
  return holder.bytes;
}

// b(n) in bits for the selected conformance type (§7.4.8 "Variables"): type II counts every NAL unit of the access
// unit and, for byte-stream input, its start code; type I counts the VCL and filler data NAL units only.
uint64_t access_unit_bits(const fb::StreamIndex& index, const fb::FrameInfo& frame, bool type_ii, bool byte_stream,
                          bool (*counts_type_i)(uint8_t)) {
  uint64_t bytes = 0;
  if (frame.units() == nullptr) {
    return 0;
  }
  for (const uint32_t u : *frame.units()) {
    if (u >= index.units()->size()) {
      continue;
    }
    const fb::Unit* unit = index.units()->Get(u);
    const uint64_t payload = unit->file_span() != nullptr ? unit->file_span()->length() : 0;
    if (type_ii) {
      bytes += payload;
      if (byte_stream && unit->prefix_span() != nullptr) {
        bytes += unit->prefix_span()->length();
      }
    } else if (counts_type_i(unit->type())) {
      bytes += payload;
    }
  }
  return bytes * 8;
}

bool h264_type_i(uint8_t type) {
  return (type >= 1 && type <= 5) || type == 12 || type == 20 || type == 21;
}
bool h265_type_i(uint8_t type) {
  return type < 32 || type == h265::kFdNut;
}

struct Collected {
  std::vector<HrdAuInput> aus;
  bool any_hrd = false;    // some SPS carries hrd_parameters() of the requested kind
  bool any_sched = false;  // and its cpb_cnt_minus1 covers sched_sel_idx
  uint32_t max_cpb_cnt_minus1 = 0;
};

// ---- H.264 -------------------------------------------------------------------------------------------------------

class H264Collector {
 public:
  H264Collector(const fb::StreamIndex& index, const io::RandomAccessFile& file, const HrdOptions& opts,
                bool byte_stream)
      : index_(index), file_(file), opts_(opts), byte_stream_(byte_stream) {}

  Collected run() {
    Collected out;
    if (index_.frames() == nullptr) {
      return out;
    }
    for (const fb::FrameInfo* frame : *index_.frames()) {
      collect_frame(*frame, out);
    }
    return out;
  }

 private:
  void collect_frame(const fb::FrameInfo& frame, Collected& out) {
    // SPEC-ASSUMPTION(#864): the trace is the base-layer HRD of Annex C; an enhancement-layer frame (layer_id > 0,
    // WI-4.111 / H.265 nuh_layer_id) is left out without a diagnostic, and NAL 14 / 20 / 21 units inside a base-layer
    // access unit count towards b(n). The operating-point HRDs of Annex G / H and SHVC are not modelled.
    if (frame.units() == nullptr || frame.id() == nullptr || frame.layer_id() != 0) {
      return;
    }
    std::vector<uint32_t> sei_units;
    const h264::Sps* active = nullptr;
    bool have_vcl = false;
    for (const uint32_t u : *frame.units()) {
      if (u >= index_.units()->size()) {
        continue;
      }
      const fb::Unit& unit = *index_.units()->Get(u);
      switch (unit.type()) {
        case 7:
          put_sps(unit, out);
          break;
        case 8:
          put_pps(unit);
          break;
        case 6:
          if (!have_vcl) {
            sei_units.push_back(u);
          }
          break;
        case 1:
        case 2:
        case 5:
          if (!have_vcl) {
            have_vcl = true;
            active = activate(unit);
          }
          break;
        default:
          break;
      }
    }
    if (!have_vcl || active == nullptr) {
      return;
    }
    HrdAuInput au;
    au.decode_index = static_cast<uint32_t>(std::max(0, frame.id()->decode_index()));
    au.bits = access_unit_bits(index_, frame, opts_.nal_hrd, byte_stream_, h264_type_i);
    if (!params_of(*active, au.params, out)) {
      return;
    }
    read_seis(sei_units, *active, au);
    out.aus.push_back(au);
  }

  void put_sps(const fb::Unit& unit, Collected& out) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, std::numeric_limits<size_t>::max(), holder);
    if (raw.empty()) {
      return;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      (void)h264::parse_nal_header(br, sb);
      auto sps = std::make_unique<h264::Sps>(h264::parse_sps(br, sb));
      if (sps->vui_parameters_present_flag) {
        const h264::VuiParameters& vui = sps->vui;
        const bool present = opts_.nal_hrd ? vui.nal_hrd_parameters_present_flag : vui.vcl_hrd_parameters_present_flag;
        if (present) {
          const h264::HrdParameters& hrd = opts_.nal_hrd ? vui.nal_hrd : vui.vcl_hrd;
          out.any_hrd = true;
          out.max_cpb_cnt_minus1 = std::max(out.max_cpb_cnt_minus1, hrd.cpb_cnt_minus1);
        }
      }
      const uint32_t id = sps->seq_parameter_set_id;
      if (id < sps_.size()) {
        sps_.at(id) = std::move(sps);
        sps_ptr_.at(id) = sps_.at(id).get();
      }
    } catch (const ParseError&) {
      // an SPS that does not parse activates nothing (the index already carries its diagnostic)
    }
  }

  void put_pps(const fb::Unit& unit) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, kHeaderProbeBytes, holder);
    if (raw.size() < 2) {
      return;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      br.skip_bits(8);  // nal_unit_header
      const uint32_t pps_id = br.ue();
      const uint32_t sps_id = br.ue();
      if (pps_id < pps_to_sps_.size() && sps_id < sps_.size()) {
        pps_to_sps_.at(pps_id) = static_cast<int>(sps_id);
      }
    } catch (const ParseError&) {
    }
  }

  // The SPS the first slice of the access unit activates: slice_header() starts with first_mb_in_slice,
  // slice_type and pic_parameter_set_id (H.264 §7.3.3).
  const h264::Sps* activate(const fb::Unit& unit) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, kHeaderProbeBytes, holder);
    if (raw.size() < 2) {
      return nullptr;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      br.skip_bits(8);
      (void)br.ue();  // first_mb_in_slice
      (void)br.ue();  // slice_type
      const uint32_t pps_id = br.ue();
      if (pps_id >= pps_to_sps_.size() || pps_to_sps_.at(pps_id) < 0) {
        return nullptr;
      }
      return sps_.at(static_cast<size_t>(pps_to_sps_.at(pps_id))).get();
    } catch (const ParseError&) {
      return nullptr;
    }
  }

  bool params_of(const h264::Sps& sps, HrdParams& p, Collected& out) const {
    if (!sps.vui_parameters_present_flag) {
      return false;
    }
    const h264::VuiParameters& vui = sps.vui;
    const bool present = opts_.nal_hrd ? vui.nal_hrd_parameters_present_flag : vui.vcl_hrd_parameters_present_flag;
    if (!present) {
      return false;
    }
    const h264::HrdParameters& hrd = opts_.nal_hrd ? vui.nal_hrd : vui.vcl_hrd;
    const auto idx = static_cast<size_t>(opts_.sched_sel_idx);
    if (idx > hrd.cpb_cnt_minus1 || idx >= hrd.BitRate.size() || idx >= hrd.CpbSize.size() ||
        idx >= hrd.cbr_flag.size()) {
      return false;
    }
    out.any_sched = true;
    p.bit_rate = hrd.BitRate[idx];
    p.cpb_size = hrd.CpbSize[idx];
    p.cbr = hrd.cbr_flag[idx];
    p.low_delay = vui.low_delay_hrd_flag;
    if (vui.timing_info_present_flag && vui.num_units_in_tick != 0 && vui.time_scale != 0) {
      p.num_units_in_tick = vui.num_units_in_tick;
      p.time_scale = vui.time_scale;
    }
    p.cpb_removal_delay_bits = hrd.cpb_removal_delay_length_minus1 + 1;
    p.sub_pic_hrd = false;
    return true;
  }

  void read_seis(const std::vector<uint32_t>& sei_units, const h264::Sps& active, HrdAuInput& au) {
    for (const uint32_t u : sei_units) {
      const fb::Unit& unit = *index_.units()->Get(u);
      io::RandomAccessFile::Holder holder;
      const std::span<const uint8_t> raw = unit_bytes(file_, unit, std::numeric_limits<size_t>::max(), holder);
      if (raw.size() < 2) {
        continue;
      }
      const Rbsp rbsp = rbsp_from_nal(raw);
      h264::SeiRbsp sei;
      try {
        BitReader br(rbsp.rbsp);
        syntax::SyntaxBuilder sb(br);
        sb.set_recording(false);
        (void)h264::parse_nal_header(br, sb);
        h264::SeiContext ctx;
        ctx.sps_by_id = sps_ptr_;
        ctx.active_sps = &active;
        sei = h264::parse_sei_rbsp(br, sb, ctx);
      } catch (const ParseError&) {
        continue;
      }
      for (const h264::SeiMessage& m : sei.messages) {
        if (m.parsed) {
          apply_sei(m, au);
        }
      }
    }
  }

  // The first buffering_period and the first pic_timing with CPB delays of the access unit win.
  void apply_sei(const h264::SeiMessage& m, HrdAuInput& au) const {
    const auto idx = static_cast<size_t>(opts_.sched_sel_idx);
    if (const auto* bp = std::get_if<h264::BufferingPeriod>(&m.payload); bp != nullptr && !au.buffering_period) {
      const std::vector<uint32_t>& delays =
          opts_.nal_hrd ? bp->nal_initial_cpb_removal_delay : bp->vcl_initial_cpb_removal_delay;
      const std::vector<uint32_t>& offsets =
          opts_.nal_hrd ? bp->nal_initial_cpb_removal_delay_offset : bp->vcl_initial_cpb_removal_delay_offset;
      if (idx < delays.size() && idx < offsets.size()) {
        au.buffering_period = true;
        au.initial_cpb_removal_delay = delays[idx];
        au.initial_cpb_removal_delay_offset = offsets[idx];
      }
    } else if (const auto* pt = std::get_if<h264::PicTiming>(&m.payload);
               pt != nullptr && !au.pic_timing && pt->cpb_dpb_delays_present) {
      au.pic_timing = true;
      au.cpb_removal_delay = pt->cpb_removal_delay;
    }
  }

  const fb::StreamIndex& index_;
  const io::RandomAccessFile& file_;
  const HrdOptions opts_;
  const bool byte_stream_;
  std::array<std::unique_ptr<h264::Sps>, 32> sps_{};
  std::array<const h264::Sps*, 32> sps_ptr_{};
  std::array<int, 256> pps_to_sps_ = [] {
    std::array<int, 256> a{};
    a.fill(-1);
    return a;
  }();
};

// ---- H.265 -------------------------------------------------------------------------------------------------------

class H265Collector {
 public:
  H265Collector(const fb::StreamIndex& index, const io::RandomAccessFile& file, const HrdOptions& opts,
                bool byte_stream)
      : index_(index), file_(file), opts_(opts), byte_stream_(byte_stream) {}

  Collected run() {
    Collected out;
    if (index_.frames() == nullptr) {
      return out;
    }
    for (const fb::FrameInfo* frame : *index_.frames()) {
      collect_frame(*frame, out);
    }
    return out;
  }

 private:
  // prevNonDiscardablePic candidates (H.265 §C.2.3): TemporalId 0 and neither RASL, RADL nor a sub-layer
  // non-reference picture (the even nal_unit_types below 16).
  static bool non_discardable(const fb::Unit& first_vcl) {
    const uint8_t t = first_vcl.type();
    if (first_vcl.temporal_id() != 0) {
      return false;
    }
    if (t >= h265::kRadlN && t <= h265::kRaslR) {
      return false;
    }
    return t >= 16 || (t % 2) != 0;
  }

  void collect_frame(const fb::FrameInfo& frame, Collected& out) {
    // SPEC-ASSUMPTION(#864): the trace is the base-layer HRD of Annex C; an enhancement-layer frame (layer_id > 0,
    // WI-4.111 / H.265 nuh_layer_id) is left out without a diagnostic, and NAL 14 / 20 / 21 units inside a base-layer
    // access unit count towards b(n). The operating-point HRDs of Annex G / H and SHVC are not modelled.
    if (frame.units() == nullptr || frame.id() == nullptr || frame.layer_id() != 0) {
      return;
    }
    std::vector<uint32_t> sei_units;
    const h265::Sps* active = nullptr;
    const fb::Unit* first_vcl = nullptr;
    for (const uint32_t u : *frame.units()) {
      if (u >= index_.units()->size()) {
        continue;
      }
      const fb::Unit& unit = *index_.units()->Get(u);
      const uint8_t t = unit.type();
      if (t < 32) {
        if (first_vcl == nullptr) {
          first_vcl = &unit;
          active = activate(unit);
        }
        continue;
      }
      switch (t) {
        case h265::kVpsNut:
          put_vps(unit);
          break;
        case h265::kSpsNut:
          put_sps(unit, out);
          break;
        case h265::kPpsNut:
          put_pps(unit);
          break;
        case h265::kPrefixSeiNut:
          if (first_vcl == nullptr) {
            sei_units.push_back(u);
          }
          break;
        default:
          break;
      }
    }
    if (first_vcl == nullptr || active == nullptr) {
      return;
    }
    HrdAuInput au;
    au.decode_index = static_cast<uint32_t>(std::max(0, frame.id()->decode_index()));
    au.bits = access_unit_bits(index_, frame, opts_.nal_hrd, byte_stream_, h265_type_i);
    au.cpb_removal_delay_is_minus1 = true;
    au.non_discardable = non_discardable(*first_vcl);
    if (!params_of(*active, au.params, out)) {
      return;
    }
    read_seis(sei_units, *active, au);
    out.aus.push_back(au);
  }

  template <class T, class Parse>
  std::unique_ptr<T> parse_unit(const fb::Unit& unit, Parse parse) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, std::numeric_limits<size_t>::max(), holder);
    if (raw.size() < 2) {
      return nullptr;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      const h265::NalHeader nal = h265::parse_nal_header(br, sb);
      if (nal.nuh_layer_id != 0) {
        return nullptr;  // #864: parameter sets of an enhancement layer share the id space; base layer only
      }
      return std::make_unique<T>(parse(br, sb, nal));
    } catch (const ParseError&) {
      return nullptr;
    }
  }

  void put_vps(const fb::Unit& unit) {
    auto vps = parse_unit<h265::Vps>(
        unit, [](BitReader& br, syntax::SyntaxBuilder& sb, const h265::NalHeader&) { return h265::parse_vps(br, sb); });
    if (vps != nullptr && vps->vps_video_parameter_set_id < vps_.size()) {
      const uint8_t id = vps->vps_video_parameter_set_id;
      vps_.at(id) = std::move(vps);
      vps_ptr_.at(id) = vps_.at(id).get();
    }
  }

  void put_sps(const fb::Unit& unit, Collected& out) {
    auto sps = parse_unit<h265::Sps>(unit, [](BitReader& br, syntax::SyntaxBuilder& sb, const h265::NalHeader& nal) {
      return h265::parse_sps(br, sb, nal.nuh_layer_id);
    });
    if (sps == nullptr || sps->sps_seq_parameter_set_id >= sps_.size()) {
      return;
    }
    if (const h265::HrdParameters* hrd = hrd_of(*sps); hrd != nullptr) {
      const bool present = opts_.nal_hrd ? hrd->nal_hrd_parameters_present_flag : hrd->vcl_hrd_parameters_present_flag;
      if (present) {
        out.any_hrd = true;
        const size_t tid = std::min<size_t>(sps->sps_max_sub_layers_minus1, hrd->sub_layer.size() - 1);
        out.max_cpb_cnt_minus1 = std::max(out.max_cpb_cnt_minus1, hrd->sub_layer.at(tid).cpb_cnt_minus1);
      }
    }
    const uint8_t id = sps->sps_seq_parameter_set_id;
    sps_.at(id) = std::move(sps);
    sps_ptr_.at(id) = sps_.at(id).get();
  }

  void put_pps(const fb::Unit& unit) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, kHeaderProbeBytes, holder);
    if (raw.size() < 3) {
      return;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      if (h265::parse_nal_header(br, sb).nuh_layer_id != 0) {
        return;  // #864
      }
      const uint32_t pps_id = br.ue();
      const uint32_t sps_id = br.ue();
      if (pps_id < pps_to_sps_.size() && sps_id < sps_.size()) {
        pps_to_sps_.at(pps_id) = static_cast<int>(sps_id);
      }
    } catch (const ParseError&) {
    }
  }

  // slice_segment_header() starts with first_slice_segment_in_pic_flag, no_output_of_prior_pics_flag for an IRAP
  // picture and slice_pic_parameter_set_id (H.265 §7.3.6.1).
  const h265::Sps* activate(const fb::Unit& unit) {
    io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(file_, unit, kHeaderProbeBytes, holder);
    if (raw.size() < 3) {
      return nullptr;
    }
    const Rbsp rbsp = rbsp_from_nal(raw);
    try {
      BitReader br(rbsp.rbsp);
      br.skip_bits(16);
      (void)br.u(1);  // first_slice_segment_in_pic_flag
      if (unit.type() >= h265::kBlaWLp && unit.type() <= 23) {
        (void)br.u(1);  // no_output_of_prior_pics_flag
      }
      const uint32_t pps_id = br.ue();
      if (pps_id >= pps_to_sps_.size() || pps_to_sps_.at(pps_id) < 0) {
        return nullptr;
      }
      return sps_.at(static_cast<size_t>(pps_to_sps_.at(pps_id))).get();
    } catch (const ParseError&) {
      return nullptr;
    }
  }

  [[nodiscard]] const h265::Vps* vps_of(const h265::Sps& sps) const {
    const uint8_t vps_id = sps.sps_video_parameter_set_id;
    return vps_id < vps_.size() ? vps_.at(vps_id).get() : nullptr;
  }

  // The hrd_parameters() the access unit is modelled with: the SPS VUI's (the one the SEI parsers read the field
  // lengths from), else the first entry of its VPS (E.2.2 / E.2.3).
  [[nodiscard]] const h265::HrdParameters* hrd_of(const h265::Sps& sps) const {
    if (sps.vui_parameters_present_flag && sps.vui && sps.vui->vui_hrd_parameters_present_flag &&
        sps.vui->hrd_parameters) {
      return &*sps.vui->hrd_parameters;
    }
    const h265::Vps* vps = vps_of(sps);
    return vps != nullptr && !vps->hrd.empty() ? &vps->hrd.front().hrd_parameters : nullptr;
  }

  bool params_of(const h265::Sps& sps, HrdParams& p, Collected& out) const {
    const h265::HrdParameters* hrd = hrd_of(sps);
    if (hrd == nullptr) {
      return false;
    }
    const bool present = opts_.nal_hrd ? hrd->nal_hrd_parameters_present_flag : hrd->vcl_hrd_parameters_present_flag;
    if (!present) {
      return false;
    }
    const size_t tid = std::min<size_t>(sps.sps_max_sub_layers_minus1, hrd->sub_layer.size() - 1);  // HighestTid
    const h265::SubLayerHrdInfo& sl = hrd->sub_layer.at(tid);
    const std::vector<h265::CpbParameters>& cpb = opts_.nal_hrd ? sl.nal.cpb : sl.vcl.cpb;
    const auto idx = static_cast<size_t>(opts_.sched_sel_idx);
    if (idx > sl.cpb_cnt_minus1 || idx >= cpb.size()) {
      return false;
    }
    out.any_sched = true;
    p.bit_rate = cpb[idx].BitRate;
    p.cpb_size = cpb[idx].CpbSize;
    p.cbr = cpb[idx].cbr_flag;
    p.low_delay = sl.low_delay_hrd_flag;
    const h265::Vps* vps = vps_of(sps);
    if (sps.vui && sps.vui->vui_timing_info_present_flag && sps.vui->vui_num_units_in_tick != 0 &&
        sps.vui->vui_time_scale != 0) {
      p.num_units_in_tick = sps.vui->vui_num_units_in_tick;
      p.time_scale = sps.vui->vui_time_scale;
    } else if (vps != nullptr && vps->vps_timing_info_present_flag && vps->vps_num_units_in_tick != 0 &&
               vps->vps_time_scale != 0) {
      p.num_units_in_tick = vps->vps_num_units_in_tick;
      p.time_scale = vps->vps_time_scale;
    }
    p.cpb_removal_delay_bits = hrd->au_cpb_removal_delay_length_minus1 + 1U;
    p.sub_pic_hrd = hrd->sub_pic_hrd_params_present_flag;
    return true;
  }

  void read_seis(const std::vector<uint32_t>& sei_units, const h265::Sps& active, HrdAuInput& au) {
    for (const uint32_t u : sei_units) {
      const fb::Unit& unit = *index_.units()->Get(u);
      io::RandomAccessFile::Holder holder;
      const std::span<const uint8_t> raw = unit_bytes(file_, unit, std::numeric_limits<size_t>::max(), holder);
      if (raw.size() < 3) {
        continue;
      }
      const Rbsp rbsp = rbsp_from_nal(raw);
      h265::SeiRbsp sei;
      try {
        BitReader br(rbsp.rbsp);
        syntax::SyntaxBuilder sb(br);
        sb.set_recording(false);
        const h265::NalHeader nal = h265::parse_nal_header(br, sb);
        h265::SeiContext ctx;
        ctx.vps_by_id = vps_ptr_;
        ctx.sps_by_id = sps_ptr_;
        ctx.active_sps = &active;
        sei = h265::parse_sei_rbsp(br, sb, nal, ctx);
      } catch (const ParseError&) {
        continue;
      }
      for (const h265::SeiMessage& m : sei.messages) {
        if (m.parsed) {
          apply_sei(m, au);
        }
      }
    }
  }

  // The first buffering_period and the first pic_timing with CPB delays of the access unit win (D.3.2, D.3.3).
  void apply_sei(const h265::SeiMessage& m, HrdAuInput& au) const {
    const auto idx = static_cast<size_t>(opts_.sched_sel_idx);
    if (const auto* bp = std::get_if<h265::BufferingPeriod>(&m.payload); bp != nullptr && !au.buffering_period) {
      const std::vector<h265::InitialCpbRemoval>& entries = opts_.nal_hrd ? bp->nal : bp->vcl;
      if (idx < entries.size()) {
        au.buffering_period = true;
        au.initial_cpb_removal_delay = entries[idx].initial_cpb_removal_delay;
        au.initial_cpb_removal_delay_offset = entries[idx].initial_cpb_removal_offset;
        au.concatenation_flag = bp->concatenation_flag;
        au.au_cpb_removal_delay_delta_minus1 = bp->au_cpb_removal_delay_delta_minus1;
      }
    } else if (const auto* pt = std::get_if<h265::PicTiming>(&m.payload);
               pt != nullptr && !au.pic_timing && pt->cpb_dpb_delays_present) {
      au.pic_timing = true;
      au.cpb_removal_delay = pt->au_cpb_removal_delay_minus1;
    }
  }

  const fb::StreamIndex& index_;
  const io::RandomAccessFile& file_;
  const HrdOptions opts_;
  const bool byte_stream_;
  std::array<std::unique_ptr<h265::Vps>, 16> vps_{};
  std::array<const h265::Vps*, 16> vps_ptr_{};
  std::array<std::unique_ptr<h265::Sps>, 16> sps_{};
  std::array<const h265::Sps*, 16> sps_ptr_{};
  std::array<int, 64> pps_to_sps_ = [] {
    std::array<int, 64> a{};
    a.fill(-1);
    return a;
  }();
};

std::vector<uint8_t> serialise(const HrdResult& r, const HrdOptions& opts) {
  flatbuffers::FlatBufferBuilder fbb(4096);
  std::vector<flatbuffers::Offset<fb::HrdPoint>> points;
  points.reserve(r.points.size());
  for (const HrdPointOut& p : r.points) {
    points.push_back(fb::CreateHrdPoint(fbb, p.decode_index, p.init_arrival_time_90k, p.final_arrival_time_90k,
                                        p.removal_time_90k, p.cpb_fullness_bits, p.overflow, p.underflow));
  }
  std::vector<flatbuffers::Offset<fb::Diagnostic>> diags;
  diags.reserve(r.diagnostics.size());
  for (const HrdDiagnostic& d : r.diagnostics) {
    diags.push_back(
        fb::CreateDiagnosticDirect(fbb, d.severity, d.code.c_str(), d.message.c_str(), nullptr, d.spec_ref.c_str()));
  }
  const auto root = fb::CreateHrdTraceDirect(
      fbb, &points, r.params.bit_rate, r.params.cpb_size, static_cast<uint8_t>(opts.sched_sel_idx), opts.nal_hrd,
      r.params.cbr, r.params.low_delay, opts.nal_hrd ? 2 : 1, r.underflow_count, r.overflow_count, &diags);
  fbb.Finish(root);
  const auto span = fbb.GetBufferSpan();
  return {span.begin(), span.end()};
}

}  // namespace

std::vector<uint8_t> build_hrd_trace(const fb::StreamIndex& index, const io::RandomAccessFile& file,
                                     const HrdOptions& opts, bool byte_stream, const HrdSizeMutator& mutate) {
  if (index.codec() == fb::Codec::AV1) {
    throw HrdUnsupported("DEC-HRD-0001",
                         "AV1 decoder model (AV1 Annex E) not implemented; decoder_model_info is parsed and "
                         "displayed only");
  }
  if (opts.sched_sel_idx < 0 || opts.sched_sel_idx > 31) {
    throw HrdUnsupported("SYN-HRD-0001", fmt::format("sched_sel_idx {} is outside 0..31", opts.sched_sel_idx));
  }
  Collected c;
  if (index.units() != nullptr) {
    switch (index.codec()) {
      case fb::Codec::H264:
        c = H264Collector(index, file, opts, byte_stream).run();
        break;
      case fb::Codec::H265:
        c = H265Collector(index, file, opts, byte_stream).run();
        break;
      default:
        break;
    }
  }
  if (!c.any_hrd) {
    throw HrdUnsupported("SYN-HRD-0001", "stream carries no hrd_parameters");
  }
  if (!c.any_sched) {
    throw HrdUnsupported("SYN-HRD-0001", fmt::format("sched_sel_idx {} exceeds cpb_cnt_minus1 ({})", opts.sched_sel_idx,
                                                     c.max_cpb_cnt_minus1));
  }
  if (mutate) {
    std::vector<uint64_t> bits;
    bits.reserve(c.aus.size());
    for (const HrdAuInput& au : c.aus) {
      bits.push_back(au.bits);
    }
    mutate(bits);
    for (size_t i = 0; i < c.aus.size() && i < bits.size(); ++i) {
      c.aus[i].bits = bits[i];
    }
  }
  HrdModel model(opts.initial_removal_delay_override);
  for (const HrdAuInput& au : c.aus) {
    model.add(au);
  }
  HrdResult r = model.finish();
  if (!r.has_params && !c.aus.empty()) {
    // No access unit was modelled (no buffering_period SEI, say): the trace is empty but still names the schedule.
    r.params = c.aus.front().params;
    r.has_params = true;
  }
  return serialise(r, opts);
}

}  // namespace ovt::index
