// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/field_table_model.h"

#include <QLocale>

#include <algorithm>
#include <cstdint>
#include <utility>

#include "models/container_tree_model.h"

namespace ovt::app {

namespace {

QString str(const flatbuffers::String* s) {
  return s == nullptr ? QString() : QString::fromUtf8(s->data(), static_cast<qsizetype>(s->size()));
}

QString grouped(std::uint64_t v) {
  return QLocale::c().toString(static_cast<qulonglong>(v)).replace(QLatin1Char(','), QChar(0x2009));
}

QString with_derived(const QString& text, const fb::Field& field) {
  const QString derived = str(field.svalue());
  return derived.isEmpty() || derived == text ? text : QStringLiteral("%1 (%2)").arg(text, derived);
}

}  // namespace

QString field_value_text(const fb::Field& field) {
  switch (field.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
    case fb::SyntaxValueKind::Bool:
      return with_derived(grouped(field.uvalue()), field);
    case fb::SyntaxValueKind::Int: {
      const std::int64_t v = field.ivalue();
      const std::uint64_t magnitude = v < 0 ? 0U - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
      return with_derived((v < 0 ? QStringLiteral("-") : QString()) + grouped(magnitude), field);
    }
    case fb::SyntaxValueKind::Fixed:
      return str(field.svalue()).isEmpty() ? QString::number(field.ivalue()) : str(field.svalue());
    case fb::SyntaxValueKind::Bytes: {
      constexpr flatbuffers::uoffset_t kShown = 16;
      const auto* bytes = field.bytes();
      const flatbuffers::uoffset_t n = bytes == nullptr ? 0 : bytes->size();
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): FlatBuffers bytes as chars
      const QByteArray shown(reinterpret_cast<const char*>(n == 0 ? nullptr : bytes->data()),
                             static_cast<qsizetype>(std::min(n, kShown)));
      const QString hex = QString::fromLatin1(shown.toHex(' ')) + (n > kShown ? QStringLiteral(" …") : QString());
      return with_derived(hex, field);
    }
    case fb::SyntaxValueKind::String:
      return str(field.svalue());
    case fb::SyntaxValueKind::None:
      break;
  }
  return str(field.svalue());
}

FieldTableModel::FieldTableModel(QObject* parent) : QAbstractItemModel(parent) {}

FieldTableModel::~FieldTableModel() = default;

void FieldTableModel::set_selection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  selection_ = selection;
  Q_EMIT selectionChanged();
}

void FieldTableModel::setBox(std::shared_ptr<const ContainerTreeSnapshot> snapshot, const fb::BoxNode* box,
                             const QString& path) {
  beginResetModel();
  nodes_.clear();
  roots_.clear();
  snapshot_ = box != nullptr ? std::move(snapshot) : nullptr;
  box_ = snapshot_ ? box : nullptr;
  box_path_ = box_ != nullptr ? path : QString();
  if (box_ != nullptr) {
    add_fields(-1, box_->fields(), QString());
  }
  endResetModel();
  Q_EMIT boxChanged();
}

// NOLINTNEXTLINE(misc-no-recursion): Field nesting follows the box grammar, a few levels deep
void FieldTableModel::add_fields(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::Field>>* fields,
                                 const QString& prefix) {
  if (fields == nullptr) {
    return;
  }
  // Iterative over the nesting would need a second queue; field nesting is shallow (a few levels), so recurse.
  for (const fb::Field* f : *fields) {
    if (f == nullptr) {
      continue;
    }
    const int id = static_cast<int>(nodes_.size());
    std::vector<int>& siblings = parent < 0 ? roots_ : nodes_[static_cast<std::size_t>(parent)].children;
    Node n;
    n.field = f;
    n.parent = parent;
    n.row = static_cast<int>(siblings.size());
    n.relative = prefix.isEmpty() ? str(f->name()) : prefix + QLatin1Char('/') + str(f->name());
    const QString relative = n.relative;
    siblings.push_back(id);
    nodes_.push_back(std::move(n));
    add_fields(id, f->children(), relative);
  }
}

bool FieldTableModel::undecoded() const {
  return box_ != nullptr && (box_->fields() == nullptr || box_->fields()->empty());
}

const std::vector<int>& FieldTableModel::children_of(int node) const {
  return node < 0 ? roots_ : nodes_[static_cast<std::size_t>(node)].children;
}

int FieldTableModel::node_of(const QModelIndex& index) {
  return index.isValid() ? static_cast<int>(index.internalId()) : -1;
}

QModelIndex FieldTableModel::index(int row, int column, const QModelIndex& parent) const {
  const std::vector<int>& kids = children_of(node_of(parent));
  if (row < 0 || column < 0 || column >= ColumnCount || row >= static_cast<int>(kids.size())) {
    return {};
  }
  return createIndex(row, column, static_cast<quintptr>(kids[static_cast<std::size_t>(row)]));
}

QModelIndex FieldTableModel::parent(const QModelIndex& child) const {
  const int node = node_of(child);
  if (node < 0) {
    return {};
  }
  const int p = nodes_[static_cast<std::size_t>(node)].parent;
  if (p < 0) {
    return {};
  }
  return createIndex(nodes_[static_cast<std::size_t>(p)].row, 0, static_cast<quintptr>(p));
}

int FieldTableModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid() && parent.column() != 0) {
    return 0;
  }
  return static_cast<int>(children_of(node_of(parent)).size());
}

int FieldTableModel::columnCount(const QModelIndex& /*parent*/) const {
  return ColumnCount;
}

bool FieldTableModel::hasChildren(const QModelIndex& parent) const {
  return rowCount(parent) > 0;
}

QVariant FieldTableModel::data(const QModelIndex& index, int role) const {
  const int node = node_of(index);
  if (node < 0) {
    return {};
  }
  const Node& n = nodes_[static_cast<std::size_t>(node)];
  const fb::Field& f = *n.field;
  const fb::BitSpan* span = f.span();
  switch (role) {
    case Qt::DisplayRole:
      switch (index.column()) {
        case ColName:
          return str(f.name());
        case ColValue:
          return field_value_text(f);
        case ColBits:
          return span == nullptr || span->bit_length() == 0
                     ? QString()
                     : QStringLiteral("%1:%2").arg(span->bit_offset()).arg(span->bit_length());
        case ColSpec:
          return str(f.spec_ref());
        default:
          return {};
      }
    case Qt::ToolTipRole:
      return str(f.spec_ref());
    case PathRole:
      return box_path_ + QLatin1Char('/') + n.relative;
    case FileBitOffsetRole: {
      const std::uint64_t base = box_ != nullptr && box_->file_span() != nullptr ? box_->file_span()->offset() : 0;
      return static_cast<qulonglong>(base * 8U + (span != nullptr ? span->bit_offset() : 0U));
    }
    case BitLengthRole:
      return static_cast<int>(span != nullptr ? span->bit_length() : 0U);
    case SpecRefRole:
      return str(f.spec_ref());
    default:
      return {};
  }
}

QVariant FieldTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
    return {};
  }
  switch (section) {
    case ColName:
      return tr("Field");
    case ColValue:
      return tr("Value");
    case ColBits:
      return tr("Bits");
    case ColSpec:
      return tr("Spec");
    default:
      return {};
  }
}

QHash<int, QByteArray> FieldTableModel::roleNames() const {
  auto roles = QAbstractItemModel::roleNames();
  roles.insert(Qt::ToolTipRole, "toolTip");
  roles.insert(PathRole, "path");
  roles.insert(FileBitOffsetRole, "fileBitOffset");
  roles.insert(BitLengthRole, "bitLength");
  roles.insert(SpecRefRole, "specRef");
  return roles;
}

void FieldTableModel::select(const QModelIndex& index, const QString& origin) {
  if (selection_ == nullptr || node_of(index) < 0) {
    return;
  }
  const QModelIndex first = this->index(index.row(), 0, index.parent());
  const int bits = data(first, BitLengthRole).toInt();
  if (bits <= 0) {
    return;
  }
  selection_->setContainerField(data(first, PathRole).toString(),
                                BitSpan{data(first, FileBitOffsetRole).toULongLong(), static_cast<std::uint32_t>(bits)},
                                origin);
}

QModelIndex FieldTableModel::indexOfPath(const QString& relative_path) const {
  for (std::size_t i = 0; i < nodes_.size(); ++i) {
    if (nodes_[i].relative == relative_path) {
      return createIndex(nodes_[i].row, 0, static_cast<quintptr>(i));
    }
  }
  return {};
}

bool FieldTableModel::selectByName(const QString& relative_path, const QString& origin) {
  const QModelIndex idx = indexOfPath(relative_path);
  if (!idx.isValid() || data(idx, BitLengthRole).toInt() <= 0) {
    return false;
  }
  select(idx, origin);
  return true;
}

}  // namespace ovt::app
