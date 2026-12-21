// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// bench_container_fragments_3600: ovt_container_fragments, the FragmentTimeline build of §8.4.3 over the 3 600 `moof`s
// of a one-hour fragmented MP4 (chapter 14 §14.9.3, chapter 08 §8.4.3, WI-1.219 / WI-1.239). The open is not timed.
// The input is the corpus file `syn_mp4_frag_3600.mp4` (recipe 31) when it is fetched (OVT_CORPORA_DIR, cache layout of
// tools/fetch_corpora.py); otherwise a stand-in of the same shape: `ftyp`, a `moov` with one track and a `trex`, then 3
// 600 `moof` + `mdat` pairs of 30 samples each (one second at 30 fps; a `tfdt` per fragment, per-sample sizes in the
// `trun`).

#include <benchmark/benchmark.h>

#include <unistd.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "mp4_stand_in.hpp"
#include "ovt/container.h"
#include "ovt/io.h"
#include "ovt_perf.hpp"

namespace {

namespace fs = std::filesystem;
using ovt::perf::mp4::box;
using ovt::perf::mp4::Bytes;
using ovt::perf::mp4::cat;
using ovt::perf::mp4::put32;

constexpr uint32_t kFragments = 3600;
constexpr uint32_t kSamples = 30;  // per fragment
constexpr uint32_t kSampleBytes = 16;
constexpr uint32_t kTimescale = 30000;
constexpr uint32_t kSampleDuration = 1000;  // 30 samples = 1 s

Bytes full(uint32_t version_and_flags, const std::vector<uint32_t>& words) {
  Bytes p;
  put32(p, version_and_flags);
  for (const uint32_t w : words) {
    put32(p, w);
  }
  return p;
}

Bytes moov() {
  const Bytes tkhd = box("tkhd", full(3, {0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
  const Bytes mdhd = box("mdhd", full(0, {0, 0, kTimescale, 0, 0}));
  const Bytes trex = box("trex", full(0, {1, 1, kSampleDuration, kSampleBytes, 0x10000}));
  return box("moov", cat({box("trak", cat({tkhd, box("mdia", mdhd)})), box("mvex", trex)}));
}

Bytes fragment(uint32_t seq) {
  const auto build = [&](uint32_t data_offset) {
    const Bytes tfhd = box("tfhd", full(0x020000, {1}));  // default-base-is-moof
    Bytes tfdt_payload = full(0x01000000, {0, seq * kSamples * kSampleDuration});
    const Bytes tfdt = box("tfdt", tfdt_payload);
    std::vector<uint32_t> run = {kSamples, data_offset};
    run.insert(run.end(), kSamples, kSampleBytes);
    const Bytes trun = box("trun", full(0x201, run));  // data-offset + sample-size present
    return box("moof", cat({box("mfhd", full(0, {seq + 1})), box("traf", cat({tfhd, tfdt, trun}))}));
  };
  const auto moof_size = static_cast<uint32_t>(build(0).size());
  return cat({build(moof_size + 8), box("mdat", Bytes(kSamples * kSampleBytes, 0xAB))});
}

// The stand-in file; returns its path, or an empty string when it cannot be created.
std::string synthetic_file() {
  const fs::path path =
      fs::temp_directory_path() / ("ovt_bench_container_fragments_3600_" + std::to_string(::getpid()) + ".mp4");
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  const auto write = [&out](const Bytes& b) {
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
  };
  write(box("ftyp", Bytes{'i', 's', 'o', '6', 0, 0, 0, 0, 'i', 's', 'o', '6'}));
  write(moov());
  for (uint32_t i = 0; i < kFragments; ++i) {
    write(fragment(i));
  }
  out.close();
  return out ? path.string() : std::string{};
}

void bench_container_fragments_3600(benchmark::State& state) {
  static const ovt::perf::mp4::Input input = ovt::perf::mp4::make_input("syn_mp4_frag_3600", synthetic_file);
  if (!input.error.empty()) {
    state.SkipWithError(input.error.c_str());
    return;
  }
  const std::string& path = input.path;
  state.counters["corpus"] = input.corpus ? 1.0 : 0.0;  // 0: a stand-in, not the budget input
  ovt_File* file = nullptr;
  if (ovt_file_open(path.c_str(), &file) != OVT_OK) {
    state.SkipWithError("cannot open the input file");
    return;
  }
  size_t timeline_bytes = 0;
  for (auto _ : state) {  // NOLINT(clang-analyzer-deadcode.DeadStores): the idiom of Google Benchmark
    state.PauseTiming();  // a fresh handle each time: the reader caches the timeline of a track
    ovt_Container* c = nullptr;
    if (ovt_container_open(file, &c) != OVT_OK) {
      state.SkipWithError("ovt_container_open failed");
      break;
    }
    state.ResumeTiming();
    ovt_Buffer timeline{};
    if (ovt_container_fragments(c, 0, nullptr, &timeline) != OVT_OK) {
      state.SkipWithError("ovt_container_fragments failed");
      ovt_container_close(c);
      break;
    }
    timeline_bytes = timeline.size;
    benchmark::DoNotOptimize(timeline_bytes);
    state.PauseTiming();
    delete[] timeline.data;  // §12.3.1 rule 3a: caller-owned buffers are new[]
    ovt_container_close(c);
    state.ResumeTiming();
  }
  state.counters["timeline_bytes"] = static_cast<double>(timeline_bytes);  // a sanity value: grows with the fragments
  ovt_file_close(file);
}

}  // namespace

OVT_BENCHMARK(bench_container_fragments_3600);

BENCHMARK_MAIN();
