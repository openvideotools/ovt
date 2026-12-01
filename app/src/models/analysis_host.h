// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// AnalysisHost (WI-2.480): the QML-facing owner of the FrameAnalysisStore of the stream on screen. The Picture panel
// shows the "analysis pending" band from `store`, and the `A` action (analysis.frame) calls analyseFrame().
//
// The store needs a FrameAnalyzer for the stream, i.e. an open ovt_Analysis. The app does not open streams yet
// (Project records the file only, SPEC-ASSUMPTION(#243) in project.h), so nothing in the application attaches one:
// the file-open chain that creates the ovt_Stream, the index and the session calls attach() with a CoreFrameAnalyzer
// when it lands. Until then `store` is null, the band is hidden and `A` is disabled. The tests attach a fake analyzer.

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
  // Tells the band which frame is on screen.
  Q_INVOKABLE void setCurrentFrame(int decode_index);

 Q_SIGNALS:
  void storeChanged();

 private:
  std::unique_ptr<FrameAnalysisStore> store_;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_ANALYSIS_HOST_H
