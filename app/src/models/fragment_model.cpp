// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/fragment_model.h"

#include <QLocale>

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
  endResetModel();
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
  if (role != Qt::DisplayRole) {
    return {};
  }
  switch (index.column()) {
    case ColId:
      return static_cast<qulonglong>(t->track_id());
    case ColHandler:
      return str(t->handler_fourcc());
    case ColCodec: {
      const QString codec = str(t->codec_string());
      return codec.isEmpty() ? str(t->sample_entry_fourcc()) : codec;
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
