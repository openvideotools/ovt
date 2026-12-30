// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureDecodeFeed (WI-1.468): the frameWanted listener that decodes the selected frame with the playback decoder
// and hands it to the Picture panel. AT1 runs the whole chain over the library on an in-tree container fixture (open
// file -> session -> selection change -> decode job -> picture) and compares the shown picture with
// ovt_decoder_frame(); AT2 and the state cases use a scripted decoder. The PictureHost end of the hand-over is a sink
// here, so the test runs without a GPU (ovt_tests_app_models).

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QObject>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "models/analysis_host.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "picture_controller.h"
#include "picture_decode_feed.h"
#include "picture_frame.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::CoreFrameDecoder;
using ovt::app::FrameDecoder;
using ovt::app::JobsModel;
using ovt::app::PictureDecodeFeed;
using ovt::app::PictureFrame;
using ovt::app::testing::spin_until;

// MD5 over the visible rows of every plane (row width x sample bytes, the stride left out).
void add_plane(QCryptographicHash& md5, const unsigned char* data, std::uint32_t width, std::uint32_t height,
               std::uint32_t stride_bytes, std::uint32_t sample_bytes) {
  if (height == 0) {
    return;
  }
  const qsizetype row = static_cast<qsizetype>(width) * sample_bytes;
  const QByteArrayView plane(data, (static_cast<qsizetype>(height - 1) * stride_bytes) + row);
  for (std::uint32_t y = 0; y < height; ++y) {
    md5.addData(plane.sliced(static_cast<qsizetype>(y) * stride_bytes, row));
  }
}

QByteArray planes_md5(const PictureFrame& frame) {
  QCryptographicHash md5(QCryptographicHash::Md5);
  for (std::size_t i = 0; i < frame.picture.num_planes; ++i) {
    const ovt::render::PlaneData& p = frame.picture.planes[i];
    add_plane(md5, static_cast<const unsigned char*>(p.data), p.width, p.height, p.stride_bytes, p.sample_bytes);
  }
  return md5.result().toHex();
}

QByteArray planes_md5(const ovt_Picture& picture) {
  QCryptographicHash md5(QCryptographicHash::Md5);
  const int planes = picture.chroma_format == 0 ? 1 : 3;
  for (int i = 0; i < planes; ++i) {
    const ovt_PlaneView& p = picture.planes[i];
    add_plane(md5, p.data, p.width, p.height, p.stride_bytes, p.sample_bytes);
  }
  return md5.result().toHex();
}

QString fixture(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// An indexed ovt_Stream of its own over a file: the oracle side of AT1.
struct Chain {
  explicit Chain(const QString& path) {
    REQUIRE(ovt_file_open(path.toUtf8().constData(), &file) == OVT_OK);
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    ovt_buffer_free(&index);
  }
  ~Chain() {
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
  }
  Chain(const Chain&) = delete;
  Chain& operator=(const Chain&) = delete;
  Chain(Chain&&) = delete;
  Chain& operator=(Chain&&) = delete;

  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
};

// ovt_decoder_frame() of `display_index` on a fresh decoder; empty when this build has no decoder for the codec.
QByteArray oracle_md5(const QString& path, int display_index) {
  const Chain chain(path);
  ovt_Decoder* decoder = nullptr;
  const ovt_status opened = ovt_decoder_open(chain.stream, 1, &decoder);
  if (opened == OVT_E_UNSUPPORTED) {
    return {};
  }
  REQUIRE(opened == OVT_OK);
  ovt_Picture* picture = nullptr;
  REQUIRE(ovt_decoder_frame(decoder, display_index, &picture) == OVT_OK);
  REQUIRE(picture != nullptr);
  CHECK(picture->id.display_index == display_index);
  const QByteArray md5 = planes_md5(*picture);
  ovt_picture_release(picture);
  ovt_decoder_close(decoder);
  return md5;
}

// A small 8-bit 4:2:0 picture whose luma value names the display index it was decoded for.
std::shared_ptr<PictureFrame> scripted_frame(int display_index) {
  ovt_ColorDescription color{};
  color.chroma_format = 1;
  color.bit_depth = 8;
  std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(16, 8, color);
  frame->set(0, 0, 0, static_cast<std::uint32_t>(display_index));
  frame->picture.id = ovt::fb::FrameId(display_index, display_index);
  return frame;
}

// A decoder that records the targets it was asked for, can hold the first decode back and can fail on request.
class ScriptedDecoder final : public FrameDecoder {
 public:
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) override {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      targets_.push_back(display_index);
      gate_.wait(lock, [this] { return open_; });
    }
    std::this_thread::sleep_for(2ms);
    if (display_index == fail_at_) {
      error = QStringLiteral("DEC-PLAY-0001: damaged access unit");
      return OVT_E_CORRUPT;
    }
    out = scripted_frame(display_index);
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
  [[nodiscard]] std::vector<int> targets() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return targets_;
  }
  void failAt(int display_index) { fail_at_ = display_index; }

 private:
  std::mutex mutex_;
  std::condition_variable gate_;
  bool open_ = true;
  std::vector<int> targets_;
  std::atomic<int> fail_at_{-1};
};

// A decoder that makes a caller wait, as CoreFrameDecoder does while another feed's decode is in progress: it waits for
// `open()` in short slices and gives up when the request is abandoned (#1576).
class WaitingDecoder final : public FrameDecoder {
 public:
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) override {
    return decode_wanted(display_index, out, error, [] { return false; });
  }
  ovt_status decode_wanted(int display_index, std::shared_ptr<PictureFrame>& out, QString& /*error*/,
                           const std::function<bool()>& abandoned) override {
    ++calls_;
    while (!open_.load()) {
      if (abandoned()) {
        ++gave_up_;
        return OVT_E_CANCELLED;
      }
      std::this_thread::sleep_for(2ms);
    }
    out = scripted_frame(display_index);
    return OVT_OK;
  }
  void open() { open_ = true; }
  [[nodiscard]] int calls() const { return calls_; }
  [[nodiscard]] int gave_up() const { return gave_up_; }

 private:
  std::atomic<bool> open_{false};
  std::atomic<int> calls_{0};
  std::atomic<int> gave_up_{0};
};

// The feed with a sink that keeps every picture handed over (nullptr included).
struct FeedFixture {
  JobsModel jobs{2};  // two workers: a second job in flight would run at once
  PictureDecodeFeed feed;
  std::vector<std::shared_ptr<const PictureFrame>> shown;

  FeedFixture() {
    feed.set_jobs(&jobs);
    feed.setSink([this](std::shared_ptr<const PictureFrame> frame) { shown.push_back(std::move(frame)); });
  }
  bool settle() {
    return spin_until([this] { return !feed.loading(); }, 5s);
  }
};

}  // namespace

TEST_CASE("WI-1.468 AT1: a selection change shows the decoded picture of that FrameId", "[fast][gui][picture]") {
  const QString path = fixture("hevc.mp4");
  constexpr int kTarget = 5;
  const QByteArray want = oracle_md5(path, kTarget);
  if (want.isEmpty()) {
    SKIP("this build has no playback decoder for H.265");
  }

  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  ovt::app::AnalysisHost analysis{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(ovt::app::coreStreamApi());
  sessions.bind(&project, &jobs, &analysis, &selection);
  ovt::app::PictureController controller;
  controller.set_selection(&selection);

  PictureDecodeFeed feed;
  std::vector<std::shared_ptr<const PictureFrame>> shown;
  feed.setSink([&](std::shared_ptr<const PictureFrame> frame) { shown.push_back(std::move(frame)); });
  feed.set_controller(&controller);
  feed.set_jobs(&jobs);
  feed.set_sessions(&sessions);

  project.openFile(path);
  // The file's first picture arrives without a selection change (§11.3.2 loading: the first frame decoding).
  REQUIRE(spin_until([&] { return !shown.empty() && !feed.loading(); }, 10s));
  CHECK(feed.error().isEmpty());
  REQUIRE(shown.back() != nullptr);
  CHECK(shown.back()->picture.id.display_index() == 0);

  // The selection's frame changes: the decode index of display slot kTarget, as the Timeline sets it.
  const auto* frames = sessions.activeSession()->index()->index().frames();
  REQUIRE(frames != nullptr);
  int decode_index = -1;
  for (flatbuffers::uoffset_t d = 0; d < frames->size(); ++d) {
    if (frames->Get(d)->id()->display_index() == kTarget) {
      decode_index = static_cast<int>(d);
    }
  }
  REQUIRE(decode_index >= 0);
  ovt::app::FrameId frame;
  frame.decode_index = decode_index;
  selection.setFrame(frame, QStringLiteral("timeline"));
  REQUIRE(spin_until([&] { return feed.shownDisplayIndex() == kTarget && !feed.loading(); }, 10s));
  const std::shared_ptr<const PictureFrame>& picture = shown.back();
  REQUIRE(picture != nullptr);
  CHECK(picture->picture.id.decode_index() == decode_index);
  CHECK(picture->picture.id.display_index() == kTarget);
  CHECK(picture->picture.coded_width >= 64);
  CHECK(planes_md5(*picture) == want);

  // Closing the file clears the picture once the feed's jobs have returned (they carry the session's owner).
  project.closeAll();
  CHECK(sessions.activeSession() == nullptr);
  REQUIRE_FALSE(shown.empty());
  CHECK(shown.back() == nullptr);
}

TEST_CASE("WI-1.468: the decoder is reused and seeks only when the target is not the next picture",
          "[fast][gui][picture]") {
  const Chain chain(fixture("hevc.mp4"));
  ovt_Decoder* probe = nullptr;
  if (ovt_decoder_open(chain.stream, 1, &probe) == OVT_E_UNSUPPORTED) {
    SKIP("this build has no playback decoder for H.265");
  }
  ovt_decoder_close(probe);
  CoreFrameDecoder decoder(chain.stream);
  std::shared_ptr<PictureFrame> out;
  QString error;
  for (const int target : {0, 1, 2, 3}) {
    REQUIRE(decoder.decode(target, out, error) == OVT_OK);
    REQUIRE(out != nullptr);
    CHECK(out->picture.id.display_index() == target);
  }
  CHECK(decoder.seeks() == 1);  // the first picture positions the decoder; 1..3 are the next output pictures
  REQUIRE(decoder.decode(1, out, error) == OVT_OK);  // backwards: seek
  CHECK(out->picture.id.display_index() == 1);
  CHECK(decoder.seeks() == 2);
  REQUIRE(decoder.decode(2, out, error) == OVT_OK);
  CHECK(decoder.seeks() == 2);
}

TEST_CASE("WI-1.470: a decode a few pictures ahead steps over the pictures in between instead of seeking",
          "[fast][gui][picture]") {
  const Chain chain(fixture("hevc.mp4"));
  ovt_Decoder* probe = nullptr;
  if (ovt_decoder_open(chain.stream, 1, &probe) == OVT_E_UNSUPPORTED) {
    SKIP("this build has no playback decoder for H.265");
  }
  ovt_decoder_close(probe);
  CoreFrameDecoder decoder(chain.stream);
  std::shared_ptr<PictureFrame> out;
  QString error;
  REQUIRE(decoder.decode(0, out, error) == OVT_OK);
  CHECK(decoder.seeks() == 1);
  // Playback that fell behind asks for display index 3 while the decoder is at 1: pictures 1 and 2 are released.
  REQUIRE(decoder.decode(3, out, error) == OVT_OK);
  REQUIRE(out != nullptr);
  CHECK(out->picture.id.display_index() == 3);
  CHECK(decoder.seeks() == 1);
  REQUIRE(decoder.decode(4, out, error) == OVT_OK);  // and the next one is still sequential
  CHECK(out->picture.id.display_index() == 4);
  CHECK(decoder.seeks() == 1);
}

TEST_CASE("WI-1.468 AT2: 30 rapid steps keep one decode job in flight and show the last frame requested",
          "[fast][gui][picture]") {
  FeedFixture fx;
  ScriptedDecoder decoder;
  decoder.hold();  // the first job runs while the other 29 requests arrive
  fx.feed.setSource(&decoder, QStringLiteral("clip#1"));
  REQUIRE(spin_until([&] { return !decoder.targets().empty(); }, 5s));
  for (int i = 1; i < 30; ++i) {
    fx.feed.request(i, i);
    CHECK(fx.feed.loading());
  }
  decoder.release();
  REQUIRE(fx.settle());
  CHECK(fx.feed.maxInFlight() == 1);
  CHECK(fx.feed.jobsStarted() == 2);  // the one in flight, then the last request; 1..28 were superseded
  CHECK(decoder.targets() == std::vector<int>{0, 29});
  CHECK(fx.feed.shownDisplayIndex() == 29);
  REQUIRE_FALSE(fx.shown.empty());
  REQUIRE(fx.shown.back() != nullptr);
  CHECK(fx.shown.back()->picture.id.display_index() == 29);

  // Unhurried steps each get their own job, still one at a time.
  for (int i = 10; i < 15; ++i) {
    fx.feed.request(i, i);
    REQUIRE(fx.settle());
    CHECK(fx.feed.shownDisplayIndex() == i);
  }
  CHECK(fx.feed.maxInFlight() == 1);
}

TEST_CASE("A request that waits for a busy decoder gives up once a newer request replaces it (#1576)",
          "[fast][gui][picture]") {
  FeedFixture fx;
  WaitingDecoder decoder;  // busy: every decode waits
  fx.feed.setSource(&decoder, QStringLiteral("clip#1"));
  REQUIRE(spin_until([&] { return decoder.calls() == 1; }, 5s));  // the first request waits
  fx.feed.request(1, 1);                                          // replaces it: its job gives up, no picture, no error
  REQUIRE(spin_until([&] { return decoder.gave_up() == 1 && decoder.calls() == 2; }, 5s));
  CHECK(fx.feed.error().isEmpty());
  CHECK(fx.shown.empty());  // the outdated request produced nothing
  decoder.open();
  REQUIRE(fx.settle());
  CHECK(fx.feed.error().isEmpty());
  CHECK(fx.feed.shownDisplayIndex() == 1);
  CHECK(decoder.gave_up() == 1);
  CHECK(fx.feed.maxInFlight() == 1);
}

TEST_CASE("WI-1.468: a failed decode keeps the last picture and reports the error", "[fast][gui][picture]") {
  FeedFixture fx;
  ScriptedDecoder decoder;
  fx.feed.setSource(&decoder, QStringLiteral("clip#2"));
  REQUIRE(fx.settle());
  REQUIRE(fx.shown.size() == 1);
  CHECK(fx.feed.error().isEmpty());

  decoder.failAt(4);
  fx.feed.request(4, 4);
  REQUIRE(fx.settle());
  CHECK(fx.feed.error() == QStringLiteral("DEC-PLAY-0001: damaged access unit"));
  CHECK(fx.shown.size() == 1);  // nothing replaced the picture on screen
  CHECK(fx.feed.shownDisplayIndex() == 0);

  fx.feed.request(5, 5);
  REQUIRE(fx.settle());
  CHECK(fx.feed.error().isEmpty());
  CHECK(fx.feed.shownDisplayIndex() == 5);
}

// Reviewer D on #1661: when the first picture of a new source fails to decode, the previous file's picture would
// stay on screen under the new file; the panel clears instead (later failures keep the last picture, as above).
TEST_CASE("PictureDecodeFeed: a failed first decode of a new source clears the picture", "[fast][gui][picture]") {
  FeedFixture fx;
  ScriptedDecoder decoder;
  decoder.failAt(0);
  fx.feed.setSource(&decoder, QStringLiteral("clip#3"));
  REQUIRE(fx.settle());
  CHECK_FALSE(fx.feed.error().isEmpty());
  REQUIRE_FALSE(fx.shown.empty());
  CHECK(fx.shown.back() == nullptr);
  CHECK(fx.feed.shownDisplayIndex() < 0);
}

TEST_CASE("WI-1.468: without a stream the feed asks nothing and clears the picture", "[fast][gui][picture]") {
  FeedFixture fx;
  fx.feed.request(3, 3);
  CHECK_FALSE(fx.feed.loading());
  CHECK(fx.feed.jobsStarted() == 0);

  ScriptedDecoder decoder;
  fx.feed.setSource(&decoder, QStringLiteral("clip#3"));
  REQUIRE(fx.settle());
  fx.feed.request(-1, -1);  // a frame that is never shown
  CHECK_FALSE(fx.feed.loading());
  fx.feed.setSource(nullptr, QString());
  REQUIRE_FALSE(fx.shown.empty());
  CHECK(fx.shown.back() == nullptr);
  CHECK(fx.feed.shownDisplayIndex() == -1);
}

TEST_CASE("WI-1.468: picture_frame_from copies planes without the stride and keeps colour, id and crop",
          "[fast][gui][picture]") {
  // A 10-bit 4:2:0 PQ picture of 6x4 with padded rows.
  std::vector<std::uint8_t> luma(std::size_t{4} * 16, 0xEE);
  std::vector<std::uint8_t> cb(std::size_t{2} * 8, 0xEE);
  std::vector<std::uint8_t> cr(std::size_t{2} * 8, 0xEE);
  for (std::size_t y = 0; y < 4; ++y) {
    for (std::size_t x = 0; x < 12; ++x) {
      luma[(y * 16) + x] = static_cast<std::uint8_t>((y * 12) + x);
    }
  }
  for (std::size_t y = 0; y < 2; ++y) {
    for (std::size_t x = 0; x < 6; ++x) {
      cb[(y * 8) + x] = static_cast<std::uint8_t>(100 + (y * 6) + x);
      cr[(y * 8) + x] = static_cast<std::uint8_t>(200 + (y * 6) + x);
    }
  }
  ovt_Picture picture{};
  picture.chroma_format = 1;
  picture.color.transfer = 16;
  picture.color.primaries = 9;
  picture.color.max_cll = 1000;
  picture.planes[0] = {sizeof(ovt_PlaneView), luma.data(), 6, 4, 16, 10, 2, 0, 0, 0, {}};
  picture.planes[1] = {sizeof(ovt_PlaneView), cb.data(), 3, 2, 8, 10, 2, 0, 1, 0, {}};
  picture.planes[2] = {sizeof(ovt_PlaneView), cr.data(), 3, 2, 8, 10, 2, 0, 2, 0, {}};
  picture.id = {7, 3};
  picture.crop_x = 0;
  picture.crop_y = 0;
  picture.crop_w = 6;
  picture.crop_h = 2;

  const std::shared_ptr<PictureFrame> frame = ovt::app::picture_frame_from(picture);
  REQUIRE(frame != nullptr);
  CHECK(frame->picture.coded_width == 6);
  CHECK(frame->picture.coded_height == 4);
  CHECK(frame->picture.color.bit_depth == 10);  // from the plane: the picture's colour left it 0
  CHECK(frame->picture.color.transfer == 16);
  CHECK(frame->picture.color.max_cll == 1000);
  CHECK(frame->picture.id.decode_index() == 7);
  CHECK(frame->picture.id.display_index() == 3);
  CHECK(frame->picture.crop.w() == 6);
  CHECK(frame->picture.crop.h() == 2);
  CHECK(frame->picture.planes[0].stride_bytes == 12);
  CHECK(frame->planes[0][(3 * 12) + 11] == 47);
  CHECK(frame->planes[1][(1 * 6) + 5] == 111);
  CHECK(frame->planes[2][0] == 200);
  CHECK(std::ranges::none_of(frame->planes[0], [](std::uint8_t b) { return b == 0xEE; }));

  picture.planes[1].data = nullptr;  // a chroma plane missing from a 4:2:0 picture
  CHECK(ovt::app::picture_frame_from(picture) == nullptr);
}

TEST_CASE("WI-2.488b: picture_view_of is the frame's planes without a copy, and ovt_picture_export_plane reads it",
          "[fast][gui][picture]") {
  ovt_ColorDescription color{};
  color.struct_size = sizeof(ovt_ColorDescription);
  color.chroma_format = 1;
  color.bit_depth = 10;
  color.full_range = 1;
  color.chroma_siting = 3;
  const std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(6, 4, color);
  REQUIRE(frame != nullptr);
  frame->picture.id = ovt::fb::FrameId(7, 3);
  frame->picture.crop = ovt::fb::Rect(0, 0, 6, 2);
  for (std::uint32_t y = 0; y < 4; ++y) {
    for (std::uint32_t x = 0; x < 6; ++x) {
      frame->set(0, x, y, (100 * y) + x);
    }
  }
  frame->set(1, 2, 0, 1000);

  const ovt_Picture view = ovt::app::picture_view_of(*frame);
  CHECK(view.struct_size == sizeof(ovt_Picture));
  CHECK(view.chroma_format == 1);
  CHECK(view.color.bit_depth == 10);
  CHECK(view.id.decode_index == 7);
  CHECK(view.id.display_index == 3);
  CHECK(view.crop_w == 6);
  CHECK(view.crop_h == 2);
  CHECK(view.planes[0].data == frame->planes[0].data());
  CHECK(view.planes[0].width == 6);
  CHECK(view.planes[0].stride_bytes == 12);
  CHECK(view.planes[0].bit_depth == 10);
  CHECK(view.planes[0].sample_bytes == 2);
  CHECK(view.planes[1].width == 3);
  CHECK(view.planes[2].plane == 2);
  CHECK(view.opaque == nullptr);

  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QByteArray pgm = dir.filePath(QStringLiteral("y.pgm")).toLocal8Bit();
  REQUIRE(ovt_picture_export_plane(&view, 0, "pgm", pgm.constData()) == OVT_OK);
  QFile f(QString::fromLocal8Bit(pgm));
  REQUIRE(f.open(QIODevice::ReadOnly));
  const QByteArray bytes = f.readAll();
  const QByteArray header("P5\n6 2\n1023\n");
  REQUIRE(bytes.size() == header.size() + 24);  // 6 x 2 samples, 2 bytes each
  CHECK(bytes.startsWith(header));
  // Sample (5, 1) = 105, big-endian 00 69, the last word of the cropped plane.
  CHECK(static_cast<std::uint8_t>(bytes.at(bytes.size() - 2)) == 0);
  CHECK(static_cast<std::uint8_t>(bytes.at(bytes.size() - 1)) == 105);

  const QByteArray y4m = dir.filePath(QStringLiteral("f.y4m")).toLocal8Bit();
  REQUIRE(ovt_picture_export_plane(&view, -1, "y4m", y4m.constData()) == OVT_OK);
  QFile g(QString::fromLocal8Bit(y4m));
  REQUIRE(g.open(QIODevice::ReadOnly));
  CHECK(g.readAll().startsWith("YUV4MPEG2 W6 H2 F25:1 Ip A0:0 C420p10 XCOLORRANGE=FULL XCSITING=TOPLEFT\nFRAME\n"));
}

namespace {

// The PictureHost end the feed calls by name when its stream changes, recording the order against the pictures the
// sink receives.
class SourceLog : public QObject {
  Q_OBJECT

 public:
  std::vector<std::string> events;
  Q_INVOKABLE void beginPictureSource() { events.emplace_back("begin"); }
};

}  // namespace

// D on #1661: Switch File with two files open. The feed tells its host that another file's pictures follow before the
// new file's first picture (or none) is handed over, so the host refuses a Frame as PNG on the old picture still shown
// (test_picture_host.cpp: nothing is written once beginPictureSource() has been called).
TEST_CASE("PictureDecodeFeed: Switch File begins the host's new picture source before its first picture",
          "[fast][gui][picture]") {
  const QString a = fixture("hevc.mp4");
  const QString b = fixture("h264.mp4");
  if (oracle_md5(a, 0).isEmpty() || oracle_md5(b, 0).isEmpty()) {
    SKIP("this build has no playback decoder for H.264 or H.265");
  }
  const QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  ovt::app::AnalysisHost analysis{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions(ovt::app::coreStreamApi());
  sessions.bind(&project, &jobs, &analysis, &selection);
  ovt::app::PictureController controller;
  controller.set_selection(&selection);

  SourceLog host;
  PictureDecodeFeed feed;
  feed.setSink([&](const std::shared_ptr<const PictureFrame>& frame) {
    host.events.emplace_back(frame == nullptr ? "none" : "picture");
  });
  feed.set_host(&host);
  feed.set_controller(&controller);
  feed.set_jobs(&jobs);
  feed.set_sessions(&sessions);

  project.openFile(a);
  REQUIRE(spin_until([&] { return !host.events.empty() && host.events.back() == "picture" && !feed.loading(); }, 20s));
  CHECK(host.events.front() == "begin");
  project.openAs(b, ovt::app::Project::Reference);
  const QString first = project.files().at(0).id;
  const QString second = project.files().at(1).id;
  REQUIRE(spin_until([&] { return sessions.session(second) != nullptr && !feed.loading(); }, 20s));

  for (const QString& id : {second, first}) {
    REQUIRE(spin_until([&] { return !feed.loading(); }, 20s));
    host.events.clear();
    project.setActiveFile(id);
    REQUIRE(spin_until([&] { return sessions.activeSession() == sessions.session(id); }, 20s));
    // The switch itself: the feed's stream changes at once, the new first picture comes from a decode job.
    REQUIRE(
        spin_until([&] { return !host.events.empty() && host.events.back() == "picture" && !feed.loading(); }, 20s));
    std::string seen;
    for (const std::string& e : host.events) {
      seen += e + " ";
    }
    INFO("events after the switch: " << seen);
    REQUIRE(host.events.size() >= 2);
    // "begin none begin picture" today: the active session is briefly none during the switch. What matters is that
    // the host hears of the new source before any of its pictures: no picture comes before the last "begin".
    CHECK(host.events.front() == "begin");
    const auto last_begin = std::ranges::find(host.events.rbegin(), host.events.rend(), std::string("begin"));
    REQUIRE(last_begin != host.events.rend());
    CHECK(std::count(host.events.begin(), last_begin.base(), std::string("picture")) == 0);
  }
  project.closeAll();
}

#include "test_picture_decode_feed.moc"
