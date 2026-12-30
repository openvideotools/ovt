// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.524b: `ovt stats` (chapter 12 §12.2.20) run in-process through ovt::cli::run() over the mock analysis plugins
// (core/tests/analysis/mock_plugin: `mock` fills qp and bits, `mockpred` also a pred grid with PCM cells) and the
// committed H.264 seed with I, P and B frames. The plugin host is a process singleton, so each case runs as its own
// process under ctest.
//
// Acceptance test 1, CLI side: the csv is the core writer's file (analysis::stats_csv, which the Studio Statistics
// panel's Export CSV calls, WI-2.524a) of the same frames; the panel side runs in
// app/tests/models/test_stats_csv_identity.cpp against this binary. Acceptance test 2: "--by type --toolset".
//
// SPEC-ASSUMPTION(#1300): the json shape of `range` and `groups`, csv with --by, exit 4 without a plugin and 6 for
// an unknown --plugin.

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "analysis/stats_csv.h"
#include "app.h"
#include "completions.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/plugins.h"
#include "ovt_model_generated.h"
#include "test_env.hpp"

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using Bytes = std::vector<std::uint8_t>;

std::string mock_dir(const char* sub) {
  return std::string(OVT_MOCK_PLUGIN_ROOT) + "/" + sub;
}

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

Result invoke(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = ovt::cli::testing::isolated_getenv;
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

// The seed_2_h264_bframes index_builder seed as an Annex B file (the seed's first byte is the fuzzer's selector).
// Display order I B B P B P I B B P B P; decode order 0 I, 1 P, 2 B, 3 B, 4 P, 5 B, 6 I, 7 P, 8 B, 9 B, 10 P, 11 B.
struct Clip {
  fs::path dir;
  std::string file;
  Clip() {
    dir = fs::temp_directory_path() / ("ovt_stats_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    std::ifstream in(fs::path(OVT_CLI_TEST_SEEDS_DIR) / "seed_2_h264_bframes.bin", std::ios::binary);
    const Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    REQUIRE(b.size() > 1);
    file = (dir / "b.264").string();
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(std::next(b.data())), static_cast<std::streamsize>(b.size() - 1));
  }
  Clip(const Clip&) = delete;
  Clip& operator=(const Clip&) = delete;
  Clip(Clip&&) = delete;
  Clip& operator=(Clip&&) = delete;
  ~Clip() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

struct Aggregate {
  std::vector<int> decode_indices;  // the frames to add, in any order
  ovt::analysis::StatsAggregator stats;
  int next = 0;
};

// The core writer's CSV of `decode_indices` through the C API, as the panel aggregates them.
std::string core_csv(const std::string& file, const char* plugin, const std::vector<int>& decode_indices) {
  ovt_File* f = nullptr;
  REQUIRE(ovt_file_open(file.c_str(), &f) == OVT_OK);
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(f, &c) == OVT_OK);
  ovt_Stream* s = nullptr;
  REQUIRE(ovt_stream_open(c, -1, &s) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(s, nullptr, &index) == OVT_OK);
  ovt_buffer_free(&index);
  ovt_Analysis* a = nullptr;
  REQUIRE(ovt_analysis_open(s, plugin, &a) == OVT_OK);
  Aggregate agg{decode_indices, {}, 0};
  const auto [lo, hi] = std::minmax_element(decode_indices.begin(), decode_indices.end());
  agg.next = *lo;
  const ovt_status st = ovt_analysis_range(
      a, *lo, *hi, 0, nullptr,
      [](const ovt_Buffer* b, void* user) noexcept -> int {
        auto& g = *static_cast<Aggregate*>(user);
        const int d = g.next++;
        if (std::find(g.decode_indices.begin(), g.decode_indices.end(), d) != g.decode_indices.end()) {
          g.stats.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(b->data));
        }
        return 0;
      },
      &agg);
  ovt_analysis_close(a);
  ovt_stream_close(s);
  ovt_container_close(c);
  ovt_file_close(f);
  REQUIRE(st == OVT_OK);
  return ovt::analysis::stats_csv(agg.stats);
}

}  // namespace

TEST_CASE("ovt stats: AT1 csv is the core writer's file of the decode range", "[cli][stats][fast]") {
  const Clip clip;
  const std::vector<std::string> args{"stats", clip.file, "--frames", "2-9",  "--order",      "decode",
                                      "-f",    "csv",     "--plugin", "mock", "--plugin-dir", mock_dir("mock")};
  const Result r = invoke(args);
  INFO(r.err);
  REQUIRE(r.code == 0);
  CHECK(r.out == core_csv(clip.file, "mock", {2, 3, 4, 5, 6, 7, 8, 9}));
  CHECK(r.out.starts_with("histogram,bin,count,area_pct\nqp,"));
  CHECK(invoke(args).out == r.out);  // deterministic (§0.7.5)
}

TEST_CASE("ovt stats: --frames counts display positions unless --order decode", "[cli][stats][fast]") {
  const Clip clip;
  // Display positions 1-3 are B, B, P: decode indices 2, 3 and 1.
  const Result r = invoke(
      {"stats", clip.file, "--frames", "1-3", "-f", "csv", "--plugin", "mock", "--plugin-dir", mock_dir("mock")});
  REQUIRE(r.code == 0);
  CHECK(r.out == core_csv(clip.file, "mock", {1, 2, 3}));
  CHECK(r.out != core_csv(clip.file, "mock", {1, 2}));

  json doc = json::parse(invoke({"stats", clip.file, "--frames", "1-3", "-f", "json", "--plugin", "mock",
                                 "--plugin-dir", mock_dir("mock")})
                             .out);
  CHECK(doc.at("command") == "stats");
  CHECK(doc.at("result").at("range") == json{{"order", "display"}, {"first", 1}, {"last", 3}});
  CHECK(doc.at("result").at("frames") == 3);
  CHECK_FALSE(doc.at("result").contains("toolset"));
  CHECK_FALSE(doc.at("result").contains("groups"));
}

TEST_CASE("ovt stats: AT2 --by type --toolset groups sum to the all totals", "[cli][stats][fast]") {
  const Clip clip;
  const Result r = invoke({"stats", clip.file, "--by", "type", "--toolset", "-f", "json", "--plugin", "mockpred",
                           "--plugin-dir", mock_dir("pred")});
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json result = json::parse(r.out).at("result");
  CHECK(result.at("frames") == 12);

  // Every toolset entry carries blocks, frames and area_pct; H.264 with a pred grid reports pcm only.
  REQUIRE(result.at("toolset").size() == 1);
  for (const auto& [tool, entry] : result.at("toolset").items()) {
    INFO(tool);
    CHECK(entry.contains("blocks"));
    CHECK(entry.contains("frames"));
    CHECK(entry.contains("area_pct"));
  }
  CHECK(result.at("toolset").at("pcm").at("frames") == 12);  // every frame has a PCM cell

  const json& groups = result.at("groups");
  std::vector<std::string> keys;
  std::uint64_t frames = 0;
  std::uint64_t pcm_blocks = 0;
  std::uint64_t pcm_frames = 0;
  std::map<std::pair<std::string, std::string>, std::uint64_t> counts;
  for (const json& g : groups) {
    keys.push_back(g.at("key").get<std::string>());
    frames += g.at("frames").get<std::uint64_t>();
    pcm_blocks += g.at("toolset").at("pcm").at("blocks").get<std::uint64_t>();
    pcm_frames += g.at("toolset").at("pcm").at("frames").get<std::uint64_t>();
    for (const auto& [name, h] : g.at("histograms").items()) {
      for (std::size_t i = 0; i < h.at("bins").size(); ++i) {
        counts[{name, h.at("bins")[i].get<std::string>()}] += h.at("counts")[i].get<std::uint64_t>();
      }
    }
  }
  CHECK(keys == std::vector<std::string>{"I", "P", "B"});  // FrameType order
  CHECK(frames == result.at("frames").get<std::uint64_t>());
  CHECK(pcm_blocks == result.at("toolset").at("pcm").at("blocks").get<std::uint64_t>());
  CHECK(pcm_frames == result.at("toolset").at("pcm").at("frames").get<std::uint64_t>());
  std::size_t all_bins = 0;
  for (const auto& [name, h] : result.at("histograms").items()) {
    double area = 0;
    for (std::size_t i = 0; i < h.at("bins").size(); ++i) {
      INFO(name << " " << h.at("bins")[i]);
      CHECK(counts[{name, h.at("bins")[i].get<std::string>()}] == h.at("counts")[i].get<std::uint64_t>());
      area += h.at("area_pct")[i].get<double>();
      ++all_bins;
    }
    CHECK(area == Catch::Approx(100.0).margin(0.01));
  }
  CHECK(all_bins == counts.size());
  CHECK(result.at("histograms").contains("pred_kind"));
}

TEST_CASE("ovt stats: csv with --toolset appends the toolset rows", "[cli][stats][fast]") {
  const Clip clip;
  const Result r =
      invoke({"stats", clip.file, "--toolset", "-f", "csv", "--plugin", "mockpred", "--plugin-dir", mock_dir("pred")});
  REQUIRE(r.code == 0);
  const auto at = r.out.find("\ntoolset,pcm,");
  REQUIRE(at != std::string::npos);
  CHECK(r.out.find('\n', at + 1) == r.out.size() - 1);  // the last row
  CHECK(r.out.find("\npred_kind,Intra,") != std::string::npos);
  CHECK(r.out.find("\npred_kind,PCM,") != std::string::npos);
}

TEST_CASE("ovt stats: usage errors", "[cli][stats][fast]") {
  const Clip clip;
  const Result by_csv = invoke({"stats", clip.file, "--by", "type", "-f", "csv", "--plugin-dir", mock_dir("mock")});
  CHECK(by_csv.code == 2);
  CHECK(by_csv.err.find("CLI-0006") != std::string::npos);
  CHECK(by_csv.out.empty());

  const Result bad_range =
      invoke({"stats", clip.file, "--frames", "40", "-f", "csv", "--plugin-dir", mock_dir("mock")});
  CHECK(bad_range.code == 2);
  CHECK(bad_range.err.find("CLI-0003") != std::string::npos);

  const Result fb = invoke({"stats", clip.file, "-f", "fb", "--plugin-dir", mock_dir("mock")});
  CHECK(fb.code == 2);
}

TEST_CASE("ovt stats: no plugin for the codec is exit 4, an unknown --plugin exit 6", "[cli][stats][fast]") {
  const Clip clip;
  // No plugin for the codec: exit 4 (§12.1.3 UNSUPPORTED), nothing on stdout.
  const fs::path empty = clip.dir / "no_plugins";
  fs::create_directories(empty);
  const Result none = invoke({"stats", clip.file, "-f", "json", "--plugin-dir", empty.string()});
  CHECK(none.code == 4);
  CHECK(none.out.empty());
  CHECK(none.err.find("DEC-PLUGIN-0001") != std::string::npos);

  // Run after the empty directory: plugins scanned once stay loaded in this process.
  const Result unknown =
      invoke({"stats", clip.file, "--plugin", "nosuch", "-f", "csv", "--plugin-dir", mock_dir("mock")});
  CHECK(unknown.code == 6);
  CHECK(unknown.err.find("CLI-0008") != std::string::npos);
  CHECK(unknown.out.empty());
}

namespace {

template <typename T>
Bytes finish_table(const T& object) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(T::TableType::Pack(fbb, &object));
  const std::span<const std::uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

// A 16 x 16 frame (4 x 4 cells) of four 8 x 8 leaf blocks; `pred` is the PredKind of every cell of block 0.
ovt::fb::FrameAnalysisT tool_frame(ovt::fb::PredKind pred) {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = 4;
  fa.grid->cells_h = 4;
  for (std::uint32_t cy = 0; cy < 4; ++cy) {
    for (std::uint32_t cx = 0; cx < 4; ++cx) {
      const std::uint32_t b = (cy / 2) * 2 + (cx / 2);
      fa.grid->block_id.push_back(b);
      fa.grid->pred.push_back(static_cast<std::uint8_t>(b == 0 ? pred : ovt::fb::PredKind::Inter));
    }
  }
  for (std::uint32_t b = 0; b < 4; ++b) {
    auto block = std::make_unique<ovt::fb::BlockT>();
    block->id = b;
    block->rect = std::make_unique<ovt::fb::Rect>(static_cast<int>((b % 2) * 8), static_cast<int>((b / 2) * 8), 8, 8);
    fa.blocks.push_back(std::move(block));
  }
  return fa;
}

void add_frame(auto& aggregator, const ovt::fb::FrameAnalysisT& fa) {
  const Bytes bytes = finish_table(fa);
  aggregator.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(bytes.data()));
}

}  // namespace

TEST_CASE("toolset: HEVC pred tools, transform skip TUs and frame-level SAO", "[cli][stats][fast]") {
  using ovt::analysis::Tool;
  ovt::analysis::ToolsetAggregator tools(ovt::fb::Codec::H265);

  ovt::fb::FrameAnalysisT a = tool_frame(ovt::fb::PredKind::PCM);
  ovt::fb::HevcTuT tu;
  tu.transform_skip_flag = {1, 255, 255};
  auto tu_block = std::make_unique<ovt::fb::BlockT>();
  tu_block->id = 9;
  tu_block->kind = ovt::fb::BlockKind::TU;
  tu_block->rect = std::make_unique<ovt::fb::Rect>(8, 8, 4, 4);
  tu_block->ext_type = "HevcTu";
  tu_block->ext = finish_table(tu);
  a.blocks.push_back(std::move(tu_block));
  ovt::fb::HevcFilterParamsT sao;
  sao.sample_adaptive_offset_enabled_flag = 1;
  sao.slice_sao_luma_flag = {0, 1};
  a.filter_params_type = "HevcFilterParams";
  a.filter_params = finish_table(sao);
  add_frame(tools, a);

  ovt::fb::FrameAnalysisT b = tool_frame(ovt::fb::PredKind::Intra);  // no PCM, SAO off, no TU table
  sao.slice_sao_luma_flag = {0, 0};
  b.filter_params_type = "HevcFilterParams";
  b.filter_params = finish_table(sao);
  add_frame(tools, b);

  CHECK(tools.total_area_cells() == 32);
  const auto& pcm = tools.usage(Tool::Pcm);
  CHECK(pcm.reported);
  CHECK(pcm.blocks == 1);
  CHECK(pcm.frames == 1);
  CHECK(pcm.area_cells == 4);
  CHECK(tools.area_pct(Tool::Pcm) == Catch::Approx(12.5));
  CHECK(tools.usage(Tool::Palette).reported);  // HEVC has it and the grid has pred: reported, unused
  CHECK(tools.usage(Tool::Palette).blocks == 0);
  CHECK(tools.usage(Tool::TransformSkip).reported);
  CHECK(tools.usage(Tool::TransformSkip).blocks == 1);
  CHECK(tools.usage(Tool::TransformSkip).area_cells == 1);
  const auto& s = tools.usage(Tool::Sao);
  CHECK(s.reported);
  CHECK(s.blocks == 4);  // every leaf block of the one enabling frame
  CHECK(s.frames == 1);
  CHECK(s.area_cells == 16);
  for (const Tool t : {Tool::WarpedMotion, Tool::Obmc, Tool::Cdef, Tool::LoopRestoration, Tool::Superres}) {
    CHECK_FALSE(tools.usage(t).reported);  // AV1 tools
  }

  std::ostringstream csv;
  ovt::analysis::write_toolset_csv(csv, tools);
  CHECK(csv.str() ==
        "toolset,intrabc,0,0\ntoolset,pcm,1,12.5\ntoolset,palette,0,0\n"
        "toolset,transform_skip,1,3.125\ntoolset,sao,4,50\n");
}

TEST_CASE("toolset: without block ids a frame-level tool counts every cell, not every Block", "[cli][stats][fast]") {
  ovt::analysis::ToolsetAggregator tools(ovt::fb::Codec::H265);
  ovt::fb::FrameAnalysisT a = tool_frame(ovt::fb::PredKind::Intra);
  a.grid->block_id.clear();  // the 4-block tree stays; 16 cells
  ovt::fb::HevcFilterParamsT sao;
  sao.sample_adaptive_offset_enabled_flag = 1;
  sao.slice_sao_luma_flag = {1};
  a.filter_params_type = "HevcFilterParams";
  a.filter_params = finish_table(sao);
  add_frame(tools, a);
  CHECK(tools.usage(ovt::analysis::Tool::Sao).blocks == 16);
  CHECK(tools.usage(ovt::analysis::Tool::Sao).frames == 1);
}

TEST_CASE("stats: a frame the decoder does not output (ANA-0011) adds no frame and no area", "[cli][stats][fast]") {
  const ovt::fb::FrameAnalysisT shown = tool_frame(ovt::fb::PredKind::PCM);
  ovt::fb::FrameAnalysisT skipped = tool_frame(ovt::fb::PredKind::PCM);
  auto d = std::make_unique<ovt::fb::DiagnosticT>();
  d->code = "ANA-0011";
  skipped.diagnostics.push_back(std::move(d));

  ovt::analysis::StatsAggregator one;
  ovt::analysis::StatsAggregator both;
  ovt::analysis::ToolsetAggregator tools(ovt::fb::Codec::H265);
  add_frame(one, shown);
  add_frame(both, shown);
  add_frame(both, skipped);
  add_frame(tools, shown);
  add_frame(tools, skipped);
  CHECK(both.frames() == 1);
  CHECK(ovt::analysis::stats_csv(both) == ovt::analysis::stats_csv(one));
  CHECK(tools.total_area_cells() == 16);
  CHECK(tools.usage(ovt::analysis::Tool::Pcm).frames == 1);
}

TEST_CASE("toolset: AV1 motion flags and frame-level filters", "[cli][stats][fast]") {
  using ovt::analysis::Tool;
  ovt::analysis::ToolsetAggregator tools(ovt::fb::Codec::AV1);
  ovt::fb::FrameAnalysisT a = tool_frame(ovt::fb::PredKind::IntraBC);
  for (const auto& [block, flags] : {std::pair{1U, std::uint16_t{1U << 2U}}, std::pair{1U, std::uint16_t{1U << 2U}},
                                     std::pair{2U, std::uint16_t{1U << 3U}}, std::pair{3U, std::uint16_t{0}}}) {
    auto mv = std::make_unique<ovt::fb::MotionVectorT>();
    mv->block_id = block;
    mv->flags = flags;
    mv->rect =
        std::make_unique<ovt::fb::Rect>(static_cast<int>((block % 2) * 8), static_cast<int>((block / 2) * 8), 8, 8);
    a.mvs.push_back(std::move(mv));
  }
  ovt::fb::Av1FilterParamsT params;
  params.enable_cdef = 1;
  params.use_superres = 0;
  a.filter_params_type = "Av1FilterParams";
  a.filter_params = finish_table(params);
  add_frame(tools, a);

  CHECK(tools.usage(Tool::IntraBC).blocks == 1);
  CHECK_FALSE(tools.usage(Tool::Pcm).reported);        // not an AV1 tool
  CHECK(tools.usage(Tool::WarpedMotion).blocks == 1);  // block 1 once, although it has two such vectors
  CHECK(tools.usage(Tool::WarpedMotion).area_cells == 4);
  CHECK(tools.usage(Tool::Obmc).blocks == 1);
  CHECK(tools.usage(Tool::Cdef).blocks == 4);
  CHECK(tools.usage(Tool::Cdef).area_cells == 16);
  CHECK(tools.usage(Tool::Superres).reported);
  CHECK(tools.usage(Tool::Superres).blocks == 0);
  CHECK(tools.usage(Tool::Superres).frames == 0);
  CHECK(tools.usage(Tool::LoopRestoration).reported);
  CHECK_FALSE(tools.usage(Tool::TransformSkip).reported);

  ovt::analysis::ToolsetAggregator twice(ovt::fb::Codec::AV1);
  twice.merge(tools);
  twice.merge(tools);
  CHECK(twice.usage(Tool::Cdef).blocks == 8);
  CHECK(twice.usage(Tool::Cdef).frames == 2);
  CHECK(twice.area_pct(Tool::Cdef) == Catch::Approx(100.0));
}
