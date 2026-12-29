// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/analysis.h entry points (chapter 12 §12.3.10, chapter 7 §7.5.2, WI-2.151b): the ovt_Analysis handle binds one
// ovt_Stream to one plugin, owns the stream's PictureStore (chapter 6 §6.6.2: per-stream budgets) and drives the
// GOP-local Session of core/src/analysis/session.cpp under the caller's ovt_Job. WI-2.523 adds ovt_analysis_range()
// (one callback per frame of a decode-index range, on the calling thread) and the ANA-LRU-0001 diagnostic for a
// plane blob the PictureStore's 4-frame plane LRU (§0.7 rule 3) has evicted.
//
// SPEC-ASSUMPTION(#935): WI-2.523's Produces line names core/src/analysis/c_api.cpp, but chapter 12 §12.3.1 rule 8
// places every exported function in core/src/api/*.cpp and chapter 07 WI-2.151 produced this file for the same
// entry points, so the range API and the LRU diagnostic live here and no second file is created.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "analysis/analysis_cache.hpp"
#include "analysis/session.hpp"
#include "api/analysis_internal.hpp"
#include "api/buffer.hpp"
#include "api/cache_internal.hpp"
#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "io/ovt_file.hpp"
#include "jobs/job_internal.hpp"
#include "ovt/analysis.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/cxx/analysis/frame_cache.hpp"
#include "ovt/cxx/cache/cache.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/picture_store.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/units.hpp"
#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt/decode.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

struct ovt_Analysis {
  ovt_Stream* stream = nullptr;                         // not owned; outlives the handle
  const ovt::analysis::LoadedPlugin* plugin = nullptr;  // owned by the process registry
  std::unique_ptr<ovt::model::PictureStore> store;      // declared before the session, which points to it
  // WI-2.152: the disk cache behind the session (chapter 7 §7.5.5), all three null when caching is off.
  std::shared_ptr<ovt::cache::Cache> cache;
  std::unique_ptr<ovt::analysis::FrameCache> frame_cache;
  std::unique_ptr<ovt::analysis::SessionFrameCache> session_cache;
  std::unique_ptr<ovt::analysis::Session> session;
  std::atomic<bool> busy{false};  // §12.3.1 rule 4: one thread at a time
  // WI-2.523: which plane blobs this handle has delivered (decode index → one bit per (stage, plane) of §6.6.2,
  // stage * 4 + plane), so that a miss in the store can be told apart as "evicted" (ANA-LRU-0001) from "never
  // delivered" (plain OVT_E_INVALID_ARG). The index's source hash the delivered ids carry, zero when it has none.
  std::unordered_map<uint32_t, uint32_t> delivered_planes;
  std::array<uint8_t, 32> source_hash{};
  bool has_source_hash = false;
  uint32_t plane_lru_frames = 4;  // the `{n}` of the ANA-LRU-0001 message
  uint32_t frame_count = 0;       // StreamIndex.frames.size(), the bound of a range
};

namespace {

constexpr const char* kModule = "analysis";

// FR-API-005: a second thread entering while a call runs aborts in debug builds (the assertion names the object)
// and is refused with OVT_E_INVALID_ARG in release builds.
class BusyGuard {
 public:
  explicit BusyGuard(ovt_Analysis& a) noexcept : a_(a), acquired_(!a.busy.exchange(true)) {
#ifndef NDEBUG
    if (!acquired_) {
      static_cast<void>(std::fputs("ovt_Analysis used from two threads\n", stderr));
      std::abort();
    }
#endif
  }
  ~BusyGuard() {
    if (acquired_) {
      a_.busy.store(false);
    }
  }
  BusyGuard(const BusyGuard&) = delete;
  BusyGuard& operator=(const BusyGuard&) = delete;
  BusyGuard(BusyGuard&&) = delete;
  BusyGuard& operator=(BusyGuard&&) = delete;
  [[nodiscard]] bool acquired() const noexcept { return acquired_; }

 private:
  ovt_Analysis& a_;
  bool acquired_;
};

ovt_status status_of_current_exception() noexcept {
  return ovt::api::record_current_exception("analysis");
}

const char* codec_name(ovt::fb::Codec codec) noexcept {
  switch (codec) {
    case ovt::fb::Codec::H264:
      return "h264";
    case ovt::fb::Codec::H265:
      return "h265";
    case ovt::fb::Codec::AV1:
      return "av1";
    default:
      return "unknown";
  }
}

ovt::model::PictureStore::Limits store_limits() noexcept {
  ovt::model::PictureStore::Limits limits;  // desktop: 64 grids, 4 plane frames, 2 GiB (§0.7.3, §6.6.3)
#ifdef __ANDROID__
  limits.analysis_frames = 16;
  limits.plane_frames = 2;
  limits.hard_cap_bytes = 1ULL << 30U;
#endif
  return limits;
}

// Chapter 6 §6.6.3 "cache planes" until a setting exists (#899): desktop on, Android off.
#ifdef __ANDROID__
constexpr bool kCachePlanes = false;
#else
constexpr bool kCachePlanes = true;
#endif

// Attaches the default disk cache to `handle` (§7.5.5) when it is enabled and the index carries a source hash.
void attach_cache(ovt_Analysis& handle, ovt::analysis::SessionOptions& options) {
  flatbuffers::Verifier verifier(handle.stream->index.data(), handle.stream->index.size(),
                                 ovt::model::verifier_options(handle.stream->index.size()));
  if (!verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
    return;
  }
  const auto* hash = flatbuffers::GetRoot<ovt::fb::StreamIndex>(handle.stream->index.data())->source_hash();
  if (hash == nullptr || hash->size() != 32) {
    return;
  }
  std::copy_n(hash->data(), handle.source_hash.size(), handle.source_hash.begin());
  handle.has_source_hash = true;
  handle.cache = ovt::api::open_default_cache();
  if (handle.cache == nullptr) {
    return;
  }
  ovt::analysis::CacheKey base;
  std::copy_n(hash->data(), base.source_hash.size(), base.source_hash.begin());
  base.plugin_id = handle.plugin->caps->id;
  base.plugin_version = handle.plugin->caps->version;
  base.codec = handle.stream->codec;
  handle.frame_cache = std::make_unique<ovt::analysis::FrameCache>(handle.cache.get());
  handle.session_cache =
      std::make_unique<ovt::analysis::SessionFrameCache>(*handle.frame_cache, std::move(base), kCachePlanes);
  options.cache = handle.session_cache.get();
}

// The number of frames of the index `handle` is bound to (0 when the index does not verify).
uint32_t frame_count(const ovt_Analysis& handle) noexcept {
  flatbuffers::Verifier verifier(handle.stream->index.data(), handle.stream->index.size(),
                                 ovt::model::verifier_options(handle.stream->index.size()));
  if (!verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
    return 0;
  }
  const auto* frames = flatbuffers::GetRoot<ovt::fb::StreamIndex>(handle.stream->index.data())->frames();
  return frames == nullptr ? 0 : frames->size();
}

// Remembers the plane blobs of the delivered FrameAnalysis `fa` (a finished buffer the Session built) for the
// ANA-LRU-0001 classification. A buffer that does not verify is ignored.
void note_delivered_planes(ovt_Analysis& handle, std::span<const uint8_t> fa) {
  flatbuffers::Verifier verifier(fa.data(), fa.size());
  if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    return;
  }
  const auto* planes = ovt::fb::GetFrameAnalysis(fa.data())->planes();
  if (planes == nullptr) {
    return;
  }
  for (const ovt::fb::PlaneRef* p : *planes) {
    ovt::model::BlobIdParts parts;
    if (p->blob_id() == nullptr || !ovt::model::parse_blob_id(p->blob_id()->string_view(), parts) ||
        parts.kind != ovt::model::BlobKind::Plane || parts.decode_index < 0) {
      continue;
    }
    handle.delivered_planes[static_cast<uint32_t>(parts.decode_index)] |=
        1U << (static_cast<unsigned>(parts.stage) * 4U + parts.plane);
  }
}

// The resident blob `blob_id`, or nullptr with the status the entry point returns in `status`: OVT_E_INVALID_ARG,
// with the ANA-LRU-0001 diagnostic as the thread's last error when this handle delivered the blob and the plane LRU
// has since evicted its frame (§12.3.10 registry; §0.7 rule 3).
std::shared_ptr<const ovt::model::PlaneBlob> resident_plane(ovt_Analysis& handle, std::string_view blob_id,
                                                            ovt_status& status) {
  auto blob = handle.session->plane(blob_id);
  if (blob != nullptr) {
    status = OVT_OK;
    return blob;
  }
  status = OVT_E_INVALID_ARG;
  ovt::model::BlobIdParts parts;
  if (!handle.has_source_hash || !ovt::model::parse_blob_id(blob_id, parts) ||
      parts.kind != ovt::model::BlobKind::Plane || parts.decode_index < 0 || parts.source_hash != handle.source_hash) {
    return nullptr;  // never a blob of this handle
  }
  const auto it = handle.delivered_planes.find(static_cast<uint32_t>(parts.decode_index));
  const uint32_t bit = 1U << (static_cast<unsigned>(parts.stage) * 4U + parts.plane);
  if (it == handle.delivered_planes.end() || (it->second & bit) == 0) {
    return nullptr;  // a stage or plane this handle never delivered for that frame
  }
  const std::string message = "plane blob '" + std::string(blob_id) + "' is no longer resident (evicted from the " +
                              std::to_string(handle.plane_lru_frames) + "-frame plane LRU)";
  ovt::log::write(ovt::log::Level::Error, kModule, "ANA-LRU-0001", message);
  ovt::api::set_last_error("ANA-LRU-0001", message, "chapter 12 §12.3.10");
  return nullptr;
}

// §12.3.1 rule 8: the caller's callback runs inside a noexcept frame, so an exception thrown from it terminates
// instead of unwinding through the library.
int invoke_frame_callback(ovt_analysis_frame_fn cb, const ovt_Buffer& frame_analysis, void* user) noexcept {
  return cb(&frame_analysis, user);
}

void fill_view(const ovt::model::PlaneView& v, ovt_PlaneView& out) noexcept {
  out = ovt_PlaneView{};
  out.struct_size = sizeof(ovt_PlaneView);
  out.data = v.data;
  out.width = v.width;
  out.height = v.height;
  out.stride_bytes = v.stride_bytes;
  out.bit_depth = v.bit_depth;
  out.sample_bytes = v.sample_bytes;
  out.is_signed = v.format == ovt::model::SampleFormat::S16LE || v.format == ovt::model::SampleFormat::S32LE ? 1 : 0;
  out.plane = v.plane;
  out.stage = v.stage;
}

}  // namespace

namespace ovt::api {

ovt::model::PictureStore::Stats analysis_store_stats(const ovt_Analysis& analysis) {
  return analysis.store->stats();
}

ovt_Stream* analysis_stream(const ovt_Analysis& analysis) noexcept {
  return analysis.stream;
}

uint32_t analysis_plane_lru_frames(const ovt_Analysis& analysis) noexcept {
  return analysis.plane_lru_frames;
}

ovt_status analysis_frame_bytes(ovt_Analysis& analysis, int decode_index, uint32_t plane_stage_mask, ovt_Job* job,
                                std::vector<uint8_t>& out) noexcept {
  const BusyGuard guard(analysis);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  // jobs::run maps std::bad_alloc to OVT_E_NOMEM and anything else to OVT_E_INTERNAL; the Session returns its own
  // codes (OVT_E_CANCELLED between frames, §7.5.3 A4) and never throws.
  return ovt::jobs::run(job, "analysis", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink&) {
    out.clear();
    const ovt_status st = analysis.session->frame(decode_index, plane_stage_mask, &cancel, out);
    if (st != OVT_OK) {
      return st;
    }
    note_delivered_planes(analysis, out);
    return OVT_OK;
  });
}

}  // namespace ovt::api

extern "C" {

OVT_API ovt_status ovt_analysis_open(ovt_Stream* stream, const char* plugin_id, ovt_Analysis** out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = nullptr;
  }
  if (stream == nullptr || out == nullptr || !stream->built || stream->container == nullptr ||
      stream->container->file == nullptr || stream->container->file->file == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  try {
    auto& registry = ovt::analysis::PluginRegistry::instance();
    const auto codec = static_cast<uint8_t>(stream->codec);
    const ovt::analysis::LoadedPlugin* plugin = nullptr;
    if (plugin_id != nullptr) {
      plugin = registry.find(plugin_id);
      if (plugin == nullptr || plugin->caps->codec != codec) {
        return OVT_E_INVALID_ARG;
      }
    } else {
      plugin = registry.default_for(codec);
      if (plugin == nullptr) {
        ovt::log::write(ovt::log::Level::Warn, kModule, "DEC-PLUGIN-0001",
                        std::string("decoder plugin not installed (") + codec_name(stream->codec) + ")");
        return OVT_E_UNSUPPORTED;
      }
    }
    auto handle = std::make_unique<ovt_Analysis>();
    handle->stream = stream;
    handle->plugin = plugin;
    handle->plane_lru_frames = store_limits().plane_frames;
    handle->store = std::make_unique<ovt::model::PictureStore>(store_limits());
    ovt::analysis::SessionOptions options;
    options.store = handle->store.get();  // threads = default
    if (stream->source != nullptr) {
      // WI-4.215 step 4 (#1060): a container-backed stream hands the track's avcC / hvcC / av1C record to create()
      // and, for Annex B extradata, the parameter sets the Session pushes ahead of the first slice. Elementary
      // streams have neither.
      ovt::demux::CodecPrivateBytes cp = stream->source->codec_private();
      options.codec_private = std::move(cp.bytes);
      options.codec_private_fourcc = cp.fourcc;
      options.parameter_sets = std::move(cp.parameter_sets);
    }
    attach_cache(*handle, options);
    handle->session = std::make_unique<ovt::analysis::Session>(*stream->container->file->file, stream->index, *plugin,
                                                               std::move(options));
    handle->frame_count = frame_count(*handle);  // the Session verified the index
    *out = handle.release();
    return OVT_OK;
  } catch (const std::invalid_argument&) {
    return OVT_E_CORRUPT;  // the stream's index fails verification or names no codec
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API const char* ovt_analysis_plugin_id(const ovt_Analysis* analysis) noexcept {
  return analysis == nullptr ? nullptr : analysis->plugin->id.c_str();
}

OVT_API const ovt_AnalysisCaps* ovt_analysis_caps(const ovt_Analysis* analysis) noexcept {
  return analysis == nullptr ? nullptr : analysis->plugin->caps;
}

OVT_API ovt_status ovt_analysis_frame(ovt_Analysis* analysis, int decode_index, uint32_t plane_stage_mask, ovt_Job* job,
                                      ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (analysis == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  std::vector<uint8_t> fb;
  const ovt_status st = ovt::api::analysis_frame_bytes(*analysis, decode_index, plane_stage_mask, job, fb);
  if (st != OVT_OK) {
    return st;
  }
  return ovt::api::make_buffer(fb.data(), fb.size(), out);
}

OVT_API ovt_status ovt_analysis_range(ovt_Analysis* analysis, int first_decode_index, int last_decode_index,
                                      uint32_t plane_stage_mask, ovt_Job* job, ovt_analysis_frame_fn cb,
                                      void* user) noexcept {
  ovt::api::clear_last_error();
  if (analysis == nullptr || cb == nullptr || first_decode_index < 0 || last_decode_index < first_decode_index) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*analysis);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    if (static_cast<uint32_t>(last_decode_index) >= analysis->frame_count) {
      return OVT_E_INVALID_ARG;
    }
    const auto total = static_cast<uint64_t>(last_decode_index - first_decode_index) + 1;
    std::vector<uint8_t> fb;
    for (int t = first_decode_index; t <= last_decode_index; ++t) {
      // Each frame decodes under the job (a cancelled job is OVT_E_CANCELLED before the next frame, §7.5.3 A4) and
      // its planes enter the store's plane LRU; the callback then runs on this, the calling, thread.
      const ovt_status st =
          ovt::jobs::run(job, "analysis", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink&) {
            fb.clear();
            return analysis->session->frame(t, plane_stage_mask, &cancel, fb);
          });
      if (st != OVT_OK) {
        return st;
      }
      note_delivered_planes(*analysis, fb);
      if (job != nullptr) {
        ovt::jobs::report(*job,
                          ovt::jobs::Progress{static_cast<uint64_t>(t - first_decode_index) + 1, total, "analysis"});
      }
      const ovt_Buffer view{fb.data(), fb.size()};
      if (invoke_frame_callback(cb, view, user) != 0) {
        return OVT_E_CANCELLED;
      }
    }
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_analysis_plane(ovt_Analysis* analysis, const char* blob_id, ovt_PlaneView* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_PlaneView{};
    out->struct_size = sizeof(ovt_PlaneView);
  }
  if (analysis == nullptr || blob_id == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*analysis);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    ovt_status st = OVT_OK;
    const auto blob = resident_plane(*analysis, blob_id, st);
    if (blob == nullptr) {
      return st;  // unknown, or evicted with ANA-LRU-0001 as the last error
    }
    // The store keeps the blob resident until a later ovt_analysis_frame() evicts it (§6.6.3), so the view's memory
    // outlives this call as ovt/analysis.h promises.
    fill_view(blob->view(), *out);
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_analysis_plane_copy(ovt_Analysis* analysis, const char* blob_id, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (analysis == nullptr || blob_id == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*analysis);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(kModule, [&]() -> ovt_status {
    ovt_status st = OVT_OK;
    const auto blob = resident_plane(*analysis, blob_id, st);
    if (blob == nullptr) {
      return st;
    }
    const ovt::model::PlaneView& v = blob->view();
    const std::size_t row = static_cast<std::size_t>(v.width) * v.sample_bytes;
    std::vector<uint8_t> packed;
    packed.reserve(row * v.height);
    const std::span<const uint8_t> src(
        v.data, v.height == 0 ? 0 : static_cast<std::size_t>(v.stride_bytes) * (v.height - 1) + row);
    for (uint32_t y = 0; y < v.height; ++y) {
      const auto line = src.subspan(static_cast<std::size_t>(y) * v.stride_bytes, row);
      packed.insert(packed.end(), line.begin(), line.end());
    }
    return ovt::api::make_buffer(packed.data(), packed.size(), out);
  });
}

OVT_API void ovt_analysis_close(ovt_Analysis* analysis) noexcept {
  delete analysis;  // NOLINT(cppcoreguidelines-owning-memory): the handle was released to the C caller
}

}  // extern "C"
