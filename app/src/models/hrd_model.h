// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HrdModel (chapter 11 §11.3.20 Buffer panel; WI-4.470, FR-GUI-032): the CPB fullness curve of the HRD model for the
// active stream. The trace comes from ovt_index_hrd_trace() as a job of the stream's session (StreamSession::
// requestHrdTrace), one per (sched_sel_idx, NAL/VCL) pair and cached per session; the model never recomputes
// fullness: it converts the 90 kHz removal times to seconds for the x axis, scales the integer fullness to the
// panel's pixels, and follows Selection.frame.
//
// The numbers the panel shows (cursor fullness in bits, the percentage of CpbSize rounded to 0.1, the counts and
// the events) are read from the trace here, so the QML holds no arithmetic of its own (FR-GUI-101).

#ifndef OVT_APP_MODELS_HRD_MODEL_H
#define OVT_APP_MODELS_HRD_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QtGlobal>

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "models/diagnostics_model.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "stream_session.h"

namespace ovt::app {

class HrdModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  // The StreamSessions singleton (StreamSessions.activeSession() is the stream to analyse) or null.
  Q_PROPERTY(QObject* sessions READ sessions WRITE setSessions NOTIFY sessionsChanged)
  Q_PROPERTY(ovt::app::SelectionModel* selection READ selection WRITE setSelection NOTIFY selectionChanged)
  // Where the trace's diagnostics (DEC-HRD-*) are published; may be null.
  Q_PROPERTY(ovt::app::DiagnosticsModel* diagnostics READ diagnostics WRITE setDiagnostics NOTIFY diagnosticsChanged)
  // "idle" (no stream), "computing", "ready", "empty" (no HRD to show; see message), "error" (see message).
  Q_PROPERTY(QString state READ state NOTIFY stateChanged)
  Q_PROPERTY(QString message READ message NOTIFY stateChanged)
  Q_PROPERTY(int schedSelIdx READ schedSelIdx WRITE setSchedSelIdx NOTIFY optionsChanged)
  // True = NAL HRD (type II), false = VCL HRD (type I).
  Q_PROPERTY(bool nalHrd READ nalHrd WRITE setNalHrd NOTIFY optionsChanged)
  Q_PROPERTY(int pointCount READ pointCount NOTIFY traceChanged)
  Q_PROPERTY(qlonglong cpbSizeBits READ cpbSizeBits NOTIFY traceChanged)
  Q_PROPERTY(qlonglong bitRateBps READ bitRateBps NOTIFY traceChanged)
  Q_PROPERTY(bool cbr READ cbr NOTIFY traceChanged)
  Q_PROPERTY(bool lowDelay READ lowDelay NOTIFY traceChanged)
  Q_PROPERTY(int conformanceType READ conformanceType NOTIFY traceChanged)
  Q_PROPERTY(int underflowCount READ underflowCount NOTIFY traceChanged)
  Q_PROPERTY(int overflowCount READ overflowCount NOTIFY traceChanged)
  // Seconds of the last point (the x axis runs from the first point's removal time to this).
  Q_PROPERTY(double durationSeconds READ durationSeconds NOTIFY traceChanged)
  // The highest value of the y axis in bits: max(CpbSize, the highest fullness).
  Q_PROPERTY(qlonglong axisMaxBits READ axisMaxBits NOTIFY traceChanged)
  // [{point, decodeIndex, kind ("overflow" | "underflow"), seconds, text}] in decode order.
  Q_PROPERTY(QVariantList events READ events NOTIFY traceChanged)
  // The access unit of the selected frame (an index into the trace's points), -1 when none.
  Q_PROPERTY(int cursorPoint READ cursorPoint NOTIFY cursorChanged)
  Q_PROPERTY(qlonglong cursorFullnessBits READ cursorFullnessBits NOTIFY cursorChanged)
  // Fullness / CpbSize in percent, rounded to 0.1.
  Q_PROPERTY(double cursorPercent READ cursorPercent NOTIFY cursorChanged)
  Q_PROPERTY(QString cursorText READ cursorText NOTIFY cursorChanged)

 public:
  static const QString kOrigin;  // "buffer"

  explicit HrdModel(QObject* parent = nullptr);
  ~HrdModel() override;
  HrdModel(const HrdModel&) = delete;
  HrdModel& operator=(const HrdModel&) = delete;
  HrdModel(HrdModel&&) = delete;
  HrdModel& operator=(HrdModel&&) = delete;

  [[nodiscard]] QObject* sessions() const { return sessions_; }
  void setSessions(QObject* sessions);
  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void setSelection(SelectionModel* selection);
  [[nodiscard]] DiagnosticsModel* diagnostics() const { return diagnostics_; }
  void setDiagnostics(DiagnosticsModel* diagnostics);
  // The stream to show (what `sessions` follows); null = none. The caller keeps it alive while it is set.
  void setSession(StreamSession* session);

  [[nodiscard]] QString state() const { return state_; }
  [[nodiscard]] QString message() const { return message_; }
  [[nodiscard]] int schedSelIdx() const { return sched_; }
  void setSchedSelIdx(int index);
  [[nodiscard]] bool nalHrd() const { return nal_; }
  void setNalHrd(bool nal);
  [[nodiscard]] int pointCount() const;
  [[nodiscard]] qlonglong cpbSizeBits() const;
  [[nodiscard]] qlonglong bitRateBps() const;
  [[nodiscard]] bool cbr() const;
  [[nodiscard]] bool lowDelay() const;
  [[nodiscard]] int conformanceType() const;
  [[nodiscard]] int underflowCount() const;
  [[nodiscard]] int overflowCount() const;
  [[nodiscard]] double durationSeconds() const { return duration_s_; }
  [[nodiscard]] qlonglong axisMaxBits() const { return axis_max_; }
  [[nodiscard]] QVariantList events() const { return events_; }
  [[nodiscard]] int cursorPoint() const { return cursor_; }
  [[nodiscard]] qlonglong cursorFullnessBits() const;
  [[nodiscard]] double cursorPercent() const;
  [[nodiscard]] QString cursorText() const;

  // Geometry for a chart `width` x `height` pixels: x from the removal time, y from the fullness (0 at the bottom).
  [[nodiscard]] Q_INVOKABLE QPointF position(int point, qreal width, qreal height) const;
  [[nodiscard]] Q_INVOKABLE qreal yOfBits(qlonglong bits, qreal height) const;
  // The curve as a polyline. With more points than two per pixel column the columns are drawn as their minimum and
  // maximum (in time order), so a dip to underflow never disappears when zoomed out.
  [[nodiscard]] Q_INVOKABLE QList<QPointF> curve(qreal width, qreal height) const;
  // The point nearest to x (a click on the curve); -1 without a trace.
  [[nodiscard]] Q_INVOKABLE int nearestPoint(qreal x, qreal width) const;
  // Selects the frame of access unit `point` (Selection.selectFrame, origin "buffer").
  Q_INVOKABLE void selectPoint(int point);
  // Double-click on an event marker: selects its access unit (the Diagnostics entry is in the DiagnosticsModel).
  Q_INVOKABLE void activateEvent(int event_index);
  Q_INVOKABLE void refresh();

 Q_SIGNALS:
  void sessionsChanged();
  void selectionChanged();
  void diagnosticsChanged();
  void stateChanged();
  void optionsChanged();
  void traceChanged();
  void cursorChanged();

 private:
  // One verified trace and the lookups built over it.
  struct Trace {
    std::vector<std::uint8_t> bytes;
    const fb::HrdTrace* root = nullptr;
    std::vector<int> point_of_decode;  // decode_index -> point, -1 when the frame has none
    std::int64_t first_removal = 0;
    std::int64_t last_removal = 0;
    std::uint64_t max_fullness = 0;
  };
  using TraceKey = std::pair<int, bool>;

  void on_sessions_changed();
  void on_trace_finished(quint64 job_id, int status);
  void request_trace();
  void adopt(std::shared_ptr<const Trace> trace);
  void set_state(const QString& state, const QString& message);
  void clear_trace();
  void update_cursor();
  void publish_diagnostics();
  void drop_diagnostics();
  [[nodiscard]] static std::shared_ptr<const Trace> build(std::vector<std::uint8_t> bytes);
  [[nodiscard]] qreal x_of(const fb::HrdPoint& point, qreal width) const;

  QPointer<QObject> sessions_;
  QPointer<SelectionModel> selection_;
  QPointer<DiagnosticsModel> diagnostics_;
  QPointer<StreamSession> session_;
  std::map<TraceKey, std::shared_ptr<const Trace>> cache_;
  std::shared_ptr<const Trace> trace_;
  std::shared_ptr<HrdTraceRequest> request_;
  quint64 job_ = 0;
  QString state_ = QStringLiteral("idle");
  QString message_;
  int sched_ = 0;
  bool nal_ = true;
  bool nal_chosen_ = false;  // the user picked the type: no fall back to the VCL HRD when the NAL one is missing
  QString diag_source_;
  double duration_s_ = 0.0;
  std::int64_t axis_max_ = 1;
  QVariantList events_;
  int cursor_ = -1;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_HRD_MODEL_H
