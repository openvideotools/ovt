// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The `Platform` QML singleton (chapter 11 §11.2.1, §11.2.5, §11.5.1; WI-1.450): which platform the GUI runs on,
// where its configuration lives and which Qt RHI backend was chosen. Platform differences in QML are expressed
// through this object and nowhere else.

#ifndef OVT_APP_PLATFORM_PLATFORM_H
#define OVT_APP_PLATFORM_PLATFORM_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRectF>
#include <QSGRendererInterface>
#include <QString>

namespace ovt::app {

class Platform : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(bool isAndroid READ isAndroid CONSTANT)
  Q_PROPERTY(bool isMacOS READ isMacOS CONSTANT)
  Q_PROPERTY(bool isLinux READ isLinux CONSTANT)
  // A debug build: a debuggable APK on Android (its native code is RelWithDebInfo, so NDEBUG cannot tell), a build
  // without NDEBUG elsewhere. The device test markers ("OVT: idiom …", test_desktop_idioms.py) are written only then.
  Q_PROPERTY(bool isDebugBuild READ isDebugBuild CONSTANT)
  // kFontPixelSize, for the test that keeps it equal to OvtStyle.fontSize.
  Q_PROPERTY(int fontPixelSize READ fontPixelSize CONSTANT)
  // Touch devices have no hover (§11.4.4); on Android a mouse or stylus (InputDevice sources) turns it on (§11.5.3).
  Q_PROPERTY(bool hasHover READ hasHover NOTIFY hasHoverChanged)
  // Width of the window in dp (Configuration.screenWidthDp on Android, §11.5.2): the input of the breakpoint table.
  // Writable so that tests can stand in for the platform.
  Q_PROPERTY(double widthDp READ widthDp WRITE setWidthDp NOTIFY widthDpChanged)
  // "fullscreen", "multiWindow" (split-screen, desktop windowing) or "desktop": how the window is hosted.
  Q_PROPERTY(QString windowingMode READ windowingMode WRITE setWindowingMode NOTIFY windowingModeChanged)
  // True when this process started without a settings.json: the first run of a fresh profile (§11.8).
  Q_PROPERTY(bool isFirstRun READ isFirstRun CONSTANT)
  Q_PROPERTY(QString configDir READ configDir CONSTANT)
  Q_PROPERTY(QString settingsPath READ settingsPath CONSTANT)
  Q_PROPERTY(QString layoutsPath READ layoutsPath CONSTANT)
  Q_PROPERTY(QString keymapPath READ keymapPath CONSTANT)
  Q_PROPERTY(QString rhiBackend READ rhiBackend CONSTANT)
  Q_PROPERTY(bool pictureHostAvailable READ pictureHostAvailable CONSTANT)
  // #1986: frames the window given to countFrameSwaps() has swapped, counted on the GUI thread. QQuickWindow's
  // frameSwapped comes on the scene graph's render thread, where QML must not run, so it reaches this counter queued.
  Q_PROPERTY(int framesSwapped READ framesSwapped NOTIFY framesSwappedChanged)

 public:
  Platform();
  ~Platform() override;

  static bool isAndroid();
  static bool isMacOS();
  static bool isLinux();
  static bool isDebugBuild();
  static int fontPixelSize() { return kFontPixelSize; }
  [[nodiscard]] bool hasHover() const { return has_hover_; }
  [[nodiscard]] double widthDp() const { return width_dp_; }
  [[nodiscard]] QString windowingMode() const { return windowing_mode_; }
  void setHasHover(bool value);
  void setWidthDp(double value);
  void setWindowingMode(const QString& value);

  // The layout class of §11.5.2 for a width: "three" (>= 1200 dp), "two" (840-1199), "vertical" (600-839) and
  // "single" (< 600). Layouts switch on these names (CompactLayout.qml).
  Q_INVOKABLE static QString layoutClassForWidth(double width_dp);

  // Takes the window width in dp when it is positive. On Android it also re-reads the input devices and the windowing
  // mode, and with no width it re-reads Configuration.screenWidthDp (platform_android.cpp). The Android shell calls
  // it with the Activity's Configuration.screenWidthDp each time MainActivity.onConfigurationChanged pushes one
  // (AndroidShell.qml `configurationWidthDp`): a resize recreates no Activity and is not otherwise seen in time.
  Q_INVOKABLE void refresh(double window_width_dp = 0);

  // The Android shell's root registers itself as the target of MainActivity's property writes, which the bridge
  // moves to the Qt thread (shell_bridge.h; WI-A.452b, #1255). isGuiThread() lets QML handlers check where they run.
  Q_INVOKABLE static void attachShell(QObject* root);
  Q_INVOKABLE static bool isGuiThread();

  // The resident set size of this process in bytes, 0 where the platform gives none. The status bar polls it (§11.2.4).
  Q_INVOKABLE static qint64 residentBytes();
  // Makes residentBytes() return `bytes` (0 or more) instead of reading the process; a negative value restores the
  // reading. For the screenshot harness, whose shots must be byte-identical from run to run (§0.7.5). Call it before
  // the QML loads.
  static void setResidentBytesOverride(qint64 bytes);
  // `bytes` as the status bar's memory item: "RSS 1.2 GB" from 1 GiB up, else "RSS 512 MB" (binary units); "" for
  // zero or less.
  Q_INVOKABLE static QString rssText(qint64 bytes);

  // Closes the topmost open Popup (a Menu, Dialog, ToolTip, ...) whose item sits in `overlay` (Overlay.overlay of the
  // shell's window) and returns true, or returns false when none is open. Android Back (§11.5.1, WI-A.453d,
  // AndroidShell.handleBack): QML cannot reach a Popup from its item in the overlay. "Topmost" is the highest z, then
  // the last in the overlay's child order (a submenu after its parent menu).
  Q_INVOKABLE static bool closeTopmostPopup(QQuickItem* overlay);

  // Makes each shown Popup in `overlay` that closes on a press outside close on the release outside instead, and
  // returns how many it changed. Android's Back gesture delivers its first touch to the app, then cancels it: a popup
  // that closed on that press was gone before Back arrived, and Back left the app instead (WI-A.453d, Fold run). A
  // cancelled touch has no release; a tap outside still closes the popup on lifting the finger. AndroidShell calls it
  // whenever a popup shows.
  Q_INVOKABLE static int closeOnReleaseOutside(QQuickItem* overlay);

  // The Android popup rule of the HDR sibling (§11.5.5 item 3, WI-A.454): true while any shown item in `overlay` (a
  // Popup, Menu, Dialog or a modal dimmer) hides the picture. §11.5.5 item 3: a ToolTip counts only when its
  // rect overlaps `picture` (both in scene coordinates), so a hover tip never switches the picture's brightness.
  Q_INVOKABLE static bool popupHidesPicture(QQuickItem* overlay, const QRectF& picture);

  // #1986: counts `window`'s swapped frames in framesSwapped from now on (one window; a new one replaces it).
  Q_INVOKABLE void countFrameSwaps(QQuickWindow* window);
  [[nodiscard]] int framesSwapped() const noexcept { return frames_swapped_; }

 Q_SIGNALS:
  void hasHoverChanged();
  void framesSwappedChanged();
  void widthDpChanged();
  void windowingModeChanged();

 public:
  // Decided on the first call (main.cpp makes it before anything can write settings.json) and constant after.
  static bool isFirstRun();

  // OVT_CONFIG_DIR if set and non-empty, else the per-platform directory of §11.2.5 (".../ovt").
  static QString configDir();
  static QString settingsPath();
  static QString layoutsPath();
  static QString keymapPath();

  // RHI backend name of the process: "metal", "vulkan", "opengl", "d3d11", "software" or "null".
  // Valid after selectGraphicsApi(), otherwise it is the default of this platform.
  static QString rhiBackend();

  // True when this build has the PictureHost item (WI-1.405): Qt >= 6.7 (QQuickRhiItem) and libovt-render, desktop
  // only (Android's EMBEDDED host is WI-A.403). The Picture panel loads PictureView.qml only then.
  static bool pictureHostAvailable();

  // The backend fixed per platform (macOS Metal, Linux Vulkan, Android OpenGL ES), and the OVT_RHI override.
  // Returns false when `name` is not a backend name.
  static QSGRendererInterface::GraphicsApi defaultGraphicsApi();
  static bool parseGraphicsApi(const QString& name, QSGRendererInterface::GraphicsApi* api);
  static QString graphicsApiName(QSGRendererInterface::GraphicsApi api);

  // Chooses the RHI backend and calls QQuickWindow::setGraphicsApi. Call after the QGuiApplication exists and
  // before the first window. Order of precedence: QSG_RHI_BACKEND / QT_QUICK_BACKEND (Qt's own, left alone),
  // OVT_RHI, the software scene graph on the offscreen platform, the per-platform default.
  static void selectGraphicsApi();

  // The text size of every control, OvtStyle.fontSize (13 px). Main.qml's ApplicationWindow sets it for its own
  // popups, but on Android the shell is an Item in a plain QQuickWindow (QtQuickView), and a Popup there takes its
  // font from the Qt Quick Controls theme, which is the platform's default font: on an emulator phone image, menu
  // text came out about three times too large (#1524). Making it the application font sets that default. Call after
  // the QGuiApplication exists and before the QML engine loads.
  static constexpr int kFontPixelSize = 13;
  static void applyAppFont();

  // Adds VK_EXT_hdr_metadata to QT_VULKAN_DEVICE_EXTENSIONS, on every platform, so that a Vulkan Qt Quick device
  // enables it wherever the GPU offers it (Qt enables only the supported subset). The renderer imports Qt's device
  // (VulkanSharedDevice) with the extension whenever the device offers it (§10.3.6 swapchain hint; WI-4.450b), so
  // the two lists must agree. Call before the first window exists.
  static void requestVulkanDeviceExtensions();

 private:
  // Android: Configuration.screenWidthDp of the Activity (when `read_width`), the input devices and the multi-window
  // state (platform_android.cpp). Elsewhere a no-op that returns false.
  bool refreshFromAndroid(bool read_width);

  bool has_hover_ = false;
  double width_dp_ = 1280;  // desktop default: the three-pane layout
  QString windowing_mode_;
  QPointer<QQuickWindow> swap_window_;
  QMetaObject::Connection swap_connection_;
  int frames_swapped_ = 0;
};

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_PLATFORM_H
