// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The map blobs of a metrics job (chapter 9 §9.4.7; WI-3.321c). A kernel only sees the distorted picture, so it keys
// its maps by the picture's decode index; the job re-keys every map to its pair when the map is stored, and the
// FrameScore.map_blob_id when the score is copied, so that two pairs that repeat a distorted frame (resample_to_
// reference) keep two maps, also when the pairs run in parallel chunks. Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_JOB_MAPS_H
#define OVT_SRC_METRICS_HOST_JOB_MAPS_H

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "metrics/kernels/diag_sink.h"
#include "metrics/kernels/map_sink.h"

namespace ovt::metrics {

// "<metric_id>/<component>/<local:06>/<B>" with the third field replaced by `pair_index` as six digits (§9.4.7). A
// key without four '/'-separated fields is returned unchanged.
[[nodiscard]] std::string pair_map_key(const std::string& local_key, int64_t pair_index);

// The pair the calling thread is scoring (-1: none).
[[nodiscard]] int64_t current_map_pair() noexcept;

// Sets the pair the calling thread is scoring, for the job's MapSink, for its lifetime (-1: none, keys pass through).
class CurrentMapPair {
 public:
  explicit CurrentMapPair(int64_t pair_index) noexcept;
  CurrentMapPair(const CurrentMapPair&) = delete;
  CurrentMapPair& operator=(const CurrentMapPair&) = delete;
  CurrentMapPair(CurrentMapPair&&) = delete;
  CurrentMapPair& operator=(CurrentMapPair&&) = delete;
  ~CurrentMapPair();

 private:
  int64_t previous_;
};

// The in-memory map store of one job: installed as the kernels' MapSink on the threads that score the job (the sink
// is per thread, #1457, so two jobs that run at once keep their own maps); it stores each blob under its pair key.
class JobMaps final : public MapSink {
 public:
  JobMaps() = default;
  void put(const std::string& blob_id, std::vector<uint8_t> ovtmap) override;
  [[nodiscard]] std::map<std::string, std::vector<uint8_t>> take();

 private:
  std::mutex mu_;
  std::map<std::string, std::vector<uint8_t>> maps_;
};

// The kernel diagnostics of one job, installed as the kernels' DiagSink next to JobMaps. A kernel raises a once-per-
// sequence diagnostic once per instance, and a chunked job runs one instance per chunk, so the job keeps one entry per
// (metric, code): the one of the lowest pair index, which is the one an unchunked run raises (identity's
// VQ-DIFF-0001: the first differing sample in reference display order).
// The pair index is current_map_pair(), which score_loop sets only when ScoreInput::map_keys is true: a caller that
// installs a JobDiags must set map_keys (MetricJob always does), or every entry has pair -1 and the first to arrive
// wins.
class JobDiags final : public DiagSink {
 public:
  struct Entry {
    int64_t pair_index = -1;
    uint8_t severity = 0;
    std::string metric_id;
    std::string code;
    std::string message;
  };
  JobDiags() = default;
  void report(const KernelDiagnostic& diagnostic) override;
  // The kept entries, ordered by pair index, then metric id, then code.
  [[nodiscard]] std::vector<Entry> take();

 private:
  std::mutex mu_;
  std::map<std::pair<std::string, std::string>, Entry> kept_;
};

// Installs `maps` as the calling thread's MapSink for its lifetime and restores the previous sink after.
class ScopedMapSink {
 public:
  explicit ScopedMapSink(MapSink* sink) noexcept;
  ScopedMapSink(const ScopedMapSink&) = delete;
  ScopedMapSink& operator=(const ScopedMapSink&) = delete;
  ScopedMapSink(ScopedMapSink&&) = delete;
  ScopedMapSink& operator=(ScopedMapSink&&) = delete;
  ~ScopedMapSink();

 private:
  MapSink* previous_;
};

// Installs `diags` as the calling thread's DiagSink for its lifetime and restores the previous sink after.
class ScopedDiagSink {
 public:
  explicit ScopedDiagSink(DiagSink* sink) noexcept;
  ScopedDiagSink(const ScopedDiagSink&) = delete;
  ScopedDiagSink& operator=(const ScopedDiagSink&) = delete;
  ScopedDiagSink(ScopedDiagSink&&) = delete;
  ScopedDiagSink& operator=(ScopedDiagSink&&) = delete;
  ~ScopedDiagSink();

 private:
  DiagSink* previous_;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_JOB_MAPS_H
