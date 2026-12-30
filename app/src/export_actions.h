// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// File ▸ Export (chapter 11 §11.2.3, WI-2.488): the Export ▸ items and the Export dialog, each wired to a core
// exporter so the GUI formats no number itself. ExportActions is the QML singleton `ExportActions`.
//   Frame as PNG (SDR/HDR)  VideoSurface::export_png SdrPng8 / HdrPng16 (§10.8) via PictureHost::requestPngExport.
//   Plane as PGM/Y4M        ovt_picture_export_plane (§10.8, WI-2.488b) via PictureHost::exportPlane: one plane as
//                           binary PGM, or every plane as a one-frame Y4M with `ovt dump --container y4m`'s header.
//   Statistics CSV          the Statistics panel's own Export CSV (the §12.2.20 statistics CSV of the panel's
//                           scope, WI-2.524a).
//   Diagnostics             every row of the Diagnostics panel's model as a DiagnosticList, JSON (ovt_fb_to_json) or
//                           CSV (WI-2.492).
//   Syntax / Container JSON ovt_fb_to_json(pretty) of ovt_stream_unit_syntax (SyntaxNode) / ovt_container_tree.
//   Selected Unit bytes     ovt_stream_extract of the unit in `ovt extract`'s default framing (annexb / obu).
//   Metrics                 disabled: metrics export is WI-3.450.
// The list as ruled on #1238 (spec pass 84); Copy-as-JSON is WI-2.488c, the Extract
// dialog and FrameAnalysis/Diagnostics exports WI-2.492, the `ovt stats` CSV WI-2.524. Session calls run as jobs of
// the file's StreamSession; files are written atomically (a sibling temporary file renamed over the target), an
// existing file only with `replace`; finished() reports on the GUI thread, also when the session closes first.

#ifndef OVT_APP_EXPORT_ACTIONS_H
#define OVT_APP_EXPORT_ACTIONS_H

#include <QtQml/qqmlregistration.h>
#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
#include <QVariantList>
#include <QtGlobal>

#include <cstdint>
#include <memory>
#include <vector>

#include "models/stats_aggregator.h"  // complete for the Q_PROPERTY

namespace ovt::app {

class DiagnosticsModel;
class SelectionModel;
class StreamSession;
class StreamSessions;
struct ExportCallRequest;

class ExportActions : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  // The Picture panel's PictureHost (a QObject here: the item exists only with Qt >= 6.7 and libovt-render); the
  // panel sets it while it lives. Null = no picture to export.
  Q_PROPERTY(QObject* pictureHost READ pictureHost WRITE setPictureHost NOTIFY targetsChanged)
  // The Statistics panel's StatisticsModel; the panel sets it while it lives.
  Q_PROPERTY(ovt::app::StatisticsModel* statistics READ statistics WRITE setStatistics NOTIFY targetsChanged)
  // The Diagnostics panel's DiagnosticsModel (a DiagnosticsModel*, QObject* so QML can pass the singleton); Main.qml
  // sets it. Export ▸ Diagnostics writes every row of the model, not only the rows the panel's filters show.
  Q_PROPERTY(QObject* diagnostics READ diagnostics WRITE setDiagnostics NOTIFY targetsChanged)
  // The Export ▸ ids that can run now (the menus enable exactly these).
  Q_PROPERTY(QStringList enabledItems READ enabledItems NOTIFY availabilityChanged)
  // True while an export runs (the dialog's Export button waits).
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)

 public:
  // The Export ▸ action ids of §11.2.3, in menu order.
  static const QStringList kItems;
  // Renames the complete temporary file `part` over `path` with the mode of a new file under the umask (file_mode.h);
  // "" or the error. Shared with ExtractActions.
  static QString finish_part(QTemporaryFile& part, const QString& path);

  explicit ExportActions(QObject* parent = nullptr);
  ~ExportActions() override;
  ExportActions(const ExportActions&) = delete;
  ExportActions& operator=(const ExportActions&) = delete;
  ExportActions(ExportActions&&) = delete;
  ExportActions& operator=(ExportActions&&) = delete;

  // Connects to the application's singletons (Main.qml); QObject* so QML can pass them.
  Q_INVOKABLE void bind(QObject* sessions, QObject* selection);
  // Exports from this session instead of the StreamSessions' one (the tests, without a Project); null = follow
  // `sessions`.
  void setFixedSession(StreamSession* session);

  [[nodiscard]] QObject* pictureHost() const { return picture_host_; }
  void setPictureHost(QObject* host);
  [[nodiscard]] StatisticsModel* statistics() const { return statistics_; }
  void setStatistics(StatisticsModel* model);
  [[nodiscard]] QObject* diagnostics() const;
  void setDiagnostics(QObject* model);
  [[nodiscard]] QStringList enabledItems() const;
  [[nodiscard]] bool busy() const { return !pending_.isEmpty() || !pending_png_.isEmpty(); }
  // How long a Frame as PNG request may wait for its frame before it fails (the window may never render again).
  void setPngTimeout(int ms) { png_timeout_ms_ = ms; }

  // NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
  Q_INVOKABLE [[nodiscard]] QStringList items() const { return kItems; }
  // The menu text of an item ("Frame as PNG (SDR/HDR)…").
  Q_INVOKABLE [[nodiscard]] QString title(const QString& id) const;
  // "" when the item can run now, else why not, as the dialog shows it.
  Q_INVOKABLE [[nodiscard]] QString unavailableReason(const QString& id) const;
  // The choices of an item as [{value, text}]: Frame as PNG has "sdr" and "hdr"; Plane has "pgm:0", "pgm:1", "pgm:2"
  // (one plane as PGM) and "y4m" (every plane); the others have none.
  Q_INVOKABLE [[nodiscard]] QVariantList options(const QString& id) const;
  // The option the dialog starts with ("sdr" for Frame as PNG, "pgm:0" for Plane; "" for the others).
  Q_INVOKABLE [[nodiscard]] QString defaultOption(const QString& id) const;
  // The suggested file name (no directory): `<stream>_<decode_index>_<display_index>_<kind>.png` for a frame
  // (chapter 10 §10.8), `<stream>_<decode_index>_<display_index>_<Y|U|V>.pgm` or `..._<display_index>.y4m` for a
  // plane, `<stream>_unit<n>.<h264|h265|obu>`, `<stream>_unit<n>_syntax.json`, `<stream>_container.json`,
  // `<stream>_statistics.csv`.
  Q_INVOKABLE [[nodiscard]] QString defaultFileName(const QString& id, const QString& option) const;
  // The dialog's note for an HDR picture (FR-AND-017): the SDR PNG is tone-mapped; the HDR PNG keeps the signal. ""
  // when the item is not Frame as PNG or the picture is SDR.
  Q_INVOKABLE [[nodiscard]] QString hdrNote(const QString& id) const;
  // True when `path` names an existing file (the dialog then asks before replacing it).
  // NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
  Q_INVOKABLE [[nodiscard]] bool exists(const QString& path) const;
  // Starts the export; false (and no finished()) when the item cannot run now, the path is empty, or the file exists
  // and `replace` is false.
  Q_INVOKABLE bool run(const QString& id, const QString& path, const QString& option, bool replace = false);

 Q_SIGNALS:
  void targetsChanged();
  void availabilityChanged();
  void busyChanged();
  // `message` is the error, or "" on success.
  void finished(const QString& id, const QString& path, bool ok, const QString& message);

 private Q_SLOTS:
  void on_session_export(quint64 job, int status);
  // StreamSession::closed and QObject::destroyed: every export still pending on the session fails.
  void on_session_closed();
  void on_session_gone(QObject* session);
  // StreamSessions::activeChanged: a pending Frame as PNG of a file that is no longer the active one fails (WI-1.454e).
  void on_active_changed();
  // PictureHost::pngExported, connected by name.
  void on_png_exported(quint64 request, bool ok, const QString& error);

 private:  // NOLINT(readability-redundant-access-specifiers): Q_SLOTS expands to nothing outside moc
  struct Pending {
    QString id;
    QString path;
    const QObject* session = nullptr;  // compared only: may be gone (Frame as PNG: the active file's, or null)
    std::shared_ptr<ExportCallRequest> request;
    QString json_root;  // non-empty: the bytes are a FlatBuffer written as JSON of this root
  };

  [[nodiscard]] StreamSession* session() const;
  [[nodiscard]] QString streamBaseName() const;
  [[nodiscard]] int pictureTransfer() const;
  bool run_png(const QString& path, const QString& option);
  // "" or the error: the host writes a sibling temporary file that replaces `path` once complete.
  QString export_plane(const QString& path, const QString& option);
  // Withdraws a Frame as PNG request from the picture host: true when the file is not written and never will be.
  bool cancel_png(quint64 request);
  // Fails every pending Frame as PNG request with `error` (the host went, or another replaced it), withdrawing each
  // from the host first.
  void fail_png(const QString& error);
  bool run_session(const QString& id, const QString& path);
  // "" or the error.
  QString export_statistics(const QString& path);
  // Every row of the DiagnosticsModel as a DiagnosticList in `option` ("json" or "csv"); "" or the error.
  QString export_diagnostics(const QString& path, const QString& option);
  void complete(const QString& id, const QString& path, const QString& error);

  QPointer<StreamSessions> sessions_;
  QPointer<SelectionModel> selection_;
  QPointer<StreamSession> fixed_session_;
  QPointer<QObject> picture_host_;
  QPointer<StatisticsModel> statistics_;
  QPointer<DiagnosticsModel> diagnostics_;
  QMetaObject::Connection diagnostics_counts_;
  QMetaObject::Connection host_picture_;
  QMetaObject::Connection host_exported_;
  QMetaObject::Connection host_destroyed_;
  QMetaObject::Connection stats_store_;
  QHash<quint64, Pending> pending_;      // by session job id
  QHash<quint64, Pending> pending_png_;  // by PictureHost request id
  int png_timeout_ms_ = 10000;
};

}  // namespace ovt::app

#endif  // OVT_APP_EXPORT_ACTIONS_H
