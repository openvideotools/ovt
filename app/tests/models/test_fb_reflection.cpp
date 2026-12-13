// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the reflection decode of Block.ext tables (WI-2.482 part a; chapter 11 §11.3.9). The first test is the
// table half of acceptance test 1: every HevcCu schema field appears with its name and value.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/reflection_generated.h>

#include <QTemporaryDir>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "fb_reflection.h"
#include "flatbuffers/flatbuffers.h"
#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

namespace {

using Bytes = std::vector<std::uint8_t>;
using ovt::app::fbr::Row;

Bytes pack_cu(const ovt::fb::HevcCuT& cu) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::HevcCu::Pack(builder, &cu));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

const Row* find(const ovt::app::fbr::Decoded& d, const std::string& name) {
  for (const auto& r : d.rows) {
    if (r.name == name) {
      return &r;
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE("fbr: every HevcCu schema field appears with its name and value", "[fast][gui][selection]") {
  ovt::fb::HevcCuT cu;
  cu.CtDepth = 1;
  cu.log2CbSize = 5;
  cu.cu_skip_flag = 0;
  cu.part_mode = ovt::fb::HevcPartMode::PART_2Nx2N;
  cu.rqt_root_cbf = 1;
  cu.cu_qp_delta_abs = 2;
  cu.QpY = 27;
  cu.intra_chroma_pred_mode = {1, 4};
  const auto decoded = ovt::app::fbr::decode_ext("HevcCu", pack_cu(cu));
  REQUIRE(decoded.ok);
  CHECK(decoded.table == "HevcCu");

  // The expected names come from the schema binary itself, so a field added to ovt_model.fbs must show up here.
  const auto* schema = ovt::app::fbr::model_schema();
  REQUIRE(schema != nullptr);
  std::set<std::string> expected;
  for (const auto* object : *schema->objects()) {
    if (object->name()->str() == "ovt.fb.HevcCu") {
      for (const auto* field : *object->fields()) {
        if (!field->deprecated()) {
          expected.insert(field->name()->str());
        }
      }
    }
  }
  REQUIRE(expected.size() > 25);
  std::set<std::string> shown;
  for (const auto& r : decoded.rows) {
    shown.insert(r.name);
  }
  CHECK(shown == expected);

  REQUIRE(find(decoded, "part_mode") != nullptr);
  CHECK(find(decoded, "part_mode")->value == "0 (PART_2Nx2N)");
  CHECK(find(decoded, "QpY")->value == "27");
  CHECK(find(decoded, "QpY")->value_hex == "0x1B");
  CHECK(find(decoded, "QpY")->present);
  CHECK(find(decoded, "cu_qp_delta_abs")->value == "2");
  CHECK(find(decoded, "intra_chroma_pred_mode")->value == "[1, 4]");
  // 255 is "not signalled" in the schema; a field that was never set shows its default and is marked absent.
  CHECK(find(decoded, "palette_mode_flag")->value == "—");
  CHECK_FALSE(find(decoded, "palette_mode_flag")->present);
  // No ext field carries a spec_ref attribute yet (§11.3.9): Explain stays disabled.
  for (const auto& r : decoded.rows) {
    CHECK(r.spec_ref.empty());
  }
}

TEST_CASE("fbr: a damaged or unknown extension buffer yields rows read so far and ok=false, never a crash",
          "[fast][gui][selection]") {
  ovt::fb::HevcCuT cu;
  cu.QpY = 30;
  cu.intra_chroma_pred_mode = {1, 2, 3, 4};
  const Bytes good = pack_cu(cu);
  const auto ok = ovt::app::fbr::decode_ext("HevcCu", good);
  CHECK(ok.ok);
  CHECK(ok.rows.size() > 25);
  CHECK_FALSE(ovt::app::fbr::decode_ext("NoSuchTable", good).ok);
  CHECK_FALSE(ovt::app::fbr::decode_ext("ovt.fb.HevcCu", {}).ok);
  CHECK(ovt::app::fbr::decode_ext("ovt.fb.HevcCu", good).ok);  // the qualified name works too
  // Every truncation and every single-byte corruption must stay in bounds (run under ASan/UBSan in CI).
  for (std::size_t n = 0; n < good.size(); ++n) {
    (void)ovt::app::fbr::decode_ext("HevcCu", std::span<const std::uint8_t>(good.data(), n));
  }
  for (std::size_t i = 0; i < good.size(); ++i) {
    Bytes bad = good;
    bad[i] = 0xFF;
    (void)ovt::app::fbr::decode_ext("HevcCu", bad);
  }
}

TEST_CASE("fbr: nested tables, structs and vectors of tables decode", "[fast][gui][selection]") {
  ovt::fb::FrameAnalysisT fa;
  fa.plugin_id = "p";
  auto block = std::make_unique<ovt::fb::BlockT>();
  block->id = 3;
  block->rect = std::make_unique<ovt::fb::Rect>(8, 16, 32, 64);
  fa.blocks.push_back(std::move(block));
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &fa));
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  const auto* schema = ovt::app::fbr::model_schema();
  REQUIRE(schema != nullptr);
  const auto decoded = ovt::app::fbr::decode_table(*schema, "ovt.fb.FrameAnalysis", bytes);
  REQUIRE(decoded.ok);
  REQUIRE(find(decoded, "plugin_id") != nullptr);
  CHECK(find(decoded, "plugin_id")->value == "p");
  REQUIRE(find(decoded, "blocks") != nullptr);
  CHECK(find(decoded, "blocks")->value == "[1 entries]");
  REQUIRE(find(decoded, "blocks[0].rect") != nullptr);
  CHECK(find(decoded, "blocks[0].rect")->value == "(8, 16, 32, 64)");
  CHECK(find(decoded, "blocks[0].id")->value == "3");
}

// AT1 on the real input: a CU of frame 0 of syn_h265_gop60_1080p, analysed by the de265 plugin through the file-open
// chain (the pattern of test_stats_aggregator.cpp). Skipped without the corpus or an H.265 analysis plugin.
TEST_CASE("fbr: every HevcCu field of a real de265 CU of syn_h265_gop60_1080p", "[gui][selection][needs-corpus]") {
  using namespace std::chrono_literals;
  ovt::app::testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h265_gop60_1080p");
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(ovt::app::coreStreamApi());
  sessions.bind(&project, &jobs, &host, &selection);
  project.openFile(QString::fromStdString(clip.string()));
  auto* session = sessions.session(project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(
      ovt::app::testing::spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; }, 60s));
  REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
  if (host.store() == nullptr) {
    SKIP("no analysis plugin for H.265 in this build");
  }
  ovt::app::FrameId frame;
  frame.decode_index = 0;
  frame.display_index = 0;
  host.store()->request(frame, true);
  REQUIRE(ovt::app::testing::spin_until([&] { return host.store()->contains(frame); }, 120s));
  const ovt::fb::FrameAnalysis* analysis = host.store()->get(frame);
  REQUIRE(analysis != nullptr);
  REQUIRE(analysis->blocks() != nullptr);

  const auto* schema = ovt::app::fbr::model_schema();
  REQUIRE(schema != nullptr);
  std::set<std::string> expected;
  for (const auto* object : *schema->objects()) {
    if (object->name()->str() == "ovt.fb.HevcCu") {
      for (const auto* field : *object->fields()) {
        if (!field->deprecated()) {
          expected.insert(field->name()->str());
        }
      }
    }
  }
  int cus = 0;
  for (const auto* block : *analysis->blocks()) {
    if (block->ext_type() == nullptr || block->ext_type()->str() != "HevcCu" || block->ext() == nullptr) {
      continue;
    }
    const auto decoded =
        ovt::app::fbr::decode_ext("HevcCu", std::span<const std::uint8_t>(block->ext()->data(), block->ext()->size()));
    INFO("block " << block->id());
    REQUIRE(decoded.ok);
    std::set<std::string> shown;
    for (const auto& r : decoded.rows) {
      shown.insert(r.name);
      CHECK_FALSE(r.value.empty());
    }
    CHECK(shown == expected);
    if (++cus >= 64) {
      break;
    }
  }
  CHECK(cus > 0);
}
