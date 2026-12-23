// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.405 acceptance tests (chapter 10 §10.11): PictureHost in a QQuickWindow rendered through QQuickRenderControl
// into a texture this test reads back, on the RHI backend OVT Studio uses (Vulkan on Linux, so the
// Interop::VulkanSharedDevice row of §10.2.2; Metal on macOS, the Interop::MetalTexture row).
//
//   1. The item showing frame 0 of sdr709_ramp.mp4 matches the libplacebo download of the same picture rendered by a
//      separate VideoSurface (what SdrPng8 writes), with at most 0.1 % of the pixels different.
//   2. Resizing the item calls VideoSurface::resize() once per new size, and no frame captured after a resize shows
//      only the background.
//
// SPEC-ASSUMPTION(#510): the decoder of the playback path (ovt_decoder_next, WI-2.171) is not in the tree yet, so
// frame 0 is built from tests/corpora/patterns/sdr709_ramp.expected.json (the pattern is encoded losslessly, so the
// decoded frame equals its definition), and export_png(SdrPng8) (§10.8) is not implemented yet, so the reference is
// download_output() of an Interop::None surface, which is the image SdrPng8 encodes.
//
// Linux needs an X display for Qt's Vulkan instance (the offscreen platform has none): CTest runs this binary under
// xvfb-run; without a display the tests skip. macOS uses the offscreen platform (Metal needs no window).

#include <catch2/catch_test_macros.hpp>

#include <rhi/qrhi.h>

#if QT_CONFIG(vulkan)
#include <QVersionNumber>
#include <QVulkanInstance>
#endif
#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QRect>
#include <QSGRendererInterface>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QVariantList>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "models/histogram_model.h"
#include "ovt/render/video_surface.h"
#include "picture_frame.h"
#include "picture_host.h"
#include "surface/output_download.h"

namespace {

using ovt::app::PictureFrame;
using ovt::app::PictureHost;

// Creates the application once, on the platform this test needs. nullptr (the caller skips) when Linux has no display.
// The application is never destroyed: tearing it down in the static destructors at exit, after Qt's own globals,
// crashes in ~QGuiApplication.
QGuiApplication* app_or_null() {
  static QGuiApplication* app = nullptr;
  static bool tried = false;
  if (!tried) {
    tried = true;
    qputenv("QT_SCALE_FACTOR", "1");
#if defined(__APPLE__)
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
      qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    // The offscreen platform lacks the RhiBasedRendering capability, so Qt Quick would pick the software adaptation,
    // which QQuickRhiItem cannot use; "rhi" asks for the default (QRhi) adaptation explicitly.
    QQuickWindow::setSceneGraphBackend(QStringLiteral("rhi"));
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Metal);
#else
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
      if (qEnvironmentVariableIsEmpty("DISPLAY")) {
        return nullptr;
      }
      qputenv("QT_QPA_PLATFORM", "xcb");
    }
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
#endif
    static int argc = 1;
    static std::array<char, 22> name{"ovt_tests_app_picture"};
    static std::array<char*, 2> argv{name.data(), nullptr};
    app = new QGuiApplication(argc, argv.data());  // NOLINT(cppcoreguidelines-owning-memory): lives until exit
  }
  return app;
}

// Frame 0 of sdr709_ramp.mp4 (corpus id syn_pat_sdr709_ramp), from its expected.json: 10-bit 4:2:0 limited BT.709,
// luma code(x) = round(876 * x / (width - 1) + 64) on every row, Cb = Cr = 512.
std::shared_ptr<PictureFrame> sdr709_ramp_frame0() {
  QFile f(QStringLiteral(OVT_PATTERNS_DIR "/sdr709_ramp.expected.json"));
  REQUIRE(f.open(QIODevice::ReadOnly));
  const QJsonObject exp = QJsonDocument::fromJson(f.readAll()).object();
  REQUIRE(exp.value(QStringLiteral("range")).toString() == QStringLiteral("limited"));
  REQUIRE(exp.value(QStringLiteral("ramp_rule"))
              .toString()
              .startsWith(QStringLiteral("code(x) = round(876 * x / 1919 + 64)")));
  const auto width = static_cast<std::uint32_t>(exp.value(QStringLiteral("width")).toInt());
  const auto height = static_cast<std::uint32_t>(exp.value(QStringLiteral("height")).toInt());
  ovt_ColorDescription color{};
  color.bit_depth = static_cast<std::uint8_t>(exp.value(QStringLiteral("bit_depth")).toInt());
  color.chroma_format = 1;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  color.full_range = 0;
  color.chroma_siting = 1;
  auto frame = ovt::app::make_picture_frame(width, height, color);
  REQUIRE(frame != nullptr);
  const auto first = static_cast<std::uint32_t>(exp.value(QStringLiteral("ramp_first_code")).toInt());
  const auto last = static_cast<std::uint32_t>(exp.value(QStringLiteral("ramp_last_code")).toInt());
  for (std::uint32_t x = 0; x < width; ++x) {
    const auto code = static_cast<std::uint32_t>(
        std::lround((static_cast<double>(last - first) * x / static_cast<double>(width - 1)) + first));
    for (std::uint32_t y = 0; y < height; ++y) {
      frame->set(0, x, y, code);
    }
  }
  for (std::size_t plane = 1; plane < 3; ++plane) {
    const ovt::render::PlaneData& p = frame->picture.planes[plane];
    for (std::uint32_t y = 0; y < p.height; ++y) {
      for (std::uint32_t x = 0; x < p.width; ++x) {
        frame->set(plane, x, y, 512);
      }
    }
  }
  return frame;
}

#if QT_CONFIG(vulkan)
// A render-controlled window has no QVulkanInstance of its own (Qt's default one is for on-screen windows). Like Qt's
// default instance it asks for the newest API up to 1.3, so libplacebo gets the Vulkan 1.2 it needs (§10.2.2).
QVulkanInstance* vulkan_instance() {
  static QVulkanInstance inst;
  static const bool ok = [] {
    const QVersionNumber supported = inst.supportedApiVersion();
    inst.setApiVersion(supported >= QVersionNumber(1, 3) ? QVersionNumber(1, 3) : supported);
    return inst.create();
  }();
  return ok ? &inst : nullptr;
}
#endif

// A QQuickWindow whose content (one PictureHost filling it) renders into a texture through QQuickRenderControl.
class Harness {
 public:
  Harness() = default;
  Harness(const Harness&) = delete;
  Harness& operator=(const Harness&) = delete;
  Harness(Harness&&) = delete;
  Harness& operator=(Harness&&) = delete;
  ~Harness() {
    // The item (and its renderer) go with the window, before the render target and the QRhi.
    window_.reset();
    rp_.reset();
    rt_.reset();
    tex_.reset();
  }

  // "" on success, else why not.
  std::string init(QSize size) {
    window_ = std::make_unique<QQuickWindow>(&control_);
#if QT_CONFIG(vulkan)
    if (QQuickWindow::graphicsApi() == QSGRendererInterface::Vulkan) {
      QVulkanInstance* inst = vulkan_instance();
      if (inst == nullptr) {
        return "QVulkanInstance::create failed";
      }
      window_->setVulkanInstance(inst);
    }
#endif
    window_->setColor(QColor(0x00, 0xFF, 0x00));  // where the item draws nothing
    if (!control_.initialize()) {
      return "QQuickRenderControl::initialize failed (no RHI device)";
    }
    rhi_ = control_.rhi();
    host_ = new PictureHost(window_->contentItem());  // owned by the content item
    resize(size);
    return "";
  }

  void resize(QSize size) {
    rp_.reset();
    rt_.reset();
    tex_.reset(
        rhi_->newTexture(QRhiTexture::RGBA8, size, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
    REQUIRE(tex_->create());
    rt_.reset(rhi_->newTextureRenderTarget({QRhiColorAttachment(tex_.get())}));
    rp_.reset(rt_->newCompatibleRenderPassDescriptor());
    rt_->setRenderPassDescriptor(rp_.get());
    REQUIRE(rt_->create());
    window_->setRenderTarget(QQuickRenderTarget::fromRhiRenderTarget(rt_.get()));
    window_->setGeometry(0, 0, size.width(), size.height());
    window_->contentItem()->setSize(size);
    host_->setSize(size);
    size_ = size;
  }

  // Renders one frame and returns its RGBA8 pixels, top row first.
  std::vector<std::uint8_t> frame() {
    QCoreApplication::processEvents();
    control_.polishItems();
    control_.beginFrame();
    control_.sync();
    control_.render();
    QRhiReadbackResult result;
    QRhiResourceUpdateBatch* rub = rhi_->nextResourceUpdateBatch();
    rub->readBackTexture(QRhiReadbackDescription(tex_.get()), &result);
    control_.commandBuffer()->resourceUpdate(rub);
    control_.endFrame();  // an offscreen frame: waits for the GPU, so the readback is complete
    QCoreApplication::processEvents();
    REQUIRE(result.pixelSize == size_);
    return {result.data.cbegin(), result.data.cend()};
  }

  [[nodiscard]] PictureHost& host() const { return *host_; }

 private:
  QQuickRenderControl control_;
  std::unique_ptr<QQuickWindow> window_;
  QRhi* rhi_ = nullptr;
  PictureHost* host_ = nullptr;
  std::unique_ptr<QRhiTexture> tex_;
  std::unique_ptr<QRhiTextureRenderTarget> rt_;
  std::unique_ptr<QRhiRenderPassDescriptor> rp_;
  QSize size_;
};

QString expected_interop() {
#if defined(__APPLE__)
  return QStringLiteral("metal-texture");
#else
  return QStringLiteral("vulkan-shared-device");
#endif
}

// The libplacebo download of `frame` rendered 1:1 by an Interop::None surface of w x h (fit = zoom 1 when the sizes
// are equal, centred).
std::vector<std::uint8_t> reference_pixels(const PictureFrame& frame, int w, int h) {
  auto surface = ovt::render::VideoSurface::create("reference");
  ovt::render::DisplayTarget target;
  target.width = w;
  target.height = h;
  REQUIRE(surface->init(target));
  surface->set_frame(frame.picture);
  ovt::render::ViewState view;
  view.zoom = 1.0;
  view.pan_x = w / 2.0;
  view.pan_y = h / 2.0;
  surface->render(view);
  INFO(surface->last_error());
  ovt::render::detail::OutputPixels px;
  REQUIRE(ovt::render::detail::download_output(*surface, px));
  REQUIRE(px.texel_bytes == 4);
  return px.bytes;
}

// Pixels whose R, G or B differs by more than 1 (the ±1 per channel of the render PNG goldens,
// render/tests/png_golden.h): the two surfaces dither independently (ViewState::dither is on, as in the app), which
// moves single code values. The window's alpha channel is the scene graph's, not the picture's, so it is not compared.
std::size_t differing_pixels(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
  REQUIRE(a.size() == b.size());
  std::size_t n = 0;
  for (std::size_t i = 0; i + 3 < a.size(); i += 4) {
    for (std::size_t c = 0; c < 3; ++c) {
      if (std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])) > 1) {
        ++n;
        break;
      }
    }
  }
  return n;
}

// Pixels that are not part of a grey picture: the item's background (magenta in the resize test) or the window's
// clear colour (green), which shows where the item drew nothing.
std::size_t background_pixels(const std::vector<std::uint8_t>& px) {
  std::size_t n = 0;
  for (std::size_t i = 0; i + 3 < px.size(); i += 4) {
    const bool magenta = px[i] == 0xFF && px[i + 1] == 0x00 && px[i + 2] == 0xFF;
    const bool green = px[i] == 0x00 && px[i + 1] == 0xFF && px[i + 2] == 0x00;
    if (magenta || green) {
      ++n;
    }
  }
  return n;
}

}  // namespace

// Catch2's REQUIRE/CHECK/INFO expand to branches; the test's own control flow is a short loop at most.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("picture_host_matches_sdr_png8_of_frame_0", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const std::shared_ptr<PictureFrame> frame = sdr709_ramp_frame0();
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  Harness harness;
  const std::string why = harness.init(QSize(w, h));
  REQUIRE(why.empty());
  harness.host().set_picture(frame);
  std::vector<std::uint8_t> shown = harness.frame();
  harness.host().update();  // the stats reach the item in the next synchronize()
  shown = harness.frame();
  INFO("interop " << harness.host().interop().toStdString() << ", error '" << harness.host().last_error().toStdString()
                  << "'");
  REQUIRE(harness.host().last_error().isEmpty());
  REQUIRE(harness.host().interop() == expected_interop());
  REQUIRE(harness.host().frames_rendered() >= 1);

  const std::vector<std::uint8_t> reference = reference_pixels(*frame, w, h);
  const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  const std::size_t differ = differing_pixels(shown, reference);
  INFO(differ << " of " << total << " pixels differ");
  CHECK(differ * 1000 <= total);  // <= 0.1 %
  // Not trivially equal: the ramp runs from black (code 64) on the left to white (code 940) on the right.
  const std::size_t mid = (static_cast<std::size_t>(h / 2) * static_cast<std::size_t>(w)) * 4;
  CHECK(shown[mid] <= 1);
  CHECK(shown[mid + (static_cast<std::size_t>(w - 1) * 4)] >= 254);
}

// Catch2's REQUIRE/CHECK/INFO expand to branches; the test's own control flow is a short loop at most.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("picture_host_resize_once_per_size_without_flicker", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const std::shared_ptr<PictureFrame> frame = sdr709_ramp_frame0();
  Harness harness;
  REQUIRE(harness.init(QSize(640, 360)).empty());
  harness.host().set_background_color(QColor(0xFF, 0x00, 0xFF));  // never part of the grey ramp
  harness.host().set_picture(frame);
  for (int i = 0; i < 3; ++i) {
    static_cast<void>(harness.frame());
  }
  REQUIRE(harness.host().last_error().isEmpty());
  CHECK(harness.host().surface_resizes() == 0);  // created at its first size, never resized

  // 16:9 sizes: the fitted ramp covers the item (up to a rounded edge column or row), so a frame that is mostly
  // background or window colour is a flicker frame.
  const std::array<QSize, 4> sizes{QSize(800, 450), QSize(1024, 576), QSize(800, 450), QSize(960, 540)};
  int expected_resizes = 0;
  for (const QSize& size : sizes) {
    harness.resize(size);
    ++expected_resizes;
    for (int i = 0; i < 3; ++i) {
      const std::vector<std::uint8_t> px = harness.frame();
      INFO("size " << size.width() << "x" << size.height() << ", frame " << i);
      const std::size_t total = static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height());
      CHECK(background_pixels(px) * 100 < total);
    }
    INFO("size " << size.width() << "x" << size.height());
    CHECK(harness.host().surface_resizes() == expected_resizes);  // once per size, not once per frame
    CHECK(harness.host().stats().surface_width == size.width());
    CHECK(harness.host().stats().surface_height == size.height());
  }
  CHECK(harness.host().last_error().isEmpty());
}

// WI-1.463b acceptance test 1 (chapter 11 §11.10): the HDR monitor window's PictureHost follows the main window's
// (PictureHost.follow, bound in PictureView.qml), so a step in the main window (a new picture in its host, put there
// by the decode feed of WI-1.468) shows in the monitor window on the monitor's next frame. Both
// windows render through their own RHI here, as two windows on two displays would. The real-file run is recorded in
// docs/acceptance/wi/WI-1.463b.md.
// Catch2's REQUIRE/CHECK/INFO expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.463b AT1: the HDR monitor window's host follows the main window's picture within one frame",
          "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const std::shared_ptr<PictureFrame> frame0 = sdr709_ramp_frame0();
  // "Frame 1": the ramp mirrored, black on the right, so the step is visible at both ends of a row.
  std::shared_ptr<PictureFrame> frame1 =
      ovt::app::make_picture_frame(frame0->picture.coded_width, frame0->picture.coded_height, frame0->picture.color);
  REQUIRE(frame1 != nullptr);
  for (std::size_t plane = 0; plane < 3; ++plane) {  // into the buffers the frame's Picture points at
    REQUIRE(frame1->planes.at(plane).size() == frame0->planes.at(plane).size());
    std::copy(frame0->planes.at(plane).cbegin(), frame0->planes.at(plane).cend(), frame1->planes.at(plane).begin());
  }
  const ovt::render::PlaneData& luma = frame0->picture.planes[0];
  for (std::uint32_t y = 0; y < luma.height; ++y) {
    for (std::uint32_t x = 0; x < luma.width; ++x) {
      const std::size_t at = (static_cast<std::size_t>(y) * luma.stride_bytes) +
                             (static_cast<std::size_t>(luma.width - 1 - x) * luma.sample_bytes);
      const std::vector<std::uint8_t>& src = frame0->planes.at(0);
      frame1->set(0, x, y, static_cast<std::uint32_t>(src.at(at)) | (static_cast<std::uint32_t>(src.at(at + 1)) << 8U));
    }
  }

  // 1:1, so the monitor's frame can be compared with the libplacebo download of the picture (as in the first test).
  const QSize size(static_cast<int>(frame0->picture.coded_width), static_cast<int>(frame0->picture.coded_height));
  Harness main_window;
  Harness monitor_window;
  REQUIRE(main_window.init(size).empty());
  REQUIRE(monitor_window.init(size).empty());
  main_window.host().set_picture(frame0);  // the file is open on frame 0

  // View > HDR monitor window: the new window's host follows the main one and shows frame 0 at once.
  int followed = 0;
  QObject::connect(&monitor_window.host(), &PictureHost::followChanged, [&followed] { ++followed; });
  monitor_window.host().set_follow(&main_window.host());
  CHECK(followed == 1);
  CHECK(monitor_window.host().picture() == frame0);
  static_cast<void>(main_window.frame());
  std::vector<std::uint8_t> shown = monitor_window.frame();
  REQUIRE(monitor_window.host().last_error().isEmpty());
  const std::size_t row = static_cast<std::size_t>(size.height() / 2) * static_cast<std::size_t>(size.width()) * 4;
  const std::size_t last = static_cast<std::size_t>(size.width() - 1) * 4;
  CHECK(shown[row] <= 1);
  CHECK(shown[row + last] >= 254);

  // Step (->) in the main window: its host takes frame 1, and the monitor's very next frame shows it: the same
  // picture object (decoded once), rendered as the reference download of frame 1 up to dithering.
  const int rendered = monitor_window.host().frames_rendered();
  main_window.host().set_picture(frame1);
  CHECK(monitor_window.host().picture() == frame1);
  static_cast<void>(main_window.frame());
  shown = monitor_window.frame();
  monitor_window.host().update();  // the stats reach the item in the next synchronize()
  static_cast<void>(monitor_window.frame());
  CHECK(monitor_window.host().frames_rendered() > rendered);
  CHECK(shown[row] >= 254);
  CHECK(shown[row + last] <= 1);
  const std::size_t total = static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height());
  const std::size_t differ = differing_pixels(shown, reference_pixels(*frame1, size.width(), size.height()));
  INFO(differ << " of " << total << " pixels differ from the reference");
  CHECK(differ * 1000 <= total);

  // The main window's Picture goes away (file closed): the monitor shows nothing rather than a stale frame.
  monitor_window.host().set_follow(nullptr);
  CHECK(monitor_window.host().picture() == nullptr);
  CHECK(followed == 2);
}

// WI-1.456: the Picture panel's read-out and crop come from the frame the host shows, without the GPU.
// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("picture_host_code_values_and_crop", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  ovt_ColorDescription color{};
  color.bit_depth = 10;
  color.chroma_format = 1;  // 4:2:0
  const std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(64, 36, color);
  REQUIRE(frame != nullptr);
  frame->set(0, 13, 7, 700);
  frame->set(1, 6, 3, 300);  // chroma sample covering luma (12..13, 6..7)
  frame->set(2, 6, 3, 1023);
  frame->picture.crop = ovt::fb::Rect(0, 0, 64, 34);
  ovt::app::PictureHost host;
  CHECK(host.codeValues(0, 0).isEmpty());
  CHECK(host.crop().isNull());
  host.set_picture(frame);
  CHECK(host.codeValues(13, 7) == QVariantList{700, 300, 1023});
  CHECK(host.codeValues(12, 6) == QVariantList{0, 300, 1023});
  CHECK(host.codeValues(64, 0).isEmpty());
  CHECK(host.codeValues(-1, 0).isEmpty());
  CHECK(host.crop() == QRect(0, 0, 64, 34));
}

// WI-2.436 (issue #650): the pinned probe and the selection rectangle reach the surface as OverlayConfig.probe_x/y
// and selection_rect, and its overlay passes draw them (§10.5.2 rows 17 and 18) where the QML markers used to be.
// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("picture_host_draws_probe_crosshair_and_selection_rect", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const std::shared_ptr<PictureFrame> frame = sdr709_ramp_frame0();
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  Harness harness;
  REQUIRE(harness.init(QSize(w, h)).empty());  // fit at the picture's size: one device pixel per luma sample
  harness.host().set_dither(false);            // the unmarked pixels are compared exactly
  harness.host().set_picture(frame);
  const auto at = [&](const std::vector<std::uint8_t>& px, int x, int y) {
    const std::size_t i =
        ((static_cast<std::size_t>(y) * static_cast<std::size_t>(w)) + static_cast<std::size_t>(x)) * 4;
    return std::array<int, 3>{px.at(i), px.at(i + 1), px.at(i + 2)};
  };
  const auto is_probe_red = [](const std::array<int, 3>& c) { return c[0] > 240 && c[1] < 90 && c[2] < 80; };
  const auto is_rect_cyan = [](const std::array<int, 3>& c) { return c[0] < 90 && c[1] > 180 && c[2] > 180; };
  const std::vector<std::uint8_t> plain = harness.frame();
  CHECK_FALSE(is_probe_red(at(plain, 100, 900)));

  harness.host().set_probe(QPoint(100, 50));
  harness.host().set_selection_rect(QRect(400, 300, 200, 100));
  static_cast<void>(harness.frame());
  const std::vector<std::uint8_t> marked = harness.frame();
  INFO("error '" << harness.host().last_error().toStdString() << "'");
  REQUIRE(harness.host().last_error().isEmpty());
  CHECK(is_probe_red(at(marked, 100, 900)));             // the vertical line through sample x = 100, down the picture
  CHECK(is_probe_red(at(marked, 1500, 50)));             // the horizontal line through y = 50
  CHECK(is_rect_cyan(at(marked, 400, 350)));             // the rectangle's left border
  CHECK(is_rect_cyan(at(marked, 450, 399)));             // its bottom border
  CHECK(at(marked, 1000, 700) == at(plain, 1000, 700));  // elsewhere the picture is unchanged

  harness.host().set_probe(QPoint(-1, -1));
  harness.host().set_selection_rect(QRect());
  static_cast<void>(harness.frame());
  const std::vector<std::uint8_t> cleared = harness.frame();
  CHECK_FALSE(is_probe_red(at(cleared, 100, 900)));
  CHECK(at(cleared, 400, 350) == at(plain, 400, 350));
}

namespace {

// The chunks of a PNG file as (type, data), in file order; empty when the signature is wrong.
std::vector<std::pair<std::string, QByteArray>> png_chunks(const QByteArray& png) {
  std::vector<std::pair<std::string, QByteArray>> chunks;
  if (!png.startsWith(QByteArray("\x89PNG\r\n\x1a\n", 8))) {
    return chunks;
  }
  qsizetype at = 8;
  while (at + 12 <= png.size()) {
    const auto b = [&](qsizetype i) { return static_cast<std::uint32_t>(static_cast<std::uint8_t>(png.at(i))); };
    const std::uint32_t len = (b(at) << 24U) | (b(at + 1) << 16U) | (b(at + 2) << 8U) | b(at + 3);
    const std::string type = png.mid(at + 4, 4).toStdString();
    chunks.emplace_back(type, png.mid(at + 8, static_cast<qsizetype>(len)));
    at += 12 + static_cast<qsizetype>(len);
  }
  return chunks;
}

}  // namespace

// WI-2.488 acceptance test 1 (chapter 11 §11.10): with an HDR (PQ BT.2020) frame shown, File ▸ Export ▸ Frame as HDR
// PNG (ExportActions → PictureHost::requestPngExport(HdrPng16) → VideoSurface::export_png, chapter 10 §10.8) writes a
// 16-bit RGB PNG whose cICP chunk, before IDAT, is (9, 16, 0, 1). The SdrPng8 export of the same frame carries
// cICP (1, 13, 0, 1).
// Catch2's REQUIRE/CHECK/INFO expand to branches; the test's own control flow is a short loop at most.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-2.488 AT1: Frame as HDR PNG of a PQ frame carries cICP 9,16,0,1", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  ovt_ColorDescription color{};
  color.bit_depth = 10;
  color.chroma_format = 1;
  color.primaries = 9;  // BT.2020
  color.transfer = 16;  // PQ
  color.matrix = 9;     // BT.2020 NCL
  color.full_range = 0;
  color.chroma_siting = 1;
  const std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(64, 32, color);
  REQUIRE(frame != nullptr);
  for (std::size_t plane = 0; plane < 3; ++plane) {
    const ovt::render::PlaneData& p = frame->picture.planes[plane];
    for (std::uint32_t y = 0; y < p.height; ++y) {
      for (std::uint32_t x = 0; x < p.width; ++x) {
        frame->set(plane, x, y, plane == 0 ? 509U + x : 512U);  // around 100 nits, a small ramp
      }
    }
  }
  Harness harness;
  REQUIRE(harness.init(QSize(64, 32)).empty());
  harness.host().set_picture(frame);
  static_cast<void>(harness.frame());
  REQUIRE(harness.host().picture_transfer() == 16);

  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QSignalSpy spy(&harness.host(), &PictureHost::pngExported);
  const QString hdr = dir.filePath(QStringLiteral("hdr.png"));
  const QString sdr = dir.filePath(QStringLiteral("sdr.png"));
  const quint64 hdr_id = harness.host().requestPngExport(hdr, 0);  // HdrPng16
  const quint64 sdr_id = harness.host().requestPngExport(sdr, 1);  // SdrPng8
  REQUIRE(hdr_id != 0);
  REQUIRE(sdr_id != 0);
  CHECK(harness.host().requestPngExport(hdr, 2) == 0);  // ViewPng8 is not a File ▸ Export kind
  for (int i = 0; i < 4 && spy.size() < 2; ++i) {
    static_cast<void>(harness.frame());
  }
  REQUIRE(spy.size() == 2);
  for (const QList<QVariant>& args : spy) {
    INFO("request " << args.at(0).toULongLong() << " error '" << args.at(2).toString().toStdString() << "'");
    CHECK(args.at(1).toBool());
  }

  const auto check_png = [](const QString& path, std::uint8_t depth, const std::array<std::uint8_t, 4>& cicp) {
    QFile f(path);
    REQUIRE(f.open(QIODevice::ReadOnly));
    const auto chunks = png_chunks(f.readAll());
    REQUIRE(chunks.size() >= 3);
    REQUIRE(chunks.front().first == "IHDR");
    CHECK(static_cast<std::uint8_t>(chunks.front().second.at(8)) == depth);
    CHECK(static_cast<std::uint8_t>(chunks.front().second.at(9)) == 2);  // RGB
    // cICP must come before the image data.
    const auto idat = std::ranges::find_if(chunks, [](const auto& c) { return c.first == "IDAT"; });
    const auto found = std::find_if(chunks.cbegin(), idat, [](const auto& c) { return c.first == "cICP"; });
    REQUIRE(found != idat);
    REQUIRE(found->second.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
      CHECK(static_cast<std::uint8_t>(found->second.at(static_cast<qsizetype>(i))) == cicp.at(i));
    }
  };
  check_png(hdr, 16, {9, 16, 0, 1});
  check_png(sdr, 8, {1, 13, 0, 1});
}

// WI-1.471 (FR-PLN-006): the Histogram panel's model bound to a real PictureHost follows the item's picture, zoom,
// pan, plane mode and pixel size. Frame 0 of sdr709_ramp has luma code(x) = round(876 * x / 1919 + 64) on every row
// and Cb = Cr = 512, so the expected bins follow from the visible columns alone.
// Catch2's REQUIRE/CHECK expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.471: the histogram follows the PictureHost's picture, zoom, pan and plane", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const std::shared_ptr<PictureFrame> frame = sdr709_ramp_frame0();
  const auto width = static_cast<int>(frame->picture.coded_width);
  const auto height = static_cast<int>(frame->picture.coded_height);
  const auto ramp = [width](int x) {
    return static_cast<int>(std::lround((876.0 * x / static_cast<double>(width - 1)) + 64.0));
  };
  // Expected luma bins over columns [x0, x1) and `rows` rows.
  const auto luma_bins = [&ramp](int x0, int x1, int rows) {
    std::vector<std::uint32_t> bins(1024, 0);
    for (int x = x0; x < x1; ++x) {
      bins.at(static_cast<std::size_t>(ramp(x))) += static_cast<std::uint32_t>(rows);
    }
    return bins;
  };

  Harness harness;
  REQUIRE(harness.init(QSize(480, 270)).empty());
  harness.host().set_picture(frame);
  ovt::app::HistogramModel model;
  model.set_host(&harness.host());
  const auto settle = [&model](int after) {
    for (int i = 0; i < 200 && model.revision() <= after; ++i) {
      QCoreApplication::processEvents();
    }
    REQUIRE(model.revision() > after);
  };

  // Fit (zoom 0): the whole picture.
  settle(0);
  REQUIRE(model.valid());
  CHECK(model.luma_region() == QRect(0, 0, width, height));
  CHECK(model.bin_count() == 1024);
  CHECK(model.counts() == luma_bins(0, width, height));
  CHECK(model.range_low() == 64);
  CHECK(model.range_high() == 940);
  CHECK(model.latency_ms() <= 100.0);
  static_cast<void>(harness.frame());  // the surface renders the same picture meanwhile

  // 100 % at the centre: the 480 x 270 samples around (960, 540).
  int revision = model.revision();
  harness.host().set_zoom(1.0);
  harness.host().set_pan_x(width / 2.0);
  harness.host().set_pan_y(height / 2.0);
  settle(revision);
  CHECK(model.revision() == revision + 1);  // three property changes, one count
  const QRect centre((width / 2) - 240, (height / 2) - 135, 480, 270);
  CHECK(model.luma_region() == centre);
  CHECK(model.counts() == luma_bins(centre.left(), centre.right() + 1, centre.height()));
  CHECK(model.latency_ms() <= 100.0);

  // The plane selector's U: the chroma samples under the same region, all 512, with the chroma markers.
  revision = model.revision();
  harness.host().set_plane_mode(2);
  settle(revision);
  CHECK(model.plane() == 1);
  CHECK(model.plane_region() == QRect(centre.left() / 2, centre.top() / 2, 240, 136));
  CHECK(model.count(512) == model.samples());
  CHECK(model.range_high() == 960);

  // The item grows: more of the picture is visible.
  revision = model.revision();
  harness.host().set_plane_mode(1);
  harness.resize(QSize(960, 270));
  settle(revision);
  CHECK(model.luma_region() == QRect((width / 2) - 480, (height / 2) - 135, 960, 270));

  // The picture goes: nothing to count.
  revision = model.revision();
  harness.host().set_picture(nullptr);
  settle(revision);
  CHECK_FALSE(model.valid());
}
