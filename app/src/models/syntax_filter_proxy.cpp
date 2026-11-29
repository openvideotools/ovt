// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/syntax_filter_proxy.h"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QThreadPool>

#include <algorithm>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace ovt::app {

namespace {

enum class Op : std::uint8_t { Eq, Ne, Lt, Le, Gt, Ge };

struct Compare {
  QString name;
  int index = -1;
  Op op = Op::Eq;
  std::optional<std::int64_t> number;
  QString text;
};

// An integer (decimal or 0x hex, optional '-') becomes `number`; anything else, unquoted, `text`.
void parse_literal(QString lit, Compare& c) {
  bool ok = false;
  const bool negative = lit.startsWith(QLatin1Char('-'));
  const QString digits = negative ? lit.sliced(1) : lit;
  const bool hex = digits.startsWith(QLatin1String("0x"), Qt::CaseInsensitive);
  const qlonglong v = hex ? digits.sliced(2).toLongLong(&ok, 16) : digits.toLongLong(&ok, 10);
  if (ok) {
    c.number = negative ? -v : v;
    return;
  }
  // §12.2.3.2: the unquoted literals true and false are 1 and 0.
  if (lit == QLatin1String("true") || lit == QLatin1String("false")) {
    c.number = lit == QLatin1String("true") ? 1 : 0;
    return;
  }
  if (lit.size() >= 2 && (lit.front() == QLatin1Char('"') || lit.front() == QLatin1Char('\'')) &&
      lit.back() == lit.front()) {
    lit = lit.sliced(1, lit.size() - 2);
  }
  c.text = lit;
}

std::optional<Compare> parse_compare(const QString& text) {
  static const QRegularExpression re(
      QStringLiteral(R"(^\s*([A-Za-z_]\w*)(?:\[(\d+)\])?\s*(==|!=|<=|>=|<|>)\s*(\S.*?)\s*$)"));
  const QRegularExpressionMatch m = re.match(text);
  if (!m.hasMatch()) {
    return std::nullopt;
  }
  Compare c;
  c.name = m.captured(1);
  c.index = m.captured(2).isEmpty() ? -1 : m.captured(2).toInt();
  const QString op = m.captured(3);
  c.op = op == QLatin1String("==")   ? Op::Eq
         : op == QLatin1String("!=") ? Op::Ne
         : op == QLatin1String("<=") ? Op::Le
         : op == QLatin1String(">=") ? Op::Ge
         : op == QLatin1String("<")  ? Op::Lt
                                     : Op::Gt;
  parse_literal(m.captured(4), c);
  return c;
}

// -1, 0, 1: the node's numeric value against `v`; nullopt for nodes without a number.
std::optional<int> compare_number(const fb::SyntaxNode& n, std::int64_t v) {
  switch (n.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum: {
      if (v < 0 || n.uvalue() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return 1;
      }
      const auto u = static_cast<std::int64_t>(n.uvalue());
      return u < v ? -1 : (u > v ? 1 : 0);
    }
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed:
      return n.ivalue() < v ? -1 : (n.ivalue() > v ? 1 : 0);
    case fb::SyntaxValueKind::Bool: {
      const std::int64_t b = n.bvalue() ? 1 : 0;
      return b < v ? -1 : (b > v ? 1 : 0);
    }
    default:
      return std::nullopt;
  }
}

bool holds(Op op, int cmp) {
  switch (op) {
    case Op::Eq:
      return cmp == 0;
    case Op::Ne:
      return cmp != 0;
    case Op::Lt:
      return cmp < 0;
    case Op::Le:
      return cmp <= 0;
    case Op::Gt:
      return cmp > 0;
    case Op::Ge:
      return cmp >= 0;
  }
  return false;
}

bool matches(const Compare& c, const fb::SyntaxNode& n) {
  if (n.name() == nullptr || QLatin1StringView(n.name()->c_str(), static_cast<qsizetype>(n.name()->size())) != c.name ||
      (c.index >= 0 && n.array_index() != c.index)) {
    return false;
  }
  if (c.number) {
    const std::optional<int> cmp = compare_number(n, *c.number);
    return cmp && holds(c.op, *cmp);
  }
  if (c.op != Op::Eq && c.op != Op::Ne) {
    return false;
  }
  const flatbuffers::String* s = n.enum_name() != nullptr ? n.enum_name() : n.svalue();
  const bool equal = s != nullptr && QString::fromUtf8(s->data(), static_cast<qsizetype>(s->size())) == c.text;
  return c.op == Op::Eq ? equal : !equal;
}

}  // namespace

std::vector<std::uint8_t> syntax_filter_keep(const SyntaxTree& tree, const QString& text) {
  const QString needle = text.trimmed();
  if (needle.isEmpty()) {
    return {};
  }
  const std::optional<Compare> compare = parse_compare(needle);
  std::vector<std::uint8_t> keep(static_cast<std::size_t>(tree.size()), 0);
  const auto& rows = tree.rows();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const fb::SyntaxNode& n = *rows[i].node;
    bool hit = false;
    if (compare) {
      hit = matches(*compare, n);
    } else {
      hit =
          syntax_display_name(n).contains(needle, Qt::CaseInsensitive) ||
          (n.kind() != fb::SyntaxValueKind::None && syntax_value_text(n, false).contains(needle, Qt::CaseInsensitive));
    }
    if (hit) {
      keep[i] = 2;
      // Ancestors stay as context; stop at the first one already kept.
      for (int p = rows[i].parent; p >= 0 && keep[static_cast<std::size_t>(p)] == 0;
           p = rows[static_cast<std::size_t>(p)].parent) {
        keep[static_cast<std::size_t>(p)] = 1;
      }
    }
  }
  return keep;
}

SyntaxFilterProxy::SyntaxFilterProxy(QObject* parent) : QSortFilterProxyModel(parent) {
  shared_->proxy = this;
  debounce_.setSingleShot(true);
  debounce_.setInterval(150);
  connect(&debounce_, &QTimer::timeout, this, &SyntaxFilterProxy::start);
}

SyntaxFilterProxy::~SyntaxFilterProxy() {
  // A match still running stores nothing once it sees no proxy; a queued takeResult to a deleted proxy is dropped.
  const std::scoped_lock lock(shared_->mutex);
  shared_->proxy = nullptr;
}

void SyntaxFilterProxy::set_tree(SyntaxTreeModel* tree) {
  if (tree_ == tree) {
    return;
  }
  if (tree_ != nullptr) {
    disconnect(tree_, nullptr, this, nullptr);
  }
  tree_ = tree;
  setSourceModel(tree);
  if (tree != nullptr) {
    // A new unit: the old keep flags belong to another tree, so filter again right away.
    connect(tree, &SyntaxTreeModel::treeChanged, this, [this] {
      if (!text_.trimmed().isEmpty()) {
        start();
      }
    });
  }
  Q_EMIT treeChanged();
  start();
}

void SyntaxFilterProxy::set_filter_text(const QString& text) {
  if (text == text_) {
    return;
  }
  text_ = text;
  Q_EMIT filterTextChanged();
  ++generation_;
  set_busy(true);
  debounce_.start();
}

void SyntaxFilterProxy::set_debounce_ms(int ms) {
  if (ms == debounce_.interval()) {
    return;
  }
  debounce_.setInterval(std::max(0, ms));
  Q_EMIT debounceMsChanged();
}

void SyntaxFilterProxy::set_busy(bool busy) {
  if (busy != busy_) {
    busy_ = busy;
    Q_EMIT busyChanged();
  }
}

void SyntaxFilterProxy::start() {
  debounce_.stop();
  const std::uint64_t generation = ++generation_;
  std::shared_ptr<const SyntaxTree> tree = tree_ != nullptr ? tree_->tree() : nullptr;
  const QString text = text_;
  if (!tree || text.trimmed().isEmpty()) {
    apply(generation, std::move(tree), {}, 0);
    return;
  }
  set_busy(true);
  const std::shared_ptr<Shared> shared = shared_;
  QThreadPool::globalInstance()->start([shared, generation, tree = std::move(tree), text]() mutable {
    QElapsedTimer clock;
    clock.start();
    std::vector<std::uint8_t> keep = syntax_filter_keep(*tree, text);
    // Store and queue under the lock, so the destructor cannot run in between; takeResult drops stale generations.
    const std::scoped_lock lock(shared->mutex);
    if (shared->proxy != nullptr && generation >= shared->generation) {
      shared->generation = generation;
      shared->tree = std::move(tree);
      shared->keep = std::move(keep);
      shared->elapsed_ms = clock.elapsed();
      // By name: the functor overload trips clang-analyzer's NewDeleteLeaks inside Qt's header.
      QMetaObject::invokeMethod(shared->proxy, "takeResult", Qt::QueuedConnection,
                                Q_ARG(quint64, static_cast<quint64>(generation)));
    }
  });
}

void SyntaxFilterProxy::takeResult(quint64 generation) {
  std::shared_ptr<const SyntaxTree> tree;
  std::vector<std::uint8_t> keep;
  qint64 elapsed_ms = 0;
  {
    const std::scoped_lock lock(shared_->mutex);
    if (shared_->generation != generation) {
      return;
    }
    tree = std::move(shared_->tree);
    keep = std::move(shared_->keep);
    elapsed_ms = shared_->elapsed_ms;
  }
  apply(generation, std::move(tree), std::move(keep), elapsed_ms);
}

void SyntaxFilterProxy::apply(std::uint64_t generation, std::shared_ptr<const SyntaxTree> tree,
                              std::vector<std::uint8_t> keep, qint64 elapsed_ms) {
  if (generation != generation_ || (tree_ != nullptr && tree != tree_->tree())) {
    return;  // a newer text or another unit is pending
  }
  QElapsedTimer clock;
  clock.start();
  keep_tree_ = std::move(tree);
  keep_ = std::move(keep);
  matches_ = keep_.empty() ? -1 : static_cast<int>(std::count(keep_.begin(), keep_.end(), std::uint8_t{2}));
  invalidateFilter();
  set_busy(false);
  Q_EMIT filterApplied(matches_, elapsed_ms + clock.elapsed());
}

bool SyntaxFilterProxy::filterAcceptsRow(int source_row, const QModelIndex& source_parent) const {
  if (keep_.empty() || tree_ == nullptr || tree_->tree() != keep_tree_) {
    return true;
  }
  const int flat = keep_tree_->child(SyntaxTreeModel::flatRow(source_parent), source_row);
  return flat >= 0 && keep_[static_cast<std::size_t>(flat)] != 0;
}

QModelIndex SyntaxFilterProxy::sourceIndex(const QModelIndex& proxy_index) const {
  const QModelIndex source = mapToSource(proxy_index);
  return source.isValid() ? source.siblingAtColumn(0) : QModelIndex();
}

QModelIndex SyntaxFilterProxy::proxyIndex(const QModelIndex& source_index) const {
  return mapFromSource(source_index);
}

}  // namespace ovt::app
