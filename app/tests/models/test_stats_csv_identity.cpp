// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.524a: the Statistics panel's Export CSV goes through the core §12.2.20 writer (core/src/analysis/stats_csv.*)
// that `ovt stats --format csv` uses. Acceptance tests: (a) every exported row equals the panel table's class, count
// and area % for its histogram; (b) two exports of the same scope are byte-identical; (c) every non-empty area_pct
// column sums to 100 +- 0.01. A unit test checks the export with a Selection rectangle, and one the bin order and
// the empty area field of the #1288 ruling. WI-2.524b acceptance test 1: the panel's export of a Range and
// `ovt stats --frames r --order decode --format csv` on the same file are byte-identical (the ovt binary of this
// build over the mock analysis plugin; skipped in a build without the CLI).
//
// SPEC-ASSUMPTION(#1288): histogram names, bin spelling and order, the empty area_pct and the file shape as ruled
// there (comment 7979220569), until the spec pass folds them in.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QProcess>
#include <QRect>
#include <QTemporaryDir>
#include <QVariantMap>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "analysis/stats_csv.h"
#include "flatbuffers/flatbuffers.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/stats_aggregator.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/plugins.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
using ovt::analysis::StatsAggregator;
using ovt::analysis::StatsChart;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::StatisticsModel;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kIntra = 1;
constexpr std::uint8_t kInter = 2;
constexpr std::uint8_t kSkip = 3;
constexpr std::uint8_t kNone8 = 0xFF;

Bytes pack(const ovt::fb::FrameAnalysisT& analysis) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &analysis));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

// The leaf blocks of the 32 x 32 test frame (8 x 8 cells), in luma samples, with their prediction and transform.
struct BlockSpec {
  int x, y, w, h;
  std::uint8_t pred;
  std::uint8_t partition;
  std::uint8_t tx_log2_w, tx_log2_h, tx_type;
};
// Sizes in key order 4x8, 8x4, 8x16, 16x16, 20x8, 32x8; in area-then-width order 4x8, 8x4, 8x16, 20x8, 16x16, 32x8.
constexpr std::array<BlockSpec, 8> kBlocks{{
    {0, 0, 16, 16, kIntra, 0, 4, 4, 0},
    {16, 0, 8, 16, kInter, 1, 3, 4, 1},
    {24, 0, 8, 16, kSkip, 1, 3, 3, kNone8},
    {0, 16, 32, 8, kInter, 2, 3, 3, 2},
    {0, 24, 4, 8, kIntra, 3, 2, 2, 0},
    {4, 24, 8, 4, kIntra, 3, 2, 2, 1},
    {4, 28, 8, 4, kInter, 3, 2, 2, 1},
    {12, 24, 20, 8, kIntra, 0, 2, 2, 3},
}};

std::size_t block_at(int cx, int cy) {
  for (std::size_t b = 0; b < kBlocks.size(); ++b) {
    const BlockSpec& s = kBlocks[b];
    if (cx * 4 >= s.x && cx * 4 < s.x + s.w && cy * 4 >= s.y && cy * 4 < s.y + s.h) {
      return b;
    }
  }
  FAIL("cell outside every block");
  return 0;
}

// A frame filling every table chart; the QP, the intra modes and the vectors change with the decode index.
ovt::fb::FrameAnalysisT rich_frame(int decode_index) {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.frame = std::make_unique<ovt::fb::FrameInfoT>();
  fa.frame->id = std::make_unique<ovt::fb::FrameId>(decode_index, decode_index);
  fa.frame->shown = true;
  fa.frame->coded_size = std::make_unique<ovt::fb::Rect>(0, 0, 32, 32);
  for (std::size_t b = 0; b < kBlocks.size(); ++b) {
    const BlockSpec& s = kBlocks[b];
    auto block = std::make_unique<ovt::fb::BlockT>();
    block->id = static_cast<std::uint32_t>(b);
    block->kind = ovt::fb::BlockKind::CU;
    block->rect = std::make_unique<ovt::fb::Rect>(s.x, s.y, s.w, s.h);
    block->pred = static_cast<ovt::fb::PredKind>(s.pred);
    block->partition_type = s.partition;
    fa.blocks.push_back(std::move(block));
  }
  auto& g = *(fa.grid = std::make_unique<ovt::fb::CellGridT>());
  g.cells_w = 8;
  g.cells_h = 8;
  for (int cy = 0; cy < 8; ++cy) {
    for (int cx = 0; cx < 8; ++cx) {
      const std::size_t b = block_at(cx, cy);
      const BlockSpec& s = kBlocks[b];
      const bool intra = s.pred == kIntra;
      g.block_id.push_back(static_cast<std::uint32_t>(b));
      g.pred.push_back(s.pred);
      g.qp.push_back(static_cast<std::int16_t>(22 + decode_index + (cy % 3)));
      g.intra_mode_y.push_back(static_cast<std::int16_t>(intra ? 10 + ((decode_index + cx) % 3) : -1));
      g.intra_mode_c.push_back(static_cast<std::int16_t>(intra ? 4 : -1));
      g.tx_log2_w.push_back(s.tx_log2_w);
      g.tx_log2_h.push_back(s.tx_log2_h);
      g.tx_type.push_back(s.tx_type);
      g.ref0.push_back(static_cast<std::int8_t>(s.pred == kInter ? (cx % 2) : -1));
      g.ref1.push_back(static_cast<std::int8_t>(b == 1 ? 2 : -1));
      g.bits_x8.push_back(static_cast<std::uint32_t>(8 * (b + 1)));
    }
  }
  // |mv| in whole samples: 0 (2/16) and 4 for block 1's L0 and L1 (each counts once), 4 and >= 64 (70 samples).
  const std::array<std::tuple<int, int, std::int16_t, std::int16_t>, 4> vectors{{
      {1, 0, 2, 0},
      {1, 1, static_cast<std::int16_t>(48 + decode_index), 48},
      {3, 0, -64, 0},
      {6, 0, static_cast<std::int16_t>(16 * 70), 0},
  }};
  for (const auto& [b, list, mv_x, mv_y] : vectors) {
    const BlockSpec& s = kBlocks[static_cast<std::size_t>(b)];
    auto mv = std::make_unique<ovt::fb::MotionVectorT>();
    mv->block_id = static_cast<std::uint32_t>(b);
    mv->list = static_cast<std::uint8_t>(list);
    mv->rect = std::make_unique<ovt::fb::Rect>(s.x, s.y, s.w, s.h);
    mv->mv_x = mv_x;
    mv->mv_y = mv_y;
    fa.mvs.push_back(std::move(mv));
  }
  return fa;
}

class RichAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  ovt_status analyse(int decode_index, ovt_Job* /*job*/, Bytes& out) override {
    out = pack(rich_frame(decode_index));
    return OVT_OK;
  }
};

FrameId frame_id(int decode_index) {
  FrameId id;
  id.decode_index = decode_index;
  id.display_index = decode_index;
  return id;
}

std::string read_file(const QString& path) {
  QFile in(path);
  REQUIRE(in.open(QIODevice::ReadOnly));
  return in.readAll().toStdString();
}

struct CsvRow {
  std::string histogram;
  std::string bin;
  std::string count;
  std::string area_pct;
};

std::vector<CsvRow> parse(const std::string& csv) {
  std::vector<CsvRow> rows;
  std::istringstream in(csv);
  std::string line;
  REQUIRE(std::getline(in, line));
  CHECK(line == "histogram,bin,count,area_pct");
  while (std::getline(in, line)) {
    std::vector<std::string> fields(1);
    for (const char ch : line) {
      if (ch == ',') {
        fields.emplace_back();
      } else {
        fields.back() += ch;
      }
    }
    REQUIRE(fields.size() == 4);
    rows.push_back({fields[0], fields[1], fields[2], fields[3]});
  }
  return rows;
}

// AT (a): the CSV holds exactly the panel table's rows of every available chart, with its class, count and area %.
void check_rows_equal_panel(StatisticsModel& model, const std::string& csv) {
  std::map<std::pair<std::string, std::string>, std::pair<std::string, std::string>> exported;
  std::map<std::string, std::size_t> per_histogram;
  for (const CsvRow& row : parse(csv)) {
    CHECK(exported.emplace(std::pair{row.histogram, row.bin}, std::pair{row.count, row.area_pct}).second);
    ++per_histogram[row.histogram];
  }
  const int chart_before = model.chart();
  for (int c = 0; c < ovt::analysis::kStatsChartCount; ++c) {
    const auto chart = static_cast<StatsChart>(c);
    const std::string name{ovt::analysis::histogram_name(chart)};
    model.setChart(c);  // the panel's StatsChart and Chart enums share the order
    INFO(name);
    if (!model.available()) {
      CHECK_FALSE(per_histogram.contains(name));
      continue;
    }
    const QVariantList rows = model.rows();
    CHECK(per_histogram[name] == static_cast<std::size_t>(rows.size()));
    qulonglong total_area = 0;
    for (const QVariant& v : rows) {
      total_area += v.toMap().value(QStringLiteral("areaCells")).toULongLong();
    }
    for (const QVariant& v : rows) {
      const QVariantMap row = v.toMap();
      const std::string bin = ovt::analysis::bin_text(chart, row.value(QStringLiteral("key")).toInt());
      INFO(bin);
      const auto it = exported.find({name, bin});
      REQUIRE(it != exported.end());
      CHECK(it->second.first == std::to_string(row.value(QStringLiteral("count")).toULongLong()));
      CHECK(it->second.second ==
            (total_area == 0 ? std::string()
                             : ovt::analysis::percent_text(row.value(QStringLiteral("areaPercent")).toDouble())));
    }
  }
  model.setChart(chart_before);
}

struct Fixture {
  Fixture() {
    ovt::app::testing::qt_app();
    for (const int i : {2, 0, 1}) {
      store.request(frame_id(i), true);
      REQUIRE(spin_until([&] { return store.contains(frame_id(i)); }, 3s));
    }
    REQUIRE(dir.isValid());
  }
  QString path(const char* name) const { return dir.filePath(QString::fromUtf8(name)); }

  JobsModel jobs{2, nullptr};
  RichAnalyzer analyzer;
  FrameAnalysisStore store{&jobs, &analyzer};
  QTemporaryDir dir;
};

}  // namespace

TEST_CASE("stats CSV: AT (a) and (b), a Range export equals the panel table and repeats byte for byte",
          "[fast][gui][stats]") {
  Fixture f;
  StatisticsModel model;
  model.setStore(&f.store);
  model.setScope(StatisticsModel::Range);
  model.setRangeFirst(0);
  model.setRangeLast(2);
  REQUIRE(model.framesAnalysed() == 3);

  REQUIRE(model.exportCsv(f.path("one.csv")));
  const std::string csv = read_file(f.path("one.csv"));
  check_rows_equal_panel(model, csv);
  for (int c = 0; c < ovt::analysis::kStatsChartCount; ++c) {  // the frame fills every chart
    CHECK(csv.find("\n" + std::string(ovt::analysis::histogram_name(static_cast<StatsChart>(c))) + ",") !=
          std::string::npos);
  }

  // (b): the same scope again, from this model and from a second one, after the chart and norm changed.
  model.setChart(StatisticsModel::QpHistogram);
  model.setNormalisation(2);
  REQUIRE(model.exportCsv(f.path("two.csv")));
  StatisticsModel other;
  other.setStore(&f.store);
  other.setRangeFirst(0);
  other.setRangeLast(2);
  other.setScope(StatisticsModel::Range);
  REQUIRE(other.exportCsv(f.path("three.csv")));
  CHECK(read_file(f.path("two.csv")) == csv);
  CHECK(read_file(f.path("three.csv")) == csv);

  // The core writer on the same frames gives the same bytes: the CLI and the panel share it.
  StatsAggregator core;
  for (const int i : {0, 1, 2}) {
    core.add(*f.store.get(frame_id(i)));
  }
  CHECK(ovt::analysis::stats_csv(core) == csv);
}

TEST_CASE("stats CSV: AT (c), every non-empty area_pct column sums to 100", "[fast][gui][stats]") {
  Fixture f;
  StatisticsModel model;
  model.setStore(&f.store);
  for (const int scope : {StatisticsModel::Frame, StatisticsModel::Selection, StatisticsModel::Range}) {
    INFO(scope);
    model.setFrame(1);
    model.setRangeFirst(0);
    model.setRangeLast(2);
    model.setSelectionRect(QRect(4, 4, 20, 24));
    model.setScope(scope);
    REQUIRE(model.exportCsv(f.path("c.csv")));
    std::map<std::string, double> sums;
    std::map<std::string, bool> empty;
    for (const CsvRow& row : parse(read_file(f.path("c.csv")))) {
      empty[row.histogram] = empty[row.histogram] || row.area_pct.empty();
      sums[row.histogram] += row.area_pct.empty() ? 0.0 : std::stod(row.area_pct);
    }
    REQUIRE_FALSE(sums.empty());
    for (const auto& [histogram, sum] : sums) {
      INFO(histogram);
      CHECK_FALSE(empty[histogram]);  // every chart of this frame has area
      CHECK(sum == Catch::Approx(100.0).margin(0.01));
    }
  }
}

TEST_CASE("stats CSV: the export with a Selection rectangle covers the cells the table shows", "[fast][gui][stats]") {
  Fixture f;
  StatisticsModel model;
  model.setStore(&f.store);
  model.setFrame(1);
  REQUIRE(model.exportCsv(f.path("frame.csv")));
  const std::string frame_csv = read_file(f.path("frame.csv"));

  model.setScope(StatisticsModel::Selection);
  model.setSelectionRect(QRect(4, 4, 20, 24));  // luma samples: cells x 1..5, y 1..6
  REQUIRE(model.exportCsv(f.path("selection.csv")));
  const std::string csv = read_file(f.path("selection.csv"));
  CHECK(csv != frame_csv);
  check_rows_equal_panel(model, csv);

  StatsAggregator core;
  core.add(*f.store.get(frame_id(1)), ovt::analysis::cell_rect_from_samples(4, 4, 20, 24));
  CHECK(ovt::analysis::stats_csv(core) == csv);
  // The 32x8 block is in the rectangle with 10 of its 16 cells, and its vector's centre (16, 20) too.
  CHECK(csv.find("\nblock_size,32x8,1,") != std::string::npos);
  CHECK(csv.find("\nmv_magnitude,>=64,") == std::string::npos);  // block 6's centre (8, 30) is outside
}

TEST_CASE("stats CSV: bin order and spelling, and the empty area field of a qp_hist histogram", "[fast][stats]") {
  const Bytes bytes = pack(rich_frame(0));
  StatsAggregator stats;
  stats.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(bytes.data()));
  const std::vector<CsvRow> rows = parse(ovt::analysis::stats_csv(stats));
  auto bins = [&rows](const std::string& histogram) {
    std::vector<std::string> out;
    for (const CsvRow& row : rows) {
      if (row.histogram == histogram) {
        out.push_back(row.bin);
      }
    }
    return out;
  };
  // Block and transform sizes by area, then width; pred_kind in enum order; >=64 last.
  CHECK(bins("block_size") == std::vector<std::string>{"4x8", "8x4", "8x16", "20x8", "16x16", "32x8"});
  CHECK(bins("tx_size") == std::vector<std::string>{"4x4", "8x8", "8x16", "16x16"});
  CHECK(bins("pred_kind") == std::vector<std::string>{"Intra", "Inter", "Skip"});
  CHECK(bins("mv_magnitude") == std::vector<std::string>{"0", "4", ">=64"});
  CHECK(bins("ref_index") == std::vector<std::string>{"0", "1", "2"});
  std::vector<std::string> order;
  for (const CsvRow& row : rows) {
    if (order.empty() || order.back() != row.histogram) {
      order.push_back(row.histogram);
    }
  }
  CHECK(order == std::vector<std::string>{"block_size", "pred_kind", "intra_mode_y", "intra_mode_c", "qp", "tx_size",
                                          "tx_type", "ref_index", "partition_type", "mv_magnitude"});
  for (const CsvRow& row : rows) {
    if (row.histogram == "mv_magnitude" && row.bin == "4") {
      CHECK(row.count == "2");  // block 1's L1 vector and block 3's vector
    }
  }

  // A frame with only the QP histogram: counts, no area, so the field is empty.
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.qp_hist.assign(52, 0);
  fa.qp_hist[27] = 153;
  fa.qp_hist[30] = 7;
  const Bytes qp_only = pack(fa);
  StatsAggregator hist;
  hist.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(qp_only.data()));
  CHECK(ovt::analysis::stats_csv(hist) == "histogram,bin,count,area_pct\nqp,27,153,\nqp,30,7,\n");
  CHECK(ovt::analysis::stats_csv(StatsAggregator{}) == "histogram,bin,count,area_pct\n");
}

namespace {

// A numpunct that groups thousands with an apostrophe and uses ',' as the decimal point.
class GroupingPunct final : public std::numpunct<char> {
 protected:
  [[nodiscard]] char do_thousands_sep() const override { return '\''; }
  [[nodiscard]] char do_decimal_point() const override { return ','; }
  [[nodiscard]] std::string do_grouping() const override { return "\3"; }
};

}  // namespace

TEST_CASE("stats CSV: the writer ignores the stream's locale", "[fast][stats]") {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.qp_hist.assign(52, 0);
  fa.qp_hist[27] = 1234567;  // a count of 1000 or more, which a grouping locale would print as 1'234'567
  const Bytes bytes = pack(fa);
  StatsAggregator stats;
  stats.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(bytes.data()));
  const Bytes rich = pack(rich_frame(0));
  for (int i = 0; i < 400; ++i) {  // 400 frames: block counts in the thousands and fractional percentages
    stats.add(*flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(rich.data()));
  }

  std::ostringstream grouped;
  grouped.imbue(std::locale(std::locale::classic(), new GroupingPunct));  // the locale owns the facet
  ovt::analysis::write_stats_csv(grouped, stats);
  const std::string expected = ovt::analysis::stats_csv(stats);
  CHECK(grouped.str() == expected);
  CHECK(expected.find("\nqp,27,1234567,") != std::string::npos);
  CHECK(expected.find('\'') == std::string::npos);
}

TEST_CASE("stats CSV: percentages in the §12.1.4 number form", "[fast][stats]") {
  CHECK(ovt::analysis::percent_text(100.0) == "100");
  CHECK(ovt::analysis::percent_text(12.5) == "12.5");
  CHECK(ovt::analysis::percent_text(100.0 / 3.0) == "33.333333");
  CHECK(ovt::analysis::percent_text(2.0 / 3.0) == "0.666667");
  CHECK(ovt::analysis::percent_text(0.0000004) == "0");
  CHECK(ovt::analysis::percent_text(-0.0) == "0");
  CHECK(ovt::analysis::percent_text(0.0) == "0");
}

TEST_CASE("stats CSV: WI-2.524b AT1, the panel's Range export equals ovt stats --order decode", "[fast][gui][stats]") {
#if !defined(OVT_TEST_OVT_EXE) || !defined(OVT_MOCK_PLUGIN_ROOT)
  SKIP("built without the ovt CLI or the mock analysis plugin");
#else
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  // The H.264 index_builder seed with I, P and B frames (the seed's first byte is the fuzzer's selector).
  std::ifstream seed(std::filesystem::path(OVT_TEST_SEEDS_DIR) / "seed_2_h264_bframes.bin", std::ios::binary);
  const std::string bytes{std::istreambuf_iterator<char>(seed), std::istreambuf_iterator<char>()};
  REQUIRE(bytes.size() > 1);
  const std::string file = dir.filePath(QStringLiteral("b.264")).toStdString();
  const std::string stream = bytes.substr(1);
  std::ofstream(file, std::ios::binary).write(stream.data(), static_cast<std::streamsize>(stream.size()));
  const std::string plugin_dir = std::string(OVT_MOCK_PLUGIN_ROOT) + "/mock";

  // The panel side: the production analyzer over an analysis session of the mock plugin.
  REQUIRE(ovt_plugins_add_search_path(plugin_dir.c_str()) == OVT_OK);
  REQUIRE(ovt_analysis_rescan_plugins() == OVT_OK);
  ovt_File* f = nullptr;
  REQUIRE(ovt_file_open(file.c_str(), &f) == OVT_OK);
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(f, &c) == OVT_OK);
  ovt_Stream* s = nullptr;
  REQUIRE(ovt_stream_open(c, -1, &s) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(s, nullptr, &index) == OVT_OK);
  ovt_buffer_free(&index);
  ovt_Analysis* analysis = nullptr;
  REQUIRE(ovt_analysis_open(s, "mock", &analysis) == OVT_OK);
  QString panel;
  {
    ovt::app::CoreFrameAnalyzer analyzer(analysis);
    JobsModel jobs{2, nullptr};
    FrameAnalysisStore store(&jobs, &analyzer);
    StatisticsModel model;
    model.setStore(&store);
    model.setRangeFirst(2);
    model.setRangeLast(9);
    model.setScope(StatisticsModel::Range);  // analyses the missing frames of the range, one job at a time
    REQUIRE(spin_until([&] { return model.framesAnalysed() == 8; }, 30s));
    panel = dir.filePath(QStringLiteral("panel.csv"));
    REQUIRE(model.exportCsv(panel));
  }
  ovt_analysis_close(analysis);
  ovt_stream_close(s);
  ovt_container_close(c);
  ovt_file_close(f);

  QProcess ovt;
  ovt.setProgram(QStringLiteral(OVT_TEST_OVT_EXE));
  ovt.setArguments({QStringLiteral("stats"), QString::fromStdString(file), QStringLiteral("--frames"),
                    QStringLiteral("2-9"), QStringLiteral("--order"), QStringLiteral("decode"),
                    QStringLiteral("--format"), QStringLiteral("csv"), QStringLiteral("--plugin"),
                    QStringLiteral("mock"), QStringLiteral("--plugin-dir"), QString::fromStdString(plugin_dir),
                    QStringLiteral("-o"), dir.filePath(QStringLiteral("cli.csv"))});
  ovt.start();
  REQUIRE(ovt.waitForFinished(60000));
  INFO(ovt.readAllStandardError().toStdString());
  REQUIRE(ovt.exitStatus() == QProcess::NormalExit);
  REQUIRE(ovt.exitCode() == 0);
  const std::string panel_csv = read_file(panel);
  CHECK(read_file(dir.filePath(QStringLiteral("cli.csv"))) == panel_csv);
  CHECK(panel_csv.starts_with("histogram,bin,count,area_pct\nqp,"));
#endif
}
