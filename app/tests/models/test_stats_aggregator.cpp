// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of StatsAggregator and StatisticsModel (WI-2.485; chapter 11 §11.3.12). Acceptance test 1: the "Pred kind by
// area" percentages equal the per-cell counts over the total. Acceptance test 2: a Range over 10 frames of which 4
// are unanalysed runs the analysis jobs and the table refreshes after each arrival.
//
// SPEC-ASSUMPTION(#243): the frames are in-memory FrameAnalysis buffers of the shape of syn_h265_gop60_1080p (a
// 480 x 270 cell grid); the app has no file-open chain yet, so there is no corpus loader to produce the real ones.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QObject>
#include <QTemporaryDir>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "analysis/stats_csv.h"
#include "flatbuffers/flatbuffers.h"
#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stats_aggregator.h"
#include "models/stream_index_adapter.h"
#include "ovt/cxx/model/yuview_csv.hpp"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

namespace {

using namespace std::chrono_literals;
using Catch::Approx;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::StatsAggregator;
using ovt::app::StatsChart;
using ovt::app::StatsNorm;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kIntra = 1;
constexpr std::uint8_t kInter = 2;

Bytes pack(const ovt::fb::FrameAnalysisT& analysis) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &analysis));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

const ovt::fb::FrameAnalysis* root(const Bytes& bytes) {
  return flatbuffers::GetRoot<ovt::fb::FrameAnalysis>(bytes.data());
}

void add_block(ovt::fb::FrameAnalysisT& fa, std::uint32_t id, int x, int y, int cells, std::uint8_t pred,
               std::uint32_t partition) {
  auto block = std::make_unique<ovt::fb::BlockT>();
  block->id = id;
  block->kind = ovt::fb::BlockKind::CU;
  block->rect = std::make_unique<ovt::fb::Rect>(x * 4, y * 4, cells * 4, cells * 4);
  block->pred = static_cast<ovt::fb::PredKind>(pred);
  block->partition_type = static_cast<std::uint8_t>(partition);
  fa.blocks.push_back(std::move(block));
}

// An 8 x 4 cell frame: one 4 x 4 cell Intra block (16 cells) on the left, sixteen 1-cell Inter blocks on the right.
// Every cell costs 8 (x8) bits, so bits follow area.
ovt::fb::FrameAnalysisT two_class_frame() {
  ovt::fb::FrameAnalysisT fa;
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = 8;
  fa.grid->cells_h = 4;
  add_block(fa, 0, 0, 0, 4, kIntra, 3);
  std::uint32_t next = 1;
  for (int y = 0; y < 4; ++y) {
    for (int x = 4; x < 8; ++x) {
      add_block(fa, next++, x, y, 1, kInter, 1);
    }
  }
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 8; ++x) {
      const bool left = x < 4;
      fa.grid->block_id.push_back(left ? 0U : static_cast<std::uint32_t>(1 + (y * 4) + (x - 4)));
      fa.grid->pred.push_back(left ? kIntra : kInter);
      fa.grid->qp.push_back(left ? 30 : 40);
      fa.grid->bits_x8.push_back(8);
    }
  }
  return fa;
}

const ovt::app::StatsRow& row_of(const ovt::app::StatsTable& table, std::int32_t key) {
  for (const auto& row : table.rows) {
    if (row.key == key) {
      return row;
    }
  }
  FAIL("no row with key " << key);
  return table.rows.front();
}

}  // namespace

TEST_CASE("StatsAggregator: Pred kind by area equals the per-cell counts over the total", "[fast][gui][stats]") {
  // 1080p: 480 x 270 cells, 2 x 2 cell blocks whose kind follows a pattern; the expected counts are taken from the
  // grid itself, cell by cell.
  ovt::fb::FrameAnalysisT fa;
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = 480;
  fa.grid->cells_h = 270;
  std::array<std::uint64_t, 7> expected{};
  for (int y = 0; y < 270; ++y) {
    for (int x = 0; x < 480; ++x) {
      const auto kind = static_cast<std::uint8_t>(((x / 2) + (3 * (y / 2)) + (x / 97)) % 4);
      fa.grid->pred.push_back(kind);
      ++expected[kind];
    }
  }
  const Bytes bytes = pack(fa);
  StatsAggregator agg;
  agg.add(*root(bytes));

  const auto table = agg.table(StatsChart::PredKind);
  REQUIRE(table.available);
  CHECK(table.total_area_cells == std::uint64_t{480} * 270);
  double sum = 0;
  for (std::uint8_t kind = 0; kind < 4; ++kind) {
    const auto& row = row_of(table, kind);
    CHECK(row.area_cells == expected[kind]);
    const double percent = table.percent(row, StatsNorm::Area);
    CHECK(percent == Approx(100.0 * static_cast<double>(expected[kind]) / (480.0 * 270.0)).epsilon(1e-12));
    sum += percent;
  }
  CHECK(sum == Approx(100.0));
  CHECK(row_of(table, kInter).label == "Inter");
}

TEST_CASE("StatsAggregator: area and count differ, a block counts once", "[fast][gui][stats]") {
  const Bytes bytes = pack(two_class_frame());
  StatsAggregator agg;
  agg.add(*root(bytes));
  const auto pred = agg.table(StatsChart::PredKind);
  CHECK(row_of(pred, kIntra).count == 1);
  CHECK(row_of(pred, kInter).count == 16);
  CHECK(row_of(pred, kIntra).area_cells == 16);
  CHECK(row_of(pred, kInter).area_cells == 16);
  CHECK(pred.percent(row_of(pred, kIntra), StatsNorm::Area) == Approx(50.0));
  CHECK(pred.percent(row_of(pred, kIntra), StatsNorm::Count) == Approx(100.0 / 17.0));
  CHECK(pred.percent(row_of(pred, kIntra), StatsNorm::Bits) == Approx(50.0));

  const auto sizes = agg.table(StatsChart::BlockSize);
  REQUIRE(sizes.available);
  CHECK(row_of(sizes, (16 << 16) | 16).label == "16x16");
  CHECK(row_of(sizes, (16 << 16) | 16).count == 1);
  CHECK(row_of(sizes, (4 << 16) | 4).count == 16);
  const auto partition = agg.table(StatsChart::PartitionType);
  CHECK(row_of(partition, 3).area_cells == 16);
  const auto qp = agg.table(StatsChart::QpHistogram);
  CHECK(row_of(qp, 30).area_cells == 16);
  CHECK(row_of(qp, 40).label == "QP 40");
}

TEST_CASE("StatsAggregator: a region keeps its cells, and a block once", "[fast][gui][stats]") {
  const Bytes bytes = pack(two_class_frame());
  // Samples x 8..24, y 0..8: cells x 2..5, y 0..1 -> Intra cells (2,0) (3,0) (2,1) (3,1), Inter cells (4,0) (5,0) (4,1)
  // (5,1).
  StatsAggregator agg;
  agg.add(*root(bytes), ovt::app::cell_rect_from_samples(8, 0, 16, 8));
  const auto pred = agg.table(StatsChart::PredKind);
  CHECK(row_of(pred, kIntra).area_cells == 4);
  CHECK(row_of(pred, kIntra).count == 1);
  CHECK(row_of(pred, kInter).area_cells == 4);
  CHECK(row_of(pred, kInter).count == 4);
  CHECK(pred.total_area_cells == 8);
}

TEST_CASE("StatsAggregator: fields a plugin did not report are n/a", "[fast][gui][stats]") {
  ovt::fb::FrameAnalysisT fa;
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = 2;
  fa.grid->cells_h = 1;
  fa.grid->pred = {kIntra, kInter};
  const Bytes bytes = pack(fa);
  StatsAggregator agg;
  agg.add(*root(bytes));
  CHECK(agg.table(StatsChart::PredKind).available);
  CHECK_FALSE(agg.table(StatsChart::BlockSize).available);
  CHECK_FALSE(agg.table(StatsChart::IntraModeY).available);
  CHECK_FALSE(agg.table(StatsChart::MvMagnitude).available);
  CHECK(agg.table(StatsChart::TxSize).rows.empty());
}

TEST_CASE("StatsAggregator: motion vector magnitude and scatter, merge adds frames", "[fast][gui][stats]") {
  ovt::fb::FrameAnalysisT fa;
  for (const auto& [x, y] : {std::pair{48, -64}, std::pair{0, 0}, std::pair{16000, 0}}) {
    auto mv = std::make_unique<ovt::fb::MotionVectorT>();
    mv->mv_x = static_cast<std::int16_t>(x);
    mv->mv_y = static_cast<std::int16_t>(y);
    mv->rect = std::make_unique<ovt::fb::Rect>(x == 0 ? 64 : 0, 0, 8, 8);
    fa.mvs.push_back(std::move(mv));
  }
  const Bytes bytes = pack(fa);
  StatsAggregator one;
  one.add(*root(bytes));
  const auto mags = one.table(StatsChart::MvMagnitude);
  CHECK(row_of(mags, 5).count == 1);  // (3, -4) samples: magnitude 5
  CHECK(row_of(mags, 0).count == 1);
  CHECK(row_of(mags, ovt::app::kMvMagnitudeMax).label == ">= 64 px");
  const auto bins = one.scatter();
  REQUIRE(bins.size() == 3);

  StatsAggregator two;
  two.add(*root(bytes));
  two.merge(one);
  CHECK(two.frames() == 2);
  CHECK(row_of(two.table(StatsChart::MvMagnitude), 5).count == 2);

  StatsAggregator region;  // only the vector whose block centre is in cells x 0..1
  region.add(*root(bytes), ovt::app::cell_rect_from_samples(0, 0, 8, 8));
  CHECK(region.table(StatsChart::MvMagnitude).total_count == 2);
}

namespace {

// Delivers a FrameAnalysis of an 8 x 8 cell grid, all Inter, with the FrameInfo the CSV exporter needs.
class GridAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  ovt_status analyse(int decode_index, ovt_Job* /*job*/, Bytes& out) override {
    ovt::fb::FrameAnalysisT fa;
    fa.schema_version = 1;
    fa.frame = std::make_unique<ovt::fb::FrameInfoT>();
    fa.frame->id = std::make_unique<ovt::fb::FrameId>(decode_index, decode_index);
    fa.frame->shown = true;
    fa.frame->coded_size = std::make_unique<ovt::fb::Rect>(0, 0, 32, 32);
    fa.grid = std::make_unique<ovt::fb::CellGridT>();
    fa.grid->cells_w = 8;
    fa.grid->cells_h = 8;
    fa.grid->pred.assign(64, kInter);
    fa.grid->qp.assign(64, static_cast<std::int16_t>(20 + decode_index));
    out = pack(fa);
    return OVT_OK;
  }
};

FrameId frame_id(int decode_index) {
  FrameId id;
  id.decode_index = decode_index;
  id.display_index = decode_index;
  return id;
}

}  // namespace

TEST_CASE("StatisticsModel: a Range with unanalysed frames analyses them and refreshes after each arrival",
          "[fast][gui][stats]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  GridAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  for (int i = 0; i < 6; ++i) {
    store.request(frame_id(i), true);
    REQUIRE(spin_until([&] { return store.contains(frame_id(i)); }, 3s));
  }
  const int started_before = store.jobsStarted();

  ovt::app::StatisticsModel model;
  model.setStore(&store);
  model.setRangeFirst(0);
  model.setRangeLast(9);
  model.setChart(ovt::app::StatisticsModel::PredKind);
  std::vector<int> seen;
  QObject::connect(&model, &ovt::app::StatisticsModel::resultChanged, &model,
                   [&] { seen.push_back(model.framesAnalysed()); });
  model.setScope(ovt::app::StatisticsModel::Range);
  CHECK(model.framesInScope() == 10);
  CHECK(model.framesAnalysed() == 6);
  CHECK(model.analysing());

  REQUIRE(spin_until([&] { return model.framesAnalysed() == 10; }, 5s));
  CHECK_FALSE(model.analysing());
  CHECK(store.jobsStarted() - started_before == 4);  // one job per missing frame, nothing else
  // Incremental: the chart saw 6, then 7, 8, 9, 10 analysed frames, never a jump.
  int last = 6;  // the frames analysed before the scope changed
  for (const int n : seen) {
    CHECK(n >= last);
    CHECK(n - last <= 1);
    last = n;
  }
  CHECK(last == 10);
  const auto table = model.aggregate().table(StatsChart::PredKind);
  CHECK(table.total_area_cells == std::uint64_t{10} * 64);
  CHECK(row_of(table, kInter).area_cells == 640);
  REQUIRE(model.rows().size() == 1);
  CHECK(model.rows().front().toMap().value(QStringLiteral("areaPercent")).toDouble() == Approx(100.0));
}

TEST_CASE("StatisticsModel: the Frame scope follows the frame and the Selection scope its rectangle",
          "[fast][gui][stats]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  GridAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  store.request(frame_id(3), true);
  REQUIRE(spin_until([&] { return store.contains(frame_id(3)); }, 3s));

  ovt::app::StatisticsModel model;
  model.setStore(&store);
  model.setFrame(3);
  CHECK(model.framesAnalysed() == 1);
  CHECK(model.aggregate().table(StatsChart::PredKind).total_area_cells == 64);
  model.setScope(ovt::app::StatisticsModel::Selection);
  model.setSelectionRect(QRect(0, 0, 16, 8));  // 4 x 2 cells
  CHECK(model.aggregate().table(StatsChart::PredKind).total_area_cells == 8);
  model.setScope(ovt::app::StatisticsModel::Frame);
  CHECK(model.aggregate().table(StatsChart::PredKind).total_area_cells == 64);
  model.setChart(ovt::app::StatisticsModel::IntraModeY);
  CHECK_FALSE(model.available());
}

TEST_CASE("StatisticsModel: CSV export is the core's statistics CSV writer", "[fast][gui][stats]") {
  // SPEC-ASSUMPTION(#1288): the panel's Export CSV writes the §12.2.20 statistics CSV of its scope (WI-2.524a).
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  GridAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  for (const int i : {1, 0}) {  // arrival order is not display order
    store.request(frame_id(i), true);
    REQUIRE(spin_until([&] { return store.contains(frame_id(i)); }, 3s));
  }

  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("stats.csv"));
  ovt::app::StatisticsModel model;
  CHECK_FALSE(model.exportCsv(path));  // no store yet
  model.setStore(&store);
  model.setScope(ovt::app::StatisticsModel::Range);
  model.setRangeFirst(0);
  model.setRangeLast(1);
  REQUIRE(model.framesAnalysed() == 2);
  REQUIRE(model.exportCsv(path));

  std::ifstream in(path.toStdString(), std::ios::binary);
  const std::string actual{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  CHECK(actual == ovt::analysis::stats_csv(model.aggregate()));
  CHECK(actual.starts_with("histogram,bin,count,area_pct\n"));
  CHECK_FALSE(model.exportCsv(dir.filePath(QStringLiteral("missing/dir/stats.csv"))));
}

// Moved from the panel export test above when the panel stopped writing YUView CSV (#1288 ruling, condition a): the
// same frames, in either arrival order, give the same YUView CSV from the core writer of WI-0.089.
TEST_CASE("yuview_csv: the store's frames export in display order whatever their arrival order", "[fast][gui][stats]") {
  ovt::app::testing::qt_app();
  JobsModel jobs(2, nullptr);
  GridAnalyzer analyzer;
  FrameAnalysisStore store(&jobs, &analyzer);
  for (const int i : {1, 0}) {
    store.request(frame_id(i), true);
    REQUIRE(spin_until([&] { return store.contains(frame_id(i)); }, 3s));
  }

  ovt::fb::StreamIndexT index;
  index.codec = ovt::fb::Codec::H265;
  index.schema_version = 1;
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::StreamIndex::Pack(builder, &index));
  const std::span<const std::uint8_t> index_bytes(builder.GetBufferPointer(), builder.GetSize());
  auto handle = ovt::app::StreamIndexHandle::adopt({index_bytes.begin(), index_bytes.end()});
  REQUIRE(handle != nullptr);

  const ovt::fb::FrameAnalysis* f0 = store.get(frame_id(0));
  const ovt::fb::FrameAnalysis* f1 = store.get(frame_id(1));
  REQUIRE(f0 != nullptr);
  REQUIRE(f1 != nullptr);
  ovt::model::YuviewOptions options;
  options.basename = "clip";
  options.fps = 30.0;
  const std::vector<const ovt::fb::FrameAnalysis*> in_display_order{f0, f1};
  const std::vector<const ovt::fb::FrameAnalysis*> in_arrival_order{f1, f0};
  std::ostringstream display_order;
  ovt::model::write_yuview_csv(display_order, handle->index(), in_display_order, options);
  std::ostringstream arrival_order;
  ovt::model::write_yuview_csv(arrival_order, handle->index(), in_arrival_order, options);
  CHECK(arrival_order.str() == display_order.str());
  CHECK(display_order.str().starts_with("%;"));
}

TEST_CASE("StatisticsModel: AT1 and AT2 on syn_h265_gop60_1080p through the file-open chain",
          "[gui][stats][needs-corpus]") {
  ovt::app::testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h265_gop60_1080p");
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(ovt::app::coreStreamApi());
  sessions.bind(&project, &jobs, &host, &selection);
  project.openFile(QString::fromStdString(clip.string()));
  auto* session = sessions.session(project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; }, 60s));
  REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
  if (host.store() == nullptr) {
    SKIP("no analysis plugin for H.265 in this build");
  }

  ovt::app::StatisticsModel model;
  model.bindSessions(&sessions);
  model.setStore(host.store());
  model.setFrame(0);  // Auto-analyse is on: the frame is analysed
  REQUIRE(spin_until([&] { return model.framesAnalysed() == 1; }, 120s));
  const ovt::fb::FrameAnalysis* analysis = host.store()->get(frame_id(0));
  REQUIRE(analysis != nullptr);
  REQUIRE(analysis->grid() != nullptr);
  REQUIRE(analysis->grid()->pred() != nullptr);
  std::map<int, std::uint64_t> cells;
  for (const std::uint8_t kind : *analysis->grid()->pred()) {
    ++cells[kind];
  }
  const auto table = model.aggregate().table(StatsChart::PredKind);
  REQUIRE(table.available);
  for (const auto& [kind, n] : cells) {  // AT1: percentages by area are per-cell counts over the total
    const auto& row = row_of(table, kind);
    CHECK(row.area_cells == n);
    CHECK(table.percent(row, StatsNorm::Area) ==
          Approx(100.0 * static_cast<double>(n) / static_cast<double>(analysis->grid()->pred()->size())));
  }

  model.setRangeFirst(0);  // AT2: the missing frames of the range are analysed, one job at a time
  model.setRangeLast(9);
  model.setScope(ovt::app::StatisticsModel::Range);
  REQUIRE(spin_until([&] { return model.framesAnalysed() == 10; }, 300s));
  const QString csv = dir.filePath(QStringLiteral("stats.csv"));
  CHECK(model.exportCsv(csv));
  project.closeAll();
}
