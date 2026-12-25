// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/sample_table_model.h"

#include <QLocale>

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>

#include "flatbuffers/flatbuffers.h"

namespace ovt::app {

namespace {

QString grouped(qlonglong v) {
  return QLocale::c().toString(v).replace(QLatin1Char(','), QChar(0x2009));
}

const fb::SampleTable* verified(const std::vector<std::uint8_t>& bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  return !bytes.empty() && verifier.VerifyBuffer<fb::SampleTable>(nullptr)
             ? flatbuffers::GetRoot<fb::SampleTable>(bytes.data())
             : nullptr;
}

// Element `row` of an optional per-sample vector, or nullopt when the vector is absent or shorter.
template <typename V>
auto at(const V* v, int row) -> std::optional<decltype(v->Get(0))> {
  if (v == nullptr || row < 0 || static_cast<flatbuffers::uoffset_t>(row) >= v->size()) {
    return std::nullopt;
  }
  return v->Get(static_cast<flatbuffers::uoffset_t>(row));
}

}  // namespace

bool sum_samples(const std::vector<std::uint8_t>& bytes, SampleTotals& out) {
  const fb::SampleTable* t = verified(bytes);
  if (t == nullptr) {
    return false;
  }
  out = SampleTotals{};
  out.samples = t->count();
  if (t->duration() != nullptr) {
    for (const std::uint32_t d : *t->duration()) {
      out.duration += d;
      out.longest_sample = std::max(out.longest_sample, d);
    }
  }
  if (t->size() != nullptr) {
    for (const std::uint32_t s : *t->size()) {
      out.bytes += s;
    }
  }
  return true;
}

void SampleTableModel::setLoading(int track) {
  beginResetModel();
  bytes_.clear();
  table_ = nullptr;
  rows_ = 0;
  track_ = track;
  loading_ = true;
  endResetModel();
  Q_EMIT loaded();
}

void SampleTableModel::setTable(int track, std::vector<std::uint8_t> bytes) {
  beginResetModel();
  const bool ok = verified(bytes) != nullptr;
  bytes_ = ok ? std::move(bytes) : std::vector<std::uint8_t>();
  table_ = ok ? flatbuffers::GetRoot<fb::SampleTable>(bytes_.data()) : nullptr;
  rows_ = 0;
  if (table_ != nullptr && table_->offset() != nullptr && table_->size() != nullptr) {
    const auto n = std::min<std::uint64_t>({table_->count(), table_->offset()->size(), table_->size()->size()});
    rows_ = static_cast<int>(std::min<std::uint64_t>(n, static_cast<std::uint64_t>(std::numeric_limits<int>::max())));
  }
  track_ = track;
  loading_ = false;
  endResetModel();
  Q_EMIT loaded();
}

int SampleTableModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : rows_;
}

int SampleTableModel::columnCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : ColumnCount;
}

QVariant SampleTableModel::data(const QModelIndex& index, int role) const {
  const int row = index.row();
  if (!index.isValid() || table_ == nullptr || row < 0 || row >= rows_) {
    return {};
  }
  const auto offset = static_cast<qulonglong>(table_->offset()->Get(static_cast<flatbuffers::uoffset_t>(row)));
  const auto size = static_cast<qulonglong>(table_->size()->Get(static_cast<flatbuffers::uoffset_t>(row)));
  switch (role) {
    case SampleIndexRole:
      return row;
    case OffsetRole:
      return offset;
    case SizeRole:
      return size;
    case Qt::DisplayRole:
      break;
    default:
      return {};
  }
  const auto dts = at(table_->dts(), row);
  switch (index.column()) {
    case ColIndex:
      return row;
    case ColOffset:
      return grouped(static_cast<qlonglong>(offset));
    case ColSize:
      return grouped(static_cast<qlonglong>(size));
    case ColDts:
      return dts ? grouped(*dts) : QString();
    case ColCts:
      return dts ? grouped(*dts + at(table_->cts_offset(), row).value_or(0)) : QString();
    case ColDuration: {
      const auto d = at(table_->duration(), row);
      return d ? grouped(*d) : QString();
    }
    case ColSync:
      return at(table_->is_sync(), row).value_or(0U) != 0U ? tr("sync") : QString();
    case ColChunk: {
      const int fragment = at(table_->fragment_index(), row).value_or(-1);
      if (fragment >= 0) {
        return QStringLiteral("moof[%1]").arg(fragment);
      }
      const auto chunk = at(table_->chunk_index(), row);
      return chunk && *chunk > 0 ? grouped(*chunk) : QString();
    }
    case ColDescription: {
      const auto d = at(table_->sample_description_index(), row);
      return d ? QString::number(*d) : QString();
    }
    default:
      return {};
  }
}

QVariant SampleTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
  const QStringList names{tr("Sample"),   tr("Offset"), tr("Size"),  tr("DTS"),        tr("CTS"),
                          tr("Duration"), tr("Sync"),   tr("Chunk"), tr("Description")};
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= names.size()) {
    return {};
  }
  return names.at(section);
}

QHash<int, QByteArray> SampleTableModel::roleNames() const {
  auto roles = QAbstractTableModel::roleNames();
  roles.insert(SampleIndexRole, "sampleIndex");
  roles.insert(OffsetRole, "sampleOffset");
  roles.insert(SizeRole, "sampleSize");
  return roles;
}

}  // namespace ovt::app
