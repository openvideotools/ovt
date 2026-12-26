// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Scoring state of a MetricJob (chapter 9 §9.2.3; WI-3.321): pictures in display order from the two
// FrameSources, the normalisation pipeline once per required working domain (§9.2.4), dispatch to the metric
// plugins of that domain (§9.2.2 rules 1-4) and collection of their FrameScores. Internal header of the metrics
// module (not installed).
//
// score_pairs() scores one chunk on the calling thread (one decoder pair, one pipeline, one plugin instance per
// metric); chunked_scoring.h splits a job into chunks and runs them in parallel (§9.2.3 Parallelism, WI-3.321c).

#ifndef OVT_SRC_METRICS_HOST_SCORE_LOOP_H
#define OVT_SRC_METRICS_HOST_SCORE_LOOP_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/frame_source.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/normalize/pipeline.h"
#include "ovt/cxx/result.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

class SceneFeed;

// One requested metric and what it produced.
struct ScoredMetric {
  const MetricPlugin* plugin = nullptr;
  std::string options_json = "{}";
  // Per-frame scores in scoring order (§9.2.2 rule 3: late per-frame scores from finish() are appended), and for
  // each the position in ScoreInput::pairs of the pair it belongs to.
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> frames;
  std::vector<uint32_t> pair_of;
  // The sequence-level FrameScore of finish() (one without `frame`), if the plugin has one.
  // SPEC-ASSUMPTION(#1394): MetricsResult has no field for it; the job keeps it beside the result.
  std::unique_ptr<ovt::fb::FrameScoreT> sequence;
  // The planes the metric was given (its working bit depth and plane count), from the first pair; 0 before.
  uint8_t bit_depth = 0;
  uint8_t planes = 0;
  // MetricsResult.engine reported by the instance itself (a sidecar's configure reply, #1520); "" = engine_of().
  std::string engine;
};

struct ScoreInput {
  FrameSource* ref = nullptr;  // nullptr when the job has no reference (no-reference metrics only)
  FrameSource* dist = nullptr;
  NormalizeConfig config;  // resolved; config.domains = every domain a metric needs
  // (reference display index, distorted display index) of every pair to score, ascending in the reference. A job
  // without a reference pairs each distorted frame with itself.
  std::vector<std::pair<uint32_t, uint32_t>> pairs;
  // The positions of `pairs` whose results the caller keeps, [kept_begin, kept_end): the others are a chunk's
  // overlap (§9.2.3), scored for the metrics' history but not counted, reported or fed to the scene detector.
  uint32_t kept_begin = 0;
  uint32_t kept_end = UINT32_MAX;
  // The map key of each pair (§9.4.7 pair_index): the reference display index, or the distorted one without a
  // reference. Set as the current pair of the job's map sink around every score() call when `map_keys` is set.
  bool map_keys = false;
};

// Samples a raw input clamped to its declared bit depth (SourcePicture::clamped_samples), summed over the distinct
// pictures the loop read (a picture paired twice counts once).
struct ClampCounts {
  uint64_t ref = 0;
  uint64_t dist = 0;
};

struct ScoreCallbacks {
  std::function<bool()> cancelled;                              // polled before every pair; nullable
  std::function<void(uint32_t done, uint32_t total)> progress;  // after every kept pair; nullable
  ClampCounts* clamped = nullptr;                               // filled when not null
  SceneFeed* scenes = nullptr;  // fed the reference picture of every pair (the distorted one without a reference)
};

// Scores `in.pairs` for every entry of `metrics` (their `frames` and `sequence` are filled). Returns the pipeline
// that normalised the pairs (for applied(), echo_display_model() and notes()); std::nullopt when there was no pair.
// OVT_E_CANCELLED when `cancelled` turned true; the source, pipeline or plugin status otherwise, with the metric id
// or input in the message. A plugin's FrameScore buffer that does not verify is OVT_E_PLUGIN.
[[nodiscard]] Result<std::optional<NormalizationPipeline>> score_pairs(const ScoreInput& in,
                                                                       std::vector<ScoredMetric>& metrics,
                                                                       const ScoreCallbacks& callbacks);

// Copies a FrameScore FlatBuffer a plugin returned (§9.2.2 rule 4). nullopt-like nullptr when `buf` is empty;
// OVT_E_PLUGIN when it does not verify.
[[nodiscard]] Result<std::unique_ptr<ovt::fb::FrameScoreT>> copy_frame_score(const ovt_Buffer& buf);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_SCORE_LOOP_H
