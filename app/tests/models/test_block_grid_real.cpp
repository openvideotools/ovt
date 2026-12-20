// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.483 acceptance tests 1 and 2 on a real input: the Block Samples grid of a CU of syn_h265_gop60_1080p analysed by
// the de265 plugin through the file-open chain, compared with the plane blob of the same frame at the rect. Skipped
// without the corpus or an H.265 analysis plugin (the Mac Mini runs it with OVT_REQUIRE_CORPORA=1).

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QTemporaryDir>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "models/analysis_host.h"
#include "models/block_grid_model.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::BlockGridModel;
using ovt::app::FrameId;

constexpr int kStageRecon = 0;
constexpr int kStageResidual = 2;

struct RealFixture {
  QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions{ovt::app::coreStreamApi()};
  BlockGridModel model;

  RealFixture() {
    ovt::app::testing::qt_app();
    const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h265_gop60_1080p");
    sessions.bind(&project, &jobs, &host, &selection);
    project.openFile(QString::fromStdString(clip.string()));
    auto* session = sessions.session(project.activeFile());
    REQUIRE(session != nullptr);
    REQUIRE(ovt::app::testing::spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; },
                                          60s));
    REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
    if (host.store() == nullptr) {
      SKIP("no analysis plugin for H.265 in this build");
    }
    host.store()->setPlaneStageMask(0x7F);  // what the open Block Samples panel requests (WI-2.483b)
    analyse(0);
    model.setStore(host.store());
    model.setSelection(&selection);
    selection.setFrame(FrameId{0, 0}, QStringLiteral("test"));
  }
  RealFixture(const RealFixture&) = delete;
  RealFixture& operator=(const RealFixture&) = delete;

  void analyse(int decode_index) const {
    const FrameId frame{decode_index, decode_index};
    host.store()->request(frame, true);
    REQUIRE(ovt::app::testing::spin_until([&] { return host.store()->contains(frame); }, 120s));
  }

  // The first CU of frame 0 that is at least 32x32 luma samples; selects it and returns it.
  const ovt::fb::Block* select_cu() {
    const auto* analysis = host.store()->get(FrameId{0, 0});
    REQUIRE(analysis != nullptr);
    REQUIRE(analysis->blocks() != nullptr);
    for (const auto* block : *analysis->blocks()) {
      if (block->ext_type() != nullptr && block->ext_type()->str() == "HevcCu" && block->rect()->w() >= 32 &&
          block->rect()->h() >= 32) {
        selection.setBlock(block->id(), block->level(), QStringLiteral("test"));
        return block;
      }
    }
    FAIL("no CU of at least 32x32 in frame 0");
    return nullptr;
  }

  // The plane blob the core holds for (stage, plane 0) of frame 0, copied through the store.
  std::vector<std::uint8_t> blob(ovt::fb::PlaneStage stage, const ovt::fb::PlaneRef** ref_out) const {
    const auto* analysis = host.store()->get(FrameId{0, 0});
    REQUIRE(analysis != nullptr);
    REQUIRE(analysis->planes() != nullptr);
    for (const auto* ref : *analysis->planes()) {
      if (ref->stage() == stage && ref->plane() == 0) {
        *ref_out = ref;
        std::vector<std::uint8_t> out;
        REQUIRE(host.store()->readPlane(ref->blob_id()->str(), out) == ovt::app::FrameAnalysisStore::PlaneRead::Ok);
        return out;
      }
    }
    FAIL("the plugin lists no luma plane for the stage");
    return {};
  }
};

}  // namespace

TEST_CASE("BlockGrid: AT1/AT2 on syn_h265_gop60_1080p (real de265 planes)", "[gui][block-samples][needs-corpus]") {
  RealFixture f;
  const ovt::fb::Block* cu = f.select_cu();
  REQUIRE(cu != nullptr);
  const int x0 = cu->rect()->x();
  const int y0 = cu->rect()->y();
  const int w = cu->rect()->w();
  const int h = cu->rect()->h();

  // AT2, the stage tabs follow what the plugin exports.
  f.model.setStage(kStageRecon);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  const auto stages = f.model.stages();
  REQUIRE(stages.size() == BlockGridModel::kStageCount);
  CHECK(stages[kStageRecon].toMap().value(QStringLiteral("available")).toBool());
  CHECK(stages[kStageResidual].toMap().value(QStringLiteral("available")).toBool());

  // AT1: the Residual grid equals the signed int16 plane blob at the rect.
  const ovt::fb::PlaneRef* ref = nullptr;
  const auto bytes = f.blob(ovt::fb::PlaneStage::Residual, &ref);
  REQUIRE(ref != nullptr);
  REQUIRE(ref->sample_bytes() == 2);
  CHECK(ref->is_signed());
  f.model.setStage(kStageResidual);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  REQUIRE(f.model.rowCount() == h);
  REQUIRE(f.model.columnCount() == w);
  CHECK(f.model.isSigned());
  const std::size_t stride = ref->stride_bytes();
  for (int r = 0; r < h; ++r) {
    for (int c = 0; c < w; ++c) {
      const std::size_t i = static_cast<std::size_t>(y0 + r) * stride + static_cast<std::size_t>(x0 + c) * 2;
      REQUIRE(i + 1 < bytes.size());
      const auto expected = static_cast<std::int16_t>(bytes[i] | (bytes[i + 1] << 8));
      INFO("r=" << r << " c=" << c);
      REQUIRE(f.model.value(r, c) == expected);
    }
  }

  // AT1, the hex toggle.
  f.model.setHex(true);
  for (int r = 0; r < h; ++r) {
    for (int c = 0; c < w; ++c) {
      const QString t = f.model.data(f.model.index(r, c), Qt::DisplayRole).toString();
      REQUIRE((t.startsWith(QStringLiteral("0x")) || t.startsWith(QStringLiteral("-0x"))));
    }
  }
}

// The core keeps the planes of the last 4 frames, the store keeps 64 records: after analysing newer frames the planes
// of frame 0 are gone while its record stays. The grid re-analyses frame 0 once and fills again (WI-2.483b).
TEST_CASE("BlockGrid: a real core plane eviction re-analyses once and the grid fills",
          "[gui][block-samples][needs-corpus]") {
  RealFixture f;
  REQUIRE(f.select_cu() != nullptr);
  f.model.setStage(kStageResidual);
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  const ovt::fb::PlaneRef* ref = nullptr;
  (void)f.blob(ovt::fb::PlaneStage::Residual, &ref);
  REQUIRE(ref != nullptr);
  const std::string blob_id = ref->blob_id()->str();

  // Analyse newer frames until the core has dropped the planes of frame 0 (its plane LRU keeps 4 frames).
  bool evicted = false;
  std::string seen;
  for (int i = 1; i <= 12 && !evicted; ++i) {
    f.analyse(i);
    const auto* analysis = f.host.store()->get(FrameId{i, i});
    REQUIRE(analysis != nullptr);
    std::string first_id;
    if (analysis->planes() != nullptr && analysis->planes()->size() > 0 &&
        analysis->planes()->Get(0)->blob_id() != nullptr) {
      first_id = analysis->planes()->Get(0)->blob_id()->str();
    }
    seen += " " + std::to_string(i) + ":" +
            std::to_string(analysis->planes() != nullptr ? analysis->planes()->size() : 0) + "[" + first_id + "]";
    std::vector<std::uint8_t> out;
    evicted = f.host.store()->readPlane(blob_id, out) == ovt::app::FrameAnalysisStore::PlaneRead::Missing;
  }
  INFO("frame 0 blob " << blob_id << "; per analysed frame (decode index:planes[first blob id]):" << seen);
  REQUIRE(evicted);

  const int jobs_before = f.host.store()->jobsStarted();
  f.model.refresh();
  CHECK(f.model.state() == QStringLiteral("loading"));
  REQUIRE(ovt::app::testing::spin_until([&] { return f.model.state() == QStringLiteral("ready"); }, 120s));
  CHECK(f.host.store()->jobsStarted() == jobs_before + 1);
  CHECK(f.model.rowCount() >= 32);
}
