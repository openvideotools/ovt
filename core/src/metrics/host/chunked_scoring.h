// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The chunked, parallel Scoring of a metrics job (chapter 9 §9.2.3 Parallelism; WI-3.321c). The pairs are split
// into ceil(pairs / 240) contiguous chunks, a function of the pair count only; `threads` only caps how many run at
// once. Each chunk has its own decoder pair, normaliser and plugin instances, scores `lookbehind` pairs before and
// `lookahead` pairs after its kept range and discards their scores, so every per-frame vector, scene cut and clamp
// count is independent of `threads`. Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_CHUNKED_SCORING_H
#define OVT_SRC_METRICS_HOST_CHUNKED_SCORING_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "metrics/host/frame_source.h"
#include "metrics/host/score_loop.h"
#include "metrics/host/sequence_combine.h"
#include "ovt/cxx/result.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

inline constexpr uint32_t kChunkPairs = 240;

// One chunk: kept positions [begin, end) of the job's pairs, scored over [score_begin, score_end).
struct ChunkRange {
  uint32_t begin = 0;
  uint32_t end = 0;
  uint32_t score_begin = 0;
  uint32_t score_end = 0;
  friend bool operator==(const ChunkRange&, const ChunkRange&) = default;
};

// ceil(pairs / 240) chunks with boundaries at multiples of 240, widened by `overlap` and clipped to [0, pairs).
// `single` forces one chunk (a metric the host cannot chunk). No chunk for no pair.
[[nodiscard]] std::vector<ChunkRange> plan_chunks(uint32_t pairs, ChunkOverlap overlap, bool single);

struct ChunkedInput {
  ScoreInput base;  // config, every pair of the job, map_keys; ref/dist are chunk 0's sources
  int threads = 0;  // concurrent chunks; 0 = hardware_concurrency()
  // Opens another decoder pair for a chunk after the first (the reference is null in a no-reference job).
  std::function<Result<std::pair<std::unique_ptr<FrameSource>, std::unique_ptr<FrameSource>>>()> open_sources;
  double scene_threshold = 0.0;  // the SceneFeed threshold (pool::kSceneThreshold)
};

struct ChunkedOutput {
  std::vector<ScoredMetric> metrics;  // kept frames of every chunk in pair order, pair_of = positions in base.pairs
  std::optional<NormalizationPipeline> pipeline;  // chunk 0's (applied() is the same for every chunk)
  ClampCounts clamped;
  std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> scenes;
  uint32_t chunks = 0;
};

// Scores `chunks` of `in.base.pairs` for copies of `metrics` (plugin and options; outputs are ignored). `callbacks`
// supplies the cancel flag and progress (summed over chunks, called with a lock held); its clamped and scenes members
// are ignored (the output has them). The lowest-numbered chunk's failure that is not a cancel wins; OVT_E_CANCELLED
// when the job was cancelled.
[[nodiscard]] Result<ChunkedOutput> score_chunked(const ChunkedInput& in, const std::vector<ChunkRange>& chunks,
                                                  const std::vector<ScoredMetric>& metrics,
                                                  const ScoreCallbacks& callbacks);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_CHUNKED_SCORING_H
