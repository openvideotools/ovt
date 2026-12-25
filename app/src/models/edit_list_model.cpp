// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/edit_list_model.h"

#include <QLocale>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>

#include "flatbuffers/flatbuffers.h"

namespace ovt::app {

namespace {

QString grouped(qlonglong v) {
  return QLocale::c().toString(v).replace(QLatin1Char(','), QChar(0x2009));
}

QString grouped(qulonglong v) {
  return QLocale::c().toString(v).replace(QLatin1Char(','), QChar(0x2009));
}

template <typename T>
const T* verified(const std::vector<std::uint8_t>& bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  return !bytes.empty() && verifier.VerifyBuffer<T>(nullptr) ? flatbuffers::GetRoot<T>(bytes.data()) : nullptr;
}

// The number of `sorted` values in the open interval (lo, hi); lo empty = from the start.
std::uint64_t count_between(const std::vector<std::int64_t>& sorted, std::optional<std::int64_t> lo, std::int64_t hi) {
  const auto end = std::ranges::lower_bound(sorted, hi);
  const auto begin = lo ? std::ranges::upper_bound(sorted, *lo) : sorted.begin();
  return begin < end ? static_cast<std::uint64_t>(end - begin) : 0;
}

}  // namespace

std::vector<SegmentSkips> edit_list_skips(const std::vector<std::uint8_t>& edit_list,
                                          const std::vector<std::uint8_t>& samples) {
  const auto* list = verified<fb::EditList>(edit_list);
  const auto* table = verified<fb::SampleTable>(samples);
  if (list == nullptr || list->segments() == nullptr || table == nullptr || table->dts() == nullptr) {
    return {};
  }
  // Composition time per sample (decode order), and the same sorted for the interval counts.
  const flatbuffers::uoffset_t n = table->dts()->size();
  std::vector<std::int64_t> cts(n);
  for (flatbuffers::uoffset_t i = 0; i < n; ++i) {
    const auto offset =
        table->cts_offset() != nullptr && i < table->cts_offset()->size() ? table->cts_offset()->Get(i) : 0;
    cts[i] = table->dts()->Get(i) + offset;
  }
  std::vector<std::int64_t> sorted = cts;
  std::ranges::sort(sorted);
  const auto cts_of = [&](std::int64_t sample) -> std::optional<std::int64_t> {
    return sample >= 0 && static_cast<std::uint64_t>(sample) < n ? std::optional(cts[static_cast<std::size_t>(sample)])
                                                                 : std::nullopt;
  };

  std::vector<SegmentSkips> out(list->segments()->size());
  std::optional<std::int64_t> shown_until;  // the composition time of the last sample shown so far
  std::size_t last_normal = out.size();     // none yet
  std::int64_t last_normal_end = 0;         // the composition time of its last sample
  for (flatbuffers::uoffset_t k = 0; k < list->segments()->size(); ++k) {
    const fb::EditSegment* seg = list->segments()->Get(k);
    const std::string_view kind = seg->kind() != nullptr ? seg->kind()->string_view() : std::string_view();
    const auto first = cts_of(seg->first_sample());
    const auto last = cts_of(seg->last_sample());
    if (!first || !last) {
      continue;
    }
    if (kind == "normal") {
      out[k].before = count_between(sorted, shown_until, *first);
      last_normal = k;
      last_normal_end = *last;
      shown_until = *last;
    } else if (kind == "dwell") {
      shown_until = *first;
    }
  }
  if (last_normal < out.size()) {
    out[last_normal].after =
        static_cast<std::uint64_t>(sorted.end() - std::ranges::upper_bound(sorted, last_normal_end));
  }
  return out;
}

void EditListModel::setLoading(int track) {
  beginResetModel();
  bytes_.clear();
  list_ = nullptr;
  skips_.clear();
  rows_ = 0;
  track_ = track;
  loading_ = true;
  present_ = true;
  endResetModel();
  Q_EMIT loaded();
}

void EditListModel::setList(int track, std::vector<std::uint8_t> bytes, std::vector<SegmentSkips> skips, bool present) {
  beginResetModel();
  const bool ok = verified<fb::EditList>(bytes) != nullptr;
  bytes_ = ok ? std::move(bytes) : std::vector<std::uint8_t>();
  list_ = ok ? flatbuffers::GetRoot<fb::EditList>(bytes_.data()) : nullptr;
  rows_ = 0;
  if (list_ != nullptr && list_->segments() != nullptr) {
    rows_ = static_cast<int>(std::min<std::uint64_t>(list_->segments()->size(),
                                                     static_cast<std::uint64_t>(std::numeric_limits<int>::max())));
  }
  skips_ = std::move(skips);
  track_ = track;
  loading_ = false;
  present_ = present;
  endResetModel();
  Q_EMIT loaded();
}

QString EditListModel::summary() const {
  if (list_ == nullptr) {
    return {};
  }
  QString text = tr("Presentation duration %1 (movie timescale)")
                     .arg(grouped(static_cast<qulonglong>(list_->total_presentation_duration())));
  if (list_->implied_start_offset() != 0) {
    text += tr(" · starts at media time %1 (track timescale)")
                .arg(grouped(static_cast<qlonglong>(list_->implied_start_offset())));
  }
  if (list_->negative_cts_compensation()) {
    text += tr(" · removes the initial composition delay");
  }
  return text;
}

QStringList EditListModel::findings() const {
  QStringList out;
  if (list_ == nullptr || list_->diagnostics() == nullptr) {
    return out;
  }
  for (const fb::Diagnostic* d : *list_->diagnostics()) {
    out.append(QStringLiteral("%1: %2").arg(
        d->code() != nullptr ? QString::fromStdString(d->code()->str()) : QString(),
        d->message() != nullptr ? QString::fromStdString(d->message()->str()) : QString()));
  }
  return out;
}

int EditListModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : rows_;
}

int EditListModel::columnCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : ColumnCount;
}

QString EditListModel::skips_text(int row) const {
  if (row < 0 || static_cast<std::size_t>(row) >= skips_.size()) {
    return {};
  }
  const SegmentSkips& s = skips_[static_cast<std::size_t>(row)];
  const auto before = static_cast<int>(std::min<std::uint64_t>(s.before, std::numeric_limits<int>::max()));
  const auto after = static_cast<int>(std::min<std::uint64_t>(s.after, std::numeric_limits<int>::max()));
  if (before > 0 && after > 0) {
    return tr("skips %n sample(s)", "", before) + tr(", %n at the end", "", after);
  }
  if (before > 0) {
    return tr("skips %n sample(s)", "", before);
  }
  if (after > 0) {
    return tr("skips %n sample(s) at the end", "", after);
  }
  return {};
}

QVariant EditListModel::data(const QModelIndex& index, int role) const {
  const int row = index.row();
  if (!index.isValid() || list_ == nullptr || row < 0 || row >= rows_) {
    return {};
  }
  const fb::EditSegment* seg = list_->segments()->Get(static_cast<flatbuffers::uoffset_t>(row));
  switch (role) {
    case FirstSampleRole:
      return static_cast<qlonglong>(seg->first_sample());
    case LastSampleRole:
      return static_cast<qlonglong>(seg->last_sample());
    case Qt::DisplayRole:
      break;
    default:
      return {};
  }
  const QString kind = seg->kind() != nullptr ? QString::fromStdString(seg->kind()->str()) : QString();
  switch (index.column()) {
    case ColSegment:
      return row;
    case ColKind:
      if (kind == QLatin1String("normal")) {
        return present_ ? tr("normal") : tr("normal (implicit)");
      }
      if (kind == QLatin1String("empty")) {
        return tr("empty");
      }
      if (kind == QLatin1String("dwell")) {
        return tr("dwell");
      }
      return kind == QLatin1String("rate") ? tr("rate") : kind;
    case ColMediaTime:
      return seg->media_time() < 0 ? QString() : grouped(static_cast<qlonglong>(seg->media_time()));
    case ColDuration:
      return grouped(static_cast<qulonglong>(seg->segment_duration()));
    case ColRate:
      return QString::number(seg->media_rate(), 'g', 6);
    case ColPresentation:
      return QStringLiteral("%1 – %2").arg(grouped(static_cast<qulonglong>(seg->presentation_start())),
                                           grouped(static_cast<qulonglong>(seg->presentation_end())));
    case ColSamples:
      if (seg->first_sample() < 0 || seg->last_sample() < 0) {
        return QString();
      }
      return seg->first_sample() == seg->last_sample()
                 ? grouped(static_cast<qlonglong>(seg->first_sample()))
                 : QStringLiteral("%1 – %2").arg(grouped(static_cast<qlonglong>(seg->first_sample())),
                                                 grouped(static_cast<qlonglong>(seg->last_sample())));
    case ColSkips:
      return skips_text(row);
    default:
      return {};
  }
}

QVariant EditListModel::headerData(int section, Qt::Orientation orientation, int role) const {
  const QStringList names{tr("Segment"), tr("Kind"),         tr("Media time"), tr("Duration"),
                          tr("Rate"),    tr("Presentation"), tr("Samples"),    tr("Skips")};
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= names.size()) {
    return {};
  }
  return names.at(section);
}

QHash<int, QByteArray> EditListModel::roleNames() const {
  auto roles = QAbstractTableModel::roleNames();
  roles.insert(FirstSampleRole, "firstSample");
  roles.insert(LastSampleRole, "lastSample");
  return roles;
}

}  // namespace ovt::app
