// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.486c (chapter 11 §11.3.2 Compare, §11.4.1 SelectionB; FR-PLN-007): slot B decoded from B's own file. Two real
// files through the real core: h264.mp4 is A, hevc.mp4 is B (a reference file). Slot B must hold exactly the B frame
// SelectionB names, or nothing; a picture that is not the pair's is never kept (the ruling on #1493).

#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>

#include <QCoreApplication>

#include <chrono>
#include <memory>

#include "compare_controller.h"
#include "compare_feed_b.h"
#include "frame_navigator.h"
#include "models/analysis_host.h"
#include "models/jobs_model.h"
#include "models/playback_schedule.h"
#include "models/selection_model.h"
#include "models/stream_index_model.h"
#include "picture_decode_feed.h"
#include "playback_controller.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

using namespace ovt::app;           // NOLINT(google-build-using-namespace): test file
using namespace ovt::app::testing;  // NOLINT(google-build-using-namespace): test file

namespace {

using namespace std::chrono_literals;

QString clip(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// The bytes of plane 0 of a picture, to tell two pictures apart.
QByteArray luma(const PictureFrame& frame) {
  const auto& plane = frame.planes.at(0);
  return {reinterpret_cast<const char*>(plane.data()), static_cast<qsizetype>(plane.size())};
}

class FakeClock final : public PlaybackClock {
 public:
  std::int64_t now_ns() override { return now; }
  std::int64_t now = 1'000'000'000;
};

struct TwoFiles {
  QTemporaryDir dir;
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  std::unique_ptr<StreamSessions> sessions;
  FrameNavigator navigator;
  PlaybackController playback;
  std::shared_ptr<FakeClock> clock = std::make_shared<FakeClock>();
  CompareController compare;
  CompareFeedB feed;
  std::shared_ptr<const PictureFrame> slot;  // what the feed put into slot B
  int slot_writes = 0;
  QString a;
  QString b;

  TwoFiles() {
    sessions = std::make_unique<StreamSessions>(coreStreamApi());
    sessions->bind(&project, &jobs, &host, &selection);
    navigator.bind(sessions.get(), &selection);
    playback.bind(sessions.get(), &selection);
    playback.setClock(clock);
    compare.set_selection(&selection);
    compare.bindProject(&project);
    compare.bindSessions(sessions.get());
    project.openFile(clip("h264.mp4"));
    a = project.activeFile();
    REQUIRE(spin_until([&] { return ready(a); }, 20s));
    project.openAs(clip("hevc.mp4"), Project::Reference);
    b = project.files().at(1).id;
    REQUIRE(spin_until([&] { return ready(b); }, 20s));
    project.setActiveFile(a);
    REQUIRE(compare.b_file_id() == b);
    feed.setSlot([this](const std::shared_ptr<const PictureFrame>& frame) {
      slot = frame;
      ++slot_writes;
    });
    feed.set_jobs(&jobs);
    feed.set_sessions(sessions.get());
    feed.set_playback(&playback);
    feed.set_compare(&compare);
  }

  [[nodiscard]] bool ready(const QString& id) const {
    const StreamSession* session = sessions->session(id);
    return session != nullptr && session->state() == StreamSession::State::Ready;
  }

  // Selects A's frame at display index `display`.
  void select(int display) {
    const int decode = sessions->session(a)->indexModel()->frames().decode_index_of_display(display);
    REQUIRE(decode >= 0);
    selection.selectFrame(decode, display, QStringLiteral("test"));
  }

  // The picture of `display` decoded straight from file `id`'s session (call when the feed is idle).
  [[nodiscard]] std::shared_ptr<PictureFrame> decode(const QString& id, int display) const {
    std::shared_ptr<PictureFrame> out;
    QString error;
    REQUIRE(sessions->session(id)->decoder()->decode(display, out, error) == OVT_OK);
    REQUIRE(out != nullptr);
    return out;
  }
};

}  // namespace

TEST_CASE("Compare B feed: slot B holds B's own frame, decoded from B's file", "[fast][gui][compare][open]") {
  TwoFiles f;
  REQUIRE(f.compare.b_frame_count() > 5);
  f.select(3);
  REQUIRE(f.compare.b_frame_index() == 3);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.feed.held_frame() == 3);
  CHECK(f.slot->picture.id.display_index() == 3);
  CHECK(f.compare.b_column_text() == QStringLiteral("3"));

  // The pixels are the HEVC file's, not the H.264 file's.
  REQUIRE(spin_until([&] { return f.jobs.activeCount() == 0; }, 20s));
  CHECK(luma(*f.slot) == luma(*f.decode(f.b, 3)));
  CHECK(luma(*f.slot) != luma(*f.decode(f.a, 3)));
}

TEST_CASE("Compare B feed: after a step the slot is empty until B's exact frame is decoded",
          "[fast][gui][compare][open]") {
  TwoFiles f;
  f.select(2);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.feed.held_frame() == 2);

  f.select(4);
  // Right after the step: B's frame 2 is not the pair's, so it is not in the slot and Selection Info B reads "—".
  CHECK(f.slot == nullptr);
  CHECK_FALSE(f.compare.b_pair_exact());
  CHECK(f.compare.b_column_text() == QString::fromUtf8("—"));
  CHECK(f.feed.decoding_frame() == 4);

  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.slot->picture.id.display_index() == 4);
  CHECK(f.feed.decoding_frame() == -1);
  CHECK(f.compare.b_column_text() == QStringLiteral("4"));
}

TEST_CASE("Compare B feed: a burst of steps never leaves a stale B in the slot", "[fast][gui][compare][open]") {
  TwoFiles f;
  for (int display = 0; display < 6; ++display) {
    f.select(display);
    if (f.slot != nullptr) {
      CHECK(f.slot->picture.id.display_index() == f.compare.b_frame_index());
    }
  }
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.slot->picture.id.display_index() == 5);
}

TEST_CASE("Compare B feed: past B's end the slot is empty and nothing is decoded", "[fast][gui][compare][open]") {
  TwoFiles f;
  f.select(1);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);

  const int a_frame = f.selection.frame_decode_index();
  f.compare.set_frame_offset(f.compare.b_frame_count());  // SelectionB falls off B's end
  CHECK(f.selection.frame_decode_index() == a_frame);     // A is unchanged
  REQUIRE(f.compare.b_frame_index() == -1);
  CHECK(f.slot == nullptr);
  CHECK(f.feed.held_frame() == -1);
  CHECK(f.feed.decoding_frame() == -1);
  CHECK(f.compare.b_empty());
  CHECK(f.compare.b_column_text() == QString::fromUtf8("—"));
}

TEST_CASE("Compare B feed: Set as B from memory is left alone", "[fast][gui][compare][open]") {
  TwoFiles f;
  f.select(1);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  const int writes = f.slot_writes;
  f.compare.setAsBFromMemory();
  f.compare.snapshotTaken(true);
  REQUIRE(f.compare.b_source() == QStringLiteral("memory"));
  f.select(2);
  QCoreApplication::processEvents();
  CHECK(f.slot_writes == writes);  // the feed lets go of the slot: nothing it writes can replace the snapshot
  CHECK(f.compare.b_pair_exact());
}

TEST_CASE("Compare B feed: B is not requested while A plays, and the stop requests B's exact frame",
          "[fast][gui][compare][playback][open]") {
  TwoFiles f;
  f.select(0);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  f.playback.play();
  REQUIRE(f.playback.playing());
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule& schedule = f.playback.schedule();
  REQUIRE(schedule.size() >= 4);
  // The first step of playback: SelectionB moved, but B is not decoded for it and the slot holds nothing.
  f.clock->now = start + schedule.due_ns(1);
  f.playback.tick();
  REQUIRE(f.selection.frame_display_index() == schedule.frame(1).display_index);
  CHECK(f.slot == nullptr);
  CHECK(f.feed.decoding_frame() == -1);
  CHECK_FALSE(f.compare.b_pair_exact());
  QCoreApplication::processEvents();
  CHECK(f.slot == nullptr);

  f.playback.pause();  // the stop: B's exact frame is requested once
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.slot->picture.id.display_index() == f.selection.frame_display_index());
}
