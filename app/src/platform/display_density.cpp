// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/display_density.h"

#include <private/qhighdpiscaling_p.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QObject>
#include <QRect>
#include <QScreen>
#include <QWindow>
#include <QtGlobal>

namespace ovt::app {

namespace {

// Re-reports a window's native geometry. QWindow::geometry() is derived from the native geometry and the current
// ratio on every call, so the window "has" its new size in dp at once, but QWindow only sends a QResizeEvent from a
// geometry report (QGuiApplicationPrivate::processGeometryChange compares it with the last reported size), and a
// QQuickWindow sizes its content item, and with it Overlay.overlay, only from that event. The report is converted to
// dp when it is sent, so it must be sent once the window has its new ratio.
void reportGeometry(QWindow* window) {
  if (window->handle() != nullptr) {
    QWindowSystemInterface::handleGeometryChange(window, window->handle()->geometry());
  }
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
// QWindowPrivate::updateDevicePixelRatio sends QEvent::DevicePixelRatioChange to each window whose ratio changed, after
// the new high-DPI factors are in place. On the Pixel Fold that is the only sign: QScreen's logicalDotsPerInchChanged
// is not emitted there, because the screen already reported the new DPI and only the factors were stale.
class RatioWatcher final : public QObject {
 public:
  using QObject::QObject;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::DevicePixelRatioChange && watched->isWindowType()) {
      reportGeometry(static_cast<QWindow*>(watched));  // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    }
    return false;
  }
};
#endif

}  // namespace

void watchDevicePixelRatio() {
  static bool installed = false;
  if (installed || QCoreApplication::instance() == nullptr) {
    return;
  }
  installed = true;
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  // For the life of the application: an application-wide filter sees the event of every window, also of a window
  // that exists only later and of a ratio that changes again (a fold, a display-size setting).
  auto* watcher = new RatioWatcher(QCoreApplication::instance());  // NOLINT(cppcoreguidelines-owning-memory)
  QCoreApplication::instance()->installEventFilter(watcher);
#else
  // Qt before 6.6 has no DevicePixelRatioChange event: the screens' signal, emitted after the factors are updated and
  // before the windows' ratios, will do (the geometry is converted with the screen's new factor).
  for (QScreen* screen : QGuiApplication::screens()) {
    QObject::connect(screen, &QScreen::logicalDotsPerInchChanged, screen, [screen] {
      for (QWindow* window : QGuiApplication::allWindows()) {
        if (window->screen() == screen) {
          reportGeometry(window);
        }
      }
    });
  }
#endif
}

void applyLogicalDpi(QScreen* screen, qreal dpi_x, qreal dpi_y) {
  if (screen == nullptr) {
    return;
  }
  watchDevicePixelRatio();
  QWindowSystemInterface::handleScreenLogicalDotsPerInchChange(screen, dpi_x, dpi_y);
}

void setGeometryFromPixels(QWindow* window, const QRect& pixels) {
  if (window != nullptr) {
    window->setGeometry(QHighDpi::fromNativePixels(pixels, window));
  }
}

}  // namespace ovt::app
