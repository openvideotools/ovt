// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of SelectionInfoModel and the reflection decode of Block.ext (WI-2.482; chapter 11 §11.3.9).
// Acceptance test 1: selecting a CU lists every HevcCu schema field with its name and value. Acceptance test 2: the
// same point clicked repeatedly reads level 0, 1, 2 (CTU, CU, PU), then TU, then wraps to CTU.
//
// SPEC-ASSUMPTION(#243): the frames are in-memory FrameAnalysis buffers of the shape of syn_h265_gop60_1080p (a
// 480 x 270 cell grid); the app has no file-open chain yet, so there is no corpus loader to produce the real ones.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/reflection_generated.h>

#include <QObject>
#include <QVariantMap>

#include <chrono>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "fb_reflection.h"
#include "flatbuffers/flatbuffers.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_info_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::FrameAnalysisStore;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::SelectionInfoModel;
using ovt::app::SelectionModel;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

constexpr int kCellsW = 480;
constexpr int kCellsH = 270;

Bytes pack(const ovt::fb::FrameAnalysisT& analysis) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &analysis));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

Bytes pack_cu(const ovt::fb::HevcCuT& cu) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::HevcCu::Pack(builder, &cu));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

std::unique_ptr<ovt::fb::BlockT> make_block(std::uint32_t id, int parent, ovt::fb::BlockKind kind, int x, int y, int w,
                                            int h, std::vector<std::uint32_t> children = {}) {
  auto block = std::make_unique<ovt::fb::BlockT>();
  block->id = id;
  block->parent = parent;
  block->kind = kind;
  block->rect = std::make_unique<ovt::fb::Rect>(x, y, w, h);
  block->children = std::move(children);
  return block;
}

// CTU 0 (64x64 @ 1024,448) > CU 1 (32x32 @ 1056,480) with PU 2 and TU 3 as its children; HEVC.
Bytes hevc_frame() {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.plugin_id = "ovt-plugin-test";
  fa.grid = std::make_unique<ovt::fb::CellGridT>();
  fa.grid->cells_w = kCellsW;
  fa.grid->cells_h = kCellsH;
  fa.grid->block_id.assign(static_cast<std::size_t>(kCellsW) * kCellsH, 1U);
  fa.grid->qp.assign(static_cast<std::size_t>(kCellsW) * kCellsH, 27);
  fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::CTU, 1024, 448, 64, 64, {1}));
  auto cu = make_block(1, 0, ovt::fb::BlockKind::CU, 1056, 480, 32, 32, {2, 3});
  cu->pred = ovt::fb::PredKind::Inter;
  cu->qp = 27;
  cu->bits_x8 = 23304;
  cu->partition_type = 0;
  cu->ext_type = "HevcCu";
  ovt::fb::HevcCuT ext;
  ext.CtDepth = 1;
  ext.log2CbSize = 5;
  ext.cu_skip_flag = 0;
  ext.pred_mode_flag = 0;
  ext.part_mode = ovt::fb::HevcPartMode::PART_2Nx2N;
  ext.rqt_root_cbf = 1;
  ext.cu_qp_delta_abs = 2;
  ext.QpY = 27;
  ext.intra_chroma_pred_mode = {1, 4};
  cu->ext = pack_cu(ext);
  fa.blocks.push_back(std::move(cu));
  fa.blocks.push_back(make_block(2, 1, ovt::fb::BlockKind::PU, 1056, 480, 32, 32));
  fa.blocks.push_back(make_block(3, 1, ovt::fb::BlockKind::TU, 1056, 480, 32, 32));
  auto ref = std::make_unique<ovt::fb::RefSlotT>();
  ref->index = 0;
  ref->name = "L0[0]";
  ref->frame = std::make_unique<ovt::fb::FrameId>(1198, 1198);
  fa.refs.push_back(std::move(ref));
  auto mv = std::make_unique<ovt::fb::MotionVectorT>();
  mv->block_id = 2;
  mv->list = 0;
  mv->ref = 0;
  mv->rect = std::make_unique<ovt::fb::Rect>(1056, 480, 32, 32);
  mv->mv_x = -48;
  mv->mv_y = 12;
  mv->mvd_x = -8;
  mv->predictor = "amvp[0]";
  fa.mvs.push_back(std::move(mv));
  return pack(fa);
}

// SB 0 > Block 1 (64x64) > TXB 2 (AV1): no PU level.
Bytes av1_frame() {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::SB, 0, 0, 128, 128, {1}));
  fa.blocks.push_back(make_block(1, 0, ovt::fb::BlockKind::Block, 0, 0, 64, 64, {2}));
  fa.blocks.push_back(make_block(2, 1, ovt::fb::BlockKind::TXB, 0, 0, 32, 32));
  return pack(fa);
}

class FixedAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  Bytes bytes;
  ovt_status analyse(int /*decode_index*/, ovt_Job* /*job*/, Bytes& out) override {
    out = bytes;
    return OVT_OK;
  }
};

struct Fixture {
  JobsModel jobs{2, nullptr};
  FixedAnalyzer analyzer;
  std::unique_ptr<FrameAnalysisStore> store;
  SelectionModel selection;
  SelectionInfoModel model;

  explicit Fixture(Bytes bytes, bool analysed = true) {
    ovt::app::testing::qt_app();
    analyzer.bytes = std::move(bytes);
    store = std::make_unique<FrameAnalysisStore>(&jobs, &analyzer);
    model.setStore(store.get());
    model.setSelection(&selection);
    selection.setFrame(FrameId{5, 5}, QStringLiteral("test"));
    if (analysed) {
      store->request(FrameId{5, 5}, true);
      REQUIRE(spin_until([&] { return store->contains(FrameId{5, 5}); }, 3s));
    }
  }
  Fixture(const Fixture&) = delete;
  Fixture& operator=(const Fixture&) = delete;
};

QVariantMap find_row(const QVariantList& rows, const QString& name) {
  for (const auto& r : rows) {
    if (r.toMap().value(QStringLiteral("name")).toString() == name) {
      return r.toMap();
    }
  }
  return {};
}

}  // namespace

TEST_CASE("SelectionInfo: a selected CU lists every HevcCu schema field with name and value",
          "[fast][gui][selection]") {
  Fixture f(hevc_frame());
  f.selection.setBlock(1, 1, QStringLiteral("test"));
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  CHECK(f.model.levelName() == QStringLiteral("CU"));
  CHECK(f.model.extTitle() == QStringLiteral("HevcCu (ext)"));

  // The expected names come from the schema binary itself, so a field added to ovt_model.fbs must show up here.
  const auto* schema = ovt::app::fbr::model_schema();
  REQUIRE(schema != nullptr);
  std::set<QString> expected;
  for (const auto* object : *schema->objects()) {
    if (object->name()->str() == "ovt.fb.HevcCu") {
      for (const auto* field : *object->fields()) {
        if (!field->deprecated()) {
          expected.insert(QString::fromStdString(field->name()->str()));
        }
      }
    }
  }
  REQUIRE(expected.size() > 25);
  std::set<QString> shown;
  for (const auto& v : f.model.extRows()) {
    shown.insert(v.toMap().value(QStringLiteral("name")).toString());
  }
  CHECK(shown == expected);

  CHECK(find_row(f.model.extRows(), QStringLiteral("part_mode")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("0 (PART_2Nx2N)"));
  CHECK(find_row(f.model.extRows(), QStringLiteral("QpY")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("27"));
  CHECK(find_row(f.model.extRows(), QStringLiteral("cu_qp_delta_abs")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("2"));
  // 255 is "not signalled" in the schema (palette_mode_flag was never set).
  CHECK(find_row(f.model.extRows(), QStringLiteral("palette_mode_flag")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("—"));
  CHECK(
      find_row(f.model.extRows(), QStringLiteral("intra_chroma_pred_mode")).value(QStringLiteral("value")).toString() ==
      QStringLiteral("[1, 4]"));
  // No ext field carries a spec_ref yet (§11.3.9): Explain stays disabled.
  for (const auto& v : f.model.extRows()) {
    CHECK_FALSE(v.toMap().value(QStringLiteral("hasSpecRef")).toBool());
  }

  f.model.setHex(true);
  CHECK(find_row(f.model.extRows(), QStringLiteral("QpY")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("0x1B"));
}

TEST_CASE("SelectionInfo: clicking one point cycles CTU, CU, PU, TU and wraps", "[fast][gui][selection]") {
  for (const std::uint32_t leaf : {1U, 2U}) {  // the cell's leaf may be the CU or its PU
    Fixture f(hevc_frame());
    CHECK(f.model.state() == QStringLiteral("none"));
    const QStringList expected{QStringLiteral("CTU"), QStringLiteral("CU"), QStringLiteral("PU"), QStringLiteral("TU"),
                               QStringLiteral("CTU")};
    for (int click = 0; click < 5; ++click) {
      f.selection.selectBlock(leaf, -1, QStringLiteral("picture"));
      INFO("leaf " << leaf << " click " << click);
      CHECK(f.selection.level() == (click < 4 ? click : 0));
      CHECK(f.model.levelName() == expected[click]);
      CHECK(f.model.breadcrumb().startsWith(QStringLiteral("CTU 0 (64×64 @ 1024,448)")));
      CHECK(f.model.levels().size() == 4);
    }
    // The breadcrumb up to the PU of the third click.
    f.selection.selectBlock(leaf, 2, QStringLiteral("picture"));
    CHECK(f.model.breadcrumb() == QStringLiteral("CTU 0 (64×64 @ 1024,448) › CU 1 (32×32 @ 1056,480) › PU 2 (32×32)"));
    // Shift+Tab ascends, Tab descends.
    f.model.cycle(-1);
    CHECK(f.selection.level() == 1);
    f.model.cycle(1);
    f.model.cycle(1);
    CHECK(f.selection.level() == 3);
    f.model.cycle(1);
    CHECK(f.selection.level() == 0);
  }
}

TEST_CASE("SelectionInfo: AV1 cycles SB, Block, TXB with no PU level", "[fast][gui][selection]") {
  Fixture f(av1_frame());
  for (const char* expected : {"SB", "Block", "TXB", "SB"}) {
    f.selection.selectBlock(1, -1, QStringLiteral("picture"));
    CHECK(f.model.levelName() == QString::fromLatin1(expected));
  }
}

TEST_CASE("SelectionInfo: sections, motion vectors and Follow", "[fast][gui][selection]") {
  Fixture f(hevc_frame());
  f.selection.setBlock(1, 2, QStringLiteral("test"));  // the PU: its vector
  REQUIRE(f.model.mvRows().size() == 1);
  const auto mv = f.model.mvRows().front().toMap();
  CHECK(mv.value(QStringLiteral("ref")).toString() == QStringLiteral("L0[0]=#1198"));
  CHECK(mv.value(QStringLiteral("mv")).toString() == QStringLiteral("-12,+3"));
  CHECK(mv.value(QStringLiteral("mvd")).toString() == QStringLiteral("-2,+0"));
  CHECK(mv.value(QStringLiteral("predictor")).toString() == QStringLiteral("amvp[0]"));
  // The cell grid: exported vectors show a value, absent ones say which plugin does not export them.
  CHECK(find_row(f.model.cellRows(), QStringLiteral("qp")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("27"));
  CHECK(find_row(f.model.cellRows(), QStringLiteral("intra_mode_y")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("n/a (plugin ovt-plugin-test does not export intra_mode_y)"));
  f.selection.setBlock(1, 1, QStringLiteral("test"));
  CHECK(find_row(f.model.blockRows(), QStringLiteral("bits_x8")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("23,304 (2,913 b)"));

  f.selection.setBlock(1, 2, QStringLiteral("test"));
  f.model.selectMv(0);
  CHECK(f.selection.mv_index() == 0);
  f.selection.setProbe(QPoint(1060, 484), QStringLiteral("test"));
  REQUIRE(f.model.followMv(0));
  CHECK(f.selection.frame_decode_index() == 1198);
  CHECK(f.selection.probe() == QPoint(1060 - 3, 484 + 1));  // (-48, +12) in 1/16 sample, rounded
  CHECK_FALSE(f.model.followMv(5));
}

TEST_CASE("SelectionInfo: no analysis shows the pending state; Analyse fills it", "[fast][gui][selection]") {
  Fixture f(hevc_frame(), false);
  f.selection.setBlock(1, 0, QStringLiteral("test"));
  CHECK(f.model.state() == QStringLiteral("pending"));
  f.model.analyse();
  REQUIRE(spin_until([&] { return f.model.state() == QStringLiteral("ready"); }, 3s));
  CHECK(f.model.levelName() == QStringLiteral("CTU"));
}

TEST_CASE("SelectionInfo: the probe row carries the Picture read-out text for the pinned pixel (AT3)",
          "[fast][gui][selection]") {
  Fixture f(hevc_frame());
  f.selection.setBlock(1, 1, QStringLiteral("test"));
  CHECK(f.model.probeText().isEmpty());  // no probe pinned
  const QString readout = QStringLiteral("Y 723 U 512 V 512 (0x2D3 0x200 0x200)");
  f.model.setSampleText(readout);
  f.selection.setProbe(QPoint(1060, 484), QStringLiteral("test"));
  CHECK(f.model.probeText() == QStringLiteral("x 1060 y 484 · ") + readout);
}
