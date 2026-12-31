// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NativeSurfaceHost (chapter 11 §11.2.1, §11.10 WI-1.463; chapter 10 §10.1.2, §10.4.1): the NATIVE-mode host of the
// Picture panel on desktop. While HDR output is requested on an HDR-capable display it creates a child QWindow of the
// panel's window (a MetalSurface window on macOS), keeps it on top of the PictureHost item, and describes it as the
// NATIVE DisplayTarget that PictureHost's renderer hands to VideoSurface::retarget(). Otherwise the child window is
// hidden and the target is EMBEDDED (the PictureHost's offscreen texture).
//
//   1. Lifecycle: the child window is created the first time NATIVE mode is entered with the parent window exposed
//      (winId() forces the native window, §10.11 WI-1.406 pitfalls), then only shown and hidden; it dies with the host.
//      The platform part (the window's surface type, the native handle) is a NativeWindowBackend: macOS in
//      platform/mac_native_host.mm, Linux (a VulkanSurface window, WI-4.450b) in platform/linux_child_window.cpp;
//      other platforms have none, so `available` is false there and the host stays EMBEDDED.
//      Android (WI-A.454, platform/android_native_host.cpp) has an *external* backend: no child QWindow; the window is
//      the HDR sibling (a Kotlin SurfaceView below the Qt view, §11.5.5), positioned by the shell. The host claims it
//      while it wants NATIVE, and the window reaches the renderer through an ExternalWindowHandover, because its
//      owner is the Android UI thread, not the GUI thread. The Qt picture area becomes a transparent hole while the
//      renderer presents to it (PictureView.qml).
//   2. Geometry: the item's rect mapped to the scene (Window.contentItem coordinates, device-independent pixels) is
//      the child window's geometry; the drawable is that size times the window's devicePixelRatio. It is re-mapped on
//      every x/y/width/height change of the item and of each ancestor, and on a parent or window change.
//   3. Popup rule (§11.5.5 item 3 on desktop; SPEC-ASSUMPTION(#702): only popups over the picture count, and an
//      unfocused window keeps NATIVE mode): while any popup, menu or dialog is open (a visible child of
//      Overlay.overlay) or the item is not visible (tab not current, area hidden), or the panel says so through
//      setVisible(false), the child window is hidden and the target goes back to EMBEDDED. Popups are not given
//      Popup.Window: one rule for every Qt version and for every popup of the shell. With an external backend
//      (Android) any open popup counts, wherever it is; §11.5.5 item 3: a ToolTip only over the picture.
//   4. The host is per Picture panel and maps through the panel's own window, so the Picture panel of the HDR monitor
//      window (§11.2.1, WI-1.463b) gets its own child window on the display it is on, with its own request and display
//      description (PictureView.qml `monitor`, HdrMonitorWindow).
//
// The host lives on the GUI thread. The renderer reads target() in QQuickRhiItemRenderer::synchronize() (GUI thread
// blocked) and calls VideoSurface::retarget() on the render thread when `generation` changed.

#ifndef OVT_APP_NATIVE_SURFACE_HOST_H
#define OVT_APP_NATIVE_SURFACE_HOST_H

#include <QtQml/qqmlregistration.h>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QRect>
#include <QString>
#include <QSurface>
#include <QTimer>
#include <QWindow>

#include <cstdint>
#include <functional>
#include <memory>

namespace ovt::app {

class ExternalWindowHandover;

// The window-system part of a NATIVE target (step 1). Implementations: platform/mac_native_host.mm; tests.
class NativeWindowBackend {
 public:
  NativeWindowBackend() = default;
  NativeWindowBackend(const NativeWindowBackend&) = delete;
  NativeWindowBackend& operator=(const NativeWindowBackend&) = delete;
  NativeWindowBackend(NativeWindowBackend&&) = delete;
  NativeWindowBackend& operator=(NativeWindowBackend&&) = delete;
  virtual ~NativeWindowBackend() = default;

  // The surface type of the child window (macOS: QSurface::MetalSurface).
  [[nodiscard]] virtual QSurface::SurfaceType surface_type() const = 0;
  // The render::DisplayTarget::Kind of the target (chapter 10 §10.2.2; macOS: Kind::MetalLayer = 1).
  [[nodiscard]] virtual int target_kind() const = 0;
  // DisplayTarget::native for `window`, whose native window exists (macOS: the CAMetalLayer* Qt made for the view);
  // nullptr when it cannot be had (the host then stays EMBEDDED and reports `error`).
  [[nodiscard]] virtual void* native_handle(QWindow& window, QString& error) = 0;
  // DisplayTarget::native2 for `window` after native_handle() succeeded (Linux: the VkInstance of the VkSurfaceKHR).
  [[nodiscard]] virtual void* native_handle2(QWindow& /*window*/) { return nullptr; }
  // Called once on the new child window before its native window is created (Linux: the parent's QVulkanInstance).
  virtual void prepare(QWindow& /*child*/, QWindow& /*parent*/) {}

  // ---- External backends (Android, WI-A.454): the window exists outside Qt; no child QWindow is made. ----
  [[nodiscard]] virtual bool external() const { return false; }
  // The host owns the window and wants it (true), or lets it go or never had it (false). GUI thread. The backend tells
  // the host when the window becomes usable or goes away through the callback of set_listener(), and tells every
  // host (theirs too) when an owner lets it go, so that another host that wants it can claim it.
  virtual void set_claimed(bool /*claimed*/) {}
  // The handover the renderer takes the window from, and the window's current state (GUI thread).
  [[nodiscard]] virtual ExternalWindowHandover* handover() { return nullptr; }
  [[nodiscard]] virtual bool window_ready() const { return false; }
  [[nodiscard]] virtual int window_width() const { return 0; }
  [[nodiscard]] virtual int window_height() const { return 0; }
  // The display's HDR state as the backend knows it (Android: the Kotlin DisplayCaps of the sibling's display, and
  // libovt-render's process-wide HDR-disabled flag): replaces the hdrCapable/encoding inputs. encoding: see
  // NativeTargetDesc::encoding.
  [[nodiscard]] virtual bool display_hdr_capable() const { return false; }
  [[nodiscard]] virtual int display_encoding() const { return 0; }
  // Called (GUI thread) when window_ready(), the size or the display changed. One listener: the host.
  // By value: the backends move it into place.
  virtual void set_listener(std::function<void()> /*changed*/) {}  // NOLINT(performance-unnecessary-value-param)
  // WI-A.404b (FR-AND-003, §10.4.3): the content light of the picture the window shows (GUI thread). `hdr`: an HDR
  // picture (PQ or HLG) is presented to the window; `peak_nits`: its peak, 0 = unknown. Android passes it to Kotlin
  // (SiblingWindow.setContentLight), which asks the compositor for min(peak / 203, layout cap).
  // SPEC-ASSUMPTION(#2057): WI-A.404b step 1 needs this native hop; its notes say "Android Kotlin only".
  virtual void set_content_light(bool /*hdr*/, float /*peak_nits*/) {}
};

// WI-A.404b step 1: what a picture tells the compositor about its brightness. `hdr`: the transfer is PQ (16) or HLG
// (18); `peak_nits`: CTA-861.3 MaxCLL, else the ST 2086 mastering maximum luminance, else 0 (unknown) (FR-HDR-011).
struct ContentLight {
  bool hdr = false;
  float peak_nits = 0.0F;
  bool operator==(const ContentLight&) const = default;
};
// From the picture's ovt_ColorDescription fields (transfer, max_cll in cd/m², mdcv_max_luminance in 0.0001 cd/m²).
ContentLight content_light_of(int transfer, unsigned max_cll, unsigned mdcv_max_luminance);

// This platform's backend (macOS: mac_native_host.mm), or nullptr where phase 1 has none.
std::unique_ptr<NativeWindowBackend> make_platform_native_backend();

// What the renderer needs to retarget (chapter 10 §10.2.2 DisplayTarget fields), without the render headers.
struct NativeTargetDesc {
  bool native = false;      // false: EMBEDDED (OffscreenTexture of the item's size)
  int kind = 0;             // render::DisplayTarget::Kind when native
  void* handle = nullptr;   // DisplayTarget::native
  void* handle2 = nullptr;  // DisplayTarget::native2 (Linux: the VkInstance)
  int width = 0;            // drawable size in device pixels
  int height = 0;
  double device_pixel_ratio = 1.0;
  bool hdr_capable = false;  // DisplayCaps.hdr_capable (display_probe(), §10.4.5)
  double headroom = 1.0;     // DisplayCaps.headroom
  int encoding = 0;          // HdrView.macEncoding: 0 ScRgbLinear16F (default), 1 Pq10 ("System PQ pass-through");
                             // a Kind::VulkanSurface target (Linux) always asks for Pq10 (§10.4.2); Android
                             // (Kind::AndroidWindow): 1 Pq10, 2 Hlg10 (§10.4.3 rule), never 0
  ExternalWindowHandover* handover = nullptr;  // external backends: the renderer takes the window from here per frame
                                               // (handle is then unused)
  std::uint64_t generation = 0;  // bumped on every change; the renderer retargets when it differs from its own
};

class NativeSurfaceHost : public QObject {
  Q_OBJECT
  QML_ELEMENT
  // The item the child window covers (the PictureHost).
  Q_PROPERTY(QQuickItem* item READ item WRITE set_item NOTIFY itemChanged)
  // Overlay.overlay of the item's window: a visible child = an open popup (step 3).
  Q_PROPERTY(QQuickItem* overlay READ overlay WRITE set_overlay NOTIFY overlayChanged)
  // HDR output requested (View ▸ HDR output, Ctrl+H, the HDR panel toggle: HdrView.hdrOutput).
  Q_PROPERTY(bool requested READ requested WRITE set_requested NOTIFY stateChanged)
  // The display description from DisplayCaps; NATIVE mode needs hdrCapable (R-ARCH-2).
  Q_PROPERTY(bool hdrCapable READ hdr_capable WRITE set_hdr_capable NOTIFY stateChanged)
  Q_PROPERTY(double headroom READ headroom WRITE set_headroom NOTIFY stateChanged)
  Q_PROPERTY(int encoding READ encoding WRITE set_encoding NOTIFY stateChanged)
  // A platform backend exists (macOS; Linux with a Vulkan-enabled Qt).
  Q_PROPERTY(bool available READ available CONSTANT)
  // The target is NATIVE: the child window is shown over the item.
  Q_PROPERTY(bool native READ native NOTIFY stateChanged)
  // NATIVE is requested but held back by the popup rule.
  Q_PROPERTY(bool suppressed READ suppressed NOTIFY stateChanged)
  Q_PROPERTY(bool popupOpen READ popup_open NOTIFY stateChanged)
  // The child window's geometry in the parent window (device-independent pixels).
  Q_PROPERTY(QRect geometry READ geometry NOTIFY geometryChanged)
  // Why NATIVE mode is not possible right now; "" when it is or was not requested.
  Q_PROPERTY(QString error READ error NOTIFY stateChanged)

 public:
  // The platform's backend.
  explicit NativeSurfaceHost(QObject* parent = nullptr);
  // `backend` may be nullptr (no NATIVE target on this platform).
  NativeSurfaceHost(std::unique_ptr<NativeWindowBackend> backend, QObject* parent);
  ~NativeSurfaceHost() override;
  NativeSurfaceHost(const NativeSurfaceHost&) = delete;
  NativeSurfaceHost& operator=(const NativeSurfaceHost&) = delete;
  NativeSurfaceHost(NativeSurfaceHost&&) = delete;
  NativeSurfaceHost& operator=(NativeSurfaceHost&&) = delete;

  // Re-evaluates the mode from the inputs and switches EMBEDDED <-> NATIVE: shows or hides the child window and
  // publishes a new target() (the renderer then calls VideoSurface::retarget()).
  Q_INVOKABLE void retarget();
  // The child window's geometry in device-independent pixels of the parent window (normally from the item's mapped
  // rect; the panel or a test may set it directly). An empty rect hides the child window.
  Q_INVOKABLE void setGeometry(const QRect& rect);
  // The panel's own visibility input to the popup rule; false hides the child window.
  Q_INVOKABLE void setVisible(bool visible);
  // The renderer could not retarget to NATIVE (VideoSurface::last_error()): back to EMBEDDED until the request or the
  // display changes. GUI thread.
  Q_INVOKABLE void reportNativeFailure(const QString& error);

  [[nodiscard]] QQuickItem* item() const { return item_; }
  void set_item(QQuickItem* item);
  [[nodiscard]] QQuickItem* overlay() const { return overlay_; }
  void set_overlay(QQuickItem* overlay);
  [[nodiscard]] bool requested() const noexcept { return requested_; }
  void set_requested(bool on);
  [[nodiscard]] bool hdr_capable() const noexcept { return hdr_capable_; }
  void set_hdr_capable(bool on);
  [[nodiscard]] double headroom() const noexcept { return headroom_; }
  void set_headroom(double headroom);
  [[nodiscard]] int encoding() const noexcept { return encoding_; }
  void set_encoding(int encoding);
  [[nodiscard]] bool available() const noexcept { return backend_ != nullptr; }
  [[nodiscard]] bool native() const noexcept { return target_.native; }
  [[nodiscard]] bool suppressed() const;
  [[nodiscard]] bool popup_open() const noexcept { return popup_open_; }
  [[nodiscard]] QRect geometry() const { return geometry_; }
  [[nodiscard]] QString error() const { return error_; }

  // WI-A.404b: the content light of the picture the item shows (PictureHost, GUI thread). Forwarded to an external
  // backend only while this host presents NATIVE; an EMBEDDED picture is tone-mapped in Qt, so no HDR content is
  // shown and the backend hears {} once when this host leaves NATIVE (the cap is then asked for, §10.4.3).
  void set_content_light(ContentLight light);
  [[nodiscard]] ContentLight content_light() const noexcept { return content_; }

  // The current target; read by the renderer during synchronize().
  [[nodiscard]] const NativeTargetDesc& target() const noexcept { return target_; }
  // The child window (nullptr until NATIVE mode was first entered); for tests and the platform glue.
  [[nodiscard]] QWindow* childWindow() const { return child_.data(); }
  // The item's rect in the scene (Window.contentItem coordinates), rounded to whole device-independent pixels.
  [[nodiscard]] static QRect mappedRect(const QQuickItem& item);

 Q_SIGNALS:
  void itemChanged();
  void overlayChanged();
  void stateChanged();
  void geometryChanged();
  // target() changed (mode, size, display or encoding): the renderer should synchronize.
  void targetChanged();
  // While NATIVE: every 500 ms, so that the renderer polls the EDR headroom (§10.4.1).
  void refreshRequested();

 private:
  void track_item();
  void sync_geometry();
  void update_popup_state();
  [[nodiscard]] bool want_native() const;
  bool ensure_child(QString& why);
  void retarget_external();
  void publish(bool native);

  std::unique_ptr<NativeWindowBackend> backend_;
  QPointer<QQuickItem> item_;
  QPointer<QQuickItem> overlay_;
  QPointer<QWindow> parent_window_;
  QPointer<QWindow> child_;  // owned: deleted in the destructor or when the item moves to another window
  void* handle_ = nullptr;
  QList<QMetaObject::Connection> item_connections_;
  QList<QMetaObject::Connection> overlay_connections_;
  QMetaObject::Connection exposed_connection_;
  bool waiting_for_expose_ = false;
  QTimer refresh_;
  bool requested_ = false;
  bool hdr_capable_ = false;
  double headroom_ = 1.0;
  int encoding_ = 0;
  bool panel_visible_ = true;
  bool popup_open_ = false;
  QString last_external_decision_;  // retarget_external(): the last decision logged
  bool failed_ = false;             // reportNativeFailure() since the last change of request or display
  QRect geometry_;
  QString error_;
  NativeTargetDesc target_;
  ContentLight content_;
  bool content_forwarded_ = false;  // the backend last heard this host's content (it was NATIVE)
  ContentLight forwarded_;
  void forward_content_light();
};

}  // namespace ovt::app

#endif  // OVT_APP_NATIVE_SURFACE_HOST_H
