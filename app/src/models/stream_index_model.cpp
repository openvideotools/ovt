// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/stream_index_model.h"

#include "copy_as_json.h"

#include <QLocale>
#include <QString>

#include <algorithm>
#include <array>
#include <utility>

namespace ovt::app {

StreamIndexModel::StreamIndexModel(QObject* parent) : QObject(parent) {}

StreamIndexModel::~StreamIndexModel() = default;

void StreamIndexModel::setIndex(std::shared_ptr<const StreamIndexHandle> handle) {
  handle_ = std::move(handle);
  table_ = handle_ ? FrameTable(handle_->index()) : FrameTable();
  const bool had_range = range_.has_value();
  range_.reset();
  Q_EMIT indexChanged();
  if (had_range) {
    Q_EMIT rangeChanged(-1, -1);
  }
}

std::shared_ptr<const SelectionIndex> StreamIndexModel::selectionIndex() const {
  if (!handle_) {
    return nullptr;
  }
  return std::make_shared<StreamIndexAdapter>(handle_);
}

int StreamIndexModel::hidden_frame_count() const {
  int hidden = 0;
  for (int decode = 0; decode < frame_count(); ++decode) {
    hidden += table_.shown(decode) ? 0 : 1;
  }
  return hidden;
}

void StreamIndexModel::set_display_order(bool display) {
  const FrameOrder wanted = display ? FrameOrder::Display : FrameOrder::Decode;
  if (wanted == table_.order()) {
    return;
  }
  // The range follows its frames (the selection stays on the same frames): the positions of its first and last frame
  // in the new order, normalised so first <= last. A range in decode order thus becomes the span between the same two
  // frames in display order, which is what the user dragged between.
  const int first_frame = range_ ? table_.decode_index_at(range_->first) : -1;
  const int last_frame = range_ ? table_.decode_index_at(range_->second) : -1;
  table_.set_order(wanted);
  Q_EMIT orderChanged();
  if (!range_) {
    return;
  }
  const auto a = table_.position_of(first_frame);
  const auto b = table_.position_of(last_frame);
  if (!a || !b) {
    clearRange();
    return;
  }
  range_ = std::make_pair(std::min(*a, *b), std::max(*a, *b));
  Q_EMIT rangeChanged(static_cast<int>(range_->first), static_cast<int>(range_->second));
}

std::vector<SeriesColumn> StreamIndexModel::columns(const SeriesRef& series, std::size_t first, std::size_t last,
                                                    std::size_t width) {
  return table_.aggregator(series).columns(first, last, width);
}

int StreamIndexModel::decodeIndexAt(int position) const {
  return position < 0 ? -1 : table_.decode_index_at(static_cast<std::size_t>(position));
}

QString StreamIndexModel::frameSummary(int decode_index) const {
  if (decode_index < 0 || decode_index >= frame_count()) {
    return {};
  }
  static constexpr std::array<const char*, 8> kTypes{"I", "P", "B", "Key", "Inter", "IntraOnly", "Switch", "?"};
  const auto type = std::min<std::size_t>(static_cast<std::size_t>(table_.type(decode_index)), kTypes.size() - 1);
  const int display = table_.display_index_of(decode_index);
  return QStringLiteral("%1 / #%2 dec · %3 · %4 B · QP %5 · T%6 · POC %7")
      .arg(display >= 0 ? QStringLiteral("#%1 disp").arg(display) : QStringLiteral("hidden"))
      .arg(decode_index)
      .arg(QString::fromLatin1(kTypes.at(type)))
      .arg(QLocale(QLocale::English).toString(static_cast<qulonglong>(table_.size_bytes(decode_index))))
      .arg(table_.qp_base(decode_index))
      .arg(table_.temporal_id(decode_index))
      .arg(table_.poc(decode_index));
}

QString StreamIndexModel::frameJson(int decode_index) const {
  if (!handle_ || decode_index < 0) {
    return {};
  }
  const auto* frames = handle_->index().frames();
  if (frames == nullptr || static_cast<std::size_t>(decode_index) >= frames->size()) {
    return {};
  }
  return fb_table_json(frames->Get(static_cast<flatbuffers::uoffset_t>(decode_index)), fb::FrameInfoTypeTable());
}

QString StreamIndexModel::unitJson(int unit_index) const {
  if (!handle_ || unit_index < 0) {
    return {};
  }
  const auto* units = handle_->index().units();
  if (units == nullptr || static_cast<std::size_t>(unit_index) >= units->size()) {
    return {};
  }
  return fb_table_json(units->Get(static_cast<flatbuffers::uoffset_t>(unit_index)), fb::UnitTypeTable());
}

int StreamIndexModel::displayIndexOf(int decode_index) const {
  return table_.display_index_of(decode_index);
}

QVariantMap StreamIndexModel::frameDetails(int decode_index) const {
  if (decode_index < 0 || static_cast<std::size_t>(decode_index) >= table_.size()) {
    return {};
  }
  // The names of ovt::fb::FrameType, as the Timeline's tooltip writes them.
  static constexpr std::array<const char*, 8> kTypes{"I", "P", "B", "Key", "Inter", "IntraOnly", "Switch", "?"};
  const auto type = static_cast<std::size_t>(table_.type(decode_index));
  return {{QStringLiteral("decode"), decode_index},
          {QStringLiteral("display"), table_.display_index_of(decode_index)},
          {QStringLiteral("type"), QString::fromLatin1(kTypes.at(std::min<std::size_t>(type, kTypes.size() - 1)))},
          {QStringLiteral("sizeBytes"), static_cast<qulonglong>(table_.size_bytes(decode_index))},
          {QStringLiteral("qp"), table_.qp_base(decode_index)},
          {QStringLiteral("temporalId"), table_.temporal_id(decode_index)},
          {QStringLiteral("poc"), static_cast<qlonglong>(table_.poc(decode_index))},
          {QStringLiteral("pts"), static_cast<qlonglong>(table_.pts(decode_index))},
          {QStringLiteral("key"), table_.is_rap(decode_index)}};
}

int StreamIndexModel::positionOf(int decode_index) const {
  const auto position = table_.position_of(decode_index);
  return position ? static_cast<int>(*position) : -1;
}

void StreamIndexModel::setRange(int first, int last) {
  if (table_.size() == 0) {
    return;
  }
  const auto clamp = [this](int v) {
    return std::min<std::size_t>(static_cast<std::size_t>(std::max(v, 0)), table_.size() - 1);
  };
  std::size_t a = clamp(first);
  std::size_t b = clamp(last);
  if (a > b) {
    std::swap(a, b);
  }
  if (range_ && range_->first == a && range_->second == b) {
    return;
  }
  range_ = std::make_pair(a, b);
  Q_EMIT rangeChanged(static_cast<int>(a), static_cast<int>(b));
}

void StreamIndexModel::clearRange() {
  if (range_) {
    range_.reset();
    Q_EMIT rangeChanged(-1, -1);
  }
}

std::optional<RangeStats> StreamIndexModel::range_stats() const {
  return range_ ? table_.range_stats(range_->first, range_->second) : std::nullopt;
}

QVariantMap StreamIndexModel::range_stats_map() const {
  QVariantMap out;
  if (const auto stats = range_stats()) {
    out.insert(QStringLiteral("frames"), static_cast<qulonglong>(stats->frames));
    out.insert(QStringLiteral("bytes"), static_cast<qulonglong>(stats->bytes));
    out.insert(QStringLiteral("seconds"), stats->seconds);
    out.insert(QStringLiteral("bitsPerSecond"), stats->bits_per_second);
    out.insert(QStringLiteral("meanQp"), stats->mean_qp);
    out.insert(QStringLiteral("firstDecodeIndex"), stats->first_decode_index);
    out.insert(QStringLiteral("lastDecodeIndex"), stats->last_decode_index);
  }
  return out;
}

}  // namespace ovt::app
