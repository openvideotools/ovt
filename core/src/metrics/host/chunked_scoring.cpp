// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The chunked, parallel Scoring (see chunked_scoring.h).

#include "metrics/host/chunked_scoring.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

#include "metrics/host/job_maps.h"
#include "metrics/host/scene_feed.h"
#include "metrics/kernels/diag_sink.h"
#include "metrics/kernels/map_sink.h"

namespace ovt::metrics {
namespace {

// What one chunk produced, kept for the merge.
struct ChunkResult {
  ovt_status status = OVT_OK;
  std::string message;
  std::vector<ScoredMetric> metrics;
  std::optional<NormalizationPipeline> pipeline;
  ClampCounts clamped;
  std::unique_ptr<FrameSource> own_ref;  // the decoder pair of a chunk after the first
  std::unique_ptr<FrameSource> own_dist;
  std::unique_ptr<SceneFeed> scenes;
};

// The scene index of pair position `at`: the reference display index, the distorted one without a reference.
int64_t scene_index(const ScoreInput& base, uint32_t at) {
  return base.ref != nullptr ? base.pairs[at].first : base.pairs[at].second;
}

class ChunkRunner {
 public:
  ChunkRunner(const ChunkedInput& in, const std::vector<ChunkRange>& chunks, const std::vector<ScoredMetric>& metrics,
              const ScoreCallbacks& callbacks)
      : in_(in), chunks_(chunks), metrics_(metrics), callbacks_(callbacks), results_(chunks.size()) {
    for (const ChunkRange& c : chunks) {
      total_ += c.end - c.begin;
    }
  }

  void run() {
    unsigned workers = in_.threads > 0 ? static_cast<unsigned>(in_.threads) : std::thread::hardware_concurrency();
    workers = std::clamp<unsigned>(workers, 1U, static_cast<unsigned>(chunks_.size()));
    if (workers == 1) {
      work();
      return;
    }
    // The kernels' sinks are per thread (#1457): each worker scores into the sinks of the thread that runs the job.
    MapSink* const maps = map_sink();
    DiagSink* const diags = diag_sink();
    std::vector<std::thread> pool;
    pool.reserve(workers);
    for (unsigned w = 0; w < workers; ++w) {
      pool.emplace_back([this, maps, diags] {
        const ScopedMapSink map_scope(maps);
        const ScopedDiagSink diag_scope(diags);
        work();
      });
    }
    for (std::thread& t : pool) {
      t.join();
    }
  }

  std::vector<ChunkResult>& results() noexcept { return results_; }

 private:
  void work() {
    for (size_t k = next_.fetch_add(1); k < chunks_.size(); k = next_.fetch_add(1)) {
      run_chunk(k);
      if (results_[k].status != OVT_OK) {
        stop_.store(true);
      }
    }
  }

  [[nodiscard]] bool cancelled() const { return stop_.load() || (callbacks_.cancelled && callbacks_.cancelled()); }

  void run_chunk(size_t k) {
    ChunkResult& out = results_[k];
    const ChunkRange& c = chunks_[k];
    ScoreInput chunk;
    chunk.ref = in_.base.ref;
    chunk.dist = in_.base.dist;
    if (k != 0) {
      auto opened = in_.open_sources();
      if (!opened) {
        out.status = opened.status();
        out.message = opened.message();
        return;
      }
      out.own_ref = std::move(opened.value().first);
      out.own_dist = std::move(opened.value().second);
      chunk.ref = out.own_ref.get();
      chunk.dist = out.own_dist.get();
    }
    chunk.config = in_.base.config;
    chunk.map_keys = in_.base.map_keys;
    chunk.pairs.assign(in_.base.pairs.begin() + c.score_begin, in_.base.pairs.begin() + c.score_end);
    chunk.kept_begin = c.begin - c.score_begin;
    chunk.kept_end = c.end - c.score_begin;
    // The scene detector of a later chunk starts two frames before its first new frame (a cut score needs the
    // previous frame's mafd) and keeps the cuts from that frame on (§9.8.2 over the whole stream).
    int64_t warmup = -1;
    uint32_t keep_from = 0;
    if (k != 0) {
      const int64_t prev_last = scene_index(in_.base, c.begin - 1);
      warmup = std::max<int64_t>(0, prev_last - 1);
      keep_from = static_cast<uint32_t>(prev_last + 1);
    }
    FrameSource& scene_src = chunk.ref != nullptr ? *chunk.ref : *chunk.dist;
    out.scenes = std::make_unique<SceneFeed>(scene_src, chunk.config.honour_container_crop, in_.scene_threshold, warmup,
                                             keep_from);
    for (const ScoredMetric& m : metrics_) {
      ScoredMetric copy;
      copy.plugin = m.plugin;
      copy.options_json = m.options_json;
      out.metrics.push_back(std::move(copy));
    }
    ScoreCallbacks cb;
    cb.cancelled = [this] { return cancelled(); };
    cb.progress = [this](uint32_t, uint32_t) {
      const std::scoped_lock lock(progress_mu_);
      ++done_;
      if (callbacks_.progress) {
        callbacks_.progress(done_, total_);
      }
    };
    cb.clamped = &out.clamped;
    cb.scenes = out.scenes.get();
    Result<std::optional<NormalizationPipeline>> r = score_pairs(chunk, out.metrics, cb);
    if (!r) {
      out.status = r.status();
      out.message = r.message();
      return;
    }
    out.pipeline = std::move(r.value());
  }

  const ChunkedInput& in_;
  const std::vector<ChunkRange>& chunks_;
  const std::vector<ScoredMetric>& metrics_;
  const ScoreCallbacks& callbacks_;
  std::vector<ChunkResult> results_;
  std::atomic<size_t> next_{0};
  std::atomic<bool> stop_{false};
  std::mutex progress_mu_;
  uint32_t done_ = 0;
  uint32_t total_ = 0;
};

// The kept frames of every chunk, in chunk order (each chunk's are in pair order already).
void merge_metrics(const std::vector<ChunkRange>& chunks, std::vector<ChunkResult>& results,
                   std::vector<ScoredMetric>& merged) {
  for (size_t k = 0; k < results.size(); ++k) {
    const ChunkRange& c = chunks[k];
    for (size_t m = 0; m < merged.size(); ++m) {
      ScoredMetric& from = results[k].metrics[m];
      ScoredMetric& to = merged[m];
      if (k == 0) {
        to.bit_depth = from.bit_depth;
        to.planes = from.planes;
        to.sequence = chunks.size() == 1 ? std::move(from.sequence) : nullptr;
        to.engine = std::move(from.engine);
      }
      for (size_t f = 0; f < from.frames.size(); ++f) {
        const uint32_t at = from.pair_of[f] + c.score_begin;
        if (at >= c.begin && at < c.end) {
          to.frames.push_back(std::move(from.frames[f]));
          to.pair_of.push_back(at);
        }
      }
    }
  }
}

}  // namespace

std::vector<ChunkRange> plan_chunks(uint32_t pairs, ChunkOverlap overlap, bool single) {
  std::vector<ChunkRange> out;
  if (pairs == 0) {
    return out;
  }
  const uint32_t n = single ? 1 : (pairs + kChunkPairs - 1) / kChunkPairs;
  for (uint32_t k = 0; k < n; ++k) {
    ChunkRange c;
    c.begin = k * kChunkPairs;
    c.end = k + 1 == n ? pairs : (k + 1) * kChunkPairs;
    c.score_begin = c.begin - std::min(c.begin, overlap.lookbehind);
    c.score_end = std::min(pairs, c.end + overlap.lookahead);
    out.push_back(c);
  }
  return out;
}

Result<ChunkedOutput> score_chunked(const ChunkedInput& in, const std::vector<ChunkRange>& chunks,
                                    const std::vector<ScoredMetric>& metrics, const ScoreCallbacks& callbacks) {
  ChunkedOutput out;
  out.chunks = static_cast<uint32_t>(chunks.size());
  for (const ScoredMetric& m : metrics) {
    ScoredMetric copy;
    copy.plugin = m.plugin;
    copy.options_json = m.options_json;
    out.metrics.push_back(std::move(copy));
  }
  if (chunks.empty()) {
    return Result<ChunkedOutput>::ok(std::move(out));
  }
  ChunkRunner runner(in, chunks, metrics, callbacks);
  runner.run();
  std::vector<ChunkResult>& results = runner.results();
  bool any_cancel = false;
  for (const ChunkResult& r : results) {
    if (r.status == OVT_E_CANCELLED) {
      any_cancel = true;
    } else if (r.status != OVT_OK) {
      return Result<ChunkedOutput>::error(r.status, r.message);
    }
  }
  if (any_cancel) {
    return Result<ChunkedOutput>::error(OVT_E_CANCELLED, "cancelled");
  }
  merge_metrics(chunks, results, out.metrics);
  std::vector<const SceneFeed*> feeds;
  for (const ChunkResult& r : results) {
    out.clamped.ref += r.clamped.ref;
    out.clamped.dist += r.clamped.dist;
    feeds.push_back(r.scenes.get());
  }
  out.scenes = SceneFeed::segments(feeds);
  out.pipeline = std::move(results.front().pipeline);
  return Result<ChunkedOutput>::ok(std::move(out));
}

}  // namespace ovt::metrics
