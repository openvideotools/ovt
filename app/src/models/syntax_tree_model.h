// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SyntaxTreeModel (chapter 11 §11.3.4; WI-1.457): the Syntax panel's tree of one unit's SyntaxNode FlatBuffer.
//
// SyntaxTree flattens a SyntaxNode tree once (parent rows before child rows; each row keeps the node pointer, its
// parent row, its child rows and its path) without copying any value: the cells are read from the FlatBuffer when
// shown. The same flat list feeds the filter (SyntaxFilterProxy, off-thread) and the Hex panel's byte → field lookup
// (HexModel:: setFieldProvider, #704). Columns: Name · Value · Descriptor · Bits (off:len) · Derived / enum · Spec. A
// click calls Selection.setField with the row's path and bit span; Hex then highlights the bits.
//
// Field paths are the node names from the unit's root, joined by '/', each with its `[array_index]`
// ("seq_parameter_set_rbsp/vui_parameters/aspect_ratio_idc"); selectByPath also takes a leading "units[N]/" (the
// test IPC form, chapter 14 §14.10.3). The tree comes from StreamIndex.units[N].header, or from the syntax source
// (ovt_stream_unit_syntax for lazily indexed units) when the index holds none.

#ifndef OVT_APP_MODELS_SYNTAX_TREE_MODEL_H
#define OVT_APP_MODELS_SYNTAX_TREE_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractItemModel>
#include <QByteArray>
#include <QHash>
#include <QModelIndex>
#include <QPointer>
#include <QString>
#include <QVariant>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "models/hex_model.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "models/stream_index_model.h"

namespace ovt::app {

// One flattened tree, immutable once built and shared with the filter thread.
class SyntaxTree {
 public:
  struct Row {
    const fb::SyntaxNode* node = nullptr;
    int parent = -1;      // row of the parent; -1 for the root
    int child_index = 0;  // position among the parent's children
    int depth = 0;
    int first_child = 0;  // into children()
    int child_count = 0;
    QString path;
  };

  // Verifies `bytes` as a SyntaxNode table (no file identifier); nullptr when they are empty or do not verify.
  [[nodiscard]] static std::shared_ptr<const SyntaxTree> from_bytes(std::vector<std::uint8_t> bytes);
  // The header tree of unit `unit_index` of the index; nullptr when the unit records none.
  [[nodiscard]] static std::shared_ptr<const SyntaxTree> from_index(std::shared_ptr<const StreamIndexHandle> handle,
                                                                    int unit_index);

  [[nodiscard]] const std::vector<Row>& rows() const noexcept { return rows_; }
  [[nodiscard]] int size() const noexcept { return static_cast<int>(rows_.size()); }
  // Row of child `k` of row `row` (row -1: the root, k 0); -1 when out of range.
  [[nodiscard]] int child(int row, int k) const;
  // Row with this path, or -1.
  [[nodiscard]] int find(const QString& path) const;
  // Every node with a bit span, as the Hex panel's field list.
  [[nodiscard]] std::vector<HexField> fields() const;

  SyntaxTree(const SyntaxTree&) = delete;
  SyntaxTree& operator=(const SyntaxTree&) = delete;
  SyntaxTree(SyntaxTree&&) = delete;
  SyntaxTree& operator=(SyntaxTree&&) = delete;
  ~SyntaxTree() = default;

 private:
  struct Private {};

 public:
  SyntaxTree(Private, const fb::SyntaxNode& root, std::vector<std::uint8_t> bytes,
             std::shared_ptr<const StreamIndexHandle> handle);

 private:
  std::vector<std::uint8_t> bytes_;                  // owns the buffer, or
  std::shared_ptr<const StreamIndexHandle> handle_;  // keeps the index alive
  std::vector<Row> rows_;
  std::vector<int> children_;
  QHash<QString, int> by_path_;
};

// The text of a node's value: numbers in decimal or 0x hex, bytes as hex (truncated after 16), strings as is, the
// enum name appended in parentheses. Empty for nodes without a value.
[[nodiscard]] QString syntax_value_text(const fb::SyntaxNode& node, bool hex);
// The name with its `[array_index]`.
[[nodiscard]] QString syntax_display_name(const fb::SyntaxNode& node);
// The node and its subtree as JSON (FlatBuffers mini-reflection over the generated type table).
[[nodiscard]] QString syntax_subtree_json(const fb::SyntaxNode& node);
// The tooltip of §11.3.4 / FR-SYN-017: "spec_ref · descriptor" and, on a second line, the glossary sentence.
[[nodiscard]] QString syntax_tooltip(const fb::SyntaxNode& node);

class SyntaxTreeModel : public QAbstractItemModel {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(StreamIndexModel* streamIndex READ stream_index WRITE set_stream_index NOTIFY streamIndexChanged)
  Q_PROPERTY(SelectionModel* selection READ selection WRITE set_selection NOTIFY selectionChanged)
  // The StreamSessions singleton: units the index holds no header tree for are parsed on demand through the active
  // session (ovt_stream_unit_syntax, WI-1.457b).
  Q_PROPERTY(QObject* sessions READ sessions WRITE setSessions NOTIFY sessionsChanged)
  // The unit shown; follows Selection.unitIndex. -1: none.
  Q_PROPERTY(int unitIndex READ unit_index WRITE set_unit_index NOTIFY treeChanged)
  Q_PROPERTY(int unitCount READ unit_count NOTIFY streamIndexChanged)
  Q_PROPERTY(QString unitLabel READ unit_label NOTIFY treeChanged)
  // Values in 0x hex (the Dec|Hex toggle).
  Q_PROPERTY(bool hexValues READ hex_values WRITE set_hex_values NOTIFY hexValuesChanged)
  Q_PROPERTY(int nodeCount READ node_count NOTIFY treeChanged)
  // "empty" (no unit or nothing recorded), "ready", "partial" (a node carries an Error/Fatal diagnostic: the parser
  // stopped there, §11.3.4 States).
  Q_PROPERTY(QString state READ state NOTIFY treeChanged)

 public:
  enum Column : int { ColName = 0, ColValue, ColDescriptor, ColBits, ColDerived, ColSpec, ColumnCount };
  Q_ENUM(Column)

  enum Role : int {
    SeverityRole = Qt::UserRole + 1,  // highest diagnostic severity of the node: -1 none, 0 Info … 3 Fatal
    DiagnosticTextRole,               // "Warning SYN-…: message" lines
    PathRole,
    BitOffsetRole,
    BitLengthRole,
    SpecRefRole,
    FlatRowRole,
  };
  Q_ENUM(Role)

  // Re-parses a unit the index holds no tree for (ovt_stream_unit_syntax); returns the SyntaxNode bytes or {}.
  using SyntaxSource = std::function<std::vector<std::uint8_t>(int unit_index)>;

  explicit SyntaxTreeModel(QObject* parent = nullptr);
  ~SyntaxTreeModel() override;
  SyntaxTreeModel(const SyntaxTreeModel&) = delete;
  SyntaxTreeModel& operator=(const SyntaxTreeModel&) = delete;
  SyntaxTreeModel(SyntaxTreeModel&&) = delete;
  SyntaxTreeModel& operator=(SyntaxTreeModel&&) = delete;

  [[nodiscard]] StreamIndexModel* stream_index() const { return stream_index_; }
  void set_stream_index(StreamIndexModel* model);
  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void set_selection(SelectionModel* selection);
  // Takes the index directly (tests, and callers without a StreamIndexModel). nullptr clears.
  void setHandle(std::shared_ptr<const StreamIndexHandle> handle);
  void setSyntaxSource(SyntaxSource source);
  [[nodiscard]] QObject* sessions() const { return sessions_; }
  void setSessions(QObject* sessions);
  // Shows a tree that belongs to no index (tests); `unit_index` is what setField reports.
  void setTree(std::shared_ptr<const SyntaxTree> tree, int unit_index = -1);
  [[nodiscard]] const std::shared_ptr<const SyntaxTree>& tree() const noexcept { return tree_; }

  [[nodiscard]] int unit_index() const noexcept { return unit_; }
  void set_unit_index(int unit_index);
  [[nodiscard]] int unit_count() const;
  [[nodiscard]] QString unit_label() const;
  [[nodiscard]] bool hex_values() const noexcept { return hex_; }
  void set_hex_values(bool hex);
  [[nodiscard]] int node_count() const noexcept { return tree_ ? tree_->size() : 0; }
  [[nodiscard]] QString state() const;

  // QAbstractItemModel
  [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] bool hasChildren(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  // The flat row of an index (internal id), or -1.
  [[nodiscard]] static int flatRow(const QModelIndex& index);
  // The index of a flat row in column 0.
  [[nodiscard]] QModelIndex indexOfRow(int flat_row) const;

  // Click: Selection.setField(unit, path, span).
  Q_INVOKABLE void select(const QModelIndex& index, const QString& origin);
  // Selects the node with this path (optionally "units[N]/…"); false when there is none. Used by the test IPC.
  Q_INVOKABLE bool selectByPath(const QString& path);
  // Double-click on the unit selector: Selection.selectFrame with the shown unit's frame. False for a non-VCL unit
  // (frame.decode_index -1) or without an index.
  Q_INVOKABLE bool seekToFrame();
  Q_INVOKABLE [[nodiscard]] QModelIndex indexOfPath(const QString& path) const;
  // Context menu texts (§11.3.4): value, the tab-separated cells, the subtree as JSON.
  Q_INVOKABLE [[nodiscard]] QString valueText(const QModelIndex& index) const;
  Q_INVOKABLE [[nodiscard]] QString rowText(const QModelIndex& index) const;
  Q_INVOKABLE [[nodiscard]] QString subtreeJson(const QModelIndex& index) const;
  Q_INVOKABLE [[nodiscard]] QString toolTip(const QModelIndex& index) const;
  // Feeds the Hex panel's reverse lookup with the field spans of any unit (#704).
  Q_INVOKABLE void provideFieldsTo(HexModel* hex);
  // The field spans of a unit (the shown one is reused, others are flattened on demand).
  [[nodiscard]] std::vector<HexField> fieldsOfUnit(int unit_index) const;

 Q_SIGNALS:
  void streamIndexChanged();
  void sessionsChanged();
  void selectionChanged();
  void treeChanged();
  void hexValuesChanged();

 private:
  [[nodiscard]] std::shared_ptr<const SyntaxTree> load(int unit_index) const;
  void on_selection_changed(int mask);
  void show(std::shared_ptr<const SyntaxTree> tree, int unit_index);

  QPointer<StreamIndexModel> stream_index_;
  QPointer<SelectionModel> selection_;
  QPointer<QObject> sessions_;
  std::shared_ptr<const StreamIndexHandle> handle_;
  SyntaxSource source_;
  std::shared_ptr<const SyntaxTree> tree_;
  int unit_ = -1;
  bool hex_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SYNTAX_TREE_MODEL_H
