// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/syntax_tree_model.h"

#include <flatbuffers/minireflect.h>

#include <QStringList>

#include <algorithm>
#include <array>
#include <utility>

#include "models/syntax_glossary.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

QString str(const flatbuffers::String* s) {
  return s == nullptr ? QString() : QString::fromUtf8(s->data(), static_cast<qsizetype>(s->size()));
}

int severity_of(const fb::SyntaxNode& n) {
  int worst = -1;
  if (n.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *n.diagnostics()) {
      worst = std::max(worst, static_cast<int>(d->severity()));
    }
  }
  return worst;
}

QString diagnostic_text(const fb::SyntaxNode& n) {
  QStringList lines;
  if (n.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *n.diagnostics()) {
      lines << QStringLiteral("%1 %2: %3")
                   .arg(QString::fromUtf8(fb::EnumNameSeverity(d->severity())), str(d->code()), str(d->message()));
    }
  }
  return lines.join(QLatin1Char('\n'));
}

QString number_text(std::uint64_t magnitude, bool negative, bool hex) {
  const QString digits =
      hex ? QStringLiteral("0x") + QString::number(magnitude, 16).toUpper() : QString::number(magnitude);
  return negative ? QLatin1Char('-') + digits : digits;
}

QString bits_text(const fb::SyntaxNode& n) {
  return n.span() == nullptr ? QString()
                             : QStringLiteral("%1:%2").arg(n.span()->bit_offset()).arg(n.span()->bit_length());
}

}  // namespace

// ---- SyntaxTree ---------------------------------------------------------------------------------------------------

SyntaxTree::SyntaxTree(Private /*tag*/, const fb::SyntaxNode& root, std::vector<std::uint8_t> bytes,
                       std::shared_ptr<const StreamIndexHandle> handle)
    : bytes_(std::move(bytes)), handle_(std::move(handle)) {
  // Preorder without recursion: the stack holds rows whose children are not listed yet.
  rows_.push_back(Row{&root, -1, 0, 0, 0, 0, syntax_display_name(root)});
  std::vector<int> pending{0};
  while (!pending.empty()) {
    const int at = pending.back();
    pending.pop_back();
    const auto* kids = rows_[static_cast<std::size_t>(at)].node->children();
    const int count = kids == nullptr ? 0 : static_cast<int>(kids->size());
    const int first = static_cast<int>(children_.size());
    rows_[static_cast<std::size_t>(at)].first_child = first;
    rows_[static_cast<std::size_t>(at)].child_count = count;
    children_.resize(children_.size() + static_cast<std::size_t>(count));
    for (int k = 0; k < count; ++k) {
      const fb::SyntaxNode* node = kids->Get(static_cast<flatbuffers::uoffset_t>(k));
      const Row& parent = rows_[static_cast<std::size_t>(at)];
      Row row{node, at, k, parent.depth + 1, 0, 0, parent.path + QLatin1Char('/') + syntax_display_name(*node)};
      children_[static_cast<std::size_t>(first) + static_cast<std::size_t>(k)] = static_cast<int>(rows_.size());
      rows_.push_back(std::move(row));
    }
    for (int k = count - 1; k >= 0; --k) {
      pending.push_back(children_[static_cast<std::size_t>(first) + static_cast<std::size_t>(k)]);
    }
  }
  // Rows are numbered parent before child. The path map keeps the first node of a path: duplicate sibling names
  // resolve to the first.
  by_path_.reserve(static_cast<qsizetype>(rows_.size()));
  for (int i = size() - 1; i >= 0; --i) {
    by_path_.insert(rows_[static_cast<std::size_t>(i)].path, i);
  }
}

std::shared_ptr<const SyntaxTree> SyntaxTree::from_bytes(std::vector<std::uint8_t> bytes) {
  if (bytes.empty()) {
    return nullptr;
  }
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  if (!verifier.VerifyBuffer<fb::SyntaxNode>(nullptr)) {
    return nullptr;
  }
  const auto* root = flatbuffers::GetRoot<fb::SyntaxNode>(bytes.data());
  return std::make_shared<const SyntaxTree>(Private{}, *root, std::move(bytes), nullptr);
}

std::shared_ptr<const SyntaxTree> SyntaxTree::from_index(std::shared_ptr<const StreamIndexHandle> handle,
                                                         int unit_index) {
  if (!handle || handle->index().units() == nullptr || unit_index < 0 ||
      static_cast<flatbuffers::uoffset_t>(unit_index) >= handle->index().units()->size()) {
    return nullptr;
  }
  const fb::SyntaxNode* root = handle->index().units()->Get(static_cast<flatbuffers::uoffset_t>(unit_index))->header();
  if (root == nullptr) {
    return nullptr;
  }
  return std::make_shared<const SyntaxTree>(Private{}, *root, std::vector<std::uint8_t>{}, std::move(handle));
}

int SyntaxTree::child(int row, int k) const {
  if (row < 0) {
    return k == 0 && !rows_.empty() ? 0 : -1;
  }
  if (row >= size() || k < 0 || k >= rows_[static_cast<std::size_t>(row)].child_count) {
    return -1;
  }
  return children_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)].first_child) +
                   static_cast<std::size_t>(k)];
}

  // SPEC-ASSUMPTION(#1535): a path may leave out the root (`nal_unit`, `obu`); §14.10.3 script 1 names
  // A path may leave out the root (`nal_unit`, `obu`): §14.10.3 script 1 names
  // `units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples`.
  const int at = by_path_.value(path, -1);
  if (at >= 0 || rows_.empty() || path.isEmpty()) {
    return at;
  }
  return by_path_.value(rows_.front().path + QLatin1Char('/') + path, -1);
}

std::vector<HexField> SyntaxTree::fields() const {
  std::vector<HexField> out;
  out.reserve(rows_.size());
  for (const Row& r : rows_) {
    if (r.node->span() != nullptr && r.node->span()->bit_length() > 0) {
      out.push_back({r.path, BitSpan{r.node->span()->bit_offset(), r.node->span()->bit_length()}});
    }
  }
  return out;
}

// ---- Node texts ---------------------------------------------------------------------------------------------------

QString syntax_display_name(const fb::SyntaxNode& node) {
  QString name = str(node.name());
  if (node.array_index() >= 0) {
    name += QStringLiteral("[%1]").arg(node.array_index());
  }
  return name;
}

QString syntax_value_text(const fb::SyntaxNode& node, bool hex) {
  QString text;
  switch (node.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
      text = number_text(node.uvalue(), false, hex);
      break;
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed: {
      const std::int64_t v = node.ivalue();
      text = number_text(v < 0 ? 0U - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v), v < 0, hex);
      break;
    }
    case fb::SyntaxValueKind::Bool:
      text = node.bvalue() ? QStringLiteral("1") : QStringLiteral("0");
      break;
    case fb::SyntaxValueKind::Bytes: {
      constexpr flatbuffers::uoffset_t kShown = 16;
      const auto* bytes = node.bytes();
      const flatbuffers::uoffset_t n = bytes == nullptr ? 0 : bytes->size();
      const QByteArray shown(reinterpret_cast<const char*>(n == 0 ? nullptr : bytes->data()),
                             static_cast<qsizetype>(std::min(n, kShown)));
      text = QString::fromLatin1(shown.toHex()) + (n > kShown ? QStringLiteral("…") : QString());
      break;
    }
    case fb::SyntaxValueKind::String:
      text = str(node.svalue());
      break;
    case fb::SyntaxValueKind::None:
      break;
  }
  if (node.enum_name() != nullptr) {
    text += QStringLiteral(" (%1)").arg(str(node.enum_name()));
  }
  return text;
}

QString syntax_subtree_json(const fb::SyntaxNode& node) {
  flatbuffers::ToStringVisitor visitor("\n", true, "  ");
  flatbuffers::IterateObject(reinterpret_cast<const std::uint8_t*>(&node), fb::SyntaxNodeTypeTable(), &visitor);
  return QString::fromStdString(visitor.s);
}

QString syntax_tooltip(const fb::SyntaxNode& node) {
  QStringList head;
  for (const QString& part : {str(node.spec_ref()), str(node.descriptor())}) {
    if (!part.isEmpty()) {
      head << part;
    }
  }
  QString tip = head.join(QStringLiteral(" · "));
  const QString sentence = SyntaxGlossary::embedded().sentence(str(node.name()));
  if (!sentence.isEmpty()) {
    tip += (tip.isEmpty() ? QString() : QStringLiteral("\n")) + sentence;
  }
  return tip;
}

// ---- SyntaxTreeModel ----------------------------------------------------------------------------------------------

SyntaxTreeModel::SyntaxTreeModel(QObject* parent) : QAbstractItemModel(parent) {}
SyntaxTreeModel::~SyntaxTreeModel() = default;

void SyntaxTreeModel::set_stream_index(StreamIndexModel* model) {
  if (stream_index_ == model) {
    return;
  }
  if (stream_index_ != nullptr) {
    disconnect(stream_index_, nullptr, this, nullptr);
  }
  stream_index_ = model;
  if (model != nullptr) {
    connect(model, &StreamIndexModel::indexChanged, this, [this] { setHandle(stream_index_->handle()); });
  }
  Q_EMIT streamIndexChanged();
  setHandle(model != nullptr ? model->handle() : nullptr);
}

void SyntaxTreeModel::set_selection(SelectionModel* selection) {
  if (selection_ == selection) {
    return;
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  selection_ = selection;
  if (selection != nullptr) {
    connect(selection, &SelectionModel::changed, this, &SyntaxTreeModel::on_selection_changed);
  }
  Q_EMIT selectionChanged();
  if (selection != nullptr && selection->unit_index() >= 0) {
    set_unit_index(selection->unit_index());
  }
}

void SyntaxTreeModel::setHandle(std::shared_ptr<const StreamIndexHandle> handle) {
  handle_ = std::move(handle);
  Q_EMIT streamIndexChanged();
  const int unit = handle_ && selection_ != nullptr ? selection_->unit_index() : -1;
  show(load(unit), unit);
}

void SyntaxTreeModel::setSyntaxSource(SyntaxSource source) {
  source_ = std::move(source);
  if (source_ && unit_ >= 0 && !tree_) {  // the unit shown had no tree until now
    show(load(unit_), unit_);
  }
}

void SyntaxTreeModel::setSessions(QObject* sessions) {
  if (sessions_ == sessions) {
    return;
  }
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  sessions_ = sessions;
  auto* streams = qobject_cast<StreamSessions*>(sessions_);
  if (streams != nullptr) {
    const auto follow = [this, streams] { setSyntaxSource(streams->activeSyntaxSource()); };
    connect(streams, &StreamSessions::activeChanged, this, follow);
    connect(streams, &StreamSessions::indexReady, this, follow);
    setSyntaxSource(streams->activeSyntaxSource());
  } else {
    setSyntaxSource({});
  }
  Q_EMIT sessionsChanged();
}

void SyntaxTreeModel::setTree(std::shared_ptr<const SyntaxTree> tree, int unit_index) {
  show(std::move(tree), unit_index);
}

void SyntaxTreeModel::set_unit_index(int unit_index) {
  if (unit_index == unit_ && (tree_ || unit_index < 0)) {
    return;
  }
  show(load(unit_index), unit_index);
}

void SyntaxTreeModel::on_selection_changed(int mask) {
  if ((static_cast<unsigned>(mask) & SelectionModel::ChangeUnit) != 0U && selection_->unit_index() != unit_) {
    set_unit_index(selection_->unit_index());
  }
}

std::shared_ptr<const SyntaxTree> SyntaxTreeModel::load(int unit_index) const {
  if (unit_index < 0) {
    return nullptr;
  }
  if (auto tree = SyntaxTree::from_index(handle_, unit_index)) {
    return tree;
  }
  return source_ ? SyntaxTree::from_bytes(source_(unit_index)) : nullptr;
}

void SyntaxTreeModel::show(std::shared_ptr<const SyntaxTree> tree, int unit_index) {
  beginResetModel();
  tree_ = std::move(tree);
  unit_ = unit_index;
  endResetModel();
  Q_EMIT treeChanged();
}

int SyntaxTreeModel::unit_count() const {
  return handle_ && handle_->index().units() != nullptr ? static_cast<int>(handle_->index().units()->size()) : 0;
}

QString SyntaxTreeModel::unit_label() const {
  if (unit_ < 0) {
    return {};
  }
  QString type;
  if (unit_ < unit_count()) {
    type = str(handle_->index().units()->Get(static_cast<flatbuffers::uoffset_t>(unit_))->type_name());
  }
  return type.isEmpty() ? QStringLiteral("#%1").arg(unit_) : QStringLiteral("#%1 %2").arg(unit_).arg(type);
}

bool SyntaxTreeModel::seekToFrame() {
  if (selection_ == nullptr || unit_ < 0 || unit_ >= unit_count()) {
    return false;
  }
  const fb::FrameId* frame = handle_->index().units()->Get(static_cast<flatbuffers::uoffset_t>(unit_))->frame();
  if (frame == nullptr || frame->decode_index() < 0) {
    return false;
  }
  selection_->selectFrame(frame->decode_index(), frame->display_index(), QStringLiteral("syntax"));
  return true;
}

void SyntaxTreeModel::set_hex_values(bool hex) {
  if (hex == hex_) {
    return;
  }
  hex_ = hex;
  Q_EMIT hexValuesChanged();
  if (!tree_) {
    return;
  }
  // Only the Value column changes: one dataChanged per sibling group, so expanded rows stay expanded.
  Q_EMIT dataChanged(index(0, ColValue), index(0, ColValue), {Qt::DisplayRole});
  for (int flat = 0; flat < tree_->size(); ++flat) {
    const int count = tree_->rows()[static_cast<std::size_t>(flat)].child_count;
    if (count > 0) {
      const QModelIndex parent = indexOfRow(flat);
      Q_EMIT dataChanged(index(0, ColValue, parent), index(count - 1, ColValue, parent), {Qt::DisplayRole});
    }
  }
}

QString SyntaxTreeModel::state() const {
  if (!tree_) {
    return QStringLiteral("empty");
  }
  for (const SyntaxTree::Row& r : tree_->rows()) {
    if (severity_of(*r.node) >= static_cast<int>(fb::Severity::Error)) {
      return QStringLiteral("partial");
    }
  }
  return QStringLiteral("ready");
}

int SyntaxTreeModel::flatRow(const QModelIndex& index) {
  return index.isValid() ? static_cast<int>(index.internalId()) : -1;
}

QModelIndex SyntaxTreeModel::indexOfRow(int flat_row) const {
  if (!tree_ || flat_row < 0 || flat_row >= tree_->size()) {
    return {};
  }
  return createIndex(tree_->rows()[static_cast<std::size_t>(flat_row)].child_index, 0, static_cast<quintptr>(flat_row));
}

QModelIndex SyntaxTreeModel::index(int row, int column, const QModelIndex& parent) const {
  if (!tree_ || column < 0 || column >= ColumnCount) {
    return {};
  }
  const int flat = tree_->child(parent.isValid() ? flatRow(parent) : -1, row);
  return flat < 0 ? QModelIndex() : createIndex(row, column, static_cast<quintptr>(flat));
}

QModelIndex SyntaxTreeModel::parent(const QModelIndex& child) const {
  const int flat = flatRow(child);
  if (!tree_ || flat <= 0 || flat >= tree_->size()) {
    return {};
  }
  return indexOfRow(tree_->rows()[static_cast<std::size_t>(flat)].parent);
}

int SyntaxTreeModel::rowCount(const QModelIndex& parent) const {
  if (!tree_) {
    return 0;
  }
  if (!parent.isValid()) {
    return 1;
  }
  if (parent.column() != 0) {
    return 0;
  }
  const int flat = flatRow(parent);
  return flat < tree_->size() ? tree_->rows()[static_cast<std::size_t>(flat)].child_count : 0;
}

int SyntaxTreeModel::columnCount(const QModelIndex& /*parent*/) const {
  return ColumnCount;
}

bool SyntaxTreeModel::hasChildren(const QModelIndex& parent) const {
  return rowCount(parent) > 0;
}

QVariant SyntaxTreeModel::data(const QModelIndex& index, int role) const {
  const int flat = flatRow(index);
  if (!tree_ || flat < 0 || flat >= tree_->size()) {
    return {};
  }
  const SyntaxTree::Row& r = tree_->rows()[static_cast<std::size_t>(flat)];
  const fb::SyntaxNode& n = *r.node;
  switch (role) {
    case Qt::DisplayRole:
      switch (index.column()) {
        case ColName:
          return syntax_display_name(n);
        case ColValue:
          return syntax_value_text(n, hex_);
        case ColDescriptor:
          return str(n.descriptor());
        case ColBits:
          return bits_text(n);
        case ColDerived:
          return str(n.derived());
        case ColSpec:
          return str(n.spec_ref());
        default:
          return {};
      }
    case Qt::ToolTipRole:
      return syntax_tooltip(n);
    case SeverityRole:
      return severity_of(n);
    case DiagnosticTextRole:
      return diagnostic_text(n);
    case PathRole:
      return r.path;
    case BitOffsetRole:
      return n.span() == nullptr ? 0 : static_cast<qulonglong>(n.span()->bit_offset());
    case BitLengthRole:
      return n.span() == nullptr ? 0 : static_cast<int>(n.span()->bit_length());
    case SpecRefRole:
      return str(n.spec_ref());
    case FlatRowRole:
      return flat;
    default:
      return {};
  }
}

QVariant SyntaxTreeModel::headerData(int section, Qt::Orientation orientation, int role) const {
  static const std::array<const char*, ColumnCount> kHeaders = {"Name",           "Value",          "Descr",
                                                                "Bits (off:len)", "Derived / enum", "Spec"};
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= ColumnCount) {
    return {};
  }
  return QString::fromLatin1(kHeaders.at(static_cast<std::size_t>(section)));
}

QHash<int, QByteArray> SyntaxTreeModel::roleNames() const {
  QHash<int, QByteArray> roles = QAbstractItemModel::roleNames();
  roles.insert(SeverityRole, "severity");
  roles.insert(DiagnosticTextRole, "diagnosticText");
  roles.insert(PathRole, "path");
  roles.insert(BitOffsetRole, "bitOffset");
  roles.insert(BitLengthRole, "bitLength");
  roles.insert(SpecRefRole, "specRef");
  roles.insert(FlatRowRole, "flatRow");
  return roles;
}

void SyntaxTreeModel::select(const QModelIndex& index, const QString& origin) {
  const int flat = flatRow(index);
  if (selection_ == nullptr || !tree_ || flat < 0 || flat >= tree_->size()) {
    return;
  }
  const SyntaxTree::Row& r = tree_->rows()[static_cast<std::size_t>(flat)];
  const BitSpan bits =
      r.node->span() == nullptr ? BitSpan{} : BitSpan{r.node->span()->bit_offset(), r.node->span()->bit_length()};
  selection_->setField(unit_, r.path, bits, origin);
}

QModelIndex SyntaxTreeModel::indexOfPath(const QString& path) const {
  QString p = path;
  if (p.startsWith(QLatin1String("units["))) {
    const qsizetype slash = p.indexOf(QLatin1Char('/'));
    p = slash < 0 ? QString() : p.sliced(slash + 1);
  }
  return tree_ ? indexOfRow(tree_->find(p)) : QModelIndex();
}

bool SyntaxTreeModel::selectByPath(const QString& path) {
  if (path.startsWith(QLatin1String("units["))) {
    const qsizetype close = path.indexOf(QLatin1Char(']'));
    if (close < 0) {
      return false;  // "units[" without its ']'
    }
    bool ok = false;
    const int unit = path.sliced(6, close - 6).toInt(&ok);
    if (ok && unit != unit_) {
      set_unit_index(unit);
    }
  }
  const QModelIndex idx = indexOfPath(path);
  if (!idx.isValid()) {
    return false;
  }
  select(idx, QStringLiteral("syntax"));
  return true;
}

QString SyntaxTreeModel::valueText(const QModelIndex& index) const {
  return data(this->index(index.row(), ColValue, index.parent()), Qt::DisplayRole).toString();
}

QString SyntaxTreeModel::rowText(const QModelIndex& index) const {
  QStringList cells;
  for (int c = 0; c < ColumnCount; ++c) {
    cells << data(this->index(index.row(), c, index.parent()), Qt::DisplayRole).toString();
  }
  return cells.join(QLatin1Char('\t'));
}

QString SyntaxTreeModel::subtreeJson(const QModelIndex& index) const {
  const int flat = flatRow(index);
  return tree_ && flat >= 0 && flat < tree_->size()
             ? syntax_subtree_json(*tree_->rows()[static_cast<std::size_t>(flat)].node)
             : QString();
}

QString SyntaxTreeModel::toolTip(const QModelIndex& index) const {
  return data(index, Qt::ToolTipRole).toString();
}

std::vector<HexField> SyntaxTreeModel::fieldsOfUnit(int unit_index) const {
  if (tree_ && unit_index == unit_) {
    return tree_->fields();
  }
  const auto tree = load(unit_index);
  return tree ? tree->fields() : std::vector<HexField>{};
}

void SyntaxTreeModel::provideFieldsTo(HexModel* hex) {
  if (hex == nullptr) {
    return;
  }
  const QPointer<SyntaxTreeModel> self(this);
  hex->setFieldProvider(
      [self](int unit_index) { return self != nullptr ? self->fieldsOfUnit(unit_index) : std::vector<HexField>{}; });
}

}  // namespace ovt::app
