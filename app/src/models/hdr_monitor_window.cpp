// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HdrMonitorWindow (WI-1.463b), see hdr_monitor_window.h.

#include "models/hdr_monitor_window.h"

#include <algorithm>

namespace ovt::app {

// NOLINTNEXTLINE(cppcoreguidelines-owning-memory): a QObject child, deleted with this object
HdrMonitorWindow::HdrMonitorWindow(QObject* parent) : QObject(parent), caps_(new DisplayCapsModel) {
  caps_->setParent(this);
}

HdrMonitorWindow::~HdrMonitorWindow() = default;

void HdrMonitorWindow::set_open(bool on) {
  on = on && available();
  if (on == open_) {
    return;
  }
  open_ = on;
  if (!on) {
    set_hdr_output(false);
    set_active(false);
  }
  Q_EMIT openChanged();
}

QObject* HdrMonitorWindow::source() const {
  return sources_.isEmpty() ? nullptr : sources_.constFirst().data();
}

void HdrMonitorWindow::set_hdr_output(bool on) {
  if (on == hdr_output_) {
    return;
  }
  hdr_output_ = on;
  Q_EMIT hdrOutputChanged();
}

void HdrMonitorWindow::set_active(bool on) {
  if (on == active_) {
    return;
  }
  active_ = on;
  if (on) {
    caps_->reprobe();
  }
  Q_EMIT activeChanged();
}

void HdrMonitorWindow::registerSource(QObject* host) {
  if (host == nullptr || std::any_of(sources_.cbegin(), sources_.cend(),
                                     [host](const QPointer<QObject>& s) { return s.data() == host; })) {
    return;
  }
  sources_.append(QPointer<QObject>(host));
  connect(host, &QObject::destroyed, this, &HdrMonitorWindow::prune);
  prune();
}

void HdrMonitorWindow::unregisterSource(QObject* host) {
  sources_.removeIf([host](const QPointer<QObject>& s) { return s.isNull() || s.data() == host; });
  if (host != nullptr) {
    disconnect(host, &QObject::destroyed, this, &HdrMonitorWindow::prune);
  }
  prune();
}

void HdrMonitorWindow::prune() {
  sources_.removeIf([](const QPointer<QObject>& s) { return s.isNull(); });
  QObject* const first = sources_.isEmpty() ? nullptr : sources_.constFirst().data();
  if (first != source_) {
    source_ = first;
    Q_EMIT sourceChanged();
  }
}

void HdrMonitorWindow::toggleHdrOutput() {
  if (!open_) {
    return;
  }
  // R-ARCH-2: NATIVE needs an HDR-capable display; switching off is always allowed.
  set_hdr_output(!hdr_output_ && caps_->hdr_capable());
}

void HdrMonitorWindow::screenChanged() {
  if (active_) {
    caps_->reprobe();
  }
}

}  // namespace ovt::app
