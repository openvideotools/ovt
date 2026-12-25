// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.486c (chapter 11 §11.3.2 Compare, §11.4.1 SelectionB; FR-PLN-007): slot B decoded from B's own file. Two real
// files through the real core: h264.mp4 is A, hevc.mp4 is B (a reference file). Slot B must hold exactly the B frame
// SelectionB names, or nothing; a picture that is not the pair's is never kept (the ruling on #1493).

#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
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

// Blocks every decode of the wrapped decoder until the gate opens (or 30 s pass: a test that forgot to open it ends).
struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool open = false;
  void release() {
    {
      const std::scoped_lock lock(mutex);
      open = true;
    }
    cv.notify_all();
  }
  void wait() {
    std::unique_lock lock(mutex);
    cv.wait_for(lock, 30s, [&] { return open; });
  }
};

class GatedDecoder final : public FrameDecoder {
 public:
  GatedDecoder(std::unique_ptr<FrameDecoder> inner, std::shared_ptr<Gate> gate)
      : inner_(std::move(inner)), gate_(std::move(gate)) {}
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) override {
    gate_->wait();
    return inner_->decode(display_index, out, error);
  }

 private:
  std::unique_ptr<FrameDecoder> inner_;
  std::shared_ptr<Gate> gate_;
};

class FlakyCore final : public StreamCoreApi {
 public:
  // `fail_at` >= 0: every decoder fails at that display index. `gate`: the decoders of every stream after the first
  // (slot B's file) block on it.
  explicit FlakyCore(int fail_at, std::shared_ptr<Gate> gate = {}) : fail_at_(fail_at), gate_(std::move(gate)) {}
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
    stream_ = stream;
    lock_ = stream_lock;
    std::unique_ptr<FrameDecoder> decoder = core_->make_decoder(stream, stream_lock);
    if (fail_at_ >= 0) {
      decoder = std::make_unique<FailingDecoder>(std::move(decoder), fail_at_);
    }
    // Each session asks for its two decoders one after the other. A is the first file opened (decoders 0 and 1); every
    // decoder after that belongs to B's file and blocks on the gate.
    if (gate_ != nullptr && made_++ >= 2) {
      decoder = std::make_unique<GatedDecoder>(std::move(decoder), gate_);
    }
    return decoder;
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
  // The stream and lock of the last decoder made (the decoder-consistency diagnostic builds its own over them).
  [[nodiscard]] ovt_Stream* stream() const { return stream_; }
  [[nodiscard]] std::shared_ptr<std::timed_mutex> lock() const { return lock_; }

 private:
  std::shared_ptr<StreamCoreApi> core_ = coreStreamApi();
  int fail_at_;
  std::shared_ptr<Gate> gate_;
  int made_ = 0;
  ovt_Stream* stream_ = nullptr;
  std::shared_ptr<std::timed_mutex> lock_;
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
  explicit TwoFiles(std::shared_ptr<StreamCoreApi> api = coreStreamApi(), bool second = true,
                    const QString& a_path = {}, const QString& b_path = {}, bool real_clock = false) {
    sessions = std::make_unique<StreamSessions>(std::move(api));
    sessions->bind(&project, &jobs, &host, &selection);
    navigator.bind(sessions.get(), &selection);
    playback.bind(sessions.get(), &selection);
    if (!real_clock) {
      playback.setClock(clock);
    }
    compare.set_selection(&selection);
    compare.bindProject(&project);
    compare.bindSessions(sessions.get());
    project.openFile(a_path.isEmpty() ? clip("h264.mp4") : a_path);
    a = project.activeFile();
    REQUIRE(spin_until([&] { return ready(a); }, 20s));
    if (second) {
      project.openAs(b_path.isEmpty() ? clip("hevc.mp4") : b_path, Project::Reference);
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

struct Visible {
  QByteArray raw_luma;  // the whole plane-0 buffer, as luma() returns it
  std::array<QByteArray, 3> planes;
  std::array<int, 3> row_bytes{};  // visible bytes per row
};

Visible visible(const PictureFrame& frame) {
  Visible v;
  v.raw_luma = luma(frame);
  for (std::size_t i = 0; i < frame.picture.num_planes && i < 3; ++i) {
    const ovt::render::PlaneData& p = frame.picture.planes[i];
    const std::size_t row = static_cast<std::size_t>(p.width) * p.sample_bytes;
    v.row_bytes[i] = static_cast<int>(row);
    for (std::size_t y = 0; y < p.height; ++y) {
      const std::span<const std::uint8_t> line =
          std::span<const std::uint8_t>(frame.planes.at(i)).subspan(y * p.stride_bytes, row);
      v.planes[i].append(reinterpret_cast<const char*>(line.data()), static_cast<qsizetype>(row));
    }
  }
  return v;
}

Visible decode_visible(FrameDecoder& decoder, int display, QString* error) {
  std::shared_ptr<PictureFrame> picture;
  if (decoder.decode(display, picture, *error) != OVT_OK || picture == nullptr) {
    return {};
  }
  return visible(*picture);
}

// Empty when equal; otherwise "plane P: N bytes differ, first at (x, y) offset O, rows A..B".
std::string diff(const Visible& got, const Visible& want) {
  std::string out;
  for (std::size_t i = 0; i < 3; ++i) {
    if (got.planes[i] == want.planes[i]) {
      continue;
    }
    const int row = std::max(want.row_bytes[i], 1);
    qsizetype count = 0;
    qsizetype first = -1;
    qsizetype last = -1;
    const qsizetype n = std::min(got.planes[i].size(), want.planes[i].size());
    for (qsizetype k = 0; k < n; ++k) {
      if (got.planes[i][k] != want.planes[i][k]) {
        ++count;
        first = first < 0 ? k : first;
        last = k;
      }
    }
    out += "plane " + std::to_string(i) + ": " + std::to_string(count) + " bytes differ (sizes " +
           std::to_string(got.planes[i].size()) + "/" + std::to_string(want.planes[i].size()) + ")";
    if (first >= 0) {
      out += ", first at (x=" + std::to_string(first % row) + ", y=" + std::to_string(first / row) + ") offset " +
             std::to_string(first) + ", rows " + std::to_string(first / row) + ".." + std::to_string(last / row);
    }
    out += "; ";
  }
  return out;
}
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

// AT4 (deterministic): A's picture feed plays the whole clip on the fake clock while B's decoder is blocked on a gate
// for the entire run. The clock advances on schedule and A is waited for only with a timeout: if B could hold A up (a
// shared decoder or lock, a pool thread, the GUI thread), A's frames would not arrive. The counts must be the run's
// without B.
struct PlayRun {
  int presented = 0;
  int dropped = 0;
  int max_in_flight = 0;
};

PlayRun play_with_a_feed(TwoFiles& f, const std::shared_ptr<Gate>& gate) {
  PictureDecodeFeed a_feed;  // slot A's feed, as the Picture panel runs it
  a_feed.set_jobs(&f.jobs);
  a_feed.setSink([](const std::shared_ptr<const PictureFrame>&) {});
  StreamSession* session = f.sessions->session(f.a);
  a_feed.setSource(session->decoder(), session->owner(), session->index());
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
    f.playback.tick();  // on schedule, whatever B is doing
    // A's frame k must arrive although B's decode (if any) is still blocked: a timeout here is A held up by B.
    REQUIRE(spin_until([&] { return a_feed.shownDisplayIndex() == schedule.frame(k).display_index; }, 20s));
  }
  if (gate != nullptr) {
    gate->release();
  }
  REQUIRE(spin_until([&] { return !a_feed.loading() && f.jobs.activeCount() == 0; }, 20s));
  REQUIRE_FALSE(f.playback.playing());
  return {f.playback.presented_frames(), f.playback.dropped_frames(), a_feed.maxInFlight()};
}

TEST_CASE("Compare B feed: a B that never returns does not change A's presented and dropped frames",
          "[fast][gui][compare][playback][open]") {
  PlayRun without_b;
  {
    TwoFiles f;
    f.compare.clearB();
    without_b = play_with_a_feed(f, nullptr);
  }
  auto gate = std::make_shared<Gate>();
  PlayRun with_b;
  {
    TwoFiles f(std::make_shared<FlakyCore>(-1, gate));
    REQUIRE(f.compare.has_b());
    with_b = play_with_a_feed(f, gate);
    gate->release();
  }
  CHECK(without_b.dropped == 0);
  CHECK(with_b.dropped == without_b.dropped);
  CHECK(with_b.presented == without_b.presented);
  CHECK(with_b.max_in_flight == 1);
}

TEST_CASE("Compare B feed: playing past B's end leaves slot B empty even with a decode in flight",
          "[fast][gui][compare][playback][open]") {
  TwoFiles f;
  f.compare.set_frame_offset(f.compare.b_frame_count() - 2);  // A frame 0 pairs with B's second-last frame
  f.select(0);
  REQUIRE(spin_until([&] { return f.compare.b_pair_exact(); }, 20s));
  f.playback.play();
  const std::int64_t start = f.clock->now;
  const PlaybackSchedule& schedule = f.playback.schedule();
  REQUIRE(schedule.size() >= 4);
  f.clock->now = start + schedule.due_ns(1);
  f.playback.tick();  // B's last frame is requested and not yet handled
  REQUIRE(f.compare.b_frame_index() == f.compare.b_frame_count() - 1);
  f.clock->now = start + schedule.due_ns(2);
  f.playback.tick();  // A is past B's end now
  REQUIRE(f.compare.b_frame_index() == -1);
  CHECK(f.slot == nullptr);
  REQUIRE(spin_until([&] { return f.jobs.activeCount() == 0; }, 20s));
  QCoreApplication::processEvents();
  CHECK(f.slot == nullptr);  // the decode that finished meanwhile did not fill the slot
  CHECK(f.feed.held_frame() == -1);
  CHECK_FALSE(f.feed.lagging());
  f.playback.pause();
}

namespace {
// One pass over frames 0..frames-1 (forwards or backwards) with `decoder`; a decode that fails says why.
void decode_pass(FrameDecoder* decoder, std::vector<Visible>& out, bool backwards, int& hw_pictures) {
  const int frames = static_cast<int>(out.size());
  const auto* core_decoder = dynamic_cast<const CoreFrameDecoder*>(decoder);
  for (int i = 0; i < frames; ++i) {
    const int display = backwards ? frames - 1 - i : i;
    std::shared_ptr<PictureFrame> picture;
    QString error;
    const ovt_status status = decoder->decode(display, picture, error);
    if (status != OVT_OK || picture == nullptr) {
      std::printf("both-decoders: %s decode of frame %d failed (status %d): %s\n",
                  backwards ? "decoder 2" : "decoder 1", display, static_cast<int>(status), qPrintable(error));
      continue;
    }
    out[static_cast<std::size_t>(display)] = visible(*picture);
    hw_pictures += core_decoder != nullptr && core_decoder->last_hw_decoded() == 1 ? 1 : 0;
  }
}

// What differs between decoder 1's frame `i` and decoder 2's, and which frame of decoder 2 it equals.
void report_pair(int i, const std::vector<Visible>& first, const std::vector<Visible>& second,
                 const std::array<int, 2>& hw_pictures) {
  const auto at = static_cast<std::size_t>(i);
  std::printf(
      "both-decoders: frame %d, decoder 1 forwards vs decoder 2 backwards (%d / %d pictures from hardware): %s\n", i,
      hw_pictures[0], hw_pictures[1], diff(first[at], second[at]).c_str());
  for (std::size_t j = 0; j < second.size(); ++j) {
    if (second[j].planes[0] == first[at].planes[0]) {
      std::printf("both-decoders: frame %d of decoder 1 equals frame %zu of decoder 2\n", i, j);
    }
  }
}
}  // namespace

namespace {
// FR-API-005 / chapter 12 §12.3.1 rule 4: the two decoders of one stream are two handles, each used by one thread at
// a time, and decoding reads the stream's immutable index and RAP table only. Two jobs decode the same stream at once;
// a debug build's misuse assertion (and TSan where the app models run under it) catches a violation.
void both_decoders_round(int round) {
  CAPTURE(round);
  TwoFiles f(coreStreamApi(), false);
  StreamSession* session = f.sessions->session(f.a);
  REQUIRE(session->decoder() != nullptr);
  REQUIRE(session->second_decoder() != nullptr);
  // The fixture's compare feed has its own job decoding B's first frame on the second decoder (B is A's own file here):
  // a decoder is used by one thread at a time (FR-API-005), so unbind the feed and let that job finish before this
  // case drives both decoders itself. Without it the case raced with the feed: decoder 2 sometimes returned no picture.
  f.feed.set_compare(nullptr);
  REQUIRE(spin_until([&] { return f.jobs.activeCount() == 0; }, 20s));
  QCoreApplication::processEvents();
  const int frames = std::min(session->indexModel()->frame_count(), 20);
  std::vector<Visible> first(static_cast<std::size_t>(frames));
  std::vector<Visible> second(static_cast<std::size_t>(frames));
  std::array<int, 2> hw_pictures{};  // pictures each decoder really decoded in hardware
  std::thread a([&] { decode_pass(session->decoder(), first, false, hw_pictures[0]); });
  std::thread b([&] { decode_pass(session->second_decoder(), second, true, hw_pictures[1]); });  // the order differs
  a.join();
  b.join();
  for (int i = 0; i < frames; ++i) {
    const auto at = static_cast<std::size_t>(i);
    CAPTURE(i, hw_pictures[0], hw_pictures[1]);
    CHECK_FALSE(first[at].planes[0].isEmpty());
    // The comparison of the first version of this case (whole luma plane, bytes); the message adds what differs.
    const bool same = first[at].raw_luma == second[at].raw_luma;
    CHECK(same);
    if (!same) {
      report_pair(i, first, second, hw_pictures);
    }
  }
}
}  // namespace

TEST_CASE("Compare B feed: both decoders of one stream decode at the same time", "[fast][gui][compare][open]") {
  // Many rounds, each with freshly opened decoders: a start-up race shows in a few of them, not in every run.
  for (int round = 0; round < 20; ++round) {
    both_decoders_round(round);
  }
}

// The feeds' choice of decoder (Dual view's slot B binds `secondDecoder` to "B is A's own file"; the QML side of that
// is test_compare_two_files.py): the first decoder by default, the second on request, never the same one for both.
TEST_CASE("Compare B feed: secondDecoder picks the session's second decoder", "[fast][gui][compare][open]") {
  TwoFiles f(coreStreamApi(), false);
  StreamSession* session = f.sessions->session(f.a);
  REQUIRE(session->decoder() != nullptr);
  REQUIRE(session->second_decoder() != nullptr);
  REQUIRE(session->decoder() != session->second_decoder());
  PictureDecodeFeed a_feed;
  PictureDecodeFeed b_feed;
  for (PictureDecodeFeed* feed : {&a_feed, &b_feed}) {
    feed->set_jobs(&f.jobs);
    feed->set_sessions(f.sessions.get());
    feed->set_file_id(f.a);
  }
  b_feed.set_second_decoder(true);
  CHECK(a_feed.source_decoder() == session->decoder());
  CHECK(b_feed.source_decoder() == session->second_decoder());
  CHECK(a_feed.source_decoder() != b_feed.source_decoder());
  b_feed.set_second_decoder(false);  // B is another file again: its own session, the first decoder
  CHECK(b_feed.source_decoder() == session->decoder());
}

// One decoder called from two threads (two feeds that ended up on one decoder): the calls take turns and each returns
// the picture it asked for, however they interleave (a forward pass and a backward pass make the decoder seek back and
// forth). After shut() (the session is closing) a call fails at once.
TEST_CASE("Compare B feed: one decoder called from two threads returns the picture asked for",
          "[fast][gui][compare][open]") {
  TwoFiles f(coreStreamApi(), false);
  StreamSession* session = f.sessions->session(f.a);
  REQUIRE(session->decoder() != nullptr);
  f.feed.set_compare(nullptr);
  REQUIRE(spin_until([&] { return f.jobs.activeCount() == 0; }, 20s));
  QCoreApplication::processEvents();
  const int frames = std::min(session->indexModel()->frame_count(), 20);
  std::vector<Visible> want(static_cast<std::size_t>(frames));
  std::array<int, 2> unused{};
  decode_pass(session->decoder(), want, false, unused[0]);
  std::vector<Visible> first(static_cast<std::size_t>(frames));
  std::vector<Visible> second(static_cast<std::size_t>(frames));
  for (int round = 0; round < 10; ++round) {
    std::thread a([&] { decode_pass(session->decoder(), first, false, unused[0]); });
    std::thread b([&] { decode_pass(session->decoder(), second, true, unused[1]); });
    a.join();
    b.join();
    for (std::size_t i = 0; i < want.size(); ++i) {
      CAPTURE(round, i);
      CHECK(first[i].raw_luma == want[i].raw_luma);
      CHECK(second[i].raw_luma == want[i].raw_luma);
    }
  }
  std::shared_ptr<PictureFrame> picture;
  QString error;
  session->decoder()->shut();
  CHECK(session->decoder()->decode(0, picture, error) == OVT_E_CANCELLED);
  CHECK(picture == nullptr);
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

// E1 (WI-2.486d, hidden; run by hand on the Mac Mini, docs/acceptance/wi/WI-2.486.md): A plays at the native rate on
// the real clock and the real decoders (hardware first) while B follows, with and without B; the counts are printed.
//   OVT_COMPARE_A=<file> OVT_COMPARE_B=<file>|self ovt_tests_app_models "[.compare-playback-record]"
// OVT_COMPARE_MODE (default 1, Side by side; 5 is Difference). OVT_COMPARE_SECONDS (default 10) bounds the run; A must
// be at least that long, else it plays to its end.
TEST_CASE("Compare B feed: record presented and dropped frames of A with and without B", "[.compare-playback-record]") {
  const QString a_path = qEnvironmentVariable("OVT_COMPARE_A");
  const QString b_path = qEnvironmentVariable("OVT_COMPARE_B");
  const double seconds = qEnvironmentVariable("OVT_COMPARE_SECONDS", QStringLiteral("10")).toDouble();
  const int mode =
      qEnvironmentVariable("OVT_COMPARE_MODE", QStringLiteral("1")).toInt();  // 1 Side by side, 5 Difference
  if (a_path.isEmpty() || b_path.isEmpty()) {
    SKIP("set OVT_COMPARE_A and OVT_COMPARE_B (a file, or \"self\" for A's own file)");
  }
  for (const bool with_b : {false, true}) {
    CAPTURE(with_b);
    const bool self = b_path == QStringLiteral("self");
    TwoFiles f(coreStreamApi(), !self, a_path, self ? QString() : b_path, true);
    if (!with_b) {
      f.compare.clearB();
    }
    PictureDecodeFeed a_feed;
    a_feed.set_jobs(&f.jobs);
    a_feed.setSink([](const std::shared_ptr<const PictureFrame>&) {});
    StreamSession* session = f.sessions->session(f.a);
    a_feed.setSource(session->decoder(), session->owner(), session->index());
    QObject::connect(&f.selection, &SelectionModel::changed, &a_feed,
                     [&](int) { a_feed.request(f.selection.frame_decode_index(), f.selection.frame_display_index()); });
    QObject::connect(&a_feed, &PictureDecodeFeed::shown, &f.playback,
                     [&](int display) { f.playback.framePresented(display); });
    f.select(0);
    REQUIRE(spin_until([&] { return !a_feed.loading(); }, 20s));
    f.compare.set_mode(mode);
    f.playback.play();
    const auto start = std::chrono::steady_clock::now();
    int max_lag = 0;
    int lag_samples = 0;
    long long lag_sum = 0;
    spin_until(
        [&] {
          if (with_b && f.feed.lagging()) {
            const int lag = f.compare.b_frame_index() - f.feed.held_frame();
            max_lag = std::max(max_lag, lag);
            lag_sum += lag;
            ++lag_samples;
          }
          return !f.playback.playing() ||
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds;
        },
        std::chrono::seconds(static_cast<int>(seconds) + 30));
    const bool ended_by_clock = f.playback.playing();
    f.playback.pause();
    const int a_at_stop = f.selection.frame_display_index();
    const int b_at_stop = f.feed.held_frame();
    const bool exact = spin_until([&] { return !with_b || f.compare.b_pair_exact(); }, 20s);
    std::printf(
        "compare-playback: A=%s B=%s %s: presented %d, dropped %d, A at frame %d (%s), B held %d, max lag %d frames, "
        "mean lag %.1f frames, exact pair after the stop: %s\n",
        qPrintable(a_path), qPrintable(b_path), with_b ? "with B" : "without B", f.playback.presented_frames(),
        f.playback.dropped_frames(), a_at_stop, ended_by_clock ? "stopped at the time limit" : "played to the end",
        b_at_stop, max_lag, lag_samples > 0 ? static_cast<double>(lag_sum) / lag_samples : 0.0, exact ? "yes" : "no");
  }
}

// `runs` rounds of two fresh decoders of one stream on two threads (one forwards, one backwards), every frame compared
// with a software decode over visible pixels. Prints every difference and, per run, how many pictures really came from
// hardware; returns the number of differing frames. The file is opened in a TwoFiles fixture.
int concurrent_decoders(const QString& path, int max_frames, int runs, int hw) {
  auto core = std::make_shared<FlakyCore>(-1);
  TwoFiles f(core, false, path);
  StreamSession* session = f.sessions->session(f.a);
  const int frames = std::min(session->indexModel()->frame_count(), max_frames);
  CoreFrameDecoder software(core->stream(), core->lock(), 0);
  std::vector<Visible> want(static_cast<std::size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    QString error;
    want[static_cast<std::size_t>(i)] = decode_visible(software, i, &error);
    REQUIRE_FALSE(want[static_cast<std::size_t>(i)].planes[0].isEmpty());
  }
  int differing = 0;
  std::mutex out_lock;
  for (int run = 0; run < runs; ++run) {
    // Fresh decoders each run: the start-up path is what is under test as much as the steady state.
    CoreFrameDecoder one(core->stream(), core->lock(), hw);
    CoreFrameDecoder two(core->stream(), core->lock(), hw);
    std::array<int, 2> hw_count{};  // pictures that really came from hardware, per decoder
    const auto work = [&](CoreFrameDecoder& decoder, bool backwards, const char* name, int& hw_pictures) {
      for (int i = 0; i < frames; ++i) {
        const int display = backwards ? frames - 1 - i : i;
        QString error;
        const Visible got = decode_visible(decoder, display, &error);
        hw_pictures += decoder.last_hw_decoded() == 1 ? 1 : 0;
        const std::string d = got.planes[0].isEmpty() ? "no picture: " + error.toStdString()
                                                      : diff(got, want[static_cast<std::size_t>(display)]);
        if (!d.empty()) {
          const std::scoped_lock lock(out_lock);
          ++differing;
          std::printf("decoder-concurrent: run %d %s (%s, picture hw_decoded=%d) frame %d: %s\n", run, name,
                      qPrintable(decoder.decoder_id()), decoder.last_hw_decoded(), display, d.c_str());
        }
      }
    };
    std::thread a([&] { work(one, false, "forwards", hw_count[0]); });
    std::thread b([&] { work(two, true, "backwards", hw_count[1]); });
    a.join();
    b.join();
    std::printf(
        "decoder-concurrent: run %d: %d of %d pictures from hardware on decoder 1 (%s), %d of %d on decoder 2 (%s)\n",
        run, hw_count[0], frames, qPrintable(one.decoder_id()), hw_count[1], frames, qPrintable(two.decoder_id()));
  }
  std::printf("decoder-concurrent: %s: %d runs x 2 decoders x %d frames, %d differing frames (hw=%d)\n",
              qPrintable(path), runs, frames, differing, hw);
  return differing;
}

// Always runs and always prints (the macOS CI job's JUnit keeps the output of passing tests): the record of what the
// two decoders do on that machine, with the real hardware path per picture. A difference fails it.
TEST_CASE("Decoder concurrency: two decoders on two threads match a software decode", "[fast][gui][compare][open]") {
  CHECK(concurrent_decoders(clip("h264.mp4"), 12, 5, 1) == 0);
}

// By hand: OVT_DECODER_FILE=<file> OVT_DECODER_FRAMES=<n> OVT_DECODER_RUNS=<n, default 20> [OVT_DECODER_HW=0 for
// software]  ovt_tests_app_models "[.decoder-concurrent]"
TEST_CASE("Decoder concurrency: by hand", "[.decoder-concurrent]") {
  CHECK(concurrent_decoders(qEnvironmentVariable("OVT_DECODER_FILE", clip("h264.mp4")),
                            qEnvironmentVariable("OVT_DECODER_FRAMES", "30").toInt(),
                            qEnvironmentVariable("OVT_DECODER_RUNS", "20").toInt(),
                            qEnvironmentVariable("OVT_DECODER_HW", "1").toInt()) == 0);
}
