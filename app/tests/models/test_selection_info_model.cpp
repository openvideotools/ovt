// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of SelectionInfoModel (WI-2.482b; chapter 11 §11.3.9): AT1 (CU rows), AT2 (cycle), AT3 (probe row). Frames are
// in-memory FrameAnalysis buffers of the syn_h265_gop60_1080p shape; the [needs-corpus] case runs the real file.

#include <catch2/catch_test_macros.hpp>

#include <QLocale>
#include <QObject>
#include <QTemporaryDir>
#include <QVariantMap>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "fb_reflection.h"
#include "fb_round_trip.h"
#include "flatbuffers/flatbuffers.h"
#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_info_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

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

// CTU 0 > CU 1 > PU 2, TU 3 (root of a split transform tree) > TU 4 (left half) and TU 5 (right half, x >= 1072).
Bytes split_tu_frame() {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::CTU, 1024, 448, 64, 64, {1}));
  fa.blocks.push_back(make_block(1, 0, ovt::fb::BlockKind::CU, 1056, 480, 32, 32, {2, 3}));
  fa.blocks.push_back(make_block(2, 1, ovt::fb::BlockKind::PU, 1056, 480, 32, 32));
  fa.blocks.push_back(make_block(3, 1, ovt::fb::BlockKind::TU, 1056, 480, 32, 32, {4, 5}));
  fa.blocks.push_back(make_block(4, 3, ovt::fb::BlockKind::TU, 1056, 480, 16, 32));
  fa.blocks.push_back(make_block(5, 3, ovt::fb::BlockKind::TU, 1072, 480, 16, 32));
  return pack(fa);
}

// CTU 0 > CU 1 (32x32 @ 1056,480) with an asymmetric split: PU 2 (8x32) and PU 3 (24x32), and a TU 4 (16x32) over the
// PU edge at x = 1064. The smallest block at (1068, 490) is the TU, whose origin lies in PU 2 but the click in PU 3.
Bytes amp_frame() {
  ovt::fb::FrameAnalysisT fa;
  fa.schema_version = 1;
  fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::CTU, 1024, 448, 64, 64, {1}));
  fa.blocks.push_back(make_block(1, 0, ovt::fb::BlockKind::CU, 1056, 480, 32, 32, {2, 3, 4}));
  fa.blocks.push_back(make_block(2, 1, ovt::fb::BlockKind::PU, 1056, 480, 8, 32));
  fa.blocks.push_back(make_block(3, 1, ovt::fb::BlockKind::PU, 1064, 480, 24, 32));
  fa.blocks.push_back(make_block(4, 1, ovt::fb::BlockKind::TU, 1056, 480, 16, 32));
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
  // The rows are part a's decode of the block's ext, in schema order (part a tests the field set against the .bfbs).
  const auto* cu = ovt::app::find_block(*f.store->get(FrameId{5, 5}), 1);
  REQUIRE(cu != nullptr);
  const auto expected =
      ovt::app::fbr::decode_ext("HevcCu", std::span<const std::uint8_t>(cu->ext()->data(), cu->ext()->size()));
  REQUIRE(f.model.extRows().size() == static_cast<qsizetype>(expected.rows.size()));
  CHECK(f.model.extRows().size() > 25);
  CHECK(find_row(f.model.extRows(), QStringLiteral("part_mode")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("0 (PART_2Nx2N)"));
  CHECK(find_row(f.model.extRows(), QStringLiteral("QpY")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("27"));
  // The status bar's one-line summary (WI-1.474): kind, id, size, origin, prediction and bits, always decimal.
  REQUIRE(cu->rect() != nullptr);
  const QString summary_prefix = QStringLiteral("CU 1 %1×%2 @ (%3,%4) · %5 · bits ")
                                     .arg(cu->rect()->w())
                                     .arg(cu->rect()->h())
                                     .arg(cu->rect()->x())
                                     .arg(cu->rect()->y())
                                     .arg(QString::fromUtf8(ovt::fb::EnumNamePredKind(cu->pred())));
  CHECK(f.model.summary() ==
        summary_prefix + QLocale(QLocale::English).toString(static_cast<qulonglong>(cu->bits_x8() / 8U)));
  f.model.setHex(true);
  CHECK(f.model.summary().startsWith(summary_prefix));
  CHECK(find_row(f.model.extRows(), QStringLiteral("QpY")).value(QStringLiteral("value")).toString() ==
        QStringLiteral("0x1B"));
}

TEST_CASE("SelectionInfo: clicking one point cycles CTU, CU, PU, TU and wraps", "[fast][gui][selection]") {
  for (const std::uint32_t leaf : {1U, 2U}) {  // the cell's leaf may be the CU or its PU
    Fixture f(hevc_frame());
    CHECK(f.model.state() == QStringLiteral("none"));
    f.model.cycle(1);  // Tab with no selection does nothing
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
    f.selection.selectBlock(leaf, 2, QStringLiteral("picture"));
    CHECK(f.model.breadcrumb() == QStringLiteral("CTU 0 (64×64 @ 1024,448) › CU 1 (32×32 @ 1056,480) › PU 2 (32×32)"));
    f.model.cycle(-1);
    CHECK(f.selection.level() == 1);
    f.model.cycle(1);
    f.model.cycle(1);
    CHECK(f.selection.level() == 3);
    f.model.cycle(1);
    CHECK(f.selection.level() == 0);
  }
}

// WI-A.461: the player's long-press selects the smallest block under the finger, at the last level of its chain.
TEST_CASE("SelectionInfo: selectBlockAt picks the smallest block containing the sample", "[fast][gui][selection]") {
  Fixture f(split_tu_frame());
  CHECK_FALSE(f.model.selectBlockAt(10, 10));  // outside every block
  CHECK(f.selection.block_id() == SelectionModel::kNoBlock);
  CHECK(f.model.selectBlockAt(1060, 490));  // the left TU half
  CHECK(f.selection.block_id() == 4U);
  CHECK(f.model.levelName() == QStringLiteral("TU"));
  CHECK(f.model.selectBlockAt(1080, 490));  // the right half
  CHECK(f.selection.block_id() == 5U);
  CHECK(f.model.selectBlockAt(1030, 450));  // inside the CTU only
  CHECK(f.selection.block_id() == 0U);
}

// FR-GUI-009 (#2043): the desktop Picture's left click. The first click takes the coarsest level, a repeat goes one
// level down and wraps, and the level carries over to a click on another block.
TEST_CASE("SelectionInfo: clickBlockAt cycles the levels on repeated clicks", "[fast][gui][selection]") {
  Fixture f(split_tu_frame());
  CHECK_FALSE(f.model.clickBlockAt(10, 10, false));  // outside every block
  CHECK(f.selection.block_id() == SelectionModel::kNoBlock);
  CHECK(f.model.clickBlockAt(1060, 490, false));
  CHECK(f.selection.block_id() == 4U);  // the leaf, the TU
  CHECK(f.selection.level() == 0);
  CHECK(f.model.levelName() == QStringLiteral("CTU"));
  for (const char* expected : {"CU", "PU", "TU", "CTU"}) {  // descends and wraps after the leaf
    CHECK(f.model.clickBlockAt(1060, 490, true));
    CHECK(f.model.levelName() == QString::fromLatin1(expected));
  }
  // The level carries over to a click on another block; it is not reset to the coarsest.
  CHECK(f.model.clickBlockAt(1060, 490, true));
  CHECK(f.selection.level() == 1);
  CHECK(f.model.clickBlockAt(1080, 490, false));
  CHECK(f.selection.block_id() == 5U);
  CHECK(f.selection.level() == 1);
  // A repeat on a different block is a first click there.
  CHECK(f.model.clickBlockAt(1030, 450, true));
  CHECK(f.selection.block_id() == 0U);
}

// #2043 (Reviewer D): the click position lives in the SelectionModel, so a second Selection Info model on it (the
// panel next to the Picture's own) builds the same chain, and picks the PU the click is in, not the one at the leaf
// origin.
TEST_CASE("SelectionInfo: two models on one selection pick the PU of the click, not of the leaf origin",
          "[fast][gui][selection]") {
  Fixture f(amp_frame());
  SelectionInfoModel panel;  // the Selection Info panel's model
  panel.setStore(f.store.get());
  panel.setSelection(&f.selection);
  REQUIRE(f.model.clickBlockAt(1068, 490, false));  // the Picture's model takes the click
  CHECK(f.selection.block_id() == 4U);              // the TU is the smallest block there
  CHECK(f.selection.clickPosition(4U) == QPoint(1068, 490));
  REQUIRE(f.model.clickBlockAt(1068, 490, true));
  REQUIRE(f.model.clickBlockAt(1068, 490, true));
  CHECK(f.selection.level() == 2);  // CTU, CU, then the PU
  for (const SelectionInfoModel* m : {&f.model, &panel}) {
    CHECK(m->levelName() == QStringLiteral("PU"));
    CHECK(m->breadcrumb().contains(QStringLiteral("PU 3")));
    CHECK_FALSE(m->breadcrumb().contains(QStringLiteral("PU 2")));
  }
  REQUIRE(f.model.clickBlockAt(1068, 490, true));
  CHECK(panel.levelName() == QStringLiteral("TU"));
}

// #2043 (Reviewer D): the stored click point is void for another block, another frame and another source.
TEST_CASE("SelectionInfo: the stored click point does not outlive its block or frame", "[fast][gui][selection]") {
  Fixture f(amp_frame());
  REQUIRE(f.model.clickBlockAt(1068, 490, false));
  CHECK(f.selection.clickPosition(4U) == QPoint(1068, 490));
  f.selection.selectBlock(4, 1, QStringLiteral("test"));  // the same block at another level (Tab, chips): kept
  CHECK(f.selection.clickPosition(4U) == QPoint(1068, 490));
  f.selection.setBlock(2, 0, QStringLiteral("test"));  // another block chosen without a click
  CHECK(f.selection.clickPosition(4U) == QPoint(-1, -1));
  REQUIRE(f.model.clickBlockAt(1068, 490, false));
  f.selection.setFrame(FrameId{6, 6}, QStringLiteral("test"));  // block ids are per frame
  CHECK(f.selection.clickPosition(4U) == QPoint(-1, -1));
  f.selection.setFrame(FrameId{5, 5}, QStringLiteral("test"));  // back to the analysed frame (frame 6 has none)
  REQUIRE(f.model.clickBlockAt(1068, 490, false));
  f.selection.clearBlock(QStringLiteral("test"));
  CHECK(f.selection.clickPosition(4U) == QPoint(-1, -1));
  // Back / Forward and undo restore a snapshot: block 4 of another frame is not the clicked block 4.
  REQUIRE(f.model.clickBlockAt(1068, 490, false));
  auto other = f.selection.snapshot();
  other.frame = FrameId{6, 6};
  f.selection.restore(other, QStringLiteral("test"));
  CHECK(f.selection.block_id() == 4U);
  CHECK(f.selection.clickPosition(4U) == QPoint(-1, -1));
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

TEST_CASE("SelectionInfo: the probe text shows without a selected block and without analysis (#1956)",
          "[fast][gui][selection]") {
  Fixture f(hevc_frame());
  CHECK_FALSE(f.model.probePinned());
  f.model.setSampleText(QStringLiteral("Y 1 U 2 V 3"));
  f.selection.setProbe(QPoint(5, 6), QStringLiteral("test"));
  CHECK(f.model.state() == QStringLiteral("none"));  // no block selected
  CHECK(f.model.probePinned());
  CHECK(f.model.probeText() == QStringLiteral("x 5 y 6 · Y 1 U 2 V 3"));
  f.selection.setProbe(QPoint(-1, -1), QStringLiteral("test"));
  CHECK_FALSE(f.model.probePinned());
}

TEST_CASE("SelectionInfo: a TU inside a TU descends to the deepest TU at the position", "[fast][gui][selection]") {
  Fixture f(split_tu_frame());
  const auto tu_id = [&](int level) {
    return f.model.levels().at(level).toMap().value(QStringLiteral("blockId")).toUInt();
  };
  f.selection.setProbe(QPoint(1080, 490), QStringLiteral("test"));
  f.selection.setBlock(1, 3, QStringLiteral("test"));
  REQUIRE(f.model.levels().size() == 4);
  CHECK(tu_id(3) == 5U);
  f.selection.setProbe(QPoint(1060, 490), QStringLiteral("test"));
  f.selection.setBlock(1, 3, QStringLiteral("test"));
  CHECK(tu_id(3) == 4U);
  f.selection.setBlock(5, 3, QStringLiteral("test"));
  CHECK(tu_id(3) == 5U);
}

// AT1 on the real input: a CU of frame 0 of syn_h265_gop60_1080p analysed by the de265 plugin through the file-open
// chain; the ext section shows every row part a decodes, in schema order. Skipped without corpus or plugin.
TEST_CASE("SelectionInfo: AT1 on syn_h265_gop60_1080p through the file-open chain", "[gui][selection][needs-corpus]") {
  ovt::app::testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h265_gop60_1080p");
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  SelectionModel selection;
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
  const FrameId frame{0, 0};
  host.store()->request(frame, true);
  REQUIRE(spin_until([&] { return host.store()->contains(frame); }, 120s));
  const ovt::fb::FrameAnalysis* analysis = host.store()->get(frame);
  REQUIRE(analysis != nullptr);
  const ovt::fb::Block* cu = nullptr;
  for (const auto* b : *analysis->blocks()) {
    if (b->kind() == ovt::fb::BlockKind::CU && b->ext() != nullptr && !b->ext()->empty()) {
      cu = b;
      break;
    }
  }
  REQUIRE(cu != nullptr);
  const auto expected =
      ovt::app::fbr::decode_ext("HevcCu", std::span<const std::uint8_t>(cu->ext()->data(), cu->ext()->size()));
  REQUIRE(expected.ok);

  SelectionInfoModel model;
  model.setStore(host.store());
  model.setSelection(&selection);
  selection.setFrame(frame, QStringLiteral("test"));
  selection.setBlock(cu->id(), 1, QStringLiteral("test"));  // level 1: CTU, CU
  REQUIRE(model.state() == QStringLiteral("ready"));
  CHECK(model.levelName() == QStringLiteral("CU"));
  REQUIRE(model.extRows().size() == static_cast<qsizetype>(expected.rows.size()));
  for (qsizetype i = 0; i < model.extRows().size(); ++i) {  // every row name, in schema order
    CHECK(model.extRows().at(i).toMap().value(QStringLiteral("name")).toString().toStdString() ==
          expected.rows[static_cast<std::size_t>(i)].name);
  }
}

TEST_CASE("SelectionInfo: Copy as JSON is the selected Block table and it round-trips",
          "[fast][gui][selection][copyjson]") {
  Fixture f(hevc_frame());
  CHECK(f.model.blockTableJson().isEmpty());  // no block selected
  f.selection.setBlock(1, 1, QStringLiteral("test"));
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  const auto* cu = ovt::app::find_block(*f.store->get(FrameId{5, 5}), 1);
  REQUIRE(cu != nullptr);
  const auto back = ovt::app::testing::parse_back<ovt::fb::Block>(f.model.blockTableJson(), ovt::model::SchemaId::Model,
                                                                  "ovt.fb.Block");
  CHECK(*back == *std::unique_ptr<ovt::fb::BlockT>(cu->UnPack()));
}

// A desktop click selects the leaf (a TU) while level 0 shows its CTU: the record copied is the block on show, never
// the leaf behind it (#1991 review).
TEST_CASE("SelectionInfo: Copy as JSON is the block at the current level, not the selected leaf",
          "[fast][gui][selection][copyjson]") {
  Fixture f(hevc_frame());
  const auto id_of = [&](const QString& json) {
    const auto back = ovt::app::testing::parse_back<ovt::fb::Block>(json, ovt::model::SchemaId::Model, "ovt.fb.Block");
    return back->id;
  };
  f.selection.setBlock(3, 0, QStringLiteral("test"));  // the TU, shown at level 0
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  CHECK(f.model.levelName() == QStringLiteral("CTU"));
  CHECK(id_of(f.model.blockTableJson()) == 0U);
  f.selection.setBlock(3, 1, QStringLiteral("test"));  // the CU
  CHECK(f.model.levelName() == QStringLiteral("CU"));
  CHECK(id_of(f.model.blockTableJson()) == 1U);
}
