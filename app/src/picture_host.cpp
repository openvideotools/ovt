// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureHost and its renderer (WI-1.405); see picture_host.h for the design. The renderer lives on Qt Quick's render
// thread, which is also the VideoSurface's thread (§10.2.7 threading rule): every VideoSurface call happens in
// initialize(), render() or the destructor, all on that thread.

#include "picture_host.h"
#include "platform/external_window_handover.h"
#include "platform/file_mode.h"
#if defined(OVT_ANDROID_NATIVE_HOST)
#include "hdr_frame.h"             // android/app/src/main/cpp: the WI-0.052 pattern (showPatternPictureForTest)
#include "platform/android_egl.h"  // render/src: the SDR NATIVE test switch and the HDR-disabled reason
#endif

#include <rhi/qrhi.h>
#include <rhi/qshader.h>
#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaMethod>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <QQuickRhiItemRenderer>
#include <QQuickWindow>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTemporaryFile>
#include <QTimerEvent>
#include <QtGlobal>

#if QT_CONFIG(vulkan)
#include <QVulkanInstance>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "measure/code_histogram.h"    // ovt::render::detail::picture_area, resolve_fit (exported, WI-1.471)
#include "overlay/overlay_set_impl.h"  // the complete OverlaySet: the host owns built sets until set_overlays()
#include "ovt/decode.h"
#include "ovt/render/overlay_set.h"
#include "ovt/render/video_surface.h"
#include "ovt/status.h"
#include "picture_host_android.h"
#include "picture_overlays.h"
#include "render_stub.h"
#include "surface/output_download.h"  // ovt::render::detail::download_output (exported, for Interop::None)

namespace ovt::app {

namespace {

using ovt::render::DisplayTarget;
using ovt::render::ExternalTexture;
using ovt::render::VideoSurface;
using ovt::render::ViewState;

// What the GUI thread hands over in synchronize().
struct HostState {
  std::shared_ptr<const PictureFrame> frame;
  std::uint64_t picture_epoch = 0;  // PictureHost::pictureEpoch() of `frame`
  int epoch_reason = 0;             // PictureHost::epoch_reason_
  double zoom = 0.0;
  double pan_x = 0.0;
  double pan_y = 0.0;
  int plane_mode = 0;
  bool show_cropped = true;
  std::uint32_t background_rgba = 0x202020FFU;
  bool background_checkerboard = false;
  int tone_map = 0;
  int gamut_map = 0;
  double clip_nits = 1000.0;
  double target_peak_override = 0.0;
  bool false_color = false;
  bool gamut_clip_overlay = false;
  bool dither = true;
  std::shared_ptr<const PictureFrame> frame_b;
  int compare_kind = 0;
  int split_axis = 0;
  double split_position = 0.5;
  double overlay_alpha = 0.5;
  int diff_gain = 1;
  bool diff_false_colour = false;
  int flicker_period_ms = 500;
  QPoint probe{-1, -1};
  QRect selection_rect;
  QPoint luminance_at{-1, -1};    // PictureHost::luminanceAt()'s sample (WI-1.474b)
  QString render_error_for_test;  // PictureHost::setRenderErrorForTest()
  OverlaySnapshot overlay;  // WI-2.481b: the mode's OverlayConfig and the frame's FrameAnalysis (revision 0 = none)
  NativeTargetDesc target;  // the NativeSurfaceHost's target (WI-1.463); EMBEDDED without a host
  bool native_requested = false;  // the NativeSurfaceHost's request (View ▸ HDR output): keeps native_fallback_error_
};

// The CompareMode of §10.2.4 for the state (allow_scale_b stays false: a size mismatch is RND-0010).
ovt::render::CompareMode compare_for(const HostState& s) {
  using ovt::render::CompareMode;
  CompareMode m;
  m.kind = static_cast<CompareMode::Kind>(std::clamp(s.compare_kind, 0, static_cast<int>(CompareMode::Kind::Flicker)));
  m.split_axis = s.split_axis == 1 ? CompareMode::Axis::Horizontal : CompareMode::Axis::Vertical;
  m.split_position = static_cast<float>(s.split_position);
  m.overlay_alpha = static_cast<float>(s.overlay_alpha);
  m.diff_gain = static_cast<float>(s.diff_gain);
  m.diff_false_color = s.diff_false_colour;
  m.flicker_period_ms = static_cast<std::uint16_t>(std::clamp(s.flicker_period_ms, 1, 65535));
  return m;
}

std::uint32_t to_rgba(const QColor& c) {
  return (static_cast<std::uint32_t>(c.red()) << 24U) | (static_cast<std::uint32_t>(c.green()) << 16U) |
         (static_cast<std::uint32_t>(c.blue()) << 8U) | static_cast<std::uint32_t>(c.alpha());
}

// The ViewState of §10.2.3 for a viewport of w x h device pixels. zoom 0 = fit: the visible picture (the crop
// rectangle when shown cropped, else the coded picture) scaled to fit and centred.
ViewState view_for(const HostState& s, int w, int h) {
  ViewState v;
  v.plane_mode = s.plane_mode;
  v.show_cropped = s.show_cropped;
  v.background_rgba = s.background_rgba;
  v.background_checkerboard = s.background_checkerboard;
  v.tone_map =
      static_cast<ovt::render::ToneMap>(std::clamp(s.tone_map, 0, static_cast<int>(ovt::render::ToneMap::None)));
  v.gamut_map = static_cast<ovt::render::GamutMap>(
      std::clamp(s.gamut_map, 0, static_cast<int>(ovt::render::GamutMap::Highlight)));
  v.clip_nits = static_cast<float>(s.clip_nits);
  v.target_peak_override = static_cast<float>(s.target_peak_override);
  v.false_color = s.false_color;
  v.gamut_clip_overlay = s.gamut_clip_overlay;
  v.dither = s.dither;
  v.zoom = s.zoom;
  v.pan_x = s.pan_x;
  v.pan_y = s.pan_y;
  if (s.zoom <= 0.0) {
    // The same fit the Histogram panel's visible region uses (WI-1.471): one definition in libovt-render.
    const ovt::render::detail::SampleRect area =
        s.frame != nullptr ? ovt::render::detail::picture_area(s.frame->picture, s.show_cropped)
                           : ovt::render::detail::SampleRect{};
    v = ovt::render::detail::resolve_fit(v, w, h, area);
  }
  return v;
}

QShader load_shader(const char* path) {
  QFile f(QString::fromLatin1(path));
  if (!f.open(QIODevice::ReadOnly)) {
    return {};
  }
  return QShader::fromSerialized(f.readAll());
}

}  // namespace

// ---- Renderer (render thread) ----------------------------------------------------------------------------------

// One render() of an external target (WI-A.454): begin_frame() on construction, end_frame() on destruction.
class ExternalFrame {
 public:
  ExternalFrame(ExternalWindowHandover* handover, const void* renderer) : handover_(handover) {
    if (handover_ != nullptr) {
      frame = handover_->begin_frame(renderer);
    }
  }
  ~ExternalFrame() {
    if (handover_ != nullptr) {
      handover_->end_frame();
    }
  }
  ExternalFrame(const ExternalFrame&) = delete;
  ExternalFrame& operator=(const ExternalFrame&) = delete;
  ExternalFrame(ExternalFrame&&) = delete;
  ExternalFrame& operator=(ExternalFrame&&) = delete;

  ExternalWindowHandover::Frame frame;

 private:
  ExternalWindowHandover* handover_;
};

class PictureHostRenderer : public QQuickRhiItemRenderer {
 public:
  PictureHostRenderer() = default;
  PictureHostRenderer(const PictureHostRenderer&) = delete;
  PictureHostRenderer& operator=(const PictureHostRenderer&) = delete;
  PictureHostRenderer(PictureHostRenderer&&) = delete;
  PictureHostRenderer& operator=(PictureHostRenderer&&) = delete;

  ~PictureHostRenderer() override {
    // Qt may still be sampling the surface's texture in a frame in flight; the texture dies with the surface.
    if (surface_ != nullptr && rhi_ != nullptr) {
      rhi_->finish();
    }
    release_qt_resources();
    // Requests taken but not rendered (the renderer goes with its window or a graphics reset) fail, so no export waits.
    for (PngExportRequest& r : todo_exports_) {
      r.error = QStringLiteral("the picture was not rendered");
    }
    PictureHost::report_png_exports(host_, std::exchange(todo_exports_, {}));
    {
      const SurfaceGlScope scope(gl_);  // the surface's GL objects live in the shared context (Android)
      surface_.reset();
    }
    // #1868: an Activity destroyed while NATIVE renders no frame that leaves the sibling's window (Qt hid its window at
    // pause), so the renderer lets go of its hold here, now that the surface's EGL surface is off the window. Only its
    // own hold: the new shell's renderer may have taken the new window already.
    if (handover_in_use_ != nullptr && handover_take_ != 0) {
      qInfo("OVT: the picture renderer goes and lets the sibling window go");
      handover_in_use_->release_renderer(handover_take_);
    }
    gl_.reset();
  }

 protected:
  void initialize(QRhiCommandBuffer* /*cb*/) override {
    rhi_ = rhi();
    QRhiTexture* color = colorTexture();
    if (rhi_ == nullptr || color == nullptr) {
      return;
    }
    keep_strips_whole(rhi_);  // #1784, Android GLES: before the composite of the item (QRhi never turns it back on)
    const QSize size = color->pixelSize();
    if (surface_ == nullptr) {
      if (!init_failed_) {
        create_surface(size);
      }
    } else if (size != surface_size_ && !native_) {
      // (While NATIVE the swapchain follows the host's target; the EMBEDDED texture gets the item's size when the
      // renderer retargets back, apply_target().)
      // §10.11 WI-1.405 step 4 / acceptance test 2: one VideoSurface::resize() per new size. The old texture is
      // destroyed by the resize while Qt may still sample it in a frame in flight, so wait for the GPU first.
      rhi_->finish();
      src_texture_ = nullptr;
      wrapped_.reset();
      cpu_texture_.reset();
      const SurfaceGlScope scope(gl_);
      if (surface_->resize(size.width(), size.height())) {
        surface_size_ = size;
        ++stats_.surface_resizes;
        stats_.surface_width = size.width();
        stats_.surface_height = size.height();
      } else {
        stats_.error = QString::fromUtf8(surface_->last_error());
      }
    }
    QRhiRenderPassDescriptor* rp = renderTarget() != nullptr ? renderTarget()->renderPassDescriptor() : nullptr;
    if (rp != nullptr && rp != pipeline_rp_) {
      create_pipeline(rp);
    }
  }

  void synchronize(QQuickRhiItem* item) override {
    auto* host = static_cast<PictureHost*>(item);
    state_.frame = host->frame_;
    state_.picture_epoch = host->picture_epoch_;
    state_.epoch_reason = host->epoch_reason_;
    state_.zoom = host->zoom_;
    state_.pan_x = host->pan_x_;
    state_.pan_y = host->pan_y_;
    state_.plane_mode = host->plane_mode_;
    state_.show_cropped = host->show_cropped_;
    state_.background_rgba = to_rgba(host->background_);
    state_.background_checkerboard = host->background_checkerboard_;
    state_.tone_map = host->tone_map_;
    state_.gamut_map = host->gamut_map_;
    state_.clip_nits = host->clip_nits_;
    state_.target_peak_override = host->target_peak_override_;
    state_.false_color = host->false_color_;
    state_.gamut_clip_overlay = host->gamut_clip_overlay_;
    state_.dither = host->dither_;
    state_.frame_b = host->frame_b_;
    state_.compare_kind = host->compare_kind_;
    state_.split_axis = host->split_axis_;
    state_.split_position = host->split_position_;
    state_.overlay_alpha = host->overlay_alpha_;
    state_.diff_gain = host->diff_gain_;
    state_.diff_false_colour = host->diff_false_colour_;
    state_.flicker_period_ms = host->flicker_period_ms_;
    state_.probe = host->probe_;
    state_.selection_rect = host->selection_rect_;
    state_.render_error_for_test = host->render_error_for_test_;
    state_.overlay = host->overlay_object_ != nullptr && host->overlay_source_ != nullptr
                         ? host->overlay_source_->overlay_snapshot()
                         : OverlaySnapshot{};
    state_.target = host->native_host_ != nullptr ? host->native_host_->target() : NativeTargetDesc{};
    state_.native_requested = host->native_host_ != nullptr && host->native_host_->requested();
    if (host->window() != nullptr) {
      device_pixel_ratio_ = host->window()->effectiveDevicePixelRatio();
    }
    state_.luminance_at = host->luminance_wanted_;
    host->report_stats(stats_);
    reported_ = stats_;
    host->report_luminance(picked_);
    reported_pick_ = picked_;
    host_ = host;
    if (held_ != nullptr) {
      // #1986: QML cuts the hole once it sees nativeActive, in this frame or the next; the held picture stays under it
      // for kHeldSyncs synchronize() calls after that, so that the item never shows its bare background in between.
      hole_syncs_ = host->native_active() ? hole_syncs_ + 1 : 0;
      if (hole_syncs_ > kHeldSyncs) {
        drop_held_picture();
      }
    }
    for (PngExportRequest& r : host->take_png_exports()) {
      todo_exports_.push_back(std::move(r));
    }
  }

  void render(QRhiCommandBuffer* cb) override {
    // WI-A.454: an external window (Android) is taken from its handover for the whole frame, and given back at its end
    // (also on every early return), so that surfaceDestroyed waits for at most this frame.
    const ExternalFrame external(state_.target.handover, this);
    const bool was_native = native_;
    ++qt_frames_;
    if (goes_to_android_window(external.frame)) {
      hold_embedded_picture(cb);  // #1986: in Qt's context, before the retarget frees the surface's texture
    }
    stage("retarget");
    {
      const SurfaceGlScope scope(gl_);  // retarget() is a VideoSurface call too
      apply_target(external.frame);
    }
    if (!native_) {
      drop_held_picture();  // EMBEDDED (or the retarget failed): the surface's own texture again
    }
    if (!state_.target.native && native_) {
      // #1986 (Reviewer D): QML's hole follows the host's target_.native, and synchronize() copied this frame's target
      // from that same field, so a withdrawn target leaves NATIVE in this render (frame_target() keeps native only
      // while the target is). A surface that stayed NATIVE here would leave the item empty with the hole off.
      ++stats_.hole_off_while_native;
    }
    if (state_.target.handover == nullptr && handover_in_use_ != nullptr && !native_) {
      handover_in_use_->release_renderer(handover_take_);  // the host went EMBEDDED, the surface has left the window
      handover_take_ = 0;
      handover_in_use_ = nullptr;
    }
    QRhiResourceUpdateBatch* updates = rhi_->nextResourceUpdateBatch();
    if (!vertices_uploaded_ && vbuf_ != nullptr) {
      updates->uploadStaticBuffer(vbuf_.get(), quad_.data());
      vertices_uploaded_ = true;
    }
    // NATIVE: the surface presents to the host's child window over the item; the item itself shows the background.
    // render_surface() scopes its own surface calls: Qt's context must be current again for the fence wait.
    QRhiTexture* src = nullptr;
    if (native_) {
      const SurfaceGlScope scope(gl_);
      src = render_native();
    }
    if (native_ && src == nullptr && held_ != nullptr) {
      src = held_.get();  // #1986: the last EMBEDDED picture until the hole is cut over a shown frame
    }
    if (!native_) {  // EMBEDDED, or a NATIVE frame that just went back to EMBEDDED: the item draws it this frame
      stage("EMBEDDED render");
      src = render_surface(updates);
    }
    probe_sampled(src);
    stage("picks, exports and the item's pass");
    pick_luminance();  // before the exports, which may leave another picture in slot A
    run_png_exports();
    const std::uint32_t bg = state_.background_rgba;
    const QColor clear(static_cast<int>((bg >> 24U) & 0xFFU), static_cast<int>((bg >> 16U) & 0xFFU),
                       static_cast<int>((bg >> 8U) & 0xFFU), static_cast<int>(bg & 0xFFU));
    cb->beginPass(renderTarget(), clear, {1.0F, 0}, updates);
    bool drew = false;
    if (src != nullptr && pipeline_ != nullptr && update_bindings(src)) {
      const QSize size = renderTarget()->pixelSize();
      cb->setGraphicsPipeline(pipeline_.get());
      cb->setViewport(QRhiViewport(0, 0, static_cast<float>(size.width()), static_cast<float>(size.height())));
      cb->setShaderResources(bindings_.get());
      const QRhiCommandBuffer::VertexInput input(vbuf_.get(), 0);
      cb->setVertexInput(0, 1, &input);
      cb->draw(4);
      ++stats_.frames_rendered;
      drew = true;
    }
    cb->endPass();
    if (was_native && !native_) {
      // #1986, the way back: QML drops the hole in the frame the host withdraws NATIVE, which is this one, so the
      // picture must be drawn here (the EMBEDDED texture is re-made from the frame the item holds, uploads included).
      ++stats_.native_leaves;
      stats_.native_leaves_drawn += drew ? 1 : 0;
    }
    if (!state_.render_error_for_test.isEmpty()) {
      stats_.error = state_.render_error_for_test;
    }
    const bool changed = stats_need_follow_up_frame(reported_, stats_) || picked_ != reported_pick_;
    if (changed) {
      // WI-A.454: the item learns what this frame changed only in the next synchronize(), and a still picture brings
      // none (the Mini's run 3: NATIVE presented, nativeActive stayed false, the hole was never cut). The same for a
      // new pick of the cursor read-out's sample (WI-1.474b).
      reported_ = stats_;  // one request per change
      reported_pick_ = picked_;
    }
    // #1986: while frame 1 waits to be shown, and while the held picture waits for the hole, a still picture needs more
    // frames too (each NATIVE frame presents again and asks the compositor once more). Both are bounded.
    if (changed || stats_wait_for_first_frame(stats_) || (held_ != nullptr && hole_syncs_ > 0)) {
      PictureHost::request_frame(host_);
    }
  }

 private:
  // WI-1.474b: VideoSurface::pick() at the centre of the sample PictureHost::luminanceAt() asked for, in the view this
  // frame rendered: the device pixel under the cursor when the read-out shows the hovered sample.
  void pick_luminance() {
    const QPoint at = state_.luminance_at;
    if (surface_ == nullptr || state_.frame == nullptr || at.x() < 0 || at.y() < 0 ||
        uploaded_generation_ != state_.frame->picture.generation) {
      picked_ = LuminancePick{};
      return;
    }
    if (picked_.sample == at && picked_.generation == state_.frame->picture.generation && picked_.nits >= 0.0) {
      return;  // already picked: the value belongs to the sample of this picture, whatever the view
    }
    // §10.2.3 forward transform, device = (image - pan) * zoom + viewport / 2, of the sample's centre. Its device pixel
    // lies inside the sample's snapped footprint at zoom >= 1 (the snapping moves an edge by at most half a pixel);
    // below 1 it is the device pixel the sample is drawn into.
    const QSize size = native_ ? native_size_ : surface_size_;
    const ViewState view = view_for(state_, size.width(), size.height());
    const double dx = ((at.x() + 0.5 - view.pan_x) * view.zoom) + (size.width() / 2.0);
    const double dy = ((at.y() + 0.5 - view.pan_y) * view.zoom) + (size.height() / 2.0);
    ovt::render::Pick pick;
    {
      const SurfaceGlScope scope(gl_);  // pick() may download a new probe window
      pick = surface_->pick(static_cast<int>(std::floor(dx)), static_cast<int>(std::floor(dy)));
    }
    picked_ =
        LuminancePick{at, state_.frame->picture.generation, pick.hit ? static_cast<double>(pick.nits_luminance) : -1.0};
  }

  // File ▸ Export ▸ Frame as PNG (WI-2.488): export_png of the picture each request was made for (#1662; kinds
  // HdrPng16 and SdrPng8 render slot A alone, with no overlays and no compare view, §10.8, so only slot A matters and
  // the view is the last render's, view_or_null == nullptr). The results are queued to the item at once: update() here
  // only re-renders and would not bring another synchronize().
  void run_png_exports() {
    if (todo_exports_.empty()) {
      return;
    }
    // The generation slot A holds as the loop goes on: the picture this frame rendered (uploaded_generation_), then
    // whatever the last export put there. 0 = unknown, so the next request uploads its picture.
    std::uint64_t slot_a = uploaded_generation_;
    bool slot_a_moved = false;
    for (PngExportRequest& r : todo_exports_) {
      // Held for the whole write, so a cancel on the GUI thread either comes first (nothing is written) or finds the
      // file written.
      const std::scoped_lock lock(r.ticket->mutex);
      if (r.ticket->cancelled) {
        r.error = QStringLiteral("the export was cancelled");
      } else if (surface_ == nullptr || state_.frame == nullptr) {
        r.error = surface_ == nullptr ? QStringLiteral("no renderer") : QStringLiteral("no picture");
      } else if (r.epoch != state_.picture_epoch) {
        r.error = state_.epoch_reason == 1
                      ? QStringLiteral("Compare's Swap A/B changed the picture before the frame was exported")
                      : QStringLiteral("another file was shown before the frame was exported");
      } else {
        r.error = write_png(r, slot_a, slot_a_moved);
        r.ok = r.error.isEmpty();
        r.ticket->written = r.ok;
      }
    }
    if (slot_a_moved) {
      // The shown picture goes back into slot A, and slot B is applied again, in the next render.
      uploaded_generation_ = 0;
      a_changed_ = true;
    }
    PictureHost::report_png_exports(host_, std::exchange(todo_exports_, {}));
  }

  // export_png into a sibling temporary file, renamed over the target once complete: a failed write leaves an
  // existing file as it was. "" or the error.
  QString write_png(const PngExportRequest& r, std::uint64_t& slot_a, bool& slot_a_moved) {
    QTemporaryFile part(r.path + QStringLiteral(".XXXXXX.part"));
    if (!part.open()) {
      return QStringLiteral("cannot write %1: %2").arg(r.path, part.errorString());
    }
    part.close();
    // #1662: the export renders slot A. When slot A holds another picture than the one the request was made for
    // (playback or a step moved on, or the request before this one swapped), slot A takes the request's picture for the
    // export; run_png_exports() puts the shown one back. The export renders into a texture of its own, so the frame
    // just drawn is not touched. A request whose file was closed (state_.frame null) never gets here.
    const bool swap = r.frame != nullptr && r.frame->picture.generation != slot_a;
    bool exported = false;
    std::string_view err;
    {
      const SurfaceGlScope scope(gl_);
      if (swap) {
        surface_->set_frame(r.frame->picture);
        slot_a = r.frame->picture.generation;
        slot_a_moved = true;
      }
      exported = surface_->export_png(QFile::encodeName(part.fileName()).constData(),
                                      static_cast<ovt::render::ExportKind>(r.kind), nullptr);
      err = surface_->last_error();
    }
    if (!exported) {
      return QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
    }
    // QTemporaryFile creates 0600; an exported picture gets the mode of a new file under the umask.
    part.setPermissions(new_file_permissions());
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(part.fileName().toStdU16String()),
                            std::filesystem::path(r.path.toStdU16String()), ec);
    if (ec) {
      return QStringLiteral("cannot write %1: %2").arg(r.path, QString::fromStdString(ec.message()));
    }
    part.setAutoRemove(false);  // renamed
    return {};
  }

  void create_surface(QSize size) {
    if (render_stub_enabled()) {
      // OVT_RENDER_STUB=1 (chapter 14 §14.10.2, WI-1.465): no surface, so render() draws the background colour only.
      stats_.interop = QStringLiteral("stub");
      stats_.surface_width = size.width();
      stats_.surface_height = size.height();
      init_failed_ = true;
      return;
    }
    DisplayTarget target;
    target.kind = DisplayTarget::Kind::OffscreenTexture;
    target.width = size.width();
    target.height = size.height();
    target.offscreen_format = DisplayTarget::OffscreenFormat::Rgba8Srgb;  // the Qt Quick window is SDR (§10.1.2)
    target.device_pixel_ratio = static_cast<float>(device_pixel_ratio_);
    choose_interop(target);
    bool ok = false;
    {
      // Interop::GlTexture: libplacebo takes the GL context current at init() (§10.2.2 Android row).
      const SurfaceGlScope scope(gl_);
      surface_ = VideoSurface::create("studio");
      ok = surface_->init(target);
      if (!ok && target.interop != DisplayTarget::Interop::None) {
        stats_.error = QString::fromUtf8(surface_->last_error());
        surface_.reset();
      }
    }
    if (!ok && target.interop != DisplayTarget::Interop::None) {
      // The zero-copy row failed (for instance a Vulkan device without timelineSemaphore): copy through the CPU.
      gl_.reset();
      target.interop = DisplayTarget::Interop::None;
      target.interop_device = nullptr;
      surface_ = VideoSurface::create("studio");
      ok = surface_->init(target);
    }
    if (ok) {
      interop_ = target.interop;
      surface_size_ = size;
      stats_.interop = interop_name(interop_);
      stats_.surface_width = size.width();
      stats_.surface_height = size.height();
      stats_.encoding = encoding_name(surface_->active_encoding());
      return;
    }
    stats_.error = QString::fromUtf8(surface_->last_error());
    surface_.reset();
    init_failed_ = true;  // no retry every frame; the panel shows lastError
    update_no_picture();
  }

  // WI-1.463: follows the NativeSurfaceHost's target. retarget() keeps the surface's uploaded frames (§10.2.7).
  // The host's target for this frame: with a handover, its window and size (no window, surfaceDestroyed, means
  // EMBEDDED this frame).
  [[nodiscard]] NativeTargetDesc frame_target(const ExternalWindowHandover::Frame& frame) const {
    NativeTargetDesc d = state_.target;
    if (d.handover != nullptr) {
      d.handle = frame.window;
      d.width = frame.width;
      d.height = frame.height;
      d.native = d.native && frame.window != nullptr;
      d.generation = (d.generation << 32U) ^ frame.generation;
    }
    return d;
  }

  // #1986: this frame's apply_target() will move an EMBEDDED surface to an Android window.
  [[nodiscard]] bool goes_to_android_window(const ExternalWindowHandover::Frame& frame) const {
    const NativeTargetDesc d = frame_target(frame);
    return !native_ && surface_ != nullptr && d.generation != applied_generation_ && d.native && d.handle != nullptr &&
           d.width > 0 && d.height > 0 && d.kind == static_cast<int>(DisplayTarget::Kind::AndroidWindow);
  }

  void apply_target(const ExternalWindowHandover::Frame& frame) {
    const NativeTargetDesc d = frame_target(frame);
    if (d.handover != nullptr) {
      handover_in_use_ = d.handover;
      handover_take_ = frame.take;  // 0 when this frame has no window (its end_frame() drops the hold)
    }
    if (d.generation == applied_generation_) {
      return;
    }
    if (surface_ == nullptr) {
      if (init_failed_ && d.native) {  // no surface to present with: the host hides its window again
        applied_generation_ = d.generation;
        stats_.native_failed = d.generation;
      }
      return;
    }
    applied_generation_ = d.generation;
    if (d.native && d.handle != nullptr && d.width > 0 && d.height > 0) {
      DisplayTarget t;
      t.kind = static_cast<DisplayTarget::Kind>(d.kind);
      t.native = d.handle;
      t.native2 = d.handle2;
      t.width = d.width;
      t.height = d.height;
      t.device_pixel_ratio = static_cast<float>(d.device_pixel_ratio);
      t.hdr_capable = d.hdr_capable;
      t.headroom = static_cast<float>(std::max(1.0, d.headroom));
      // §10.4.1: scRGB is the macOS default; "System PQ pass-through" is Pq10. §10.4.2 (Linux, Kind::VulkanSurface):
      // PQ preferred, the surface falls back to the extended-range linear pair itself (SPEC-ASSUMPTION(#1129)).
      t.encoding = d.encoding == 1 || t.kind == DisplayTarget::Kind::VulkanSurface
                       ? DisplayTarget::OutputEncoding::Pq10
                       : DisplayTarget::OutputEncoding::ScRgbLinear16F;
      if (t.kind == DisplayTarget::Kind::AndroidWindow) {  // §10.4.3: PQ or HLG as the display asks
        t.encoding = d.encoding == 2 ? DisplayTarget::OutputEncoding::Hlg10 : DisplayTarget::OutputEncoding::Pq10;
      }
      t.interop = interop_;
      surface_->retarget(t);
      forget_uploads_if_gpu_changed(d.handle);
      const std::string_view err = surface_->last_error();
      if (err.substr(0, 8) == "RND-0002") {
        // Back to the offscreen texture (a failed swapchain may have left the surface half-switched); the host hides
        // its window (PictureHost::report_stats) and the panel shows why.
        const QString why = QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
        retarget_embedded();
        stats_.error = why;
        keep_fallback_error(why);
        stats_.native_failed = d.generation;
        return;
      }
      if (t.kind == DisplayTarget::Kind::AndroidWindow && sdr_on_android_window()) {
        // §10.4.3 and the RND-0050 row: a NATIVE start that ends in Srgb8 (a refused dataspace, or no 10-bit window
        // config, #1826) uses EMBEDDED Srgb8, never sRGB on the sibling's window.
        fall_back_to_embedded(d.generation, err);
        return;
      }
      native_ = true;
      native_fallback_error_.clear();
      stats_.fallback_warning.clear();
      native_size_ = QSize(d.width, d.height);
      stats_.native = true;
      stats_.native_presented = 0;
      stats_.native_shown = false;
      stats_.native_first = QStringLiteral("none");
      native_window_ = t.kind == DisplayTarget::Kind::AndroidWindow ? d.handle : nullptr;
      stats_.encoding = encoding_name(surface_->active_encoding());
      return;
    }
    if (native_) {
      retarget_embedded();
    }
  }

  // Back to the OffscreenTexture of the item's size, with the interop of init(). The wrapped texture goes: the surface
  // makes a new one.
  void retarget_embedded() {
    rhi_->finish();
    src_texture_ = nullptr;
    wrapped_.reset();
    cpu_texture_.reset();
    const QSize size = colorTexture() != nullptr ? colorTexture()->pixelSize() : surface_size_;
    DisplayTarget target;
    target.kind = DisplayTarget::Kind::OffscreenTexture;
    target.width = size.width();
    target.height = size.height();
    target.offscreen_format = DisplayTarget::OffscreenFormat::Rgba8Srgb;  // the Qt Quick window is SDR (§10.1.2)
    target.device_pixel_ratio = static_cast<float>(device_pixel_ratio_);
    target.interop = interop_;
#if QT_CONFIG(vulkan)
    if (interop_ == DisplayTarget::Interop::VulkanSharedDevice) {
      target.interop_device = &vk_info_;
    }
#endif
    surface_->retarget(target);
    forget_uploads_if_gpu_changed(nullptr);
    native_ = false;
    stats_.native = false;
    stats_.native_presented = 0;
    stats_.native_shown = false;
    stats_.native_first.clear();
    native_window_ = nullptr;
    drop_held_picture();  // #1986: the hole is gone, the item draws the surface's texture again
    if (handover_in_use_ != nullptr) {
      handover_in_use_->set_presented(false);
    }
    stats_.encoding = encoding_name(surface_->active_encoding());
    const std::string_view err = surface_->last_error();
    stats_.error = QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
    if (err.empty() && size != surface_size_) {
      surface_size_ = size;
      ++stats_.surface_resizes;
      stats_.surface_width = size.width();
      stats_.surface_height = size.height();
    }
  }

  // #1630 / WI-A.454: on Android a retarget between the offscreen texture and a window, or to another window, changes
  // the pl_gpu (each NATIVE window has its own EGL context), and the surface clears its picture slots. Forgetting what
  // was uploaded makes the next render send A and B again. Other platforms keep the slots (§10.2.7).
  void forget_uploads_if_gpu_changed(void* window) {
    const bool changed = window != target_window_;
    target_window_ = window;
#if defined(__ANDROID__)
    if (changed) {
      uploaded_generation_ = 0;
      uploaded_b_generation_ = 0;
      compare_active_ = false;
      ++stats_.reuploads_after_gpu_change;
    }
#else
    static_cast<void>(changed);
#endif
  }

  // One NATIVE frame: uploads a new picture, then renders and presents to the host's window. Returns nullptr: the
  // item draws nothing over its background.
  // #2049: what this frame does now, for the line of a surfaceDestroyed that waited out the handover's bound.
  void stage(const char* what) const {
    if (state_.target.handover != nullptr) {
      state_.target.handover->mark_stage(what);
    }
  }

  QRhiTexture* render_native() {
    if (state_.frame != nullptr && state_.frame->picture.generation != uploaded_generation_) {
      stage("native upload");
      surface_->set_frame(state_.frame->picture);
      uploaded_generation_ = state_.frame->picture.generation;
      a_changed_ = true;
    }
    if (state_.frame != nullptr) {  // compare mode and the probe/selection overlays, as in render_surface()
      apply_compare();
      apply_marks();
    }
    stage("native render (draw + swap)");
    surface_->render(view_for(state_, native_size_.width(), native_size_.height()));
    stage("after the native render");
    const std::string_view err = surface_->last_error();
    stats_.error = QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
    if (err.empty()) {
      stats_.native_picture = uploaded_generation_;  // #1986: what this present drew
    }
    read_caps();
    stats_.encoding = encoding_name(surface_->active_encoding());
    ++stats_.native_frames;
    if (err.empty()) {
      ++stats_.native_presented;
    }
    // Bounded here too: a window whose first frame the render library never reports counts as shown at last.
    stats_.native_first = stats_.native_presented > 0 ? native_first_frame_state() : QStringLiteral("none");
    if (stats_.native_presented >= kFirstFramePollLimit &&
        (stats_.native_first == QLatin1String("pending") || stats_.native_first == QLatin1String("none"))) {
      stats_.native_first = QStringLiteral("assumed-host-limit");  // the render library never reported frame 1
    }
    stats_.native_shown = stats_.native_presented > 0 && stats_.native_first != QLatin1String("pending") &&
                          stats_.native_first != QLatin1String("none");
    if (handover_in_use_ != nullptr && state_.target.handover != nullptr) {
      if (sdr_on_android_window()) {  // the window surface was rebuilt as Srgb8 on this frame (§10.4.3 step 5)
        handover_in_use_->set_presented(false);
        fall_back_to_embedded(applied_generation_, err);
        return nullptr;
      }
      handover_in_use_->set_presented(err.empty());
      if (!err.empty()) {
        // Android (D's M1): a picture the NATIVE path cannot draw (a 12-bit picture without r16, RND-0001; a
        // libplacebo render error) leaves the sibling undrawn under the hole. Back to EMBEDDED as for RND-0002: the
        // host lets the window go and the panel shows why.
        const QString why = stats_.error;
        const std::uint64_t failed = applied_generation_;
        retarget_embedded();
        stats_.error = why;
        keep_fallback_error(why);
        stats_.native_failed = failed != 0 ? failed : 1;
      }
    }
    return nullptr;
  }

  // #1986: whether the compositor has shown the first NATIVE frame on the window. Android windows only: the render
  // library follows it on each swap (frame timestamps, else a second present). Other NATIVE targets (child windows on
  // the desktop, no hole) count a presented frame as shown, as before.
  // Its state as pictureStateForTest's first= shows it: "shown", "pending", "none" or "assumed-<why>"; Reviewer D wants
  // an assumed one visible to the device tests.
  [[nodiscard]] QString native_first_frame_state() const {
#if defined(OVT_ANDROID_NATIVE_HOST)
    if (native_window_ != nullptr) {
      return QString::fromLatin1(
          ovt::render::detail::first_frame_name(ovt::render::detail::native_first_frame(native_window_)));
    }
#else
    static_cast<void>(native_window_);
#endif
    return QStringLiteral("shown");
  }

  // #2061 (Reviewer D): what the item samples this frame, for the debug-only EmbeddedProbe (picture_host_android.h).
  // Nothing unless debug.ovt.embedded_probe is set in a debuggable APK; never on other platforms.
  void probe_sampled(QRhiTexture* src) {
    void* const sync = waited_sync_;
    waited_sync_ = nullptr;
    if (src != nullptr && src != held_.get()) {
      sampled_render_ = embedded_renders_;  // the texture the next hold copies came from this render
    }
    if (src == nullptr || interop_ != DisplayTarget::Interop::GlTexture || probe_.level(rhi_) == 0) {
      return;
    }
    const bool held = src == held_.get();
    EmbeddedProbeFrame f;
    f.source = held ? "held" : "surface";
    f.qt_frame = qt_frames_;
    f.surface_render = embedded_renders_;
    f.texture_render = held ? held_from_render_ : embedded_renders_;
    f.generation = uploaded_generation_;
    f.texture = src->nativeTexture().object;
    f.width = src->pixelSize().width();
    f.height = src->pixelSize().height();
    f.rgba8 = src->format() == QRhiTexture::RGBA8;
    f.gl_sync = held ? nullptr : sync;
    probe_.note(rhi_, f);
  }

  // #1986 (the coordinator's case): an EMBEDDED -> NATIVE switch keeps what the item showed. The surface's offscreen
  // texture goes with its GPU state at the retarget, so the item copies it first and draws the copy until the hole is
  // cut (and a little after, PictureHost::native_active() reaches QML one synchronize() late), instead of its
  // background. Android windows only. Runs before the retarget, outside the surface's GL scope (Qt's context).
  void hold_embedded_picture(QRhiCommandBuffer* cb) {
    hole_syncs_ = 0;
    held_from_render_ = src_texture_ == held_.get() ? held_from_render_ : sampled_render_;  // #2061's probe
    if (!hold_texture_copy(rhi_, cb, src_texture_, held_)) {
      held_.reset();
    }
  }

  void drop_held_picture() {
    if (held_ == nullptr) {
      return;
    }
    if (src_texture_ == held_.get()) {
      src_texture_ = nullptr;  // the bindings are made again for whatever is drawn next
    }
    held_.reset();
    hole_syncs_ = 0;
  }

  // Android: the NATIVE window surface was asked for Pq10 or Hlg10 and is Srgb8 (RND-0050, or no 10-bit config).
  // HdrSurfaceTest's allowSdrNativeForTest keeps it on the window when it is only the missing 10-bit config (the
  // emulator's hand-over tests); a refused dataspace (RND-0050) goes EMBEDDED whatever the switch says.
  [[nodiscard]] bool sdr_on_android_window() const {
    const bool sdr_window = state_.target.kind == static_cast<int>(DisplayTarget::Kind::AndroidWindow) &&
                            surface_->active_encoding() == DisplayTarget::OutputEncoding::Srgb8;
#if defined(OVT_ANDROID_NATIVE_HOST)
    // Srgb8 with HDR still on for the process is not expected; it goes EMBEDDED too.
    return sdr_window &&
           (!ovt::render::detail::android_hdr_disabled() || ovt::render::detail::android_native_hdr_off_for_process());
#else
    return sdr_window;
#endif
  }

  // Back to EMBEDDED Srgb8 (the item draws the picture; the host lets the window go, PictureHost::report_stats) for
  // a NATIVE start that is not HDR. HDR output is already off for the process (android_egl_rules: hdr_disabled), so
  // the host does not claim again. The panel keeps the surface's message, if any.
  void fall_back_to_embedded(std::uint64_t generation, std::string_view err) {
    const QString why = QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
    retarget_embedded();
    stats_.error = why;
    keep_fallback_error(why);
    stats_.encoding = encoding_name(DisplayTarget::OutputEncoding::Srgb8);
    stats_.native_failed = generation != 0 ? generation : 1;
#if defined(OVT_ANDROID_NATIVE_HOST)
    // RND-0050 and RND-0051 are Warnings (§10.8, the RND-0050/RND-0051 rows): libovt-render logs them; the panel
    // adds one Diagnostics row per surface and no badge.
    const std::string reason = ovt::render::detail::android_hdr_disabled_reason();
    if (reason == ovt::render::detail::kHdrReasonDataspace) {
      // §10.8's message; the rc is in libovt-render's own log line.
      stats_.fallback_warning =
          QStringLiteral("RND-0050 ANativeWindow_setBuffersDataSpace failed; HDR output disabled for this session");
    } else if (reason == ovt::render::detail::kHdrReason10Bit) {
      stats_.fallback_warning = QString::fromUtf8(ovt::render::detail::kRnd0051Message);
    }
#endif
  }

  // The badge keeps a fallback's reason while HDR output stays requested, for an Error only: a Warning is one
  // Diagnostics row and never a lasting red badge (§11.7, #1533).
  void keep_fallback_error(const QString& why) {
    const RenderErrorView view = render_error_view(why, false);
    if (!view.badge.isEmpty() && view.severity >= 2) {
      native_fallback_error_ = why;
    } else {
      native_fallback_error_.clear();
    }
  }

  // Spec rc126 (#1530): what the surface cannot draw, after each render (a pass fails when it is first used).
  void read_caps() {
    const ovt::render::RendererCaps caps = surface_->caps();
    for (std::size_t i = 0; i < stats_.pass_errors.size(); ++i) {
      const auto pass = static_cast<ovt::render::OverlayPass>(1U << i);
      if ((caps.unavailable_overlay_passes & (1U << i)) != 0 && (stats_.unavailable_passes & (1U << i)) == 0) {
        stats_.pass_errors.at(i) = QString::fromUtf8(surface_->overlay_pass_error(pass));
      }
    }
    stats_.unavailable_passes = caps.unavailable_overlay_passes;
    if (!caps.measurements_available && stats_.measurements_available) {
      stats_.measurements_error = QString::fromUtf8(surface_->measurements_error());
    }
    stats_.measurements_available = caps.measurements_available;
  }

  static QString encoding_name(DisplayTarget::OutputEncoding encoding) {
    switch (encoding) {
      case DisplayTarget::OutputEncoding::ScRgbLinear16F:
        return QStringLiteral("ScRgbLinear16F");
      case DisplayTarget::OutputEncoding::Pq10:
        return QStringLiteral("Pq10");
      case DisplayTarget::OutputEncoding::Hlg10:
        return QStringLiteral("Hlg10");
      case DisplayTarget::OutputEncoding::Srgb8:
        break;
    }
    return QStringLiteral("Srgb8");
  }

  // §10.2.2 interop table, by the RHI backend in use.
  void choose_interop(DisplayTarget& target) {
    target.interop = DisplayTarget::Interop::None;
    switch (rhi_->backend()) {
#if QT_CONFIG(vulkan)
      case QRhi::Vulkan: {
        const auto* handles = static_cast<const QRhiVulkanNativeHandles*>(rhi_->nativeHandles());
        if (handles == nullptr || handles->inst == nullptr) {
          return;
        }
        vk_info_.instance = handles->inst->vkInstance();
        vk_info_.physical_device = handles->physDev;
        vk_info_.device = handles->dev;
        vk_info_.queue_family = handles->gfxQueueFamilyIdx;
        vk_info_.queue_index = handles->gfxQueueIdx;
        vk_info_.get_instance_proc_addr =
            reinterpret_cast<void*>(  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): void* in the C++ API
                handles->inst->getInstanceProcAddr("vkGetInstanceProcAddr"));
        target.interop = DisplayTarget::Interop::VulkanSharedDevice;
        target.interop_device = &vk_info_;
        return;
      }
#endif
      case QRhi::Metal:
        target.interop = DisplayTarget::Interop::MetalTexture;
        return;
#if defined(__ANDROID__)
      case QRhi::OpenGLES2: {
        // Android (EMBEDDED): a context shared with Qt's, made here on the render thread (WI-A.403).
        QString reason;
        gl_ = AndroidGlInterop::create(rhi_, reason);
        if (gl_ == nullptr) {
          stats_.error = reason;
          return;
        }
        target.interop = DisplayTarget::Interop::GlTexture;
        return;
      }
#endif
      default:
        return;
    }
  }

  static QString interop_name(DisplayTarget::Interop interop) {
    switch (interop) {
      case DisplayTarget::Interop::VulkanSharedDevice:
        return QStringLiteral("vulkan-shared-device");
      case DisplayTarget::Interop::MetalTexture:
        return QStringLiteral("metal-texture");
      case DisplayTarget::Interop::GlTexture:
        return QStringLiteral("gl-texture");
      case DisplayTarget::Interop::None:
        break;
    }
    return QStringLiteral("cpu-copy");
  }

  // Slot B and the compare mode (§10.2.4), after set_frame() (the order SPEC-ASSUMPTION(#478) fixes). Kind::Single
  // clears B in the surface; the same B generation is not uploaded twice (§10.2.1).
  void apply_compare() {
    const bool want = state_.compare_kind != 0 && state_.frame_b != nullptr;
    const ovt::render::CompareMode mode = compare_for(state_);
    if (want) {
      const ovt::render::Picture& b = state_.frame_b->picture;
      const bool same = compare_active_ && b.generation == uploaded_b_generation_ && mode.kind == applied_.kind &&
                        mode.split_axis == applied_.split_axis && mode.split_position == applied_.split_position &&
                        mode.overlay_alpha == applied_.overlay_alpha && mode.diff_gain == applied_.diff_gain &&
                        mode.diff_false_color == applied_.diff_false_color &&
                        mode.flicker_period_ms == applied_.flicker_period_ms && !a_changed_;
      if (!same) {
        surface_->set_compare(b, mode);
        uploaded_b_generation_ = b.generation;
        applied_ = mode;
        compare_active_ = true;
      }
    } else if (compare_active_) {
      surface_->set_compare(state_.frame->picture, ovt::render::CompareMode{});
      compare_active_ = false;
    }
    a_changed_ = false;
  }

  // The overlay set (WI-2.481b): the active mode's OverlayConfig and the frame's FrameAnalysis from the overlay source,
  // plus the host's probe crosshair and selection rectangle (§10.5.6 pass 12, WI-2.436, issue #650), merged after the
  // mode's fields so they stay out of the WI-2.437 cache key. Rebuilt only when one of the inputs changed.
  void apply_marks() {
    if (marks_applied_ && state_.overlay.revision == applied_revision_ && state_.probe == applied_probe_ &&
        state_.selection_rect == applied_rect_) {
      return;
    }
    apply_overlays(*surface_, state_.overlay, state_.probe, state_.selection_rect);
    applied_revision_ = state_.overlay.revision;
    applied_probe_ = state_.probe;
    applied_rect_ = state_.selection_rect;
    marks_applied_ = true;
  }

  // Renders the current frame into the surface's texture and returns the QRhiTexture that shows it (nullptr when
  // there is no surface).
  QRhiTexture* render_surface(QRhiResourceUpdateBatch* updates) {
    if (surface_ == nullptr) {
      return nullptr;
    }
    ExternalTexture ext{};
    {
      const SurfaceGlScope scope(gl_);  // Android: the surface's calls on the shared context, Qt's restored after
      if (state_.frame != nullptr && state_.frame->picture.generation != uploaded_generation_) {
        surface_->set_frame(state_.frame->picture);  // uploads now; the frame outlives the call (§10.2.1)
        uploaded_generation_ = state_.frame->picture.generation;
        a_changed_ = true;
      }
      // No picture: background only, which the pass clears to (slot A may still hold an earlier frame).
      if (state_.frame == nullptr) {
        return nullptr;
      }
      apply_compare();
      apply_marks();
      surface_->render(view_for(state_, surface_size_.width(), surface_size_.height()));
      ++embedded_renders_;
      const std::string_view err = surface_->last_error();
      if (!state_.native_requested) {
        native_fallback_error_.clear();
      }
      // A NATIVE start that went back to EMBEDDED keeps its reason on the badge while HDR output stays requested: the
      // same frame draws EMBEDDED, and the surface's own last_error() is "" again (WI-A.454 part b1).
      stats_.error =
          err.empty() ? native_fallback_error_ : QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size()));
      read_caps();
      ext = surface_->output_texture();
    }
    if (ext.width <= 0 || ext.height <= 0) {
      return nullptr;
    }
    const QSize size(ext.width, ext.height);
    switch (interop_) {
      case DisplayTarget::Interop::GlTexture:
        // §10.2.2 fence rule: Qt's context waits for the surface's GLsync before it samples the texture.
        if (gl_ != nullptr) {
          gl_->wait(rhi_, ext.handle2);
          waited_sync_ = ext.handle2;  // #2061's probe asks for its status once the wait is queued
        }
        [[fallthrough]];
      case DisplayTarget::Interop::VulkanSharedDevice:
      case DisplayTarget::Interop::MetalTexture: {
        // The handle is a VkImage, an id<MTLTexture> or a GL texture name; QRhiTexture::createFrom takes it as an
        // integer.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        const auto object = reinterpret_cast<quintptr>(ext.handle);
        const int layout = static_cast<int>(ext.layout);
        if (wrapped_ == nullptr || wrapped_object_ != object || wrapped_->pixelSize() != size) {
          src_texture_ = nullptr;
          wrapped_.reset(rhi_->newTexture(QRhiTexture::RGBA8, size, 1));
          if (!wrapped_->createFrom({object, layout})) {
            stats_.error = QStringLiteral("QRhiTexture::createFrom failed for the surface's output texture");
            wrap_failed_ = true;  // on every frame until a texture wraps (§10.2.7 error state, #1501)
            update_no_picture();
            wrapped_.reset();
            return nullptr;
          }
          wrapped_object_ = object;
          wrap_failed_ = false;
          update_no_picture();
        } else {
          wrapped_->setNativeLayout(layout);  // where the surface left the image (§10.2.2 Linux row)
        }
        return wrapped_.get();
      }
      case DisplayTarget::Interop::None:
        break;
    }
    // Interop::None: copy through the CPU (rows top first, RGBA8 like the texture).
    ovt::render::detail::OutputPixels px;
    if (!ovt::render::detail::download_output(*surface_, px) || px.texel_bytes != 4) {
      return nullptr;
    }
    if (cpu_texture_ == nullptr || cpu_texture_->pixelSize() != size) {
      src_texture_ = nullptr;
      cpu_texture_.reset(rhi_->newTexture(QRhiTexture::RGBA8, size, 1));
      if (!cpu_texture_->create()) {
        cpu_texture_.reset();
        return nullptr;
      }
    }
    // QByteArray copies the RGBA8 bytes; it takes them as char.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    cpu_bytes_ = QByteArray(reinterpret_cast<const char*>(px.bytes.data()), static_cast<qsizetype>(px.bytes.size()));
    QRhiTextureSubresourceUploadDescription sub(cpu_bytes_);
    sub.setDataStride(static_cast<quint32>(px.width) * 4U);
    updates->uploadTexture(cpu_texture_.get(), QRhiTextureUploadDescription(QRhiTextureUploadEntry(0, 0, sub)));
    return cpu_texture_.get();
  }

  void create_pipeline(QRhiRenderPassDescriptor* rp) {
    bindings_.reset();
    pipeline_.reset();
    src_texture_ = nullptr;
    pipeline_rp_ = rp;
    if (sampler_ == nullptr) {
      // Nearest: the surface's texture has the item's pixel size, so every fragment samples one texel centre.
      sampler_.reset(rhi_->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                                      QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
      if (!sampler_->create()) {
        sampler_.reset();
        return;
      }
    }
    if (vbuf_ == nullptr) {
      // A triangle strip covering the viewport; uv (0, 0) is the texture's first row, which is the top of the picture.
      // In normalised device coordinates the top is y = +1 where Y points up (OpenGL, Metal) and -1 on Vulkan.
      const float top = rhi_->isYUpInNDC() ? 1.0F : -1.0F;
      quad_ = {-1.0F, top, 0.0F, 0.0F, -1.0F, -top, 0.0F, 1.0F, 1.0F, top, 1.0F, 0.0F, 1.0F, -top, 1.0F, 1.0F};
      vbuf_.reset(rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                  static_cast<quint32>(sizeof(float) * quad_.size())));
      if (!vbuf_->create()) {
        vbuf_.reset();
        return;
      }
      vertices_uploaded_ = false;
    }
    const QShader vs = load_shader(":/qt/qml/OvtStudio/shaders/picture_quad.vert.qsb");
    const QShader fs = load_shader(":/qt/qml/OvtStudio/shaders/picture_quad.frag.qsb");
    if (!vs.isValid() || !fs.isValid()) {
      stats_.error = QStringLiteral("the picture shaders (picture_quad.*.qsb) are missing from the resources");
      pipeline_failed_ = true;
      update_no_picture();
      return;
    }
    // A layout-only binding set; the real one is made per source texture (update_bindings).
    bindings_.reset(rhi_->newShaderResourceBindings());
    bindings_->setBindings({QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage,
                                                                      nullptr, sampler_.get())});
    if (!bindings_->create()) {
      stats_.error = QStringLiteral("could not create the picture's shader resource bindings");
      pipeline_failed_ = true;
      update_no_picture();
      bindings_.reset();
      return;
    }
    pipeline_.reset(rhi_->newGraphicsPipeline());
    pipeline_->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    pipeline_->setShaderStages({{QRhiShaderStage::Vertex, vs}, {QRhiShaderStage::Fragment, fs}});
    QRhiVertexInputLayout layout;
    layout.setBindings({{4 * sizeof(float)}});
    layout.setAttributes(
        {{0, 0, QRhiVertexInputAttribute::Float2, 0}, {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)}});
    pipeline_->setVertexInputLayout(layout);
    pipeline_->setShaderResourceBindings(bindings_.get());
    pipeline_->setRenderPassDescriptor(rp);
    if (!pipeline_->create()) {
      stats_.error = QStringLiteral("could not create the picture pipeline");
      pipeline_failed_ = true;
      update_no_picture();
      pipeline_.reset();
      return;
    }
    pipeline_failed_ = false;
    update_no_picture();
  }

  // Points the binding set at `src`; recreated only when the source texture object changes.
  bool update_bindings(QRhiTexture* src) {
    if (bindings_ == nullptr) {
      return false;
    }
    if (src == src_texture_) {
      return true;
    }
    bindings_->setBindings(
        {QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, src, sampler_.get())});
    if (!bindings_->create()) {
      return false;
    }
    src_texture_ = src;
    return true;
  }

  void release_qt_resources() {
    pipeline_.reset();
    bindings_.reset();
    sampler_.reset();
    vbuf_.reset();
    wrapped_.reset();
    cpu_texture_.reset();
    src_texture_ = nullptr;
  }

  QRhi* rhi_ = nullptr;
  std::unique_ptr<VideoSurface> surface_;
  QSize surface_size_;
  DisplayTarget::Interop interop_ = DisplayTarget::Interop::None;
#if QT_CONFIG(vulkan)
  ovt::render::VulkanDeviceInfo vk_info_{};  // the device Qt shares with libplacebo (VulkanSharedDevice)
#endif
  std::unique_ptr<AndroidGlInterop> gl_;  // the context shared with Qt's (GlTexture, Android only)
  // #2061: EmbeddedProbe and its counters (EmbeddedProbeFrame).
  EmbeddedProbe probe_;
  std::uint64_t qt_frames_ = 0;
  std::uint64_t embedded_renders_ = 0;
  std::uint64_t sampled_render_ = 0;    // the render whose texture the item last sampled
  std::uint64_t held_from_render_ = 0;  // the render the held copy was taken from
  void* waited_sync_ = nullptr;         // the GLsync Qt's context waited on this frame
  bool init_failed_ = false;
  // #1501: what leaves the panel with nothing drawn (§10.2.7 error state) rather than a picture with an error badge.
  bool pipeline_failed_ = false;  // the picture shaders, bindings or pipeline, until one is created
  bool wrap_failed_ = false;      // QRhiTexture::createFrom of the surface's output texture, until one wraps
  void update_no_picture() { stats_.no_picture = init_failed_ || pipeline_failed_ || wrap_failed_; }
  bool native_ = false;                   // the surface presents to the host's target (WI-1.463)
  QSize native_size_;                     // its drawable size in device pixels
  std::uint64_t applied_generation_ = 0;  // the host target generation the surface follows
  QString
      native_fallback_error_;  // why the last NATIVE start went back to EMBEDDED, until a NATIVE start or no request
  qreal device_pixel_ratio_ = 1.0;
  std::uint64_t uploaded_generation_ = 0;
  LuminancePick picked_;                        // WI-1.474b: the last pick_luminance()
  LuminancePick reported_pick_;                 // as synchronize() last reported it
  std::vector<PngExportRequest> todo_exports_;  // taken in synchronize(), written and reported in render()
  QPointer<PictureHost> host_;  // set in synchronize(); read on the render thread, checked on the GUI one
  std::uint64_t uploaded_b_generation_ = 0;
  ExternalWindowHandover* handover_in_use_ = nullptr;  // the handover of the last external target (render thread)
  std::uint64_t handover_take_ = 0;  // this renderer's hold on the handover's window (Frame::take), 0: none
  void* target_window_ = nullptr;    // the window of the last retarget, nullptr = the offscreen texture
  ovt::render::CompareMode applied_;
  bool compare_active_ = false;
  bool a_changed_ = false;
  bool marks_applied_ = false;
  std::uint64_t applied_revision_ = 0;
  QPoint applied_probe_{-1, -1};
  QRect applied_rect_;
  HostState state_;
  PictureHostStats stats_;
  PictureHostStats reported_;  // stats_ as synchronize() last reported them (or as a follow-up frame was asked for)

  std::unique_ptr<QRhiTexture> wrapped_;  // the surface's VkImage / MTLTexture, not owned by Qt
  quint64 wrapped_object_ = 0;
  std::unique_ptr<QRhiTexture> cpu_texture_;
  QByteArray cpu_bytes_;
  QRhiTexture* src_texture_ = nullptr;  // what bindings_ samples
  // #1986: the last EMBEDDED picture, drawn while an Android NATIVE start waits for its first frame to be shown.
  std::unique_ptr<QRhiTexture> held_;
  int hole_syncs_ = 0;                  // synchronize() calls since the item reported nativeActive with held_ alive
  void* native_window_ = nullptr;       // the Android window NATIVE presents to (its first frame state), else null
  static constexpr int kHeldSyncs = 3;  // statsChanged is queued: QML may cut the hole a frame later
  static constexpr int kFirstFramePollLimit = 120;  // twice the render library's own bound (kFirstFramePresents)
  std::unique_ptr<QRhiSampler> sampler_;
  std::unique_ptr<QRhiBuffer> vbuf_;
  std::array<float, 16> quad_{};
  bool vertices_uploaded_ = false;
  std::unique_ptr<QRhiShaderResourceBindings> bindings_;
  std::unique_ptr<QRhiGraphicsPipeline> pipeline_;
  QRhiRenderPassDescriptor* pipeline_rp_ = nullptr;
};

// ---- Item (GUI thread) -----------------------------------------------------------------------------------------

namespace {

// Frame as PNG results, posted from the render thread to a relay on the GUI thread, which emits pngExported() only
// if the item still exists (the item may go while render() runs; a posted functor would trip clang-analyzer inside
// Qt's header, as noted at statsChanged below).
class PngExportEvent final : public QEvent {
 public:
  static QEvent::Type kind() {
    static const auto type = static_cast<QEvent::Type>(QEvent::registerEventType());
    return type;
  }
  PngExportEvent(QPointer<PictureHost> h, std::vector<PngExportRequest> d)
      : QEvent(kind()), host(std::move(h)), done(std::move(d)) {}
  QPointer<PictureHost> host;
  std::vector<PngExportRequest> done;
};

// WI-A.454: one more frame for an item whose renderer changed its stats (PictureHost::request_frame).
class FrameRequestEvent final : public QEvent {
 public:
  static QEvent::Type kind() {
    static const auto type = static_cast<QEvent::Type>(QEvent::registerEventType());
    return type;
  }
  explicit FrameRequestEvent(QPointer<PictureHost> h) : QEvent(kind()), host(std::move(h)) {}
  QPointer<PictureHost> host;
};

class PngExportRelay final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool event(QEvent* e) override {
    if (e->type() == FrameRequestEvent::kind()) {
      const auto* fe = static_cast<const FrameRequestEvent*>(e);
      if (fe->host != nullptr) {
        fe->host->update();
      }
      return true;
    }
    if (e->type() != PngExportEvent::kind()) {
      return QObject::event(e);
    }
    const auto* pe = static_cast<const PngExportEvent*>(e);
    if (pe->host != nullptr) {
      pe->host->forget_png_exports(pe->done);
      for (const PngExportRequest& r : pe->done) {
        Q_EMIT pe->host->pngExported(r.id, r.ok, r.error);
      }
    }
    return true;
  }
};

// Made on the GUI thread by the first PictureHost; a child of the application. Despite its name it carries both the
// Frame as PNG results and the renderer's frame requests (FrameRequestEvent, WI-A.454): keep it for the latter even
// if the PNG export moves elsewhere.
QPointer<PngExportRelay>& png_export_relay() {
  static QPointer<PngExportRelay> relay;
  return relay;
}

}  // namespace

PictureHost::PictureHost(QQuickItem* parent) : QQuickRhiItem(parent) {
  if (png_export_relay() == nullptr && QCoreApplication::instance() != nullptr) {
    png_export_relay() = new PngExportRelay(QCoreApplication::instance());
  }
}

PictureHost::~PictureHost() = default;

QQuickRhiItemRenderer* PictureHost::createRenderer() {
  return new PictureHostRenderer;
}

void PictureHost::setRenderErrorForTest(const QString& error) {
  render_error_for_test_ = error;
  update();
}

void PictureHost::showTestPictureForTest(int bitDepth, int code) {
  const int bits = std::clamp(bitDepth, 8, 16);
  ovt_ColorDescription color = {};
  color.bit_depth = static_cast<std::uint8_t>(bits);
  color.chroma_format = 1;
  color.primaries = 9;  // BT.2020
  color.transfer = 16;  // PQ
  color.matrix = 9;     // BT.2020 NCL
  color.chroma_siting = 1;
  const std::shared_ptr<PictureFrame> frame = make_picture_frame(64, 36, color);
  const int top = (1 << bits) - 1;
  const auto luma = static_cast<std::uint32_t>(std::clamp(code, 0, top));
  const auto neutral = static_cast<std::uint32_t>(1 << (bits - 1));
  for (std::uint32_t y = 0; y < 36U; ++y) {
    for (std::uint32_t x = 0; x < 64U; ++x) {
      frame->set(0, x, y, luma);
    }
  }
  for (std::size_t plane = 1; plane < 3; ++plane) {
    const ovt::render::PlaneData& p = frame->picture.planes[plane];
    for (std::uint32_t y = 0; y < p.height; ++y) {
      for (std::uint32_t x = 0; x < p.width; ++x) {
        frame->set(plane, x, y, neutral);
      }
    }
  }
  set_picture(frame);
}

// Q_INVOKABLE, called on the instance from QML; it only draws on Android, so elsewhere it uses no member.
void PictureHost::showPatternPictureForTest(bool hlg) {  // NOLINT(readability-convert-member-functions-to-static)
#if defined(OVT_ANDROID_NATIVE_HOST)
  namespace shell = ovt::android_shell;
  const shell::HdrFrame pattern =
      shell::build_pattern_frame(hlg ? shell::OutputEncoding::Hlg10 : shell::OutputEncoding::Pq10);
  // hdr_frame.h's description, as hdr_surface.cpp sends it: 4:4:4 identity matrix (planes G, B, R), full range,
  // BT.2020 primaries, 10-bit codes in 16-bit little-endian samples.
  ovt_ColorDescription color = {};
  color.bit_depth = 10;
  color.chroma_format = 3;
  color.primaries = shell::kH273PrimariesBt2020;
  color.transfer = pattern.transfer;
  color.matrix = shell::kH273MatrixIdentity;
  color.full_range = 1;
  color.chroma_siting = 0;
  const std::shared_ptr<PictureFrame> frame =
      make_picture_frame(static_cast<std::uint32_t>(pattern.width), static_cast<std::uint32_t>(pattern.height), color);
  if (frame == nullptr) {
    return;
  }
  for (int plane = 0; plane < 3; ++plane) {
    for (int y = 0; y < pattern.height; ++y) {
      for (int x = 0; x < pattern.width; ++x) {
        frame->set(static_cast<std::size_t>(plane), static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
                   pattern.at(plane, x, y));
      }
    }
  }
  set_picture(frame);
#else
  static_cast<void>(hlg);
#endif
}

void PictureHost::setRendererStateForTest(const QString& error, bool noPicture) {
  if (error.isEmpty() && !noPicture) {
    test_renderer_state_.reset();
  } else {
    test_renderer_state_.emplace(error, noPicture);
  }
  if (frame_ == nullptr) {
    ovt_ColorDescription color = {};
    color.bit_depth = 8;
    color.chroma_format = 1;
    set_picture(make_picture_frame(16, 16, color));
  }
  report_stats(renderer_stats_);  // a cleared override shows the renderer's own state again
  update();
}

void PictureHost::setRendererCapsForTest(quint32 unavailablePasses, bool measurements) {
  test_caps_.emplace(unavailablePasses, measurements);
  report_stats(renderer_stats_);
}

QString PictureHost::overlayPassMessage(quint32 passBit) const {
  for (std::size_t i = 0; i < stats_.pass_errors.size(); ++i) {
    if (passBit == (1U << i) && (stats_.unavailable_passes & passBit) != 0) {
      return overlay_pass_message(static_cast<int>(i), stats_.pass_errors.at(i));
    }
  }
  return {};
}

QString PictureHost::measurements_message() const {
  return stats_.measurements_available
             ? QString()
             : QStringLiteral("RND-0080 measurements unavailable: ") + stats_.measurements_error;
}

void PictureHost::set_overlay_source(QObject* source) {
  auto* typed = dynamic_cast<OverlaySnapshotSource*>(source);
  if (typed == nullptr) {
    source = nullptr;
  }
  if (source == overlay_object_) {
    return;
  }
  QObject::disconnect(overlay_connection_);
  overlay_object_ = source;
  overlay_source_ = typed;
  if (source != nullptr) {
    const QMetaObject* meta = source->metaObject();
    const QMetaMethod changed = meta->method(meta->indexOfSignal("snapshotChanged()"));
    const QMetaMethod redraw =
        QQuickItem::staticMetaObject.method(QQuickItem::staticMetaObject.indexOfMethod("update()"));
    if (changed.isValid() && redraw.isValid()) {
      overlay_connection_ = QObject::connect(source, changed, this, redraw);
    }
  }
  Q_EMIT overlaySourceChanged();
  update();
}

void PictureHost::beginPictureSource() {
  ++picture_epoch_;
  epoch_reason_ = 0;
  previous_.reset();  // WI-1.475: the picture before the next one must be of the same file
  previous_pending_ = false;
  if (!awaiting_source_picture_) {
    awaiting_source_picture_ = true;
    Q_EMIT pictureChanged();  // exportBlocker
  }
}

QString PictureHost::export_blocker() const {
  return awaiting_source_picture_ && frame_ != nullptr
             ? tr("The file just made active is still decoding its first picture; the one shown is the previous "
                  "file's.")
             : QString();
}

void PictureHost::set_picture(std::shared_ptr<const PictureFrame> frame) {
  if (frame == source_) {
    return;
  }
  if (frame == nullptr) {
    ++picture_epoch_;  // whatever is shown next comes from a source opened later
    epoch_reason_ = 0;
  }
  // WI-1.475: the first picture of a new file has no previous one; the picture still shown is the old file's.
  const bool first_of_source = awaiting_source_picture_;
  awaiting_source_picture_ = false;  // a picture of the current source, or none
  // WI-1.475: keep the picture that goes off screen while a probe is pinned. The same frame again (a re-decode of the
  // frame shown) keeps the previous picture it already had.
  if (probe_.x() >= 0 && source_ != nullptr && frame != nullptr && !first_of_source) {
    const ovt::fb::FrameId& old_id = source_->picture.id;
    const ovt::fb::FrameId& new_id = frame->picture.id;
    if (old_id.decode_index() != new_id.decode_index() || old_id.display_index() != new_id.display_index()) {
      previous_ = source_;
    }
  } else {
    previous_.reset();
  }
  source_ = std::move(frame);
  frame_ = override_.active() ? with_color_override(source_, override_) : source_;
  Q_EMIT pictureChanged();
  push_content_light();
  update();
}

void PictureHost::set_override(ColorField field, int& slot, int code) {
  if (slot == code || !color_choice_valid(field, code)) {
    return;
  }
  slot = code;
  Q_EMIT colorOverrideChanged();
  apply_override();
}

void PictureHost::apply_override() {
  if (source_ == nullptr || (!override_.active() && frame_ == source_)) {
    return;
  }
  // A new view also when the override was cleared: the generation never goes back (§10.2.1).
  frame_ = with_color_override(source_, override_);
  Q_EMIT pictureChanged();
  push_content_light();
  update();
}

// WI-A.404b step 1: the shown picture's content light (its effective transfer, the file's static metadata) goes to
// the NativeSurfaceHost, which passes it on while it presents NATIVE (Android: the desired headroom, §10.4.3).
void PictureHost::push_content_light() {
  if (native_host_ == nullptr) {
    return;
  }
  if (frame_ == nullptr) {
    native_host_->set_content_light({});
    return;
  }
  const ovt_ColorDescription& c = frame_->picture.color;
  native_host_->set_content_light(content_light_of(static_cast<int>(c.transfer), c.max_cll, c.mdcv_max_luminance));
}

QVariantMap PictureHost::file_color() const {
  if (frame_ == nullptr) {
    return {};
  }
  const ovt_ColorDescription& c = owning_frame(*frame_).picture.color;
  return {{QStringLiteral("primaries"), c.primaries},
          {QStringLiteral("transfer"), c.transfer},
          {QStringLiteral("matrix"), c.matrix},
          {QStringLiteral("fullRange"), c.full_range},
          {QStringLiteral("hasDolbyVision"), c.has_dolby_vision != 0}};
}

namespace {

// A deep copy of `src` under a new generation: the planes are copied and the Picture's pointers re-aimed at them.
// `src` owns its samples (owning_frame()), so the copy carries the file's own colour description.
std::shared_ptr<const PictureFrame> clone_frame(const PictureFrame& src) {
  auto copy = std::make_shared<PictureFrame>();
  copy->picture = src.picture;
  copy->planes = src.planes;
  for (std::size_t i = 0; i < copy->picture.num_planes && i < copy->planes.size(); ++i) {
    copy->picture.planes[i].data = copy->planes.at(i).data();
  }
  copy->picture.generation = next_picture_generation();
  return copy;
}

}  // namespace

bool PictureHost::snapshotAsB() {
  if (frame_ == nullptr) {
    return false;
  }
  set_picture_b(clone_frame(owning_frame(*frame_)));  // slot B keeps the file's own colours
  return true;
}

void PictureHost::set_picture_b(std::shared_ptr<const PictureFrame> frame) {
  if (frame == frame_b_) {
    return;
  }
  frame_b_ = std::move(frame);
  Q_EMIT compareChanged();
  update_flicker_timer();
  update();
}

void PictureHost::clearB() {
  set_picture_b(nullptr);
}

void PictureHost::swapAB() {
  if (frame_b_ == nullptr) {
    return;
  }
  // The new A is another picture: the override goes (C2 of the #1369 ruling), and the old A goes to B with its own
  // colours. PictureView clears HdrView's fields too.
  std::swap(source_, frame_b_);
  ++picture_epoch_;  // slot A now shows another picture, possibly of another file
  epoch_reason_ = 1;
  if (override_.active()) {
    override_ = {};
    Q_EMIT colorOverrideChanged();
  }
  frame_ = frame_ != nullptr && frame_->color_overridden ? with_color_override(source_, override_) : source_;
  Q_EMIT pictureChanged();
  push_content_light();
  Q_EMIT compareChanged();
  update();
}

void PictureHost::set_compare(int& field, int value) {
  if (field == value) {
    return;
  }
  field = value;
  Q_EMIT compareChanged();
  update_flicker_timer();
  update();
}

void PictureHost::set_compare_kind(int kind) {
  set_compare(compare_kind_, std::clamp(kind, 0, 5));
}

void PictureHost::set_split_axis(int axis) {
  set_compare(split_axis_, std::clamp(axis, 0, 1));
}

void PictureHost::set_diff_gain(int gain) {
  set_compare(diff_gain_, std::clamp(gain, 1, 64));
}

void PictureHost::set_flicker_period_ms(int ms) {
  set_compare(flicker_period_ms_, std::clamp(ms, 1, 65535));
}

void PictureHost::set_split_position(double fraction) {
  const double v = std::clamp(fraction, 0.0, 1.0);
  if (qFuzzyCompare(v + 1.0, split_position_ + 1.0)) {
    return;
  }
  split_position_ = v;
  Q_EMIT compareChanged();
  update();
}

void PictureHost::set_overlay_alpha(double alpha) {
  const double v = std::clamp(alpha, 0.0, 1.0);
  if (qFuzzyCompare(v + 1.0, overlay_alpha_ + 1.0)) {
    return;
  }
  overlay_alpha_ = v;
  Q_EMIT compareChanged();
  update();
}

void PictureHost::set_diff_false_colour(bool on) {
  if (on == diff_false_colour_) {
    return;
  }
  diff_false_colour_ = on;
  Q_EMIT compareChanged();
  update();
}

// Flicker alternates A and B by the clock (§10.6.4), so the item repaints on a timer while it is on screen.
void PictureHost::update_flicker_timer() {
  const bool want = compare_kind_ == 5 && frame_b_ != nullptr;
  if (want && flicker_timer_ == 0) {
    flicker_timer_ = startTimer(16);
  } else if (!want && flicker_timer_ != 0) {
    killTimer(flicker_timer_);
    flicker_timer_ = 0;
  }
}

void PictureHost::timerEvent(QTimerEvent* event) {
  if (event->timerId() == flicker_timer_) {
    update();
    return;
  }
  QQuickRhiItem::timerEvent(event);
}

int PictureHost::picture_width() const noexcept {
  return frame_ != nullptr ? static_cast<int>(frame_->picture.coded_width) : 0;
}

int PictureHost::picture_height() const noexcept {
  return frame_ != nullptr ? static_cast<int>(frame_->picture.coded_height) : 0;
}

QRect PictureHost::crop() const {
  if (frame_ == nullptr) {
    return {};
  }
  const ovt::fb::Rect& c = frame_->picture.crop;
  if (c.w() <= 0 || c.h() <= 0) {
    return {};
  }
  return {c.x(), c.y(), c.w(), c.h()};  // ovt.fb.Rect fields are int
}

namespace {

// The [Y, U, V] code values of `frame` at luma sample (x, y); empty outside the picture.
QVariantList code_values_of(const PictureFrame* frame, int x, int y) {
  QVariantList codes;
  if (frame == nullptr || x < 0 || y < 0) {
    return codes;
  }
  const ovt::render::Picture& pic = frame->picture;
  if (static_cast<std::uint32_t>(x) >= pic.coded_width || static_cast<std::uint32_t>(y) >= pic.coded_height) {
    return codes;
  }
  for (std::size_t i = 0; i < pic.num_planes && i < 3; ++i) {
    const ovt::render::PlaneData& p = pic.planes[i];
    if (p.data == nullptr || p.width == 0 || p.height == 0) {
      break;
    }
    // The plane sample covering luma (x, y): scale by the plane's size relative to the luma plane.
    const std::span<const std::uint8_t> bytes(static_cast<const std::uint8_t*>(p.data),
                                              static_cast<std::size_t>(p.stride_bytes) * p.height);
    const std::size_t px = (static_cast<std::size_t>(x) * p.width) / pic.coded_width;
    const std::size_t py = (static_cast<std::size_t>(y) * p.height) / pic.coded_height;
    const std::size_t at = (py * p.stride_bytes) + (px * p.sample_bytes);
    if (at + p.sample_bytes > bytes.size()) {
      break;
    }
    std::uint32_t v = bytes[at];
    if (p.sample_bytes == 2) {
      v |= static_cast<std::uint32_t>(bytes[at + 1]) << 8U;
    }
    codes.append(static_cast<int>(v));
  }
  return codes;
}

}  // namespace

QVariantList PictureHost::codeValues(int x, int y) const {
  return code_values_of(frame_.get(), x, y);
}

namespace {

// Whether `prev` is the frame right before `cur` in display order (`display_order`) or decode order.
bool is_before(const ovt::fb::FrameId& prev, const ovt::fb::FrameId& cur, bool display_order) {
  return display_order ? prev.display_index() >= 0 && prev.display_index() == cur.display_index() - 1
                       : prev.decode_index() >= 0 && prev.decode_index() == cur.decode_index() - 1;
}

}  // namespace

QVariantList PictureHost::previousCodeValues(int x, int y, bool displayOrder) const {
  return has_previous_for(displayOrder) ? code_values_of(previous_.get(), x, y) : QVariantList{};
}

bool PictureHost::has_previous_for(bool display_order) const {
  return previous_ != nullptr && source_ != nullptr &&
         is_before(previous_->picture.id, source_->picture.id, display_order);
}

bool PictureHost::set_previous_picture(std::shared_ptr<const PictureFrame> frame) {
  if (frame == nullptr || probe_.x() < 0 || source_ == nullptr) {
    return false;
  }
  const ovt::fb::FrameId& cur = source_->picture.id;
  if (!is_before(frame->picture.id, cur, true) && !is_before(frame->picture.id, cur, false)) {
    return false;
  }
  previous_ = std::move(frame);
  Q_EMIT previousChanged();
  return true;
}

void PictureHost::set_previous_pending(bool pending) {
  if (previous_pending_ != pending) {
    previous_pending_ = pending;
    Q_EMIT previousChanged();
  }
}

void PictureHost::set_zoom(double zoom) {
  if (qFuzzyCompare(zoom + 1.0, zoom_ + 1.0)) {
    return;
  }
  zoom_ = std::max(0.0, zoom);
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_pan_x(double x) {
  if (qFuzzyCompare(x + 1.0, pan_x_ + 1.0)) {
    return;
  }
  pan_x_ = x;
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_pan_y(double y) {
  if (qFuzzyCompare(y + 1.0, pan_y_ + 1.0)) {
    return;
  }
  pan_y_ = y;
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_plane_mode(int mode) {
  mode = std::clamp(mode, 0, 4);
  if (mode == plane_mode_) {
    return;
  }
  plane_mode_ = mode;
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_show_cropped(bool on) {
  if (on == show_cropped_) {
    return;
  }
  show_cropped_ = on;
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_background_color(const QColor& color) {
  if (color == background_) {
    return;
  }
  background_ = color;
  Q_EMIT viewChanged();
  update();
}

void PictureHost::set_native_host(NativeSurfaceHost* host) {
  if (host == native_host_) {
    return;
  }
  disconnect(native_target_connection_);
  disconnect(native_refresh_connection_);
  native_host_ = host;
  if (host != nullptr) {
    // A new target, and the 500 ms headroom poll while NATIVE (§10.4.1), each need a render pass.
    native_target_connection_ = connect(host, &NativeSurfaceHost::targetChanged, this, &QQuickItem::update);
    native_refresh_connection_ = connect(host, &NativeSurfaceHost::refreshRequested, this, &QQuickItem::update);
  }
  push_content_light();
  Q_EMIT nativeHostChanged();
  update();
}

void PictureHost::set_follow(PictureHost* source) {
  // Unchanged, unless the followed host was destroyed (follow_ is null then, the connection still set).
  if (source == this || (source == follow_ && (source != nullptr) == static_cast<bool>(follow_connection_))) {
    return;
  }
  disconnect(follow_connection_);
  disconnect(follow_destroyed_connection_);
  follow_connection_ = {};
  follow_ = source;
  if (source != nullptr) {
    // Direct: the picture is taken in the turn the followed host takes it, so both windows show it on their next frame.
    // The followed host's epoch comes along, so a request here also fails once that host shows another file.
    follow_connection_ = connect(source, &PictureHost::pictureChanged, this, [this, source] {
      if (source->picture_epoch_ != follow_epoch_) {
        follow_epoch_ = source->picture_epoch_;
        ++picture_epoch_;
        epoch_reason_ = source->epoch_reason_;
      }
      set_picture(source->picture());
      // After set_picture(), which clears it. When only this changes (the followed host began another source and still
      // shows the old picture) set_picture() emitted nothing, so the follower's exportBlocker is announced here.
      if (awaiting_source_picture_ != source->awaiting_source_picture_) {
        awaiting_source_picture_ = source->awaiting_source_picture_;
        Q_EMIT pictureChanged();
      }
    });
    // The followed host goes away with the main window's file: show nothing rather than a stale frame.
    follow_destroyed_connection_ = connect(source, &QObject::destroyed, this, [this] { set_follow(nullptr); });
    follow_epoch_ = source->picture_epoch_;
    ++picture_epoch_;  // another host's pictures
    epoch_reason_ = 0;
    set_picture(source->picture());
  } else {
    set_picture(nullptr);
  }
  Q_EMIT followChanged();
}

quint64 PictureHost::requestPngExport(const QString& path, int kind) {
  if (frame_ == nullptr || awaiting_source_picture_ || path.isEmpty() ||
      (kind != static_cast<int>(ovt::render::ExportKind::HdrPng16) &&
       kind != static_cast<int>(ovt::render::ExportKind::SdrPng8))) {
    return 0;
  }
  // Each queued request pins its picture (about 24 MB at 4K 10-bit) and a hidden item does not render, so clicks made
  // while it is hidden would pin one picture each: one pending request per file.
  if (std::ranges::any_of(png_exports_, [&path](const PngExportRequest& q) { return q.path == path; })) {
    return 0;
  }
  PngExportRequest r;
  r.id = ++next_png_export_;
  r.path = path;
  r.kind = kind;
  r.epoch = picture_epoch_;
  r.frame = frame_;
  png_exports_.push_back(std::move(r));
  update();
  return next_png_export_;
}

bool PictureHost::cancelPngExport(quint64 id) {
  const auto queued = std::ranges::find(png_exports_, id, &PngExportRequest::id);
  if (queued != png_exports_.end()) {
    png_exports_.erase(queued);  // the renderer never sees it
    return true;
  }
  // Taken out of the map: this owns the ticket (and its mutex) for the lock below. A written request's report then
  // finds nothing to forget, which is harmless.
  const std::shared_ptr<PngExportTicket> ticket = png_taken_.take(id);
  if (ticket == nullptr) {
    return false;
  }
  const std::scoped_lock lock(ticket->mutex);
  if (ticket->written) {
    return false;
  }
  ticket->cancelled = true;
  return true;
}

QString PictureHost::exportPlane(int plane, const QString& format, const QString& path) const {
  if (frame_ == nullptr) {
    return tr("No picture is shown.");
  }
  if (const QString blocked = export_blocker(); !blocked.isEmpty()) {
    return blocked;
  }
  const ovt_Picture view = picture_view_of(*frame_);
  const QByteArray fmt = format.toLatin1();
  const QByteArray file = QFile::encodeName(path);
  if (ovt_picture_export_plane(&view, plane, fmt.constData(), file.constData()) == OVT_OK) {
    return {};
  }
  const char* detail = ovt_last_error_json();
  const QJsonObject error = QJsonDocument::fromJson(QByteArray(detail != nullptr ? detail : "")).object();
  const QString message = error.value(QStringLiteral("message")).toString();
  return message.isEmpty() ? tr("The plane export failed.") : message;
}

std::vector<PngExportRequest> PictureHost::take_png_exports() {
  for (const PngExportRequest& r : png_exports_) {
    png_taken_.insert(r.id, r.ticket);
  }
  return std::exchange(png_exports_, {});
}

void PictureHost::forget_png_exports(const std::vector<PngExportRequest>& done) {
  for (const PngExportRequest& r : done) {
    png_taken_.remove(r.id);
  }
}

void PictureHost::report_png_exports(const QPointer<PictureHost>& host, std::vector<PngExportRequest> done) {
  if (done.empty()) {
    return;
  }
  // Called on the render thread: the relay checks the guard on the GUI thread.
  PngExportRelay* relay = png_export_relay().data();
  if (relay != nullptr) {
    QCoreApplication::postEvent(relay, new PngExportEvent(host, std::move(done)));
  }
}

void PictureHost::request_frame(const QPointer<PictureHost>& host) {
  PngExportRelay* relay = png_export_relay().data();
  if (relay != nullptr) {
    QCoreApplication::postEvent(relay, new FrameRequestEvent(host));
  }
}

bool hold_texture_copy(QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* src, std::unique_ptr<QRhiTexture>& held) {
  if (rhi == nullptr || cb == nullptr || src == nullptr) {
    return false;
  }
  // Reviewer D: a QRhi copy needs the same format on both sides, and the EMBEDDED texture may be RGBA16F.
  const QSize size = src->pixelSize();
  if (held == nullptr || held->pixelSize() != size || held->format() != src->format()) {
    held.reset(rhi->newTexture(src->format(), size, 1));
    if (!held->create()) {
      held.reset();
      return false;
    }
  }
  QRhiResourceUpdateBatch* copy = rhi->nextResourceUpdateBatch();
  copy->copyTexture(held.get(), src);
  cb->resourceUpdate(copy);
  rhi->finish();  // the copy runs now, before the retarget frees the source
  return true;
}

bool stats_need_follow_up_frame(const PictureHostStats& reported, const PictureHostStats& rendered) {
  return rendered.native != reported.native || (rendered.native_presented > 0) != (reported.native_presented > 0) ||
         rendered.native_shown != reported.native_shown || rendered.native_leaves != reported.native_leaves ||
         rendered.native_leaves_drawn != reported.native_leaves_drawn ||
         rendered.hole_off_while_native != reported.hole_off_while_native ||
         rendered.native_picture != reported.native_picture || rendered.native_failed != reported.native_failed ||
         rendered.error != reported.error || rendered.encoding != reported.encoding ||
         rendered.no_picture != reported.no_picture || rendered.unavailable_passes != reported.unavailable_passes ||
         rendered.measurements_available != reported.measurements_available;
}

double PictureHost::luminanceAt(int x, int y) {
  if (frame_ == nullptr || x < 0 || y < 0) {
    return -1.0;
  }
  const QPoint at(x, y);
  if (at != luminance_wanted_) {
    luminance_wanted_ = at;
    update();  // the renderer picks it after the next frame
  }
  return luminance_.sample == at && luminance_.generation == frame_->picture.generation ? luminance_.nits : -1.0;
}

void PictureHost::report_luminance(const LuminancePick& picked) {
  if (picked == luminance_) {
    return;
  }
  luminance_ = picked;
  // By name, as statsChanged: on the GUI thread once synchronize() returns.
  QMetaObject::invokeMethod(this, "luminanceChanged", Qt::QueuedConnection);
}

void PictureHost::report_stats(const PictureHostStats& reported) {
  renderer_stats_ = reported;
  PictureHostStats stats = reported;
  if (test_renderer_state_.has_value()) {
    stats.error = test_renderer_state_->first;
    stats.no_picture = test_renderer_state_->second;
  }
  if (test_caps_.has_value()) {
    for (std::size_t i = 0; i < stats.pass_errors.size(); ++i) {
      const quint32 pass = 1U << i;
      if ((test_caps_->first & pass) != 0 && (stats.unavailable_passes & pass) == 0) {
        stats.unavailable_passes |= pass;
        stats.pass_errors.at(i) = QStringLiteral("forced by the test");
      }
    }
    if (!test_caps_->second && stats.measurements_available) {
      stats.measurements_available = false;
      stats.measurements_error = QStringLiteral("forced by the test");
    }
  }
  const bool changed =
      stats.interop != stats_.interop || stats.error != stats_.error || stats.no_picture != stats_.no_picture ||
      stats.surface_resizes != stats_.surface_resizes || stats.frames_rendered != stats_.frames_rendered ||
      stats.native != stats_.native || stats.native_presented != stats_.native_presented ||
      stats.native_shown != stats_.native_shown || stats.native_first != stats_.native_first ||
      stats.native_leaves != stats_.native_leaves || stats.native_leaves_drawn != stats_.native_leaves_drawn ||
      stats.hole_off_while_native != stats_.hole_off_while_native || stats.native_picture != stats_.native_picture ||
      stats.encoding != stats_.encoding || stats.unavailable_passes != stats_.unavailable_passes ||
      stats.measurements_available != stats_.measurements_available ||
      stats.fallback_warning != stats_.fallback_warning;
  if (stats.native_failed != 0 && stats.native_failed != stats_.native_failed && native_host_ != nullptr) {
    // On the GUI thread: the host hides its child window and stays EMBEDDED until the request changes (or the item
    // moves to another window; on the desktop also when the probed hdr_capable changes; §10.4.3 and the RND-0002 row).
    QMetaObject::invokeMethod(native_host_.data(), "reportNativeFailure", Qt::QueuedConnection,
                              Q_ARG(QString, stats.error));
    QMetaObject::invokeMethod(this, "nativeFellBack", Qt::QueuedConnection);
  }
  const bool was_active = native_active();
  stats_ = stats;
  if (!native_active()) {
    native_active_at_ns_ = 0;
  } else if (!was_active) {
    // steady_clock is CLOCK_MONOTONIC on Android and Linux, the clock of SurfaceFlinger's frame timestamps.
    native_active_at_ns_ = static_cast<qint64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }
  if (changed) {
    // By name: the functor overload trips clang-analyzer's NewDeleteLeaks inside Qt's header.
    QMetaObject::invokeMethod(this, "statsChanged", Qt::QueuedConnection);
  }
}

}  // namespace ovt::app
