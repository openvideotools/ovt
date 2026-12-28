// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_metrics: the metric rows of chapter 14 §14.9.3 (WI-3.590 adds the PSNR/SSIM rows):
//
//   bench_metrics_psnr_1080p       psnr, one thread                     counter fps_1_thread          (>= 600 on M1)
//   bench_metrics_psnr_ssim_1080p  psnr + ssim, four threads             counter fps_4_threads         (>= 200 on M1)
//   bench_metrics_maps             psnr + ssim with 16x16 maps vs none   counter overhead_ms_per_frame (<= 1.5 on M1)
//   bench_metrics_normalize_1080p_pq  normalisation of a 10-bit PQ pair to LinearLight   counter fps
//                                     (>= 21 pairs/s on the M4 Mini, #1670, #1737)
//   bench_metrics_normalize_1080p_hlg, _srgb, _bt1886  the same pair through the HLG, sRGB and BT.1886 EOTFs
//                                     (no budget, #1767)
//   bench_metrics_align            temporal alignment search over +-60 frames   real time (<= 500 ms on M1)
//
// The normalize_1080p_pq and align rows are WI-3.592's (the hlg, srgb and bt1886 rows are #1767's and use synthetic
// pictures only). The pq and align rows use the WI's input when the corpus cache has it and say in the label which
// input ran: bench_metrics_normalize_1080p_pq the first decoded picture of syn_h265_main10_pq_hdr.mp4,
// bench_metrics_align the signatures of syn_align_drop7 (Y4M reference and the .264). Without the corpus, a
// deterministic 1080p 10-bit PQ pair and 180 precomputed 1080p luma signatures stand in. The signature computation is
// set-up, not the measured search: the row is "alignment search over signatures".
//
// Input: the first 60 pictures of syn_metrics_1080p_pair (chapter 14 §14.3.3 recipe 25) from the corpus cache
// ($OVT_CORPORA_DIR, default build/corpora): syn_metrics_1080p_ref.y4m and the decoded distorted stream
// syn_metrics_1080p_dist.y4m. Until the fetcher writes the decoded file, a deterministic 1080p 8-bit 4:2:0 pair
// (gradient plus noise) of the same size stands in; PSNR and SSIM cost does not depend on the content, and the
// benchmark label says which input ran. The kernels are driven through their ovt_metric_v1 tables, the way the
// metric job calls them; four threads score disjoint frames with one instance pair each (frame parallelism, chapter 9
// §9.2.3), since MetricJob cannot decode yet.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "metrics/align/signature.h"
#include "metrics/align/temporal.h"
#include "metrics/host/coded_frame_source.h"
#include "metrics/host/frame_source.h"
#include "metrics/host/metric_job.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/kernels/ssim_metric.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"
#include "ovt_perf.hpp"

namespace {

constexpr uint32_t kWidth = 1920;
constexpr uint32_t kHeight = 1080;
constexpr size_t kFrames = 60;
constexpr int kThreads = 4;

// One 8-bit 4:2:0 picture.
struct Picture {
  std::array<std::vector<uint8_t>, 3> buf;
  ovt_MetricPlanes planes{};
  Picture() {
    planes.struct_size = sizeof(ovt_MetricPlanes);
    planes.planes = 3;
    planes.bit_depth = 8;
    planes.sample_bytes = 1;
    planes.sample_format = OVT_METRIC_SAMPLE_UINT;
    planes.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
    for (size_t p = 0; p < 3; ++p) {
      const uint32_t w = p == 0 ? kWidth : kWidth / 2;
      const uint32_t h = p == 0 ? kHeight : kHeight / 2;
      buf.at(p).assign(static_cast<size_t>(w) * h, 0);
      planes.data[p] = buf.at(p).data();
      planes.stride_bytes[p] = static_cast<int32_t>(w);
      planes.width[p] = w;
      planes.height[p] = h;
    }
  }
};

struct Pair {
  std::vector<std::unique_ptr<Picture>> ref;
  std::vector<std::unique_ptr<Picture>> dist;
  std::string label;
};

// The pictures of a 1920x1080 8-bit 4:2:0 Y4M file, at most kFrames; empty when the file is absent or differs.
std::vector<std::unique_ptr<Picture>> read_y4m(const std::filesystem::path& path) {
  std::vector<std::unique_ptr<Picture>> out;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  if (!in || !std::getline(in, line) || line.find(" W1920 ") == std::string::npos ||
      line.find(" H1080") == std::string::npos || line.find("C420p1") != std::string::npos) {
    return out;
  }
  while (out.size() < kFrames && std::getline(in, line) && line.rfind("FRAME", 0) == 0) {
    auto pic = std::make_unique<Picture>();
    for (auto& plane : pic->buf) {
      in.read(reinterpret_cast<char*>(plane.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
              static_cast<std::streamsize>(plane.size()));
    }
    if (!in) {
      break;
    }
    out.push_back(std::move(pic));
  }
  return out;
}

// Gradient plus xorshift64 noise; `noise` = 0 for the reference.
std::unique_ptr<Picture> synthetic(size_t frame, uint32_t noise) {
  auto pic = std::make_unique<Picture>();
  uint64_t s = 0x9E3779B97F4A7C15ULL + frame;
  for (size_t p = 0; p < 3; ++p) {
    auto& b = pic->buf.at(p);
    const uint32_t w = pic->planes.width[p];
    for (size_t i = 0; i < b.size(); ++i) {
      s ^= s << 13U;
      s ^= s >> 7U;
      s ^= s << 17U;
      const auto x = static_cast<uint32_t>(i % w);
      const auto y = static_cast<uint32_t>(i / w);
      const uint32_t v = ((x + y + static_cast<uint32_t>(frame * 4)) & 0xFFU) + static_cast<uint32_t>(s % (noise + 1U));
      b[i] = static_cast<uint8_t>(std::min(v, 255U));
    }
  }
  return pic;
}

const Pair& pair() {
  static const Pair p = [] {
    Pair out;
    const char* env = std::getenv("OVT_CORPORA_DIR");  // NOLINT(concurrency-mt-unsafe): read before threads start
    const std::filesystem::path dir =
        std::filesystem::path(env != nullptr && *env != '\0' ? env : "build/corpora") / "syn_metrics_1080p_pair";
    out.ref = read_y4m(dir / "syn_metrics_1080p_ref.y4m");
    out.dist = read_y4m(dir / "syn_metrics_1080p_dist.y4m");
    if (!out.ref.empty() && out.ref.size() == out.dist.size()) {
      out.label = "syn_metrics_1080p_pair";
      return out;
    }
    out.ref.clear();
    out.dist.clear();
    for (size_t f = 0; f < kFrames; ++f) {
      out.ref.push_back(synthetic(f, 0));
      out.dist.push_back(synthetic(f, 24));
    }
    out.label = "synthetic 1080p (syn_metrics_1080p_pair not in the corpus cache)";
    return out;
  }();
  return p;
}

// One metric instance.
class Metric {
 public:
  Metric(const ovt_MetricApi* api, const char* options) : api_(api) {
    if (api_->create(options, &m_) != OVT_OK) {
      std::abort();
    }
  }
  Metric(const Metric&) = delete;
  Metric& operator=(const Metric&) = delete;
  Metric(Metric&&) = delete;
  Metric& operator=(Metric&&) = delete;
  ~Metric() { api_->destroy(m_); }
  void score(const Picture& r, const Picture& d, int32_t frame) const {
    ovt_Buffer out{};
    if (api_->score(m_, &r.planes, &d.planes, ovt_FrameId{frame, frame}, &out) != OVT_OK) {
      std::abort();
    }
    benchmark::DoNotOptimize(out.data);
  }

 private:
  const ovt_MetricApi* api_;
  ovt_Metric* m_ = nullptr;
};

// A sink that keeps nothing: the cost measured is computing and encoding the maps, not storing them.
class DiscardSink final : public ovt::metrics::MapSink {
 public:
  void put(const std::string& /*blob_id*/, std::vector<uint8_t> ovtmap) override { benchmark::DoNotOptimize(ovtmap); }
};

// psnr on one thread, every frame of the pair per iteration.
void bench_metrics_psnr_1080p(benchmark::State& state) {
  const Pair& in = pair();
  const Metric psnr(ovt::metrics::psnr_metric_api(), "{}");
  int64_t frames = 0;
  for (auto _ : state) {
    for (size_t f = 0; f < in.ref.size(); ++f) {
      psnr.score(*in.ref[f], *in.dist[f], static_cast<int32_t>(f));
    }
    frames += static_cast<int64_t>(in.ref.size());
  }
  state.counters["fps_1_thread"] = benchmark::Counter(static_cast<double>(frames), benchmark::Counter::kIsRate);
  state.SetLabel(in.label);
}
OVT_BENCHMARK(bench_metrics_psnr_1080p)->UseRealTime();

// psnr + ssim (defaults: all planes for psnr, luma Gaussian SSIM with libvmaf's border) on four threads, each scoring
// every fourth frame with its own instances.
void bench_metrics_psnr_ssim_1080p(benchmark::State& state) {
  const Pair& in = pair();
  int64_t frames = 0;
  for (auto _ : state) {
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      workers.emplace_back([&in, t] {
        const Metric psnr(ovt::metrics::psnr_metric_api(), "{}");
        const Metric ssim(ovt::metrics::ssim_metric_api(), "{}");
        for (size_t f = static_cast<size_t>(t); f < in.ref.size(); f += kThreads) {
          psnr.score(*in.ref[f], *in.dist[f], static_cast<int32_t>(f));
          ssim.score(*in.ref[f], *in.dist[f], static_cast<int32_t>(f));
        }
      });
    }
    for (auto& w : workers) {
      w.join();
    }
    frames += static_cast<int64_t>(in.ref.size());
  }
  state.counters["fps_4_threads"] = benchmark::Counter(static_cast<double>(frames), benchmark::Counter::kIsRate);
  state.SetLabel(in.label);
}
OVT_BENCHMARK(bench_metrics_psnr_ssim_1080p)->UseRealTime();

// The extra time per frame of psnr + ssim with map_block 16 (maps on Y for ssim, Y/U/V for psnr) over the same
// metrics without maps, one thread.
void bench_metrics_maps(benchmark::State& state) {
  const Pair& in = pair();
  DiscardSink sink;
  const Metric psnr(ovt::metrics::psnr_metric_api(), "{}");
  const Metric ssim(ovt::metrics::ssim_metric_api(), "{}");
  const Metric psnr_map(ovt::metrics::psnr_metric_api(), R"({"map_block":16})");
  const Metric ssim_map(ovt::metrics::ssim_metric_api(), R"({"map_block":16})");
  ovt::metrics::set_map_sink(&sink);
  double overhead_ms = 0.0;
  int64_t frames = 0;
  for (auto _ : state) {
    for (size_t f = 0; f < in.ref.size(); ++f) {
      const auto f32 = static_cast<int32_t>(f);
      const auto t0 = std::chrono::steady_clock::now();
      psnr.score(*in.ref[f], *in.dist[f], f32);
      ssim.score(*in.ref[f], *in.dist[f], f32);
      const auto t1 = std::chrono::steady_clock::now();
      psnr_map.score(*in.ref[f], *in.dist[f], f32);
      ssim_map.score(*in.ref[f], *in.dist[f], f32);
      const auto t2 = std::chrono::steady_clock::now();
      overhead_ms += std::chrono::duration<double, std::milli>((t2 - t1) - (t1 - t0)).count();
    }
    frames += static_cast<int64_t>(in.ref.size());
  }
  ovt::metrics::set_map_sink(nullptr);
  state.counters["overhead_ms_per_frame"] = frames > 0 ? overhead_ms / static_cast<double>(frames) : 0.0;
  state.SetLabel(in.label);
}
OVT_BENCHMARK(bench_metrics_maps)->UseRealTime();

// The normalisation stage on a 1920x1080 10-bit 4:2:0 BT.2020 PQ pair into LinearLight (chroma to 4:4:4 by zimg, then
// the PQ EOTF kernel): the work of step 7 for one frame pair, graph cached across frames as in a job.
struct PqPicture {
  std::array<std::vector<uint16_t>, 3> buf;
  ovt::metrics::PictureView view;
  explicit PqPicture(uint32_t noise, uint8_t transfer = 16, uint8_t primaries = 9, uint8_t matrix = 9) {
    view.width = kWidth;
    view.height = kHeight;
    view.chroma_format = 1;
    view.bit_depth = 10;
    view.sample_bytes = 2;
    view.color.struct_size = sizeof(ovt_ColorDescription);
    view.color.primaries = primaries;
    view.color.transfer = transfer;
    view.color.matrix = matrix;
    uint64_t s = 0x9E3779B97F4A7C15ULL + noise;
    for (uint8_t p = 0; p < 3; ++p) {
      const uint32_t w = p == 0 ? kWidth : kWidth / 2;
      const uint32_t h = p == 0 ? kHeight : kHeight / 2;
      buf.at(p).resize(static_cast<size_t>(w) * h);
      for (size_t i = 0; i < buf.at(p).size(); ++i) {
        s ^= s << 13U;
        s ^= s >> 7U;
        s ^= s << 17U;
        const auto x = static_cast<uint32_t>(i % w);
        const uint32_t v = p == 0 ? 64U + ((x * 600U / w) + static_cast<uint32_t>(s % (noise + 1U)))
                                  : 480U + static_cast<uint32_t>(s % 64U);
        buf.at(p)[i] = static_cast<uint16_t>(v);
      }
      view.data.at(p) =
          reinterpret_cast<const uint8_t*>(buf.at(p).data());  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
      view.stride.at(p) = static_cast<ptrdiff_t>(w) * 2;
      view.plane_w.at(p) = w;
      view.plane_h.at(p) = h;
    }
  }
};

std::filesystem::path corpus_entry(const char* id) {
  const char* env = std::getenv("OVT_CORPORA_DIR");  // NOLINT(concurrency-mt-unsafe): read before threads start
  return std::filesystem::path(env != nullptr && *env != '\0' ? env : "build/corpora") / id;
}

// The stream and display model of one normalisation benchmark; `corpus` is the corpus entry whose first decoded picture
// replaces the stand-in ("" = none).
struct NormalizeCase {
  uint8_t transfer;
  uint8_t primaries;
  uint8_t matrix;
  const char* preset;
  const char* corpus;
  const char* stand_in;
};

void run_normalize_bench(benchmark::State& state, const NormalizeCase& c) {
  std::string label = c.stand_in;
  std::unique_ptr<ovt::metrics::FrameSource> source;
  ovt::metrics::SourcePicture decoded;
  const std::filesystem::path file = corpus_entry(c.corpus) / (std::string(c.corpus) + ".mp4");
  if (*c.corpus != '\0' && std::filesystem::exists(file)) {
    auto opened = ovt::metrics::open_coded_frame_source(file.string(), -1, nullptr);
    if (opened.has_value()) {
      source = std::move(opened.value());
      auto pic = source->picture(0);
      if (pic.has_value()) {
        decoded = std::move(pic.value());
        label = c.corpus;
      } else {
        source.reset();
      }
    }
  }
  const PqPicture stand_in_ref(0, c.transfer, c.primaries, c.matrix);
  const PqPicture stand_in_dist(12, c.transfer, c.primaries, c.matrix);
  const ovt::metrics::PictureView& ref_view = source ? decoded.view : stand_in_ref.view;
  const ovt::metrics::PictureView& dist_view = source ? decoded.view : stand_in_dist.view;
  struct Views {
    const ovt::metrics::PictureView& ref;
    const ovt::metrics::PictureView& dist;
  } const views{ref_view, dist_view};
  auto resolved =
      ovt::metrics::resolve_normalization_config(std::string(R"({"display_model":{"preset":")") + c.preset + R"("}})");
  auto cfg = ovt::metrics::normalize_config_from_json(resolved.value());
  cfg.value().domains = 1U << OVT_METRIC_DOMAIN_LINEAR_LIGHT;
  auto pipe = ovt::metrics::NormalizationPipeline::create(cfg.value(), views.ref, views.dist);
  if (!pipe.has_value()) {
    state.SkipWithError("the normalisation pipeline could not be created");
    return;
  }
  ovt::metrics::NormalizedFrame r;
  ovt::metrics::NormalizedFrame d;
  constexpr int64_t kPerIteration = 10;
  int64_t frames = 0;
  for (auto _ : state) {  // NOLINT(clang-analyzer-deadcode.DeadStores)
    for (int64_t i = 0; i < kPerIteration; ++i) {
      if (!pipe.value().normalize_pair(views.ref, views.dist, r, d, OVT_METRIC_DOMAIN_LINEAR_LIGHT).has_value()) {
        state.SkipWithError("normalize_pair failed");
        return;
      }
      const uint8_t* plane0 = d.planes().data[0];
      benchmark::DoNotOptimize(plane0);
    }
    frames += kPerIteration;
  }
  state.counters["fps"] = benchmark::Counter(static_cast<double>(frames), benchmark::Counter::kIsRate);
  state.SetLabel(label);
}

void bench_metrics_normalize_1080p_pq(benchmark::State& state) {
  // The WI's input: the first decoded picture of syn_h265_main10_pq_hdr (1080p 10-bit PQ), else the stand-in.
  run_normalize_bench(state, {16, 9, 9, "pq_1000", "syn_h265_main10_pq_hdr",
                              "synthetic 1080p 10-bit PQ (syn_h265_main10_pq_hdr not in the corpus cache)"});
}
OVT_BENCHMARK(bench_metrics_normalize_1080p_pq)->UseRealTime();

// The same pair through the HLG and the BT.1886 (SDR BT.709) EOTFs; synthetic pictures only, no budget (#1767).
void bench_metrics_normalize_1080p_hlg(benchmark::State& state) {
  run_normalize_bench(state, {18, 9, 9, "hlg_1000", "", "synthetic 1080p 10-bit HLG"});
}
OVT_BENCHMARK(bench_metrics_normalize_1080p_hlg)->UseRealTime();

// sRGB (transfer 13) takes its peak and black level from the bt1886_100 preset.
void bench_metrics_normalize_1080p_srgb(benchmark::State& state) {
  run_normalize_bench(state, {13, 1, 1, "bt1886_100", "", "synthetic 1080p 10-bit sRGB SDR"});
}
OVT_BENCHMARK(bench_metrics_normalize_1080p_srgb)->UseRealTime();

void bench_metrics_normalize_1080p_bt1886(benchmark::State& state) {
  run_normalize_bench(state, {1, 1, 1, "bt1886_100", "", "synthetic 1080p 10-bit BT.709 SDR"});
}
OVT_BENCHMARK(bench_metrics_normalize_1080p_bt1886)->UseRealTime();

// Temporal alignment (chapter 9 §9.3.1): 120 reference and 60 distorted 1080p luma signatures, the distorted stream
// starting 7 frames in, searched over +-60 frames with the 60-frame probe window.
void bench_metrics_align(benchmark::State& state) {
  using namespace ovt::metrics::align;  // NOLINT(google-build-using-namespace)
  constexpr uint32_t kRef = 120;
  constexpr uint32_t kDist = 60;
  constexpr uint32_t kDrop = 7;
  auto signature_of = [](uint32_t id) {
    std::vector<uint8_t> plane(static_cast<size_t>(kWidth) * kHeight);
    uint64_t s = 0x9E3779B97F4A7C15ULL * (id + 1U);
    for (uint8_t& v : plane) {
      s ^= s << 13U;
      s ^= s >> 7U;
      s ^= s << 17U;
      v = static_cast<uint8_t>(s >> 56U);
    }
    return compute_signature(plane.data(), kWidth, kWidth, kHeight, 1).value();
  };
  std::vector<Signature> ref_sigs;
  std::vector<Signature> dist_sigs;
  std::string label = "synthetic 1080p signatures (syn_align_drop7 not in the corpus cache)";
  // The WI's input when the corpus cache has it: syn_align_drop7 (Y4M reference, 7 leading frames dropped in the .264).
  auto signatures_of = [](const std::string& path, std::vector<Signature>& out) {
    auto src = ovt::metrics::open_frame_source(path, -1, "", nullptr);
    if (!src.has_value()) {
      return false;
    }
    for (uint64_t i = 0; i < src.value()->info().frame_count; ++i) {
      auto pic = src.value()->picture(i);
      auto sig = pic.has_value() ? compute_signature(pic.value().view) : ovt::Result<Signature>::error(OVT_E_IO, "");
      if (!sig.has_value()) {
        return false;
      }
      out.push_back(sig.value());
    }
    return !out.empty();
  };
  const std::filesystem::path dir = corpus_entry("syn_align_drop7");
  if (signatures_of((dir / "syn_align_drop7_ref.y4m").string(), ref_sigs) &&
      signatures_of((dir / "syn_align_drop7.264").string(), dist_sigs)) {
    label = "syn_align_drop7";
  } else {
    ref_sigs.clear();
    dist_sigs.clear();
    ref_sigs.reserve(kRef);
    dist_sigs.reserve(kDist);
    for (uint32_t i = 0; i < kRef; ++i) {
      ref_sigs.push_back(signature_of(i));
    }
    for (uint32_t i = 0; i < kDist; ++i) {
      dist_sigs.push_back(signature_of(i + kDrop));
    }
  }
  auto source_of = [](const std::vector<Signature>& sigs) {
    SignatureSource src;
    src.count = static_cast<uint32_t>(sigs.size());
    src.get = [&sigs](uint32_t i) { return ovt::Result<Signature>::ok(sigs[i]); };
    return src;
  };
  TemporalConfig cfg;
  cfg.search_frames = 60;
  cfg.probe_frames = static_cast<int>(dist_sigs.size());
  for (auto _ : state) {  // NOLINT(clang-analyzer-deadcode.DeadStores)
    ovt::metrics::AlignmentReport report;
    std::vector<AlignDiagnostic> diag;
    const TemporalInputs in{source_of(ref_sigs), source_of(dist_sigs), {}};
    if (!align_temporal(cfg, in, report, diag).has_value() || report.offset_frames != static_cast<int>(kDrop)) {
      state.SkipWithError("the alignment search did not find the dropped frames");
      return;
    }
    benchmark::DoNotOptimize(report.confidence);
  }
  state.SetLabel(label);
}
OVT_BENCHMARK(bench_metrics_align)->UseRealTime();

}  // namespace

BENCHMARK_MAIN();
