// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the app file-open chain (WI-2.490, chapter 11): Project::fileOpened -> container -> track choice -> index
// job -> models -> analysis session -> AnalysisHost, and the teardown on close. Most cases run the chain over a stub
// of the ovt_* calls (FakeCore) that records the order of cancel, finished, detach and the close calls and counts the
// open handles; the [needs-corpus] cases run it over the library and the fast corpus.
//
// Acceptance test 1: "AT1 ..." (stub and corpus). Acceptance test 2: "AT2 ...". Acceptance test 3: "AT3 ...".

#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QFile>
#include <QObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "compare_controller.h"
#include "dual_view_controller.h"
#include "flatbuffers/flatbuffers.h"
#include "models/analysis_host.h"
#include "models/diagnostics_model.h"
#include "models/file_diagnostics.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_model.h"
#include "overlay_modes.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "picture_decode_feed.h"
#include "picture_frame.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "synthetic_index.h"
#include "test_support/corpus.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::AnalysisHost;
using ovt::app::FrameId;
using ovt::app::JobsModel;
using ovt::app::Project;
using ovt::app::SelectionModel;
using ovt::app::StreamSession;
using ovt::app::StreamSessions;
using ovt::app::TrackEntry;
using ovt::app::testing::spin_until;
using Events = std::vector<std::string>;

std::vector<std::uint8_t> track_info(ovt::fb::HandlerType handler, ovt::fb::Codec codec, const char* fourcc,
                                     std::uint32_t width = 0, std::uint32_t height = 0) {
  ovt::fb::TrackInfoT info;
  info.handler = handler;
  info.codec = codec;
  info.sample_entry_fourcc = fourcc;
  info.coded_width = width;
  info.coded_height = height;
  info.timescale = 90000;  // a container track has a clock; timescale 0 is the elementary record (#1554)
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::TrackInfo::Pack(fbb, &info));
  const auto bytes = fbb.GetBufferSpan();
  return {bytes.begin(), bytes.end()};
}

std::vector<std::uint8_t> frame_analysis(int decode_index) {
  flatbuffers::FlatBufferBuilder builder;
  const auto version = builder.CreateString(std::to_string(decode_index));
  ovt::fb::FrameAnalysisBuilder analysis(builder);
  analysis.add_schema_version(1);
  analysis.add_plugin_version(version);
  builder.Finish(analysis.Finish());
  const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
  return {bytes.begin(), bytes.end()};
}

// The ovt_* calls of the chain, recorded. Handles are distinct addresses inside the stub, never dereferenced.
class FakeCore final : public ovt::app::StreamCoreApi {
 public:
  enum class Mode : std::uint8_t { Ok, HoldUntilCancelled, IgnoreCancelUntilReleased };

  std::atomic<Mode> index_mode{Mode::Ok};
  std::atomic<bool> analysis_hold{false};
  std::atomic<bool> release{false};
  std::atomic<bool> index_started{false};
  std::atomic<int> index_calls{0};
  std::atomic<bool> analysis_started{false};
  std::vector<std::vector<std::uint8_t>> tracks;           // TrackInfo per track; empty = an elementary stream
  std::vector<ovt::app::DiagnosticEntry> container_diags;  // what the container tree reports (WI-1.453b)
  ovt_status stream_open_status = OVT_OK;
  QString stream_open_error = QStringLiteral("CNT-0003: no unit map");  // the core's last error when it fails
  bool analysis_available = true;
  ovt_status analysis_open_failure = OVT_E_UNSUPPORTED;  // what analysis_open returns when unavailable
  std::atomic<ovt_status> analysis_failure{OVT_OK};      // what every frame analysis returns (#1876)
  ovt::app::FrameAnalyzer::Error analysis_error;         // its last error, or empty
  int frames = 120;

  void record(std::string event) {
    const std::scoped_lock lock(mutex_);
    events_.push_back(std::move(event));
  }
  [[nodiscard]] Events events() const {
    const std::scoped_lock lock(mutex_);
    return events_;
  }
  [[nodiscard]] int live() const { return live_.load(); }
  [[nodiscard]] int opened() const { return opened_.load(); }

  ovt_status file_open(const QString& /*path*/, ovt_File** out) override {
    *out = handle<ovt_File>(0);
    return opened_one();
  }
  ovt_status container_open(ovt_File* /*file*/, ovt_Container** out) override {
    *out = handle<ovt_Container>(1);
    return opened_one();
  }
  int track_count(ovt_Container* /*container*/) override { return static_cast<int>(tracks.size()); }
  std::vector<ovt::app::DiagnosticEntry> container_diagnostics(ovt_Container* /*container*/) override {
    return container_diags;
  }
  ovt_status track_info(ovt_Container* /*container*/, int track_index, std::vector<std::uint8_t>& out) override {
    out = tracks.at(static_cast<std::size_t>(track_index));
    return OVT_OK;
  }
  ovt_status stream_open(ovt_Container* /*container*/, int track_index, ovt_Stream** out) override {
    record("stream_open " + std::to_string(track_index));
    if (stream_open_status != OVT_OK) {
      return stream_open_status;
    }
    *out = handle<ovt_Stream>(2);
    return opened_one();
  }
  std::uint8_t stream_codec(ovt_Stream* /*stream*/) override { return 2; }  // H.265
  ovt_status build_index(ovt_Stream* /*stream*/, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    index_started = true;
    ++index_calls;
    const ovt_status held = hold(job, index_mode.load());
    if (held != OVT_OK) {
      return held;
    }
    out = ovt::app::testing::build_index(ovt::app::testing::gop60(static_cast<std::size_t>(frames), 1), 1, 25);
    return OVT_OK;
  }
  ovt_status analysis_open(ovt_Stream* /*stream*/, ovt_Analysis** out) override {
    if (!analysis_available) {
      return analysis_open_failure;
    }
    *out = handle<ovt_Analysis>(3);
    return opened_one();
  }
  std::unique_ptr<ovt::app::FrameAnalyzer> make_analyzer(ovt_Analysis* /*analysis*/) override {
    return std::make_unique<Analyzer>(*this);
  }
  void analysis_close(ovt_Analysis* /*analysis*/) override { closed_one("close analysis"); }
  void stream_close(ovt_Stream* /*stream*/) override { closed_one("close stream"); }
  void container_close(ovt_Container* /*container*/) override { closed_one("close container"); }
  void file_close(ovt_File* /*file*/) override { closed_one("close file"); }
  QString last_error() override { return stream_open_status != OVT_OK ? stream_open_error : QString(); }

 private:
  class Analyzer final : public ovt::app::FrameAnalyzer {
   public:
    explicit Analyzer(FakeCore& core) : core_(core) {}
    ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) override {
      core_.analysis_started = true;
      if (core_.analysis_hold.load()) {
        return core_.hold(job, Mode::HoldUntilCancelled);
      }
      if (const ovt_status failure = core_.analysis_failure.load(); failure != OVT_OK) {
        return failure;
      }
      out = frame_analysis(decode_index);
      return OVT_OK;
    }
    Error last_error() override { return core_.analysis_error; }

   private:
    FakeCore& core_;
  };

  // Holds a call back as the mode says; records "cancel" when it sees the cancellation and "finished" when it
  // returns from a held call.
  ovt_status hold(ovt_Job* job, Mode mode) {
    if (mode == Mode::Ok) {
      return OVT_OK;
    }
    bool seen = false;
    while (mode == Mode::HoldUntilCancelled ? !seen : !release.load()) {
      if (!seen && ovt_job_is_cancelled(job) != 0) {
        seen = true;
        record("cancel");
      }
      std::this_thread::sleep_for(1ms);
    }
    record("finished");
    return OVT_E_CANCELLED;
  }
  template <typename Handle>
  Handle* handle(std::size_t slot) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): opaque handles of the stub, never dereferenced
    return reinterpret_cast<Handle*>(&tokens_.at(slot));
  }
  ovt_status opened_one() {
    ++live_;
    ++opened_;
    return OVT_OK;
  }
  void closed_one(const char* event) {
    --live_;
    record(event);
  }

  mutable std::mutex mutex_;
  Events events_;
  std::array<int, 4> tokens_{};
  std::atomic<int> live_{0};
  std::atomic<int> opened_{0};
};

// A project, the jobs, the host and the selection, bound as Main.qml binds them.
struct Fixture {
  QTemporaryDir dir;
  std::shared_ptr<FakeCore> core = std::make_shared<FakeCore>();
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  std::unique_ptr<StreamSessions> sessions;

  explicit Fixture(std::shared_ptr<ovt::app::StreamCoreApi> api = {}) {
    sessions = std::make_unique<StreamSessions>(api ? std::move(api) : core);
    sessions->setCancelWait(2s);
    sessions->bind(&project, &jobs, &host, &selection);
    QObject::connect(&host, &AnalysisHost::storeChanged, &host, [this] {
      if (host.store() == nullptr) {
        core->record("detach");
      }
    });
  }

  [[nodiscard]] QString file(const char* name) const {
    const QString path = dir.filePath(QString::fromLatin1(name));
    QFile out(path);
    REQUIRE(out.open(QIODevice::WriteOnly));
    out.write("x");
    return path;
  }

  // Opens `path` and waits for the index; the session, or nullptr when it failed or timed out.
  StreamSession* open_ready(const QString& path, std::chrono::milliseconds limit = 5s) {
    project.openFile(path);
    StreamSession* session = sessions->session(project.activeFile());
    REQUIRE(session != nullptr);
    const bool settled = spin_until([&] { return session->state() != StreamSession::State::Indexing; }, limit);
    return settled && session->state() == StreamSession::State::Ready ? session : nullptr;
  }
};

TEST_CASE("StreamSession: FR-GEN-005 track choice", "[fast][gui][open]") {
  std::vector<TrackEntry> tracks(3);
  tracks[0] = {0, false, false, 0, QStringLiteral("mp4a")};
  tracks[1] = {1, true, false, 2, QStringLiteral("hvc1"), 1920, 1080};
  tracks[2] = {2, true, false, 1, QStringLiteral("avc1"), 1280, 720};
  CHECK(ovt::app::chooseTrack(tracks, 0) == 1);  // stored track is audio: first H.264/H.265/AV1 video track
  CHECK(ovt::app::chooseTrack(tracks, 2) == 2);  // the stored track when it is valid
  CHECK(ovt::app::chooseTrack(tracks, 7) == 1);  // out of range
  tracks[1].codec = 4;                           // VP9 is not an analysis codec
  CHECK(ovt::app::chooseTrack(tracks, 0) == 2);
  CHECK(ovt::app::chooseTrack({tracks[0]}, 0) == -1);
  CHECK(tracks[2].label() == QStringLiteral("Track 2 · H.264 (avc1) · 1280×720"));
}

TEST_CASE("StreamSession: AT1 the index reaches the Timeline model and the status bar names the track",
          "[fast][gui][open]") {
  Fixture fx;
  QElapsedTimer clock;
  clock.start();
  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  CHECK(clock.elapsed() < 2000);
  REQUIRE(fx.sessions->activeIndex() != nullptr);
  CHECK(fx.sessions->activeIndex()->frame_count() == 120);
  CHECK(fx.sessions->activeIndex()->frame_count() == static_cast<int>(session->index()->index().frames()->size()));
  CHECK(fx.sessions->trackText() == QStringLiteral("Track 0 · H.265"));  // an elementary stream: its codec only
  CHECK(fx.host.store() != nullptr);                                     // step 4: the analysis session is attached
  CHECK(fx.project.files().constFirst().source_hash.isEmpty());          // the synthetic index has no source hash
  CHECK(fx.core->live() == 4);
  fx.project.closeAll();
  CHECK(fx.core->live() == 0);
  CHECK(fx.sessions->activeIndex() == nullptr);
  CHECK(fx.host.store() == nullptr);
}

// In-tree container fixtures of WI-1.131 (64x48 testsrc2 clips; core/tests/data/container_stream).
QString container_fixture(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// AT1 over the library: `ovt-studio <clip>` opens the clip, the Timeline model has the index's frames within 2 s and
// the status bar names the track.
void open_library_clip(const QString& path, const QString& track_text) {
  Fixture fx(ovt::app::coreStreamApi());
  QElapsedTimer clock;
  clock.start();
  StreamSession* session = fx.open_ready(path, 10s);
  REQUIRE(session != nullptr);
  CHECK(clock.elapsed() < 2000);
  const auto* frames = session->index()->index().frames();
  REQUIRE(frames != nullptr);
  CHECK_FALSE(frames->empty());
  CHECK(fx.sessions->activeIndex()->frame_count() == static_cast<int>(frames->size()));
  CHECK(fx.sessions->trackText() == track_text);
  CHECK((fx.host.store() != nullptr) == session->hasAnalysis());
  const QString hash = fx.project.files().constFirst().source_hash;
  CHECK((hash.isEmpty() || hash.size() == 64));  // StreamIndex.source_hash as hex, when the core fills it
  fx.project.closeAll();
  CHECK(fx.sessions->activeIndex() == nullptr);
}

void open_corpus_clip(const char* corpus_id, const QString& track_text) {
  const std::filesystem::path clip = ovt::test::corpus_or_skip(corpus_id);
  open_library_clip(QString::fromStdString(clip.string()), track_text);
}

TEST_CASE("StreamSession: AT1 over the library on an .mp4", "[fast][gui][open]") {
  open_library_clip(container_fixture("hevc.mp4"), QStringLiteral("Track 0 · H.265 (hvc1) · 64×48"));
}

TEST_CASE("StreamSession: AT1 over the library on an H.265 Annex B clip", "[gui][open][needs-corpus]") {
  open_corpus_clip("jctvc_POC_A_Bossen_3", QStringLiteral("Track 0 · H.265"));
}

TEST_CASE("StreamSession: AT1 over the library on an AV1 IVF clip", "[gui][open][needs-corpus]") {
  open_corpus_clip("aom_av1_1_b8_01_size_66x66", QStringLiteral("Track 0 · AV1 (AV01) · 66×66"));
}

TEST_CASE("StreamSession: AT2 the first H264/H265/AV1 track is chosen and the track list shows both",
          "[fast][gui][open]") {
  Fixture fx;
  fx.core->tracks = {track_info(ovt::fb::HandlerType::Audio, ovt::fb::Codec::Unknown, "mp4a"),
                     track_info(ovt::fb::HandlerType::Video, ovt::fb::Codec::H265, "hvc1", 1920, 1080),
                     track_info(ovt::fb::HandlerType::Video, ovt::fb::Codec::H264, "avc1", 1280, 720)};
  StreamSession* session = fx.open_ready(fx.file("two_video.mp4"));
  REQUIRE(session != nullptr);
  CHECK(session->trackIndex() == 1);
  CHECK(fx.core->events().front() == "stream_open 1");
  const QVariantList list = fx.sessions->tracks();
  REQUIRE(list.size() == 3);
  CHECK(list[1].toMap().value(QStringLiteral("chosen")).toBool());
  CHECK(list[1].toMap().value(QStringLiteral("label")).toString() ==
        QStringLiteral("Track 1 · H.265 (hvc1) · 1920×1080"));
  CHECK(list[2].toMap().value(QStringLiteral("eligible")).toBool());
  CHECK_FALSE(list[0].toMap().value(QStringLiteral("eligible")).toBool());
  CHECK(fx.sessions->trackText() == QStringLiteral("Track 1 · H.265 (hvc1) · 1920×1080"));
  CHECK(fx.project.files().constFirst().track_index == 1);  // the choice is stored in the project

  // A project that stored the second video track opens it.
  CHECK(fx.project.setTrackIndex(fx.project.activeFile(), 2));
  const QString saved = fx.dir.filePath(QStringLiteral("two.ovtproj"));
  REQUIRE(fx.project.saveAs(saved));
  REQUIRE(fx.project.load(saved));
  StreamSession* reloaded = fx.sessions->session(fx.project.activeFile());
  REQUIRE(reloaded != nullptr);
  REQUIRE(spin_until([&] { return reloaded->state() == StreamSession::State::Ready; }, 5s));
  CHECK(reloaded->trackIndex() == 2);
  fx.project.closeAll();
  CHECK(fx.core->live() == 0);
}

TEST_CASE("StreamSession: AT2 over the library on a two-video-track .mp4", "[fast][gui][open]") {
  Fixture fx(ovt::app::coreStreamApi());
  // three_tracks.mp4: track 0 AAC, track 1 H.264, track 2 H.265.
  StreamSession* session = fx.open_ready(container_fixture("three_tracks.mp4"), 10s);
  REQUIRE(session != nullptr);
  CHECK(session->trackIndex() == 1);
  const QVariantList list = fx.sessions->tracks();
  REQUIRE(list.size() == 3);
  CHECK_FALSE(list[0].toMap().value(QStringLiteral("eligible")).toBool());
  CHECK(list[1].toMap().value(QStringLiteral("chosen")).toBool());
  CHECK(list[2].toMap().value(QStringLiteral("eligible")).toBool());
  CHECK(list[2].toMap().value(QStringLiteral("label")).toString() == QStringLiteral("Track 2 · H.265 (hvc1) · 64×48"));
  CHECK(fx.sessions->trackText() == QStringLiteral("Track 1 · H.264 (avc1) · 64×48"));
  CHECK(fx.sessions->activeIndex()->frame_count() == 12);
  fx.project.closeAll();
}

TEST_CASE("StreamSession: AT3 closing during the index job cancels and waits before any handle closes",
          "[fast][gui][open]") {
  Fixture fx;
  fx.core->index_mode = FakeCore::Mode::HoldUntilCancelled;
  fx.project.openFile(fx.file("clip.265"));
  StreamSession* session = fx.sessions->session(fx.project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(spin_until([&] { return fx.core->index_started.load(); }, 5s));
  QStringList closed;
  QObject::connect(session, &StreamSession::closed, session, [&closed](const QString& id) { closed << id; });
  fx.project.closeAll();  // fileClosing -> StreamSession::close
  CHECK(fx.core->events() ==
        Events{"stream_open 0", "cancel", "finished", "close stream", "close container", "close file"});
  CHECK(closed.size() == 1);
  CHECK(fx.core->live() == 0);
  CHECK(fx.core->opened() == 3);
  CHECK_FALSE(fx.jobs.ownerBusy(session->owner()));
}

TEST_CASE("StreamSession: AT3 closing during an analysis job detaches AnalysisHost before the session closes",
          "[fast][gui][open]") {
  Fixture fx;
  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  REQUIRE(fx.host.store() != nullptr);
  fx.core->analysis_hold = true;
  fx.host.analyseFrame(0);  // `A`: a job on the session's analysis handle
  REQUIRE(spin_until([&] { return fx.core->analysis_started.load(); }, 5s));
  fx.project.removeFile(fx.project.activeFile());
  CHECK(fx.core->events() == Events{"stream_open 0", "cancel", "finished", "detach", "close analysis", "close stream",
                                    "close container", "close file"});
  CHECK(fx.host.store() == nullptr);
  CHECK(fx.core->live() == 0);
}

TEST_CASE("StreamSession: a job that outlives the close wait keeps the handles open until it returns",
          "[fast][gui][open]") {
  Fixture fx;
  fx.sessions->setCancelWait(30ms);
  fx.core->index_mode = FakeCore::Mode::IgnoreCancelUntilReleased;
  fx.project.openFile(fx.file("clip.265"));
  StreamSession* session = fx.sessions->session(fx.project.activeFile());
  REQUIRE(session != nullptr);
  const QString owner = session->owner();
  REQUIRE(spin_until([&] { return fx.core->index_started.load(); }, 5s));
  fx.project.closeAll();  // detached after 30 ms (GUI-JOB-0001)
  CHECK(fx.core->live() == 3);
  CHECK(fx.jobs.ownerBusy(owner));
  fx.core->release = true;
  REQUIRE(spin_until([&] { return fx.core->live() == 0; }, 5s));
  CHECK(fx.core->events() ==
        Events{"stream_open 0", "cancel", "finished", "close stream", "close container", "close file"});
  CHECK_FALSE(fx.jobs.ownerBusy(owner));
}

TEST_CASE("StreamSession: an index failure puts the file in the GUI-PROJ-0003 error state with the core diagnostic",
          "[fast][gui][open]") {
  Fixture fx;
  fx.core->stream_open_status = OVT_E_UNSUPPORTED;
  QStringList failed;
  QObject::connect(fx.sessions.get(), &StreamSessions::failed, fx.sessions.get(),
                   [&failed](const QString& id, int /*code*/) { failed << id; });
  CHECK(fx.open_ready(fx.file("clip.mkv")) == nullptr);
  REQUIRE(failed.size() == 1);
  const ovt::app::ProjectFile& file = fx.project.files().constFirst();
  CHECK(file.error_code == QStringLiteral("GUI-PROJ-0003"));
  CHECK(file.error_message.contains(QStringLiteral("CNT-0003: no unit map")));
  CHECK(fx.project.fileCount() == 1);  // the project stays open
  CHECK(fx.core->live() == 0);         // nothing stays open for a failed file
  CHECK(fx.sessions->activeIndex() == nullptr);
  CHECK(fx.host.store() == nullptr);
}

TEST_CASE("StreamSession: WI-1.224f AT3 an encrypted track's refusal is shown as the CNT-0040 notice",
          "[fast][gui][open]") {
  Fixture fx;
  fx.core->stream_open_status = OVT_E_UNSUPPORTED;
  fx.core->stream_open_error = QStringLiteral("CNT-0040: track 1 is encrypted; the stream is not decodable");
  CHECK(fx.open_ready(fx.file("enc.mp4")) == nullptr);
  const ovt::app::ProjectFile& file = fx.project.files().constFirst();
  CHECK(file.error_code == QStringLiteral("GUI-PROJ-0003"));
  CHECK(file.error_message.contains(QStringLiteral("CNT-0040")));
  CHECK(fx.core->live() == 0);  // no crash, no hang, nothing left open
}

// #1771: a file that can give no picture (its session failed, it is missing, it is raw YUV) left the Picture panel
// on "Decoding first frame…" for good, because without a decoder the feed asks nothing and nothing fails. The feed's
// `unavailable` now says why; it stays empty while the session opens and once it is ready.
TEST_CASE("PictureDecodeFeed #1771: a file that can give no picture says why instead of loading for good",
          "[fast][gui][open][picture]") {
  Fixture fx;
  ovt::app::PictureDecodeFeed feed;
  feed.setSink([](const std::shared_ptr<const ovt::app::PictureFrame>& /*frame*/) {});
  feed.set_jobs(&fx.jobs);
  feed.set_sessions(fx.sessions.get());
  CHECK(feed.unavailable().isEmpty());  // no file

  fx.core->index_mode = FakeCore::Mode::HoldUntilCancelled;
  fx.project.openFile(fx.file("slow.265"));
  REQUIRE(spin_until([&] { return fx.core->index_started.load(); }, 5s));
  CHECK(feed.unavailable().isEmpty());  // still indexing: the loading text is right
  fx.project.closeAll();
  fx.core->index_mode = FakeCore::Mode::Ok;
  fx.core->index_started = false;

  fx.core->stream_open_status = OVT_E_UNSUPPORTED;
  const QSignalSpy changed(&feed, &ovt::app::PictureDecodeFeed::unavailableChanged);
  CHECK(fx.open_ready(fx.file("clip.mkv")) == nullptr);
  CHECK(feed.unavailable().startsWith(QStringLiteral("No picture: ")));
  CHECK(feed.unavailable().contains(QStringLiteral("CNT-0003: no unit map")));
  CHECK(changed.count() == 1);
  CHECK(feed.error().isEmpty());
  CHECK(feed.jobsStarted() == 0);
  fx.project.closeAll();
  CHECK(feed.unavailable().isEmpty());  // the file went
  fx.core->stream_open_status = OVT_OK;

  fx.project.openFile(fx.dir.filePath(QStringLiteral("missing.mp4")));
  const QString missing = fx.project.files().constFirst().error_message;
  REQUIRE_FALSE(missing.isEmpty());
  CHECK(feed.unavailable() == QStringLiteral("No picture: ") + missing);
  fx.project.closeAll();

  REQUIRE(fx.open_ready(fx.file("clip.265")) != nullptr);
  CHECK(feed.unavailable().isEmpty());  // ready: the decode jobs report their own errors
  fx.project.closeAll();
}

// WI-1.132b over the library: Y4M and headerless raw YUV files get a stream session without a StreamIndex, and the
// Picture feed's first picture is frame 0 read through the decoder id "raw" (§7.6.3 step 0).
std::vector<std::uint8_t> raw_frame_bytes(int frame, int width, int height) {
  const std::size_t luma = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  std::vector<std::uint8_t> bytes(luma + (2 * (luma / 4)));
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::uint8_t>((i * 7U) + (static_cast<std::size_t>(frame) * 31U));
  }
  return bytes;
}

QString write_raw_file(const QTemporaryDir& dir, const char* name, bool y4m, int frames) {
  const QString path = dir.filePath(QString::fromLatin1(name));
  QFile out(path);
  REQUIRE(out.open(QIODevice::WriteOnly));
  if (y4m) {
    out.write("YUV4MPEG2 W16 H16 F25:1 Ip A1:1 C420jpeg\n");
  }
  for (int f = 0; f < frames; ++f) {
    if (y4m) {
      out.write("FRAME\n");
    }
    const auto bytes = raw_frame_bytes(f, 16, 16);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* chars = reinterpret_cast<const char*>(bytes.data());
    out.write(chars, static_cast<qint64>(bytes.size()));
  }
  return path;
}

TEST_CASE("StreamSession WI-1.132b AT1: a Y4M file opens a session without an index and shows frame 0",
          "[fast][gui][open][picture]") {
  Fixture fx(ovt::app::coreStreamApi());
  ovt::app::PictureDecodeFeed feed;
  std::shared_ptr<const ovt::app::PictureFrame> shown;
  feed.setSink([&shown](const std::shared_ptr<const ovt::app::PictureFrame>& frame) {
    if (frame != nullptr) {
      shown = frame;
    }
  });
  feed.set_jobs(&fx.jobs);
  feed.set_sessions(fx.sessions.get());
  const QString y4m = write_raw_file(fx.dir, "clip.y4m", true, 3);
  QElapsedTimer open_clock;
  open_clock.start();
  StreamSession* session = fx.open_ready(y4m, 10s);
  REQUIRE(session != nullptr);
  CHECK(session->isRawVideo());
  CHECK(session->index() == nullptr);  // ovt_stream_build_index stays OVT_E_UNSUPPORTED: it is never called
  CHECK(session->indexModel() == nullptr);
  CHECK(session->trackIndex() == 0);
  REQUIRE(spin_until([&] { return shown != nullptr; }, 10s));
  // Only the 2 s sanity bound the sibling AT1 cases use (loaded runners): the 500 ms NFR-002 budget is enforced by
  // bench_gui_open_first_frame on the perf machine (tests/perf/budgets.json), not by this host test.
  CHECK(open_clock.elapsed() < 2000);
  CHECK(feed.unavailable().isEmpty());
  CHECK(feed.error().isEmpty());
  REQUIRE(shown->picture.num_planes == 3);
  CHECK(shown->picture.planes[0].width == 16);
  CHECK(shown->picture.planes[0].height == 16);
  const auto expected = raw_frame_bytes(0, 16, 16);
  REQUIRE(shown->planes[0].size() == 256);
  CHECK(std::equal(shown->planes[0].begin(), shown->planes[0].end(), expected.begin()));
  CHECK(fx.project.files().constFirst().error_code.isEmpty());  // the status bar reports no error
  fx.project.closeAll();
}

TEST_CASE("StreamSession WI-1.132b AT2: a headerless raw file has no session until the format is confirmed",
          "[fast][gui][open][picture]") {
  Fixture fx(ovt::app::coreStreamApi());
  ovt::app::PictureDecodeFeed feed;
  std::shared_ptr<const ovt::app::PictureFrame> shown;
  feed.setSink([&shown](const std::shared_ptr<const ovt::app::PictureFrame>& frame) {
    if (frame != nullptr) {
      shown = frame;
    }
  });
  feed.set_jobs(&fx.jobs);
  feed.set_sessions(fx.sessions.get());
  const QString path = write_raw_file(fx.dir, "frames_16x16.yuv", false, 2);
  CHECK(fx.project.fileCount() == 0);  // the dialog is open: nothing is in the project, so no session exists
  CHECK(fx.sessions->session(fx.project.activeFile()) == nullptr);

  fx.project.addRaw(path, 16, 16, QStringLiteral("420"), 8, 25.0);  // the dialog's OK
  StreamSession* session = fx.sessions->session(fx.project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 10s));
  REQUIRE(session->state() == StreamSession::State::Ready);
  CHECK(session->isRawVideo());
  REQUIRE(spin_until([&] { return shown != nullptr; }, 10s));
  CHECK(shown->picture.planes[0].width == 16);  // frame 0 at the chosen parameters
  const auto expected = raw_frame_bytes(0, 16, 16);
  CHECK(std::equal(shown->planes[0].begin(), shown->planes[0].end(), expected.begin()));
  CHECK(feed.unavailable().isEmpty());
  fx.project.closeAll();

  // A format that does not fit the file is the dialog's GUI-RAW-0001; a session still opens only for what core accepts.
  fx.project.addRaw(path, 0, 16, QStringLiteral("420"), 8, 25.0);
  CHECK(fx.sessions->session(fx.project.activeFile()) == nullptr);
  fx.project.closeAll();
}

ovt::app::DiagnosticEntry container_entry(const char* code, const char* path) {
  ovt::app::DiagnosticEntry entry;
  entry.severity = ovt::app::DiagSeverity::Warning;
  entry.code = QString::fromLatin1(code);
  entry.message = QStringLiteral("finding");
  entry.location.kind = ovt::app::DiagnosticLocation::Kind::Box;
  entry.location.box_path = QString::fromLatin1(path);
  return entry;
}

TEST_CASE("StreamSession: WI-1.453b AT2 the container's diagnostics reach the panel and leave with their file",
          "[fast][gui][open][diagnostics]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  fx.core->container_diags = {container_entry("CNT-0201", "moov/trak[1]/stsz")};
  REQUIRE(fx.open_ready(fx.file("a.265")) != nullptr);
  REQUIRE(diagnostics.rowCount() == 1);
  CHECK(diagnostics.entry(0).location.text() == QStringLiteral("box moov/trak[1]/stsz"));
  fx.core->container_diags = {container_entry("CNT-0101", "moov")};
  const QString first = fx.project.files().constFirst().id;
  fx.project.openReference(fx.file("b.265"));
  const QString second = fx.project.files().constLast().id;
  StreamSession* other = fx.sessions->session(second);
  REQUIRE(other != nullptr);
  REQUIRE(ovt::app::testing::spin_until([&] { return other->state() == StreamSession::State::Ready; }, 5s));
  CHECK(diagnostics.rowCount() == 2);
  fx.project.removeFile(first);  // AT5: only the closed file's rows leave
  REQUIRE(diagnostics.rowCount() == 1);
  CHECK(diagnostics.entry(0).code == QStringLiteral("CNT-0101"));
  fx.project.closeAll();
  CHECK(diagnostics.rowCount() == 0);
}

// Warnings and errors that name a container or index finding (CNT-*), not the host's own (an absent plugin).
int core_findings(const ovt::app::DiagnosticsModel& model) {
  int count = 0;
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto& entry = model.entry(row);
    count += entry.code.startsWith(QStringLiteral("CNT-")) && entry.severity >= ovt::app::DiagSeverity::Warning ? 1 : 0;
  }
  return count;
}

int rows_with_code(const ovt::app::DiagnosticsModel& model, const QString& code) {
  int count = 0;
  for (int row = 0; row < model.rowCount(); ++row) {
    count += model.entry(row).code == code ? 1 : 0;
  }
  return count;
}

// The in-tree fragmented h264_frag.mp4 cut off in the middle of its last mdat, then a stray 4-byte tail: a file the
// core opens and reports findings about (its moov precedes the cut, so the tracks and samples before it stay readable).
QString broken_mp4(const QTemporaryDir& dir) {
  QFile in(container_fixture("h264_frag.mp4"));
  REQUIRE(in.open(QIODevice::ReadOnly));
  QByteArray bytes = in.readAll();
  qsizetype cut = -1;
  for (qsizetype pos = 0; pos + 8 <= bytes.size();) {
    const auto size = static_cast<qsizetype>(qFromBigEndian<quint32>(bytes.mid(pos, 4).constData()));
    if (bytes.mid(pos + 4, 4) == "mdat") {
      cut = pos + 8 + (size - 8) / 2;
    }
    pos += size;
  }
  REQUIRE(cut > 0);
  bytes.truncate(cut);
  bytes.append(QByteArray(4, '\0'));
  const QString path = dir.filePath(QStringLiteral("broken.mp4"));
  QFile out(path);
  REQUIRE(out.open(QIODevice::WriteOnly));
  out.write(bytes);
  return path;
}

// The codes the core reports for the container of `path`, read as `ovt probe` does: from ovt_container_tree.
std::vector<std::string> core_container_codes(const QString& path) {
  std::vector<std::string> codes;
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  REQUIRE(ovt_file_open(path.toUtf8().constData(), &file) == OVT_OK);
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  const ovt_Buffer tree = ovt_container_tree(container);
  for (const auto& entry : ovt::app::container_diagnostics(tree.data, tree.size)) {
    codes.push_back(entry.code.toStdString());
  }
  ovt_container_close(container);
  ovt_file_close(file);
  std::ranges::sort(codes);
  return codes;
}

TEST_CASE("StreamSession: WI-1.453b AT3 a broken MP4 opened through the app shell shows the core's findings",
          "[fast][gui][open][diagnostics]") {
  Fixture fx(ovt::app::coreStreamApi());
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  // The clean fixture raises no warning or error.
  REQUIRE(fx.open_ready(container_fixture("h264_frag.mp4"), 10s) != nullptr);
  CHECK(core_findings(diagnostics) == 0);
  fx.project.closeAll();
  CHECK(diagnostics.rowCount() == 0);

  const QString broken = broken_mp4(fx.dir);
  const std::vector<std::string> expected = core_container_codes(broken);
  fx.project.openFile(broken);
  StreamSession* session = fx.sessions->session(fx.project.activeFile());
  REQUIRE(session != nullptr);
  REQUIRE(ovt::app::testing::spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 10s));
  CHECK(core_findings(diagnostics) > 0);
  // Every code the core reports for the container is a row (the CLI's codes: ovt_container_tree), whether or not the
  // file went on to open.
  std::vector<std::string> shown;
  for (int row = 0; row < diagnostics.rowCount(); ++row) {
    const QString code = diagnostics.entry(row).code;
    if (code.startsWith(QStringLiteral("CNT-"))) {
      shown.push_back(code.toStdString());
    }
  }
  std::ranges::sort(shown);
  CHECK_FALSE(expected.empty());
  CHECK(std::ranges::includes(shown, expected));  // the index may add its own (CNT-0001, ...)
}

TEST_CASE("StreamSession: WI-1.453b AT4 a file that fails to open shows the core's code and what its container found",
          "[fast][gui][open][diagnostics]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  fx.core->container_diags = {container_entry("CNT-0105", "moov")};
  fx.core->stream_open_status = OVT_E_UNSUPPORTED;
  // Spec rc129 (#1660): one GUI-PROJ-0003 row carries the core's code and message; no second row.
  CHECK(fx.open_ready(fx.file("clip.mkv")) == nullptr);
  CHECK(rows_with_code(diagnostics, QStringLiteral("CNT-0105")) == 1);
  REQUIRE(rows_with_code(diagnostics, QStringLiteral("GUI-PROJ-0003")) == 1);
  CHECK(diagnostics.errorCount() == 1);
  for (int row = 0; row < diagnostics.rowCount(); ++row) {
    if (diagnostics.entry(row).code == QStringLiteral("GUI-PROJ-0003")) {
      CHECK(diagnostics.entry(row).message.contains(QStringLiteral("CNT-0003: no unit map")));
    }
  }
}

TEST_CASE("StreamSession: WI-1.453b a clean reopen clears the old container rows, and a second bind adds none",
          "[fast][gui][open][diagnostics]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  fx.sessions->setDiagnostics(&diagnostics);  // a second call (QML reload, a second shell) connects nothing new
  fx.core->container_diags = {container_entry("CNT-0201", "moov/trak[1]/stsz")};
  const QString path = fx.file("a.265");
  REQUIRE(fx.open_ready(path) != nullptr);
  CHECK(rows_with_code(diagnostics, QStringLiteral("CNT-0201")) == 1);
  fx.project.closeAll();
  fx.core->container_diags.clear();  // the same file, now with a clean container
  REQUIRE(fx.open_ready(path) != nullptr);
  CHECK(diagnostics.rowCount() == 0);
  fx.project.closeAll();
  fx.project.openFile(fx.dir.filePath(QStringLiteral("gone.mp4")));
  CHECK(rows_with_code(diagnostics, QStringLiteral("GUI-PROJ-0003")) == 1);  // one row, not two
}

TEST_CASE("StreamSession: WI-1.453b AT6 a project file that is missing raises GUI-PROJ-0003 in the panel",
          "[fast][gui][open][diagnostics]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  fx.project.openFile(fx.dir.filePath(QStringLiteral("gone.mp4")));
  REQUIRE(diagnostics.rowCount() == 1);
  CHECK(diagnostics.entry(0).code == QStringLiteral("GUI-PROJ-0003"));
  CHECK(diagnostics.entry(0).severity == ovt::app::DiagSeverity::Error);
  CHECK(diagnostics.errorCount() == 1);
}

TEST_CASE("StreamSession: no session for a missing file; the active file feeds the host", "[fast][gui][open]") {
  Fixture fx;
  fx.core->analysis_available = false;
  fx.project.openFile(fx.dir.filePath(QStringLiteral("missing.mp4")));
  CHECK(fx.sessions->session(fx.project.activeFile()) == nullptr);
  fx.project.closeAll();

  StreamSession* session = fx.open_ready(fx.file("clip.265"));  // no analysis plugin for the codec
  REQUIRE(session != nullptr);
  CHECK_FALSE(session->hasAnalysis());
  CHECK(fx.host.store() == nullptr);
  CHECK(fx.sessions->activeIndex() == session->indexModel());
  fx.project.closeAll();
  CHECK(fx.core->live() == 0);
}

// #2105: the selection names the file it belongs to. A switch sets the new file and clears the old one's selection, a
// selection that already names the new file (Android's state restore) is kept, closing the file clears it.
TEST_CASE("StreamSession #2105: the selection follows the active file", "[fast][gui][open]") {
  Fixture fx;
  StreamSession* a = fx.open_ready(fx.file("a.mp4"));
  REQUIRE(a != nullptr);
  CHECK(fx.selection.file_id() == a->fileId());
  fx.selection.setProbe(QPoint(3, 4), QStringLiteral("test"));  // something a file's opening does not select itself
  CHECK(fx.selection.probe() == QPoint(3, 4));

  const QString first = a->fileId();

  // A second file is added next to the first; setActiveFile then switches to it.
  fx.project.openAs(fx.file("b.mp4"), Project::Distorted);
  const QString second = fx.project.files().last().id;
  REQUIRE(second != first);
  StreamSession* b = fx.sessions->session(second);
  REQUIRE(b != nullptr);
  REQUIRE(spin_until([&] { return b->state() != StreamSession::State::Indexing; }, 5s));
  REQUIRE(b->state() == StreamSession::State::Ready);
  fx.project.setActiveFile(first);
  REQUIRE(fx.selection.file_id() == first);
  fx.selection.setProbe(QPoint(3, 4), QStringLiteral("test"));
  CHECK(fx.selection.file_id() == first);  // adding a file does not move the selection

  SECTION("a switch sets the new file and clears the old selection") {
    fx.project.setActiveFile(second);
    CHECK(fx.selection.file_id() == second);
    CHECK(fx.selection.probe() == QPoint(-1, -1));
  }
  SECTION("a selection that already names the new file is kept") {
    // The restore of a saved state puts the selection back before the session is made active.
    ovt::app::SelectionModel::Snapshot saved;
    saved.file_id = second;
    saved.probe = QPoint(5, 6);
    fx.selection.restore(saved, QStringLiteral("restore"));
    fx.project.setActiveFile(second);
    CHECK(fx.selection.file_id() == second);
    CHECK(fx.selection.probe() == QPoint(5, 6));
  }
  SECTION("closing the file clears the selection") {
    fx.project.closeAll();
    CHECK(fx.selection.file_id().isEmpty());
    CHECK(fx.selection.probe() == QPoint(-1, -1));
  }
}

// Spec rc126 (#1623): a stream whose analysis session cannot exist reads "n/a (plugin)" in every analysis mode,
// shows no pending state, and adds one Warning DEC-PLUGIN-0001 row to Diagnostics, however often the user steps or
// switches modes; the file closing removes it.
TEST_CASE("StreamSession #1623: no analysis plugin is one Warning row and n/a (plugin) modes, not pending",
          "[fast][gui][open][overlay]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  ovt::app::OverlayModes modes;
  modes.bind(&fx.host, &fx.selection, fx.sessions.get());
  fx.core->analysis_available = false;

  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  CHECK(session->analysisUnavailable() == "DEC-PLUGIN-0001: decoder plugin not installed (h265)");
  CHECK(fx.sessions->analysisUnavailableReason() == "No analysis plugin for H.265 is installed");
  CHECK(modes.analysisUnavailableReason() == "No analysis plugin for H.265 is installed");

  for (int step = 0; step < 4; ++step) {  // frame steps and mode switches add nothing
    fx.selection.selectFrame(step, step, QStringLiteral("test"));
    modes.setMode(1 + (step % 2) * 4);  // 1 (Coding flow), then 5 (QP map)
  }
  REQUIRE(diagnostics.rowCount() == 1);
  CHECK(diagnostics.warningCount() == 1);
  CHECK(diagnostics.errorCount() == 0);
  const QModelIndex row = diagnostics.index(0, 0);
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::CodeRole).toString() == "DEC-PLUGIN-0001");
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::MessageRole).toString() ==
        "decoder plugin not installed (h265)");

  for (int key = 1; key <= 10; ++key) {
    INFO("mode " << key);
    CHECK_FALSE(modes.modeAvailable(key));
    CHECK(modes.modeText(key).endsWith(QStringLiteral("n/a (plugin)")));
    CHECK(modes.modeReason(key) == "No analysis plugin for H.265 is installed");
  }
  CHECK(modes.modeAvailable(11));
  CHECK(modes.modeAvailable(12));
  CHECK(modes.modeReason(11).isEmpty());
  modes.setMode(5);
  CHECK(modes.legendState() == "unavailable");  // no "pending": the band and "press A" never show
  CHECK(fx.host.store() == nullptr);            // nothing to analyse with, so A starts nothing

  fx.project.closeAll();
  CHECK(diagnostics.rowCount() == 0);
  CHECK(modes.analysisUnavailableReason().isEmpty());
}

TEST_CASE("StreamSession #1623: a plugin that cannot be used is its own code and reason, not DEC-PLUGIN-0001",
          "[fast][gui][open][overlay]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  fx.core->analysis_available = false;
  fx.core->analysis_open_failure = OVT_E_PLUGIN;

  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  CHECK(session->analysisUnavailable() == "ANA-PLG-0001: analysis plugin could not be used (h265)");
  CHECK(session->analysisUnavailableReason() == "The analysis plugin for H.265 could not be used");
  REQUIRE(diagnostics.rowCount() == 1);
  const QModelIndex row = diagnostics.index(0, 0);
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::CodeRole).toString() == "ANA-PLG-0001");
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::MessageRole).toString() ==
        "analysis plugin could not be used (h265)");
  fx.project.closeAll();
  CHECK(diagnostics.rowCount() == 0);
}

TEST_CASE("StreamSession #1623: with the plugin, pending then analysed is unchanged and adds no row",
          "[fast][gui][open][overlay]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  ovt::app::OverlayModes modes;
  modes.bind(&fx.host, &fx.selection, fx.sessions.get());

  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  CHECK(session->analysisUnavailable().isEmpty());
  CHECK(modes.analysisUnavailableReason().isEmpty());
  CHECK(diagnostics.rowCount() == 0);
  REQUIRE(fx.host.store() != nullptr);
  fx.selection.selectFrame(0, 0, QStringLiteral("test"));
  modes.setMode(5);
  CHECK(modes.modeAvailable(5));
  CHECK(modes.legendState() == "pending");
  fx.host.analyseFrame(fx.selection.frame_decode_index());
  CHECK(spin_until([&] { return modes.legendState() == "ready"; }, 5s));
  fx.project.closeAll();
}

TEST_CASE("StreamSession: Close All asks the jobs of every file to stop before the first close waits",
          "[fast][gui][open]") {
  // WI-1.454e: Project::closeAll() emits filesClosing(ids) before the fileClosing() of each file, and StreamSessions
  // signals every session's jobs then, so the cancellation waits run side by side (about one wait, not one per file).
  Fixture fx;
  fx.sessions->setCancelWait(300ms);
  fx.core->index_mode = FakeCore::Mode::IgnoreCancelUntilReleased;
  fx.project.openFile(fx.file("a.265"));
  fx.project.openAs(fx.file("b.265"), Project::Reference);
  REQUIRE(fx.project.fileCount() == 2);
  REQUIRE(spin_until([&] { return fx.core->index_calls.load() == 2; }, 5s));  // both index jobs are running
  QStringList closing;
  QObject::connect(&fx.project, &Project::filesClosing, &fx.project,
                   [&closing](const QStringList& ids) { closing = ids; });
  long cancels_at_first_detach = -1;
  QObject::connect(&fx.jobs, &JobsModel::jobDetached, &fx.jobs, [&] {
    if (cancels_at_first_detach < 0) {
      const Events events = fx.core->events();
      cancels_at_first_detach = std::ranges::count(events, std::string("cancel"));
    }
  });
  const QStringList ids{fx.project.files().at(0).id, fx.project.files().at(1).id};
  QStringList owners;
  for (const QString& id : ids) {
    REQUIRE(fx.sessions->session(id) != nullptr);
    owners.push_back(fx.sessions->session(id)->owner());
  }
  fx.project.closeAll();
  CHECK(closing == ids);
  CHECK(cancels_at_first_detach == 2);  // the second file's job saw the cancel while the first close waited
  // Once the waits have ended no job of a closed file is listed as active: the ones that ignored the cancel are
  // detached (WI-2.490), and their owners stay busy, keeping what they use alive, until they return.
  CHECK(fx.jobs.activeCount() == 0);
  for (const QString& owner : owners) {
    CHECK(fx.jobs.ownerBusy(owner));
  }
  fx.core->release = true;
  REQUIRE(spin_until([&] { return fx.core->live() == 0; }, 5s));
  CHECK(fx.sessions->sessionCount() == 0);
  for (const QString& owner : owners) {
    REQUIRE(spin_until([&] { return !fx.jobs.ownerBusy(owner); }, 5s));
  }
}

TEST_CASE("StreamSession: closing one file signals only that file's jobs", "[fast][gui][open]") {
  Fixture fx;
  fx.sessions->setCancelWait(30ms);
  fx.core->index_mode = FakeCore::Mode::IgnoreCancelUntilReleased;
  fx.project.openFile(fx.file("a.265"));
  fx.project.openAs(fx.file("b.265"), Project::Reference);
  REQUIRE(spin_until([&] { return fx.core->index_calls.load() == 2; }, 5s));
  const QSignalSpy closing(&fx.project, &Project::filesClosing);
  fx.project.removeFile(fx.project.files().at(1).id);
  CHECK(closing.isEmpty());
  CHECK(std::ranges::count(fx.core->events(), std::string("cancel")) == 1);
  fx.core->release = true;
  fx.project.closeAll();  // one file left: no filesClosing either
  CHECK(closing.isEmpty());
  REQUIRE(spin_until([&] { return fx.core->live() == 0; }, 5s));
}

}  // namespace

// ---- Dual view slot B's analysis attachment (WI-2.489, review of #1122) ---------------------------------------------

namespace {

// A is the active file; `y` and `z` are reference files. Every session is ready.
struct DualFixture {
  Fixture fx;
  ovt::app::DualViewController dual;
  QString a;
  QString y;
  QString z;

  DualFixture() {
    REQUIRE(fx.open_ready(fx.file("a.265")) != nullptr);
    a = fx.project.activeFile();
    fx.project.openAs(fx.file("y.265"), Project::Reference);
    y = fx.project.files().at(1).id;
    REQUIRE(spin_until([&] { return fx.sessions->session(y)->state() == StreamSession::State::Ready; }, 5s));
    fx.project.openAs(fx.file("z.265"), Project::Reference);
    z = fx.project.files().at(2).id;
    REQUIRE(spin_until([&] { return fx.sessions->session(z)->state() == StreamSession::State::Ready; }, 5s));
    fx.project.setActiveFile(a);
    dual.bindProject(&fx.project);
    dual.bindSessions(fx.sessions.get());
  }
};

}  // namespace

TEST_CASE("DualView: B moves from Y to Z, then Y closes: B's store is still Z's", "[fast][gui][dual][open]") {
  DualFixture f;
  REQUIRE(f.dual.b_file_id() == f.y);  // the first reference file that is not the active one
  REQUIRE(f.dual.analysis_b()->store() != nullptr);
  CHECK(f.fx.sessions->session(f.y)->analysisAttached());
  CHECK(f.fx.host.store() != nullptr);  // A keeps the application's host

  REQUIRE(f.fx.project.setRole(f.y, QStringLiteral("single")));  // Z is now the only reference file: B moves to Z
  REQUIRE(f.dual.b_file_id() == f.z);
  CHECK_FALSE(f.fx.sessions->session(f.y)->analysisAttached());  // Y forgot the host
  CHECK(f.fx.sessions->session(f.z)->analysisAttached());
  const auto* store = f.dual.analysis_b()->store();
  REQUIRE(store != nullptr);

  REQUIRE(f.fx.project.removeFile(f.y));  // Y closes: it must not detach Z's store
  CHECK(f.dual.b_file_id() == f.z);
  CHECK(f.dual.analysis_b()->store() == store);
  CHECK(f.fx.host.store() != nullptr);
}

TEST_CASE("DualView: B's file becomes the active one: B has no store of its own", "[fast][gui][dual][open]") {
  DualFixture f;
  REQUIRE(f.dual.b_file_id() == f.y);
  REQUIRE(f.dual.analysis_b()->store() != nullptr);

  f.fx.project.setActiveFile(f.y);  // the application's host takes Y's analyzer; B must not keep a second store on it
  CHECK(f.fx.host.store() != nullptr);
  CHECK(f.dual.b_file_id() != f.y);
  CHECK(f.fx.sessions->session(f.y)->analysisAttached());  // the application's host, not analysis_b_
  CHECK(f.dual.analysis_b()->store() != nullptr);          // B moved to another file with an analysis of its own

  // The last other file goes: B shares A and holds no store.
  REQUIRE(f.fx.project.removeFile(f.z));
  REQUIRE(f.fx.project.removeFile(f.a));
  CHECK(f.dual.b_shares_a());
  CHECK(f.dual.analysis_b()->store() == nullptr);
  CHECK(f.fx.host.store() != nullptr);
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a failed frame of slot B's file is a GUI-ANA-0001 row under B's file id,
// and OVT_E_PLUGIN puts B's modes in the no-plugin state and drops B's store, while A keeps its analysis.
TEST_CASE("DualView #1876: B's failures reach Diagnostics under B's id and the no-plugin state",
          "[fast][gui][dual][open][overlay]") {
  DualFixture f;
  ovt::app::DiagnosticsModel diagnostics;
  f.fx.sessions->setDiagnostics(&diagnostics);
  REQUIRE(f.dual.b_file_id() == f.y);
  REQUIRE(f.dual.analysis_b()->store() != nullptr);
  f.fx.core->analysis_failure = OVT_E_PLUGIN;
  f.dual.analysis_b()->analyseFrame(0);
  REQUIRE(spin_until([&] { return f.dual.analysis_b()->store() == nullptr; }, 5s));
  REQUIRE(diagnostics.rowCount() == 1);
  const QModelIndex row = diagnostics.index(0, 0);
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::CodeRole).toString() == "GUI-ANA-0001");
  CHECK_FALSE(f.fx.sessions->session(f.y)->hasAnalysis());
  CHECK(f.dual.modes_b()->analysisUnavailableReason() == "Analysis plugin failed (OVT_E_PLUGIN); playback continues");
  CHECK_FALSE(f.dual.modes_b()->modeAvailable(5));
  CHECK(f.fx.host.store() != nullptr);  // A's analysis is untouched
  CHECK(f.fx.sessions->session(f.a)->hasAnalysis());
  REQUIRE(f.fx.project.removeFile(f.y));  // the row is in Y's "<id>/analysis" source: it leaves with Y
  CHECK(diagnostics.rowCount() == 0);
}

// ---- Compare slot B from a second file (WI-2.486b) -----------------------------------------------------------------

namespace {

// A (100 frames) is the active file; `y` is a reference file of 98 frames. Every session is ready.
struct CompareFixture {
  Fixture fx;
  ovt::app::SelectionModel selection;
  ovt::app::CompareController compare;
  QString a;
  QString y;

  CompareFixture() {
    fx.core->frames = 100;
    REQUIRE(fx.open_ready(fx.file("a.265")) != nullptr);
    a = fx.project.activeFile();
    compare.set_selection(&selection);
    compare.bindProject(&fx.project);
    compare.bindSessions(fx.sessions.get());
    fx.core->frames = 98;
    fx.project.openAs(fx.file("y.265"), Project::Reference);
    y = fx.project.files().at(1).id;
    REQUIRE(spin_until([&] { return fx.sessions->session(y)->state() == StreamSession::State::Ready; }, 5s));
    fx.project.setActiveFile(a);
  }
};

}  // namespace

TEST_CASE("Compare: AT1 B from a second file two frames shorter, offset +3: SelectionB is empty at A's last frame",
          "[fast][gui][compare][open]") {
  CompareFixture f;
  REQUIRE(f.compare.b_file_id() == f.y);  // the reference file is adopted as B
  CHECK(f.compare.has_b());
  CHECK(f.compare.a_frame_count() == 100);
  CHECK(f.compare.b_frame_count() == 98);
  CHECK_FALSE(f.compare.b_shares_a());

  f.compare.set_frame_offset(3);
  f.selection.setFrame({99, 99}, QStringLiteral("test"));
  CHECK(f.compare.b_frame_index() == -1);
  CHECK(f.compare.b_empty());
  CHECK(f.compare.b_column_text() == QString::fromUtf8("—"));
  f.selection.setFrame({94, 94}, QStringLiteral("test"));  // 94 + 3 = 97 is B's last frame
  CHECK(f.compare.b_frame_index() == 97);
}

TEST_CASE("Compare: setFileB(fileId) takes the counts from the sessions and ignores raw or unknown files",
          "[fast][gui][compare][open]") {
  CompareFixture f;
  f.compare.clearB();
  CHECK_FALSE(f.compare.has_b());
  f.compare.setFileB(QStringLiteral("f99"));  // not open
  CHECK_FALSE(f.compare.has_b());
  f.compare.setFileB(f.y);
  CHECK(f.compare.b_file_id() == f.y);
  CHECK(f.compare.b_frame_count() == 98);
  f.compare.setAlignment(true, 2);
  f.compare.setFileB(f.a);  // the active file again: B shares A
  CHECK(f.compare.b_shares_a());
  CHECK(f.compare.b_frame_count() == 100);
  CHECK_FALSE(f.compare.has_alignment());  // measured on another pair
  f.compare.setFileB(5);                   // a bare frame count forgets the file
  CHECK(f.compare.b_file_id().isEmpty());
  CHECK(f.compare.b_frame_count() == 5);
}

TEST_CASE("Compare: AT2 the active file becomes B's file: B moves to the next other file or shares A",
          "[fast][gui][compare][open]") {
  CompareFixture f;
  f.fx.core->frames = 50;
  f.fx.project.openAs(f.fx.file("z.265"), Project::Reference);
  const QString z = f.fx.project.files().at(2).id;
  REQUIRE(spin_until([&] { return f.fx.sessions->session(z)->state() == StreamSession::State::Ready; }, 5s));
  f.fx.project.setActiveFile(f.a);
  REQUIRE(f.compare.b_file_id() == f.y);

  f.fx.project.setActiveFile(f.y);  // B's file is now the active one
  CHECK(f.compare.b_file_id() != f.y);
  CHECK_FALSE(f.compare.b_shares_a());
  CHECK(f.compare.b_frame_count() == f.fx.sessions->session(f.compare.b_file_id())->indexModel()->frame_count());
  CHECK(f.compare.a_frame_count() == 98);

  REQUIRE(f.fx.project.removeFile(f.a));
  REQUIRE(f.fx.project.removeFile(z));  // only the active file is left: B shares A
  CHECK(f.compare.b_file_id() == f.y);
  CHECK(f.compare.b_shares_a());
  CHECK(f.compare.b_frame_count() == 98);
}

TEST_CASE("Compare: B shares A only as the single-file fallback; a second file then becomes B",
          "[fast][gui][compare][open]") {
  CompareFixture f;
  f.fx.project.setActiveFile(f.y);
  REQUIRE(f.fx.project.removeFile(f.a));  // only y is open: B shares A by fallback
  REQUIRE(f.compare.b_shares_a());
  CHECK(f.compare.b_file_id() == f.y);

  f.fx.core->frames = 60;
  f.fx.project.openAs(f.fx.file("w.265"), Project::Reference);
  const QString w = f.fx.project.files().at(1).id;
  REQUIRE(spin_until([&] { return f.fx.sessions->session(w)->state() == StreamSession::State::Ready; }, 5s));
  f.fx.project.setActiveFile(f.y);
  CHECK(f.compare.b_file_id() == w);  // not stuck on the shared file
  CHECK_FALSE(f.compare.b_shares_a());
  CHECK(f.compare.b_frame_count() == 60);
}

TEST_CASE("Compare: an explicit setFileB(active) stays when another file opens; an explicit clearB stays cleared",
          "[fast][gui][compare][open]") {
  CompareFixture f;
  f.compare.setFileB(f.a);  // on purpose: B is the active file
  REQUIRE(f.compare.b_shares_a());
  f.fx.core->frames = 60;
  f.fx.project.openAs(f.fx.file("w.265"), Project::Reference);
  const QString w = f.fx.project.files().at(2).id;
  REQUIRE(spin_until([&] { return f.fx.sessions->session(w)->state() == StreamSession::State::Ready; }, 5s));
  f.fx.project.setActiveFile(f.a);
  CHECK(f.compare.b_file_id() == f.a);

  f.compare.clearB();
  f.fx.project.setRole(f.y, QStringLiteral("distorted"));  // any later files change is not a file opening
  CHECK_FALSE(f.compare.has_b());
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a failed frame analysis. One GUI-ANA-0001 Error row per frame and status,
// none added by a retry that fails the same way; the overlays stay on (the badge replaces the band) and other frames
// still analyse.
TEST_CASE("StreamSession #1876: a failed frame is one GUI-ANA-0001 row, not repeated on retry",
          "[fast][gui][open][overlay]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  ovt::app::OverlayModes modes;
  modes.bind(&fx.host, &fx.selection, fx.sessions.get());
  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  REQUIRE(fx.host.store() != nullptr);
  fx.core->analysis_failure = OVT_E_UNSUPPORTED;
  fx.core->analysis_error = {"ANA-0005", "no random access point before frame 0"};
  fx.selection.selectFrame(0, 0, QStringLiteral("test"));
  modes.setMode(5);
  fx.host.analyseFrame(0);
  REQUIRE(spin_until([&] { return diagnostics.rowCount() == 1; }, 5s));
  const QModelIndex row = diagnostics.index(0, 0);
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::CodeRole).toString() == "GUI-ANA-0001");
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::MessageRole).toString() ==
        "analysis of frame 0 failed (ANA-0005)");
  CHECK(diagnostics.errorCount() == 1);
  // Located at its frame, so a click in the panel jumps there.
  CHECK(diagnostics.entry(0).location.kind == ovt::app::DiagnosticLocation::Kind::FrameProbe);
  CHECK(diagnostics.entry(0).location.decode_index == 0);
  CHECK(diagnostics.entry(0).location.display_index == fx.sessions->activeIndex()->displayIndexOf(0));
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::NavigableRole).toBool());
  CHECK(diagnostics.data(row, ovt::app::DiagnosticsModel::LocationRole).toString().startsWith("frame #"));
  CHECK(fx.host.store()->failedText() == "Analysis of frame 0 failed (ANA-0005)");
  CHECK(modes.modeAvailable(5));  // one frame failed: the modes stay available

  fx.host.analyseFrame(0);  // `A` retries and fails the same way
  REQUIRE(spin_until([&] { return fx.host.store()->hasFailed(FrameId{0, 0}); }, 5s));
  CHECK(fx.host.store()->jobsStarted() == 2);
  CHECK(diagnostics.rowCount() == 1);

  fx.core->analysis_failure = OVT_OK;
  fx.host.analyseFrame(1);  // another frame still analyses
  REQUIRE(spin_until([&] { return fx.host.store()->contains(FrameId{1, 1}); }, 5s));
  CHECK(session->analysisUnavailable().isEmpty());
  fx.project.closeAll();
  CHECK(diagnostics.rowCount() == 0);
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): per file and status, the first 10 failed frames are a row each and the
// rest one summary row whose count is updated in place.
TEST_CASE("StreamSession #1876: past 10 failed frames one summary row counts the rest", "[fast][gui][open]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  REQUIRE(fx.open_ready(fx.file("clip.265")) != nullptr);
  REQUIRE(fx.host.store() != nullptr);
  fx.core->analysis_failure = OVT_E_UNSUPPORTED;
  fx.core->analysis_error = {"ANA-0005", "no random access point"};
  const auto fail = [&](int frame) {
    fx.host.analyseFrame(frame);
    REQUIRE(spin_until([&] { return fx.host.store()->hasFailed(FrameId{frame, frame}); }, 5s));
  };
  for (int frame = 0; frame < 12; ++frame) {
    fail(frame);
  }
  REQUIRE(diagnostics.rowCount() == 11);
  const auto message = [&](int row) {
    return diagnostics.data(diagnostics.index(row, 0), ovt::app::DiagnosticsModel::MessageRole).toString();
  };
  QStringList messages;
  for (int row = 0; row < diagnostics.rowCount(); ++row) {
    messages << message(row);
  }
  CHECK(messages.contains("analysis of frame 9 failed (ANA-0005)"));
  CHECK_FALSE(messages.contains("analysis of frame 10 failed (ANA-0005)"));
  CHECK(messages.contains("Analysis of 2 more frames failed (ANA-0005)"));
  fail(12);
  fail(3);  // a retry of a listed frame adds nothing
  CHECK(diagnostics.rowCount() == 11);
  messages.clear();
  for (int row = 0; row < diagnostics.rowCount(); ++row) {
    messages << message(row);
  }
  CHECK(messages.contains("Analysis of 3 more frames failed (ANA-0005)"));
  CHECK_FALSE(messages.contains("Analysis of 2 more frames failed (ANA-0005)"));
  for (int row = 0; row < diagnostics.rowCount(); ++row) {  // the summary row has no location; frame rows have one
    const bool summary = message(row).contains(QStringLiteral("more frames"));
    CHECK((diagnostics.entry(row).location.kind == ovt::app::DiagnosticLocation::Kind::None) == summary);
  }
  fx.project.closeAll();
}

// D's S1: switching files A -> B -> A leaves one route for the host's store, under the file now active.
TEST_CASE("StreamSession #1876: after A -> B -> A a failure is one row, under A", "[fast][gui][open]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  REQUIRE(fx.open_ready(fx.file("a.265")) != nullptr);
  const QString a = fx.project.activeFile();
  fx.project.openAs(fx.file("b.265"), Project::Reference);
  const QString b = fx.project.files().at(1).id;
  REQUIRE(spin_until([&] { return fx.sessions->session(b)->state() == StreamSession::State::Ready; }, 5s));
  fx.project.setActiveFile(b);
  fx.project.setActiveFile(a);
  REQUIRE(fx.sessions->activeSession() == fx.sessions->session(a));
  fx.core->analysis_failure = OVT_E_PLUGIN;
  fx.host.analyseFrame(0);
  REQUIRE(spin_until([&] { return fx.host.store() == nullptr; }, 5s));
  CHECK(diagnostics.rowCount() == 1);
  CHECK_FALSE(fx.sessions->session(a)->hasAnalysis());
  CHECK(fx.sessions->session(b)->hasAnalysis());  // B's analysis was not switched off
  REQUIRE(fx.project.removeFile(b));
  CHECK(diagnostics.rowCount() == 1);  // the row is A's: it stays when B closes
  REQUIRE(fx.project.removeFile(a));
  CHECK(diagnostics.rowCount() == 0);
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): OVT_E_PLUGIN turns block analysis off for the stream (the #1623 no-plugin
// state) with "Analysis plugin failed (CODE); playback continues", and no later frame starts a job.
TEST_CASE("StreamSession #1876: OVT_E_PLUGIN from a frame turns analysis off for the stream",
          "[fast][gui][open][overlay]") {
  Fixture fx;
  ovt::app::DiagnosticsModel diagnostics;
  fx.sessions->setDiagnostics(&diagnostics);
  ovt::app::OverlayModes modes;
  modes.bind(&fx.host, &fx.selection, fx.sessions.get());
  StreamSession* session = fx.open_ready(fx.file("clip.265"));
  REQUIRE(session != nullptr);
  REQUIRE(fx.host.store() != nullptr);
  fx.core->analysis_failure = OVT_E_PLUGIN;
  fx.selection.selectFrame(0, 0, QStringLiteral("test"));
  modes.setMode(5);
  fx.host.analyseFrame(0);
  REQUIRE(spin_until([&] { return fx.host.store() == nullptr; }, 5s));  // the store goes with the analysis
  CHECK_FALSE(session->hasAnalysis());
  CHECK(session->analysisUnavailable() == "GUI-ANA-0001: Analysis plugin failed (OVT_E_PLUGIN); playback continues");
  CHECK(modes.analysisUnavailableReason() == "Analysis plugin failed (OVT_E_PLUGIN); playback continues");
  CHECK_FALSE(modes.modeAvailable(5));
  CHECK(modes.modeText(5).endsWith(QStringLiteral("n/a (plugin)")));
  CHECK(modes.legendState() == "unavailable");
  REQUIRE(diagnostics.rowCount() == 1);
  CHECK(diagnostics.data(diagnostics.index(0, 0), ovt::app::DiagnosticsModel::MessageRole).toString() ==
        "analysis of frame 0 failed (OVT_E_PLUGIN)");
  fx.host.analyseFrame(1);  // nothing to analyse with any more
  fx.selection.selectFrame(1, 1, QStringLiteral("test"));
  CHECK(fx.host.store() == nullptr);
  fx.project.closeAll();
}
