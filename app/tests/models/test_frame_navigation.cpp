// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.469 (chapter 11 §11.2.3 Navigate, §11.4.3; FR-DEC-009, FR-GUI-005): which frame each Navigate move leads to,
// over a synthetic IBBP stream in decode and in display order (navigation_target()), and the same moves through
// FrameNavigator over a real file opened by StreamSessions, with the Selection singleton model they change.
// SPEC-ASSUMPTION(#1368): the cases for GOP, ±1 s, hidden frames and "nothing selected" follow the assumptions
// marked in models/frame_navigation.cpp.

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "frame_navigator.h"
#include "models/analysis_host.h"
#include "models/frame_navigation.h"
#include "models/frame_table.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "models/stream_index_model.h"
#include "ovt_model_generated.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "synthetic_index.h"
#include "test_support/corpus.h"

using namespace ovt::app;           // NOLINT(google-build-using-namespace): test file
using namespace ovt::app::testing;  // NOLINT(google-build-using-namespace): test file
using ovt::fb::FrameType;

namespace {

// Decode order I P B B | I P B B | I P B B (pts in ticks of 1/5 s, so one second is five ticks); I frames are RAPs.
// Display order: 0 2 3 1 | 4 6 7 5 | 8 10 11 9.
std::vector<SyntheticFrame> ibbp(int hidden_decode_index = -1) {
  std::vector<SyntheticFrame> frames;
  for (int gop = 0; gop < 3; ++gop) {
    const std::int64_t base = static_cast<std::int64_t>(gop) * 6;
    frames.push_back({base, 5000, 20, true, 0, FrameType::I});
    frames.push_back({base + 3, 800, 26, false, 0, FrameType::P});
    frames.push_back({base + 1, 300, 30, false, 1, FrameType::B});
    frames.push_back({base + 2, 310, 30, false, 1, FrameType::B});
  }
  if (hidden_decode_index >= 0) {
    frames[static_cast<std::size_t>(hidden_decode_index)].shown = false;
  }
  return frames;
}

struct Table {
  std::shared_ptr<const StreamIndexHandle> handle;
  FrameTable table;

  explicit Table(const std::vector<SyntheticFrame>& frames, bool display) {
    handle = StreamIndexHandle::adopt(build_index(frames, 1, 5));
    REQUIRE(handle != nullptr);
    table = FrameTable(handle->index());
    if (display) {
      table.set_order(FrameOrder::Display);
    }
  }

  [[nodiscard]] int go(int current, Move move) const { return navigation_target(table, current, move).value_or(-1); }
};

}  // namespace

TEST_CASE("Navigate: action ids", "[fast][gui][navigate]") {
  CHECK(parse_move("navigate.next") == Move::Next);
  CHECK(parse_move("navigate.previousType.temporalId") == Move::PreviousTemporalId);
  CHECK(parse_move("navigate.nextKey") == Move::NextRap);
  CHECK(parse_move("navigate.forwardSecond") == Move::ForwardSecond);
  CHECK_FALSE(parse_move("navigate.playPause").has_value());
  CHECK_FALSE(parse_move("navigate.nextError").has_value());
  CHECK_FALSE(parse_move("navigate.nextBookmark").has_value());
  CHECK_FALSE(parse_move("view.zoom.in").has_value());
}

TEST_CASE("Navigate: decode order", "[fast][gui][navigate]") {
  const Table t(ibbp(), false);
  SECTION("steps") {
    CHECK(t.go(0, Move::Next) == 1);
    CHECK(t.go(5, Move::Previous) == 4);
    CHECK(t.go(0, Move::Previous) == -1);
    CHECK(t.go(11, Move::Next) == -1);
    CHECK(t.go(0, Move::Forward10) == 10);
    CHECK(t.go(5, Move::Forward10) == 11);  // clamped at the last frame
    CHECK(t.go(11, Move::Forward10) == -1);
    CHECK(t.go(11, Move::Back10) == 1);
    CHECK(t.go(3, Move::Back10) == 0);
    CHECK(t.go(5, Move::First) == 0);
    CHECK(t.go(5, Move::Last) == 11);
    CHECK(t.go(0, Move::First) == -1);  // already there: the selection stays
  }
  SECTION("RAP") {
    CHECK(t.go(0, Move::NextRap) == 4);
    CHECK(t.go(4, Move::NextRap) == 8);
    CHECK(t.go(8, Move::NextRap) == -1);
    CHECK(t.go(9, Move::PreviousRap) == 8);
    CHECK(t.go(8, Move::PreviousRap) == 4);
    CHECK(t.go(0, Move::PreviousRap) == -1);
  }
  SECTION("type and temporal id") {
    CHECK(t.go(0, Move::NextIntra) == 4);
    CHECK(t.go(0, Move::NextP) == 1);
    CHECK(t.go(0, Move::NextB) == 2);
    CHECK(t.go(2, Move::NextB) == 3);
    CHECK(t.go(3, Move::NextB) == 6);
    CHECK(t.go(9, Move::PreviousB) == 7);
    CHECK(t.go(9, Move::PreviousP) == 5);
    CHECK(t.go(9, Move::PreviousIntra) == 8);
    CHECK(t.go(2, Move::NextTemporalId) == 3);
    CHECK(t.go(3, Move::NextTemporalId) == 6);
    CHECK(t.go(1, Move::NextTemporalId) == 4);
    CHECK(t.go(0, Move::PreviousTemporalId) == -1);
    CHECK(t.go(1, Move::NextSameType) == 5);
    CHECK(t.go(5, Move::PreviousSameType) == 1);
    CHECK(t.go(9, Move::NextSameType) == -1);
  }
  SECTION("GOP and seconds") {
    CHECK(t.go(5, Move::NextGop) == 8);
    CHECK(t.go(5, Move::PreviousGop) == 0);  // the GOP before the one that starts at 4
    CHECK(t.go(4, Move::PreviousGop) == 0);
    CHECK(t.go(9, Move::PreviousGop) == 4);
    CHECK(t.go(2, Move::PreviousGop) == 0);  // inside the first GOP: its start
    CHECK(t.go(0, Move::PreviousGop) == -1);
    CHECK(t.go(0, Move::ForwardSecond) == 4);   // first frame after 0 with pts >= 5 (frame 4, pts 6)
    CHECK(t.go(11, Move::BackSecond) == 7);     // pts 14: first frame back with pts <= 9 (frame 7, pts 8)
    CHECK(t.go(8, Move::ForwardSecond) == 11);  // none a second away: the last frame
    CHECK(t.go(1, Move::BackSecond) == 0);      // none a second away: the first frame
  }
  SECTION("decode order moves ignore the order") {
    CHECK(t.go(3, Move::NextDecode) == 4);
    CHECK(t.go(3, Move::PreviousDecode) == 2);
    CHECK(t.go(11, Move::NextDecode) == -1);
    CHECK(t.go(0, Move::PreviousDecode) == -1);
  }
  SECTION("nothing selected") {
    CHECK(t.go(-1, Move::Next) == 0);
    CHECK(t.go(-1, Move::Previous) == 11);
    CHECK(t.go(-1, Move::NextRap) == 0);
    CHECK(t.go(-1, Move::NextSameType) == -1);
    CHECK(t.go(-1, Move::ForwardSecond) == -1);
  }
}

TEST_CASE("Navigate: display order", "[fast][gui][navigate]") {
  // Display slots: d0 d2 d3 d1 | d4 d6 d7 d5 | d8 d10 d11 d9.
  const Table t(ibbp(), true);
  CHECK(t.go(0, Move::Next) == 2);
  CHECK(t.go(3, Move::Next) == 1);
  CHECK(t.go(1, Move::Next) == 4);
  CHECK(t.go(4, Move::Previous) == 1);
  CHECK(t.go(0, Move::Forward10) == 11);  // slot 10
  CHECK(t.go(9, Move::Previous) == 11);
  CHECK(t.go(0, Move::Last) == 9);
  CHECK(t.go(9, Move::First) == 0);
  CHECK(t.go(7, Move::NextRap) == 8);
  CHECK(t.go(6, Move::PreviousRap) == 4);
  CHECK(t.go(0, Move::NextB) == 2);
  CHECK(t.go(3, Move::NextB) == 6);          // after slot 2 comes d1 (P), d4 (I), then d6
  CHECK(t.go(3, Move::NextDecode) == 4);     // the decode-order moves ignore the display order
  CHECK(t.go(0, Move::ForwardSecond) == 4);  // slot of pts 6
  CHECK(t.go(9, Move::BackSecond) == 5);     // pts 15: the first slot back with pts <= 10 is d5 (pts 9)
}

TEST_CASE("Navigate: display order skips hidden frames", "[fast][gui][navigate]") {
  const Table display(ibbp(3), true);  // decode index 3 (display slot 2) is not shown
  CHECK(display.go(2, Move::Next) == 1);
  CHECK(display.go(1, Move::Previous) == 2);
  CHECK(display.go(0, Move::Forward10) == 9);  // ten of the eleven shown frames
  CHECK(display.go(0, Move::Last) == 9);
  const Table decode(ibbp(3), false);  // decode order has every frame
  CHECK(decode.go(2, Move::Next) == 3);
  CHECK(decode.go(3, Move::Next) == 4);
  // A hidden frame that is selected anyway (a click on its bar) still moves on from where it is.
  CHECK(display.go(3, Move::Next) == 1);
  CHECK(display.go(3, Move::Previous) == 2);
}

namespace {

using namespace std::chrono_literals;

// A real file through the real core: Project, StreamSessions, the Selection model and the FrameNavigator that
// the application binds to them (Main.qml).
struct OpenFile {
  QTemporaryDir dir;
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  std::unique_ptr<StreamSessions> sessions;
  FrameNavigator navigator;

  explicit OpenFile(const QString& path) {
    sessions = std::make_unique<StreamSessions>(coreStreamApi());
    sessions->bind(&project, &jobs, &host, &selection);
    navigator.bind(sessions.get(), &selection);
    project.openFile(path);
    StreamSession* session = sessions->session(project.activeFile());
    REQUIRE(session != nullptr);
    REQUIRE(spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 20s));
    REQUIRE(session->state() == StreamSession::State::Ready);
    REQUIRE(sessions->activeIndex() != nullptr);
  }

  [[nodiscard]] StreamIndexModel* index() const { return sessions->activeIndex(); }
  [[nodiscard]] int frame() const { return selection.frame_decode_index(); }
  // Decode indices of the random access points, in decode order.
  [[nodiscard]] std::vector<int> raps() const {
    std::vector<int> out;
    for (int d = 0; d < index()->frame_count(); ++d) {
      if (index()->frames().is_rap(d)) {
        out.push_back(d);
      }
    }
    return out;
  }
};

QString container_clip(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// FR-DEC-009's own test: from the first frame, "next RAP" three times reaches the third RAP, "previous RAP" goes
// back one. `min_raps` is how many RAPs the clip must have (the in-tree clips have only one or two).
void rap_moves(OpenFile& f, std::size_t min_raps) {
  const std::vector<int> raps = f.raps();
  REQUIRE(raps.size() >= min_raps);
  REQUIRE(f.navigator.available());
  if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
    REQUIRE(f.navigator.goToPosition(0));
  }
  CHECK(f.frame() == 0);
  std::size_t reached = 0;
  for (std::size_t i = 1; i < raps.size() && i <= 3; ++i) {
    CHECK(f.navigator.navigate(QStringLiteral("navigate.nextKey")));
    CHECK(f.frame() == raps[i]);
    reached = i;
  }
  CHECK(reached == std::min<std::size_t>(3, raps.size() - 1));
  if (raps.size() == 4) {
    CHECK_FALSE(f.navigator.navigate(QStringLiteral("navigate.nextKey")));  // no fifth RAP: the selection stays
  }
  CHECK(f.navigator.navigate(QStringLiteral("navigate.previousKey")));
  CHECK(f.frame() == raps[reached - 1]);
}

}  // namespace

// #1539: the index's 1/1 frame-count base (SYN-GEN-0104) is timed at the assumed 25 fps, so ±1 s moves 25 frames;
// a 1/1 time base without SYN-GEN-0104 (a container that really has one) keeps one tick a second.
TEST_CASE("Navigate: ±1 s in the frame-count base moves 25 frames at the assumed rate", "[fast][gui][navigate]") {
  std::vector<SyntheticFrame> frames;
  frames.reserve(60);
  for (std::int64_t i = 0; i < 60; ++i) {
    frames.push_back({i, 900, 26, i == 0, 0});
  }
  const std::vector<std::uint8_t> plain = build_index(frames, 1, 1);
  std::unique_ptr<ovt::fb::StreamIndexT> unpacked(flatbuffers::GetRoot<ovt::fb::StreamIndex>(plain.data())->UnPack());
  auto diag = std::make_unique<ovt::fb::DiagnosticT>();
  diag->severity = ovt::fb::Severity::Info;
  diag->code = "SYN-GEN-0104";
  diag->message = "no timing information; frame-count time base";
  unpacked->diagnostics.push_back(std::move(diag));
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, unpacked.get()));
  const auto span = fbb.GetBufferSpan();

  const auto counted = StreamIndexHandle::adopt(std::vector<std::uint8_t>(span.begin(), span.end()));
  REQUIRE(counted != nullptr);
  const FrameTable assumed(counted->index());
  CHECK(assumed.rate_assumed());
  CHECK(assumed.timebase_num() == 1);
  CHECK(assumed.timebase_den() == 25);
  CHECK(navigation_target(assumed, 0, Move::ForwardSecond) == 25);
  CHECK(navigation_target(assumed, 40, Move::BackSecond) == 15);

  const auto real = StreamIndexHandle::adopt(plain);
  REQUIRE(real != nullptr);
  const FrameTable one_hertz(real->index());
  CHECK_FALSE(one_hertz.rate_assumed());
  CHECK(one_hertz.timebase_den() == 1);
  CHECK(navigation_target(one_hertz, 0, Move::ForwardSecond) == 1);
}

TEST_CASE("FrameNavigator: moves over a real .mp4 in both orders", "[fast][gui][navigate][open]") {
  OpenFile f(container_clip("h264.mp4"));
  const int count = f.index()->frame_count();
  REQUIRE(count >= 12);
  CHECK(f.navigator.frame_count() == count);
  // WI-2.486c AT1: the index is ready and nothing was selected, so the first frame in display order is selected,
  // origin "open".
  CHECK(f.navigator.position() == f.index()->positionOf(f.index()->frames().decode_index_of_display(0)));
  CHECK(f.selection.frame_display_index() == 0);
  CHECK(f.selection.origin() == QStringLiteral("open"));

  for (const bool display : {false, true}) {
    CAPTURE(display);
    f.index()->set_display_order(display);
    if (f.navigator.position() != 0) {  // the frame selected before may already be the first of this order
      REQUIRE(f.navigator.goToPosition(0));
    }
    CHECK(f.navigator.position() == 0);
    const int first = f.frame();
    // →: the next frame in the current order, and the Selection's decode and display indices agree with the index.
    CHECK(f.navigator.navigate(QStringLiteral("navigate.next")));
    CHECK(f.selection.origin() == QStringLiteral("navigator"));
    CHECK(f.navigator.position() == 1);
    CHECK(f.frame() == f.index()->decodeIndexAt(1));
    CHECK(f.selection.frame_display_index() == f.index()->displayIndexOf(f.frame()));
    CHECK(f.frame() != first);
    // ←: back to the first; ← again has nowhere to go and leaves the selection alone.
    CHECK(f.navigator.navigate(QStringLiteral("navigate.previous")));
    CHECK(f.frame() == first);
    CHECK_FALSE(f.navigator.navigate(QStringLiteral("navigate.previous")));
    CHECK(f.frame() == first);
    // Shift+→ is ten positions; End and Home are the ends.
    CHECK(f.navigator.navigate(QStringLiteral("navigate.next10")));
    CHECK(f.navigator.position() == 10);
    CHECK(f.navigator.navigate(QStringLiteral("navigate.last")));
    CHECK(f.navigator.position() == count - 1);
    CHECK_FALSE(f.navigator.navigate(QStringLiteral("navigate.next")));
    CHECK(f.navigator.navigate(QStringLiteral("navigate.first")));
    CHECK(f.navigator.position() == 0);
  }
  CHECK_FALSE(f.navigator.navigate(QStringLiteral("navigate.playPause")));
  CHECK_FALSE(f.navigator.handles(QStringLiteral("navigate.playPause")));
  CHECK(f.navigator.handles(QStringLiteral("navigate.nextType.b")));
}

TEST_CASE("FrameNavigator: the toolbar frame box goes to a position", "[fast][gui][navigate][open]") {
  OpenFile f(container_clip("h264.mp4"));
  const QSignalSpy changed(&f.navigator, &FrameNavigator::stateChanged);
  CHECK(f.navigator.goToPosition(5));
  CHECK(f.navigator.position() == 5);
  CHECK_FALSE(f.navigator.goToPosition(5));  // already there
  CHECK_FALSE(f.navigator.goToPosition(-1));
  CHECK_FALSE(f.navigator.goToPosition(f.index()->frame_count()));
  CHECK(f.navigator.position() == 5);
  CHECK_FALSE(changed.isEmpty());
  f.project.closeAll();
  CHECK_FALSE(f.navigator.available());
  CHECK(f.navigator.position() == -1);
  CHECK_FALSE(f.navigator.navigate(QStringLiteral("navigate.next")));
}

TEST_CASE("FrameNavigator: next and previous RAP on an HEVC clip with a CRA", "[fast][gui][navigate][open]") {
  OpenFile f(container_clip("hevc_eos_cra.hevc"));
  rap_moves(f, 2);
}

// FR-DEC-009's AT in the lanes that have no corpus: four GOPs of the in-tree H.264 clip, so that the third RAP and
// the missing fifth both exist.
TEST_CASE("FrameNavigator: next RAP three times reaches the third RAP (four-GOP H.264 clip)",
          "[fast][gui][navigate][open]") {
  OpenFile f(container_clip("h264_4gop.264"));
  rap_moves(f, 4);
  CHECK(f.raps().size() == 4);
}

TEST_CASE("FrameNavigator: FR-DEC-009 AT on syn_h264_gop60_1080p", "[gui][navigate][open][needs-corpus]") {
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h264_gop60_1080p");
  OpenFile f(QString::fromStdString(clip.string()));
  rap_moves(f, 4);
}
