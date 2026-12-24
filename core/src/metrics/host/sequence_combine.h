// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// What the chunked Scoring needs to know per metric (chapter 9 §9.2.3 Parallelism; WI-3.321c): the chunk overlap of
// the in-tree ids, and the sequence scores the host makes from the per-frame values, so that a job gives the same
// result for every `threads`. Internal header of the metrics module.

#ifndef OVT_SRC_METRICS_HOST_SEQUENCE_COMBINE_H
#define OVT_SRC_METRICS_HOST_SEQUENCE_COMBINE_H

#include <cstdint>
#include <memory>
#include <optional>

#include "metrics/host/score_loop.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

struct MetricPlugin;

// The frames a chunk of `plugin` scores beyond its kept range. std::nullopt when the host does not know them (a
// loaded plugin: its descriptor cannot declare them), so the metric must not be chunked.
struct ChunkOverlap {
  uint32_t lookbehind = 0;
  uint32_t lookahead = 0;
};
[[nodiscard]] std::optional<ChunkOverlap> chunk_overlap(const MetricPlugin& plugin);

// The sequence score of an in-tree id with one (psnr, identity, si_ti), made from `m.frames` in pair order exactly as
// the kernel's finish() makes it over one unchunked run; nullptr for an id without one or with no frame.
[[nodiscard]] std::unique_ptr<ovt::fb::FrameScoreT> combine_sequence(const ScoredMetric& m);

// True when combine_sequence() owns the id's sequence score (the in-tree ids; the plugin's own is then ignored).
[[nodiscard]] bool host_combines(const MetricPlugin& plugin);

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_SEQUENCE_COMBINE_H
