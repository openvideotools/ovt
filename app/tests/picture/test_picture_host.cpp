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
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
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
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "color_override.h"
#include "models/histogram_model.h"
#include "output/png_writer.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/render/video_surface.h"
#include "picture_frame.h"
#include "picture_host.h"
#include "platform/file_mode.h"
#include "surface/output_download.h"

namespace {

using ovt::app::hold_texture_copy;
using ovt::app::PictureFrame;
using ovt::app::PictureHost;
using ovt::app::PictureHostStats;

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
  [[nodiscard]] QQuickRenderControl& control() { return control_; }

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

// The application of this executable, shared with the other picture tests (test_pinned_probe_delta.cpp): any test case
// may run first or alone, so each one asks for it instead of relying on another having created it.
QGuiApplication* ovt_picture_test_app() {
  return app_or_null();
}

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

// WI-A.454 (the Mini's run 3): the renderer reports its stats only in synchronize(), so a render() that changes them
// (NATIVE presented or failed on Android, here the first frame's surface and encoding) asks for one more frame by
// itself: a picture that stands still brings no other, and Android's hole (nativeActive) was never cut. Counters that
// change every frame ask for none, or the item would render forever.
TEST_CASE("WI-A.454: only a change of what the stats show asks for a follow-up frame", "[fast][gui]") {
  PictureHostStats reported;
  reported.native = true;
  reported.encoding = QStringLiteral("Pq10");
  PictureHostStats rendered = reported;
  ++rendered.frames_rendered;
  ++rendered.native_frames;
  ++rendered.surface_resizes;
  CHECK_FALSE(stats_need_follow_up_frame(reported, rendered));
  rendered.native_presented = 1;  // the first NATIVE present: nativeActive becomes true
  CHECK(stats_need_follow_up_frame(reported, rendered));
  reported.native_presented = 1;
  rendered.native_presented = 2;  // later presents change nothing the item shows
  CHECK_FALSE(stats_need_follow_up_frame(reported, rendered));
  PictureHostStats failed = reported;  // a NATIVE render error: the host must go EMBEDDED
  failed.native = false;
  failed.native_presented = 0;
  failed.native_failed = 7;
  failed.error = QStringLiteral("RND-0001 12-bit planes need a sampleable r16 format");
  CHECK(stats_need_follow_up_frame(reported, failed));
  PictureHostStats encoding = reported;
  encoding.encoding = QStringLiteral("Srgb8");
  CHECK(stats_need_follow_up_frame(reported, encoding));
}

// #1986 (Reviewer D): the hole over the Android sibling waits until the compositor has shown the first NATIVE frame,
// not only until its swap returned (the Mini's #1968 v2 runs: the screen stayed black over a correctly drawn frame).
// While it waits, every frame asks for the next one, so a still picture gets the hole too.
TEST_CASE(
    "#1986: the hole is cut only once the first NATIVE frame is shown, and a still picture keeps asking for frames",
    "[fast][gui]") {
  PictureHostStats s;
  s.native = true;
  CHECK_FALSE(stats_hole_allowed(s));
  CHECK_FALSE(stats_wait_for_first_frame(s));  // nothing presented: nothing to wait for
  s.native_presented = 1;                      // the swap returned: the buffer is only queued
  CHECK_FALSE(stats_hole_allowed(s));
  CHECK(stats_wait_for_first_frame(s));
  s.native_presented = 5;
  CHECK_FALSE(stats_hole_allowed(s));
  CHECK(stats_wait_for_first_frame(s));
  PictureHostStats shown = s;
  shown.native_shown = true;  // the compositor composed with frame 1
  CHECK(stats_hole_allowed(shown));
  CHECK_FALSE(stats_wait_for_first_frame(shown));
  CHECK(stats_need_follow_up_frame(s, shown));  // the item must learn it even when nothing else changes
  PictureHostStats embedded = shown;
  embedded.native = false;
  CHECK_FALSE(stats_hole_allowed(embedded));
  CHECK_FALSE(stats_wait_for_first_frame(embedded));
  PictureHostStats left = embedded;  // #1986, the way back: the device test reads leaves= from the next report
  ++left.native_leaves;
  CHECK(stats_need_follow_up_frame(embedded, left));
  PictureHostStats drawn = left;  // the leave frame drew (leaves=d/n)
  ++drawn.native_leaves_drawn;
  CHECK(stats_need_follow_up_frame(left, drawn));
  PictureHostStats hole = drawn;  // the hole was off over a NATIVE frame
  ++hole.hole_off_while_native;
  CHECK(stats_need_follow_up_frame(drawn, hole));
}

// #1986 (the Mini's Fold rerun of #2002): a new still picture presented NATIVE must reach the item without another
// frame. Only native_picture changes on that present, and no follow-up frame left nativePicture one behind until
// something else redrew (picture=2 nativePicture=1).
TEST_CASE("#1986: a new picture presented NATIVE reaches the item by a follow-up frame", "[fast][gui]") {
  PictureHostStats reported;
  reported.native = true;
  reported.native_presented = 3;
  reported.native_shown = true;
  reported.native_picture = 1;
  PictureHostStats rendered = reported;
  ++rendered.native_presented;
  ++rendered.native_frames;
  ++rendered.frames_rendered;
  CHECK_FALSE(stats_need_follow_up_frame(reported, rendered));  // the same picture again: no frame loop
  rendered.native_picture = 2;
  CHECK(stats_need_follow_up_frame(reported, rendered));
  reported = rendered;  // the follow-up frame draws picture 2 again: nothing new, so it stops there
  ++rendered.native_presented;
  CHECK_FALSE(stats_need_follow_up_frame(reported, rendered));
}

// #1986 (Reviewer D): the picture held across an EMBEDDED -> NATIVE switch takes the source's format and size (a QRhi
// copy needs both to match, and the EMBEDDED texture may be RGBA16F), and is made again when either changes. QRhi's
// Null backend checks the calls, not the pixels.
TEST_CASE("#1986: the held EMBEDDED picture copies its source's format and size", "[fast][gui]") {
  QRhiNullInitParams params;
  const std::unique_ptr<QRhi> rhi(QRhi::create(QRhi::Null, &params));
  REQUIRE(rhi != nullptr);
  QRhiCommandBuffer* cb = nullptr;
  REQUIRE(rhi->beginOffscreenFrame(&cb) == QRhi::FrameOpSuccess);
  std::unique_ptr<QRhiTexture> held;
  CHECK_FALSE(hold_texture_copy(rhi.get(), cb, nullptr, held));  // nothing drawn yet: nothing held
  CHECK(held == nullptr);

  const std::unique_ptr<QRhiTexture> half(rhi->newTexture(QRhiTexture::RGBA16F, QSize(64, 36), 1));
  REQUIRE(half->create());
  REQUIRE(hold_texture_copy(rhi.get(), cb, half.get(), held));
  REQUIRE(held != nullptr);
  CHECK(held->format() == QRhiTexture::RGBA16F);
  CHECK(held->pixelSize() == QSize(64, 36));
  const QRhiTexture* first = held.get();
  REQUIRE(hold_texture_copy(rhi.get(), cb, half.get(), held));
  CHECK(held.get() == first);  // same format and size: kept

  const std::unique_ptr<QRhiTexture> rgba8(rhi->newTexture(QRhiTexture::RGBA8, QSize(32, 18), 1));
  REQUIRE(rgba8->create());
  REQUIRE(hold_texture_copy(rhi.get(), cb, rgba8.get(), held));
  CHECK(held->format() == QRhiTexture::RGBA8);
  CHECK(held->pixelSize() == QSize(32, 18));
  held.reset();
  CHECK(rhi->endOffscreenFrame() == QRhi::FrameOpSuccess);
}

// Catch2's REQUIRE/CHECK/INFO expand to branches; the test itself is straight-line.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-A.454: a frame whose render changes the stats brings the next frame, and a still picture then stops",
          "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  Harness harness;
  REQUIRE(harness.init(QSize(320, 180)).empty());
  harness.host().set_picture(sdr709_ramp_frame0());
  for (int i = 0; i < 3; ++i) {  // the surface exists and its first stats are reported, on every backend
    static_cast<void>(harness.frame());
  }
  REQUIRE(harness.host().last_error().isEmpty());
  // From the next frame on, render() itself sets an error, after synchronize() reported none: as the first NATIVE
  // present or a NATIVE failure on Android, the item learns it only from a later synchronize().
  const QString error = QStringLiteral("RND-TEST set by the renderer in render()");
  harness.host().setRenderErrorForTest(error);
  QCoreApplication::processEvents();
  const QSignalSpy scene(&harness.control(), &QQuickRenderControl::sceneChanged);
  static_cast<void>(harness.frame());
  CHECK(harness.host().last_error().isEmpty());  // reported only by the next synchronize()
  CHECK(scene.count() >= 1);                     // ... which the item asked for itself
  static_cast<void>(harness.frame());
  CHECK(harness.host().last_error() == error);
  // Nothing changes now: the item stops asking (no frame loop).
  static_cast<void>(harness.frame());
  const QSignalSpy still(&harness.control(), &QQuickRenderControl::sceneChanged);
  static_cast<void>(harness.frame());
  static_cast<void>(harness.frame());
  CHECK(still.count() == 0);
  harness.host().setRenderErrorForTest(QString());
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
  CHECK(QFile::permissions(hdr) == ovt::app::new_file_permissions());  // not QTemporaryFile's 0600
}

// D1 on WI-1.454e: a Frame as PNG request that its caller gave up on, or made before another file's pictures were
// shown (Switch File, Close File, Compare > Swap A/B), never writes the path, and a file already there keeps its
// bytes. Within one file (playback, stepping, a colour override) the request is written as before. The real renderer.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("Frame as PNG: a withdrawn request or one overtaken by another file writes nothing", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  ovt_ColorDescription color{};
  color.bit_depth = 8;
  color.chroma_format = 1;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  color.full_range = 0;
  color.chroma_siting = 1;
  const auto picture = [&color] {
    std::shared_ptr<PictureFrame> f = ovt::app::make_picture_frame(64, 32, color);
    REQUIRE(f != nullptr);
    return std::shared_ptr<const PictureFrame>(std::move(f));
  };
  Harness harness;
  REQUIRE(harness.init(QSize(64, 32)).empty());
  PictureHost& host = harness.host();
  host.set_picture(picture());
  static_cast<void>(harness.frame());

  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString existing = dir.filePath(QStringLiteral("existing.png"));
  const QString fresh = dir.filePath(QStringLiteral("fresh.png"));
  const QByteArray kept("the user's own file");
  {
    QFile f(existing);
    REQUIRE(f.open(QIODevice::WriteOnly));
    REQUIRE(f.write(kept) == kept.size());
  }
  const auto bytes_of = [](const QString& path) {
    QFile f(path);
    REQUIRE(f.open(QIODevice::ReadOnly));
    return f.readAll();
  };
  const auto no_part_files = [&dir] {
    return QDir(dir.path()).entryList({QStringLiteral("*.part")}, QDir::Files).isEmpty();
  };
  const QSignalSpy spy(&host, &PictureHost::pngExported);
  // Renders until request `id` is reported; its {ok, error}.
  const auto rendered = [&](quint64 id) {
    const qsizetype before = spy.size();
    for (int i = 0; i < 4 && spy.size() == before; ++i) {
      static_cast<void>(harness.frame());
    }
    REQUIRE(spy.size() == before + 1);
    REQUIRE(spy.at(before).at(0).toULongLong() == id);
    return std::pair{spy.at(before).at(1).toBool(), spy.at(before).at(2).toString()};
  };

  // Withdrawn before the renderer took it (the caller's timeout, or its file closed): nothing is written or reported.
  for (const QString& path : {existing, fresh}) {
    const quint64 id = host.requestPngExport(path, 1);
    REQUIRE(id != 0);
    CHECK(host.cancelPngExport(id));
    for (int i = 0; i < 3; ++i) {
      static_cast<void>(harness.frame());
    }
    CHECK(spy.empty());
  }
  CHECK(bytes_of(existing) == kept);
  CHECK_FALSE(QFile::exists(fresh));

  // Another file's picture before the next frame (the decode feed's stream changed, or the picture was cleared): the
  // renderer refuses to write it.
  for (const QString& path : {existing, fresh}) {
    const quint64 id = host.requestPngExport(path, 1);
    REQUIRE(id != 0);
    host.beginPictureSource();
    host.set_picture(picture());
    const auto [ok, error] = rendered(id);
    CHECK_FALSE(ok);
    CHECK(error.contains(QStringLiteral("another file")));
    CHECK_FALSE(host.cancelPngExport(id));  // reported: nothing left to withdraw
  }
  // Compare > Swap A/B: slot A shows the other picture, and the message says so.
  host.set_picture_b(picture());
  static_cast<void>(harness.frame());
  {
    const quint64 id = host.requestPngExport(fresh, 1);
    REQUIRE(id != 0);
    host.swapAB();
    const auto [ok, error] = rendered(id);
    CHECK_FALSE(ok);
    CHECK(error.contains(QStringLiteral("Swap A/B")));
  }
  host.clearB();

  // Switch File: the feed begins the new source while the previous file's picture is still shown. Until the new
  // file's first picture arrives no export is accepted, so the old frame can't be written under the new file's name.
  {
    static_cast<void>(harness.frame());
    CHECK(host.export_blocker().isEmpty());
    PictureHost follower;  // the HDR monitor window follows the Picture panel's host
    follower.set_follow(&host);
    const QSignalSpy follower_changed(&follower, &PictureHost::pictureChanged);
    const QSignalSpy changed(&host, &PictureHost::pictureChanged);
    host.beginPictureSource();
    CHECK(changed.size() == 1);
    CHECK(follower_changed.size() == 1);  // its menu text updates at once
    CHECK_FALSE(follower.export_blocker().isEmpty());
    CHECK(host.has_picture());  // the old picture is still on screen
    CHECK(host.property("exportBlocker").toString().contains(QStringLiteral("still decoding")));
    CHECK(host.requestPngExport(fresh, 1) == 0);
    CHECK(host.exportPlane(0, QStringLiteral("pgm"), fresh).contains(QStringLiteral("still decoding")));
    for (int i = 0; i < 3; ++i) {
      static_cast<void>(harness.frame());
    }
    host.set_picture(picture());  // the new file's first picture
    CHECK(host.export_blocker().isEmpty());
    CHECK(follower.export_blocker().isEmpty());
    follower.set_follow(nullptr);
  }
  CHECK(bytes_of(existing) == kept);
  CHECK_FALSE(QFile::exists(fresh));
  CHECK(no_part_files());

  // Playback or stepping within the file: the next picture of the same source is shown before the write, and the
  // export is still written (as before this check; the exact clicked frame is issue #1662's).
  {
    const quint64 id = host.requestPngExport(fresh, 1);
    REQUIRE(id != 0);
    host.set_picture(picture());
    const auto [ok, error] = rendered(id);
    INFO(error.toStdString());
    CHECK(ok);
    CHECK(QFile::exists(fresh));
    CHECK_FALSE(host.cancelPngExport(id));  // written: a cancel now says so
  }
  CHECK(no_part_files());
}

// ExportActions reaches PictureHost by name (PictureHost is compiled only with libovt-render): pin the names and
// argument types it invokes.
TEST_CASE("Frame as PNG: PictureHost has the invokables ExportActions calls by name", "[fast][gui]") {
  const QMetaObject& meta = PictureHost::staticMetaObject;
  CHECK(meta.indexOfMethod("requestPngExport(QString,int)") >= 0);
  CHECK(meta.indexOfMethod("cancelPngExport(quint64)") >= 0);
  CHECK(meta.indexOfMethod("beginPictureSource()") >= 0);  // PictureDecodeFeed calls it by name
  CHECK(meta.indexOfProperty("exportBlocker") >= 0);       // ExportActions reads it by name
  CHECK(meta.indexOfSignal("pngExported(quint64,bool,QString)") >= 0);
  const int cancel = meta.indexOfMethod("cancelPngExport(quint64)");
  REQUIRE(cancel >= 0);
  CHECK(meta.method(cancel).returnType() == QMetaType::Bool);
}

// ---- WI-1.472a: the colour override (FR-HDR-005) ----------------------------------------------------------------

namespace {

// An opened, indexed stream of a committed file and its playback decoder (the core chain the app's decode feed uses).
struct Decoded {
  explicit Decoded(const char* repo_path) {
    const std::string path = std::string(OVT_TEST_SOURCE_DIR "/") + repo_path;
    REQUIRE(ovt_file_open(path.c_str(), &file) == OVT_OK);
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    ovt_buffer_free(&index);
    const ovt_status opened = ovt_decoder_open(stream, 0, &decoder);
    if (opened == OVT_E_UNSUPPORTED) {
      return;  // this build has no decoder for the codec: picture stays null
    }
    REQUIRE(opened == OVT_OK);
    REQUIRE(ovt_decoder_frame(decoder, 0, &picture) == OVT_OK);
    REQUIRE(picture != nullptr);
  }
  ~Decoded() {
    if (picture != nullptr) {
      ovt_picture_release(picture);
    }
    if (decoder != nullptr) {
      ovt_decoder_close(decoder);
    }
    ovt_stream_close(stream);
    ovt_container_close(container);
    ovt_file_close(file);
  }
  Decoded(const Decoded&) = delete;
  Decoded& operator=(const Decoded&) = delete;
  Decoded(Decoded&&) = delete;
  Decoded& operator=(Decoded&&) = delete;

  // Frame 0 as the decode feed hands it to the host (picture_frame_from(): planes copied, colour and id kept).
  [[nodiscard]] std::shared_ptr<PictureFrame> frame() const {
    ovt_ColorDescription color = picture->color;
    color.chroma_format = picture->chroma_format;
    std::shared_ptr<PictureFrame> f =
        ovt::app::make_picture_frame(picture->planes[0].width, picture->planes[0].height, color);
    REQUIRE(f != nullptr);
    for (std::size_t i = 0; i < f->picture.num_planes; ++i) {
      const ovt_PlaneView& src = picture->planes[i];
      const ovt::render::PlaneData& dst = f->picture.planes[i];
      REQUIRE(src.sample_bytes == dst.sample_bytes);
      const std::size_t row = static_cast<std::size_t>(dst.width) * dst.sample_bytes;
      for (std::uint32_t y = 0; y < dst.height; ++y) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): rows of a C plane view
        std::copy_n(src.data + (static_cast<std::size_t>(y) * src.stride_bytes), row,
                    f->planes.at(i).begin() + static_cast<std::ptrdiff_t>(std::size_t{y} * dst.stride_bytes));
      }
    }
    f->picture.id = ovt::fb::FrameId(picture->id.decode_index, picture->id.display_index);
    if (picture->crop_w > 0 && picture->crop_h > 0) {
      f->picture.crop = ovt::fb::Rect(picture->crop_x, picture->crop_y, picture->crop_w, picture->crop_h);
    }
    return f;
  }

  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Decoder* decoder = nullptr;
  ovt_Picture* picture = nullptr;
};

// Whether the decode feed's H.265 decoder exists. A build with the pool-covered decoders in core
// (OVT_PATENT_CODECS_IN_CORE, the default and every CI build) must have it: a missing decoder there FAILS the case
// rather than skipping it, so that the gui job can never report these pixel tests as passed without running them
// (reviewer D on #1374). Only the patent-pool-free split build skips.
[[nodiscard]] bool has_decoder(const Decoded& d) {
#if OVT_TEST_H265_PLAYBACK_REQUIRED
  INFO("OVT_PATENT_CODECS_IN_CORE is ON, so libovt-core's builtin playback table must decode H.265");
  REQUIRE(d.picture != nullptr);
#endif
  return d.picture != nullptr;
}

// R, G, B of the pixel (x, y) of an RGBA8 frame w pixels wide.
std::array<int, 3> rgb_at(const std::vector<std::uint8_t>& px, int w, int x, int y) {
  const std::size_t at =
      ((static_cast<std::size_t>(y) * static_cast<std::size_t>(w)) + static_cast<std::size_t>(x)) * 4;
  return {px.at(at), px.at(at + 1), px.at(at + 2)};
}

// A copy of `frame`'s Picture with `color` (the planes are `frame`'s): the reference side of the comparisons.
ovt::render::Picture with_color(const PictureFrame& frame, const ovt_ColorDescription& color) {
  ovt::render::Picture p = frame.picture;
  p.color = color;
  p.generation = ovt::app::next_picture_generation();
  return p;
}

// reference_pixels() of a Picture rather than a frame.
std::vector<std::uint8_t> reference_of(const ovt::render::Picture& picture, int w, int h) {
  auto surface = ovt::render::VideoSurface::create("reference");
  ovt::render::DisplayTarget target;
  target.width = w;
  target.height = h;
  REQUIRE(surface->init(target));
  surface->set_frame(picture);
  ovt::render::ViewState view;
  view.zoom = 1.0;
  view.pan_x = w / 2.0;
  view.pan_y = h / 2.0;
  surface->render(view);
  INFO(surface->last_error());
  ovt::render::detail::OutputPixels px;
  REQUIRE(ovt::render::detail::download_output(*surface, px));
  return px.bytes;
}

// Renders until the host has taken its newest picture and stats.
std::vector<std::uint8_t> settled_frame(Harness& h) {
  static_cast<void>(h.frame());
  h.host().update();
  return h.frame();
}

// File > Export > Frame as PNG of `kind` from the host: the written file, or an empty path on failure.
QString export_png(Harness& h, const QTemporaryDir& dir, const char* name, int kind) {
  const QSignalSpy spy(&h.host(), &PictureHost::pngExported);
  const QString path = dir.filePath(QString::fromLatin1(name));
  REQUIRE(h.host().requestPngExport(path, kind) != 0);
  for (int i = 0; i < 4 && spy.empty(); ++i) {
    static_cast<void>(h.frame());
  }
  REQUIRE(spy.size() == 1);
  INFO(spy.at(0).at(2).toString().toStdString());
  REQUIRE(spy.at(0).at(1).toBool());
  return path;
}

// The cICP chunk of a PNG file (4 bytes), empty without one.
QByteArray cicp_of(const QString& path) {
  QFile f(path);
  REQUIRE(f.open(QIODevice::ReadOnly));
  for (const auto& [type, data] : png_chunks(f.readAll())) {
    if (type == "cICP") {
      return data;
    }
  }
  return {};
}

// The largest per-channel difference between two RGB images of the same size (alpha ignored).
int max_rgb_difference(const QImage& a, const QImage& b) {
  REQUIRE(a.size() == b.size());
  int worst = 0;
  for (int y = 0; y < a.height(); ++y) {
    for (int x = 0; x < a.width(); ++x) {
      const QColor ca = a.pixelColor(x, y);
      const QColor cb = b.pixelColor(x, y);
      worst = std::max(
          {worst, std::abs(ca.red() - cb.red()), std::abs(ca.green() - cb.green()), std::abs(ca.blue() - cb.blue())});
    }
  }
  return worst;
}

}  // namespace

// FR-HDR-005's own acceptance test, on the fast-lane form of corpus recipe 42 (no colour description in the VUI,
// black Y 16 | white Y 235, limited). Spec rc123 (#1369): the FR text has the black levels the wrong way round
// (it says 16/255 -> 0); a limited-range picture shows code 16 as black, and Full shows it as a dark grey.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a AT0: range Full on a stream without colour description lifts black like ovt dump --range full",
          "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/sdr_unspecified.265");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  REQUIRE(decoded.picture->color.primaries == 2);
  REQUIRE(decoded.picture->color.matrix == 2);
  REQUIRE(decoded.picture->color.full_range == 0);
  const std::shared_ptr<PictureFrame> frame = decoded.frame();
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  Harness harness;
  REQUIRE(harness.init(QSize(w, h)).empty());
  harness.host().set_picture(frame);
  std::vector<std::uint8_t> shown = settled_frame(harness);
  REQUIRE(harness.host().last_error().isEmpty());
  const std::array<int, 3> black_auto = rgb_at(shown, w, 0, 0);
  CHECK(black_auto[0] <= 1);
  CHECK(rgb_at(shown, w, w - 1, 0)[0] >= 254);

  // The Histogram panel's range markers follow the effective range (#1369 ruling 7995120136); the counts don't move.
  ovt::app::HistogramModel histogram;
  histogram.set_host(&harness.host());
  const auto counted = [&histogram](int after) {
    for (int i = 0; i < 200 && histogram.revision() <= after; ++i) {
      QCoreApplication::processEvents();
    }
    REQUIRE(histogram.revision() > after);
  };
  counted(0);
  REQUIRE(histogram.valid());
  CHECK((histogram.range_low() == 16 && histogram.range_high() == 235 && !histogram.full_range()));
  const std::vector<std::uint32_t> file_counts = histogram.counts();
  const int file_revision = histogram.revision();

  harness.host().set_range_override(1);
  CHECK(harness.host().color_overridden());
  CHECK(harness.host().picture()->source == frame);  // the same decoded samples: nothing was decoded again
  counted(file_revision);
  CHECK((histogram.range_low() == 0 && histogram.range_high() == 255 && histogram.full_range()));
  CHECK(histogram.counts() == file_counts);
  shown = settled_frame(harness);
  const std::array<int, 3> black_full = rgb_at(shown, w, 0, 0);
  INFO("black at (0, 0): auto " << black_auto[0] << ", full " << black_full[0]);
  CHECK(black_full[0] > black_auto[0] + 2);
  CHECK(rgb_at(shown, w, w - 1, 0)[0] < 254);

  // The app's SdrPng8 export equals `ovt dump --range full --png` (the CLI's PngWriter on the same decoded picture)
  // within the +-1 of the app's dither.
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QImage app_png(export_png(harness, dir, "app.png", 1));
  ovt::cli::PngWriter writer;
  std::string why;
  REQUIRE(writer.open(why));
  const QString cli_path = dir.filePath(QStringLiteral("cli.png"));
  REQUIRE(writer.write(*decoded.picture, ovt::cli::PngDepth::Png8, ovt::cli::RangeOverride::Full,
                       cli_path.toStdString(), why));
  const QImage cli_png(cli_path);
  REQUIRE(!app_png.isNull());
  REQUIRE(!cli_png.isNull());
  CHECK(max_rgb_difference(app_png, cli_png) <= 1);
  CHECK(std::abs(app_png.pixelColor(0, 0).red() - black_full[0]) <= 1);
}

// a-AT1 (and C5's analytic check): range full on a limited BT.709 MP4 matches the reference render with
// full_range = 1; with the transfer and primaries of the output (sRGB, BT.709) the picture is shown unconverted, so
// codes 16 and 235 read 16 and 235 under Full and 0 and 255 from the file.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a AT1: a range override re-renders the decoded picture without decoding it again", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/sdr_bt709.mp4");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  const std::shared_ptr<PictureFrame> frame = decoded.frame();
  REQUIRE(frame->picture.color.full_range == 0);
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  Harness harness;
  REQUIRE(harness.init(QSize(w, h)).empty());
  harness.host().set_picture(frame);
  const std::vector<std::uint8_t> before = settled_frame(harness);
  const std::uint64_t file_generation = frame->picture.generation;

  harness.host().set_range_override(1);
  const std::shared_ptr<const PictureFrame> shown_frame = harness.host().picture();
  REQUIRE(shown_frame != nullptr);
  CHECK(shown_frame->source == frame);
  CHECK(shown_frame->picture.planes[0].data == frame->picture.planes[0].data);
  CHECK(shown_frame->picture.generation > file_generation);
  const std::vector<std::uint8_t> after = settled_frame(harness);
  ovt_ColorDescription full = frame->picture.color;
  full.full_range = 1;
  const std::size_t differ = differing_pixels(after, reference_of(with_color(*frame, full), w, h));
  INFO(differ << " of " << total << " pixels differ from the full-range reference");
  CHECK(differ * 1000 <= total);
  CHECK(differing_pixels(before, after) * 10 > total);  // the override is visible

  // Clearing the override shows the file's colours again, under a newer generation (never an earlier one).
  harness.host().set_range_override(-1);
  CHECK(!harness.host().color_overridden());
  CHECK(harness.host().picture()->picture.generation > shown_frame->picture.generation);
  CHECK(differing_pixels(before, settled_frame(harness)) * 1000 <= total);

  // Analytic: black and white of sdr_unspecified.265 with transfer sRGB and primaries BT.709 (no conversion).
  const Decoded patches("core/tests/data/hdr/sdr_unspecified.265");
  REQUIRE(has_decoder(patches));
  const std::shared_ptr<PictureFrame> bw = patches.frame();
  harness.host().set_transfer_override(13);
  harness.host().set_primaries_override(1);
  harness.host().set_picture(bw);
  std::vector<std::uint8_t> px = settled_frame(harness);
  CHECK(rgb_at(px, w, 0, 0)[0] <= 1);
  CHECK(rgb_at(px, w, w - 1, 0)[0] >= 254);
  harness.host().set_range_override(1);
  px = settled_frame(harness);
  for (int c = 0; c < 3; ++c) {
    CHECK(std::abs(rgb_at(px, w, 0, 0).at(static_cast<std::size_t>(c)) - 16) <= 1);
    CHECK(std::abs(rgb_at(px, w, w - 1, 0).at(static_cast<std::size_t>(c)) - 235) <= 1);
  }
}

// a-AT2: transfer and primaries BT.709 on a PQ BT.2020 file: the picture matches the reference with those codes, the
// tone-map badge's input is SDR, and File > Export > Frame as HDR PNG is tagged with the effective description.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a AT2: transfer and primaries override on a PQ file; the HDR PNG carries the effective cICP",
          "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/hdr_pq.mp4");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  const std::shared_ptr<PictureFrame> frame = decoded.frame();
  REQUIRE(frame->picture.color.transfer == 16);
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  Harness harness;
  REQUIRE(harness.init(QSize(w, h)).empty());
  harness.host().set_picture(frame);
  static_cast<void>(settled_frame(harness));
  CHECK(harness.host().picture_transfer() == 16);

  harness.host().set_transfer_override(1);
  harness.host().set_primaries_override(1);
  CHECK(harness.host().picture_transfer() == 1);  // the tone-map badge sees SDR input and hides
  CHECK(harness.host().file_color().value(QStringLiteral("transfer")).toInt() == 16);
  const std::vector<std::uint8_t> shown = settled_frame(harness);
  ovt_ColorDescription sdr = frame->picture.color;
  sdr.transfer = 1;
  sdr.primaries = 1;
  const std::size_t differ = differing_pixels(shown, reference_of(with_color(*frame, sdr), w, h));
  INFO(differ << " of " << total << " pixels differ from the reference");
  CHECK(differ * 1000 <= total);
  CHECK(ovt::app::color_override_summary(ovt::app::ColorOverride{-1, -1, 1, 1}) ==
        QStringLiteral("primaries BT.709, transfer BT.709"));

  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QByteArray cicp = cicp_of(export_png(harness, dir, "hdr.png", 0));
  REQUIRE(cicp.size() == 4);
  // An SDR effective transfer exports a 16-bit sRGB PNG (§10.8, export_target()), never the file's own 9/16.
  CHECK(static_cast<std::uint8_t>(cicp.at(0)) == 1);   // BT.709 primaries
  CHECK(static_cast<std::uint8_t>(cicp.at(1)) == 13);  // sRGB, the encoding of an SDR HDR-PNG export
  harness.host().set_primaries_override(-1);
  harness.host().set_transfer_override(18);
  static_cast<void>(settled_frame(harness));
  const QByteArray hlg = cicp_of(export_png(harness, dir, "hlg.png", 0));
  REQUIRE(hlg.size() == 4);
  CHECK(static_cast<std::uint8_t>(hlg.at(0)) == 9);
  CHECK(static_cast<std::uint8_t>(hlg.at(1)) == 18);  // an HDR effective transfer (HLG over PQ) is carried as is
}

// a-AT3 (and C5's analytic check): matrix BT.601 on a BT.709-tagged stream of four saturated bars (sdr_bars.265;
// testsrc2 in sdr_bt709.mp4 has almost no uniform chroma, so BT.601 and BT.709 agree on it). With transfer sRGB and
// primaries BT.709 the shown RGB is the matrix conversion itself: where the chroma around a pixel is uniform, it
// matches BT.601 computed here within +-2, and a VideoSurface given the host's picture picks the same colour in linear
// light. NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a AT3: a matrix override renders BT.601 and the surface's pick follows it", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/sdr_bars.265");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  const std::shared_ptr<PictureFrame> frame = decoded.frame();
  REQUIRE(frame->picture.color.bit_depth == 8);
  REQUIRE(frame->picture.color.matrix == 1);
  const int w = static_cast<int>(frame->picture.coded_width);
  const int h = static_cast<int>(frame->picture.coded_height);
  const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  Harness harness;
  REQUIRE(harness.init(QSize(w, h)).empty());
  harness.host().set_picture(frame);
  harness.host().set_matrix_override(6);
  std::vector<std::uint8_t> shown = settled_frame(harness);
  ovt_ColorDescription bt601 = frame->picture.color;
  bt601.matrix = 6;
  const std::size_t differ = differing_pixels(shown, reference_of(with_color(*frame, bt601), w, h));
  INFO(differ << " of " << total << " pixels differ from the BT.601 reference");
  CHECK(differ * 1000 <= total);

  harness.host().set_transfer_override(13);
  harness.host().set_primaries_override(1);
  shown = settled_frame(harness);
  const auto code = [&](std::size_t plane, int x, int y) {
    const ovt::render::PlaneData& p = frame->picture.planes[plane];
    return static_cast<double>(
        frame->planes.at(plane).at((static_cast<std::size_t>(y) * p.stride_bytes) + static_cast<std::size_t>(x)));
  };
  int checked = 0;
  int distinct = 0;  // pixels where BT.601 and BT.709 differ clearly, so the check can tell them apart
  for (int cy = 1; cy + 1 < h / 2; ++cy) {
    for (int cx = 1; cx + 1 < w / 2; ++cx) {
      bool uniform = true;
      for (int dy = -1; dy <= 1 && uniform; ++dy) {
        for (int dx = -1; dx <= 1 && uniform; ++dx) {
          uniform = code(1, cx + dx, cy + dy) == code(1, cx, cy) && code(2, cx + dx, cy + dy) == code(2, cx, cy);
        }
      }
      if (!uniform) {
        continue;
      }
      const int x = cx * 2;
      const int y = (cy * 2) + 1;
      const double yy = (code(0, x, y) - 16.0) / 219.0;
      const double cb = (code(1, cx, cy) - 128.0) / 224.0;
      const double cr = (code(2, cx, cy) - 128.0) / 224.0;
      const auto to8 = [](double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
      const std::array<int, 3> want601{to8(yy + (1.402 * cr)), to8(yy - (0.344136 * cb) - (0.714136 * cr)),
                                       to8(yy + (1.772 * cb))};
      const std::array<int, 3> want709{to8(yy + (1.5748 * cr)), to8(yy - (0.187324 * cb) - (0.468124 * cr)),
                                       to8(yy + (1.8556 * cb))};
      const std::array<int, 3> got = rgb_at(shown, w, x, y);
      for (std::size_t c = 0; c < 3; ++c) {
        INFO("pixel (" << x << ", " << y << ") channel " << c);
        CHECK(std::abs(got.at(c) - want601.at(c)) <= 2);
      }
      if (std::abs(want601[0] - want709[0]) > 6 || std::abs(want601[2] - want709[2]) > 6) {
        ++distinct;
      }
      ++checked;
    }
  }
  INFO(checked << " pixels checked, " << distinct << " tell BT.601 from BT.709");
  CHECK(checked >= 8);
  CHECK(distinct >= 2);

  // pick() and measure() derive from the description the surface was given: the host's picture is the overridden
  // one, so they follow the override (a surface given the file's own picture picks another colour).
  // #1829: a pick downloads a 64x64 window of the planes once per window (SampleWindows::fetch) and converts on the
  // CPU. Besides the first pick, each surface picks the pixel again from the same window (`again`) and once more after
  // a pick far away forced a new download (`refetched`), so a failure says whether the download or the conversion
  // went wrong.
  struct Picks {
    ovt::render::Pick first;
    ovt::render::Pick again;
    ovt::render::Pick refetched;
  };
  const auto picked = [w, h](const ovt::render::Picture& pic, int x, int y) {
    auto surface = ovt::render::VideoSurface::create("pick");
    ovt::render::DisplayTarget target;
    target.width = w;
    target.height = h;
    REQUIRE(surface->init(target));
    surface->set_frame(pic);
    ovt::render::ViewState view;
    view.zoom = 1.0;
    view.pan_x = w / 2.0;
    view.pan_y = h / 2.0;
    surface->render(view);
    Picks p;
    p.first = surface->pick(x, y);
    p.again = surface->pick(x, y);
    static_cast<void>(surface->pick(x >= w / 2 ? 0 : w - 1, y >= h / 2 ? 0 : h - 1));  // 32+ samples away: new window
    p.refetched = surface->pick(x, y);
    return p;
  };
  const auto describe = [](const char* name, const ovt::render::Pick& p) {
    std::ostringstream out;
    out << name << " (" << p.image_x << ", " << p.image_y << ") codes " << p.code[0] << "," << p.code[1] << ","
        << p.code[2] << " rgb_linear " << p.rgb_linear[0] << "," << p.rgb_linear[1] << "," << p.rgb_linear[2];
    return out.str();
  };
  ovt_ColorDescription analytic = frame->picture.color;
  analytic.matrix = 6;
  analytic.transfer = 13;
  analytic.primaries = 1;
  const Picks host_picks = picked(harness.host().picture()->picture, w / 2, h / 2);
  const Picks reference_picks = picked(with_color(*frame, analytic), w / 2, h / 2);
  const ovt::render::Pick& from_host = host_picks.first;
  const ovt::render::Pick& reference = reference_picks.first;
  const ovt::render::Pick from_file = picked(frame->picture, w / 2, h / 2).first;
  INFO(describe("host", host_picks.first)
       << "; again " << describe("host", host_picks.again) << "; refetched " << describe("host", host_picks.refetched));
  INFO(describe("reference", reference_picks.first)
       << "; again " << describe("reference", reference_picks.again) << "; refetched "
       << describe("reference", reference_picks.refetched));
  REQUIRE(from_host.hit);
  for (std::size_t c = 0; c < 3; ++c) {
    CHECK(from_host.code[c] == reference.code[c]);             // the same picture: a difference here is the download
    CHECK(host_picks.refetched.code[c] == from_host.code[c]);  // a second download of the same window agrees
    CHECK(reference_picks.refetched.code[c] == reference.code[c]);
    CHECK(std::abs(from_host.rgb_linear[c] - reference.rgb_linear[c]) < 1e-4F);
  }
  CHECK(std::abs(from_host.rgb_linear[0] - from_file.rgb_linear[0]) +
            std::abs(from_host.rgb_linear[2] - from_file.rgb_linear[2]) >
        1e-3F);
}

// a-AT4, pixel half (the badge and banner half is tst_color_override.qml): the HDR monitor window shows the main
// window's overridden picture; an A/B swap and a cleared override bring the file's colours back in both.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472a AT4: the HDR monitor window shows the override; an A/B swap clears it", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/sdr_unspecified.265");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  const std::shared_ptr<PictureFrame> frame = decoded.frame();
  const QSize size(static_cast<int>(frame->picture.coded_width), static_cast<int>(frame->picture.coded_height));
  Harness main_window;
  Harness monitor_window;
  REQUIRE(main_window.init(size).empty());
  REQUIRE(monitor_window.init(size).empty());
  main_window.host().set_picture(frame);
  monitor_window.host().set_follow(&main_window.host());
  static_cast<void>(settled_frame(main_window));
  CHECK(rgb_at(settled_frame(monitor_window), size.width(), 0, 0)[0] <= 1);

  main_window.host().set_range_override(1);
  CHECK(monitor_window.host().picture() == main_window.host().picture());
  CHECK(monitor_window.host().color_overridden());
  CHECK(monitor_window.host().range_override() == -1);  // the monitor has no override of its own
  const std::vector<std::uint8_t> main_px = settled_frame(main_window);
  const std::vector<std::uint8_t> monitor_px = settled_frame(monitor_window);
  CHECK(rgb_at(monitor_px, size.width(), 0, 0)[0] > 3);
  const std::size_t total = static_cast<std::size_t>(size.width()) * static_cast<std::size_t>(size.height());
  CHECK(differing_pixels(main_px, monitor_px) * 1000 <= total);

  // "Set as B from memory" keeps the file's colours in B; X (swap) makes it A and drops the override.
  REQUIRE(main_window.host().snapshotAsB());
  REQUIRE(main_window.host().picture_b() != nullptr);
  CHECK(!main_window.host().picture_b()->color_overridden);
  CHECK(main_window.host().picture_b()->picture.color.full_range == 0);
  const QSignalSpy cleared(&main_window.host(), &PictureHost::colorOverrideChanged);
  main_window.host().swapAB();
  CHECK(cleared.size() == 1);
  CHECK(main_window.host().range_override() == -1);
  CHECK(!main_window.host().color_overridden());
  CHECK(!main_window.host().picture_b()->color_overridden);
  CHECK(!monitor_window.host().color_overridden());
  static_cast<void>(settled_frame(main_window));
  CHECK(rgb_at(settled_frame(monitor_window), size.width(), 0, 0)[0] <= 1);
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

// ---- WI-1.472b: the picture background (FR-GUI-025) --------------------------------------------------------------

// b-AT1 (pixels; the setting's round trip is test_settings.cpp, its binding tst_color_override.qml): a decoded
// 64 x 48 picture fitted into a 128 x 48 item leaves 32 px borders, drawn black, 18 % grey or as the checkerboard.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("WI-1.472b AT1: the border around the picture is black, 18 % grey or a checkerboard", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  const Decoded decoded("core/tests/data/hdr/sdr_unspecified.265");
  if (!has_decoder(decoded)) {
    SKIP("no H.265 playback decoder in this build (OVT_PATENT_CODECS_IN_CORE=OFF)");
  }
  constexpr int kW = 128;
  constexpr int kH = 48;
  Harness harness;
  REQUIRE(harness.init(QSize(kW, kH)).empty());
  harness.host().set_picture(decoded.frame());
  const auto border = [&harness](int x, int y) { return rgb_at(settled_frame(harness), kW, x, y); };

  harness.host().set_background_color(QColor(0, 0, 0));
  CHECK(border(5, 24) == std::array<int, 3>{0, 0, 0});
  CHECK(border(kW - 5, 24) == std::array<int, 3>{0, 0, 0});
  CHECK(border(64, 24)[0] >= 254);  // the picture itself: its white half sits right of the item's centre

  harness.host().set_background_color(QColor(0x76, 0x76, 0x76));
  CHECK(border(5, 24) == std::array<int, 3>{118, 118, 118});

  harness.host().set_background_checkerboard(true);
  const std::vector<std::uint8_t> px = settled_frame(harness);
  const int a = rgb_at(px, kW, 5, 20)[0];   // tile (0, 1)
  const int b = rgb_at(px, kW, 20, 20)[0];  // tile (1, 1)
  CHECK(((a == 0x66 && b == 0x99) || (a == 0x99 && b == 0x66)));
  CHECK(rgb_at(px, kW, 5, 40)[0] == b);   // tile (0, 2)
  CHECK(rgb_at(px, kW, 20, 20)[1] == b);  // grey tiles
}

// #1662: File > Export > Frame as PNG writes the picture that was shown when the request was made. During playback or
// right after a step the renderer used to write the picture it rendered next, so the file could hold the next frame.
// The request is made with the bright frame shown, the dark frame is shown before the next render, and the file must
// still be the bright one, while the window goes on showing the dark one (the export does not flash).
// Catch2's REQUIRE/CHECK/INFO expand to branches; the test's own control flow is a short loop at most.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_CASE("#1662: Frame as PNG writes the frame shown at the request, not the one rendered next", "[fast][gui]") {
  if (app_or_null() == nullptr) {
    SKIP("no X display (run under xvfb-run)");
  }
  ovt_ColorDescription color{};
  color.bit_depth = 8;
  color.chroma_format = 1;
  color.primaries = 1;  // BT.709
  color.transfer = 1;
  color.matrix = 1;
  color.full_range = 0;
  color.chroma_siting = 1;
  const auto make = [&color](std::uint32_t luma) {
    const std::shared_ptr<PictureFrame> frame = ovt::app::make_picture_frame(64, 32, color);
    REQUIRE(frame != nullptr);
    for (std::size_t plane = 0; plane < 3; ++plane) {
      const ovt::render::PlaneData& p = frame->picture.planes[plane];
      for (std::uint32_t y = 0; y < p.height; ++y) {
        for (std::uint32_t x = 0; x < p.width; ++x) {
          frame->set(plane, x, y, plane == 0 ? luma : 128U);
        }
      }
    }
    return frame;
  };
  const std::shared_ptr<PictureFrame> dark = make(60);
  const std::shared_ptr<PictureFrame> bright = make(200);
  Harness harness;
  REQUIRE(harness.init(QSize(64, 32)).empty());
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());

  // What each picture alone exports as, with the picture simply shown.
  harness.host().set_picture(dark);
  static_cast<void>(settled_frame(harness));
  const QImage only_dark(export_png(harness, dir, "only_dark.png", 1));
  harness.host().set_picture(bright);
  static_cast<void>(settled_frame(harness));
  const QImage only_bright(export_png(harness, dir, "only_bright.png", 1));
  REQUIRE_FALSE(only_dark.isNull());
  REQUIRE_FALSE(only_bright.isNull());
  REQUIRE(max_rgb_difference(only_dark.convertToFormat(QImage::Format_RGB32),
                             only_bright.convertToFormat(QImage::Format_RGB32)) > 40);

  // The request is made with the bright frame shown; the dark one replaces it before the renderer's next frame (the
  // same file: playback and stepping do not change the epoch).
  const QSignalSpy spy(&harness.host(), &PictureHost::pngExported);
  const QString path = dir.filePath(QStringLiteral("clicked.png"));
  REQUIRE(harness.host().requestPngExport(path, 1) != 0);
  harness.host().set_picture(dark);
  const std::vector<std::uint8_t> during = harness.frame();  // the frame that ran the export
  REQUIRE(spy.size() == 1);
  INFO(spy.at(0).at(2).toString().toStdString());
  REQUIRE(spy.at(0).at(1).toBool());
  const QImage clicked(path);
  REQUIRE_FALSE(clicked.isNull());
  CHECK(max_rgb_difference(clicked.convertToFormat(QImage::Format_RGB32),
                           only_bright.convertToFormat(QImage::Format_RGB32)) <= 1);

  // The window shows the dark frame in the frame that ran the export and in the next one: no flash of the exported
  // picture, and the shown picture was put back.
  const std::vector<std::uint8_t> after = settled_frame(harness);
  REQUIRE(during.size() == after.size());
  int worst = 0;
  for (std::size_t i = 0; i < during.size(); ++i) {
    worst = std::max(worst, std::abs(static_cast<int>(during[i]) - static_cast<int>(after[i])));
  }
  CHECK(worst <= 2);

  // Two requests in one frame: the first for the bright frame, which is no longer shown, the second for the dark one
  // shown at the frame. Each file is its own picture: the first export puts the bright picture into slot A, and the
  // second request, for the shown picture, must put the dark one back (comparing with the shown picture alone would
  // skip that and write the bright one twice).
  harness.host().set_picture(bright);
  static_cast<void>(settled_frame(harness));
  const QSignalSpy spy2(&harness.host(), &PictureHost::pngExported);
  const QString first = dir.filePath(QStringLiteral("first.png"));
  const QString second = dir.filePath(QStringLiteral("second.png"));
  REQUIRE(harness.host().requestPngExport(first, 1) != 0);
  CHECK(harness.host().requestPngExport(first, 1) == 0);  // one pending request per file
  harness.host().set_picture(dark);
  REQUIRE(harness.host().requestPngExport(second, 1) != 0);
  static_cast<void>(harness.frame());
  REQUIRE(spy2.size() == 2);
  for (const QList<QVariant>& args : spy2) {
    INFO(args.at(2).toString().toStdString());
    REQUIRE(args.at(1).toBool());
  }
  CHECK(max_rgb_difference(QImage(first).convertToFormat(QImage::Format_RGB32),
                           only_bright.convertToFormat(QImage::Format_RGB32)) <= 1);
  CHECK(max_rgb_difference(QImage(second).convertToFormat(QImage::Format_RGB32),
                           only_dark.convertToFormat(QImage::Format_RGB32)) <= 1);
}
