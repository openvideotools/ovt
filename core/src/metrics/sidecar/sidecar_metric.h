// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Sidecar metrics in the metric job (chapter 9 §9.7; WI-4.304c, #1513). Internal header of the metrics module.
//
// A discovered sidecar is registered in the PluginRegistry as an ovt_MetricApi, so MetricJob, the score loop and the
// chunk planner treat it like a loaded plugin (one chunk, maps through the MapSink, diagnostics through the
// DiagSink). Each instance is one SidecarHost:
//  - create() spawns the child and checks its handshake descriptor;
//  - the first score() sends "configure" with the geometry of the delivered planes, the job's display model and
//    frame rate (the thread's JobContext), then every score() waits for its own frame's reply, so per-frame scores
//    are never late and finish() returns only the sequence-level values;
//  - a map reply becomes an .ovtmap at B = 16 on the MapSink, "<id>/combined/<decode_index:06>/16".
//
// §9.7.1 (#1586, rc126): ovt_MetricApi.create() and descriptor() get no context, so every sidecar takes one of
// kMaxSidecars fixed function tables (slots); a slot stays bound to its manifest for the life of the process.
// §9.7.2 step 1 (#1585, rc126): a sidecar is registered from its manifest with its cached descriptor, or a placeholder
// whose `outputs` is empty ("not handshaken yet"); the registry handshakes it when a job asks for it.

#ifndef OVT_SRC_METRICS_SIDECAR_SIDECAR_METRIC_H
#define OVT_SRC_METRICS_SIDECAR_SIDECAR_METRIC_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/sidecar/sidecar_host.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {
struct DisplayModel;
}  // namespace ovt::metrics

namespace ovt::metrics::sidecar {

inline constexpr size_t kMaxSidecars = 64;  // #1586
inline constexpr uint32_t kDescriptorCacheVersion = 1;

// What a scoring thread knows that ovt_MetricPlanes does not carry: the resolved display model (set once the
// normalisation pipeline exists) and the distorted input's frame rate. Installed per thread by the score loop.
struct JobContext {
  const DisplayModel* display = nullptr;
  double fps = 0.0;
};
class ScopedJobContext {
 public:
  explicit ScopedJobContext(JobContext* context) noexcept;
  ScopedJobContext(const ScopedJobContext&) = delete;
  ScopedJobContext& operator=(const ScopedJobContext&) = delete;
  ScopedJobContext(ScopedJobContext&&) = delete;
  ScopedJobContext& operator=(ScopedJobContext&&) = delete;
  ~ScopedJobContext();

 private:
  JobContext* previous_;
};

// The MetricDescriptor FlatBuffer of a handshake descriptor (§9.7.2: the FlatBuffer's field names; kind and domain
// as enum names). OVT_E_CORRUPT names the bad field. `outputs` must not be empty (#1585: empty means placeholder).
[[nodiscard]] Result<std::vector<uint8_t>> descriptor_from_json(const nlohmann::json& descriptor);
// The placeholder of a sidecar that was never handshaken (#1585): id and display_name = id, `outputs` empty.
[[nodiscard]] std::vector<uint8_t> placeholder_descriptor(const std::string& id);

// The descriptor cache (#1585): <cache dir>/ovt/sidecars/<id>.json, cache dir $XDG_CACHE_HOME, else ~/.cache
// (~/Library/Caches on macOS). An entry counts only when its cache version, manifest hash and id all match.
[[nodiscard]] std::string descriptor_cache_path(const std::string& id);
[[nodiscard]] std::optional<nlohmann::json> read_cached_descriptor(const Manifest& manifest);
// Writes atomically (a temporary file renamed over the entry); a failure is logged, never an error.
void write_cached_descriptor(const Manifest& manifest, const nlohmann::json& descriptor);

// Handshakes the sidecar once (start, then a graceful stop) and returns its verified descriptor FlatBuffer; the
// cache entry is rewritten. Errors carry the VQ-SIDE text, or say how the descriptor is wrong (id differs from the
// manifest's, no outputs).
[[nodiscard]] Result<std::vector<uint8_t>> handshake_descriptor(const Manifest& manifest);

// Binds `manifest` to the next free slot with `descriptor` (verified FlatBuffer bytes) and returns the slot's
// function table; nullptr when all kMaxSidecars slots are taken.
[[nodiscard]] const ovt_MetricApi* bind_slot(const Manifest& manifest, std::vector<uint8_t> descriptor);
// Replaces the bytes descriptor() of a bound slot returns (after a handshake). Earlier bytes stay valid.
void set_slot_descriptor(const ovt_MetricApi* api, std::vector<uint8_t> descriptor);
// The manifest bound to `api`, or nullptr when `api` is not a sidecar slot.
[[nodiscard]] const Manifest* slot_manifest(const ovt_MetricApi* api) noexcept;
// MetricsResult.engine of an instance of a slot's table (#1520), after its configure; nullopt otherwise.
[[nodiscard]] std::optional<std::string> instance_engine(const ovt_MetricApi* api, const ovt_Metric* instance);
// Why the calling thread's last create()/score()/finish() of a sidecar failed (the VQ-SIDE text); "" when none.
// ovt_MetricApi returns only a status, so the score loop appends this to its error.
[[nodiscard]] std::string last_failure();

}  // namespace ovt::metrics::sidecar

#endif  // OVT_SRC_METRICS_SIDECAR_SIDECAR_METRIC_H
