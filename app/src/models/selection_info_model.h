// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Selection Info panel (chapter 11 §11.3.9; WI-2.482b): the selected block at the current level of the hierarchy,
// read from the FrameAnalysis of the selected frame: Block table, cell grid at the probe cell, the ext table decoded
// by part a's reflection (fb_reflection.h) and the motion vectors. Names are the schema's, values the stored ones
// (FR-GUI-101). The cycle chain (§11.3.9, 1.0-rc83) is installed into SelectionModel, which owns the level rule.

#ifndef OVT_APP_MODELS_SELECTION_INFO_MODEL_H
#define OVT_APP_MODELS_SELECTION_INFO_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <vector>

#include "models/frame_analysis_store.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"

namespace ovt::app {

// The block with this id, or nullptr.
[[nodiscard]] const fb::Block* find_block(const fb::FrameAnalysis& analysis, std::uint32_t id);

// The cycle chain of the leaf block `leaf_id`, coarsest first (ids). `pos` (luma samples) picks among sibling blocks;
// when it is outside the leaf's coding block the leaf origin is used. Empty for an unknown leaf.
[[nodiscard]] std::vector<std::uint32_t> block_chain(const fb::FrameAnalysis& analysis, std::uint32_t leaf_id,
                                                     QPoint pos);

class SelectionInfoModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store WRITE setStore NOTIFY storeChanged)
  Q_PROPERTY(ovt::app::SelectionModel* selection READ selection WRITE setSelection NOTIFY selectionChanged)
  Q_PROPERTY(QString state READ state NOTIFY contentChanged)
  Q_PROPERTY(QString levelName READ levelName NOTIFY contentChanged)
  Q_PROPERTY(QString breadcrumb READ breadcrumb NOTIFY contentChanged)
  Q_PROPERTY(QVariantList levels READ levels NOTIFY contentChanged)
  Q_PROPERTY(QVariantList blockRows READ blockRows NOTIFY contentChanged)
  Q_PROPERTY(QString cellTitle READ cellTitle NOTIFY contentChanged)
  Q_PROPERTY(QVariantList cellRows READ cellRows NOTIFY contentChanged)
  Q_PROPERTY(QString extTitle READ extTitle NOTIFY contentChanged)
  Q_PROPERTY(QVariantList extRows READ extRows NOTIFY contentChanged)
  Q_PROPERTY(QVariantList mvRows READ mvRows NOTIFY contentChanged)
  Q_PROPERTY(QString probeText READ probeText NOTIFY contentChanged)
  // WI-1.475b (#1956): a probe is pinned; its block shows in every state, with or without analysis or a block.
  Q_PROPERTY(bool probePinned READ probePinned NOTIFY contentChanged)
  // The shown block as the status bar's selection summary (§11.2.4): "CU 14 32×32 @ (992,480) · Inter · bits 2,913";
  // empty without a selected block.
  Q_PROPERTY(QString summary READ summary NOTIFY contentChanged)
  Q_PROPERTY(QString sampleText READ sampleText WRITE setSampleText NOTIFY contentChanged)
  Q_PROPERTY(bool hex READ hex WRITE setHex NOTIFY contentChanged)

 public:
  explicit SelectionInfoModel(QObject* parent = nullptr);
  ~SelectionInfoModel() override;
  SelectionInfoModel(const SelectionInfoModel&) = delete;
  SelectionInfoModel& operator=(const SelectionInfoModel&) = delete;
  SelectionInfoModel(SelectionInfoModel&&) = delete;
  SelectionInfoModel& operator=(SelectionInfoModel&&) = delete;

  static const QString kOrigin;  // "selection_info"

  [[nodiscard]] FrameAnalysisStore* store() const { return store_; }
  void setStore(FrameAnalysisStore* store);
  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void setSelection(SelectionModel* selection);

  [[nodiscard]] QString state() const { return state_; }
  [[nodiscard]] QString levelName() const { return level_name_; }
  [[nodiscard]] QString breadcrumb() const { return breadcrumb_; }
  [[nodiscard]] QVariantList levels() const { return levels_; }
  [[nodiscard]] QVariantList blockRows() const { return block_rows_; }
  [[nodiscard]] QString cellTitle() const { return cell_title_; }
  [[nodiscard]] QVariantList cellRows() const { return cell_rows_; }
  [[nodiscard]] QString extTitle() const { return ext_title_; }
  [[nodiscard]] QVariantList extRows() const { return ext_rows_; }
  [[nodiscard]] QVariantList mvRows() const { return mv_rows_; }
  [[nodiscard]] QString probeText() const { return probe_text_; }
  [[nodiscard]] bool probePinned() const { return !probe_text_.isEmpty(); }
  [[nodiscard]] QString summary() const { return summary_; }
  [[nodiscard]] QString sampleText() const { return sample_text_; }
  void setSampleText(const QString& text);
  [[nodiscard]] bool hex() const { return hex_; }
  void setHex(bool hex);

  // Tab / Shift+Tab: descends (+1) or ascends (-1) one level and wraps (§11.3.9).
  Q_INVOKABLE void cycle(int delta);
  // The breadcrumb / level chips.
  Q_INVOKABLE void selectLevel(int level);
  // Click on an MV row (index into FrameAnalysis.mvs[]).
  Q_INVOKABLE void selectMv(int mv_index);
  // "Follow": seeks to the reference frame of the vector and pins the probe at the displaced position.
  Q_INVOKABLE bool followMv(int mv_index);
  // The block at the current level as JSON (Copy JSON): block fields, the extension table and the vectors.
  Q_INVOKABLE [[nodiscard]] QString blockJson() const;
  // The selected `Block` table as JSON ("Copy as JSON", WI-2.488c); empty without a block on show.
  Q_INVOKABLE [[nodiscard]] QString blockTableJson() const;
  // Selects the smallest block of the selected frame that contains the luma sample (x, y), at the deepest level of its
  // chain (WI-A.461: the player's long-press on a block); false, and nothing changes, when no block contains it.
  Q_INVOKABLE bool selectBlockAt(int x, int y);
  // A left click of the desktop Picture on luma sample (x, y) (FR-GUI-009, §11.3.9, #2043): selects the smallest block
  // there. The first click at a position takes the level the selection already has (the coarsest when none; the level
  // carries over to other blocks); `repeat` (the same position within 2 device px, the same block) goes one level down
  // and wraps. False, and nothing changes, when no block contains the sample.
  Q_INVOKABLE bool clickBlockAt(int x, int y, bool repeat);
  // Asks the store to analyse the selected frame (the "Analyse" button of the pending state).
  Q_INVOKABLE void analyse();
  Q_INVOKABLE void refresh();

 Q_SIGNALS:
  void storeChanged();
  void selectionChanged();
  void contentChanged();

 private:
  struct Shown;
  [[nodiscard]] static const fb::Block* block_at(const fb::FrameAnalysis& analysis, QPoint pos);
  [[nodiscard]] const fb::FrameAnalysis* analysis() const;
  [[nodiscard]] QPoint click_position(const fb::FrameAnalysis& analysis, std::uint32_t leaf) const;
  [[nodiscard]] int chain_length(std::uint32_t block_id) const;
  void clear_content();
  void on_selection_changed(int mask);
  void build(const fb::FrameAnalysis& analysis);
  void build_levels(const Shown& sh);
  void build_block(const Shown& sh);
  void build_cells(const Shown& sh);
  void build_ext(const Shown& sh);
  void build_mvs(const Shown& sh);
  [[nodiscard]] QString num(std::int64_t v) const;

  QPointer<FrameAnalysisStore> store_;
  QPointer<SelectionModel> selection_;
  QString state_ = QStringLiteral("none");
  QString level_name_;
  QString breadcrumb_;
  QVariantList levels_;
  QVariantList block_rows_;
  QString cell_title_;
  QVariantList cell_rows_;
  QString ext_title_;
  QVariantList ext_rows_;
  QVariantList mv_rows_;
  QString probe_text_;
  QString summary_;
  QString sample_text_;
  bool hex_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SELECTION_INFO_MODEL_H
