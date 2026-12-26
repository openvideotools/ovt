// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/fragment_model.h"

#include <QLocale>

#include <cmath>
#include <utility>

#include "flatbuffers/flatbuffers.h"
#include "models/container_tree_model.h"

namespace ovt::app {

namespace {

QString str(const flatbuffers::String* s) {
  return s == nullptr ? QString() : QString::fromUtf8(s->data(), static_cast<qsizetype>(s->size()));
}

QString grouped(std::uint64_t v) {
  return QLocale::c().toString(static_cast<qulonglong>(v)).replace(QLatin1Char(','), QChar(0x2009));
}

QString header_of(const QStringList& names, int section, Qt::Orientation orientation, int role) {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= names.size()) {
    return {};
  }
  return names.at(section);
}

}  // namespace

// ---- TrackTableModel ---------------------------------------------------------------------------------------------

void TrackTableModel::setTree(std::shared_ptr<const ContainerTreeSnapshot> snapshot) {
  beginResetModel();
  snapshot_ = std::move(snapshot);
  if (!snapshot_) {
    totals_.clear();
  }
  endResetModel();
}

void TrackTableModel::setTotals(int track_index, const SampleTotals& totals) {
  totals_[track_index] = totals;
  if (rowCount() > 0) {
    Q_EMIT dataChanged(index(0, ColDuration), index(rowCount() - 1, ColBitrate));
  }
}

std::optional<std::uint64_t> TrackTableModel::mehd() const {
  const auto* root = snapshot_ ? snapshot_->tree->root() : nullptr;
  const auto child = [](const auto* boxes, std::string_view fourcc) -> const fb::BoxNode* {
    if (boxes != nullptr) {
      for (const fb::BoxNode* b : *boxes) {
        if (b != nullptr && b->fourcc() != nullptr && b->fourcc()->string_view() == fourcc) {
          return b;
        }
      }
    }
    return nullptr;
  };
  const fb::BoxNode* moov = child(root, "moov");
  const fb::BoxNode* mvex = moov != nullptr ? child(moov->children(), "mvex") : nullptr;
  const fb::BoxNode* box = mvex != nullptr ? child(mvex->children(), "mehd") : nullptr;
  if (box == nullptr || box->fields() == nullptr) {
    return std::nullopt;
  }
  for (const fb::Field* f : *box->fields()) {
    if (f != nullptr && f->name() != nullptr && f->name()->string_view() == "fragment_duration") {
      return f->uvalue();
    }
  }
  return std::nullopt;
}

// Duration, Samples and Bitrate of a fragmented track (#1466); other cells and roles fall through (invalid QVariant).
QVariant TrackTableModel::fragmented_cell(const fb::TrackInfo& t, int column, int role) const {
  const auto it = totals_.find(static_cast<int>(t.index()));
  const std::optional<std::uint64_t> declared = mehd();
  const double declared_s = declared && t.movie_timescale() > 0
                                ? static_cast<double>(*declared) / static_cast<double>(t.movie_timescale())
                                : -1.0;
  const auto seconds = [](double s) { return QStringLiteral("%1 s").arg(s, 0, 'f', 3); };
  if (it == totals_.end()) {  // fragments not all read: the moov part is a lower bound
    if (role != Qt::DisplayRole) {
      return {};
    }
    switch (column) {
      case ColDuration:
        return declared_s >= 0 ? tr("%1 (mehd)").arg(seconds(declared_s))
                               : tr("≥ %1").arg(seconds(std::max(t.duration_seconds(), 0.0)));
      case ColSamples:
        return tr("≥ %1 (fragments not all read)").arg(grouped(t.sample_count()));
      case ColBitrate:
        return t.bitrate_avg_bps() > 0 ? tr("≥ %1 kb/s").arg(grouped(t.bitrate_avg_bps() / 1000U)) : QString();
      default:
        return {};
    }
  }
  const SampleTotals& sum = it->second;
  const double sum_s = t.timescale() > 0 ? static_cast<double>(sum.duration) / static_cast<double>(t.timescale()) : 0.0;
  if (role == Qt::ToolTipRole) {
    const double tolerance =
        t.timescale() > 0 ? static_cast<double>(sum.longest_sample) / static_cast<double>(t.timescale()) : 0.0;
    return column == ColDuration && declared_s >= 0 && std::abs(declared_s - sum_s) > tolerance
               ? tr("mehd declares %1").arg(seconds(declared_s))
               : QVariant();
  }
  if (role != Qt::DisplayRole) {
    return {};
  }
  switch (column) {
    case ColDuration:
      return tr("%1 (incl. fragments)").arg(seconds(sum_s));
    case ColSamples:
      return tr("%1 (incl. fragments)").arg(grouped(sum.samples));
    case ColBitrate:
      return sum_s > 0
                 ? tr("%1 kb/s (incl. fragments)")
                       .arg(grouped(static_cast<std::uint64_t>(static_cast<double>(sum.bytes) * 8.0 / sum_s / 1000.0)))
                 : QString();
    default:
      return {};
  }
}

const fb::TrackInfo* TrackTableModel::track(int row) const {
  const auto* tracks = snapshot_ ? snapshot_->tree->tracks() : nullptr;
  return tracks != nullptr && row >= 0 && row < static_cast<int>(tracks->size())
             ? tracks->Get(static_cast<flatbuffers::uoffset_t>(row))
             : nullptr;
}

int TrackTableModel::rowCount(const QModelIndex& parent) const {
  const auto* tracks = snapshot_ && !parent.isValid() ? snapshot_->tree->tracks() : nullptr;
  return tracks != nullptr ? static_cast<int>(tracks->size()) : 0;
}

int TrackTableModel::columnCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : ColumnCount;
}

QVariant TrackTableModel::data(const QModelIndex& index, int role) const {
  const fb::TrackInfo* t = index.isValid() ? track(index.row()) : nullptr;
  if (t == nullptr) {
    return {};
  }
  if (role == TrakOffsetRole) {
    return static_cast<qulonglong>(t->trak_offset());
  }
  if (role == TrackIndexRole) {
    return static_cast<int>(t->index());
  }
  const int column = index.column();
  if (t->is_fragmented() && (column == ColDuration || column == ColSamples || column == ColBitrate)) {
    return fragmented_cell(*t, column, role);
  }
  if (role != Qt::DisplayRole) {
    return {};
  }
  switch (index.column()) {
    case ColId:
      return static_cast<qulonglong>(t->track_id());
    case ColHandler:
      return str(t->handler_fourcc());
    case ColCodec: {
      // codec_string, else the sample entry, else the codec enum: an elementary stream has neither string (#1669).
      const QString codec = str(t->codec_string());
      if (!codec.isEmpty()) {
        return codec;
      }
      const QString fourcc = str(t->sample_entry_fourcc());
      if (!fourcc.isEmpty()) {
        return fourcc;
      }
      return t->codec() == fb::Codec::Unknown ? QString() : QString::fromLatin1(fb::EnumNameCodec(t->codec()));
    }
    case ColSize:
      return t->coded_width() > 0 ? QStringLiteral("%1×%2").arg(t->coded_width()).arg(t->coded_height()) : QString();
    case ColTimescale:
      return grouped(t->timescale());
    case ColDuration:
      return t->duration_seconds() < 0 ? QObject::tr("unknown")
                                       : QStringLiteral("%1 s").arg(t->duration_seconds(), 0, 'f', 3);
    case ColSamples:
      return grouped(t->sample_count());
    case ColBitrate:
      return t->bitrate_avg_bps() > 0 ? QStringLiteral("%1 kb/s").arg(grouped(t->bitrate_avg_bps() / 1000U))
                                      : QString();
    case ColLanguage:
      return str(t->language());
    default:
      return {};
  }
}

QVariant TrackTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
  return header_of({tr("ID"), tr("Handler"), tr("Codec"), tr("Size"), tr("Timescale"), tr("Duration"), tr("Samples"),
                    tr("Bitrate"), tr("Language")},
                   section, orientation, role);
}

QHash<int, QByteArray> TrackTableModel::roleNames() const {
  auto roles = QAbstractTableModel::roleNames();
  roles.insert(TrakOffsetRole, "trakOffset");
  roles.insert(TrackIndexRole, "trackIndex");
  return roles;
}

// ---- FragmentModel -----------------------------------------------------------------------------------------------

void FragmentModel::setLoading(int track) {
  beginResetModel();
  bytes_.clear();
  timeline_ = nullptr;
  track_ = track;
  loading_ = true;
  endResetModel();
  Q_EMIT loaded();
}

void FragmentModel::setTimeline(int track, std::vector<std::uint8_t> bytes) {
  beginResetModel();
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  const bool ok = !bytes.empty() && verifier.VerifyBuffer<fb::FragmentTimeline>(nullptr);
  bytes_ = ok ? std::move(bytes) : std::vector<std::uint8_t>();
  timeline_ = ok ? flatbuffers::GetRoot<fb::FragmentTimeline>(bytes_.data()) : nullptr;
  track_ = track;
  loading_ = false;
  endResetModel();
  Q_EMIT loaded();
}

const fb::FragmentInfo* FragmentModel::fragment(int row) const {
  const auto* fragments = timeline_ != nullptr ? timeline_->fragments() : nullptr;
  return fragments != nullptr && row >= 0 && row < static_cast<int>(fragments->size())
             ? fragments->Get(static_cast<flatbuffers::uoffset_t>(row))
             : nullptr;
}

const fb::TrafInfo* FragmentModel::traf(const fb::FragmentInfo& f) const {
  if (f.trafs() == nullptr) {
    return nullptr;
  }
  for (const fb::TrafInfo* t : *f.trafs()) {
    if (t != nullptr && t->track_id() == timeline_->track_id()) {
      return t;
    }
  }
  return nullptr;
}

std::uint64_t FragmentModel::base_decode_time(int row) const {
  const fb::FragmentInfo* f = fragment(row);
  const fb::TrafInfo* t = f != nullptr ? traf(*f) : nullptr;
  if (t == nullptr) {
    return 0;
  }
  return t->has_tfdt() ? t->tfdt() : t->computed_dts_start();
}

int FragmentModel::rowCount(const QModelIndex& parent) const {
  const auto* fragments = timeline_ != nullptr && !parent.isValid() ? timeline_->fragments() : nullptr;
  return fragments != nullptr ? static_cast<int>(fragments->size()) : 0;
}

int FragmentModel::columnCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : ColumnCount;
}

QVariant FragmentModel::data(const QModelIndex& index, int role) const {
  const fb::FragmentInfo* f = index.isValid() ? fragment(index.row()) : nullptr;
  if (f == nullptr) {
    return {};
  }
  if (role == MoofOffsetRole) {
    return static_cast<qulonglong>(f->moof_offset());
  }
  if (role == BaseDecodeTimeRole) {
    return static_cast<qulonglong>(base_decode_time(index.row()));
  }
  if (role != Qt::DisplayRole) {
    return {};
  }
  switch (index.column()) {
    case ColIndex:
      return static_cast<qulonglong>(f->index());
    case ColSequence:
      return static_cast<qulonglong>(f->sequence_number());
    case ColBaseDecodeTime: {
      const fb::TrafInfo* t = traf(*f);
      const QString text = grouped(base_decode_time(index.row()));
      return t != nullptr && !t->has_tfdt() ? tr("%1 (computed)").arg(text) : text;
    }
    case ColSamples: {
      std::uint64_t count = 0;
      if (const fb::TrafInfo* t = traf(*f); t != nullptr && t->truns() != nullptr) {
        for (const fb::TrunInfo* trun : *t->truns()) {
          count += trun != nullptr ? trun->sample_count() : 0U;
        }
      }
      return grouped(count);
    }
    case ColBytes:
      return grouped(f->moof_size() + f->mdat_size());
    case ColOffset:
      return grouped(f->moof_offset());
    default:
      return {};
  }
}

QVariant FragmentModel::headerData(int section, Qt::Orientation orientation, int role) const {
  return header_of({tr("moof"), tr("Sequence"), tr("Base decode time"), tr("Samples"), tr("Bytes"), tr("Offset")},
                   section, orientation, role);
}

QHash<int, QByteArray> FragmentModel::roleNames() const {
  auto roles = QAbstractTableModel::roleNames();
  roles.insert(MoofOffsetRole, "moofOffset");
  roles.insert(BaseDecodeTimeRole, "baseDecodeTime");
  return roles;
}

}  // namespace ovt::app
