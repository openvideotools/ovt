// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.470 (chapter 11 §11.2.3 Play/Pause, §11.2.4 toolbar; FR-DEC-009; #1368): playback at 1×.
//  - PlaybackSchedule: when each shown frame is due (container timestamps, fixed fallback rate).
//  - AT1 (pacing with a fake clock, in CI): a PlaybackController over a real opened file moves the Selection to every
//    frame at its due time, in display order, and the Picture feed behind it shows every one with 0 drops.
//  - Slower than real time: the selection keeps the clock, the feed skips frames and the drop count says how many.
//  - Stops: end of stream, a step or jump, the file closing or changing track; no blocking on a decode.
// The real-time run on the Mac Mini (script, CTest entry and record) is WI-1.470b.
// SPEC-ASSUMPTION(#1368): see playback_controller.h and playback_schedule.h (drops, 60 Hz limit, 25 fps fallback).

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QObject>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "frame_navigator.h"
#include "models/analysis_host.h"
#include "models/jobs_model.h"
#include "models/playback_schedule.h"
#include "models/selection_model.h"
#include "models/space_tap.h"
#include "models/stream_index_model.h"
#include "picture_decode_feed.h"
#include "picture_frame.h"
#include "playback_controller.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"

using namespace ovt::app;           // NOLINT(google-build-using-namespace): test file
using namespace ovt::app::testing;  // NOLINT(google-build-using-namespace): test file

namespace {

using namespace std::chrono_literals;

std::vector<PlaybackFrame> frames_with_pts(const std::vector<std::int64_t>& pts) {
  std::vector<PlaybackFrame> frames;
  frames.reserve(pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i) {
    frames.push_back({static_cast<int>(i) * 2, static_cast<int>(i), pts[i]});
  }
  return frames;
}

class FakeClock final : public PlaybackClock {
 public:
  std::int64_t now_ns() override { return now; }
  std::int64_t now = 1'000'000'000;
};

// A real file through the real core, with the PlaybackController and FrameNavigator the application binds to it.
struct OpenFile {
  QTemporaryDir dir;
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  std::unique_ptr<StreamSessions> sessions;
  FrameNavigator navigator;
  PlaybackController playback;
  std::shared_ptr<FakeClock> clock = std::make_shared<FakeClock>();

  explicit OpenFile(const QString& path) {
    sessions = std::make_unique<StreamSessions>(coreStreamApi());
    sessions->bind(&project, &jobs, &host, &selection);
    navigator.bind(sessions.get(), &selection);
    playback.bind(sessions.get(), &selection);
    playback.setClock(clock);
    project.openFile(path);
    StreamSession* session = sessions->session(project.activeFile());
    REQUIRE(session != nullptr);
    REQUIRE(spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 20s));
    REQUIRE(session->state() == StreamSession::State::Ready);
    REQUIRE(playback.available());
  }
  [[nodiscard]] StreamIndexModel* index() const { return sessions->activeIndex(); }

  // Advances the fake clock to `elapsed_ns` after the start of the run and ticks.
  void tick_at(std::int64_t start_ns, std::int64_t elapsed_ns) {
    clock->now = start_ns + elapsed_ns;
    playback.tick();
  }
};

QString container_clip(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// The picture of a display index, instantly; can hold decodes back.
class ScriptedDecoder final : public FrameDecoder {
 public:
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& /*error*/) override {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      gate_.wait(lock, [this] { return open_; });
    }
    ovt_ColorDescription color{};
    color.chroma_format = 1;
    color.bit_depth = 8;
    out = make_picture_frame(16, 8, color);
    out->picture.id = ovt::fb::FrameId(display_index, display_index);
    return OVT_OK;
  }
  void hold() {
    const std::lock_guard<std::mutex> lock(mutex_);
    open_ = false;
  }
  void release() {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      open_ = true;
    }
    gate_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable gate_;
  bool open_ = true;
};

}  // namespace

TEST_CASE("PlaybackSchedule: due times follow the timestamps", "[fast][gui][playback]") {
  // 24000/1001 fps: pts in ticks of 1/24000 s, 1001 ticks apart.
  const PlaybackSchedule s(frames_with_pts({0, 1001, 2002, 3003, 4004}), 1, 24000);
  REQUIRE(s.size() == 5);
  CHECK(s.from_timestamps());
  CHECK(s.due_ns(0) == 0);
  CHECK(s.due_ns(1) == 41'708'333);
  CHECK(s.due_ns(4) == 166'833'333);
  CHECK(s.frames_per_second() > 23.97);
  CHECK(s.frames_per_second() < 23.98);
  CHECK(s.slot_at(-5) == 0);
  CHECK(s.slot_at(41'708'332) == 0);
  CHECK(s.slot_at(41'708'333) == 1);
  CHECK(s.slot_at(100'000'000) == 2);
  CHECK(s.slot_at(9'000'000'000) == 4);
  CHECK(s.slot_of_display(3) == 3);
  CHECK(s.slot_of_display(5) == 5);  // none: size()
}

TEST_CASE("PlaybackSchedule: variable rate follows pts, a missing time base or flat pts use 25 fps",
          "[fast][gui][playback]") {
  const PlaybackSchedule vfr(frames_with_pts({10, 11, 15, 16}), 1, 100);  // 10 ms ticks
  CHECK(vfr.from_timestamps());
  CHECK(vfr.due_ns(1) == 10'000'000);
  CHECK(vfr.due_ns(2) == 50'000'000);
  CHECK(vfr.due_ns(3) == 60'000'000);

  const PlaybackSchedule no_base(frames_with_pts({0, 1, 2}), 0, 0);
  CHECK_FALSE(no_base.from_timestamps());
  CHECK(no_base.due_ns(2) == 2 * PlaybackSchedule::kFallbackFrameNs);

  const PlaybackSchedule flat(frames_with_pts({0, 5, 5, 9}), 1, 25);  // a repeated pts: not a usable clock
  CHECK_FALSE(flat.from_timestamps());
  CHECK(flat.due_ns(3) == 3 * PlaybackSchedule::kFallbackFrameNs);

  const PlaybackSchedule one(frames_with_pts({7}), 1, 25);
  CHECK(one.frames_per_second() == 0.0);
  CHECK(PlaybackSchedule().empty());
}

TEST_CASE("WI-1.470 AT1: a fake clock presents every frame at its due tick with 0 drops",
          "[fast][gui][playback][open]") {
  OpenFile f(container_clip("h264.mp4"));
  f.index()->set_display_order(false);  // playback is in display order whatever the Timeline shows
  if (f.navigator.position() != 0) {    // a file opens on its first frame (WI-2.486c)
    REQUIRE(f.navigator.goToPosition(0));
  }
  CHECK_FALSE(f.playback.playing());
  f.playback.play();
  REQUIRE(f.playback.playing());
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule& schedule = f.playback.schedule();
  REQUIRE(schedule.size() >= 12);
  CHECK(f.selection.frame_display_index() == schedule.frame(0).display_index);

  int last_display = -1;
  for (std::size_t k = 1; k < schedule.size(); ++k) {
    CAPTURE(k);
    f.tick_at(start, schedule.due_ns(k) - 1);  // a nanosecond early: nothing moves
    CHECK(f.selection.frame_display_index() == schedule.frame(k - 1).display_index);
    f.tick_at(start, schedule.due_ns(k));
    CHECK(f.selection.frame_decode_index() == schedule.frame(k).decode_index);
    CHECK(f.selection.frame_display_index() == schedule.frame(k).display_index);
    CHECK(f.selection.origin() == QStringLiteral("playback"));
    CHECK(f.selection.frame_display_index() > last_display);
    last_display = f.selection.frame_display_index();
    f.playback.framePresented(schedule.frame(k).display_index);
  }
  CHECK_FALSE(f.playback.playing());  // the last frame is the end of the stream
  CHECK(f.playback.lastStop() == PlaybackController::Stop::End);
  CHECK(f.playback.presented_frames() == static_cast<int>(schedule.size()) - 1);
  CHECK(f.playback.dropped_frames() == 0);
}

TEST_CASE("WI-1.470: the Picture feed behind playback shows every frame, and the GUI thread never waits",
          "[fast][gui][playback][open]") {
  OpenFile f(container_clip("h264.mp4"));
  PictureDecodeFeed feed;
  ScriptedDecoder decoder;
  std::vector<int> shown;
  feed.set_jobs(&f.jobs);
  feed.setSink([](const std::shared_ptr<const PictureFrame>&) {});
  feed.setSource(&decoder, QStringLiteral("clip#1"), f.index()->handle());
  QObject::connect(&f.selection, &SelectionModel::changed, &feed,
                   [&](int) { feed.request(f.selection.frame_decode_index(), f.selection.frame_display_index()); });
  QObject::connect(&feed, &PictureDecodeFeed::shown, &f.playback, [&](int display) {
    shown.push_back(display);
    f.playback.framePresented(display);
  });
  if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
    REQUIRE(f.navigator.goToPosition(0));
  }
  REQUIRE(spin_until([&] { return !feed.loading(); }, 5s));

  f.playback.play();
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule schedule = f.playback.schedule();
  for (std::size_t k = 1; k < schedule.size(); ++k) {
    f.tick_at(start, schedule.due_ns(k));
    REQUIRE(spin_until([&] { return !feed.loading(); }, 5s));
  }
  CHECK_FALSE(f.playback.playing());
  CHECK(f.playback.dropped_frames() == 0);
  CHECK(f.playback.presented_frames() == static_cast<int>(schedule.size()) - 1);
  CHECK(feed.maxInFlight() == 1);
  CHECK(shown.back() == schedule.frame(schedule.size() - 1).display_index);

  // Decoding slower than real time: the decode in flight holds while the clock runs on four frames; the selection
  // keeps the clock, the feed shows the newest frame next and the frames in between count as dropped.
  f.playback.play();  // from the last frame: starts over from the first
  const std::int64_t restart = f.clock->now;
  const PlaybackSchedule again = f.playback.schedule();
  REQUIRE(spin_until([&] { return !feed.loading(); }, 5s));
  decoder.hold();
  f.tick_at(restart, again.due_ns(1));  // decode of frame 1 starts and waits
  for (std::size_t k = 2; k <= 4; ++k) {
    f.tick_at(restart, again.due_ns(k));
  }
  CHECK(f.selection.frame_display_index() == again.frame(4).display_index);
  decoder.release();
  REQUIRE(spin_until([&] { return !feed.loading(); }, 5s));
  CHECK(feed.shownDisplayIndex() == again.frame(4).display_index);
  CHECK(f.playback.presented_frames() == 2);  // frames 1 and 4
  CHECK(f.playback.dropped_frames() == 2);    // frames 2 and 3
  f.playback.pause();
}

TEST_CASE("WI-1.470: a late tick skips to the frame due and the skipped frames count as dropped",
          "[fast][gui][playback][open]") {
  OpenFile f(container_clip("h264.mp4"));
  if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
    REQUIRE(f.navigator.goToPosition(0));
  }
  f.playback.play();
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule schedule = f.playback.schedule();
  f.tick_at(start, schedule.due_ns(3) + 1);
  CHECK(f.selection.frame_display_index() == schedule.frame(3).display_index);
  f.playback.framePresented(schedule.frame(3).display_index);
  f.playback.framePresented(schedule.frame(3).display_index);  // twice: counted once
  f.playback.framePresented(schedule.frame(0).display_index);  // the frame playback started at: not counted
  CHECK(f.playback.presented_frames() == 1);
  CHECK(f.playback.dropped_frames() == 2);
  CHECK(f.playback.status_text().contains(QStringLiteral("2 dropped")));
  f.playback.pause();
  CHECK(f.playback.status_text().isEmpty());
}

TEST_CASE("WI-1.470: the wake-up after a frame is timed from the clock after the selection, not before it",
          "[fast][gui][playback][open]") {
  // Every panel's handler of the selection runs on the GUI thread inside selectFrame(): here one costs 30 ms of the
  // fake clock. The next wake-up must be the time left to the next frame's due time from then, not from before.
  OpenFile f(container_clip("h264.mp4"));
  if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
    REQUIRE(f.navigator.goToPosition(0));
  }
  const std::int64_t handler_cost = 30'000'000;
  QObject::connect(&f.selection, &SelectionModel::changed, &f.selection, [&](int) { f.clock->now += handler_cost; });
  f.playback.play();
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule schedule = f.playback.schedule();
  REQUIRE(schedule.size() >= 6);
  CAPTURE(schedule.due_ns(2) - schedule.due_ns(1));
  REQUIRE(schedule.due_ns(2) - schedule.due_ns(1) > handler_cost);  // a clip that can keep up with that cost
  f.clock->now = start + schedule.due_ns(1);
  f.playback.tick();
  CHECK(f.selection.frame_display_index() == schedule.frame(1).display_index);
  f.playback.framePresented(schedule.frame(1).display_index);
  const std::int64_t left = start + schedule.due_ns(2) - f.clock->now;  // after the handler cost
  REQUIRE(left > 0);
  CHECK(f.playback.wakeIntervalMs() == static_cast<int>((left + 999'999) / 1'000'000));
  // Followed to the end with every wake-up on time, no frame is skipped.
  while (f.playback.playing()) {
    f.clock->now += static_cast<std::int64_t>(f.playback.wakeIntervalMs()) * 1'000'000;
    f.playback.tick();
    f.playback.framePresented(f.selection.frame_display_index());
  }
  CHECK(f.playback.dropped_frames() == 0);
}

TEST_CASE("WI-1.470: playback pauses on a step, a jump and when the file closes", "[fast][gui][playback][open]") {
  OpenFile f(container_clip("h264.mp4"));
  const QSignalSpy playing_changed(&f.playback, &PlaybackController::playingChanged);

  SECTION("a step") {
    if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
      REQUIRE(f.navigator.goToPosition(0));
    }
    f.playback.play();
    REQUIRE(f.playback.playing());
    CHECK(f.navigator.navigate(QStringLiteral("navigate.next")));
    CHECK_FALSE(f.playback.playing());
    CHECK(f.playback.lastStop() == PlaybackController::Stop::Navigation);
  }
  SECTION("a jump to a position") {
    if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
      REQUIRE(f.navigator.goToPosition(0));
    }
    f.playback.play();
    REQUIRE(f.navigator.goToPosition(7));
    CHECK_FALSE(f.playback.playing());
    CHECK(f.playback.lastStop() == PlaybackController::Stop::Navigation);
  }
  SECTION("closing the file") {
    if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
      REQUIRE(f.navigator.goToPosition(0));
    }
    f.playback.play();
    f.project.closeAll();
    CHECK_FALSE(f.playback.playing());
    CHECK(f.playback.lastStop() == PlaybackController::Stop::FileChanged);
    CHECK_FALSE(f.playback.available());
    f.playback.play();  // nothing to play
    CHECK_FALSE(f.playback.playing());
  }
  SECTION("pause and toggle") {
    if (f.navigator.position() != 0) {  // a file opens on its first frame (WI-2.486c)
      REQUIRE(f.navigator.goToPosition(0));
    }
    CHECK(f.playback.activate(QStringLiteral("navigate.playPause")));
    CHECK(f.playback.playing());
    CHECK_FALSE(f.playback.activate(QStringLiteral("navigate.next")));
    f.playback.toggle();
    CHECK_FALSE(f.playback.playing());
    CHECK(f.playback.lastStop() == PlaybackController::Stop::User);
    f.playback.pause();  // already paused
    CHECK(playing_changed.count() == 2);
  }
  CHECK_FALSE(f.playback.playing());
}

TEST_CASE("WI-1.470: play starts at the selected frame, from the first when nothing or the last is selected",
          "[fast][gui][playback][open]") {
  OpenFile f(container_clip("h264.mp4"));
  f.playback.play();  // the first frame is selected on open (WI-2.486c)
  REQUIRE(f.playback.playing());
  CHECK(f.playback.schedule().frame(0).display_index == 0);
  CHECK(f.selection.frame_display_index() == 0);
  f.playback.pause();

  f.index()->set_display_order(true);
  const int last = f.index()->frame_count() - 1;
  REQUIRE(f.navigator.goToPosition(last - 3));
  const int selected = f.selection.frame_decode_index();
  f.playback.play();
  CHECK(f.playback.schedule().frame(0).decode_index == selected);
  CHECK(f.playback.schedule().size() == 4);
  f.playback.pause();

  REQUIRE(f.navigator.goToPosition(last));
  f.playback.play();  // at the end: again from the first frame
  CHECK(f.playback.schedule().frame(0).display_index == 0);
  CHECK(f.playback.schedule().size() >= 12);
  f.playback.pause();
}

// ---- Space: a tap plays or pauses, Space held with the pointer down pans (#1419) -----------------------------------

TEST_CASE("WI-1.470 (#1419): a Space tap is a press and release with no pointer press between",
          "[fast][gui][playback]") {
  SpaceTap tap;
  tap.press(false, false);
  CHECK(tap.release(false));
  CHECK_FALSE(tap.release(false));  // one release, one tap

  // Auto-repeat while held: the repeats neither start nor end a tap; the final release is one tap.
  tap.press(false, false);
  for (int i = 0; i < 5; ++i) {
    tap.press(true, false);
    CHECK_FALSE(tap.release(true));
  }
  CHECK(tap.release(false));

  // Space held while the pointer goes down (the Picture panel's pan): no tap.
  tap.press(false, false);
  tap.pointer_pressed();
  CHECK_FALSE(tap.release(false));

  // A pointer press before the Space press does not spoil the next tap.
  tap.pointer_pressed();
  tap.press(false, false);
  CHECK(tap.release(false));

  // A text input (or button, combo box, spin box) with the focus keeps its Space.
  tap.press(false, true);
  CHECK_FALSE(tap.release(false));

  // A press forgotten by reset() (window deactivated, filter off) ends nothing.
  tap.press(false, false);
  tap.reset();
  CHECK_FALSE(tap.release(false));
}

TEST_CASE("WI-1.470: playback stops when the active stream changes to another track", "[fast][gui][playback][open]") {
  OpenFile f(container_clip("three_tracks.mp4"));  // track 0 AAC, track 1 H.264, track 2 H.265
  f.playback.play();
  REQUIRE(f.playback.playing());
  const StreamIndexModel* before = f.index();
  const std::size_t frames = f.playback.schedule().size();

  // A project that stored the second video track reopens the file on it: a new session, a new index.
  REQUIRE(f.project.setTrackIndex(f.project.activeFile(), 2));
  const QString saved = f.dir.filePath(QStringLiteral("tracks.ovtproj"));
  REQUIRE(f.project.saveAs(saved));
  REQUIRE(f.project.load(saved));
  CHECK_FALSE(f.playback.playing());
  CHECK(f.playback.lastStop() == PlaybackController::Stop::FileChanged);
  StreamSession* reloaded = f.sessions->session(f.project.activeFile());
  REQUIRE(reloaded != nullptr);
  REQUIRE(spin_until([&] { return reloaded->state() == StreamSession::State::Ready; }, 10s));
  CHECK(reloaded->trackIndex() == 2);
  CHECK_FALSE(f.playback.playing());

  // Play on the new track starts from its own frames.
  REQUIRE(f.playback.available());
  f.playback.play();
  CHECK(f.playback.playing());
  CHECK(f.playback.schedule().size() == frames);  // both video tracks of the clip have 12 frames
  CHECK(f.index() != nullptr);
  CHECK(f.index() != before);
  f.playback.pause();
}

// #1539: a raw x264 stream (VUI timing, fixed_frame_rate_flag 0) plays at its stated 25 fps; a stream without timing
// (the index's 1/1 frame-count base with SYN-GEN-0104) plays at the assumed 25 fps and says so.
TEST_CASE("#1539: raw H.264 plays at its VUI rate, and a stream without timing at an assumed 25 fps",
          "[fast][gui][playback][open]") {
  SECTION("x264 Annex B: 1/50, two ticks a frame, not assumed") {
    OpenFile f(container_clip("h264.264"));
    const FrameTable& table = f.index()->frames();
    CHECK(table.timebase_num() == 1);
    CHECK(table.timebase_den() == 50);
    CHECK_FALSE(table.rate_assumed());
    f.playback.play();
    REQUIRE(f.playback.playing());
    CHECK(f.playback.schedule().from_timestamps());
    CHECK(f.playback.schedule().due_ns(1) == 40'000'000);
    CHECK(f.playback.frame_rate() == 25.0);
    CHECK_FALSE(f.playback.rate_assumed());
    CHECK_FALSE(f.playback.status_text().contains(QStringLiteral("assumed")));
    f.playback.pause();
  }
  SECTION("no timing: the frame-count base at the assumed rate") {
    const QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("aom_420.obu"));
    {
      // The index_builder fuzz seed without its selector byte: a libaom OBU stream without timing_info.
      QFile seed(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/fuzz/corpus/index_builder/seed_s_av1_aom_420.bin"));
      REQUIRE(seed.open(QIODevice::ReadOnly));
      const QByteArray bytes = seed.readAll().mid(1);
      QFile out(path);
      REQUIRE(out.open(QIODevice::WriteOnly));
      REQUIRE(out.write(bytes) == bytes.size());
    }
    OpenFile f(path);
    const FrameTable& table = f.index()->frames();
    CHECK(table.timebase_num() == 1);
    CHECK(table.timebase_den() == 25);
    CHECK(table.rate_assumed());
    f.playback.play();
    REQUIRE(f.playback.playing());
    CHECK(f.playback.schedule().due_ns(1) == 40'000'000);
    CHECK(f.playback.frame_rate() == 25.0);
    CHECK(f.playback.rate_assumed());
    CHECK(f.playback.status_text().startsWith(QStringLiteral("Playing 25.0 fps (assumed)")));
    CHECK(PlaybackController::rate_assumed_reason() == QStringLiteral("no timing information; frame-count time base"));
    f.playback.pause();
  }
}
