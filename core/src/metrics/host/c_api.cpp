// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/metrics.h entry points (chapter 9 §9.10, chapter 12 §12.3.13; WI-3.300 skeleton, WI-3.316 adds
// ovt_metrics_map, WI-3.316b ovt_metrics_job_planes). No exception leaves these functions (§12.3.1 rule 8): every body
// runs inside a catch-all that maps std::bad_alloc to OVT_E_NOMEM and anything else to OVT_E_INTERNAL. The C
// declarations carry no exception specification, so the definitions cannot spell noexcept either (same as
// jobs_api.cpp).

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "metrics/host/map_store.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/planes_for_frame.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/jobspec_json.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/metrics.h"
#include "ovt_metrics_generated.h"

#ifndef OVT_VERSION_STRING_VALUE
#error "OVT_VERSION_STRING_VALUE must be defined by core/src/metrics/CMakeLists.txt"
#endif

// The C handle (chapter 12 §12.3.1 rule 4: not thread-safe; one blocking call at a time).
struct ovt_MetricsJob {
  std::unique_ptr<ovt::metrics::MetricJob> job;
  ovt_MetricsEventFn on_event = nullptr;
  void* user = nullptr;
  std::string reference_name;
  std::string distorted_name;
  std::string spec_json;  // MetricsReport.spec_json: the text as given (WI-3.312, Spec rc130 (#1621) 3b)
};

namespace {

constexpr std::string_view kModule = "metrics";

// Runs `fn` and turns any exception into an ovt_status, recording it as the thread's last error (§12.3.3).
template <class F>
ovt_status guarded(F&& fn) noexcept {
  return ovt::api::guarded(kModule, std::forward<F>(fn));
}

// The user's callback runs inside a noexcept shim: a throw terminates (§12.3.1 rule 8).
void deliver_event(const ovt_MetricsJob& handle, const ovt::metrics::JobEvent& e) noexcept {
  if (handle.on_event == nullptr) {
    return;
  }
  try {
    const std::string json = ovt::metrics::job_event_json(e);
    handle.on_event(json.c_str(), handle.user);
  } catch (...) {
    // Building the event text allocates; an event that cannot be built is dropped rather than terminating the job.
  }
}

std::string basename_of(const std::string& path) {
  return std::filesystem::path(path).filename().string();
}

// ---- ovt_metrics_job_planes (WI-3.316b) ----------------------------------------------------------------------

// The planes of one side packed tightly (stride = width * sample_bytes), appended to `bytes`; `views[i]` describes
// plane i with `data` still unset and its offset into `bytes` in `offsets[i]` (the caller's buffer is allocated once
// both sides are packed, by make_buffer, which copies). Absent planes (p.planes == 1) get a NULL view.
void pack_planes(const ovt_MetricPlanes& p, std::vector<uint8_t>& bytes, std::array<ovt_PlaneView, 3>& views,
                 std::array<size_t, 3>& offsets) {
  for (uint8_t i = 0; i < 3; ++i) {
    ovt_PlaneView& v = views.at(i);
    v = ovt_PlaneView{};
    v.struct_size = sizeof(ovt_PlaneView);
    v.plane = i;
    offsets.at(i) = bytes.size();
    if (i >= p.planes) {
      continue;
    }
    const size_t row = size_t{p.width[i]} * p.sample_bytes;
    const auto* src = p.data[i];
    const auto stride = static_cast<ptrdiff_t>(p.stride_bytes[i]);
    v.width = p.width[i];
    v.height = p.height[i];
    v.stride_bytes = static_cast<uint32_t>(row);
    v.bit_depth = p.bit_depth;
    v.sample_bytes = p.sample_bytes;
    v.is_signed = p.sample_format == OVT_METRIC_SAMPLE_FLOAT32 ? 1 : 0;
    v.stage = 0;  // ovt.fb.PlaneStage.Reconstruction: a normalised picture, not a map (0xFE)
    for (uint32_t y = 0; y < v.height; ++y) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): row walk of the source plane
      const uint8_t* row_begin = src + (static_cast<ptrdiff_t>(y) * stride);
      bytes.insert(bytes.end(), row_begin, row_begin + row);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
}

// Points the filled views of one side into the caller's buffer.
void place_views(const ovt_Buffer& storage, const std::array<ovt_PlaneView, 3>& views,
                 const std::array<size_t, 3>& offsets, uint8_t planes, ovt_PlaneView* out) {
  for (uint8_t i = 0; i < 3; ++i) {
    ovt_PlaneView v = views.at(i);
    if (i < planes) {
      v.data = storage.data + offsets.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
    out[i] = v;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): the three C slots
  }
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_metrics_list_descriptors(ovt_Buffer* out_descriptors_json) noexcept {
  ovt::api::clear_last_error();
  if (out_descriptors_json == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    const std::string json = ovt::metrics::PluginRegistry::instance().descriptors_json();
    return ovt::api::make_buffer(json, out_descriptors_json);
  });
}

OVT_API ovt_status ovt_metrics_job_create(const char* spec_json, ovt_MetricsEventFn on_event, void* user,
                                          ovt_MetricsJob** out_job) noexcept {
  ovt::api::clear_last_error();
  if (spec_json == nullptr || out_job == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out_job = nullptr;
  return guarded([&] {
    ovt::Result<ovt::metrics::JobSpec> spec = ovt::metrics::parse_job_spec(spec_json);
    if (!spec) {
      OVT_LOG(ovt::log::Level::Warn, kModule, "ovt_metrics_job_create: {}", spec.message());
      return spec.status();
    }
    auto handle = std::make_unique<ovt_MetricsJob>();
    handle->on_event = on_event;
    handle->user = user;
    handle->reference_name = spec.value().ref_path ? basename_of(*spec.value().ref_path) : std::string();
    handle->distorted_name = basename_of(spec.value().dist_path);
    handle->spec_json = spec_json;
    ovt_MetricsJob* raw = handle.get();
    handle->job = ovt::metrics::MetricJob::create(
        spec.value(), ovt::jobs::Pool::global(), [raw](const ovt::metrics::JobEvent& e) { deliver_event(*raw, e); },
        ovt::metrics::PluginRegistry::instance());
    *out_job = handle.release();
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_metrics_job_run(ovt_MetricsJob* job, ovt_Job* cancel) noexcept {
  ovt::api::clear_last_error();
  if (job == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] { return job->job->run(cancel); });
}

OVT_API ovt_status ovt_metrics_job_results(const ovt_MetricsJob* job, ovt_Buffer* out_report_fb) noexcept {
  ovt::api::clear_last_error();
  if (job == nullptr || out_report_fb == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    if (job->job->state() != ovt::metrics::JobState::Done) {
      return OVT_E_INVALID_ARG;
    }
    // One MetricsReport (§9.9.3) holding a copy of every MetricsResult the job produced.
    flatbuffers::FlatBufferBuilder fbb;
    std::vector<flatbuffers::Offset<ovt::fb::MetricsResult>> results;
    for (const ovt::fb::MetricsResultT& r : job->job->results()) {
      results.push_back(ovt::fb::MetricsResult::Pack(fbb, &r));
    }
    const auto results_vec = fbb.CreateVector(results);
    std::vector<flatbuffers::Offset<ovt::fb::PoolingGroup>> groups;
    for (const auto& g : job->job->groups()) {
      groups.push_back(ovt::fb::PoolingGroup::Pack(fbb, g.get()));
    }
    const auto groups_vec = fbb.CreateVector(groups);
    const auto ref_name = fbb.CreateString(job->reference_name);
    const auto dist_name = fbb.CreateString(job->distorted_name);
    const auto version = fbb.CreateString(std::string("ovt ") + OVT_VERSION_STRING_VALUE);
    const auto spec_text = fbb.CreateString(job->spec_json);
    ovt::fb::MetricsReportBuilder report(fbb);
    report.add_schema_version(1);
    report.add_results(results_vec);
    if (!groups.empty()) {
      report.add_groups(groups_vec);  // §9.8.3 rows of JobSpec.group_by (WI-3.312)
    }
    report.add_reference_name(ref_name);
    report.add_distorted_name(dist_name);
    report.add_ovt_version(version);
    report.add_spec_json(spec_text);
    fbb.FinishSizePrefixed(report.Finish(), ovt::fb::MetricsReportIdentifier());
    return ovt::api::make_buffer(fbb.GetBufferPointer(), fbb.GetSize(), out_report_fb);
  });
}

OVT_API ovt_status ovt_metrics_job_alignment(const ovt_MetricsJob* job, ovt_Buffer* out_alignment_json) noexcept {
  ovt::api::clear_last_error();
  if (job == nullptr || out_alignment_json == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    const std::string json = ovt::metrics::alignment_json(job->job->alignment());
    return ovt::api::make_buffer(json, out_alignment_json);
  });
}

OVT_API ovt_status ovt_metrics_job_set_alignment(ovt_MetricsJob* job, int offset_frames, int shift_x,
                                                 int shift_y) noexcept {
  // WI-4.309 (§9.10 item 2, #2141): records the override and re-arms a job whose run() has returned; an ordinary
  // handle call (rule 4: never while ovt_metrics_job_run is in flight).
  ovt::api::clear_last_error();
  if (job == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    job->job->set_alignment(offset_frames, shift_x, shift_y);
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_metrics_map(const ovt_MetricsJob* job, const char* map_blob_id, ovt_MapView* out,
                                   ovt_Buffer* out_storage) noexcept {
  ovt::api::clear_last_error();
  if (job == nullptr || map_blob_id == nullptr || out == nullptr || out_storage == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  out_storage->data = nullptr;
  out_storage->size = 0;
  return guarded([&] {
    if (job->job->state() != ovt::metrics::JobState::Done) {
      ovt::api::set_last_error("API-0004", "ovt_metrics_map: the job is not Done", "chapter 9 §9.10");
      return OVT_E_INVALID_ARG;
    }
    const auto image = job->job->maps().get(map_blob_id);
    if (!image) {
      ovt::api::set_last_error("API-0004", "ovt_metrics_map: " + image.message(), "chapter 9 §9.4.7");
      return image.status();
    }
    // The §9.4.7 image: header, then blocks_w * blocks_h float32. make_buffer's allocation is suitably aligned for
    // both (the header is 4-byte aligned and starts at the buffer; the values start at byte 32).
    if (const ovt_status st = ovt::api::make_buffer(image.value()->data(), image.value()->size(), out_storage);
        st != OVT_OK) {
      return st;
    }
    out->struct_size = sizeof(ovt_MapView);
    out->header = reinterpret_cast<const ovt_MapBlobHeader*>(out_storage->data);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the values follow the 32-byte header
    out->values = reinterpret_cast<const float*>(out_storage->data + ovt::metrics::kOvtMapHeaderSize);
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_metrics_job_planes(ovt_MetricsJob* job, uint32_t display_index, uint32_t domain,
                                          ovt_PlanePair* out, ovt_Buffer* out_storage) noexcept {
  ovt::api::clear_last_error();
  if (job == nullptr || out == nullptr || out_storage == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  out_storage->data = nullptr;
  out_storage->size = 0;
  return guarded([&] {
    if (domain > OVT_METRIC_DOMAIN_MODEL_RGB) {
      ovt::api::set_last_error("API-0004", "ovt_metrics_job_planes: unknown working domain " + std::to_string(domain),
                               "chapter 9 §9.10");
      return OVT_E_INVALID_ARG;
    }
    if (job->job->state() != ovt::metrics::JobState::Done) {
      ovt::api::set_last_error("API-0004", "ovt_metrics_job_planes: the job is not Done", "chapter 9 §9.10");
      return OVT_E_INVALID_ARG;
    }
    auto planes = job->job->planes_for_frame(display_index, static_cast<uint8_t>(domain));
    if (!planes) {
      ovt::api::set_last_error("API-0004", "ovt_metrics_job_planes: " + planes.message(), "chapter 9 §9.10");
      return planes.status();
    }
    const ovt::metrics::FramePlanes& fp = planes.value();
    const ovt_MetricPlanes& dist = fp.dist.planes();
    std::vector<uint8_t> bytes;
    std::array<ovt_PlaneView, 3> ref_views{};
    std::array<ovt_PlaneView, 3> dist_views{};
    std::array<size_t, 3> ref_offsets{};
    std::array<size_t, 3> dist_offsets{};
    const uint8_t ref_planes = fp.has_ref ? fp.ref.planes().planes : 0;
    if (fp.has_ref) {
      pack_planes(fp.ref.planes(), bytes, ref_views, ref_offsets);
    } else {
      const ovt_MetricPlanes none{};  // three NULL views, numbered
      pack_planes(none, bytes, ref_views, ref_offsets);
    }
    pack_planes(dist, bytes, dist_views, dist_offsets);
    // The planes are copied once more into the caller's buffer, which outlives the job's normalised frames.
    if (const ovt_status st = ovt::api::make_buffer(bytes.data(), bytes.size(), out_storage); st != OVT_OK) {
      return st;
    }
    *out = ovt_PlanePair{};
    out->struct_size = sizeof(ovt_PlanePair);
    out->planes = dist.planes;
    place_views(*out_storage, ref_views, ref_offsets, ref_planes, static_cast<ovt_PlaneView*>(out->ref));
    place_views(*out_storage, dist_views, dist_offsets, dist.planes, static_cast<ovt_PlaneView*>(out->dist));
    return OVT_OK;
  });
}

OVT_API void ovt_metrics_job_release(ovt_MetricsJob* job) noexcept {
  delete job;  // NOLINT(cppcoreguidelines-owning-memory): C handle
}

}  // extern "C"
