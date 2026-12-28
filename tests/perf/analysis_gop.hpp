// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Shared body of the plugin GOP analysis benchmarks bench_analysis_aom_gop60_1080p and
// bench_analysis_ffmpeg_gop60_1080p (chapter 14 §14.9.3, issue #1822). One iteration is what the GUI does on a cold
// scrub to the end of a GOP: a fresh ovt_Analysis handle (no cache) on a stream whose index is built, asking for the
// FrameAnalysis of decode index 59 with the Reconstruction plane, so the host creates a decoder at the RAP (decode
// index 0), pushes all 60 pictures and post-processes the target (chapter 07 §7.5.3). It goes through the public
// analysis C API, the way `ovt analyze` and the app do; bench_analysis_de265_gop60_1080p drives the host's Session
// directly because its H.265 index was built by hand. Opening the file, the container and the stream and building
// the index are not timed. The default disk cache is switched off (ovt_cache_set_enabled(0), §7.5.5): with it on, only
// the first iteration would analyse and the rest would be cache hits (the Mini measured 21 ms instead of ~5 s for aom,
// #1822). Every iteration checks that the cache is still off and fails the benchmark otherwise; bench_analysis_de265
// builds its Session without a cache. The plugin is named explicitly (a stream may have another default) and the plugin
// directory is the build's, set as OVT_PLUGIN_PATH before the first analysis call (the registry is built once).
//
// The time is wall-clock (`real_time`): the plugins decode on worker threads. Iterations are fixed (the run name then
// carries `/iterations:N`, which tools/perf_compare.py strips) instead of UseRealTime(), whose `/real_time` suffix
// would no longer match the budget row's name. Input: corpus entry `syn_av1_gop60_1080p` or `syn_h264_gop60_1080p`
// (recipe 26), its primary file (an MP4), from $OVT_CORPORA_DIR (default build/corpora). A missing entry skips the
// row; OVT_REQUIRE_CORPORA=1 makes it an error.

#ifndef OVT_TESTS_PERF_ANALYSIS_GOP_HPP
#define OVT_TESTS_PERF_ANALYSIS_GOP_HPP

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/mp4_stand_in.hpp"
#include "ovt/analysis.h"
#include "ovt/cache.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"
#include "ovt_perf.hpp"

namespace ovt::perf::analysis {

constexpr int kTarget = 59;          // last picture of the first 60-picture GOP
constexpr uint32_t kReconMask = 1U;  // ovt.fb.PlaneStage.Reconstruction

// An opened stream of a corpus file with its index built.
class Input {
 public:
  Input() = default;
  Input(const Input&) = delete;
  Input& operator=(const Input&) = delete;
  ~Input() {
    release(index_);
    ovt_stream_close(stream_);
    ovt_container_close(container_);
    ovt_file_close(file_);
  }
  // "" on success, else why not.
  std::string open(const std::string& path) {
    if (ovt_file_open(path.c_str(), &file_) != OVT_OK || ovt_container_open(file_, &container_) != OVT_OK ||
        ovt_stream_open(container_, 0, &stream_) != OVT_OK) {
      return "cannot open " + path + " as a stream";
    }
    if (ovt_stream_build_index(stream_, nullptr, &index_) != OVT_OK || index_.data == nullptr) {
      return "ovt_stream_build_index failed on " + path;
    }
    const auto* root = flatbuffers::GetRoot<ovt::fb::StreamIndex>(index_.data);
    if (root->frames() == nullptr || root->frames()->size() <= static_cast<uint32_t>(kTarget) ||
        !root->frames()->Get(0)->is_rap()) {
      return path + ": needs a RAP at decode index 0 and at least 60 pictures";
    }
    return "";
  }
  [[nodiscard]] ovt_Stream* stream() const { return stream_; }

  // ovt_buffer_free() lives in the shared ovt_core library, which these benchmarks do not link next to the module
  // objects (two copies of the core in one binary); a buffer from the C API is a new[] (core/src/api/buffer.cpp), as
  // bench_index releases its own.
  static void release(ovt_Buffer& buf) {
    const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
    buf = ovt_Buffer{nullptr, 0};
  }

 private:
  ovt_File* file_ = nullptr;
  ovt_Container* container_ = nullptr;
  ovt_Stream* stream_ = nullptr;
  ovt_Buffer index_{nullptr, 0};
};

// One cold GOP analysis per iteration with plugin `plugin_id`.
inline void run_gop(benchmark::State& state, std::string_view corpus_id, const char* plugin_id) {
  const std::optional<std::string> path = ovt::perf::mp4::corpus_path(corpus_id);
  if (!path) {
    if (ovt::perf::mp4::require_corpora()) {
      state.SkipWithError(
          ("corpus entry " + std::string(corpus_id) + " not fetched and OVT_REQUIRE_CORPORA=1").c_str());
    } else {
      state.SkipWithError(("corpus entry " + std::string(corpus_id) + " not fetched").c_str());
    }
    return;
  }
  Input input;
  if (const std::string why = input.open(*path); !why.empty()) {
    state.SkipWithError(why.c_str());
    return;
  }
  for (auto _ : state) {
    if (ovt_cache_enabled() != 0) {  // a timed iteration could be a cache hit: no number is better than a wrong one
      state.SkipWithError("the default analysis cache is on: the iteration may be a cache hit");
      return;
    }
    ovt_Analysis* analysis = nullptr;
    ovt_Buffer out{nullptr, 0};
    ovt_status st = ovt_analysis_open(input.stream(), plugin_id, &analysis);
    if (st == OVT_OK) {
      st = ovt_analysis_frame(analysis, kTarget, kReconMask, nullptr, &out);
    }
    benchmark::DoNotOptimize(out.data);
    Input::release(out);
    ovt_analysis_close(analysis);
    if (st != OVT_OK) {
      state.SkipWithError(("analysis of frame 59 failed with status " + std::to_string(static_cast<int>(st))).c_str());
      return;
    }
  }
  state.SetLabel(std::string(corpus_id));
  state.counters["frames"] = kTarget + 1;
}

inline int iterations() {
  return std::max(1, static_cast<int>(ovt::perf::min_time_seconds()));
}

// Registers `name` (the budget row) and runs the benchmarks. `plugin_dir` becomes OVT_PLUGIN_PATH.
inline int main_for(int argc, char** argv, const char* name, const char* plugin_dir, std::string_view corpus_id,
                    const char* plugin_id) {
  // The analysis registry reads the path on its first use; the bench's own plugin build is what is measured.
  ::setenv("OVT_PLUGIN_PATH", plugin_dir, 1);  // NOLINT(concurrency-mt-unsafe): before any thread starts
  ovt_cache_set_enabled(0);                    // no cache hits in the timed iterations (see the header comment)
  benchmark::RegisterBenchmark(name,
                               [corpus_id, plugin_id](benchmark::State& st) { run_gop(st, corpus_id, plugin_id); })
      ->Unit(benchmark::kMillisecond)
      ->Iterations(iterations())
      ->Repetitions(ovt::perf::repetitions())
      ->ReportAggregatesOnly(true);
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}

}  // namespace ovt::perf::analysis

#endif  // OVT_TESTS_PERF_ANALYSIS_GOP_HPP
