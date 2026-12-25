// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// AnalysisHost (WI-2.480): the QML-facing owner of the FrameAnalysisStore of the stream on screen. The Picture panel
// shows the "analysis pending" band from `store`, and the `A` action (analysis.frame) calls analyseFrame().
//
// The store needs a FrameAnalyzer for the stream, i.e. an open ovt_Analysis. The file-open chain (StreamSessions,
// stream_session.h, WI-2.490) attaches the active file's CoreFrameAnalyzer once its index is built and detaches it on
// close, after JobsModel::cancelOwner. While no stream has a session (or no plugin serves the codec) `store` is null,
// the band is hidden and `A` is disabled. The tests attach a fake analyzer.

#ifndef OVT_APP_MODELS_ANALYSIS_HOST_H
#define OVT_APP_MODELS_ANALYSIS_HOST_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>

#include <memory>

#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"

namespace ovt::app {

class AnalysisHost : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  // The store of the stream shown; null while no stream has an analysis session.
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store NOTIFY storeChanged)

 public:
  AnalysisHost() = default;
  explicit AnalysisHost(QObject* parent) : QObject(parent) {}

  [[nodiscard]] FrameAnalysisStore* store() const { return store_.get(); }

  // Creates the store for `analyzer` (not owned: its owner calls JobsModel::cancelOwner(owner) and waits before
  // destroying it, see FrameAnalysisStore). Replaces a previous store.
  void attach(JobsModel* jobs, FrameAnalyzer* analyzer, const QString& owner);
  // Drops the store (the file was closed).
  void detach();

  // The `A` key: analyses the frame with `decode_index` now, without the scrub coalescing wait.
  Q_INVOKABLE void analyseFrame(int decode_index);
  // The Block Samples "Analyse" action (WI-2.483b): analyses the frame again, also when its record already carries
  // every requested plane (a plane evicted from the core's LRU, §11.3.10), replacing the record.
  Q_INVOKABLE void reanalyseFrame(int decode_index);
  // Tells the band which frame is on screen.
  Q_INVOKABLE void setCurrentFrame(int decode_index);

 Q_SIGNALS:
  void storeChanged();

 private:
  std::unique_ptr<FrameAnalysisStore> store_;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_ANALYSIS_HOST_H
