// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureHost (chapter 10 §10.1.2 EMBEDDED mode, §10.2.2; chapter 11 §11.3.2; WI-1.405): the QQuickRhiItem of the
// Picture panel. Its renderer, on Qt Quick's render thread, owns one libovt-render VideoSurface with an
// OffscreenTexture target of the item's pixel size, renders the current PictureFrame with the item's ViewState and
// draws the surface's output texture over the whole item with a passthrough textured quad. The interop follows the
// §10.2.2 table for the RHI backend in use:
//
//   Vulkan (Linux)  Interop::VulkanSharedDevice: libplacebo imports Qt's VkDevice; Qt wraps the VkImage.
//   Metal (macOS)   Interop::MetalTexture: the surface exports an id<MTLTexture>; Qt wraps it.
//   GLES (Android)  Interop::GlTexture: the surface draws on a context shared with Qt's and fences the texture name
//                   Qt wraps (picture_host_android.h, WI-A.403).
//   anything else   Interop::None: the surface renders on its own device and the renderer uploads a CPU copy (no
//                   zero-copy row exists for it in phase 1).
//
// NATIVE mode (WI-1.463, §10.1.2): with a NativeSurfaceHost attached, the renderer follows the host's target: it calls
// VideoSurface::retarget() with the host's child-window target (macOS: the CAMetalLayer) and from then on renders and
// presents there, drawing only the background into the item; when the host goes back to EMBEDDED it retargets to the
// OffscreenTexture of the item's size. The surface and its uploaded frames are kept across both switches (§10.2.7).
//
// Video and overlays are never drawn with scene-graph primitives (FR-GUI-030). Requires Qt 6.7 (QQuickRhiItem); the
// build compiles this file only then (app/CMakeLists.txt, OVT_HAVE_PICTURE_HOST).

#ifndef OVT_APP_PICTURE_HOST_H
#define OVT_APP_PICTURE_HOST_H

#include <QtQml/qqmlregistration.h>
#include <QColor>
#include <QHash>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <QQuickRhiItem>
#include <QRect>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "color_override.h"
#include "native_surface_host.h"
#include "picture_frame.h"
#include "picture_overlays.h"
#include "render_error.h"

class QRhi;
class QRhiCommandBuffer;
class QRhiTexture;

namespace ovt::app {

// What the renderer last reported to the item (copied in QQuickRhiItemRenderer::synchronize, when the GUI thread
// is blocked).
struct PictureHostStats {
  QString interop;  // "vulkan-shared-device", "metal-texture", "gl-texture", "cpu-copy" or "" before the
                    // first frame
  QString error;    // VideoSurface::last_error() or the renderer's own reason; "" when none
  // Android: the Warning of a NATIVE start that went back to EMBEDDED because the window refused the HDR dataspace
  // ("RND-0050 ...") or the GPU has no 10-bit window config ("RND-0051 ..."): one Diagnostics row, never the badge
  // (§11.7, #1533). "" when none (WI-A.454 parts b1 and b2).
  QString fallback_warning;
  bool no_picture = false;  // nothing is drawn: no surface, no picture pipeline or no output texture (§10.2.7)
  bool native = false;      // the surface presents to the NativeSurfaceHost's target (WI-1.463)
  QString encoding;         // VideoSurface::active_encoding(): "Srgb8", "ScRgbLinear16F", "Pq10", "Hlg10"; "" before
  std::uint64_t native_failed = 0;  // the host target generation whose retarget() to NATIVE failed; 0 = none
  int native_frames = 0;            // NATIVE renders (presents) since the surface was created
  int native_presented = 0;         // NATIVE renders without an error since the last retarget to NATIVE
  // #1986: the compositor has shown the first of those frames (Android: EGL_FIRST_COMPOSITION_START_TIME_ANDROID, else
  // a second present; elsewhere as soon as one is presented). The hole over the sibling waits for it.
  bool native_shown = false;
  // #1986: frame 1's state behind native_shown ("shown", "pending", "assumed-<why>"; "" while EMBEDDED).
  QString native_first;
  // #1986, the way back: frames that left NATIVE for EMBEDDED, and those of them that drew the picture in that same
  // frame (the hole goes as the host withdraws NATIVE, so a leave that draws nothing shows the item's background).
  int native_leaves = 0;
  int native_leaves_drawn = 0;
  // #1986 (Reviewer D): frames rendered while the host's target was no longer NATIVE (so QML had the hole off) but the
  // surface still presented NATIVE after apply_target(): the item would draw nothing there. Must stay 0.
  int hole_off_while_native = 0;
  // #1986: the picture generation the last NATIVE present drew (0: none since the surface was created).
  std::uint64_t native_picture = 0;
  int surface_resizes = 0;             // VideoSurface::resize() calls since the surface was created
  int reuploads_after_gpu_change = 0;  // Android: retargets that changed the pl_gpu, so A and B were sent again (#1630)
  int frames_rendered = 0;             // render() calls that drew the surface's texture
  int surface_width = 0;               // the OffscreenTexture target size in device pixels
  int surface_height = 0;
  // VideoSurface::caps() (Spec rc126 (#1530)): the overlay pass groups the renderer cannot run (OverlayPass bits,
  // never cleared), their reasons by bit index, and the measurement passes. No error: no badge, one Warning each.
  quint32 unavailable_passes = 0;
  std::array<QString, 6> pass_errors;
  bool measurements_available = true;  // true until the surface says otherwise
  QString measurements_error;
};

// WI-A.454: whether a render() changed what the item shows from its stats (NATIVE presenting or failed, an error, the
// encoding, what can be drawn) since the stats synchronize() last reported. The renderer reports only in
// synchronize(), so such a change asks for one more frame: a picture that stands still brings no other, and the hole
// over the Android sibling (nativeActive) or the host's EMBEDDED fallback would wait for the next unrelated change.
// Counters that change every frame (frames rendered, NATIVE frames, resizes) do not count, so it never loops.
[[nodiscard]] bool stats_need_follow_up_frame(const PictureHostStats& reported, const PictureHostStats& rendered);

// #1986: copies `src` into `held` for the item to draw while an Android NATIVE start waits for its first frame. `held`
// is made again when its size or format differs from `src` (the EMBEDDED texture may be RGBA8 or RGBA16F). Recorded on
// `cb` inside its frame and run at once (QRhi::finish), before a retarget frees `src`. False when nothing was copied.
bool hold_texture_copy(QRhi* rhi, QRhiCommandBuffer* cb, QRhiTexture* src, std::unique_ptr<QRhiTexture>& held);

// #1986 (WI-A.454's M1, Reviewer D): the hole over the Android sibling only over a frame the compositor has shown. A
// returned eglSwapBuffers only queues the buffer; Qt's frame with the hole could reach the display first (black).
[[nodiscard]] inline bool stats_hole_allowed(const PictureHostStats& s) noexcept {
  return s.native && s.native_presented > 0 && s.native_shown;
}
// #1986: presented but not known to be shown yet. The renderer then asks for a frame after every frame, so that a
// still picture also gets there (bounded: the render library counts frame 1 as shown after kFirstFramePresents).
[[nodiscard]] inline bool stats_wait_for_first_frame(const PictureHostStats& s) noexcept {
  return s.native && s.native_presented > 0 && !s.native_shown;
}

// WI-1.474b: the renderer's VideoSurface::pick() of one luma sample of one picture, for the cursor read-out's nit
// value.
struct LuminancePick {
  QPoint sample{-1, -1};         // the sample asked for (PictureHost::luminanceAt); (-1, -1) = none
  std::uint64_t generation = 0;  // ovt::render::Picture::generation of the picture picked
  double nits = -1.0;            // Pick::nits_luminance; -1 when unavailable
  bool operator==(const LuminancePick&) const = default;
};

// One File ▸ Export ▸ Frame as PNG request (WI-2.488): handed to the renderer in synchronize(), written after its next
// frame and reported back with `ok` and `error` through a queued pngExported().
// Shared by the GUI thread (cancelPngExport) and the render thread (the write): under `mutex`, the renderer writes only
// while `cancelled` is false and sets `written` once the file is in place, so a cancel that returns true means the file
// is never written.
struct PngExportTicket {
  std::mutex mutex;
  bool cancelled = false;
  bool written = false;
};

struct PngExportRequest {
  quint64 id = 0;
  QString path;
  int kind = 0;  // render::ExportKind: 0 HdrPng16, 1 SdrPng8
  // PictureHost::pictureEpoch() when the request was made: the renderer refuses to write once another file's
  // pictures are shown (another file became the active one, the file closed, or Compare ▸ Swap A/B). Within one file
  // (playback, stepping, a colour override) it writes the picture in `frame`.
  std::uint64_t epoch = 0;
  // The picture shown when the request was made (#1662), kept alive until it is written: the export renders this
  // picture, not the one the renderer happens to hold when it gets to the request (playback and stepping move on in
  // between).
  std::shared_ptr<const PictureFrame> frame;
  std::shared_ptr<PngExportTicket> ticket = std::make_shared<PngExportTicket>();
  bool ok = false;
  QString error;
};

class PictureHost : public QQuickRhiItem {
  Q_OBJECT
  QML_NAMED_ELEMENT(PictureHost)
  // ViewState (§10.2.3) from the panel. zoom = device pixels per luma sample; 0 (the default) fits the picture into
  // the item and centres it, ignoring panX/panY.
  Q_PROPERTY(double zoom READ zoom WRITE set_zoom NOTIFY viewChanged)
  Q_PROPERTY(double panX READ pan_x WRITE set_pan_x NOTIFY viewChanged)
  Q_PROPERTY(double panY READ pan_y WRITE set_pan_y NOTIFY viewChanged)
  Q_PROPERTY(int planeMode READ plane_mode WRITE set_plane_mode NOTIFY viewChanged)  // 0 YUV, 1 Y, 2 U, 3 V, 4 gray
  Q_PROPERTY(bool showCropped READ show_cropped WRITE set_show_cropped NOTIFY viewChanged)
  Q_PROPERTY(QColor backgroundColor READ background_color WRITE set_background_color NOTIFY viewChanged)
  // FR-GUI-025 (WI-1.472b): the renderer's checkerboard instead of backgroundColor (ViewState.background_checkerboard).
  Q_PROPERTY(
      bool backgroundCheckerboard READ background_checkerboard WRITE set_background_checkerboard NOTIFY viewChanged)
  // The HDR fields of ViewState (§10.2.3), set from the HDR panel's Display tab (HdrView, WI-1.462). Enum values are
  // the indices of render::ToneMap and render::GamutMap.
  Q_PROPERTY(int toneMap READ tone_map WRITE set_tone_map NOTIFY viewChanged)
  Q_PROPERTY(int gamutMap READ gamut_map WRITE set_gamut_map NOTIFY viewChanged)
  Q_PROPERTY(double clipNits READ clip_nits WRITE set_clip_nits NOTIFY viewChanged)
  Q_PROPERTY(double targetPeakOverride READ target_peak_override WRITE set_target_peak_override NOTIFY viewChanged)
  Q_PROPERTY(bool falseColor READ false_color WRITE set_false_color NOTIFY viewChanged)
  Q_PROPERTY(bool gamutClipOverlay READ gamut_clip_overlay WRITE set_gamut_clip_overlay NOTIFY viewChanged)
  Q_PROPERTY(bool dither READ dither WRITE set_dither NOTIFY viewChanged)
  // CompareMode (§10.2.4) from the panel's CompareController (WI-2.486): kind and split_axis are the enum indices.
  // Kind::Single (0) or no slot-B picture shows picture A alone.
  Q_PROPERTY(int compareKind READ compare_kind WRITE set_compare_kind NOTIFY compareChanged)
  Q_PROPERTY(int splitAxis READ split_axis WRITE set_split_axis NOTIFY compareChanged)
  Q_PROPERTY(double splitPosition READ split_position WRITE set_split_position NOTIFY compareChanged)
  Q_PROPERTY(double overlayAlpha READ overlay_alpha WRITE set_overlay_alpha NOTIFY compareChanged)
  Q_PROPERTY(int diffGain READ diff_gain WRITE set_diff_gain NOTIFY compareChanged)
  Q_PROPERTY(bool diffFalseColour READ diff_false_colour WRITE set_diff_false_colour NOTIFY compareChanged)
  Q_PROPERTY(int flickerPeriodMs READ flicker_period_ms WRITE set_flicker_period_ms NOTIFY compareChanged)
  Q_PROPERTY(bool hasPictureB READ has_picture_b NOTIFY compareChanged)
  Q_PROPERTY(bool hasPicture READ has_picture NOTIFY pictureChanged)
  Q_PROPERTY(QString exportBlocker READ export_blocker NOTIFY pictureChanged)
  Q_PROPERTY(int pictureWidth READ picture_width NOTIFY pictureChanged)
  Q_PROPERTY(int pictureHeight READ picture_height NOTIFY pictureChanged)
  // Picture::crop (conformance window / render_size, luma samples); a null rect when the picture has none.
  Q_PROPERTY(QRect crop READ crop NOTIFY pictureChanged)
  // ovt_ColorDescription.transfer of the picture (H.273: 16 PQ, 18 HLG); 0 without one. The Tone-mapped badge
  // (FR-HDR-007, WI-1.468) shows for PQ and HLG input on an SDR output.
  Q_PROPERTY(int pictureTransfer READ picture_transfer NOTIFY pictureChanged)
  // Colour override (FR-HDR-005, WI-1.472a; color_override.h), from the HDR panel's Display tab: H.273 codes, -1 =
  // from the file (range: 0 limited, 1 full). While any is set the host shows with_color_override() of each picture,
  // which a following host (the HDR monitor window) shows too. An A/B swap clears it. pictureTransfer above is the
  // effective transfer; fileColor is the picture's own description ({primaries, transfer, matrix, fullRange,
  // hasDolbyVision}; {} without a picture) and colorOverridden whether the shown picture carries an override (also
  // on a following host, whose own override stays unset).
  Q_PROPERTY(int matrixOverride READ matrix_override WRITE set_matrix_override NOTIFY colorOverrideChanged)
  Q_PROPERTY(int rangeOverride READ range_override WRITE set_range_override NOTIFY colorOverrideChanged)
  Q_PROPERTY(int primariesOverride READ primaries_override WRITE set_primaries_override NOTIFY colorOverrideChanged)
  Q_PROPERTY(int transferOverride READ transfer_override WRITE set_transfer_override NOTIFY colorOverrideChanged)
  Q_PROPERTY(bool colorOverridden READ color_overridden NOTIFY pictureChanged)
  Q_PROPERTY(QVariantMap fileColor READ file_color NOTIFY pictureChanged)
  // The pinned probe and the selection rectangle (luma samples; (-1, -1) / empty = none), drawn by libplacebo's
  // overlay passes (OverlayConfig.probe_x/y, selection_rect; chapter 10 §10.5.6 pass 12, WI-2.436, issue #650).
  Q_PROPERTY(QPoint probe READ probe WRITE set_probe NOTIFY viewChanged)
  Q_PROPERTY(QRect selectionRect READ selection_rect WRITE set_selection_rect NOTIFY viewChanged)
  // The overlay snapshot source (a PictureOverlayFeed, WI-2.481b): the active mode's OverlayConfig and the on-screen
  // frame's FrameAnalysis, drawn with the probe and selection above. Null = probe and selection only.
  Q_PROPERTY(QObject* overlaySource READ overlay_source WRITE set_overlay_source NOTIFY overlaySourceChanged)
  // Renderer state for the status strip and the tests.
  Q_PROPERTY(QString interop READ interop NOTIFY statsChanged)
  Q_PROPERTY(QString lastError READ last_error NOTIFY statsChanged)
  // Where the panel shows `lastError` (render_error.h, #1501): `errorState` replaces the picture (nothing can be
  // drawn); `renderError` is the one-line badge beside a picture that still renders. Either way the code, message and
  // severity make the Diagnostics entry.
  Q_PROPERTY(QString errorState READ error_state NOTIFY statsChanged)
  Q_PROPERTY(QString renderError READ render_error NOTIFY statsChanged)
  Q_PROPERTY(QString renderErrorCode READ render_error_code NOTIFY statsChanged)
  Q_PROPERTY(QString renderErrorMessage READ render_error_message NOTIFY statsChanged)
  Q_PROPERTY(int renderErrorSeverity READ render_error_severity NOTIFY statsChanged)
  // Android (WI-A.454 part b1): the Warning of a NATIVE start that went back to EMBEDDED (RND-0050, RND-0051), for one
  // Diagnostics row; never a badge. Code and message as render_error_view() splits them; "" when none.
  Q_PROPERTY(QString nativeFallbackWarningCode READ native_fallback_warning_code NOTIFY statsChanged)
  Q_PROPERTY(QString nativeFallbackWarningMessage READ native_fallback_warning_message NOTIFY statsChanged)
  // Which fallback it is (the failed host target generation), so that each one makes its row once.
  Q_PROPERTY(QString nativeFallbackWarningId READ native_fallback_warning_id NOTIFY statsChanged)
  // Spec rc126 (#1530): what this renderer cannot draw (PictureHostStats); overlayPassMessage(bit) and
  // measurementsMessage are the RND-0080 Warning text for Diagnostics.
  Q_PROPERTY(quint32 rendererUnavailablePasses READ renderer_unavailable_passes NOTIFY statsChanged)
  Q_PROPERTY(bool measurementsAvailable READ measurements_available NOTIFY statsChanged)
  Q_PROPERTY(QString measurementsMessage READ measurements_message NOTIFY statsChanged)
  Q_PROPERTY(int surfaceResizes READ surface_resizes NOTIFY statsChanged)
  Q_PROPERTY(int framesRendered READ frames_rendered NOTIFY statsChanged)
  // #1986: how the first NATIVE frame on an Android window counts as shown (pictureStateForTest's first=).
  Q_PROPERTY(QString nativeFirstFrame READ native_first_frame NOTIFY statsChanged)
  // #1986: "<drawn>/<leaves>", the NATIVE → EMBEDDED frames that drew the picture (pictureStateForTest's leaves=).
  Q_PROPERTY(QString nativeLeaves READ native_leaves NOTIFY statsChanged)
  // #1986: frames with the hole off while the surface still presented NATIVE (pictureStateForTest's
  // hole_off_while_native=; must stay 0).
  Q_PROPERTY(int holeOffWhileNative READ hole_off_while_native NOTIFY statsChanged)
  // #1986 (SiblingSurfaceTest): the generation of the picture shown (0 = none) and of the one the last NATIVE present
  // drew, so that a test can tell a stale NATIVE frame (the renderer drew an old picture) from an early sample.
  Q_PROPERTY(QString pictureGenerationForTest READ picture_generation_for_test NOTIFY pictureChanged)
  Q_PROPERTY(QString nativePictureGenerationForTest READ native_picture_generation_for_test NOTIFY statsChanged)
  // NATIVE presents without an error since the last retarget to NATIVE, as the renderer last reported them (one
  // frame late). SiblingSurfaceTest waits for it to grow before a screenshot (#1968).
  Q_PROPERTY(int nativeFramesPresented READ native_frames_presented NOTIFY statsChanged)
  // CLOCK_MONOTONIC nanoseconds of the synchronize() in which nativeActive last turned true (0 while it is false):
  // SiblingSurfaceTest finds the window frame that cuts the hole in SurfaceFlinger's timestamps from it (#1968).
  Q_PROPERTY(qint64 nativeActiveAtNs READ native_active_at_ns NOTIFY statsChanged)
  // NATIVE mode (WI-1.463): the host whose target the renderer follows (null = always EMBEDDED), whether the surface
  // presents there now, and the surface's output encoding (DisplayCaps.outputEncoding, the status bar).
  Q_PROPERTY(ovt::app::NativeSurfaceHost* nativeHost READ native_host WRITE set_native_host NOTIFY nativeHostChanged)
  Q_PROPERTY(bool nativeActive READ native_active NOTIFY statsChanged)
  Q_PROPERTY(QString outputEncoding READ output_encoding NOTIFY statsChanged)
  // HDR monitor window (WI-1.463b, §11.2.1): the host whose picture this one shows (the main window's Picture). Every
  // picture the followed host takes (set_picture, the A/B swap) is set here in the same event-loop turn, so this
  // item's next frame shows it and the frame is decoded once. null = the host is fed on its own.
  Q_PROPERTY(ovt::app::PictureHost* follow READ follow WRITE set_follow NOTIFY followChanged)

 public:
  explicit PictureHost(QQuickItem* parent = nullptr);
  ~PictureHost() override;
  PictureHost(const PictureHost&) = delete;
  PictureHost& operator=(const PictureHost&) = delete;
  PictureHost(PictureHost&&) = delete;
  PictureHost& operator=(PictureHost&&) = delete;

  // The picture to show; nullptr clears it (the item then shows the background). GUI thread.
  void set_picture(std::shared_ptr<const PictureFrame> frame);
  // The picture shown: the one set, or its colour-override view (with_color_override) while an override is set.
  [[nodiscard]] std::shared_ptr<const PictureFrame> picture() const { return frame_; }

  [[nodiscard]] int matrix_override() const noexcept { return override_.matrix; }
  void set_matrix_override(int code) { set_override(ColorField::Matrix, override_.matrix, code); }
  [[nodiscard]] int range_override() const noexcept { return override_.range; }
  void set_range_override(int code) { set_override(ColorField::Range, override_.range, code); }
  [[nodiscard]] int primaries_override() const noexcept { return override_.primaries; }
  void set_primaries_override(int code) { set_override(ColorField::Primaries, override_.primaries, code); }
  [[nodiscard]] int transfer_override() const noexcept { return override_.transfer; }
  void set_transfer_override(int code) { set_override(ColorField::Transfer, override_.transfer, code); }
  [[nodiscard]] bool color_overridden() const noexcept { return frame_ != nullptr && frame_->color_overridden; }
  [[nodiscard]] QVariantMap file_color() const;

  [[nodiscard]] double zoom() const noexcept { return zoom_; }
  void set_zoom(double zoom);
  [[nodiscard]] double pan_x() const noexcept { return pan_x_; }
  void set_pan_x(double x);
  [[nodiscard]] double pan_y() const noexcept { return pan_y_; }
  void set_pan_y(double y);
  [[nodiscard]] int plane_mode() const noexcept { return plane_mode_; }
  void set_plane_mode(int mode);
  [[nodiscard]] bool show_cropped() const noexcept { return show_cropped_; }
  void set_show_cropped(bool on);
  [[nodiscard]] QColor background_color() const { return background_; }
  void set_background_color(const QColor& color);
  [[nodiscard]] bool background_checkerboard() const noexcept { return background_checkerboard_; }
  void set_background_checkerboard(bool on) { set_view(background_checkerboard_, on); }
  [[nodiscard]] int tone_map() const noexcept { return tone_map_; }
  void set_tone_map(int value) { set_view(tone_map_, value); }
  [[nodiscard]] int gamut_map() const noexcept { return gamut_map_; }
  void set_gamut_map(int value) { set_view(gamut_map_, value); }
  [[nodiscard]] double clip_nits() const noexcept { return clip_nits_; }
  void set_clip_nits(double value) { set_view(clip_nits_, value); }
  [[nodiscard]] double target_peak_override() const noexcept { return target_peak_override_; }
  void set_target_peak_override(double value) { set_view(target_peak_override_, value); }
  [[nodiscard]] bool false_color() const noexcept { return false_color_; }
  void set_false_color(bool on) { set_view(false_color_, on); }
  [[nodiscard]] bool gamut_clip_overlay() const noexcept { return gamut_clip_overlay_; }
  void set_gamut_clip_overlay(bool on) { set_view(gamut_clip_overlay_, on); }
  [[nodiscard]] bool dither() const noexcept { return dither_; }
  void set_dither(bool on) { set_view(dither_, on); }

  [[nodiscard]] QPoint probe() const noexcept { return probe_; }
  void set_probe(QPoint p) {
    set_view(probe_, p.x() >= 0 && p.y() >= 0 ? p : QPoint(-1, -1));
    if (probe_.x() < 0) {
      previous_.reset();  // WI-1.475: the previous picture is kept only while a probe is pinned
      previous_pending_ = false;
    }
  }
  [[nodiscard]] QRect selection_rect() const noexcept { return selection_rect_; }
  void set_selection_rect(QRect r) { set_view(selection_rect_, r.width() > 0 && r.height() > 0 ? r : QRect()); }

  [[nodiscard]] bool has_picture() const noexcept { return frame_ != nullptr; }

  [[nodiscard]] QObject* overlay_source() const { return overlay_object_; }
  // `source` must be a QObject that is also an OverlaySnapshotSource and has a snapshotChanged() signal; anything
  // else clears the source.
  void set_overlay_source(QObject* source);

  // ---- Compare (slot B) ------------------------------------------------------------------------------------------
  [[nodiscard]] int compare_kind() const noexcept { return compare_kind_; }
  void set_compare_kind(int kind);
  [[nodiscard]] int split_axis() const noexcept { return split_axis_; }
  void set_split_axis(int axis);
  [[nodiscard]] double split_position() const noexcept { return split_position_; }
  void set_split_position(double fraction);
  [[nodiscard]] double overlay_alpha() const noexcept { return overlay_alpha_; }
  void set_overlay_alpha(double alpha);
  [[nodiscard]] int diff_gain() const noexcept { return diff_gain_; }
  void set_diff_gain(int gain);
  [[nodiscard]] bool diff_false_colour() const noexcept { return diff_false_colour_; }
  void set_diff_false_colour(bool on);
  [[nodiscard]] int flicker_period_ms() const noexcept { return flicker_period_ms_; }
  void set_flicker_period_ms(int ms);
  [[nodiscard]] bool has_picture_b() const noexcept { return frame_b_ != nullptr; }
  [[nodiscard]] std::shared_ptr<const PictureFrame> picture_b() const { return frame_b_; }
  // Slot B from a decoded picture (the reference file's frame); nullptr clears it.
  void set_picture_b(std::shared_ptr<const PictureFrame> frame);
  // "Set as B from memory": copies the shown picture into slot B under a new generation, so B keeps this frame while
  // A moves on. False without a picture.
  Q_INVOKABLE bool snapshotAsB();
  // `X`: exchanges the pictures of slots A and B.
  Q_INVOKABLE void swapAB();
  Q_INVOKABLE void clearB();
  [[nodiscard]] int picture_width() const noexcept;
  [[nodiscard]] int picture_transfer() const noexcept {
    return frame_ != nullptr ? static_cast<int>(frame_->picture.color.transfer) : 0;
  }
  [[nodiscard]] int picture_height() const noexcept;
  [[nodiscard]] QRect crop() const;
  // The [Y, U, V] code values of the picture at luma sample (x, y) (chroma: the sample covering it), for the Picture
  // panel's read-out (WI-1.456); [] outside the picture or without one. Read from the CPU copy of the frame, so it
  // works before VideoSurface::pick() exists (WI-2.435).
  Q_INVOKABLE [[nodiscard]] QVariantList codeValues(int x, int y) const;
  // WI-1.475 (FR-PLN-004): the same for the frame before this one in the current order (`displayOrder`: display
  // index − 1, else decode index − 1), while a probe is pinned; [] when that frame is not kept. The host keeps the
  // picture that went off screen when it is that frame (a forward single step), and the decode feed hands over frame
  // n−1 after a back-step, a seek or a pin (WI-1.475b, #1947, set_previous_picture()). Released when the probe is
  // unpinned, the picture is cleared or a new file begins.
  Q_INVOKABLE [[nodiscard]] QVariantList previousCodeValues(int x, int y, bool displayOrder) const;
  // WI-1.475b: whether previousCodeValues() has a frame to read in `displayOrder`.
  [[nodiscard]] bool has_previous_for(bool display_order) const;
  // WI-1.475b: the frame n−1 the decode feed decoded on demand. Ignored (false) unless a probe is pinned and the frame
  // is the one before the shown picture in display or decode order, so a late picture of an earlier request is
  // dropped.
  bool set_previous_picture(std::shared_ptr<const PictureFrame> frame);
  // WI-1.475b: the decode of frame n−1 is running (the Selection Info rows show their muted "decoding" line).
  Q_PROPERTY(bool previousPending READ previous_pending NOTIFY previousChanged)
  [[nodiscard]] bool previous_pending() const noexcept { return previous_pending_; }
  void set_previous_pending(bool pending);
  // File ▸ Export ▸ Frame as PNG (WI-2.488, chapter 10 §10.8): after its next frame the renderer writes `path` with
  // VideoSurface::export_png(kind, the ViewState of that frame); kind 0 = HdrPng16, 1 = SdrPng8. Returns the request id
  // (> 0), or 0 without a picture, while exportBlocker is set, or for another kind; pngExported(id, ok, error) follows
  // on the GUI thread.
  Q_INVOKABLE quint64 requestPngExport(const QString& path, int kind);
  // Withdraws a Frame as PNG request whose export failed on the caller's side (timeout, another file active, file
  // closed). true: the file is not written and never will be; false: it was already written (or `id` is unknown), and
  // its pngExported() is on its way. pngExported() may still follow a cancelled request, with an error.
  Q_INVOKABLE bool cancelPngExport(quint64 id);
  // The source of the pictures: bumped when the pictures that follow come from another file or none
  // (beginPictureSource(), a cleared picture, Compare ▸ Swap A/B, another followed host). A Frame as PNG request
  // is written only while the epoch is the one it was made in.
  [[nodiscard]] std::uint64_t pictureEpoch() const { return picture_epoch_; }
  // Called by the decode feed (by name) when its stream changes (Switch File, Close File): the next picture is another
  // file's. Until it arrives the old file's picture stays on screen, and exportBlocker says why nothing exports.
  Q_INVOKABLE void beginPictureSource();
  // Why Frame as PNG and Plane cannot export now although a picture is shown, "" when they can: the active file
  // changed and its first picture is still decoding (the one shown is the previous file's).
  [[nodiscard]] QString export_blocker() const;
  // File ▸ Export ▸ Plane as PGM/Y4M (WI-2.488b, chapter 10 §10.8): ovt_picture_export_plane() of the shown picture's
  // CPU samples, synchronously on the GUI thread; `format` is "pgm" (plane 0..2) or "y4m" (plane < 0). Returns "" on
  // success, else the error ("No picture is shown.", or the core's last-error message).
  Q_INVOKABLE [[nodiscard]] QString exportPlane(int plane, const QString& format, const QString& path) const;
  // WI-1.474b (§11.2.4 cursor read-out): the `nits_luminance` that VideoSurface::pick() returns at luma sample (x, y)
  // of the shown picture, or -1 while it is unknown (no renderer or picture, the sample is not drawn, a colour system
  // the probe does not convert, or the renderer has not picked that sample of this picture yet). The surface lives on
  // the render thread, so this asks the renderer to pick (x, y) after its next frame and answers from the last pick;
  // luminanceChanged() follows when a new answer arrives.
  Q_INVOKABLE double luminanceAt(int x, int y);

  [[nodiscard]] QString interop() const { return stats_.interop; }
  [[nodiscard]] QString last_error() const { return stats_.error; }
  [[nodiscard]] QString error_state() const { return render_error_view(stats_.error, stats_.no_picture).state; }
  [[nodiscard]] QString render_error() const { return render_error_view(stats_.error, stats_.no_picture).badge; }
  [[nodiscard]] QString render_error_code() const { return render_error_view(stats_.error, stats_.no_picture).code; }
  [[nodiscard]] QString render_error_message() const {
    return render_error_view(stats_.error, stats_.no_picture).message;
  }
  [[nodiscard]] QString native_fallback_warning_code() const {
    return render_error_view(stats_.fallback_warning, false).code;
  }
  [[nodiscard]] QString native_fallback_warning_id() const {
    return stats_.fallback_warning.isEmpty() ? QString() : QString::number(stats_.native_failed);
  }
  [[nodiscard]] QString native_fallback_warning_message() const {
    return render_error_view(stats_.fallback_warning, false).message;
  }
  [[nodiscard]] int render_error_severity() const {
    return render_error_view(stats_.error, stats_.no_picture).severity;
  }
  // Test seam (WI-A.454): from the next frame on, the renderer itself sets its error to `error` at the end of each
  // render(), after the synchronize() that reported its stats, as a NATIVE present or failure does on Android. ""
  // ends it. For the follow-up frame test (stats_need_follow_up_frame) on every RHI backend.
  void setRenderErrorForTest(const QString& error);
  // Test seam (#1501): replaces the renderer's error and no-picture flag in every later report, and gives the host a
  // 16 x 16 all-zero picture when it has none, so a QML test can drive the panel's error display without a failing GPU.
  // An empty `error` with `noPicture` false ends the override.
  Q_INVOKABLE void setRendererStateForTest(const QString& error, bool noPicture);
  // Test seam (WI-A.454, SiblingSurfaceTest): a 64 x 36 BT.2020 PQ 4:2:0 picture of `bitDepth` (8 to 16) bits,
  // limited range, luma `code` everywhere and neutral chroma, as if decoded, for a picture no file gives (a 12-bit one
  // on a Y4M stream, which has no playback decoder: Codec::Unknown). The next decoded picture replaces it.
  Q_INVOKABLE void showTestPictureForTest(int bitDepth, int code);
  // Test seam (WI-A.454 part b, Reviewer D's P6): the WI-0.052 PQ (or, with `hlg`, HLG) test pattern of
  // android/app/src/main/cpp/hdr_frame.h as a decoded picture, so that the WI-A.401b device tests run on PictureHost's
  // one VideoSurface with a deterministic source as well as a decoded clip. Android only; elsewhere it does nothing.
  Q_INVOKABLE void showPatternPictureForTest(bool hlg);
  [[nodiscard]] quint32 renderer_unavailable_passes() const noexcept { return stats_.unavailable_passes; }
  [[nodiscard]] bool measurements_available() const noexcept { return stats_.measurements_available; }
  [[nodiscard]] QString measurements_message() const;
  // "RND-0080 overlay pass fill unavailable: <reason>" for one OverlayPass bit; "" while that pass is available.
  Q_INVOKABLE [[nodiscard]] QString overlayPassMessage(quint32 passBit) const;
  // Test seam (WI-A.408a AT3): adds `unavailablePasses` (reason "forced by the test") and, when `measurements` is
  // false, a missing measurement capability to every later report, as the render tests' forced-failure hook does.
  Q_INVOKABLE void setRendererCapsForTest(quint32 unavailablePasses, bool measurements);
  [[nodiscard]] int surface_resizes() const noexcept { return stats_.surface_resizes; }
  [[nodiscard]] int frames_rendered() const noexcept { return stats_.frames_rendered; }
  [[nodiscard]] QString native_first_frame() const { return stats_.native_first; }
  [[nodiscard]] int hole_off_while_native() const noexcept { return stats_.hole_off_while_native; }
  // As strings: QML numbers are doubles, and the generations are 64-bit.
  [[nodiscard]] QString picture_generation_for_test() const {
    return QString::number(frame_ != nullptr ? frame_->picture.generation : 0);
  }
  [[nodiscard]] QString native_picture_generation_for_test() const { return QString::number(stats_.native_picture); }
  [[nodiscard]] QString native_leaves() const {
    return QStringLiteral("%1/%2").arg(stats_.native_leaves_drawn).arg(stats_.native_leaves);
  }
  [[nodiscard]] int native_frames_presented() const noexcept { return stats_.native_presented; }
  [[nodiscard]] qint64 native_active_at_ns() const noexcept { return native_active_at_ns_; }
  [[nodiscard]] NativeSurfaceHost* native_host() const { return native_host_; }
  void set_native_host(NativeSurfaceHost* host);
  // WI-A.454 (D's M1), #1986: NATIVE, at least one frame presented without an error since the retarget, and the first
  // of them shown by the compositor, so that the hole over the Android sibling is never cut over a window that shows
  // nothing yet.
  [[nodiscard]] bool native_active() const noexcept { return stats_hole_allowed(stats_); }
  [[nodiscard]] QString output_encoding() const { return stats_.encoding; }
  [[nodiscard]] const PictureHostStats& stats() const noexcept { return stats_; }
  [[nodiscard]] PictureHost* follow() const { return follow_; }
  void set_follow(PictureHost* source);

  // Called by the renderer during synchronize() (GUI thread blocked); the change signal is queued to the GUI thread.
  void report_stats(const PictureHostStats& reported);
  // Called by the renderer during synchronize(): its last pick of the sample luminanceAt() asked for (WI-1.474b).
  void report_luminance(const LuminancePick& picked);
  // Called by the renderer: in synchronize(), the requests it takes; on the render thread, the ones it finished
  // (pngExported() follows on the GUI thread while `host` lives).
  [[nodiscard]] std::vector<PngExportRequest> take_png_exports();
  static void report_png_exports(const QPointer<PictureHost>& host, std::vector<PngExportRequest> done);
  // Called on the render thread (WI-A.454): one more frame for `host`, if it still exists (stats_need_follow_up_frame).
  static void request_frame(const QPointer<PictureHost>& host);
  // On the GUI thread, when the finished requests arrive: forgets their tickets.
  void forget_png_exports(const std::vector<PngExportRequest>& done);

 Q_SIGNALS:
  void viewChanged();
  void colorOverrideChanged();
  void compareChanged();
  void pictureChanged();
  // WI-1.475b: the frame before the shown one arrived, or its decode started or stopped.
  void previousChanged();
  void statsChanged();
  void nativeHostChanged();
  void overlaySourceChanged();
  void followChanged();
  void pngExported(quint64 id, bool ok, const QString& error);
  void luminanceChanged();  // WI-1.474b: luminanceAt() may answer differently (queued from the renderer)
  // A NATIVE start went back to EMBEDDED (RND-0002, a render error, or Android's §10.4.3 SDR start). The display's
  // caps may have changed with it: on Android the renderer turns HDR off for the process (RND-0050), which
  // display_probe() then reports, so the Picture panel re-probes DisplayCaps (WI-A.454 part b1).
  void nativeFellBack();

 protected:
  QQuickRhiItemRenderer* createRenderer() override;
  void timerEvent(QTimerEvent* event) override;

 private:
  friend class PictureHostRenderer;

  template <typename T>
  void set_view(T& field, T value) {
    if (field == value) {
      return;
    }
    field = value;
    Q_EMIT viewChanged();
    update();
  }

  void set_compare(int& field, int value);
  void update_flicker_timer();
  void set_override(ColorField field, int& slot, int code);
  // frame_ from source_ and override_; a view under a new generation whenever an override is or was applied.
  void apply_override();
  void push_content_light();  // WI-A.404b

  std::shared_ptr<const PictureFrame> source_;  // the picture set (set_picture, the A/B swap)
  std::shared_ptr<const PictureFrame> frame_;   // the picture shown: source_ or its colour-override view
  ColorOverride override_;
  std::shared_ptr<const PictureFrame> frame_b_;
  int compare_kind_ = 0;
  int split_axis_ = 0;
  double split_position_ = 0.5;
  double overlay_alpha_ = 0.5;
  int diff_gain_ = 1;
  bool diff_false_colour_ = false;
  int flicker_period_ms_ = 500;
  int flicker_timer_ = 0;
  double zoom_ = 0.0;
  double pan_x_ = 0.0;
  double pan_y_ = 0.0;
  int plane_mode_ = 0;
  bool show_cropped_ = true;
  QColor background_{0x20, 0x20, 0x20};  // ViewState::background_rgba default 0x202020FF
  bool background_checkerboard_ = false;
  int tone_map_ = 0;   // ToneMap::Auto
  int gamut_map_ = 0;  // GamutMap::Perceptual
  double clip_nits_ = 1000.0;
  double target_peak_override_ = 0.0;
  bool false_color_ = false;
  bool gamut_clip_overlay_ = false;
  bool dither_ = true;
  QPoint probe_{-1, -1};
  // WI-1.475: the picture shown before source_ (while a probe is pinned).
  std::shared_ptr<const PictureFrame> previous_;
  bool previous_pending_ = false;  // WI-1.475b
  QRect selection_rect_;
  QPoint luminance_wanted_{-1, -1};  // WI-1.474b: the sample the renderer picks after each frame
  LuminancePick luminance_;          // its last pick, as synchronize() reported it
  PictureHostStats stats_;
  qint64 native_active_at_ns_ = 0;   // see nativeActiveAtNs
  PictureHostStats renderer_stats_;  // as the renderer last reported them, before setRendererStateForTest()
  std::optional<std::pair<QString, bool>> test_renderer_state_;  // setRendererStateForTest(): error, no_picture
  QString render_error_for_test_;                                // setRenderErrorForTest()
  std::optional<std::pair<quint32, bool>> test_caps_;            // setRendererCapsForTest(): passes, measurements
  std::vector<PngExportRequest> png_exports_;                    // requested, not yet taken by the renderer
  QHash<quint64, std::shared_ptr<PngExportTicket>> png_taken_;   // taken by the renderer, not yet reported
  quint64 next_png_export_ = 0;
  std::uint64_t picture_epoch_ = 0;
  int epoch_reason_ = 0;                  // why picture_epoch_ last moved: 0 another source, 1 Compare > Swap A/B
  bool awaiting_source_picture_ = false;  // beginPictureSource() called, the new source's first picture not yet set
  std::uint64_t follow_epoch_ = 0;        // the followed host's pictureEpoch() last seen (set_follow)
  QPointer<QObject> overlay_object_;
  OverlaySnapshotSource* overlay_source_ = nullptr;
  QMetaObject::Connection overlay_connection_;
  QPointer<NativeSurfaceHost> native_host_;
  QMetaObject::Connection native_target_connection_;
  QMetaObject::Connection native_refresh_connection_;
  QPointer<PictureHost> follow_;
  QMetaObject::Connection follow_connection_;
  QMetaObject::Connection follow_destroyed_connection_;
};

}  // namespace ovt::app

#endif  // OVT_APP_PICTURE_HOST_H
