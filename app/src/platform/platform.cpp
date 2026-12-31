// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/platform.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QList>
#include <QMetaObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string_view>
#include <utility>

#include "platform/shell_bridge.h"
#include "popup_rule.h"

#if defined(Q_OS_MACOS)
#include <mach/mach.h>
#elif defined(Q_OS_LINUX) || defined(Q_OS_ANDROID)
#include <unistd.h>
#endif

#if defined(Q_OS_ANDROID)
#include <QJniObject>

#include <cstdint>
#include <memory>

#include "platform/qt_android_pin.h"
#include "platform/shell_bridge_android.h"
#endif

namespace ovt::app {

namespace {

// Set by setResidentBytesOverride; negative = read the process (the default).
qint64 g_resident_bytes_override = -1;

QSGRendererInterface::GraphicsApi g_selected = QSGRendererInterface::Unknown;

#if defined(Q_OS_ANDROID)
// #1386: OvtQtSurface.java hands Qt its window surface again when Qt has drawn nothing 2 s after the surface. Only Qt
// knows when it has drawn (TextureView's onSurfaceTextureUpdated also fires for a mere resize), so the shell window's
// first frameSwapped (render thread) tells it, once.
void reportFirstFrame(QQuickWindow* window) {
  if (window == nullptr) {
    return;
  }
  auto connection = std::make_shared<QMetaObject::Connection>();
  *connection = QObject::connect(
      window, &QQuickWindow::frameSwapped, window,
      [connection, window] {
        QObject::disconnect(*connection);
        windowDrew(window);  // #1652: from now on a scene graph error is never taken for the launch race
        // winId() is the window's Java QtWindow, the key of OvtQtSurface's watches.
        QJniObject::callStaticMethod<void>(
            "org/qtproject/qt/android/OvtQtSurface", "qtFrameSwapped", "(Ljava/lang/Object;)V",
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
            reinterpret_cast<jobject>(window->winId()));
      },
      Qt::DirectConnection);
}

// #1650, #1652: a Qt Quick window whose first expose comes after Qt has suspended gets no EGL surface (Qt 6.8.3's
// eglSurface() returns none on purpose while its dispatcher is stopped or the app is Suspended), so Qt cannot create
// its QRhi, never tries again for that window (QSGRenderThread's rhiDoomed), and, with no handler connected, aborts
// with "Failed to initialize graphics backend for OpenGL". The render thread meets that by chance: onStop suspends Qt
// from the UI thread while the render thread asks for its first surface on its own.
// - The window's Activity is going away (ShellBridgeNative.hideWindow ran, #1650): it is never shown again, so the
//   error is logged and passed over.
// - The window has drawn no frame and its Activity has been stopped since it was created (Home during the launch,
//   #1652): the window can never draw, so the Activity rebuilds itself (MainActivity.sceneGraphLost answers whether
//   it will: recreate(), once per Activity).
// - The window has drawn no frame and nothing stopped (#1720): Qt 6.8.3 also gives a window no first surface when
//   another thread holds its deadlock protector, as the UI thread does during an IME call it forwards to Qt. The
//   Activity rebuilds itself too, but this way at most once per 30 s in the process, so that a genuine graphics
//   failure, which fails again on the rebuilt window, stays fatal.
// - No live MainActivity owns the window (#1742): its Activity was destroyed before Qt had even created the window (a
//   finish or recreation while the Qt thread was behind, so the window never got the going-away mark), and it is
//   never shown. Logged and passed over.
// - Anything else (a genuine graphics failure, one after the first frame, or a second unstopped one within 30 s) stays
//   fatal, with Qt's own message, after one line that names the window and why no rule took it.
void handleSceneGraphErrors(QQuickWindow* window) {
  QObject::connect(
      window, &QQuickWindow::sceneGraphError, window,
      [window](QQuickWindow::SceneGraphError /*error*/, const QString& message) {
        noteSceneGraphError();
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        const auto window_ref = static_cast<jlong>(reinterpret_cast<std::uintptr_t>(window));
        if (windowGoingAway(window)) {
          qWarning(
              "OVT: scene graph error on the window %p of an Activity that is going away, passed over "
              "(#1650): %s",
              static_cast<const void*>(window), qPrintable(message));
          return;
        }
        const bool live_owner = QJniObject::callStaticMethod<jboolean>("org/openvideotools/studio/ShellBridgeNative",
                                                                       "windowHasLiveOwner", "(J)Z", window_ref);
        if (!live_owner) {
          qWarning(
              "OVT: scene graph error on the window %p, which no live Activity owns (its Activity was destroyed "
              "before the window was made), passed over (#1742%s): %s",
              static_cast<const void*>(window), windowForcedByTestSeam(window) ? ", forced by the test seam" : "",
              qPrintable(message));
          return;
        }
        const bool drawn = windowDrawn(window);
        if (!drawn && QJniObject::callStaticMethod<jboolean>("org/openvideotools/studio/ShellBridgeNative",
                                                             "sceneGraphLost", "(J)Z", window_ref)) {
          qWarning(
              "OVT: scene graph error on the window %p, which drew nothing; the Activity rebuilds it "
              "(#1652, #1720%s): %s",
              static_cast<const void*>(window), windowForcedByTestSeam(window) ? ", forced by the test seam" : "",
              qPrintable(message));
          return;
        }
        qCritical(
            "OVT: scene graph error on the window %p of a live Activity, drawn=%d, no rebuild taken (#1652, #1720, "
            "#1742); fatal",
            static_cast<const void*>(window), static_cast<int>(drawn));
        qFatal("%s", qPrintable(message));
      });
}

// Issue #1742 test seam (debuggable builds, armed by QtViewWindowRaceTest through ShellBridgeNative, once): the next
// shell window reports a scene graph error as soon as the Qt thread gets back to its event loop, as Qt does when the
// window's render thread cannot create its QRhi. The test arms it for the window of an Activity destroyed before Qt
// made that window.
void failSceneGraphIfAsked(QQuickWindow* window) {
  if (!QJniObject::callStaticMethod<jboolean>("org/openvideotools/studio/ShellBridgeNative",
                                              "takeFailSceneGraphForTest", "()Z")) {
    return;
  }
  markForcedByTestSeam(window);
  QMetaObject::invokeMethod(
      window,
      [window] {
        qWarning("OVT: test seam: forcing a scene graph error on the window %p (#1742)",
                 static_cast<const void*>(window));
        Q_EMIT window->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                       QStringLiteral("Failed to initialize graphics backend for OpenGL."));
        // Reached only when the handler did not abort.
        QJniObject::callStaticMethod<void>("org/openvideotools/studio/ShellBridgeNative",
                                           "forcedSceneGraphErrorSurvivedForTest", "()V");
      },
      Qt::QueuedConnection);
}

void watchShellWindow(QQuickWindow* window) {
  if (window == nullptr) {
    return;
  }
  handleSceneGraphErrors(window);
  reportFirstFrame(window);
  holdExposesIfAsked(window);
  failSceneGraphIfAsked(window);
}
#endif

}  // namespace

bool Platform::isAndroid() {
#ifdef Q_OS_ANDROID
  return true;
#else
  return false;
#endif
}

bool Platform::isDebugBuild() {
#if defined(Q_OS_ANDROID)
  static const bool debuggable = ovt::app::apkIsDebuggable();
  return debuggable;
#elif defined(NDEBUG)
  return false;
#else
  return true;
#endif
}

bool Platform::isMacOS() {
#ifdef Q_OS_MACOS
  return true;
#else
  return false;
#endif
}

void Platform::setResidentBytesOverride(qint64 bytes) {
  g_resident_bytes_override = bytes;
}

qint64 Platform::residentBytes() {
  if (g_resident_bytes_override >= 0) {
    return g_resident_bytes_override;
  }
#if defined(Q_OS_MACOS)
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the Mach API takes the struct as an integer array.
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) {
    return 0;
  }
  return static_cast<qint64>(info.resident_size);
#elif defined(Q_OS_LINUX) || defined(Q_OS_ANDROID)
  // /proc/self/statm: "size resident shared ..." in pages.
  QFile statm(QStringLiteral("/proc/self/statm"));
  if (!statm.open(QIODevice::ReadOnly)) {
    return 0;
  }
  const QList<QByteArray> fields = statm.readAll().simplified().split(' ');
  if (fields.size() < 2) {
    return 0;
  }
  bool ok = false;
  const qint64 pages = fields.at(1).toLongLong(&ok);
  const long page_size = sysconf(_SC_PAGESIZE);
  return ok && page_size > 0 ? pages * page_size : 0;
#else
  return 0;
#endif
}

QString Platform::rssText(qint64 bytes) {
  if (bytes <= 0) {
    return {};
  }
  constexpr double kMiB = 1024.0 * 1024.0;
  const double mib = static_cast<double>(bytes) / kMiB;
  return mib >= 1024.0 ? QStringLiteral("RSS %1 GB").arg(mib / 1024.0, 0, 'f', 1)
                       : QStringLiteral("RSS %1 MB").arg(mib, 0, 'f', 0);
}

bool Platform::isLinux() {
#ifdef Q_OS_LINUX
  return !isAndroid();
#else
  return false;
#endif
}

Platform::Platform()
    : has_hover_(!isAndroid()),
      windowing_mode_(isAndroid() ? QStringLiteral("fullscreen") : QStringLiteral("desktop")) {
  if (isAndroid()) {
    // The start-up width. Later changes are pushed by MainActivity.onConfigurationChanged through AndroidShell.qml
    // and refresh(), at the moment Android reports them (no polling), never from a QML item width (see refresh()).
    refreshFromAndroid(true);
  }
}

Platform::~Platform() = default;

void Platform::setHasHover(bool value) {
  if (has_hover_ != value) {
    has_hover_ = value;
    Q_EMIT hasHoverChanged();
  }
}

void Platform::setWidthDp(double value) {
  if (value > 0 && width_dp_ != value) {
    width_dp_ = value;
    Q_EMIT widthDpChanged();
  }
}

void Platform::setWindowingMode(const QString& value) {
  if (windowing_mode_ != value) {
    windowing_mode_ = value;
    Q_EMIT windowingModeChanged();
  }
}

void Platform::attachShell(QObject* root) {
  shell_bridge::attach(root);
  // #1869: the ovt.keys lines name the root of the window a key reached; this line names the live shell's.
  if (isDebugBuild()) {
    qInfo("OVT: shell root %p", static_cast<const void*>(root));
  }
#if defined(Q_OS_ANDROID)
  if (auto* item = qobject_cast<QQuickItem*>(root)) {
    if (item->window() != nullptr) {
      watchShellWindow(item->window());
    } else {  // QQuickView sets the window after the root's Component.onCompleted
      auto connection = std::make_shared<QMetaObject::Connection>();
      *connection = QObject::connect(item, &QQuickItem::windowChanged, item, [connection](QQuickWindow* window) {
        if (window != nullptr) {
          QObject::disconnect(*connection);
          watchShellWindow(window);
        }
      });
    }
  }
#endif
}

bool Platform::isGuiThread() {
  return shell_bridge::onGuiThread();
}

namespace {

// The shown Popups whose items sit in `overlay`, each with its item. A Popup's content item is a child of its popup
// item, which a shown popup puts into the overlay.
QList<std::pair<QObject*, QQuickItem*>> shownPopups(QQuickItem* overlay) {
  QList<std::pair<QObject*, QQuickItem*>> popups;
  if (overlay == nullptr || overlay->window() == nullptr) {
    return popups;
  }
  const QList<QQuickItem*> stack = overlay->childItems();
  const QList<QObject*> objects = overlay->window()->contentItem()->findChildren<QObject*>();
  for (QObject* object : objects) {
    if (!object->inherits("QQuickPopup") || !object->property("visible").toBool()) {
      continue;
    }
    const auto* content = object->property("contentItem").value<QQuickItem*>();
    QQuickItem* popup_item = content != nullptr ? content->parentItem() : nullptr;
    if (popup_item != nullptr && stack.contains(popup_item)) {
      popups.append({object, popup_item});
    }
  }
  return popups;
}

// QQuickPopup::ClosePolicy bits.
constexpr int kCloseOnPressOutside = 0x1;
constexpr int kCloseOnPressOutsideParent = 0x2;
constexpr int kCloseOnReleaseOutside = 0x4;
constexpr int kCloseOnReleaseOutsideParent = 0x8;

}  // namespace

bool Platform::closeTopmostPopup(QQuickItem* overlay) {
  const QList<QQuickItem*> stack = overlay != nullptr ? overlay->childItems() : QList<QQuickItem*>();
  QObject* top = nullptr;
  qreal top_z = 0;
  qsizetype top_index = -1;
  for (const auto& [popup, item] : shownPopups(overlay)) {
    const qsizetype index = stack.indexOf(item);
    if (top == nullptr || item->z() > top_z || (item->z() == top_z && index > top_index)) {
      top = popup;
      top_z = item->z();
      top_index = index;
    }
  }
  return top != nullptr && QMetaObject::invokeMethod(top, "close");
}

bool Platform::popupHidesPicture(QQuickItem* overlay, const QRectF& picture) {
  return popup_hides_picture(overlay, picture, /*any_popup=*/true);
}

void Platform::countFrameSwaps(QQuickWindow* window) {
  if (window == swap_window_) {
    return;
  }
  QObject::disconnect(swap_connection_);
  swap_window_ = window;
  if (window == nullptr) {
    return;
  }
  // Queued: emitted on the render thread, counted here on the GUI thread, in the order the frames were swapped.
  swap_connection_ = connect(
      window, &QQuickWindow::frameSwapped, this,
      [this] {
        ++frames_swapped_;
        Q_EMIT framesSwappedChanged();
      },
      Qt::QueuedConnection);
}

int Platform::closeOnReleaseOutside(QQuickItem* overlay) {
  int changed = 0;
  for (const auto& [popup, item] : shownPopups(overlay)) {
    const int policy = popup->property("closePolicy").toInt();
    if ((policy & (kCloseOnPressOutside | kCloseOnPressOutsideParent)) == 0) {
      continue;
    }
    int release = policy & ~(kCloseOnPressOutside | kCloseOnPressOutsideParent);
    if ((policy & kCloseOnPressOutside) != 0) {
      release |= kCloseOnReleaseOutside;
    }
    if ((policy & kCloseOnPressOutsideParent) != 0) {
      release |= kCloseOnReleaseOutsideParent;
    }
    if (popup->setProperty("closePolicy", release)) {
      ++changed;
    }
  }
  return changed;
}

QString Platform::layoutClassForWidth(double width_dp) {
  // §11.5.2: smallest-width breakpoints.
  if (width_dp >= 1200) {
    return QStringLiteral("three");
  }
  if (width_dp >= 840) {
    return QStringLiteral("two");
  }
  if (width_dp >= 600) {
    return QStringLiteral("vertical");
  }
  return QStringLiteral("single");
}

void Platform::refresh(double window_width_dp) {
  // On Android the width is Configuration.screenWidthDp (pushed by MainActivity, or read here when none is given),
  // never a Qt item width: the QtQuickView content lacks the system bars, and before refreshFromAndroid() turns on
  // high-DPI scaling it is in device pixels.
  if (isAndroid()) {
    refreshFromAndroid(window_width_dp <= 0);
  }
  if (window_width_dp > 0) {
    setWidthDp(window_width_dp);
  }
}

#ifndef Q_OS_ANDROID
// A member because the Android definition (platform_android.cpp) writes the properties.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
bool Platform::refreshFromAndroid(bool /*read_width*/) {
  return false;
}
#endif

bool Platform::isFirstRun() {
  static const bool first_run = !QFileInfo::exists(settingsPath());
  return first_run;
}

QString Platform::configDir() {
  const QByteArray override_dir = qgetenv("OVT_CONFIG_DIR");
  if (!override_dir.isEmpty()) {
    return QDir::cleanPath(QString::fromLocal8Bit(override_dir));
  }
  // §11.2.5 names the resulting directories: $XDG_CONFIG_HOME/ovt (Linux), ~/Library/Application Support/ovt
  // (macOS) and <filesDir>/ovt (Android). Qt's AppConfigLocation would append the application name instead of
  // "ovt" and is ~/Library/Preferences on macOS, so the generic locations are used.
  // SPEC-ASSUMPTION(#117): the listed paths win over the name AppConfigLocation.
#if defined(Q_OS_ANDROID)
  const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
#elif defined(Q_OS_MACOS)
  const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
#else
  const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
#endif
  return QDir::cleanPath(base + QStringLiteral("/ovt"));
}

QString Platform::settingsPath() {
  return configDir() + QStringLiteral("/settings.json");
}
QString Platform::layoutsPath() {
  return configDir() + QStringLiteral("/layouts.json");
}
QString Platform::keymapPath() {
  return configDir() + QStringLiteral("/keymap.json");
}

QSGRendererInterface::GraphicsApi Platform::defaultGraphicsApi() {
#if defined(Q_OS_MACOS)
  return QSGRendererInterface::Metal;
#elif defined(Q_OS_ANDROID)
  return QSGRendererInterface::OpenGL;
#else
  return QSGRendererInterface::Vulkan;
#endif
}

bool Platform::parseGraphicsApi(const QString& name, QSGRendererInterface::GraphicsApi* api) {
  const QString key = name.trimmed().toLower();
  struct Entry {
    std::string_view name;
    QSGRendererInterface::GraphicsApi api;
  };
  static constexpr std::array<Entry, 7> kEntries{{
      {.name = "metal", .api = QSGRendererInterface::Metal},
      {.name = "vulkan", .api = QSGRendererInterface::Vulkan},
      {.name = "opengl", .api = QSGRendererInterface::OpenGL},
      {.name = "gles", .api = QSGRendererInterface::OpenGL},
      {.name = "d3d11", .api = QSGRendererInterface::Direct3D11},
      {.name = "software", .api = QSGRendererInterface::Software},
      {.name = "null", .api = QSGRendererInterface::NullRhi},
  }};
  const auto* const found =
      std::ranges::find_if(kEntries, [&key](const Entry& entry) { return key == QLatin1StringView(entry.name); });
  if (found == kEntries.end()) {
    return false;
  }
  if (api != nullptr) {
    *api = found->api;
  }
  return true;
}

QString Platform::graphicsApiName(QSGRendererInterface::GraphicsApi api) {
  switch (api) {
    case QSGRendererInterface::Metal:
      return QStringLiteral("metal");
    case QSGRendererInterface::Vulkan:
      return QStringLiteral("vulkan");
    case QSGRendererInterface::OpenGL:
      return QStringLiteral("opengl");
    case QSGRendererInterface::Direct3D11:
      return QStringLiteral("d3d11");
    case QSGRendererInterface::Software:
      return QStringLiteral("software");
    case QSGRendererInterface::NullRhi:
      return QStringLiteral("null");
    default:
      return QStringLiteral("unknown");
  }
}

bool Platform::pictureHostAvailable() {
#if defined(OVT_HAVE_PICTURE_HOST)
  return true;
#else
  return false;
#endif
}

QString Platform::rhiBackend() {
  return graphicsApiName(g_selected == QSGRendererInterface::Unknown ? defaultGraphicsApi() : g_selected);
}

void Platform::applyAppFont() {
  QFont font = QGuiApplication::font();
  font.setPixelSize(kFontPixelSize);
  QGuiApplication::setFont(font);
}

void Platform::selectGraphicsApi() {
  if (qEnvironmentVariableIsSet("QSG_RHI_BACKEND") || qEnvironmentVariableIsSet("QT_QUICK_BACKEND")) {
    return;  // Qt's own override wins; rhiBackend() then reports the default of this platform
  }
  QSGRendererInterface::GraphicsApi api = defaultGraphicsApi();
  const QByteArray requested = qgetenv("OVT_RHI");
  if (!requested.isEmpty()) {
    if (!parseGraphicsApi(QString::fromLocal8Bit(requested), &api)) {
      static_cast<void>(std::fprintf(stderr,
                                     "OVT_RHI=%s is not a backend (metal, vulkan, opengl, d3d11, software, null)\n",
                                     requested.constData()));
    }
  } else if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
    // The offscreen platform plugin (CI, tests) has no GPU context on a headless machine.
    api = QSGRendererInterface::Software;
  }
  g_selected = api;
  QQuickWindow::setGraphicsApi(api);
}

void Platform::requestVulkanDeviceExtensions() {
  constexpr std::string_view kHdrMetadata = "VK_EXT_hdr_metadata";
  QByteArray value = qgetenv("QT_VULKAN_DEVICE_EXTENSIONS");
  const QByteArray name(kHdrMetadata.data(), static_cast<qsizetype>(kHdrMetadata.size()));
  if (value.split(';').contains(name)) {
    return;
  }
  if (!value.isEmpty()) {
    value += ';';
  }
  value += name;
  qputenv("QT_VULKAN_DEVICE_EXTENSIONS", value);
}

}  // namespace ovt::app
