// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HdrMonitorWindow (chapter 11 §11.2.1, §11.2.3, §11.10 WI-1.463b): the state behind View ▸ HDR monitor window, a
// second ApplicationWindow (HdrMonitorWindow.qml) that holds only a Picture panel, is typically dragged to an HDR
// display, and follows the current frame of the main window. Desktop only: on Android there is exactly one window.
//
//   1. Following: the main window's Picture panels register their PictureHost here (registerSource); `source` is the
//      first one alive, and the monitor's PictureHost follows it (PictureHost.follow), so both windows show the same
//      decoded picture, decoded once. The monitor's PictureController is bound to the same Selection.
//      SPEC-ASSUMPTION(#1079): nothing feeds decoded frames to the main window's Picture yet; the monitor shows
//      whatever the main window's host holds, so it follows as soon as that feed exists.
//   2. HDR output per window: the monitor window has its own NativeSurfaceHost (PictureView.qml) whose request is
//      `hdrOutput` here, not HdrView.hdrOutput, and its own display description `caps`, probed while the monitor window
//      is the active window (display_probe() without a native target describes the screen of the key window on macOS,
//      §10.4.5) and again when it moves to another screen. Ctrl+H toggles the request of the window that has focus:
//      the main window's Shortcut toggles HdrView.hdrOutput, the monitor window's toggles `hdrOutput`
//      (toggleHdrOutput).
//   3. Geometry: the window's rect is kept in the current layout (DockModel.monitorWindow, layouts.json), so closing
//      and reopening the window, or restarting, puts it back where it was.
//
// GUI thread only.

#ifndef OVT_APP_MODELS_HDR_MONITOR_WINDOW_H
#define OVT_APP_MODELS_HDR_MONITOR_WINDOW_H

#include <QtQml/qqmlregistration.h>
#include <QList>
#include <QObject>
#include <QPointer>

#include "models/hdr_metadata_model.h"

namespace ovt::app {

class HdrMonitorWindow : public QObject {
  Q_OBJECT
  QML_NAMED_ELEMENT(HdrMonitor)
  QML_SINGLETON
  // The platform has secondary windows (desktop): View ▸ HDR monitor window is enabled.
  Q_PROPERTY(bool available READ available CONSTANT)
  // View ▸ HDR monitor window (checkable): the window exists and is shown.
  Q_PROPERTY(bool open READ open WRITE set_open NOTIFY openChanged)
  // The main window's PictureHost the monitor's host follows; null while no file is open.
  Q_PROPERTY(QObject* source READ source NOTIFY sourceChanged)
  // HDR output requested for the monitor window (its Ctrl+H); honoured only when caps.hdrCapable (R-ARCH-2).
  Q_PROPERTY(bool hdrOutput READ hdr_output WRITE set_hdr_output NOTIFY hdrOutputChanged)
  // The monitor window is the active window (keyboard focus); set by HdrMonitorWindow.qml.
  Q_PROPERTY(bool active READ active WRITE set_active NOTIFY activeChanged)
  // The display of the monitor window (DisplayCaps of §10.4.5) and the encoding its surface reports.
  Q_PROPERTY(ovt::app::DisplayCapsModel* caps READ caps CONSTANT)

 public:
  explicit HdrMonitorWindow(QObject* parent = nullptr);
  ~HdrMonitorWindow() override;
  HdrMonitorWindow(const HdrMonitorWindow&) = delete;
  HdrMonitorWindow& operator=(const HdrMonitorWindow&) = delete;
  HdrMonitorWindow(HdrMonitorWindow&&) = delete;
  HdrMonitorWindow& operator=(HdrMonitorWindow&&) = delete;

  [[nodiscard]] static constexpr bool available() noexcept {
#ifdef Q_OS_ANDROID
    return false;
#else
    return true;
#endif
  }
  [[nodiscard]] bool open() const noexcept { return open_; }
  // Closing also drops the monitor's HDR output request: a reopened window starts EMBEDDED.
  void set_open(bool on);
  [[nodiscard]] QObject* source() const;
  [[nodiscard]] bool hdr_output() const noexcept { return hdr_output_; }
  void set_hdr_output(bool on);
  [[nodiscard]] bool active() const noexcept { return active_; }
  // Becoming active re-probes `caps` (the key window's screen is the one probed).
  void set_active(bool on);
  [[nodiscard]] DisplayCapsModel* caps() const noexcept { return caps_; }

  // A main-window Picture panel's host appeared or goes away (PictureView.qml). Order of registration decides
  // `source` (the first alive), so a later second host (dual view) does not take the monitor over.
  Q_INVOKABLE void registerSource(QObject* host);
  Q_INVOKABLE void unregisterSource(QObject* host);
  // Ctrl+H with the monitor window focused: toggles `hdrOutput` when the monitor's display is HDR capable.
  Q_INVOKABLE void toggleHdrOutput();
  // The monitor window moved to another screen: probe again while it is the active window.
  Q_INVOKABLE void screenChanged();

 Q_SIGNALS:
  void openChanged();
  void sourceChanged();
  void hdrOutputChanged();
  void activeChanged();

 private:
  void prune();

  QList<QPointer<QObject>> sources_;
  QObject* source_ = nullptr;  // compared only: it may already be destroyed when prune() runs
  DisplayCapsModel* caps_;     // child
  bool open_ = false;
  bool hdr_output_ = false;
  bool active_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_HDR_MONITOR_WINDOW_H
