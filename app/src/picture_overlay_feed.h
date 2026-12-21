// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureOverlayFeed (chapter 11 §11.3.2; WI-2.481b): the GUI-thread half of the Picture panel's overlays. It follows
// OverlayModes (the active mode's OverlayConfig), the FrameAnalysisStore (the FrameAnalysis of the frame on screen) and
// the decode index of that frame, keeps an OverlaySnapshot for the PictureHost renderer, and asks the store for the
// analysis (once per frame) while an active mode needs it and it is missing. The picture stays; the overlays are
// cleared until the analysis arrives, and appear on `arrived` without a further user action. The "analysis pending"
// band itself is the store's (AnalysisPendingBand).

#ifndef OVT_APP_PICTURE_OVERLAY_FEED_H
#define OVT_APP_PICTURE_OVERLAY_FEED_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>

#include <cstdint>

#include "models/frame_analysis_store.h"
#include "overlay_modes.h"
#include "picture_overlays.h"

namespace ovt::app {

class PictureOverlayFeed : public QObject, public OverlaySnapshotSource {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(ovt::app::OverlayModes* modes READ modes WRITE setModes NOTIFY sourcesChanged)
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store WRITE setStore NOTIFY sourcesChanged)
  // The decode index of the frame on screen (Selection.frameDecodeIndex); < 0 = none.
  Q_PROPERTY(int frameDecodeIndex READ frameDecodeIndex WRITE setFrameDecodeIndex NOTIFY sourcesChanged)

 public:
  explicit PictureOverlayFeed(QObject* parent = nullptr) : QObject(parent) {}

  [[nodiscard]] OverlayModes* modes() const { return modes_; }
  void setModes(OverlayModes* modes);
  [[nodiscard]] FrameAnalysisStore* store() const { return store_; }
  void setStore(FrameAnalysisStore* store);
  [[nodiscard]] int frameDecodeIndex() const noexcept { return frame_index_; }
  void setFrameDecodeIndex(int index);

  [[nodiscard]] OverlaySnapshot overlay_snapshot() const override { return snapshot_; }

 Q_SIGNALS:
  void sourcesChanged();
  // The snapshot differs from the last one the renderer may have read; the host schedules a render.
  void snapshotChanged();

 private:
  void refresh();

  QPointer<OverlayModes> modes_;
  QPointer<FrameAnalysisStore> store_;
  int frame_index_ = -1;
  int requested_index_ = -1;  // the frame whose analysis was asked for already
  OverlaySnapshot snapshot_;
};

}  // namespace ovt::app

#endif  // OVT_APP_PICTURE_OVERLAY_FEED_H
