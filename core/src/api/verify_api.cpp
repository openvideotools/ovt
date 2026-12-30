// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The verify handle of ovt/analysis.h (chapter 12 §12.3.10 "Verify handle rules", chapter 7 §7.6.4; WI-2.521d, #1289):
// ovt_Verify drives the WI-4.106 comparator (core/src/analysis/verify_mode.hpp) over two ovt_Analysis handles bound to
// the same stream. Each ovt_verify_frame() analyses the frame on both handles (ovt_analysis_frame()'s path, with the
// Reconstruction stage), resolves the plane blob ids through ovt_analysis_plane(), compares, and appends the result to
// the run's ReportBuilder. The handle keeps per-frame results only as that growing VerifyReport plus a bounded LRU of
// mismatch heat maps ("verify/<decode_index>", the depth of the analysis plane LRU: 4 frames, 2 on Android); the
// FrameAnalysis buffers stay in the two analysis handles' own caches.
//
// Check (4), the stream's decoded_picture_hash SEI (H.265 D.3.19), reads the SEI units of the frame from the stream's
// StreamIndex (FrameInfo.units, prefix and suffix SEI NAL units) with the parameter sets of the index, as the HRD model
// of core/src/index/hrd_model.cpp does; a frame without such an SEI, or a stream of another codec, leaves the hash
// check Skipped (§12.3.10: "skipped without SEI").

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "analysis/verify_mode.hpp"
#include "api/analysis_internal.hpp"
#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "io/ovt_file.hpp"
#include "ovt/analysis.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt/cxx/rbsp.hpp"
#include "ovt/cxx/syntax/h265/nal_header.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt/cxx/syntax/h265/sps.hpp"
#include "ovt/cxx/syntax/h265/vps.hpp"
#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

namespace verify = ovt::analysis::verify;
namespace h265 = ovt::syntax::h265;

constexpr const char* kModule = "analysis";
constexpr std::string_view kSpecRef = "chapter 12 §12.3.10";
constexpr uint32_t kDefaultMaxPositions = 100;  // §7.6.4: up to 100 positions
constexpr uint32_t kReconstructionMask = 1U << static_cast<unsigned>(ovt::fb::PlaneStage::Reconstruction);
constexpr size_t kHeaderProbeBytes = 64;  // enough of a slice header for slice_pic_parameter_set_id

// A resident mismatch heat map.
struct MapEntry {
  int decode_index = -1;
  uint32_t cells_w = 0;
  uint32_t cells_h = 0;
  std::vector<uint8_t> bytes;
};

// The decoded_picture_hash SEI lookup over the stream's index (H.265 only). Parameter sets are parsed on first use.
class HashSeiSource {
 public:
  HashSeiSource(const ovt::fb::StreamIndex& index, const ovt::io::RandomAccessFile& file)
      : index_(index), file_(file) {}

  // The decoded_picture_hash() of the frame's SEI units, or nullopt when there is none (or the frame cannot be read).
  std::optional<h265::DecodedPictureHash> find(int decode_index) {
    if (index_.frames() == nullptr || decode_index < 0 ||
        static_cast<uint32_t>(decode_index) >= index_.frames()->size() || index_.units() == nullptr) {
      return std::nullopt;
    }
    const ovt::fb::FrameInfo* frame = index_.frames()->Get(static_cast<flatbuffers::uoffset_t>(decode_index));
    if (frame == nullptr || frame->units() == nullptr) {
      return std::nullopt;
    }
    prepare();
    const h265::Sps* active = nullptr;
    std::vector<const ovt::fb::Unit*> sei_units;
    for (const uint32_t u : *frame->units()) {
      if (u >= index_.units()->size()) {
        continue;
      }
      const ovt::fb::Unit& unit = *index_.units()->Get(u);
      if (unit.type() < h265::kVpsNut) {
        if (active == nullptr && unit.layer_id() == 0) {
          active = activate(unit);
        }
      } else if (unit.type() == h265::kPrefixSeiNut || unit.type() == h265::kSuffixSeiNut) {
        sei_units.push_back(&unit);
      }
    }
    if (active == nullptr) {
      active = single_sps();
    }
    if (active == nullptr) {
      return std::nullopt;  // the SEI parser needs the SPS (chroma_format_idc decides the component count)
    }
    for (const ovt::fb::Unit* unit : sei_units) {
      if (auto hash = read_hash(*unit, *active)) {
        return hash;
      }
    }
    return std::nullopt;
  }

 private:
  // The raw bytes of a unit (at most `max_len` of them); the holder keeps them alive.
  std::span<const uint8_t> unit_bytes(const ovt::fb::Unit& unit, size_t max_len,
                                      ovt::io::RandomAccessFile::Holder& holder) const {
    const ovt::fb::ByteSpan* span = unit.file_span();
    if (span == nullptr) {
      return {};
    }
    const uint64_t len = std::min<uint64_t>(span->length(), max_len);
    holder = file_.view(span->offset(), static_cast<size_t>(len));
    return holder.bytes;
  }

  template <class T, class Parse>
  [[nodiscard]] std::unique_ptr<T> parse_unit(const ovt::fb::Unit& unit, Parse parse) const {
    ovt::io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(unit, std::numeric_limits<size_t>::max(), holder);
    if (raw.size() < 2) {
      return nullptr;
    }
    const ovt::Rbsp rbsp = ovt::rbsp_from_nal(raw);
    try {
      ovt::BitReader br(rbsp.rbsp);
      ovt::syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      const h265::NalHeader nal = h265::parse_nal_header(br, sb);
      if (nal.nuh_layer_id != 0) {
        return nullptr;  // base layer only: enhancement-layer parameter sets share the id space
      }
      return std::make_unique<T>(parse(br, sb, nal));
    } catch (const ovt::ParseError&) {
      return nullptr;
    }
  }

  void prepare() {
    if (prepared_ || index_.parameter_sets() == nullptr) {
      prepared_ = true;
      return;
    }
    prepared_ = true;
    for (const ovt::fb::Unit* unit : *index_.parameter_sets()) {
      if (unit == nullptr) {
        continue;
      }
      switch (unit->type()) {
        case h265::kVpsNut: {
          auto vps = parse_unit<h265::Vps>(*unit, [](ovt::BitReader& br, ovt::syntax::SyntaxBuilder& sb,
                                                     const h265::NalHeader&) { return h265::parse_vps(br, sb); });
          if (vps != nullptr && vps->vps_video_parameter_set_id < vps_.size()) {
            const uint8_t id = vps->vps_video_parameter_set_id;
            vps_.at(id) = std::move(vps);
            vps_ptr_.at(id) = vps_.at(id).get();
          }
          break;
        }
        case h265::kSpsNut: {
          auto sps = parse_unit<h265::Sps>(
              *unit, [](ovt::BitReader& br, ovt::syntax::SyntaxBuilder& sb, const h265::NalHeader& nal) {
                return h265::parse_sps(br, sb, nal.nuh_layer_id);
              });
          if (sps != nullptr && sps->sps_seq_parameter_set_id < sps_.size()) {
            const uint8_t id = sps->sps_seq_parameter_set_id;
            sps_.at(id) = std::move(sps);
            sps_ptr_.at(id) = sps_.at(id).get();
          }
          break;
        }
        case h265::kPpsNut:
          put_pps(*unit);
          break;
        default:
          break;
      }
    }
  }

  void put_pps(const ovt::fb::Unit& unit) {
    ovt::io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(unit, kHeaderProbeBytes, holder);
    if (raw.size() < 3) {
      return;
    }
    const ovt::Rbsp rbsp = ovt::rbsp_from_nal(raw);
    try {
      ovt::BitReader br(rbsp.rbsp);
      ovt::syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      if (h265::parse_nal_header(br, sb).nuh_layer_id != 0) {
        return;
      }
      const uint32_t pps_id = br.ue();
      const uint32_t sps_id = br.ue();
      if (pps_id < pps_to_sps_.size() && sps_id < sps_.size()) {
        pps_to_sps_.at(pps_id) = static_cast<int>(sps_id);
      }
    } catch (const ovt::ParseError&) {
    }
  }

  // slice_segment_header(): first_slice_segment_in_pic_flag, no_output_of_prior_pics_flag for an IRAP picture, then
  // slice_pic_parameter_set_id (H.265 §7.3.6.1).
  [[nodiscard]] const h265::Sps* activate(const ovt::fb::Unit& unit) const {
    ovt::io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(unit, kHeaderProbeBytes, holder);
    if (raw.size() < 3) {
      return nullptr;
    }
    const ovt::Rbsp rbsp = ovt::rbsp_from_nal(raw);
    try {
      ovt::BitReader br(rbsp.rbsp);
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
    } catch (const ovt::ParseError&) {
      return nullptr;
    }
  }

  // The SPS of a stream that has exactly one (the slice header could not be read).
  [[nodiscard]] const h265::Sps* single_sps() const noexcept {
    const h265::Sps* found = nullptr;
    for (const h265::Sps* sps : sps_ptr_) {
      if (sps != nullptr) {
        if (found != nullptr) {
          return nullptr;
        }
        found = sps;
      }
    }
    return found;
  }

  [[nodiscard]] std::optional<h265::DecodedPictureHash> read_hash(const ovt::fb::Unit& unit,
                                                                  const h265::Sps& active) const {
    ovt::io::RandomAccessFile::Holder holder;
    const std::span<const uint8_t> raw = unit_bytes(unit, std::numeric_limits<size_t>::max(), holder);
    if (raw.size() < 3) {
      return std::nullopt;
    }
    const ovt::Rbsp rbsp = ovt::rbsp_from_nal(raw);
    h265::SeiRbsp sei;
    try {
      ovt::BitReader br(rbsp.rbsp);
      ovt::syntax::SyntaxBuilder sb(br);
      sb.set_recording(false);
      const h265::NalHeader nal = h265::parse_nal_header(br, sb);
      h265::SeiContext ctx;
      ctx.vps_by_id = vps_ptr_;
      ctx.sps_by_id = sps_ptr_;
      ctx.active_sps = &active;
      sei = h265::parse_sei_rbsp(br, sb, nal, ctx);
    } catch (const ovt::ParseError&) {
      return std::nullopt;
    }
    for (const h265::SeiMessage& m : sei.messages) {
      if (const auto* hash = std::get_if<h265::DecodedPictureHash>(&m.payload); hash != nullptr && m.parsed) {
        return *hash;
      }
    }
    return std::nullopt;
  }

  const ovt::fb::StreamIndex& index_;
  const ovt::io::RandomAccessFile& file_;
  bool prepared_ = false;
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

}  // namespace

struct ovt_Verify {
  ovt_Analysis* primary = nullptr;  // not owned; outlive the handle
  ovt_Analysis* oracle = nullptr;
  verify::Options options;
  uint32_t checks = OVT_VERIFY_ALL;
  verify::ReportBuilder report;
  std::deque<MapEntry> maps;    // the resident heat maps, oldest first
  std::set<int> map_delivered;  // decode indices whose map existed (resident or evicted): the ANA-LRU-0001 rule
  uint32_t map_lru_frames = 4;
  std::unique_ptr<HashSeiSource> hash_sei;  // H.265 streams with OVT_VERIFY_HASH_SEI only
  mutable std::atomic<bool> busy{false};    // §12.3.1 rule 4: one thread at a time

  ovt_Verify(ovt_Analysis* p, ovt_Analysis* o, std::string plugin, std::string oracle_id, uint32_t tolerance)
      : primary(p), oracle(o), report("against", std::move(plugin), std::move(oracle_id), tolerance) {}
};

namespace {

// FR-API-005, as the analysis handle: a second thread entering while a call runs aborts in debug builds and is
// refused with OVT_E_INVALID_ARG in release builds.
class BusyGuard {
 public:
  explicit BusyGuard(const ovt_Verify& v) noexcept : v_(v), acquired_(!v.busy.exchange(true)) {
#ifndef NDEBUG
    if (!acquired_) {
      static_cast<void>(std::fputs("ovt_Verify used from two threads\n", stderr));
      std::abort();
    }
#endif
  }
  ~BusyGuard() {
    if (acquired_) {
      v_.busy.store(false);
    }
  }
  BusyGuard(const BusyGuard&) = delete;
  BusyGuard& operator=(const BusyGuard&) = delete;
  BusyGuard(BusyGuard&&) = delete;
  BusyGuard& operator=(BusyGuard&&) = delete;
  [[nodiscard]] bool acquired() const noexcept { return acquired_; }

 private:
  const ovt_Verify& v_;
  bool acquired_;
};

std::string map_blob_id(int decode_index) {
  return "verify/" + std::to_string(decode_index);
}

// The decode index of a "verify/<n>" id, or -1.
int parse_map_blob_id(std::string_view id) noexcept {
  constexpr std::string_view kPrefix = "verify/";
  if (!id.starts_with(kPrefix) || id.size() == kPrefix.size() || id.size() > kPrefix.size() + 9) {
    return -1;
  }
  id.remove_prefix(kPrefix.size());  // noexcept, unlike substr() (clang-tidy bugprone-exception-escape)
  int value = 0;
  for (const char c : id) {
    if (c < '0' || c > '9') {
      return -1;
    }
    value = value * 10 + (c - '0');
  }
  return value;
}

// The comparator's plane lookup over one analysis handle: ovt_analysis_plane() of the blob id, as a model view.
verify::PlaneLookup plane_lookup(ovt_Analysis* handle) {
  return [handle](std::string_view blob_id) -> std::optional<ovt::model::PlaneView> {
    const std::string id(blob_id);
    ovt_PlaneView c{};
    if (ovt_analysis_plane(handle, id.c_str(), &c) != OVT_OK || c.data == nullptr) {
      return std::nullopt;
    }
    ovt::model::PlaneView v;
    v.data = c.data;
    v.width = c.width;
    v.height = c.height;
    v.stride_bytes = c.stride_bytes;
    v.bit_depth = c.bit_depth;
    v.sample_bytes = c.sample_bytes;
    v.format = c.sample_bytes == 1 ? ovt::model::SampleFormat::U8
               : c.sample_bytes == 2
                   ? (c.is_signed != 0 ? ovt::model::SampleFormat::S16LE : ovt::model::SampleFormat::U16LE)
                   : ovt::model::SampleFormat::S32LE;
    v.plane = c.plane;
    v.stage = c.stage;
    return v;
  };
}

// The FrameId of a FrameAnalysis buffer (the primary's identity of the frame).
ovt::fb::FrameId frame_id_of(std::span<const uint8_t> fa, int decode_index) {
  flatbuffers::Verifier verifier(fa.data(), fa.size());
  if (ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    const ovt::fb::FrameInfo* info = ovt::fb::GetFrameAnalysis(fa.data())->frame();
    if (info != nullptr && info->id() != nullptr) {
      return *info->id();
    }
  }
  return {decode_index, -1};
}

// Check (4) on one plugin's output; `into` receives the Fail status and the VER-0004 of a second plugin without
// losing the first plugin's declared / computed hashes.
void hash_check(const verify::FrameInput& input, const h265::DecodedPictureHash& sei, verify::FrameResult& into,
                bool merge) {
  if (!merge) {
    verify::check_picture_hash(input, sei, into);
    return;
  }
  verify::FrameResult other;
  other.frame = into.frame;
  verify::check_picture_hash(input, sei, other);
  if (other.hash == verify::CheckStatus::Fail) {
    into.hash = verify::CheckStatus::Fail;
    into.ok = false;
  } else if (other.hash == verify::CheckStatus::Pass && into.hash == verify::CheckStatus::Skipped) {
    into.hash = verify::CheckStatus::Pass;
    into.declared_hash = other.declared_hash;
    into.computed_hash = other.computed_hash;
  }
  for (verify::Diag& d : other.diagnostics) {
    into.diagnostics.push_back(std::move(d));
  }
}

void fill_map_view(const MapEntry& m, ovt_PlaneView& out) noexcept {
  out = ovt_PlaneView{};
  out.struct_size = sizeof(ovt_PlaneView);
  out.data = m.bytes.data();
  out.width = m.cells_w;
  out.height = m.cells_h;
  out.stride_bytes = m.cells_w;
  out.bit_depth = 8;
  out.sample_bytes = 1;
  out.is_signed = 0;
  out.plane = 0;
  out.stage = ovt::model::kStageMetricMap;
}

ovt_status verify_frame_impl(ovt_Verify& v, int decode_index, ovt_Job* job, ovt_Buffer* out) {
  const bool want_planes = (v.checks & (OVT_VERIFY_PLANES | OVT_VERIFY_HASH_SEI)) != 0;
  const uint32_t mask = want_planes ? kReconstructionMask : 0U;
  // A std::vector's allocation is aligned for the FlatBuffer's 8-byte scalars, as the comparator requires.
  std::vector<uint8_t> primary_fa;
  if (const ovt_status st = ovt::api::analysis_frame_bytes(*v.primary, decode_index, mask, job, primary_fa);
      st != OVT_OK) {
    return st;  // the analysis handle's diagnostics and last error stand
  }
  std::vector<uint8_t> oracle_fa;
  if (const ovt_status st = ovt::api::analysis_frame_bytes(*v.oracle, decode_index, mask, job, oracle_fa);
      st != OVT_OK) {
    return st;
  }

  const verify::FrameInput primary{primary_fa, want_planes ? plane_lookup(v.primary) : verify::PlaneLookup{},
                                   ovt_analysis_plugin_id(v.primary)};
  const verify::FrameInput oracle{oracle_fa, want_planes ? plane_lookup(v.oracle) : verify::PlaneLookup{},
                                  ovt_analysis_plugin_id(v.oracle)};

  verify::FrameResult result;
  if ((v.checks & (OVT_VERIFY_PLANES | OVT_VERIFY_GRIDS | OVT_VERIFY_TREES)) != 0) {
    result = verify::compare_frame(primary, oracle, v.options);
  } else {
    result.frame = frame_id_of(primary_fa, decode_index);
  }
  if ((v.checks & OVT_VERIFY_HASH_SEI) != 0 && v.hash_sei != nullptr) {
    if (const std::optional<h265::DecodedPictureHash> sei = v.hash_sei->find(decode_index)) {
      hash_check(primary, *sei, result, false);
      hash_check(oracle, *sei, result, true);
    }
  }

  std::string blob;
  if (!result.mismatch_map.empty()) {
    blob = map_blob_id(decode_index);
    std::erase_if(v.maps, [&](const MapEntry& m) { return m.decode_index == decode_index; });
    v.maps.push_back(MapEntry{decode_index, result.mismatch_cells_w, result.mismatch_cells_h, result.mismatch_map});
    while (v.maps.size() > v.map_lru_frames) {
      v.maps.pop_front();
    }
    v.map_delivered.insert(decode_index);
  }
  v.report.add_frame(result, blob);
  if (out != nullptr) {
    verify::ReportBuilder one("against", ovt_analysis_plugin_id(v.primary), ovt_analysis_plugin_id(v.oracle),
                              v.options.tolerance);
    one.add_frame(result, blob);
    const std::vector<uint8_t> bytes = one.finish();
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  }
  return OVT_OK;
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_verify_open(ovt_Analysis* primary, ovt_Analysis* oracle, const ovt_VerifyOptions* options,
                                   ovt_Verify** out) noexcept {
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = nullptr;
    if (primary == nullptr || oracle == nullptr ||
        ovt::api::analysis_stream(*primary) != ovt::api::analysis_stream(*oracle)) {
      return OVT_E_INVALID_ARG;
    }
    uint32_t tolerance = 0;
    uint32_t max_positions = kDefaultMaxPositions;
    uint32_t checks = OVT_VERIFY_ALL;
    if (options != nullptr) {
      // §12.3.1 rule 7 (#1207 pattern): the v1 size is the whole struct; a larger one is a later header and only the
      // members known here are read.
      if (options->struct_size < sizeof(ovt_VerifyOptions) || (options->checks & ~OVT_VERIFY_ALL) != 0) {
        return OVT_E_INVALID_ARG;
      }
      tolerance = options->tolerance;
      max_positions = options->max_positions == 0 ? kDefaultMaxPositions : options->max_positions;
      checks = options->checks == 0 ? OVT_VERIFY_ALL : options->checks;
    }
    auto handle = std::make_unique<ovt_Verify>(primary, oracle, ovt_analysis_plugin_id(primary),
                                               ovt_analysis_plugin_id(oracle), tolerance);
    handle->checks = checks;
    handle->options.tolerance = tolerance;
    handle->options.max_positions = max_positions;
    handle->options.compare_planes = (checks & OVT_VERIFY_PLANES) != 0;
    handle->options.compare_grids = (checks & OVT_VERIFY_GRIDS) != 0;
    handle->options.compare_trees = (checks & OVT_VERIFY_TREES) != 0;
    handle->options.mismatch_map = handle->options.compare_planes;
    handle->map_lru_frames = ovt::api::analysis_plane_lru_frames(*primary);
    ovt_Stream* stream = ovt::api::analysis_stream(*primary);
    if ((checks & OVT_VERIFY_HASH_SEI) != 0 && stream != nullptr && stream->codec == ovt::fb::Codec::H265 &&
        stream->container != nullptr && stream->container->file != nullptr &&
        stream->container->file->file != nullptr) {
      flatbuffers::Verifier verifier(stream->index.data(), stream->index.size(),
                                     ovt::model::verifier_options(stream->index.size()));
      if (verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
        handle->hash_sei = std::make_unique<HashSeiSource>(
            *flatbuffers::GetRoot<ovt::fb::StreamIndex>(stream->index.data()), *stream->container->file->file);
      }
    }
    *out = handle.release();
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_verify_frame(ovt_Verify* verify, int decode_index, ovt_Job* job, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (verify == nullptr || decode_index < 0) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*verify);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  // guarded() maps the comparator's std::invalid_argument (a plugin buffer that is not a FrameAnalysis, which the
  // analysis host already rejects with ANA-0009) and std::bad_alloc to OVT_E_INTERNAL / OVT_E_NOMEM.
  return ovt::api::guarded(kModule, [&]() -> ovt_status { return verify_frame_impl(*verify, decode_index, job, out); });
}

OVT_API ovt_status ovt_verify_map(ovt_Verify* verify, const char* blob_id, ovt_PlaneView* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_PlaneView{};
    out->struct_size = sizeof(ovt_PlaneView);
  }
  if (verify == nullptr || blob_id == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*verify);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    const int decode_index = parse_map_blob_id(blob_id);
    if (decode_index < 0) {
      return OVT_E_INVALID_ARG;  // never an id of this handle
    }
    const auto it = std::ranges::find(verify->maps, decode_index, &MapEntry::decode_index);
    if (it != verify->maps.end()) {
      fill_map_view(*it, *out);
      return OVT_OK;
    }
    if (verify->map_delivered.contains(decode_index)) {
      const std::string message = "plane blob '" + std::string(blob_id) + "' is no longer resident (evicted from the " +
                                  std::to_string(verify->map_lru_frames) + "-frame plane LRU)";
      ovt::log::write(ovt::log::Level::Error, kModule, "ANA-LRU-0001", message);
      ovt::api::set_last_error("ANA-LRU-0001", message, kSpecRef);
    }
    return OVT_E_INVALID_ARG;
  });
}

OVT_API ovt_status ovt_verify_report(const ovt_Verify* verify, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (verify == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*verify);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    const std::vector<uint8_t> bytes = verify->report.finish();
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  });
}

OVT_API void ovt_verify_close(ovt_Verify* verify) noexcept {
  delete verify;  // NOLINT(cppcoreguidelines-owning-memory): the handle was released to the C caller
}

}  // extern "C"
