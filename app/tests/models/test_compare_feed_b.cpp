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
#include <cstdint>
#include <memory>
#include <vector>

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

// The library behind StreamCoreApi, with every playback decoder failing at one display index.
class FailingDecoder final : public FrameDecoder {
 public:
  FailingDecoder(std::unique_ptr<FrameDecoder> inner, int fail_at) : inner_(std::move(inner)), fail_at_(fail_at) {}
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) override {
    if (display_index == fail_at_) {
      out = nullptr;
      error = QStringLiteral("TEST-0001: decode of frame %1 failed").arg(display_index);
      return OVT_E_CORRUPT;
    }
    return inner_->decode(display_index, out, error);
  }

 private:
  std::unique_ptr<FrameDecoder> inner_;
  int fail_at_;
};

class FlakyCore final : public StreamCoreApi {
 public:
  explicit FlakyCore(int fail_at) : fail_at_(fail_at) {}
  ovt_status file_open(const QString& path, ovt_File** out) override { return core_->file_open(path, out); }
  ovt_status container_open(ovt_File* file, ovt_Container** out) override { return core_->container_open(file, out); }
  int track_count(ovt_Container* container) override { return core_->track_count(container); }
  ovt_status track_info(ovt_Container* container, int track_index, std::vector<std::uint8_t>& out) override {
    return core_->track_info(container, track_index, out);
  }
  ovt_status stream_open(ovt_Container* container, int track_index, ovt_Stream** out) override {
    return core_->stream_open(container, track_index, out);
  }
  std::uint8_t stream_codec(ovt_Stream* stream) override { return core_->stream_codec(stream); }
  ovt_status build_index(ovt_Stream* stream, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    return core_->build_index(stream, job, out);
  }
  ovt_status analysis_open(ovt_Stream* stream, ovt_Analysis** out) override {
    return core_->analysis_open(stream, out);
  }
  std::unique_ptr<FrameAnalyzer> make_analyzer(ovt_Analysis* analysis) override {
    return core_->make_analyzer(analysis);
  }
  void analysis_close(ovt_Analysis* analysis) override { core_->analysis_close(analysis); }
  std::unique_ptr<FrameDecoder> make_decoder(ovt_Stream* stream,
                                             const std::shared_ptr<std::timed_mutex>& stream_lock) override {
    return std::make_unique<FailingDecoder>(core_->make_decoder(stream, stream_lock), fail_at_);
  }
  ovt_status hrd_trace(ovt_Stream* stream, int sched_sel_idx, bool nal_hrd, std::vector<std::uint8_t>& out) override {
    return core_->hrd_trace(stream, sched_sel_idx, nal_hrd, out);
  }
  ovt_status hdr_metadata(ovt_Container* container, int track_index, ovt_Job* job,
                          std::vector<std::uint8_t>& out) override {
    return core_->hdr_metadata(container, track_index, job, out);
  }
  ovt_status unit_syntax(ovt_Stream* stream, std::uint32_t unit_index, std::vector<std::uint8_t>& out) override {
    return core_->unit_syntax(stream, unit_index, out);
  }
  ovt_status extract(ovt_Stream* stream, const std::vector<std::uint32_t>& units, const char* to_format,
                     std::vector<std::uint8_t>& out) override {
    return core_->extract(stream, units, to_format, out);
  }
  ovt_status container_tree(ovt_Container* container, std::vector<std::uint8_t>& out) override {
    return core_->container_tree(container, out);
  }
  void stream_close(ovt_Stream* stream) override { core_->stream_close(stream); }
  void container_close(ovt_Container* container) override { core_->container_close(container); }
  void file_close(ovt_File* file) override { core_->file_close(file); }
  QString last_error() override { return core_->last_error(); }

 private:
  std::shared_ptr<StreamCoreApi> core_ = coreStreamApi();
  int fail_at_;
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

  // `second` false: only A is open (B is then A's own file once share() is called).
  explicit TwoFiles(std::shared_ptr<StreamCoreApi> api = coreStreamApi(), bool second = true) {
    sessions = std::make_unique<StreamSessions>(std::move(api));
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
    if (second) {
      project.openAs(clip("hevc.mp4"), Project::Reference);
      b = project.files().at(1).id;
      REQUIRE(spin_until([&] { return ready(b); }, 20s));
      project.setActiveFile(a);
      REQUIRE(compare.b_file_id() == b);
    } else {
      compare.setFileB(a);  // B is the active file itself
      b = a;
      REQUIRE(compare.b_shares_a());
    }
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

TEST_CASE("Compare B feed: while A plays B follows best effort and the stop gives the exact pair",
          "[fast][gui][compare][playback][open]") {
  TwoFiles f;
  f.select(0);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  f.playback.play();
  REQUIRE(f.playback.playing());
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule& schedule = f.playback.schedule();
  REQUIRE(schedule.size() >= 4);
  // A moves on at once; B is not waited for: the slot keeps B's frame 0 (marked not in step) until a newer one is done.
  f.clock->now = start + schedule.due_ns(1);
  f.playback.tick();
  REQUIRE(f.selection.frame_display_index() == schedule.frame(1).display_index);
  CHECK(f.slot != nullptr);  // the newest finished frame stays
  CHECK(f.feed.held_frame() == 0);
  CHECK(f.feed.lagging());                // "B not in step (frame 0)"
  CHECK_FALSE(f.compare.b_pair_exact());  // Selection Info B reads "—" while B is not in step
  CHECK(f.feed.decoding_frame() == -1);
  // B catches up: its newest wanted frame arrives, and the marker goes.
  REQUIRE(spin_until([&] { return f.feed.held_frame() == f.compare.b_frame_index(); }, 20s));
  CHECK_FALSE(f.feed.lagging());
  CHECK(f.compare.b_pair_exact());

  f.clock->now = start + schedule.due_ns(2);
  f.playback.tick();
  f.playback.pause();  // the stop: the paused rule, B's exact frame
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.slot->picture.id.display_index() == f.selection.frame_display_index());
  CHECK_FALSE(f.feed.lagging());
}

TEST_CASE("Compare B feed: B that is A's own file is decoded by a second decoder", "[fast][gui][compare][open]") {
  TwoFiles f(coreStreamApi(), false);
  StreamSession* session = f.sessions->session(f.a);
  REQUIRE(session->second_decoder() != nullptr);
  CHECK(session->second_decoder() != session->decoder());
  f.select(3);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);
  CHECK(f.slot->picture.id.display_index() == 3);
  REQUIRE(spin_until([&] { return f.jobs.activeCount() == 0; }, 20s));
  CHECK(luma(*f.slot) == luma(*f.decode(f.a, 3)));
  f.select(5);  // a step: A's decoder is not touched by B
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  CHECK(f.slot->picture.id.display_index() == 5);
}

TEST_CASE("Compare B feed: A's presented and dropped frames do not change with B",
          "[fast][gui][compare][playback][open]") {
  for (const bool with_b : {false, true}) {
    CAPTURE(with_b);
    TwoFiles f;
    if (!with_b) {
      f.compare.clearB();
    }
    PictureDecodeFeed a_feed;  // slot A's feed, as the Picture panel runs it
    a_feed.set_jobs(&f.jobs);
    a_feed.setSink([](const std::shared_ptr<const PictureFrame>&) {});
    a_feed.setSource(f.sessions->session(f.a)->decoder(), f.sessions->session(f.a)->owner(),
                     f.sessions->session(f.a)->index());
    QObject::connect(&f.selection, &SelectionModel::changed, &a_feed,
                     [&](int) { a_feed.request(f.selection.frame_decode_index(), f.selection.frame_display_index()); });
    QObject::connect(&a_feed, &PictureDecodeFeed::shown, &f.playback,
                     [&](int display) { f.playback.framePresented(display); });
    f.select(0);
    REQUIRE(spin_until([&] { return !a_feed.loading(); }, 20s));
    f.playback.play();
    const std::int64_t start = f.clock->now;
    const PlaybackSchedule schedule = f.playback.schedule();
    for (std::size_t k = 1; k < schedule.size(); ++k) {
      f.clock->now = start + schedule.due_ns(k);
      f.playback.tick();
      REQUIRE(spin_until([&] { return !a_feed.loading(); }, 20s));
    }
    CHECK_FALSE(f.playback.playing());
    CHECK(f.playback.dropped_frames() == 0);
    CHECK(f.playback.presented_frames() == static_cast<int>(schedule.size()) - 1);
    CHECK(a_feed.maxInFlight() == 1);
  }
}

TEST_CASE("Compare B feed: a B that fails at frame N leaves slot B empty with the error, no last picture",
          "[fast][gui][compare][open]") {
  TwoFiles f(std::make_shared<FlakyCore>(4));
  f.select(3);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  REQUIRE(f.slot != nullptr);

  f.select(4);  // B fails here
  REQUIRE(spin_until([&] { return !f.feed.error().isEmpty(); }, 20s));
  CHECK(f.slot == nullptr);  // B's frame 3 is not kept
  CHECK(f.feed.held_frame() == -1);
  CHECK(f.feed.error().startsWith(QStringLiteral("TEST-0001")));
  CHECK(f.feed.decoding_frame() == -1);
  CHECK_FALSE(f.compare.b_pair_exact());
  CHECK(f.compare.b_column_text() == QString::fromUtf8("—"));

  f.select(5);  // the next frame decodes again and clears the error
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  CHECK(f.feed.error().isEmpty());
  REQUIRE(f.slot != nullptr);
}
