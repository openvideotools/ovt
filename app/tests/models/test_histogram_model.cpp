// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HistogramModel (WI-1.471, FR-PLN-006). The acceptance tests open an in-tree file through the application's chain
// (Project -> StreamSessions -> Selection -> PictureDecodeFeed), feed the decoded pictures to the model exactly as the
// PictureHost would, and compare every bin with an independent count over ovt_decoder_frame()'s planes. The PictureHost
// end (the model reading the item's picture, zoom, pan and pixel size) is tested in ovt_tests_app_picture.

#include <catch2/catch_test_macros.hpp>

#include <QObject>
#include <QProcess>
#include <QRect>
#include <QSize>
#include <QStringList>
#include <QTemporaryDir>
#include <QVariantList>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "models/analysis_host.h"
#include "models/histogram_model.h"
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
using ovt::app::HistogramModel;
using ovt::app::PictureFrame;
using ovt::app::testing::spin_until;

// FR-PLN-006: "updated within 100 ms after a pan/zoom or frame change".
constexpr double kBudgetMs = 100.0;

// A build with the HEVC plugin (OVT_BUILD_PLUGIN_DE265) must decode the H.265 fixtures: the acceptance tests fail there
// rather than pass by skipping. Other builds skip.
void no_h265_decoder() {
#if defined(OVT_TEST_EXPECT_H265_DECODER)
  FAIL("this build has OVT_BUILD_PLUGIN_DE265 but ovt_decoder_open() has no playback decoder for H.265");
#else
  SKIP("this build has no playback decoder for H.265");
#endif
}

QString fixture(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromLatin1(name);
}

// The oracle: a picture from its own ovt_Stream and decoder, and bins counted straight from its planes.
struct Oracle {
  explicit Oracle(const QString& path, int display_index) {
    REQUIRE(ovt_file_open(path.toUtf8().constData(), &file) == OVT_OK);
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    ovt_buffer_free(&index);
    const ovt_status opened = ovt_decoder_open(stream, 1, &decoder);
    if (opened == OVT_E_UNSUPPORTED) {
      return;
    }
    REQUIRE(opened == OVT_OK);
    REQUIRE(ovt_decoder_frame(decoder, display_index, &picture) == OVT_OK);
    REQUIRE(picture != nullptr);
  }
  ~Oracle() {
    ovt_picture_release(picture);
    ovt_decoder_close(decoder);
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
  }
  Oracle(const Oracle&) = delete;
  Oracle& operator=(const Oracle&) = delete;
  Oracle(Oracle&&) = delete;
  Oracle& operator=(Oracle&&) = delete;

  // Counts of `plane` over the plane-grid rectangle `r` (one bin per code value of the plane's bit depth).
  [[nodiscard]] std::vector<std::uint32_t> counts(int plane, const QRect& r) const {
    const ovt_PlaneView& p = picture->planes[plane];
    std::vector<std::uint32_t> out(std::size_t{1} << p.bit_depth, 0);
    const std::span<const std::uint8_t> bytes(p.data, static_cast<std::size_t>(p.stride_bytes) * p.height);
    for (int y = r.top(); y <= r.bottom(); ++y) {
      for (int x = r.left(); x <= r.right(); ++x) {
        const std::size_t at =
            (static_cast<std::size_t>(y) * p.stride_bytes) + (static_cast<std::size_t>(x) * p.sample_bytes);
        const std::uint32_t code =
            p.sample_bytes == 1 ? bytes[at] : (bytes[at] | (static_cast<std::uint32_t>(bytes[at + 1]) << 8U));
        ++out.at(code);
      }
    }
    return out;
  }
  [[nodiscard]] QRect crop() const { return {picture->crop_x, picture->crop_y, picture->crop_w, picture->crop_h}; }

  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Decoder* decoder = nullptr;
  ovt_Picture* picture = nullptr;
};

// The application chain over a real file: the decoded pictures go to the HistogramModel, as PictureHost hands them on.
struct App {
  App() {
    sessions.bind(&project, &jobs, &analysis, &selection);
    controller.set_selection(&selection);
    feed.setSink([this](std::shared_ptr<const PictureFrame> frame) { histogram.set_frame(std::move(frame)); });
    feed.set_controller(&controller);
    feed.set_jobs(&jobs);
    feed.set_sessions(&sessions);
  }
  // The decode index of display slot `display`, as the Timeline sets it.
  [[nodiscard]] int decode_index_of(int display) const {
    const auto* frames = sessions.activeSession()->index()->index().frames();
    REQUIRE(frames != nullptr);
    for (flatbuffers::uoffset_t d = 0; d < frames->size(); ++d) {
      if (frames->Get(d)->id()->display_index() == display) {
        return static_cast<int>(d);
      }
    }
    return -1;
  }

  QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost analysis{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions{ovt::app::coreStreamApi()};
  ovt::app::PictureController controller;
  ovt::app::PictureDecodeFeed feed;
  HistogramModel histogram;
};

bool equal_counts(const HistogramModel& model, const std::vector<std::uint32_t>& want) {
  return model.counts() == want;
}

}  // namespace

// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471 AT1: an opened file's picture at fit counts every sample of the crop per code value",
          "[fast][gui][histogram]") {
  const QString path = fixture("hevc.mp4");
  const Oracle oracle(path, 0);
  if (oracle.picture == nullptr) {
    no_h265_decoder();
  }
  App app;
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 0);  // fit, plane mode YUV
  app.project.openFile(path);
  REQUIRE(spin_until([&] { return app.histogram.valid() && app.histogram.display_index() == 0; }, 10s));

  const QRect crop = oracle.crop();
  const unsigned bd = oracle.picture->planes[0].bit_depth;
  CHECK(app.histogram.plane() == 0);
  CHECK(app.histogram.bit_depth() == static_cast<int>(bd));
  CHECK(app.histogram.bin_count() == (1 << bd));
  CHECK(app.histogram.luma_region() == crop);
  CHECK(app.histogram.samples() == static_cast<double>(crop.width()) * crop.height());
  CHECK(equal_counts(app.histogram, oracle.counts(0, crop)));
  // The markers of the picture's range (#1369: its effective range).
  const bool full = oracle.picture->color.full_range != 0;
  CHECK(app.histogram.full_range() == full);
  CHECK(app.histogram.range_low() == (full ? 0 : 16 << (bd - 8)));
  CHECK(app.histogram.range_high() == (full ? (1 << bd) - 1 : 235 << (bd - 8)));
  CHECK(app.histogram.latency_ms() <= kBudgetMs);
  app.project.closeAll();
  REQUIRE(spin_until([&] { return !app.histogram.valid(); }, 5s));
  CHECK(app.histogram.status() == QStringLiteral("No picture"));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471 AT2: a pan or zoom recounts the visible region within 100 ms", "[fast][gui][histogram]") {
  const QString path = fixture("hevc.mp4");
  const Oracle oracle(path, 0);
  if (oracle.picture == nullptr) {
    no_h265_decoder();
  }
  App app;
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 0);
  app.project.openFile(path);
  REQUIRE(spin_until([&] { return app.histogram.valid() && app.histogram.display_index() == 0; }, 10s));
  const QRect crop = oracle.crop();
  const QPoint c = crop.center();

  // Zoom 2 about the crop's centre in a 32 x 24 device-pixel viewport: 16 x 12 samples.
  int revision = app.histogram.revision();
  app.histogram.set_view(2.0, c.x(), c.y(), true, QSize(32, 24), 1);
  REQUIRE(spin_until([&] { return app.histogram.revision() > revision; }, 1s));
  const QRect zoomed(c.x() - 8, c.y() - 6, 16, 12);
  CHECK(app.histogram.luma_region() == zoomed);
  CHECK(app.histogram.samples() == 16.0 * 12.0);
  CHECK(equal_counts(app.histogram, oracle.counts(0, zoomed)));
  CHECK(app.histogram.latency_ms() <= kBudgetMs);

  // A wheel burst (three changes in one turn) counts once, for the last view.
  revision = app.histogram.revision();
  app.histogram.set_view(2.0, c.x() + 2, c.y(), true, QSize(32, 24), 1);
  app.histogram.set_view(2.0, c.x() + 4, c.y(), true, QSize(32, 24), 1);
  app.histogram.set_view(2.0, c.x() + 6, c.y() - 2, true, QSize(32, 24), 1);
  REQUIRE(spin_until([&] { return app.histogram.revision() > revision; }, 1s));
  CHECK(app.histogram.revision() == revision + 1);
  const QRect panned = zoomed.translated(6, -2);
  CHECK(app.histogram.luma_region() == panned);
  CHECK(equal_counts(app.histogram, oracle.counts(0, panned)));
  CHECK(app.histogram.latency_ms() <= kBudgetMs);

  // Panned off the picture: nothing counted, and the panel says why.
  app.histogram.set_view(2.0, crop.right() + 1000.0, c.y(), true, QSize(32, 24), 1);
  app.histogram.refresh_now();
  CHECK_FALSE(app.histogram.valid());
  CHECK(app.histogram.status() == QStringLiteral("No part of the picture is visible"));
  app.project.closeAll();
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471 AT3: a frame change recounts the new frame within 100 ms", "[fast][gui][histogram]") {
  const QString path = fixture("hevc.mp4");
  constexpr int kTarget = 5;
  const Oracle oracle(path, kTarget);
  if (oracle.picture == nullptr) {
    no_h265_decoder();
  }
  App app;
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 0);
  app.project.openFile(path);
  REQUIRE(spin_until([&] { return app.histogram.valid() && app.histogram.display_index() == 0; }, 10s));

  ovt::app::FrameId frame;
  frame.decode_index = app.decode_index_of(kTarget);
  REQUIRE(frame.decode_index >= 0);
  app.selection.setFrame(frame, QStringLiteral("timeline"));
  REQUIRE(spin_until([&] { return app.histogram.display_index() == kTarget; }, 10s));
  CHECK(equal_counts(app.histogram, oracle.counts(0, oracle.crop())));
  // The budget runs from the picture's arrival (the decode itself is WI-1.468's loading state).
  CHECK(app.histogram.latency_ms() <= kBudgetMs);
  app.project.closeAll();
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471 AT4: the plane follows the Picture's plane selector, chroma with the chroma markers",
          "[fast][gui][histogram]") {
  const QString path = fixture("hevc.mp4");
  const Oracle oracle(path, 0);
  if (oracle.picture == nullptr) {
    no_h265_decoder();
  }
  REQUIRE(oracle.picture->chroma_format == 1);  // the fixture is 4:2:0
  App app;
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 0);
  app.project.openFile(path);
  REQUIRE(spin_until([&] { return app.histogram.valid() && app.histogram.display_index() == 0; }, 10s));
  const QRect crop = oracle.crop();
  const unsigned bd = oracle.picture->planes[1].bit_depth;
  const bool full = oracle.picture->color.full_range != 0;
  // The chroma samples that cover the crop: [floor(x0/2), ceil(x1/2)) in each axis.
  const QRect chroma(QPoint(crop.left() / 2, crop.top() / 2),
                     QPoint(((crop.right() + 1 + 1) / 2) - 1, ((crop.bottom() + 1 + 1) / 2) - 1));

  for (const auto& [mode, plane] : {std::pair{2, 1}, std::pair{3, 2}, std::pair{4, 0}, std::pair{1, 0}}) {
    INFO("plane mode " << mode);
    app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), mode);
    app.histogram.refresh_now();
    REQUIRE(app.histogram.valid());
    CHECK(app.histogram.plane() == plane);
    if (plane > 0) {
      CHECK(app.histogram.plane_region() == chroma);
      CHECK(equal_counts(app.histogram, oracle.counts(plane, chroma)));
      CHECK(app.histogram.range_high() == (full ? (1 << bd) - 1 : 240 << (bd - 8)));
    } else {
      CHECK(app.histogram.range_high() == (full ? (1 << bd) - 1 : 235 << (bd - 8)));
    }
  }
  // A pinned plane ignores the selector.
  app.histogram.set_plane_choice(2);
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 1);
  app.histogram.refresh_now();
  CHECK(app.histogram.plane() == 2);
  app.project.closeAll();
}

// FR-PLN-006's own test (#1369, H1): a 10-bit picture at fit, the full (cropped) frame, every one of the 1024 Y bins
// equal to `ovt dump --histogram y` of the same frame, run with the built `ovt` (the CLI's histogram code).
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471 AT5: a 10-bit frame's Y bins at fit equal ovt dump --histogram y", "[fast][gui][histogram]") {
#if !defined(OVT_TEST_CLI_EXE)
  SKIP("this build has no `ovt` CLI (OVT_BUILD_CLI=OFF)");
#else
  const QString path = QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/hdr/hdr_pq.mp4");
  const Oracle oracle(path, 0);
  if (oracle.picture == nullptr) {
    no_h265_decoder();
  }
  REQUIRE(oracle.picture->planes[0].bit_depth == 10);
  App app;
  app.histogram.set_view(0.0, 0.0, 0.0, true, QSize(640, 360), 0);  // fit, plane mode YUV
  app.project.openFile(path);
  REQUIRE(spin_until([&] { return app.histogram.valid() && app.histogram.display_index() == 0; }, 10s));
  CHECK(app.histogram.plane() == 0);
  CHECK(app.histogram.bit_depth() == 10);
  REQUIRE(app.histogram.bin_count() == 1024);
  CHECK(app.histogram.luma_region() == oracle.crop());

  QProcess cli;
  cli.setProcessChannelMode(QProcess::SeparateChannels);
  cli.start(
      QString::fromUtf8(OVT_TEST_CLI_EXE),
      {QStringLiteral("dump"), path, QStringLiteral("--histogram"), QStringLiteral("y"), QStringLiteral("--frames"),
       QStringLiteral("0"), QStringLiteral("-f"), QStringLiteral("text"), QStringLiteral("--no-cache")});
  REQUIRE(cli.waitForFinished(60000));
  INFO("ovt stderr: " << cli.readAllStandardError().toStdString());
  REQUIRE(cli.exitStatus() == QProcess::NormalExit);
  REQUIRE(cli.exitCode() == 0);
  // The text form: one line "<display_index>,y,<bin 0>,...,<bin 1023>".
  const QStringList fields = QString::fromUtf8(cli.readAllStandardOutput()).trimmed().split(QLatin1Char(','));
  REQUIRE(fields.size() == 2 + 1024);
  CHECK(fields.at(0) == QStringLiteral("0"));
  CHECK(fields.at(1) == QStringLiteral("y"));
  std::vector<std::uint32_t> want;
  want.reserve(1024);
  for (qsizetype i = 2; i < fields.size(); ++i) {
    bool ok = false;
    want.push_back(fields.at(i).toUInt(&ok));
    REQUIRE(ok);
  }
  CHECK(equal_counts(app.histogram, want));
  app.project.closeAll();
#endif
}

TEST_CASE("WI-1.471: bins per bit depth, columns and the inactive panel", "[fast][gui][histogram]") {
  ovt::app::testing::qt_app();
  ovt_ColorDescription color{};
  color.bit_depth = 10;
  color.chroma_format = 0;  // 4:0:0
  std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(8, 4, color);
  REQUIRE(frame != nullptr);
  for (std::uint32_t x = 0; x < 8; ++x) {
    for (std::uint32_t y = 0; y < 4; ++y) {
      frame->set(0, x, y, x < 4 ? 64 : 940);
    }
  }
  frame->set(0, 0, 0, 1023);
  HistogramModel model;
  model.set_frame(frame);
  model.set_view(1.0, 4.0, 2.0, true, QSize(8, 4), 0);
  model.refresh_now();
  REQUIRE(model.valid());
  CHECK(model.bin_count() == 1024);
  CHECK(model.count(64) == 15.0);
  CHECK(model.count(940) == 16.0);
  CHECK(model.count(1023) == 1.0);
  CHECK(model.count(-1) == 0.0);
  CHECK(model.count(1024) == 0.0);
  CHECK(model.peak() == 16.0);
  CHECK(model.range_low() == 64);
  CHECK(model.range_high() == 940);

  // Four columns of 256 codes each: the largest bin of each, over the peak.
  const QVariantList linear = model.columns(4, false);
  REQUIRE(linear.size() == 4);
  CHECK(linear.at(0).toDouble() == 15.0 / 16.0);
  CHECK(linear.at(1).toDouble() == 0.0);
  CHECK(linear.at(3).toDouble() == 1.0);
  CHECK(model.columns(0, false).isEmpty());

  // 4:0:0 has no chroma plane to show.
  model.set_plane_choice(1);
  model.refresh_now();
  CHECK_FALSE(model.valid());
  CHECK(model.status() == QStringLiteral("This picture has no chroma planes (4:0:0)"));

  // Hidden: nothing is counted until the panel shows again.
  model.set_plane_choice(-1);
  model.refresh_now();
  const int revision = model.revision();
  model.set_active(false);
  model.set_view(2.0, 4.0, 2.0, true, QSize(8, 4), 0);
  REQUIRE_FALSE(spin_until([&] { return model.revision() != revision; }, 50ms));
  model.set_active(true);
  REQUIRE(spin_until([&] { return model.revision() != revision; }, 1s));
  CHECK(model.luma_region() == QRect(2, 1, 4, 2));
}
