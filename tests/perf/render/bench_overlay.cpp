// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_overlay: the overlay rows of chapter 14 §14.9.3 (chapter 10 §10.9.3, WI-2.438):
//
//   bench_overlay_4k_mv_arrows  VideoSurface::render() with grid + MV arrows + QP heatmap over a 4K frame, offscreen
//                               target, one scripted zoom/pan path of --frames frames (default 100)
//                               counters p50_ms p95_ms p99_ms     (budget on m1-air-8gb: p95_ms <= 16)
//   bench_overlay_build         OverlayBuilder::build() of that frame (CPU), QP heatmap + MV arrows, without the grid
//                               tree and the selection rects (#1143): the build minus the build of the same frame with
//                               layers = 0 (selection rects + the fixed cost of a build); real_time_ms (budget on
//                               m1-air-8gb: <= 12 ms), plus the counters empty_build_ms (what was subtracted),
//                               heatmap_ms, mv_ms
//   bench_overlay_build_grid    the grid tree (GridCU) plus the selection rects, minus the build of an empty
//                               FrameAnalysis (the fixed cost); its budget is the idle M4 run + 25 % (#1143)
//   bench_overlay_8k_culled     R-8K-1: the viewport-culled MV instance set of an 8K frame at a 4K viewport
//                               counters instance_texture_bytes (<= 48 MB, the benchmark fails above it) and
//                               instances_total, instances_culled. Reported once, not gated by budgets.json: the
//                               same check runs in the fast lane as render_test_8k_budget.
//
// Flags besides those of Google Benchmark (§14.9.1; tools/perf_run.py passes only the Google Benchmark ones):
//
//   --fixture <fb|bin>  the FrameAnalysis of the 4K rows: tests/perf/data/fa_4k_dense.bin (default; written by
//                       tools/gen_dense_fa.py --size 4k, or --size 1080p for the pixel-tablet row), or any
//                       FrameAnalysis FlatBuffer. A missing or invalid file is an error (exit 2), not a fallback.
//   --fixture-8k <fb>   the 8K frame (default render/tests/fixtures/synthetic_8k_mv.fb)
//   --frames N          length of the scripted path of bench_overlay_4k_mv_arrows (default 100, §14.9.3)
//
// The picture size is the coded size of the fixture; the planes are a deterministic synthetic ramp, because a
// FrameAnalysis carries no samples (#627). Times are wall-clock times of the calling thread. render() returns after
// the GPU has finished an offscreen frame, so the time includes the GPU; libovt-render hides Vulkan timestamp
// queries (#304), so there are no per-pass GPU times and each result carries the label `gpu_time=null`. Shader
// compilation and the overlay upload happen in warm-up frames before the timed ones (no pl_cache is used by the
// library, the warm-up is what fills the driver caches). A software device (lavapipe) is never gated:
// tools/perf_compare.py applies budgets only to a registered hardware id (§14.9.2).

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "overlay/arrow_instances.h"
#include "overlay/overlay_set_impl.h"  // OverlaySet is opaque in the public header; unique_ptr needs it complete
#include "ovt/render/overlay_set.h"
#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"
#include "ovt_model_generated.h"
#include "ovt_perf.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using ovt::render::DisplayTarget;
using ovt::render::HeatmapSource;
using ovt::render::OverlayBuilder;
using ovt::render::OverlayConfig;
using ovt::render::OverlayLayer;
using ovt::render::Picture;
using ovt::render::VideoSurface;
using ovt::render::ViewState;

constexpr const char* kGpuLabel = "gpu_time=null (no pl_timer: timestamp queries are hidden, #304)";
constexpr double kTextureBudgetBytes = 48'000'000.0;  // R-8K-1

constexpr uint32_t bit(OverlayLayer l) {
  return static_cast<uint32_t>(l);
}

struct Config {
  std::string fixture = std::string(OVT_PERF_DATA_DIR) + "/fa_4k_dense.bin";
  std::string fixture_8k = std::string(OVT_RENDER_FIXTURE_DIR) + "/synthetic_8k_mv.fb";
  int frames = 100;
};

Config& config() {
  static Config c;
  return c;
}

// A verified FrameAnalysis buffer. The dense fixtures hold over a million tables, so the verifier limit is raised.
struct Fixture {
  std::vector<uint8_t> bytes;
  const ovt::fb::FrameAnalysis* fa = nullptr;
  int width = 0;
  int height = 0;
};

Fixture load_fixture(const std::string& path, const char* flag) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error(std::string(flag) + ": cannot open " + path);
  }
  Fixture f;
  f.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  flatbuffers::Verifier::Options opts;
  opts.max_tables = size_t{1} << 28U;
  flatbuffers::Verifier verifier(f.bytes.data(), f.bytes.size(), opts);
  if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    throw std::runtime_error(std::string(flag) + ": " + path + " is not a FrameAnalysis FlatBuffer");
  }
  f.fa = ovt::fb::GetFrameAnalysis(f.bytes.data());
  const ovt::fb::FrameInfo* frame = f.fa->frame();
  const ovt::fb::Rect* size = frame != nullptr ? frame->coded_size() : nullptr;
  if (size == nullptr || size->w() <= 0 || size->h() <= 0) {
    throw std::runtime_error(std::string(flag) + ": " + path + " has no coded size");
  }
  f.width = size->w();
  f.height = size->h();
  return f;
}

// The 4K fixture is loaded once per process (the build and the render rows share it).
const Fixture& fixture_4k() {
  static const Fixture f = load_fixture(config().fixture, "--fixture");
  return f;
}

// The overlay of §14.9.3: partition grid, MV arrows of list 0 and the QP heatmap.
OverlayConfig arrows_config() {
  OverlayConfig cfg;
  cfg.layers = bit(OverlayLayer::Heatmap) | bit(OverlayLayer::GridCU) | bit(OverlayLayer::MvL0);
  cfg.heatmap = HeatmapSource::QP;
  return cfg;
}

// ---- Synthetic picture ----------------------------------------------------------------------------------------

// An owning 10-bit 4:2:0 BT.2020 PQ picture (limited range, 16-bit little-endian samples): a diagonal luma ramp with
// deterministic noise in the low bits, so neither the upload nor the shaders see a constant picture.
struct SyntheticPicture {
  Picture pic;
  std::vector<std::vector<uint16_t>> storage;

  SyntheticPicture(uint32_t w, uint32_t h) {
    pic.coded_width = w;
    pic.coded_height = h;
    pic.crop = ovt::fb::Rect(0, 0, static_cast<int>(w), static_cast<int>(h));
    pic.color.struct_size = sizeof(ovt_ColorDescription);
    pic.color.bit_depth = 10;
    pic.color.chroma_format = 1;
    pic.color.primaries = 9;  // BT.2020
    pic.color.transfer = 16;  // PQ
    pic.color.matrix = 9;
    pic.color.full_range = 0;
    pic.color.chroma_siting = 3;
    pic.color.max_cll = 1000;
    pic.color.max_fall = 400;
    pic.num_planes = 3;
    pic.generation = 1;
    storage.resize(3);
    uint32_t rng = 0x9E3779B9U;
    for (uint8_t p = 0; p < 3; ++p) {
      const uint32_t pw = p == 0 ? w : (w + 1) / 2;
      const uint32_t ph = p == 0 ? h : (h + 1) / 2;
      storage.at(p).resize(static_cast<size_t>(pw) * ph);
      for (uint32_t y = 0; y < ph; ++y) {
        uint16_t* row = storage.at(p).data() + (static_cast<size_t>(y) * pw);
        for (uint32_t x = 0; x < pw; ++x) {
          rng ^= rng << 13U;
          rng ^= rng >> 17U;
          rng ^= rng << 5U;
          const uint32_t noise = rng & 0x7U;
          if (p == 0) {
            const auto ramp =
                static_cast<uint32_t>((static_cast<uint64_t>(x) + y) * 703U / (static_cast<uint64_t>(pw) + ph));
            row[x] = static_cast<uint16_t>(64U + ramp + noise);
          } else {
            row[x] = static_cast<uint16_t>(448U + (((x * 64U) / pw) ^ ((y * 64U) / ph)) + noise);
          }
        }
      }
      ovt::render::PlaneData& pd = pic.planes[p];
      pd.data = storage.at(p).data();
      pd.width = pw;
      pd.height = ph;
      pd.stride_bytes = pw * 2U;
      pd.sample_bytes = 2;
    }
  }
};

// Frame i of n: the zoom runs from 1x up to 2x and back while the pan follows a Lissajous curve
// inside the picture, the same path as bench_render_video_4k. Pure function of its arguments.
ViewState view_at(int i, int n, uint32_t w, uint32_t h) {
  constexpr double kPi = 3.14159265358979323846;
  const double t = n > 1 ? static_cast<double>(i) / n : 0.0;
  const double mix = 0.5 - (0.5 * std::cos(2.0 * kPi * t));
  ViewState v;
  v.zoom = std::pow(2.0, mix);  // fit-to-viewport is 1.0 here: the viewport has the size of the picture
  v.pan_x = (w / 2.0) + (0.25 * w * std::sin(2.0 * kPi * t));
  v.pan_y = (h / 2.0) + (0.25 * h * std::sin(4.0 * kPi * t));
  v.tone_map = ovt::render::ToneMap::BT2390;
  v.show_sample_values = false;
  return v;
}

double percentile(std::vector<double>& v, double p) {
  if (v.empty()) {
    return 0.0;
  }
  std::sort(v.begin(), v.end());
  const auto rank = static_cast<size_t>(std::ceil(p / 100.0 * static_cast<double>(v.size())));
  return v.at(std::min(v.size(), std::max<size_t>(rank, 1)) - 1);
}

double ms_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

std::unique_ptr<VideoSurface> make_surface(int w, int h, std::string* error) {
  auto surface = VideoSurface::create("bench-overlay");
  DisplayTarget t;
  t.width = w;
  t.height = h;
  t.offscreen_format = DisplayTarget::OffscreenFormat::Rgba8Srgb;
  if (!surface->init(t)) {
    *error = surface->last_error();
    return nullptr;
  }
  return surface;
}

// ---- bench_overlay_4k_mv_arrows ---------------------------------------------------------------------------------

void bench_overlay_4k_mv_arrows(benchmark::State& state) {
  const Fixture& fx = fixture_4k();
  const auto w = static_cast<uint32_t>(fx.width);
  const auto h = static_cast<uint32_t>(fx.height);
  std::string error;
  auto surface = make_surface(fx.width, fx.height, &error);
  if (!surface) {
    state.SkipWithError(("VideoSurface::init failed: " + error).c_str());
    return;
  }
  const SyntheticPicture pic(w, h);
  surface->set_frame(pic.pic);
  OverlayBuilder builder(*surface);
  std::unique_ptr<ovt::render::OverlaySet> set = builder.build(fx.fa, arrows_config());
  if (!set) {
    state.SkipWithError("OverlayBuilder::build returned no set");
    return;
  }
  surface->set_overlays(std::move(set));  // the GPU upload of §10.5.8 happens in the first render()
  const int frames = config().frames;
  // Warm-up: shader compilation, LUT build and the overlay upload would dominate the p95 of 100 frames.
  for (int i = 0; i < 5; ++i) {
    surface->render(view_at(0, frames, w, h));
  }
  std::vector<double> samples;
  for (auto _ : state) {
    for (int i = 0; i < frames; ++i) {
      const ViewState view = view_at(i, frames, w, h);
      const auto t0 = Clock::now();
      surface->render(view);
      samples.push_back(ms_since(t0));
    }
  }
  state.counters["p50_ms"] = percentile(samples, 50.0);
  state.counters["p95_ms"] = percentile(samples, 95.0);
  state.counters["p99_ms"] = percentile(samples, 99.0);
  state.counters["frames"] = static_cast<double>(samples.size());
  state.SetLabel(std::string(kGpuLabel) + "; " + std::to_string(w) + "x" + std::to_string(h));
}
OVT_BENCHMARK(bench_overlay_4k_mv_arrows);

// ---- bench_overlay_build, bench_overlay_build_grid ---------------------------------------------------------------

// Every build also converts the block and MV rects for the selection outline (set.block_rects / mv_rects, always built,
// §10.5.8 note on uniforms) whatever the layers. §14.9.3 (#1143): bench_overlay_build leaves the grid tree and these
// selection rects out; bench_overlay_build_grid is the grid tree plus the rects; both are reported with the fixed cost
// of a build (set creation and destruction) removed. The builder has no switch for that, so each iteration builds the
// measured set and a baseline and reports the difference as the iteration time (UseManualTime):
//   bench_overlay_build       baseline = the same frame with layers = 0 (the rects and the fixed cost), so the
//                             difference is the layers alone;
//   bench_overlay_build_grid  baseline = an empty FrameAnalysis (the fixed cost alone), so the difference is the grid
//                             tree plus the rects.
// The baseline is reported as the empty_build_ms counter, so what was subtracted is visible.
double timed_build_ms(OverlayBuilder& builder, const ovt::fb::FrameAnalysis* fa, const OverlayConfig& cfg) {
  const auto t0 = Clock::now();
  auto set = builder.build(fa, cfg);
  benchmark::DoNotOptimize(set);
  set.reset();  // the destruction of the arrays belongs to the cost of a frame change
  return ms_since(t0);
}

// Runs the loop for `layers`; `counters` lists extra single-layer configs reported as <name>_ms medians.
enum class Baseline : uint8_t { SameFrameNoLayers, EmptyFrame };

void run_build_bench(benchmark::State& state, const OverlayConfig& layers, Baseline baseline,
                     const std::vector<std::pair<const char*, OverlayConfig>>& counters) {
  const Fixture& fx = fixture_4k();
  std::string error;
  auto surface = make_surface(64, 64, &error);  // the builder needs an owner; the build itself is CPU only
  if (!surface) {
    state.SkipWithError(("VideoSurface::init failed: " + error).c_str());
    return;
  }
  OverlayBuilder builder(*surface);
  OverlayConfig empty;                        // layers = 0
  const std::vector<uint8_t> empty_fa = [] {  // an empty FrameAnalysis: no blocks, no MVs, no CellGrid
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(ovt::fb::CreateFrameAnalysis(fbb));
    return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  }();
  const ovt::fb::FrameAnalysis* baseline_fa =
      baseline == Baseline::EmptyFrame ? ovt::fb::GetFrameAnalysis(empty_fa.data()) : fx.fa;
  if (baseline == Baseline::EmptyFrame) {
    empty = layers;  // the same configuration: only the frame differs
  }
  // A built set does not join the cache until set_overlays() (WI-2.437), so every iteration is a full build.
  static_cast<void>(timed_build_ms(builder, fx.fa, layers));
  std::vector<double> empty_builds;
  for (auto _ : state) {
    const double with_layers = timed_build_ms(builder, fx.fa, layers);
    const double empty_ms = timed_build_ms(builder, baseline_fa, empty);
    empty_builds.push_back(empty_ms);
    state.SetIterationTime(std::max(with_layers - empty_ms, 1e-6) / 1000.0);
  }
  state.counters["empty_build_ms"] = percentile(empty_builds, 50.0);
  for (const auto& [name, layer_cfg] : counters) {  // per-layer times for orientation (not gated), median of 5
    std::vector<double> t;
    for (int i = 0; i < 5; ++i) {
      t.push_back(timed_build_ms(builder, fx.fa, layer_cfg));
    }
    state.counters[name] = percentile(t, 50.0);
  }
  state.SetLabel(std::to_string(fx.width) + "x" + std::to_string(fx.height) + ", CPU, empty build subtracted");
}

OverlayConfig heatmap_qp_config() {
  OverlayConfig c;
  c.layers = bit(OverlayLayer::Heatmap);
  c.heatmap = HeatmapSource::QP;
  return c;
}

OverlayConfig mv_l0_config() {
  OverlayConfig c;
  c.layers = bit(OverlayLayer::MvL0);
  return c;
}

OverlayConfig grid_cu_config() {
  OverlayConfig c;
  c.layers = bit(OverlayLayer::GridCU);
  return c;
}

// The per-cell and MV part of the overlay of §14.9.3: QP heatmap + list-0 MV arrows (budget on m1-air-8gb <= 12 ms).
void bench_overlay_build(benchmark::State& state) {
  OverlayConfig cfg = heatmap_qp_config();
  cfg.layers |= bit(OverlayLayer::MvL0);
  run_build_bench(state, cfg, Baseline::SameFrameNoLayers,
                  {{"heatmap_ms", heatmap_qp_config()}, {"mv_ms", mv_l0_config()}});
}
OVT_BENCHMARK(bench_overlay_build)->UseManualTime();

// The grid tree (GridCU: the block tree flattened for the grid lines) with the selection rects, the build of an empty
// FrameAnalysis subtracted. Budget: idle M4 run + 25 % (#1143).
void bench_overlay_build_grid(benchmark::State& state) {
  run_build_bench(state, grid_cu_config(), Baseline::EmptyFrame, {});
}
OVT_BENCHMARK(bench_overlay_build_grid)->UseManualTime();

// ---- bench_overlay_8k_culled ------------------------------------------------------------------------------------

// Bytes ArrowPass::upload() allocates for n instances: two RGBA32 textures, rows padded to the instance texture width
// (detail::kInstanceTexWidth in render/src/overlay/pass_arrows.h, which needs libplacebo's headers, so repeated here).
size_t instance_texture_bytes(size_t n) {
  constexpr size_t kInstanceTexWidth = 4096;
  return 2U * ((n + kInstanceTexWidth - 1) / kInstanceTexWidth) * kInstanceTexWidth * 16U;
}

void bench_overlay_8k_culled(benchmark::State& state) {
  const Fixture fx = load_fixture(config().fixture_8k, "--fixture-8k");
  OverlayConfig cfg;
  cfg.layers = bit(OverlayLayer::MvL0) | bit(OverlayLayer::MvL1) | bit(OverlayLayer::MvBi);
  ovt::render::detail::ArrowInstances all;
  std::vector<std::string> diag;
  ovt::render::detail::build_arrow_instances(*fx.fa, cfg, all, diag);
  // A 3840x2160 viewport at zoom 1 centred on the picture, expanded by 25 % on each side (ArrowPass::ensure_view()).
  const auto cx = static_cast<float>(fx.width) / 2.0F;
  const auto cy = static_cast<float>(fx.height) / 2.0F;
  const std::array<float, 4> rect = {cx - 2880.0F, cy - 1620.0F, cx + 2880.0F, cy + 1620.0F};
  ovt::render::detail::ArrowInstances culled;
  for (auto _ : state) {
    ovt::render::detail::cull_instances(all, rect, culled);
    benchmark::DoNotOptimize(culled.attr.data());
  }
  const auto bytes = static_cast<double>(instance_texture_bytes(culled.size()));
  state.counters["instances_total"] = static_cast<double>(all.size());
  state.counters["instances_culled"] = static_cast<double>(culled.size());
  state.counters["instance_texture_bytes"] = bytes;
  state.SetLabel(std::to_string(fx.width) + "x" + std::to_string(fx.height) + " at a 4K viewport, CPU");
  if (bytes > kTextureBudgetBytes) {
    state.SkipWithError("R-8K-1: culled instance textures exceed 48 MB");
  }
}
BENCHMARK(bench_overlay_8k_culled)->Unit(benchmark::kMillisecond)->Iterations(3);

// ---- Flags ------------------------------------------------------------------------------------------------------

const char* flag_value(int argc, char** argv, int* i, const char* name) {
  const std::string arg = argv[*i];
  const std::string prefix = std::string(name) + "=";
  if (arg == name) {
    if (*i + 1 >= argc) {
      throw std::runtime_error(std::string(name) + " needs a value");
    }
    return argv[++*i];
  }
  if (arg.rfind(prefix, 0) == 0) {
    return argv[*i] + prefix.size();
  }
  return nullptr;
}

// Removes this benchmark's flags from argv and fills config(); the rest goes to Google Benchmark.
void parse_flags(int* argc, char** argv) {
  Config& c = config();
  int out = 1;
  for (int i = 1; i < *argc; ++i) {
    if (const char* v8 = flag_value(*argc, argv, &i, "--fixture-8k")) {
      c.fixture_8k = v8;
    } else if (const char* v = flag_value(*argc, argv, &i, "--fixture")) {
      c.fixture = v;
    } else if (const char* f = flag_value(*argc, argv, &i, "--frames")) {
      char* end = nullptr;
      const long n = std::strtol(f, &end, 10);
      if (end == f || *end != '\0' || n < 1 || n > 100000) {
        throw std::runtime_error(std::string("--frames: invalid value '") + f + "'");
      }
      c.frames = static_cast<int>(n);
    } else {
      argv[out++] = argv[i];
    }
  }
  *argc = out;
}

int run(int argc, char** argv) {
  parse_flags(&argc, argv);
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    (void)std::fprintf(stderr, "bench_overlay: %s\n", e.what());
    return 2;
  }
}
