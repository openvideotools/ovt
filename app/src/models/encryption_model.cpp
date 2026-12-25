// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/encryption_model.h"

#include <flatbuffers/flatbuffers.h>

#include <QByteArray>
#include <QStringList>

#include <span>

namespace ovt::app {

namespace {

QString str(const flatbuffers::String* s) {
  return s != nullptr ? QString::fromUtf8(s->c_str(), static_cast<qsizetype>(s->size())) : QString();
}

QString hex(const flatbuffers::Vector<std::uint8_t>* v) {
  return v != nullptr ? uuid_text(v->data(), v->size()) : QString();
}

}  // namespace

QString uuid_text(const std::uint8_t* data, std::size_t size) {
  const QByteArray bytes(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size));
  QString text = QString::fromLatin1(bytes.toHex());
  if (size == 16) {
    for (const int at : {20, 16, 12, 8}) {
      text.insert(at, QLatin1Char('-'));
    }
  }
  return text;
}

void EncryptionModel::setLoading(int track) {
  beginResetModel();
  rows_.clear();
  track_ = track;
  loading_ = true;
  encrypted_ = false;
  endResetModel();
  Q_EMIT loaded();
}

void EncryptionModel::setInfo(int track, const std::vector<std::uint8_t>& bytes) {
  beginResetModel();
  rows_.clear();
  track_ = track;
  loading_ = false;
  encrypted_ = false;
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  const fb::EncryptionInfo* info = !bytes.empty() && verifier.VerifyBuffer<fb::EncryptionInfo>(nullptr)
                                       ? flatbuffers::GetRoot<fb::EncryptionInfo>(bytes.data())
                                       : nullptr;
  if (info != nullptr) {
    add_scheme(*info);
    if (info->pssh() != nullptr) {
      int n = 0;
      for (const fb::PsshInfo* p : *info->pssh()) {
        if (p != nullptr) {
          add_pssh(*p, ++n);
        }
      }
    }
    if (info->diagnostics() != nullptr) {
      for (const fb::Diagnostic* d : *info->diagnostics()) {
        if (d != nullptr) {
          rows_.push_back(
              {tr("Findings"), str(d->code()), str(d->message()), -1, static_cast<int>(d->severity()) >= 1});
        }
      }
    }
  }
  endResetModel();
  Q_EMIT loaded();
}

void EncryptionModel::add_scheme(const fb::EncryptionInfo& info) {
  if (info.scheme_type() == nullptr || info.scheme_type()->empty()) {
    return;
  }
  encrypted_ = true;
  const QString scheme = tr("Scheme");
  rows_.push_back({scheme, tr("Scheme type"), str(info.scheme_type())});
  rows_.push_back(
      {scheme, tr("Scheme version"), QStringLiteral("0x%1").arg(info.scheme_version(), 8, 16, QLatin1Char('0'))});
  rows_.push_back({scheme, tr("Original format"), str(info.original_format())});
  rows_.push_back({scheme, tr("Default KID"), hex(info.default_kid())});
  rows_.push_back({scheme, tr("Protected by default"), info.default_is_protected() ? tr("yes") : tr("no")});
  rows_.push_back({scheme, tr("Per-sample IV size"), QString::number(info.default_iv_size())});
  if (info.default_constant_iv() != nullptr && !info.default_constant_iv()->empty()) {
    rows_.push_back({scheme, tr("Constant IV"), hex(info.default_constant_iv())});
  }
  if (info.pattern_crypt() != 0 || info.pattern_skip() != 0) {
    rows_.push_back({scheme, tr("Pattern"),
                     tr("%1 encrypted : %2 clear blocks").arg(info.pattern_crypt()).arg(info.pattern_skip())});
  }
}

void EncryptionModel::add_pssh(const fb::PsshInfo& p, int number) {
  const QString group = tr("pssh %1 (%2)").arg(number).arg(str(p.location()));
  const auto offset = static_cast<qlonglong>(p.box_offset());
  const QString name = str(p.system_name());
  rows_.push_back({group, tr("System ID"), hex(p.system_id()), offset});
  rows_.push_back({group, tr("System"), name.isEmpty() ? tr("(unknown)") : name, offset});
  rows_.push_back({group, tr("Version"), QString::number(p.version()), offset});
  if (p.kid_count() > 0 && p.kids() != nullptr) {
    const std::span<const std::uint8_t> kids(p.kids()->data(), p.kids()->size());
    QStringList list;
    for (std::size_t k = 0; k + 16 <= kids.size(); k += 16) {
      list.append(uuid_text(kids.subspan(k, 16).data(), 16));
    }
    rows_.push_back({group, tr("KIDs"), list.join(QStringLiteral(", ")), offset});
  }
  rows_.push_back({group, tr("Data size"), tr("%n byte(s)", nullptr, static_cast<int>(p.data_size())), offset});
  if (p.summary() != nullptr && !p.summary()->empty()) {
    rows_.push_back({group, tr("Summary"), str(p.summary()), offset});
  }
}

QString EncryptionModel::value(const QString& group, const QString& item) const {
  for (const Row& r : rows_) {
    if (r.group == group && r.item == item) {
      return r.value;
    }
  }
  return {};
}

int EncryptionModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant EncryptionModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(rows_.size())) {
    return {};
  }
  const Row& r = rows_[static_cast<std::size_t>(index.row())];
  switch (role) {
    case Qt::DisplayRole:
    case ItemRole:
      return r.item;
    case ValueRole:
      return r.value;
    case GroupRole:
      return r.group;
    case BoxOffsetRole:
      return r.box_offset;
    case WarningRole:
      return r.warning;
    default:
      return {};
  }
}

QHash<int, QByteArray> EncryptionModel::roleNames() const {
  return {{ItemRole, "item"},
          {ValueRole, "value"},
          {GroupRole, "group"},
          {BoxOffsetRole, "boxOffset"},
          {WarningRole, "warning"}};
}

}  // namespace ovt::app
