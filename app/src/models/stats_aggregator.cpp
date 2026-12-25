// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/stats_aggregator.h"

#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <span>
#include <string_view>
#include <unordered_map>

#include "ovt/cxx/model/yuview_csv.hpp"
#include "stream_session.h"

namespace ovt::app {

namespace {

constexpr int kCell = 4;  // luma samples per grid cell side
constexpr int kScatterWidth = (2 * kScatterRange) + 1;
constexpr std::size_t kMaxCachedFrames = 4096;
constexpr int kNone8 = 0xFF;  // the ubyte "not applicable" sentinel of CellGrid

constexpr std::array<std::string_view, 7> kPredNames{"None", "Intra", "Inter", "Skip", "IntraBC", "PCM", "Palette"};

std::string label_for(StatsChart chart, std::int32_t key) {
  switch (chart) {
    case StatsChart::BlockSize:
      return std::to_string(key >> 16) + "x" + std::to_string(key & 0xFFFF);
    case StatsChart::PredKind:
      return key >= 0 && static_cast<std::size_t>(key) < kPredNames.size()
                 ? std::string(kPredNames[static_cast<std::size_t>(key)])
                 : "Pred " + std::to_string(key);
    case StatsChart::IntraModeY:
    case StatsChart::IntraModeC:
      return "Mode " + std::to_string(key);
    case StatsChart::QpHistogram:
      return "QP " + std::to_string(key);
    case StatsChart::TxSize:
      return std::to_string(1 << (key >> 8)) + "x" + std::to_string(1 << (key & 0xFF));
    case StatsChart::TxType:
      return "Type " + std::to_string(key);
    case StatsChart::RefIndex:
      return "Ref " + std::to_string(key);
    case StatsChart::PartitionType:
      return "Partition " + std::to_string(key);
    case StatsChart::MvMagnitude:
      return key >= kMvMagnitudeMax ? ">= " + std::to_string(kMvMagnitudeMax) + " px" : std::to_string(key) + " px";
  }
  return {};
}

constexpr std::size_t idx(StatsChart chart) {
  return static_cast<std::size_t>(chart);
}

// Stores `value` in `field`; true when it changed.
template <typename T>
bool assign(T& field, const T& value) {
  if (field == value) {
    return false;
  }
  field = value;
  return true;
}

// A vector of the grid is usable when it has one entry per cell (the plugin left it out otherwise).
template <typename Vec>
const Vec* usable(const Vec* v, std::uint64_t cells) {
  return v != nullptr && v->size() == cells ? v : nullptr;
}

}  // namespace

CellRect cell_rect_from_samples(int x, int y, int w, int h) {
  CellRect r;
  r.x0 = std::max(x, 0) / kCell;
  r.y0 = std::max(y, 0) / kCell;
  r.x1 = (std::max(x + w, 0) + kCell - 1) / kCell;
  r.y1 = (std::max(y + h, 0) + kCell - 1) / kCell;
  return r;
}

double StatsTable::percent(const StatsRow& row, StatsNorm norm) const {
  std::uint64_t part = row.count;
  std::uint64_t total = total_count;
  if (norm == StatsNorm::Area) {
    part = row.area_cells;
    total = total_area_cells;
  } else if (norm == StatsNorm::Bits) {
    part = row.bits_x8;
    total = total_bits_x8;
  }
  return total == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(total);
}

// One pass over the cells fills every chart; splitting it per chart would walk the grid ten times.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void StatsAggregator::add(const fb::FrameAnalysis& frame, const std::optional<CellRect>& region) {
  ++frames_;
  const fb::CellGrid* grid = frame.grid();
  bool grid_qp = false;
  if (grid != nullptr) {
    const std::uint64_t cw = grid->cells_w();
    const std::uint64_t ch = grid->cells_h();
    const std::uint64_t cells = cw * ch;
    const auto* block_id = usable(grid->block_id(), cells);
    const auto* pred = usable(grid->pred(), cells);
    const auto* qp = usable(grid->qp(), cells);
    const auto* mode_y = usable(grid->intra_mode_y(), cells);
    const auto* mode_c = usable(grid->intra_mode_c(), cells);
    const auto* tx_w = usable(grid->tx_log2_w(), cells);
    const auto* tx_h = usable(grid->tx_log2_h(), cells);
    const auto* tx_type = usable(grid->tx_type(), cells);
    const auto* ref0 = usable(grid->ref0(), cells);
    const auto* ref1 = usable(grid->ref1(), cells);
    const auto* bits = usable(grid->bits_x8(), cells);
    const auto* blocks = frame.blocks();
    const bool have_blocks = block_id != nullptr && blocks != nullptr && !blocks->empty();
    grid_qp = qp != nullptr;

    auto offer = [&](StatsChart chart, bool present) { available_[idx(chart)] = available_[idx(chart)] || present; };
    offer(StatsChart::BlockSize, have_blocks);
    offer(StatsChart::PartitionType, have_blocks);
    offer(StatsChart::PredKind, pred != nullptr);
    offer(StatsChart::IntraModeY, mode_y != nullptr);
    offer(StatsChart::IntraModeC, mode_c != nullptr);
    offer(StatsChart::QpHistogram, grid_qp);
    offer(StatsChart::TxSize, tx_w != nullptr && tx_h != nullptr);
    offer(StatsChart::TxType, tx_type != nullptr);
    offer(StatsChart::RefIndex, ref0 != nullptr);

    // Block id -> position in blocks[] (ids are usually the positions; the map does not rely on it).
    std::unordered_map<std::uint32_t, std::uint32_t> position;
    std::vector<bool> seen;
    if (have_blocks) {
      position.reserve(blocks->size());
      for (std::uint32_t i = 0; i < blocks->size(); ++i) {
        position.emplace(blocks->Get(i)->id(), i);
      }
      seen.assign(blocks->size(), false);
    }

    auto bump = [&](StatsChart chart, std::int32_t key, bool first, std::uint32_t cell_bits) {
      auto [it, inserted] = classes_[idx(chart)].try_emplace(key);
      if (inserted) {
        it->second.label = label_for(chart, key);
      }
      it->second.area += 1;
      it->second.count += first ? 1 : 0;
      it->second.bits += cell_bits;
    };

    const int x0 = region ? std::max(region->x0, 0) : 0;
    const int y0 = region ? std::max(region->y0, 0) : 0;
    const auto x1 = region ? std::min<std::uint64_t>(static_cast<std::uint64_t>(std::max(region->x1, 0)), cw) : cw;
    const auto y1 = region ? std::min<std::uint64_t>(static_cast<std::uint64_t>(std::max(region->y1, 0)), ch) : ch;
    for (auto y = static_cast<std::uint64_t>(y0); y < y1; ++y) {
      for (auto x = static_cast<std::uint64_t>(x0); x < x1; ++x) {
        const std::uint64_t i = (y * cw) + x;
        const fb::Block* block = nullptr;
        bool first = true;
        if (have_blocks) {
          const auto it = position.find(block_id->Get(static_cast<flatbuffers::uoffset_t>(i)));
          if (it != position.end()) {
            block = blocks->Get(it->second);
            first = !seen[it->second];
            seen[it->second] = true;
          }
        }
        const std::uint32_t cell_bits = bits != nullptr ? bits->Get(static_cast<flatbuffers::uoffset_t>(i)) : 0;
        const auto at = static_cast<flatbuffers::uoffset_t>(i);
        if (block != nullptr) {
          const fb::Rect* rect = block->rect();
          if (rect != nullptr && rect->w() > 0 && rect->h() > 0) {
            bump(StatsChart::BlockSize, (rect->w() << 16) | (rect->h() & 0xFFFF), first, cell_bits);
          }
          bump(StatsChart::PartitionType, block->partition_type(), first, cell_bits);
        }
        if (pred != nullptr) {
          bump(StatsChart::PredKind, pred->Get(at), first, cell_bits);
        }
        if (mode_y != nullptr && mode_y->Get(at) >= 0) {
          bump(StatsChart::IntraModeY, mode_y->Get(at), first, cell_bits);
        }
        if (mode_c != nullptr && mode_c->Get(at) >= 0) {
          bump(StatsChart::IntraModeC, mode_c->Get(at), first, cell_bits);
        }
        if (qp != nullptr && qp->Get(at) >= 0) {
          bump(StatsChart::QpHistogram, std::min<std::int32_t>(qp->Get(at), 255), first, cell_bits);
        }
        if (tx_w != nullptr && tx_h != nullptr && tx_w->Get(at) != kNone8 && tx_h->Get(at) != kNone8 &&
            tx_w->Get(at) <= 12 && tx_h->Get(at) <= 12) {
          bump(StatsChart::TxSize, (static_cast<std::int32_t>(tx_w->Get(at)) << 8) | tx_h->Get(at), first, cell_bits);
        }
        if (tx_type != nullptr && tx_type->Get(at) != kNone8) {
          bump(StatsChart::TxType, tx_type->Get(at), first, cell_bits);
        }
        if (ref0 != nullptr && ref0->Get(at) >= 0) {
          bump(StatsChart::RefIndex, ref0->Get(at), first, cell_bits);
        }
        if (ref1 != nullptr && ref1->Get(at) >= 0) {
          bump(StatsChart::RefIndex, ref1->Get(at), first, 0);  // the cell's bits count once, with L0
        }
      }
    }
  }

  // The QP histogram of the frame stands in when the grid has no QP (counts only, no area).
  const auto* qp_hist = frame.qp_hist();
  if (!grid_qp && !region && qp_hist != nullptr && !qp_hist->empty()) {
    available_[idx(StatsChart::QpHistogram)] = true;
    for (std::uint32_t b = 0; b < qp_hist->size(); ++b) {
      if (qp_hist->Get(b) == 0) {
        continue;
      }
      auto [it, inserted] = classes_[idx(StatsChart::QpHistogram)].try_emplace(static_cast<std::int32_t>(b));
      if (inserted) {
        it->second.label = label_for(StatsChart::QpHistogram, static_cast<std::int32_t>(b));
      }
      it->second.count += qp_hist->Get(b);
    }
  }

  // Motion vectors: magnitude histogram and scatter, in luma samples (the stored unit is 1/16).
  const auto* mvs = frame.mvs();
  if (mvs != nullptr && !mvs->empty()) {
    available_[idx(StatsChart::MvMagnitude)] = true;
    for (const fb::MotionVector* mv : *mvs) {
      const fb::Rect* rect = mv->rect();
      if (region && rect != nullptr) {
        const int cx = (rect->x() + (rect->w() / 2)) / kCell;
        const int cy = (rect->y() + (rect->h() / 2)) / kCell;
        if (cx < region->x0 || cx >= region->x1 || cy < region->y0 || cy >= region->y1) {
          continue;
        }
      }
      const double mag = std::hypot(static_cast<double>(mv->mv_x()), static_cast<double>(mv->mv_y())) / 16.0;
      const auto bin = static_cast<std::int32_t>(std::min(mag, static_cast<double>(kMvMagnitudeMax)));
      auto [it, inserted] = classes_[idx(StatsChart::MvMagnitude)].try_emplace(bin);
      if (inserted) {
        it->second.label = label_for(StatsChart::MvMagnitude, bin);
      }
      it->second.count += 1;
      if (rect != nullptr && rect->w() > 0 && rect->h() > 0) {
        it->second.area += static_cast<std::uint64_t>(rect->w()) * static_cast<std::uint64_t>(rect->h()) /
                           (static_cast<std::uint64_t>(kCell) * kCell);
      }
      const int bx = std::clamp(static_cast<int>(mv->mv_x()) >> 4, -kScatterRange, kScatterRange);
      const int by = std::clamp(static_cast<int>(mv->mv_y()) >> 4, -kScatterRange, kScatterRange);
      scatter_[((by + kScatterRange) * kScatterWidth) + bx + kScatterRange] += 1;
    }
  }
}

void StatsAggregator::merge(const StatsAggregator& other) {
  frames_ += other.frames_;
  for (std::size_t c = 0; c < classes_.size(); ++c) {
    available_[c] = available_[c] || other.available_[c];
    for (const auto& [key, acc] : other.classes_[c]) {
      auto [it, inserted] = classes_[c].try_emplace(key);
      if (inserted) {
        it->second.label = acc.label;
      }
      it->second.count += acc.count;
      it->second.area += acc.area;
      it->second.bits += acc.bits;
    }
  }
  for (const auto& [key, count] : other.scatter_) {
    scatter_[key] += count;
  }
}

StatsTable StatsAggregator::table(StatsChart chart) const {
  StatsTable out;
  out.chart = chart;
  out.available = available_[idx(chart)];
  for (const auto& [key, acc] : classes_[idx(chart)]) {
    StatsRow row;
    row.key = key;
    row.label = acc.label;
    row.count = acc.count;
    row.area_cells = acc.area;
    row.bits_x8 = acc.bits;
    out.total_count += acc.count;
    out.total_area_cells += acc.area;
    out.total_bits_x8 += acc.bits;
    out.rows.push_back(std::move(row));
  }
  return out;
}

std::vector<ScatterBin> StatsAggregator::scatter() const {
  std::vector<ScatterBin> out;
  out.reserve(scatter_.size());
  for (const auto& [key, count] : scatter_) {
    out.push_back({(key % kScatterWidth) - kScatterRange, (key / kScatterWidth) - kScatterRange, count});
  }
  return out;
}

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

bool StatisticsModel::exportCsv(const QString& path, const QString& basename, double fps) {
  if (store_ == nullptr || !index_) {
    return false;
  }
  std::vector<const fb::FrameAnalysis*> frames;
  for (const int f : scope_frames()) {
    FrameId id;
    id.decode_index = f;
    if (const fb::FrameAnalysis* analysis = store_->get(id); analysis != nullptr) {
      frames.push_back(analysis);
    }
  }
  if (frames.empty()) {
    return false;
  }
  auto display = [](const fb::FrameAnalysis* fa) {
    const fb::FrameInfo* info = fa->frame();
    return info != nullptr && info->id() != nullptr ? info->id()->display_index() : 0;
  };
  std::ranges::stable_sort(
      frames, [&](const fb::FrameAnalysis* a, const fb::FrameAnalysis* b) { return display(a) < display(b); });
  model::YuviewOptions options;
  options.basename = basename.toStdString();
  options.fps = fps;
  std::ofstream out(path.toStdString(), std::ios::binary);
  if (!out) {
    return false;
  }
  model::write_yuview_csv(out, index_->index(), std::span<const fb::FrameAnalysis* const>(frames), options);
  out.flush();
  return static_cast<bool>(out);
}

}  // namespace ovt::app
