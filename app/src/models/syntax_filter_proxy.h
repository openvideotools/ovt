// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SyntaxFilterProxy (chapter 11 §11.3.4; WI-1.457): the Syntax panel's filter box over a SyntaxTreeModel. Typing
// restarts a debounce timer (150 ms); when it fires, the match runs on the thread pool over the flattened tree, and
// the result (a keep flag per row: matching rows and their ancestors) is swapped in on the GUI thread with one
// invalidateFilter(). A result for an older text or an older tree is dropped.
//
// §11.3.4 Interactions (#848): the filter works on the shown unit. Plain text matches a case-insensitive substring of
// the name or the shown value (with its enum name); `name op literal` (op == != < <= > >=; literal an integer, decimal
// or 0x hex, or a word compared with ==/!= against the enum name or string value) matches the nodes of that name
// (`name[i]`: that array element) whose value satisfies it, as in the `ovt syntax --filter` comparisons (chapter 12
// §12.2.3.2). The cross-unit search is the Unit list's job (WI-1.459).

#ifndef OVT_APP_MODELS_SYNTAX_FILTER_PROXY_H
#define OVT_APP_MODELS_SYNTAX_FILTER_PROXY_H

#include <QtQml/qqmlregistration.h>
#include <QModelIndex>
#include <QPointer>
#include <QSortFilterProxyModel>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "models/syntax_tree_model.h"

namespace ovt::app {

// The keep flags of `text` over `tree`: a row is kept when it matches or one of its descendants does. Empty text
// keeps everything. Pure, thread-safe; exposed for the tests.
[[nodiscard]] std::vector<std::uint8_t> syntax_filter_keep(const SyntaxTree& tree, const QString& text);

class SyntaxFilterProxy : public QSortFilterProxyModel {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(SyntaxTreeModel* tree READ tree WRITE set_tree NOTIFY treeChanged)
  Q_PROPERTY(QString filterText READ filter_text WRITE set_filter_text NOTIFY filterTextChanged)
  Q_PROPERTY(int debounceMs READ debounce_ms WRITE set_debounce_ms NOTIFY debounceMsChanged)
  // True from the first keystroke until the result is applied.
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  // Rows that match the text themselves (ancestors kept only for context are not counted); -1 without a filter.
  Q_PROPERTY(int matchCount READ match_count NOTIFY filterApplied)

 public:
  explicit SyntaxFilterProxy(QObject* parent = nullptr);
  ~SyntaxFilterProxy() override;
  SyntaxFilterProxy(const SyntaxFilterProxy&) = delete;
  SyntaxFilterProxy& operator=(const SyntaxFilterProxy&) = delete;
  SyntaxFilterProxy(SyntaxFilterProxy&&) = delete;
  SyntaxFilterProxy& operator=(SyntaxFilterProxy&&) = delete;

  [[nodiscard]] SyntaxTreeModel* tree() const { return tree_; }
  void set_tree(SyntaxTreeModel* tree);
  [[nodiscard]] QString filter_text() const { return text_; }
  void set_filter_text(const QString& text);
  [[nodiscard]] int debounce_ms() const { return debounce_.interval(); }
  void set_debounce_ms(int ms);
  [[nodiscard]] bool busy() const noexcept { return busy_; }
  [[nodiscard]] int match_count() const noexcept { return matches_; }

  // The source index (column 0) of a proxy index; for the panel's click, tooltip and context menu.
  Q_INVOKABLE [[nodiscard]] QModelIndex sourceIndex(const QModelIndex& proxy_index) const;
  Q_INVOKABLE [[nodiscard]] QModelIndex proxyIndex(const QModelIndex& source_index) const;

 Q_SIGNALS:
  void treeChanged();
  void filterTextChanged();
  void debounceMsChanged();
  void busyChanged();
  // The new rows are in place. `elapsed_ms`: from the start of the match to the swap.
  void filterApplied(int matches, qint64 elapsed_ms);

 protected:
  // Takes the result of the match `generation` from the worker (queued, by name).
  Q_INVOKABLE void takeResult(quint64 generation);
  [[nodiscard]] bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override;

 private:
  void start();
  void apply(std::uint64_t generation, std::shared_ptr<const SyntaxTree> tree, std::vector<std::uint8_t> keep,
             qint64 elapsed_ms);
  void set_busy(bool busy);

  // What the worker hands back, under the mutex.
  struct Shared {
    std::mutex mutex;
    SyntaxFilterProxy* proxy = nullptr;  // nullptr once the proxy is gone
    std::uint64_t generation = 0;
    std::shared_ptr<const SyntaxTree> tree;
    std::vector<std::uint8_t> keep;
    qint64 elapsed_ms = 0;
  };
  std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
  QPointer<SyntaxTreeModel> tree_;
  QString text_;
  QTimer debounce_;
  std::uint64_t generation_ = 0;
  std::shared_ptr<const SyntaxTree> keep_tree_;  // the tree `keep_` belongs to
  std::vector<std::uint8_t> keep_;               // empty: no filter
  int matches_ = -1;
  bool busy_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SYNTAX_FILTER_PROXY_H
