// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/analysis.h entry points (chapter 12 §12.3.10, chapter 7 §7.5.2, WI-2.151b): the ovt_Analysis handle binds one
// ovt_Stream to one plugin, owns the stream's PictureStore (chapter 6 §6.6.2: per-stream budgets) and drives the
// GOP-local Session of core/src/analysis/session.cpp under the caller's ovt_Job. ovt_analysis_range() is WI-2.523.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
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
#include <utility>
#include <vector>

#include "analysis/analysis_cache.hpp"
#include "analysis/session.hpp"
#include "api/buffer.hpp"
#include "api/cache_internal.hpp"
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
  try {
    throw;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_INTERNAL;
  }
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

// SPEC-ASSUMPTION(#899): chapter 6 §6.6.3 "cache planes" has no API setting yet; desktop on, Android off.
#ifdef __ANDROID__
constexpr bool kCachePlanes = false;
#else
constexpr bool kCachePlanes = true;
#endif

// Attaches the default disk cache to `handle` (§7.5.5) when it is enabled and the index carries a source hash.
void attach_cache(ovt_Analysis& handle, ovt::analysis::SessionOptions& options) {
  flatbuffers::Verifier verifier(handle.stream->index.data(), handle.stream->index.size());
  if (!verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
    return;
  }
  const auto* hash = flatbuffers::GetRoot<ovt::fb::StreamIndex>(handle.stream->index.data())->source_hash();
  if (hash == nullptr || hash->size() != 32) {
    return;
  }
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

extern "C" {

OVT_API ovt_status ovt_analysis_open(ovt_Stream* stream, const char* plugin_id, ovt_Analysis** out) {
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
    handle->store = std::make_unique<ovt::model::PictureStore>(store_limits());
    ovt::analysis::SessionOptions options;
    options.store = handle->store.get();  // elementary streams only (§7.4): no codec_private; threads = default
    attach_cache(*handle, options);
    handle->session = std::make_unique<ovt::analysis::Session>(*stream->container->file->file, stream->index, *plugin,
                                                               std::move(options));
    *out = handle.release();
    return OVT_OK;
  } catch (const std::invalid_argument&) {
    return OVT_E_CORRUPT;  // the stream's index fails verification or names no codec
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API const char* ovt_analysis_plugin_id(const ovt_Analysis* analysis) {
  return analysis == nullptr ? nullptr : analysis->plugin->id.c_str();
}

OVT_API const ovt_AnalysisCaps* ovt_analysis_caps(const ovt_Analysis* analysis) {
  return analysis == nullptr ? nullptr : analysis->plugin->caps;
}

OVT_API ovt_status ovt_analysis_frame(ovt_Analysis* analysis, int decode_index, uint32_t plane_stage_mask, ovt_Job* job,
                                      ovt_Buffer* out) {
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (analysis == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const BusyGuard guard(*analysis);
  if (!guard.acquired()) {
    return OVT_E_INVALID_ARG;
  }
  // jobs::run maps std::bad_alloc to OVT_E_NOMEM and anything else to OVT_E_INTERNAL; the Session returns its own
  // codes (OVT_E_CANCELLED between frames, §7.5.3 A4) and never throws.
  return ovt::jobs::run(job, "analysis", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink&) {
    std::vector<uint8_t> fb;
    const ovt_status st = analysis->session->frame(decode_index, plane_stage_mask, &cancel, fb);
    return st != OVT_OK ? st : ovt::api::make_buffer(fb.data(), fb.size(), out);
  });
}

OVT_API ovt_status ovt_analysis_range(ovt_Analysis* analysis, int first_decode_index, int last_decode_index,
                                      uint32_t plane_stage_mask, ovt_Job* job, ovt_analysis_frame_fn cb, void* user) {
  (void)first_decode_index;
  (void)last_decode_index;
  (void)plane_stage_mask;
  (void)job;
  (void)user;
  return analysis == nullptr || cb == nullptr ? OVT_E_INVALID_ARG : OVT_E_UNSUPPORTED;  // WI-2.523
}

OVT_API ovt_status ovt_analysis_plane(ovt_Analysis* analysis, const char* blob_id, ovt_PlaneView* out) {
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
  try {
    const auto blob = analysis->session->plane(blob_id);
    if (blob == nullptr) {
      return OVT_E_INVALID_ARG;  // unknown or evicted (WI-2.523 adds ANA-LRU-0001)
    }
    // The store keeps the blob resident until a later ovt_analysis_frame() evicts it (§6.6.3), so the view's memory
    // outlives this call as ovt/analysis.h promises.
    fill_view(blob->view(), *out);
    return OVT_OK;
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API ovt_status ovt_analysis_plane_copy(ovt_Analysis* analysis, const char* blob_id, ovt_Buffer* out) {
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
  try {
    const auto blob = analysis->session->plane(blob_id);
    if (blob == nullptr) {
      return OVT_E_INVALID_ARG;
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
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API void ovt_analysis_close(ovt_Analysis* analysis) {
  delete analysis;  // NOLINT(cppcoreguidelines-owning-memory): the handle was released to the C caller
}

}  // extern "C"
