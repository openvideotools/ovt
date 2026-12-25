// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of BlockGridModel (WI-2.483; chapter 11 §11.3.10): AT1 (a 32x32 CU in the Residual stage shows the 1024 signed
// values of the plane blob at the rect), AT2 (the hex toggle renders `0x…`), plus statistics, chroma scaling, the
// states, probe hand-over and the B / A - B grids. Frames and plane blobs are in memory; the analyzer is a fake.

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "flatbuffers/flatbuffers.h"
#include "models/block_grid_model.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::BlockGridModel;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::SelectionModel;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

constexpr int kW = 1088;  // coded size of the fake frame (a multiple of 64)
constexpr int kH = 512;
constexpr int kStageResidual = 2;
constexpr int kStageRecon = 0;
constexpr int kStagePred = 1;

std::size_t index(int a, int b) {
  return static_cast<std::size_t>(a) * static_cast<std::size_t>(b);
}

// The residual plane: signed 16-bit, value (x * 7 + y * 13 + bias) % 201 - 100 (negative and positive, deterministic).
std::int16_t residual_at(int x, int y, int bias) {
  return static_cast<std::int16_t>(((x * 7) + (y * 13) + bias) % 201 - 100);
}

Bytes residual_plane(int w, int h, int bias) {
  Bytes bytes(index(w, h) * 2);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const auto v = static_cast<std::uint16_t>(residual_at(x, y, bias));
      const std::size_t i = (index(w, y) + static_cast<std::size_t>(x)) * 2;
      bytes[i] = static_cast<std::uint8_t>(v & 0xFF);
      bytes[i + 1] = static_cast<std::uint8_t>(v >> 8);
    }
  }
  return bytes;
}

std::uint8_t recon_at(int x, int y) {
  return static_cast<std::uint8_t>((x + (3 * y)) % 256);
}

Bytes recon_plane(int w, int h) {
  Bytes bytes(index(w, h));
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      bytes[index(w, y) + static_cast<std::size_t>(x)] = recon_at(x, y);
    }
  }
  return bytes;
}

std::unique_ptr<ovt::fb::PlaneRefT> plane_ref(ovt::fb::PlaneStage stage, int plane, int w, int h, int sample_bytes,
                                              bool is_signed, int bit_depth, std::string blob) {
  auto ref = std::make_unique<ovt::fb::PlaneRefT>();
  ref->stage = stage;
  ref->plane = static_cast<std::uint8_t>(plane);
  ref->width = static_cast<std::uint32_t>(w);
  ref->height = static_cast<std::uint32_t>(h);
  ref->stride_bytes = static_cast<std::uint32_t>(w * sample_bytes);
  ref->bit_depth = static_cast<std::uint8_t>(bit_depth);
  ref->sample_bytes = static_cast<std::uint8_t>(sample_bytes);
  ref->is_signed = is_signed;
  ref->blob_id = std::move(blob);
  return ref;
}

std::unique_ptr<ovt::fb::BlockT> make_block(std::uint32_t id, int parent, ovt::fb::BlockKind kind, int x, int y, int w,
                                            int h) {
  auto block = std::make_unique<ovt::fb::BlockT>();
  block->id = id;
  block->parent = parent;
  block->kind = kind;
  block->rect = std::make_unique<ovt::fb::Rect>(x, y, w, h);
  return block;
}

// CTU 0 > CU 1 (32x32 @ 1056,480). `with_residual` false leaves the Residual stage out (a plugin that cannot export
// it).
Bytes frame_with_planes(const std::string& prefix, bool with_residual) {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.frame = std::make_unique<ovt::fb::FrameInfoT>();
  fa.frame->coded_size = std::make_unique<ovt::fb::Rect>(0, 0, kW, kH);
  fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::CTU, 1024, 448, 64, 64));
  fa.blocks.push_back(make_block(1, 0, ovt::fb::BlockKind::CU, 1056, 480, 32, 32));
  fa.planes.push_back(plane_ref(ovt::fb::PlaneStage::Reconstruction, 0, kW, kH, 1, false, 8, prefix + "recon/y"));
  fa.planes.push_back(
      plane_ref(ovt::fb::PlaneStage::Reconstruction, 1, kW / 2, kH / 2, 1, false, 8, prefix + "recon/u"));
  if (with_residual) {
    fa.planes.push_back(plane_ref(ovt::fb::PlaneStage::Residual, 0, kW, kH, 2, true, 8, prefix + "resid/y"));
  }
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &fa));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

class PlaneAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  Bytes frame;
  std::map<std::string, Bytes> planes;
  // Runs inside analyse(), on the job's thread: a re-analysis that puts planes back does it before the job ends, so
  // the test does not race the end of the job (which is reported at once, WI-1.470).
  std::function<void(std::map<std::string, Bytes>&)> on_analyse;

  ovt_status analyse(int /*decode_index*/, ovt_Job* /*job*/, Bytes& out) override {
    out = frame;
    if (on_analyse) {
      const std::scoped_lock lock(mutex_);
      on_analyse(planes);
    }
    return OVT_OK;
  }
  bool read_plane(const std::string& blob_id, Bytes& out) override {
    const std::scoped_lock lock(mutex_);
    const auto found = planes.find(blob_id);
    if (found == planes.end()) {
      return false;
    }
    out = found->second;
    return true;
  }

 private:
  std::mutex mutex_;
};

struct Fixture {
  JobsModel jobs{2, nullptr};
  PlaneAnalyzer analyzer;
  PlaneAnalyzer b_analyzer;
  std::unique_ptr<FrameAnalysisStore> store;
  std::unique_ptr<FrameAnalysisStore> b_store;
  SelectionModel selection;
  BlockGridModel model;

  explicit Fixture(bool with_residual = true, bool analysed = true) {
    ovt::app::testing::qt_app();
    analyzer.frame = frame_with_planes("a/", with_residual);
    analyzer.planes["a/recon/y"] = recon_plane(kW, kH);
    analyzer.planes["a/recon/u"] = recon_plane(kW / 2, kH / 2);
    analyzer.planes["a/resid/y"] = residual_plane(kW, kH, 0);
    b_analyzer.frame = frame_with_planes("b/", true);
    b_analyzer.planes["b/recon/y"] = recon_plane(kW, kH);
    b_analyzer.planes["b/resid/y"] = residual_plane(kW, kH, 11);
    store = std::make_unique<FrameAnalysisStore>(&jobs, &analyzer);
    b_store = std::make_unique<FrameAnalysisStore>(&jobs, &b_analyzer);
    model.setStore(store.get());
    model.setSelection(&selection);
    selection.setFrame(FrameId{5, 5}, QStringLiteral("test"));
    selection.setBlock(1, 1, QStringLiteral("test"));
    if (analysed) {
      store->request(FrameId{5, 5}, true);
      REQUIRE(spin_until([&] { return store->contains(FrameId{5, 5}); }, 3s));
    }
  }
  Fixture(const Fixture&) = delete;
  Fixture& operator=(const Fixture&) = delete;

  void attach_b() {
    b_store->request(FrameId{7, 7}, true);
    REQUIRE(spin_until([&] { return b_store->contains(FrameId{7, 7}); }, 3s));
    model.setBStore(b_store.get());
    model.setBDecodeIndex(7);
  }
};

}  // namespace

TEST_CASE("BlockGrid: a 32x32 CU in the Residual stage shows the 1024 signed plane values at the rect",
          "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageResidual);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  REQUIRE(f.model.rowCount() == 32);
  REQUIRE(f.model.columnCount() == 32);
  CHECK(f.model.isSigned());
  int negatives = 0;
  for (int r = 0; r < 32; ++r) {
    for (int c = 0; c < 32; ++c) {
      // The expectation reads the blob bytes directly (little-endian int16 at the rect), not the generator.
      const Bytes& blob = f.analyzer.planes.at("a/resid/y");
      const std::size_t i = (index(kW, 480 + r) + static_cast<std::size_t>(1056 + c)) * 2;
      const auto expected = static_cast<std::int16_t>(blob[i] | (blob[i + 1] << 8));
      CHECK(f.model.value(r, c) == expected);
      CHECK(f.model.data(f.model.index(r, c), Qt::DisplayRole).toString() == QString::number(expected));
      negatives += expected < 0 ? 1 : 0;
    }
  }
  CHECK(negatives > 0);  // the grid keeps raw signed integers (no mid-grey offset)
  CHECK(f.model.headerData(0, Qt::Horizontal).toInt() == 1056);
  CHECK(f.model.headerData(31, Qt::Vertical).toInt() == 511);
}

TEST_CASE("BlockGrid: the hex toggle renders 0x values, with a sign for negatives", "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageResidual);
  const std::int64_t v = f.model.value(0, 0);
  f.model.setHex(true);
  const QString text = f.model.data(f.model.index(0, 0), Qt::DisplayRole).toString();
  CHECK(text == (v < 0 ? QStringLiteral("-0x%1") : QStringLiteral("0x%1"))
                    .arg(QString::number(static_cast<qulonglong>(v < 0 ? -v : v), 16).toUpper()));
  for (int r = 0; r < 32; ++r) {
    for (int c = 0; c < 32; ++c) {
      const QString t = f.model.data(f.model.index(r, c), Qt::DisplayRole).toString();
      CHECK((t.startsWith(QStringLiteral("0x")) || t.startsWith(QStringLiteral("-0x"))));
    }
  }
  f.model.setHex(false);
  CHECK(f.model.data(f.model.index(0, 0), Qt::DisplayRole).toString() == QString::number(v));
}

TEST_CASE("BlockGrid: mean, min, max and energy are those of the grid", "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageResidual);
  double sum = 0.0;
  double energy = 0.0;
  int lo = 1 << 20;
  int hi = -(1 << 20);
  for (int y = 480; y < 512; ++y) {
    for (int x = 1056; x < 1088; ++x) {
      const int v = residual_at(x, y, 0);
      sum += v;
      energy += static_cast<double>(v) * v;
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  CHECK(f.model.mean() == sum / 1024.0);
  CHECK(f.model.minimum() == lo);
  CHECK(f.model.maximum() == hi);
  CHECK(f.model.energy() == energy);
  CHECK(f.model.statsText().startsWith(QStringLiteral("mean ")));
}

TEST_CASE("BlockGrid: chroma planes use the luma rect scaled by the subsampling, and a cell moves the probe",
          "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageRecon);
  f.model.setPlane(1);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  CHECK(f.model.rowCount() == 16);
  CHECK(f.model.columnCount() == 16);
  CHECK_FALSE(f.model.isSigned());
  CHECK(f.model.headerData(0, Qt::Horizontal).toInt() == 528);
  f.model.probeCell(2, 3);
  CHECK(f.selection.probe() == QPoint((528 + 3) * 2, (240 + 2) * 2));
}

TEST_CASE("BlockGrid: states for no block, an unanalysed frame and a stage the plugin does not export",
          "[fast][gui][block-samples]") {
  {
    const Fixture f(true, false);
    CHECK(f.model.state() == QStringLiteral("pending"));
    CHECK(f.model.rowCount() == 0);
  }
  {
    Fixture f(false, true);
    f.model.setStage(kStageResidual);
    CHECK(f.model.state() == QStringLiteral("unavailable"));
    f.model.setStage(kStagePred);
    CHECK(f.model.state() == QStringLiteral("unavailable"));
    // The stage list marks what the frame has: Reconstruction yes, Residual no.
    const auto stages = f.model.stages();
    REQUIRE(stages.size() == BlockGridModel::kStageCount);
    CHECK(stages[0].toMap().value(QStringLiteral("available")).toBool());
    CHECK_FALSE(stages[2].toMap().value(QStringLiteral("available")).toBool());
    CHECK_FALSE(stages[2].toMap().value(QStringLiteral("tooltip")).toString().isEmpty());
  }
  {
    Fixture f;
    f.selection.clearBlock(QStringLiteral("test"));
    CHECK(f.model.state() == QStringLiteral("none"));
  }
}

TEST_CASE("BlockGrid: Compare with B adds the B grid and the A - B grid", "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageResidual);
  CHECK_FALSE(f.model.hasB());
  f.model.setSource(BlockGridModel::SourceB);
  CHECK(f.model.state() == QStringLiteral("noB"));
  f.attach_b();
  CHECK(f.model.hasB());
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  CHECK(f.model.value(4, 5) == residual_at(1056 + 5, 480 + 4, 11));
  f.model.setSource(BlockGridModel::SourceDiff);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  CHECK(f.model.isSigned());
  for (int r = 0; r < 32; r += 7) {
    for (int c = 0; c < 32; c += 5) {
      CHECK(f.model.value(r, c) == residual_at(1056 + c, 480 + r, 0) - residual_at(1056 + c, 480 + r, 11));
    }
  }
}

TEST_CASE("BlockGrid: TSV and CSV export carry the displayed values with coordinates", "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageRecon);
  const QString tsv = f.model.tsv();
  const QStringList lines = tsv.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  REQUIRE(lines.size() == 33);
  CHECK(lines[0].startsWith(QStringLiteral("y\\x\t1056\t1057")));
  CHECK(lines[1].startsWith(QStringLiteral("480\t%1\t").arg(recon_at(1056, 480))));
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("grid.csv"));
  REQUIRE(f.model.exportCsv(path));
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  CHECK(file.readAll().startsWith("y\\x,1056,1057"));
  CHECK_FALSE(f.model.exportCsv(dir.filePath(QStringLiteral("missing/dir/grid.csv"))));
}

TEST_CASE("BlockGrid: a listed plane the core evicted triggers one re-analysis, then the grid fills",
          "[fast][gui][block-samples]") {
  Fixture f;
  f.model.setStage(kStageResidual);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  const int jobs_before = f.store->jobsStarted();
  // The core drops the blob (plane LRU eviction): the next load finds it missing.
  const Bytes blob = f.analyzer.planes.at("a/resid/y");
  f.analyzer.planes.erase("a/resid/y");
  f.analyzer.on_analyse = [&blob](std::map<std::string, Bytes>& planes) {
    planes["a/resid/y"] = blob;  // the re-analysis puts the planes back
  };
  f.model.refresh();
  CHECK(f.model.state() == QStringLiteral("loading"));
  CHECK(f.store->jobsStarted() == jobs_before);  // deferred out of refresh()
  REQUIRE(spin_until([&] { return f.store->jobsStarted() == jobs_before + 1; }, 3s));
  REQUIRE(spin_until([&] { return f.model.state() == QStringLiteral("ready"); }, 3s));
  CHECK(f.model.rowCount() == 32);
}

TEST_CASE("BlockGrid: a plane that stays missing after the re-analysis is unavailable, with no loop",
          "[fast][gui][block-samples]") {
  Fixture f;
  f.analyzer.planes.erase("a/resid/y");
  f.model.setStage(kStageResidual);  // missing at once
  CHECK(f.model.state() == QStringLiteral("loading"));
  REQUIRE(spin_until([&] { return f.model.state() == QStringLiteral("unavailable"); }, 3s));
  const int jobs = f.store->jobsStarted();
  QCoreApplication::processEvents();
  f.model.refresh();
  CHECK(f.model.state() == QStringLiteral("unavailable"));
  CHECK(f.store->jobsStarted() == jobs);
}
