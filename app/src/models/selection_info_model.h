// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Selection Info panel (chapter 11 §11.3.9; WI-2.482): everything about the selected block at the current level of
// the block hierarchy. The model reads the FrameAnalysis of the selected frame from the FrameAnalysisStore and shows
// four sections: the Block table, the cell grid at the probe cell, the codec extension table decoded by reflection
// (fb_reflection.h) and the motion vectors of the block. It computes nothing the core knows (FR-GUI-101): names are
// the schema's, values are the stored ones.
//
// The cycle chain per codec (`blockChain`): the coding-tree path to the block that contains the click position,
// then one entry per prediction/transform kind below it (H.264 MB → SubMB, HEVC CTU → CU → PU → TU, AV1 SB → Block →
// TXB). The model installs the chain length into SelectionModel, which owns the level rule (first click → level 0).
//
// §11.3.9 (1.0-rc83): the chain construction, the spec_ref source and the probe row (the renderer's Pick, meanwhile the
// Picture read-out).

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
  // "none" (no block selected), "pending" (the frame has no analysis yet) or "ready".
  Q_PROPERTY(QString state READ state NOTIFY contentChanged)
  Q_PROPERTY(QString levelName READ levelName NOTIFY contentChanged)
  // "CTU 37 (64×64 @ 1024,448) › CU 3 (32×32 @ 1056,480) › PU 0 (32×32)" up to the current level.
  Q_PROPERTY(QString breadcrumb READ breadcrumb NOTIFY contentChanged)
  // {label, kind, blockId, current} per chain entry, e.g. CTU ▸ CU ▸ PU ▸ TU.
  Q_PROPERTY(QVariantList levels READ levels NOTIFY contentChanged)
  Q_PROPERTY(QVariantList blockRows READ blockRows NOTIFY contentChanged)
  Q_PROPERTY(QString cellTitle READ cellTitle NOTIFY contentChanged)
  Q_PROPERTY(QVariantList cellRows READ cellRows NOTIFY contentChanged)
  Q_PROPERTY(QString extTitle READ extTitle NOTIFY contentChanged)
  Q_PROPERTY(QVariantList extRows READ extRows NOTIFY contentChanged)
  Q_PROPERTY(QVariantList mvRows READ mvRows NOTIFY contentChanged)
  Q_PROPERTY(QString probeText READ probeText NOTIFY contentChanged)
  // The Picture panel's read-out of the probed sample (PictureController.readout), passed in by the panel.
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
  // Asks the store to analyse the selected frame (the "Analyse" button of the pending state).
  Q_INVOKABLE void analyse();
  Q_INVOKABLE void refresh();

 Q_SIGNALS:
  void storeChanged();
  void selectionChanged();
  void contentChanged();

 private:
  struct Shown;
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
  QString sample_text_;
  bool hex_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SELECTION_INFO_MODEL_H
