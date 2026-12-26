// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/stats_aggregator.h"

#include <QFile>
#include <QVariantMap>

#include <algorithm>
#include <string>

#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr std::size_t kMaxCachedFrames = 4096;

// Stores `value` in `field`; true when it changed.
template <typename T>
bool assign(T& field, const T& value) {
  if (field == value) {
    return false;
  }
  field = value;
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

StatisticsModel::StatisticsModel(QObject* parent) : QObject(parent) {}

bool StatisticsModel::graphsAvailable() {
#if defined(OVT_HAVE_QT_GRAPHS)
  return true;
#else
  return false;
#endif
}

void StatisticsModel::setStore(FrameAnalysisStore* store) {
  if (store == store_.data()) {
    return;
  }
  if (store_ != nullptr) {
    store_->disconnect(this);
  }
  store_ = store;
  frame_cache_.clear();
  requested_.clear();
  failed_.clear();
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, &StatisticsModel::on_arrived);
    connect(store_, &FrameAnalysisStore::failed, this, &StatisticsModel::on_failed);
    connect(store_, &QObject::destroyed, this, &StatisticsModel::refresh);
  }
  Q_EMIT storeChanged();
  recompute();
}

void StatisticsModel::scope_changed() {
  Q_EMIT scopeChanged();
  recompute();
}

void StatisticsModel::setScope(int scope) {
  if (scope >= Frame && scope <= Range && assign(scope_, scope)) {
    scope_changed();
  }
}

void StatisticsModel::setFrame(int decode_index) {
  if (assign(frame_, decode_index)) {
    scope_changed();
  }
}

void StatisticsModel::setRangeFirst(int decode_index) {
  if (assign(range_first_, decode_index)) {
    scope_changed();
  }
}

void StatisticsModel::setRangeLast(int decode_index) {
  if (assign(range_last_, decode_index)) {
    scope_changed();
  }
}

void StatisticsModel::setSelectionRect(const QRect& rect) {
  if (assign(selection_, rect)) {
    scope_ == Selection ? scope_changed() : Q_EMIT scopeChanged();
  }
}

void StatisticsModel::setChart(int chart) {
  if (chart >= BlockSize && chart <= MvScatter && assign(chart_, chart)) {
    rebuild_rows();
    Q_EMIT resultChanged();
  }
}

void StatisticsModel::setNormalisation(int norm) {
  if (norm >= Count && norm <= Bits && assign(norm_, norm)) {
    rebuild_rows();
    Q_EMIT resultChanged();
  }
}

std::vector<int> StatisticsModel::scope_frames() const {
  std::vector<int> frames;
  if (scope_ != Range) {
    if (frame_ >= 0) {
      frames.push_back(frame_);
    }
    return frames;
  }
  const int first = std::max(range_first_, 0);
  const int last = std::min(range_last_, first + kMaxRangeFrames - 1);
  for (int f = first; f <= last; ++f) {
    frames.push_back(f);
  }
  return frames;
}

void StatisticsModel::refresh() {
  frame_cache_.clear();
  failed_.clear();
  recompute();
}

void StatisticsModel::bindSessions(QObject* sessions) {
  auto* hub = qobject_cast<StreamSessions*>(sessions);
  if (hub == nullptr) {
    return;
  }
  setIndex(hub->activeHandle());
  connect(hub, &StreamSessions::activeChanged, this, [this, hub] { setIndex(hub->activeHandle()); });
}

void StatisticsModel::analyseScope() {
  if (store_ == nullptr) {
    return;
  }
  for (const int f : scope_frames()) {
    FrameId id;
    id.decode_index = f;
    if (!store_->contains(id)) {
      failed_.erase(f);
    }
  }
  request_next(scope_frames());
}

void StatisticsModel::on_arrived(FrameId frame) {
  const bool ours = requested_.erase(frame.decode_index) > 0;
  const std::vector<int> frames = scope_frames();
  if (ours || std::ranges::find(frames, frame.decode_index) != frames.end()) {
    recompute();
  }
}

void StatisticsModel::on_failed(FrameId frame) {
  if (requested_.erase(frame.decode_index) > 0) {
    failed_.insert(frame.decode_index);
    recompute();
  }
}

void StatisticsModel::recompute() {
  aggregate_ = StatsAggregator();
  analysed_ = 0;
  const std::vector<int> frames = scope_frames();
  in_scope_ = static_cast<int>(frames.size());
  std::optional<CellRect> region;
  if (scope_ == Selection && !selection_.isEmpty()) {
    region = cell_rect_from_samples(selection_.x(), selection_.y(), selection_.width(), selection_.height());
  }
  std::vector<int> missing;
  for (const int f : frames) {
    FrameId id;
    id.decode_index = f;
    if (scope_ != Selection) {
      if (const auto cached = frame_cache_.find(f); cached != frame_cache_.end()) {
        aggregate_.merge(cached->second);
        ++analysed_;
        continue;
      }
    }
    const fb::FrameAnalysis* analysis = store_ != nullptr ? store_->get(id) : nullptr;
    if (analysis == nullptr) {
      missing.push_back(f);
      continue;
    }
    ++analysed_;
    if (scope_ == Selection) {
      aggregate_.add(*analysis, region);
    } else {
      StatsAggregator one;
      one.add(*analysis);
      aggregate_.merge(one);
      if (frame_cache_.size() < kMaxCachedFrames) {
        frame_cache_.emplace(f, std::move(one));
      }
    }
  }
  rebuild_rows();
  // Range analyses what is missing by itself, one job at a time so that each arrival refreshes the chart; a single
  // frame follows the store's Auto-analyse preference (the panel's button covers the rest).
  if (!missing.empty() && store_ != nullptr && (scope_ == Range || store_->autoAnalyse())) {
    request_next(missing);
  }
  Q_EMIT resultChanged();
}

void StatisticsModel::request_next(const std::vector<int>& missing) {
  if (store_ == nullptr || !requested_.empty()) {
    return;
  }
  for (const int f : missing) {
    FrameId id;
    id.decode_index = f;
    if (failed_.contains(f) || store_->contains(id)) {
      continue;
    }
    requested_.insert(f);
    store_->request(id, /*immediate=*/true);
    return;
  }
}

void StatisticsModel::rebuild_rows() {
  rows_.clear();
  scatter_bins_.clear();
  available_ = false;
  if (chart_ == MvScatter) {
    for (const ScatterBin& bin : aggregate_.scatter()) {
      scatter_bins_.push_back(QVariantMap{{"x", bin.x}, {"y", bin.y}, {"count", bin.count}});
    }
    available_ = !scatter_bins_.isEmpty();
    return;
  }
  const StatsTable table = aggregate_.table(static_cast<StatsChart>(chart_));
  available_ = table.available;
  for (const StatsRow& row : table.rows) {
    rows_.push_back(QVariantMap{{"key", row.key},
                                {"label", QString::fromStdString(row.label)},
                                {"count", static_cast<qulonglong>(row.count)},
                                {"countPercent", table.percent(row, StatsNorm::Count)},
                                {"areaCells", static_cast<qulonglong>(row.area_cells)},
                                {"areaPercent", table.percent(row, StatsNorm::Area)},
                                {"bitsPercent", table.percent(row, StatsNorm::Bits)},
                                {"percent", table.percent(row, static_cast<StatsNorm>(norm_))}});
  }
}

bool StatisticsModel::exportCsv(const QString& path) {
  if (store_ == nullptr || aggregate_.frames() == 0) {
    return false;
  }
  const std::string csv = analysis::stats_csv(aggregate_);
  QFile out(path);
  return out.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
         out.write(csv.data(), static_cast<qint64>(csv.size())) == static_cast<qint64>(csv.size());
}

}  // namespace ovt::app
