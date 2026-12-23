// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HistogramModel (FR-PLN-006, WI-1.471). See histogram_model.h.

#include "models/histogram_model.h"

#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

#ifdef OVT_HAVE_RENDER
#include "measure/code_histogram.h"  // ovt::render::detail::code_histogram (exported internal symbols)
#endif
#ifdef OVT_HAVE_PICTURE_HOST
#include <QQuickWindow>

#include "picture_host.h"
#endif

namespace ovt::app {

namespace {

// ViewState.plane_mode → plane: U and V show their chroma plane, YUV, Y and Gray the luma plane.
int plane_for_mode(int plane_mode) {
  switch (plane_mode) {
    case 2:
      return 1;
    case 3:
      return 2;
    default:
      return 0;
  }
}

}  // namespace

HistogramModel::HistogramModel(QObject* parent) : QObject(parent) {
  status_ = tr("No picture");
}

HistogramModel::~HistogramModel() = default;

void HistogramModel::set_host(QObject* host) {
  if (host_ == host) {
    return;
  }
  for (const QMetaObject::Connection& c : std::as_const(host_connections_)) {
    QObject::disconnect(c);
  }
  host_connections_.clear();
  host_ = host;
#ifdef OVT_HAVE_PICTURE_HOST
  if (auto* h = qobject_cast<PictureHost*>(host); h != nullptr) {
    host_connections_ = {
        connect(h, &PictureHost::pictureChanged, this, &HistogramModel::pull_from_host),
        connect(h, &PictureHost::viewChanged, this, &HistogramModel::pull_from_host),
        connect(h, &QQuickItem::widthChanged, this, &HistogramModel::pull_from_host),
        connect(h, &QQuickItem::heightChanged, this, &HistogramModel::pull_from_host),
        connect(h, &QQuickItem::windowChanged, this, &HistogramModel::pull_from_host),
        connect(h, &QObject::destroyed, this, [this] { set_frame(nullptr); }),
    };
  }
#endif
  Q_EMIT hostChanged();
  pull_from_host();
}

void HistogramModel::pull_from_host() {
#ifdef OVT_HAVE_PICTURE_HOST
  auto* h = qobject_cast<PictureHost*>(host_.data());
  if (h == nullptr) {
    set_frame(nullptr);
    return;
  }
  // The render target is the item's size in device pixels (QQuickRhiItem's default colour buffer).
  const qreal dpr = h->window() != nullptr ? h->window()->effectiveDevicePixelRatio() : 1.0;
  const QSize viewport(static_cast<int>(std::lround(h->width() * dpr)),
                       static_cast<int>(std::lround(h->height() * dpr)));
  // viewChanged also carries the tone map, probe and other fields that do not change the counts: only a change of
  // the picture or of these inputs recounts.
  set_frame(h->picture());
  set_view(h->zoom(), h->pan_x(), h->pan_y(), h->show_cropped(), viewport, h->plane_mode());
#else
  if (host_ == nullptr) {
    set_frame(nullptr);
  }
#endif
}

void HistogramModel::set_active(bool on) {
  if (active_ == on) {
    return;
  }
  active_ = on;
  Q_EMIT activeChanged();
  if (active_) {
    schedule();
  }
}

void HistogramModel::set_plane_choice(int choice) {
  choice = std::clamp(choice, -1, 2);
  if (plane_choice_ == choice) {
    return;
  }
  plane_choice_ = choice;
  Q_EMIT planeChoiceChanged();
  schedule();
}

void HistogramModel::set_frame(std::shared_ptr<const PictureFrame> frame) {
  if (frame == frame_) {
    return;
  }
  frame_ = std::move(frame);
  schedule();
}

void HistogramModel::set_view(double zoom, double pan_x, double pan_y, bool show_cropped, QSize viewport,
                              int plane_mode) {
  if (zoom == zoom_ && pan_x == pan_x_ && pan_y == pan_y_ && show_cropped == show_cropped_ && viewport == viewport_ &&
      plane_mode == plane_mode_) {
    return;
  }
  zoom_ = zoom;
  pan_x_ = pan_x;
  pan_y_ = pan_y;
  show_cropped_ = show_cropped;
  viewport_ = viewport;
  plane_mode_ = plane_mode;
  schedule();
}

void HistogramModel::schedule() {
  if (!scheduled_) {
    scheduled_ = true;
    since_change_.start();
    QTimer::singleShot(0, this, [this] {
      if (scheduled_) {
        count_now();
      }
    });
  }
}

void HistogramModel::refresh_now() {
  if (!scheduled_) {
    since_change_.start();
  }
  count_now();
}

void HistogramModel::clear(const QString& reason) {
  plane_ = -1;
  bit_depth_ = 0;
  counts_.clear();
  samples_ = 0;
  peak_ = 0.0;
  luma_region_ = {};
  plane_region_ = {};
  range_low_ = 0;
  range_high_ = 0;
  full_range_ = false;
  display_index_ = -1;
  status_ = reason;
}

void HistogramModel::count_now() {
  scheduled_ = false;
  if (!active_) {
    return;  // counted again when the panel shows (set_active)
  }
  const int plane = plane_choice_ >= 0 ? plane_choice_ : plane_for_mode(plane_mode_);
#ifdef OVT_HAVE_RENDER
  namespace rd = ovt::render::detail;
  if (frame_ == nullptr) {
    clear(tr("No picture"));
  } else {
    const ovt::render::Picture& pic = frame_->picture;
    const rd::SampleRect area = rd::picture_area(pic, show_cropped_);
    ovt::render::ViewState view;
    view.zoom = zoom_;
    view.pan_x = pan_x_;
    view.pan_y = pan_y_;
    view = rd::resolve_fit(view, viewport_.width(), viewport_.height(), area);
    const rd::SampleRect visible = rd::visible_samples(view, viewport_.width(), viewport_.height(), area);
    const rd::CodeHistogram h = visible.empty() ? rd::CodeHistogram{} : rd::code_histogram(pic, plane, visible);
    if (visible.empty()) {
      clear(tr("No part of the picture is visible"));
    } else if (h.plane < 0) {
      clear(plane > 0 && pic.num_planes < 3 ? tr("This picture has no chroma planes (4:0:0)")
                                            : tr("The picture's samples cannot be read"));
    } else {
      status_.clear();
      plane_ = h.plane;
      bit_depth_ = static_cast<int>(h.bit_depth);
      counts_ = h.counts;
      samples_ = h.samples;
      peak_ = static_cast<double>(h.peak);
      luma_region_ = QRect(visible.x0, visible.y0, visible.x1 - visible.x0, visible.y1 - visible.y0);
      plane_region_ = QRect(h.region.x0, h.region.y0, h.region.x1 - h.region.x0, h.region.y1 - h.region.y0);
      range_low_ = static_cast<int>(h.markers.low);
      range_high_ = static_cast<int>(h.markers.high);
      full_range_ = h.markers.full_range;
      display_index_ = pic.id.display_index();
    }
  }
#else
  Q_UNUSED(plane)
  clear(tr("The histogram needs libovt-render, which this build does not have"));
#endif
  latency_ms_ = static_cast<double>(since_change_.nsecsElapsed()) / 1.0e6;
  ++revision_;
  Q_EMIT histogramChanged();
}

double HistogramModel::count(int bin) const {
  if (bin < 0 || static_cast<std::size_t>(bin) >= counts_.size()) {
    return 0.0;
  }
  return static_cast<double>(counts_[static_cast<std::size_t>(bin)]);
}

QVariantList HistogramModel::columns(int columns, bool log) const {
  QVariantList out;
  if (counts_.empty() || columns <= 0 || peak_ <= 0.0) {
    return out;
  }
  const std::size_t bins = counts_.size();
  const auto n = static_cast<std::size_t>(columns);
  out.reserve(columns);
  const double log_peak = std::log1p(peak_);
  for (std::size_t c = 0; c < n; ++c) {
    // Column c covers the bins [c·bins/n, (c+1)·bins/n), at least one bin each.
    const std::size_t first = (c * bins) / n;
    const std::size_t last = std::max(first + 1, ((c + 1) * bins) / n);
    std::uint32_t top = 0;
    for (std::size_t b = first; b < last && b < bins; ++b) {
      top = std::max(top, counts_[b]);
    }
    const auto v = static_cast<double>(top);
    out.append(log ? std::log1p(v) / log_peak : v / peak_);
  }
  return out;
}

}  // namespace ovt::app
