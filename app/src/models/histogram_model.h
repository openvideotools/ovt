// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HistogramModel (chapter 4 FR-PLN-006, FR-GUI-001; WI-1.471): the data behind the Histogram panel. It counts the code
// values of one plane of the picture the Picture panel shows, over the region its view shows (zoom, pan, crop), one
// bin per code value of the bit depth (256 / 1024 / 4096 … bins), with the range markers of the picture's effective
// colour description: 16 << (bd − 8) and 235 << (bd − 8) (luma) or 240 << (bd − 8) (chroma) for limited range.
//
//   - Inputs: `host` is the main window's PictureHost (ExportActions.pictureHost); the model reads its picture, zoom,
//     pan, crop flag, plane mode and pixel size and recounts on every change of them. Tests (and builds without the
//     PictureHost item) give the same inputs through set_frame() / set_view().
//   - Plane: `planeChoice` −1 follows the Picture's plane mode (U → Cb, V → Cr, YUV and Gray → Y); 0..2 pins a plane.
//   - Timing: changes are coalesced into one count on the next event-loop turn (a wheel burst counts once); the count
//     itself is the CPU reduction of libovt-render (measure/code_histogram.h) over the CPU copy of the frame, so it
//     needs no GPU readback. `latencyMs` is the time from the first change of a burst to the new histogram, the
//     100 ms bound of FR-PLN-006. Nothing is counted while `active` is false (the panel is hidden).
//
// GUI thread only.

#ifndef OVT_APP_MODELS_HISTOGRAM_MODEL_H
#define OVT_APP_MODELS_HISTOGRAM_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QElapsedTimer>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <memory>
#include <vector>

#include "picture_frame.h"

namespace ovt::app {

class HistogramModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  // The PictureHost whose picture and view the histogram follows (QObject* so that QML can pass null).
  Q_PROPERTY(QObject* host READ host WRITE set_host NOTIFY hostChanged)
  // Count only while true (the panel is visible).
  Q_PROPERTY(bool active READ active WRITE set_active NOTIFY activeChanged)
  // −1 = follow the Picture's plane mode; 0 Y, 1 U (Cb), 2 V (Cr).
  Q_PROPERTY(int planeChoice READ plane_choice WRITE set_plane_choice NOTIFY planeChoiceChanged)

  // The last count (histogramChanged).
  Q_PROPERTY(bool valid READ valid NOTIFY histogramChanged)
  Q_PROPERTY(QString status READ status NOTIFY histogramChanged)  // why nothing is shown; "" when valid
  Q_PROPERTY(int plane READ plane NOTIFY histogramChanged)        // 0..2, −1 when invalid
  Q_PROPERTY(int bitDepth READ bit_depth NOTIFY histogramChanged)
  Q_PROPERTY(int binCount READ bin_count NOTIFY histogramChanged)
  Q_PROPERTY(double samples READ samples NOTIFY histogramChanged)  // counted samples (double: QML has no 64-bit int)
  Q_PROPERTY(double peak READ peak NOTIFY histogramChanged)        // the largest bin count
  Q_PROPERTY(QRect lumaRegion READ luma_region NOTIFY histogramChanged)    // the visible region, luma samples
  Q_PROPERTY(QRect planeRegion READ plane_region NOTIFY histogramChanged)  // the counted samples, plane grid
  Q_PROPERTY(int rangeLow READ range_low NOTIFY histogramChanged)
  Q_PROPERTY(int rangeHigh READ range_high NOTIFY histogramChanged)
  Q_PROPERTY(bool fullRange READ full_range NOTIFY histogramChanged)
  Q_PROPERTY(int displayIndex READ display_index NOTIFY histogramChanged)  // of the counted frame, −1 when none
  Q_PROPERTY(int revision READ revision NOTIFY histogramChanged)           // +1 per count
  Q_PROPERTY(double latencyMs READ latency_ms NOTIFY histogramChanged)

 public:
  explicit HistogramModel(QObject* parent = nullptr);
  ~HistogramModel() override;
  HistogramModel(const HistogramModel&) = delete;
  HistogramModel& operator=(const HistogramModel&) = delete;
  HistogramModel(HistogramModel&&) = delete;
  HistogramModel& operator=(HistogramModel&&) = delete;

  [[nodiscard]] QObject* host() const { return host_; }
  void set_host(QObject* host);
  [[nodiscard]] bool active() const noexcept { return active_; }
  void set_active(bool on);
  [[nodiscard]] int plane_choice() const noexcept { return plane_choice_; }
  void set_plane_choice(int choice);

  // The inputs the host gives, for tests and hosts other than PictureHost. viewport = the picture item's size in
  // device pixels; zoom <= 0 = fit; plane_mode = ViewState.plane_mode (0 YUV, 1 Y, 2 U, 3 V, 4 Gray).
  void set_frame(std::shared_ptr<const PictureFrame> frame);
  void set_view(double zoom, double pan_x, double pan_y, bool show_cropped, QSize viewport, int plane_mode);
  // Counts now instead of on the next event-loop turn (tests).
  void refresh_now();

  [[nodiscard]] bool valid() const noexcept { return plane_ >= 0; }
  [[nodiscard]] QString status() const { return status_; }
  [[nodiscard]] int plane() const noexcept { return plane_; }
  [[nodiscard]] int bit_depth() const noexcept { return bit_depth_; }
  [[nodiscard]] int bin_count() const noexcept { return static_cast<int>(counts_.size()); }
  [[nodiscard]] double samples() const noexcept { return static_cast<double>(samples_); }
  [[nodiscard]] double peak() const noexcept { return peak_; }
  [[nodiscard]] QRect luma_region() const noexcept { return luma_region_; }
  [[nodiscard]] QRect plane_region() const noexcept { return plane_region_; }
  [[nodiscard]] int range_low() const noexcept { return range_low_; }
  [[nodiscard]] int range_high() const noexcept { return range_high_; }
  [[nodiscard]] bool full_range() const noexcept { return full_range_; }
  [[nodiscard]] int display_index() const noexcept { return display_index_; }
  [[nodiscard]] int revision() const noexcept { return revision_; }
  [[nodiscard]] double latency_ms() const noexcept { return latency_ms_; }
  [[nodiscard]] const std::vector<std::uint32_t>& counts() const noexcept { return counts_; }

  // The count of code value `bin` (0 outside the bins).
  Q_INVOKABLE [[nodiscard]] double count(int bin) const;
  // The bins folded into `columns` columns (the chart's pixel columns): each the largest bin count of its codes,
  // divided by the peak (linear) or log(1 + count) / log(1 + peak) (log). Empty when invalid.
  Q_INVOKABLE [[nodiscard]] QVariantList columns(int columns, bool log) const;

 Q_SIGNALS:
  void hostChanged();
  void activeChanged();
  void planeChoiceChanged();
  void histogramChanged();

 private:
  void pull_from_host();
  void schedule();
  void count_now();
  void clear(const QString& reason);

  QPointer<QObject> host_;
  QList<QMetaObject::Connection> host_connections_;
  bool active_ = true;
  int plane_choice_ = -1;

  std::shared_ptr<const PictureFrame> frame_;
  double zoom_ = 0.0;
  double pan_x_ = 0.0;
  double pan_y_ = 0.0;
  bool show_cropped_ = true;
  QSize viewport_;
  int plane_mode_ = 0;

  bool scheduled_ = false;
  QElapsedTimer since_change_;

  QString status_;
  int plane_ = -1;
  int bit_depth_ = 0;
  std::vector<std::uint32_t> counts_;
  std::uint64_t samples_ = 0;
  double peak_ = 0.0;
  QRect luma_region_;
  QRect plane_region_;
  int range_low_ = 0;
  int range_high_ = 0;
  bool full_range_ = false;
  int display_index_ = -1;
  int revision_ = 0;
  double latency_ms_ = 0.0;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_HISTOGRAM_MODEL_H
