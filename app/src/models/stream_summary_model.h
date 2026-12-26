// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Stream Info panel's model (chapter 11 §11.3.8, WI-1.461): follows the StreamSessions singleton like
// HdrMetadataModel and exposes the four groups of StreamSummary as rows of text, plus Copy as text / JSON. The panel
// computes and formats nothing.

#ifndef OVT_APP_MODELS_STREAM_SUMMARY_MODEL_H
#define OVT_APP_MODELS_STREAM_SUMMARY_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>

#include <vector>

#include "models/frame_analysis_store.h"
#include "models/stream_summary.h"

namespace ovt::app {

class StreamSession;

class StreamSummaryModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store WRITE setStore NOTIFY storeChanged)
  // "empty" (no file), "loading" (the index is still being built), "ready".
  Q_PROPERTY(QString state READ state NOTIFY summaryChanged)
  Q_PROPERTY(QString emptyText READ emptyText NOTIFY summaryChanged)
  // [{title, rows: [{key, value, link}]}]
  Q_PROPERTY(QVariantList groups READ groups NOTIFY summaryChanged)

 public:
  explicit StreamSummaryModel(QObject* parent = nullptr);
  ~StreamSummaryModel() override;
  StreamSummaryModel(const StreamSummaryModel&) = delete;
  StreamSummaryModel& operator=(const StreamSummaryModel&) = delete;
  StreamSummaryModel(StreamSummaryModel&&) = delete;
  StreamSummaryModel& operator=(StreamSummaryModel&&) = delete;

  [[nodiscard]] FrameAnalysisStore* store() const { return store_; }
  void setStore(FrameAnalysisStore* store);
  // Follows the StreamSessions singleton (Main.qml / the panel call it with StreamSessions).
  Q_INVOKABLE void bind(QObject* sessions);

  [[nodiscard]] QString state() const { return state_; }
  [[nodiscard]] QString emptyText() const;
  [[nodiscard]] QVariantList groups() const { return summary_variants(groups_); }
  // The summary as the Copy buttons produce it.
  [[nodiscard]] Q_INVOKABLE QString text() const { return summary_text(groups_); }
  [[nodiscard]] Q_INVOKABLE QString json() const { return summary_json(groups_); }
  Q_INVOKABLE void copyText() const;
  Q_INVOKABLE void copyJson() const;
  // The value of `key` in `group` (for tests and the link handlers), or an empty string.
  [[nodiscard]] Q_INVOKABLE QString value(const QString& group, const QString& key) const;
  // Shows `groups` ([{title, rows: [{key, value, link, tip}]}]) as the ready summary, without a session: the test
  // harness's hand-fed table, kept until a file becomes active.
  Q_INVOKABLE void showGroups(const QVariantList& groups);
  // Rebuilds from the shown session; also called by the tests after feeding a fake session.
  void refresh();

 Q_SIGNALS:
  void storeChanged();
  void summaryChanged();

 private:
  QPointer<QObject> sessions_;
  QPointer<FrameAnalysisStore> store_;
  QPointer<StreamSession> shown_;
  bool hand_fed_ = false;
  QString state_ = QStringLiteral("empty");
  std::vector<SummaryGroup> groups_;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_STREAM_SUMMARY_MODEL_H
