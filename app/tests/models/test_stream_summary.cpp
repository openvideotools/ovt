// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the Stream Info summary (WI-1.461; chapter 11 §11.3.8). Acceptance test 1 names syn_h265_main10_pq_hdr.mp4,
// which the oracle image produces; the in-tree HDR10 fixture core/tests/data/hdr/hdr_pq.mp4
// (H.265 Main 10, PQ, mastering display and light level SEI/boxes) stands in for it in the real-file case. The
// definitions are those of `ovt index --summary`, which the model cases check against an independent count.

#include <catch2/catch_test_macros.hpp>

#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "models/analysis_host.h"
#include "models/jobs_model.h"
#include "models/qt_test_app.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "models/stream_summary.h"
#include "models/stream_summary_model.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "stream_session.h"
#include "synthetic_index.h"

using namespace ovt::app;           // NOLINT(google-build-using-namespace): test file
using namespace ovt::app::testing;  // NOLINT(google-build-using-namespace): test file

namespace fb = ovt::fb;

namespace {

std::unique_ptr<fb::SyntaxNodeT> node(const char* name) {
  auto n = std::make_unique<fb::SyntaxNodeT>();
  n->name = name;
  return n;
}

std::unique_ptr<fb::SyntaxNodeT> derived(const char* name, const char* text) {
  auto n = node(name);
  n->derived = text;
  return n;
}

// An H.265 SPS header tree carrying the names the core's parser records.
std::unique_ptr<fb::UnitT> h265_sps(bool high_tier) {
  auto root = node("seq_parameter_set_rbsp");
  auto tier = node("general_tier_flag");
  tier->kind = fb::SyntaxValueKind::Bool;
  tier->bvalue = high_tier;
  tier->uvalue = high_tier ? 1U : 0U;
  root->children.push_back(std::move(tier));
  root->children.push_back(derived("profile_name", "Main 10"));
  root->children.push_back(derived("level", "level = 5.1"));
  root->children.push_back(derived("frame_rate", "frame_rate = 25 fps"));
  auto unit = std::make_unique<fb::UnitT>();
  unit->header = std::move(root);
  return unit;
}

// build_index() bytes with the SPS above and the first frame's picture format filled in.
std::vector<std::uint8_t> with_sps(const std::vector<SyntheticFrame>& frames, std::int32_t tb_den, bool high_tier,
                                   bool timing_assumed = false) {
  const std::vector<std::uint8_t> bytes = build_index(frames, 1, tb_den);
  fb::StreamIndexT index;
  flatbuffers::GetRoot<fb::StreamIndex>(bytes.data())->UnPackTo(&index);
  index.codec = fb::Codec::H265;
  index.parameter_sets.push_back(h265_sps(high_tier));
  if (timing_assumed) {
    auto d = std::make_unique<fb::DiagnosticT>();
    d->code = "SYN-GEN-0104";
    index.diagnostics.push_back(std::move(d));
  }
  for (auto& f : index.frames) {
    f->chroma_format = 1;
    f->bit_depth_luma = 10;
    f->coded_size = std::make_unique<fb::Rect>(0, 0, 3840, 2160);
    f->crop = std::make_unique<fb::Rect>(0, 0, 3840, 2160);
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::StreamIndex::Pack(fbb, &index));
  const auto out = fbb.GetBufferSpan();
  return {out.begin(), out.end()};
}

}  // namespace

TEST_CASE("StreamSummary counts frames by type, RAPs and GOP like ovt index --summary", "[fast][gui][stream_info]") {
  // Decode order I P B B P B B, display order by pts; the second I frame starts a second GOP.
  const std::vector<SyntheticFrame> frames{{0, 6000, 20, true, 0},
                                           {3, 2000, 24, false, 0, fb::FrameType::P},
                                           {1, 500, 28, false, 1, fb::FrameType::B},
                                           {2, 400, 28, false, 1, fb::FrameType::B},
                                           {6, 6000, 20, true, 0},
                                           {4, 500, 28, false, 1, fb::FrameType::B},
                                           {5, 400, 28, false, 1, fb::FrameType::B}};
  auto handle = StreamIndexHandle::adopt(with_sps(frames, 25, false));
  REQUIRE(handle != nullptr);
  const StreamSummary s = summarize_stream(handle->index(), nullptr);
  CHECK(s.frames == 7);
  CHECK(s.types[static_cast<std::size_t>(fb::FrameType::I)].count == 2);
  CHECK(s.types[static_cast<std::size_t>(fb::FrameType::P)].count == 1);
  CHECK(s.types[static_cast<std::size_t>(fb::FrameType::B)].count == 4);
  CHECK(s.raps == 2);
  REQUIRE(s.mean_gop.has_value());
  CHECK(*s.mean_gop == 3.5);  // 7 frames / 2 GOPs
  CHECK(s.temporal_layers == 2);
  CHECK(s.total_bytes == 15800);
  CHECK(s.min_frame_bytes == 400);
  CHECK(s.max_frame_bytes == 6000);
  // 7 frames over pts 0..6 at 1/25 s: 7 intervals of 40 ms.
  REQUIRE(s.mean_bitrate_bps.has_value());
  CHECK(*s.mean_bitrate_bps == 15800.0 * 8.0 / (6.0 * 0.04 * 7.0 / 6.0));
  REQUIRE(s.peak_bitrate_bps.has_value());
  CHECK(*s.peak_bitrate_bps == 15800.0 * 8.0);  // every frame lies within the first second
  CHECK(s.profile == QStringLiteral("Main 10 @ L5.1 Main tier"));
  REQUIRE(s.vui_fps.has_value());
  CHECK(*s.vui_fps == 25.0);
  CHECK(s.bit_depth == 10);
}

TEST_CASE("StreamSummary: the peak bit rate is the busiest second", "[fast][gui][stream_info]") {
  // 1 fps stream: sizes 100, 100, 1000, 1000, 100 -> the busiest 1 s window holds one frame (1000 B).
  std::vector<SyntheticFrame> frames;
  const std::uint64_t sizes[] = {100, 100, 1000, 1000, 100};
  for (std::int64_t i = 0; i < 5; ++i) {
    frames.push_back({i, sizes[i], 24, i == 0, 0});
  }
  auto handle = StreamIndexHandle::adopt(build_index(frames, 1, 1));
  REQUIRE(handle != nullptr);
  const StreamSummary s = summarize_stream(handle->index(), nullptr);
  REQUIRE(s.peak_bitrate_bps.has_value());
  CHECK(*s.peak_bitrate_bps == 8000.0);
}

TEST_CASE("StreamSummary: an assumed 1/1 time base gives no duration or bit rate (#1539)", "[fast][gui][stream_info]") {
  auto handle = StreamIndexHandle::adopt(with_sps(gop60(10, 1), 1, false, /*timing_assumed=*/true));
  REQUIRE(handle != nullptr);
  const StreamSummary s = summarize_stream(handle->index(), nullptr);
  CHECK(s.timing_assumed);
  CHECK_FALSE(s.duration_s.has_value());
  CHECK_FALSE(s.mean_bitrate_bps.has_value());
  CHECK_FALSE(s.peak_bitrate_bps.has_value());
  const auto groups = summary_groups(s, nullptr, ContainerBrief{}, ColourBrief{}, AnalysisBrief{});
  const std::vector<SummaryRow>& rows = groups.front().rows;
  const auto value = [&](const char* key) {
    for (const SummaryRow& r : rows) {
      if (r.key == QLatin1String(key)) {
        return r.value;
      }
    }
    return QStringLiteral("<missing>");
  };
  CHECK(value("Timing").startsWith(QStringLiteral("assumed")));
  CHECK(value("Duration") == QStringLiteral("—"));
  CHECK(value("Mean bit rate") == QStringLiteral("—"));
  CHECK(value("Peak bit rate (1 s)") == QStringLiteral("—"));
}

TEST_CASE("StreamSummary groups say what is missing instead of inventing values", "[fast][gui][stream_info]") {
  auto handle = StreamIndexHandle::adopt(with_sps(gop60(4, 1), 25, true));
  REQUIRE(handle != nullptr);
  const StreamSummary s = summarize_stream(handle->index(), nullptr);
  CHECK(s.profile == QStringLiteral("Main 10 @ L5.1 High tier"));
  const auto groups = summary_groups(s, nullptr, ContainerBrief{}, ColourBrief{}, AnalysisBrief{});
  REQUIRE(groups.size() == 4);
  const auto find = [&](const char* group, const char* key) {
    for (const SummaryGroup& g : groups) {
      if (g.title == QLatin1String(group)) {
        for (const SummaryRow& r : g.rows) {
          if (r.key == QLatin1String(key)) {
            return r.value;
          }
        }
      }
    }
    return QStringLiteral("<missing>");
  };
  CHECK(find("Stream", "Chroma format / depth") == QStringLiteral("4:2:0 10-bit"));
  CHECK(find("Stream", "Coded size") == QStringLiteral("3840×2160"));
  CHECK(find("Stream", "Frame rate") == QStringLiteral("25 fps (stream timing only)"));
  CHECK(find("Colour", "Format") == QStringLiteral("—"));
  CHECK(find("Container", "Format") == QStringLiteral("—"));
  CHECK(find("Analysis", "Analysis plugin") == QStringLiteral("none for this codec"));
  const QJsonObject json = QJsonDocument::fromJson(summary_json(groups).toUtf8()).object();
  CHECK(json.value(QStringLiteral("Stream")).toObject().value(QStringLiteral("Codec")).toString() ==
        QStringLiteral("H.265"));
  CHECK(summary_text(groups).startsWith(QStringLiteral("Stream\n  Codec: H.265\n")));
}

// ---- acceptance test 1, through the app's real session setup ---------------------------------------------------

TEST_CASE("Stream Info panel model: the HDR10 fixture shows profile, format, HDR10 and the index's frame counts",
          "[fast][gui][stream_info]") {
  using namespace std::chrono_literals;
  testing::qt_app();
  QTemporaryDir dir;
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  StreamSessions sessions{coreStreamApi()};
  sessions.bind(&project, &jobs, &host, &selection);
  StreamSummaryModel model;
  model.bind(&sessions);
  CHECK(model.state() == QStringLiteral("empty"));

  project.openFile(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/hdr/hdr_pq.mp4"));
  StreamSession* session = sessions.session(project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(testing::spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 20s));
  REQUIRE(session->state() == StreamSession::State::Ready);
  model.refresh();
  REQUIRE(model.state() == QStringLiteral("ready"));

  CHECK(model.value(QStringLiteral("Stream"), QStringLiteral("Profile / level"))
            .startsWith(QStringLiteral("Main 10 @ L")));
  CHECK(model.value(QStringLiteral("Stream"), QStringLiteral("Chroma format / depth")) ==
        QStringLiteral("4:2:0 10-bit"));
  CHECK(model.value(QStringLiteral("Colour"), QStringLiteral("Format")) == QStringLiteral("HDR10"));
  CHECK(model.value(QStringLiteral("Container"), QStringLiteral("Format")) == QStringLiteral("isobmff"));

  // The frame counts are the index's own (what `ovt index --format json` lists).
  const fb::StreamIndex& index = session->index()->index();
  std::uint64_t counts[8]{};
  for (const fb::FrameInfo* f : *index.frames()) {
    ++counts[static_cast<std::size_t>(f->type())];
  }
  const QString frames = model.value(QStringLiteral("Stream"), QStringLiteral("Frames"));
  CHECK(frames.startsWith(QString::number(index.frames()->size())));
  if (counts[static_cast<std::size_t>(fb::FrameType::I)] > 0) {
    CHECK(frames.contains(QStringLiteral("I %1").arg(counts[static_cast<std::size_t>(fb::FrameType::I)])));
  }
  CHECK(model.json().contains(QStringLiteral("\"HDR10\"")));
  CHECK(model.text().contains(QStringLiteral("Format: HDR10")));

  project.closeAll();
  model.refresh();
  CHECK(model.state() == QStringLiteral("empty"));
  CHECK(model.groups().isEmpty());
}
