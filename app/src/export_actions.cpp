// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "export_actions.h"

#include <QByteArray>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTimer>
#include <QVariantMap>

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include "models/diagnostics_model.h"
#include "models/selection_model.h"
#include "models/stats_aggregator.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"
#include "platform/file_mode.h"
#include "stream_session.h"

namespace ovt::app {

namespace {

// The ids of app/qml/Actions.qml's Export ▸ submenu (§11.2.3).
const QString kFramePng = QStringLiteral("file.export.framePng");
const QString kPlane = QStringLiteral("file.export.plane");
const QString kStatisticsCsv = QStringLiteral("file.export.statisticsCsv");
const QString kDiagnostics = QStringLiteral("file.export.diagnostics");
const QString kMetrics = QStringLiteral("file.export.metrics");
const QString kSyntaxJson = QStringLiteral("file.export.syntaxJson");
const QString kContainerJson = QStringLiteral("file.export.containerJson");
const QString kUnitBytes = QStringLiteral("file.export.unitBytes");

const QString kSdr = QStringLiteral("sdr");
const QString kHdr = QStringLiteral("hdr");
const QString kY4m = QStringLiteral("y4m");
const QString kJson = QStringLiteral("json");
const QString kCsv = QStringLiteral("csv");
const QString kPgmPrefix = QStringLiteral("pgm:");  // + the plane index 0..2
constexpr int kAllPlanes = -1;                      // ovt_picture_export_plane: every plane (y4m)

constexpr int kHdrPng16 = 0;  // render::ExportKind::HdrPng16
constexpr int kSdrPng8 = 1;   // render::ExportKind::SdrPng8

// H.273 transfer characteristics of an HDR signal.
constexpr int kTransferPq = 16;
constexpr int kTransferHlg = 18;

// `ovt extract`'s default framing for an ovt.fb.Codec (§12.2.7: Annex B for H.264/H.265, OBU for AV1) and the file
// extension; framing "" = no unit export for the codec.
struct UnitFormat {
  const char* framing;
  const char* extension;
};
UnitFormat unit_format(std::uint8_t codec) {
  constexpr std::array<UnitFormat, 4> kFormats{
      {{"", "bin"}, {"annexb", "h264"}, {"annexb", "h265"}, {"obu", "obu"}}};  // Unknown, H264, H265, AV1
  return codec < kFormats.size() ? kFormats.at(codec) : kFormats.front();
}

// The JSON text of a FlatBuffer by the WI-0.088 exporter (ovt_fb_to_json, pretty); "" with `error` set on failure.
QByteArray fb_json(const std::vector<std::uint8_t>& bytes, const QString& root, QString& error) {
  ovt_Buffer text{nullptr, 0};
  const QByteArray name = root.toLatin1();
  const ovt_status status = ovt_fb_to_json(bytes.data(), bytes.size(), name.constData(), 1, &text);
  if (status != OVT_OK) {
    error = QStringLiteral("cannot write %1 as JSON (status %2)").arg(root).arg(static_cast<int>(status));
    ovt_buffer_free(&text);
    return {};
  }
  QByteArray out(reinterpret_cast<const char*>(text.data),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                 static_cast<qsizetype>(text.size));
  ovt_buffer_free(&text);
  return out;
}

// The plane of a Plane option ("pgm:<n>" or "y4m"); -1 = every plane; nullopt for anything else.
std::optional<int> plane_of(const QString& option) {
  if (option == kY4m) {
    return kAllPlanes;
  }
  if (option.size() == kPgmPrefix.size() + 1 && option.startsWith(kPgmPrefix)) {
    const int plane = option.back().digitValue();
    if (plane >= 0 && plane <= 2) {
      return plane;
    }
  }
  return std::nullopt;
}

QString write_file(const QString& path, const QByteArray& bytes) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    return file.errorString();
  }
  if (file.write(bytes) != bytes.size()) {
    const QString why = file.errorString();
    file.cancelWriting();
    return why;
  }
  return file.commit() ? QString() : file.errorString();
}

}  // namespace

const QStringList ExportActions::kItems{kFramePng, kPlane,      kStatisticsCsv, kDiagnostics,
                                        kMetrics,  kSyntaxJson, kContainerJson, kUnitBytes};

ExportActions::ExportActions(QObject* parent) : QObject(parent) {}

ExportActions::~ExportActions() = default;

void ExportActions::bind(QObject* sessions, QObject* selection) {
  if (sessions_ != nullptr) {
    disconnect(sessions_, nullptr, this, nullptr);
  }
  if (selection_ != nullptr) {
    disconnect(selection_, nullptr, this, nullptr);
  }
  sessions_ = qobject_cast<StreamSessions*>(sessions);
  selection_ = qobject_cast<SelectionModel*>(selection);
  if (sessions_ != nullptr) {
    connect(sessions_, &StreamSessions::activeChanged, this, &ExportActions::availabilityChanged);
    connect(sessions_, &StreamSessions::activeChanged, this, &ExportActions::on_active_changed);
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, &ExportActions::availabilityChanged);
  }
  Q_EMIT availabilityChanged();
}

void ExportActions::setPictureHost(QObject* host) {
  if (host == picture_host_) {
    return;
  }
  disconnect(host_picture_);
  disconnect(host_exported_);
  disconnect(host_destroyed_);
  fail_png(tr("The Picture panel changed before the frame was exported."));
  picture_host_ = host;
  if (host != nullptr) {
    // By name: PictureHost is compiled only with Qt >= 6.7 and libovt-render.
    host_picture_ = connect(host, SIGNAL(pictureChanged()), this, SIGNAL(availabilityChanged()));
    host_exported_ =
        connect(host, SIGNAL(pngExported(quint64, bool, QString)), this, SLOT(on_png_exported(quint64, bool, QString)));
    host_destroyed_ = connect(host, &QObject::destroyed, this, [this] {
      fail_png(tr("The Picture panel closed before the frame was exported."));
      Q_EMIT targetsChanged();
      Q_EMIT availabilityChanged();
    });
  }
  Q_EMIT targetsChanged();
  Q_EMIT availabilityChanged();
}

void ExportActions::setStatistics(StatisticsModel* model) {
  if (model == statistics_) {
    return;
  }
  disconnect(stats_store_);
  statistics_ = model;
  if (model != nullptr) {
    stats_store_ = connect(model, &StatisticsModel::storeChanged, this, &ExportActions::availabilityChanged);
  }
  Q_EMIT targetsChanged();
  Q_EMIT availabilityChanged();
}

QObject* ExportActions::diagnostics() const {
  return diagnostics_.data();
}

void ExportActions::setDiagnostics(QObject* model) {
  auto* typed = qobject_cast<DiagnosticsModel*>(model);
  if (typed == diagnostics_) {
    return;
  }
  disconnect(diagnostics_counts_);
  diagnostics_ = typed;
  if (typed != nullptr) {
    diagnostics_counts_ = connect(typed, &DiagnosticsModel::countsChanged, this, &ExportActions::availabilityChanged);
    connect(typed, &QAbstractItemModel::rowsInserted, this, &ExportActions::availabilityChanged, Qt::UniqueConnection);
    connect(typed, &QAbstractItemModel::modelReset, this, &ExportActions::availabilityChanged, Qt::UniqueConnection);
    connect(typed, &QAbstractItemModel::rowsRemoved, this, &ExportActions::availabilityChanged, Qt::UniqueConnection);
  }
  Q_EMIT targetsChanged();
  Q_EMIT availabilityChanged();
}

QStringList ExportActions::enabledItems() const {
  QStringList ids;
  for (const QString& id : kItems) {
    if (unavailableReason(id).isEmpty()) {
      ids.push_back(id);
    }
  }
  return ids;
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
QString ExportActions::title(const QString& id) const {
  const std::array<QString, 8> titles{
      tr("Frame as PNG (SDR/HDR)…"), tr("Plane as PGM/Y4M…"),
      tr("Statistics CSV…"),         tr("Diagnostics…"),
      tr("Metrics CSV/JSON…"),       tr("Syntax as JSON…"),
      tr("Container as JSON…"),      tr("Selected Unit bytes…")};  // the order of kItems
  const auto at = kItems.indexOf(id);
  return at >= 0 ? titles.at(static_cast<std::size_t>(at)) : QString();
}

void ExportActions::setFixedSession(StreamSession* session) {
  fixed_session_ = session;
  Q_EMIT availabilityChanged();
}

int ExportActions::pictureTransfer() const {
  return picture_host_ != nullptr ? picture_host_->property("pictureTransfer").toInt() : 0;
}

StreamSession* ExportActions::session() const {
  if (fixed_session_ != nullptr) {
    return fixed_session_->state() == StreamSession::State::Ready ? fixed_session_.data() : nullptr;
  }
  if (sessions_ == nullptr) {
    return nullptr;
  }
  if (selection_ != nullptr && !selection_->file_id().isEmpty()) {
    StreamSession* s = sessions_->session(selection_->file_id());
    return s != nullptr && s->state() == StreamSession::State::Ready ? s : nullptr;
  }
  return sessions_->activeSession();
}

QString ExportActions::unavailableReason(const QString& id) const {
  if (id == kMetrics) {
    return tr("Metrics export is not available yet: it arrives with the Metrics panel.");
  }
  if (id == kFramePng || id == kPlane) {
    if (picture_host_ == nullptr) {
      return tr("No Picture panel.");
    }
    if (!picture_host_->property("hasPicture").toBool()) {
      return tr("No picture is shown.");
    }
    // After Switch File the previous file's picture stays until the new one's first is decoded (D on #1661).
    return picture_host_->property("exportBlocker").toString();
  }
  if (id == kStatisticsCsv) {
    if (statistics_ == nullptr) {
      return tr("Open the Statistics panel first.");
    }
    return statistics_->store() != nullptr ? QString() : tr("The Statistics panel has no analysed frames.");
  }
  if (id == kDiagnostics) {
    if (diagnostics_ == nullptr) {
      return tr("The Diagnostics panel is not available.");
    }
    return diagnostics_->rowCount() > 0 ? QString() : tr("There are no diagnostics to export.");
  }
  if (id == kSyntaxJson || id == kContainerJson || id == kUnitBytes) {
    const StreamSession* s = session();
    if (s == nullptr) {
      return tr("No indexed stream is open.");
    }
    if (id == kContainerJson) {
      return {};
    }
    if (selection_ == nullptr || selection_->unit_index() < 0) {
      return tr("Select a unit in the Units or Syntax panel first.");
    }
    if (id == kUnitBytes && *unit_format(s->codec()).framing == '\0') {
      return tr("Unit export supports H.264, H.265 and AV1 streams.");
    }
    return {};
  }
  return tr("Unknown export.");
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
QVariantList ExportActions::options(const QString& id) const {
  if (id == kPlane) {
    return {QVariantMap{{QStringLiteral("value"), kPgmPrefix + QLatin1Char('0')},
                        {QStringLiteral("text"), tr("Y plane as PGM (P5, 16-bit big-endian above 8 bits)")}},
            QVariantMap{{QStringLiteral("value"), kPgmPrefix + QLatin1Char('1')},
                        {QStringLiteral("text"), tr("U (Cb) plane as PGM")}},
            QVariantMap{{QStringLiteral("value"), kPgmPrefix + QLatin1Char('2')},
                        {QStringLiteral("text"), tr("V (Cr) plane as PGM")}},
            QVariantMap{{QStringLiteral("value"), kY4m},
                        {QStringLiteral("text"), tr("All planes as a one-frame Y4M (as ovt dump writes it)")}}};
  }
  if (id == kDiagnostics) {
    return {
        QVariantMap{{QStringLiteral("value"), kJson},
                    {QStringLiteral("text"), tr("JSON (a DiagnosticList, as the core writes it)")}},
        QVariantMap{{QStringLiteral("value"), kCsv},
                    {QStringLiteral("text"), tr("CSV (severity, code, message, spec_ref, bit_offset, bit_length)")}}};
  }
  if (id != kFramePng) {
    return {};
  }
  return {QVariantMap{{QStringLiteral("value"), kSdr},
                      {QStringLiteral("text"), tr("SDR PNG (8-bit sRGB, tone-mapped as shown)")}},
          QVariantMap{{QStringLiteral("value"), kHdr},
                      {QStringLiteral("text"), tr("HDR PNG (16-bit, PQ/HLG with cICP; SDR input as 16-bit sRGB)")}}};
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
QString ExportActions::defaultOption(const QString& id) const {
  if (id == kPlane) {
    return kPgmPrefix + QLatin1Char('0');
  }
  if (id == kDiagnostics) {
    return kJson;
  }
  return id == kFramePng ? kSdr : QString();
}

QString ExportActions::streamBaseName() const {
  const StreamSession* s = session();
  if (s != nullptr && !s->path().isEmpty()) {
    return QFileInfo(s->path()).completeBaseName();
  }
  return QStringLiteral("ovt");
}

QString ExportActions::defaultFileName(const QString& id, const QString& option) const {
  const QString stream = streamBaseName();
  const int unit = selection_ != nullptr ? selection_->unit_index() : -1;
  if (id == kFramePng) {
    const int decode = selection_ != nullptr ? selection_->frame_decode_index() : -1;
    const int display = selection_ != nullptr ? selection_->frame_display_index() : -1;
    return QStringLiteral("%1_%2_%3_%4.png")
        .arg(stream)
        .arg(decode)
        .arg(display)
        .arg(option == kHdr ? QStringLiteral("HdrPng16") : QStringLiteral("SdrPng8"));
  }
  if (id == kPlane) {
    const int decode = selection_ != nullptr ? selection_->frame_decode_index() : -1;
    const int display = selection_ != nullptr ? selection_->frame_display_index() : -1;
    const std::optional<int> plane = plane_of(option);
    if (plane.has_value() && *plane >= 0) {
      constexpr std::array<QLatin1Char, 3> kNames{QLatin1Char('Y'), QLatin1Char('U'), QLatin1Char('V')};
      return QStringLiteral("%1_%2_%3_%4.pgm")
          .arg(stream)
          .arg(decode)
          .arg(display)
          .arg(kNames.at(static_cast<std::size_t>(*plane)));
    }
    return QStringLiteral("%1_%2_%3.y4m").arg(stream).arg(decode).arg(display);
  }
  if (id == kStatisticsCsv) {
    return stream + QStringLiteral("_statistics.csv");
  }
  if (id == kDiagnostics) {
    return stream + QStringLiteral("_diagnostics.") + (option == kCsv ? kCsv : kJson);
  }
  if (id == kSyntaxJson) {
    return QStringLiteral("%1_unit%2_syntax.json").arg(stream).arg(unit);
  }
  if (id == kContainerJson) {
    return stream + QStringLiteral("_container.json");
  }
  if (id == kUnitBytes) {
    const StreamSession* s = session();
    return QStringLiteral("%1_unit%2.%3")
        .arg(stream)
        .arg(unit)
        .arg(QString::fromLatin1(unit_format(s != nullptr ? s->codec() : 0).extension));
  }
  return {};
}

QString ExportActions::hdrNote(const QString& id) const {
  const int transfer = pictureTransfer();
  if (id != kFramePng || (transfer != kTransferPq && transfer != kTransferHlg)) {
    return {};
  }
  // FR-AND-017: the screenshot path is SDR; the 16-bit PNG is the HDR-preserving alternative.
  return tr("This picture is HDR. The SDR PNG is tone-mapped and loses the HDR signal; choose HDR PNG to keep it "
            "(16-bit, %1 with a cICP chunk).")
      .arg(transfer == kTransferPq ? QStringLiteral("PQ") : QStringLiteral("HLG"));
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
bool ExportActions::exists(const QString& path) const {
  return !path.isEmpty() && QFileInfo::exists(path);
}

bool ExportActions::run(const QString& id, const QString& path, const QString& option, bool replace) {
  if (path.isEmpty() || !unavailableReason(id).isEmpty() || (!replace && exists(path))) {
    return false;
  }
  if (id == kFramePng) {
    return run_png(path, option);
  }
  if (id == kPlane) {
    if (!plane_of(option).has_value()) {
      return false;
    }
    complete(id, path, export_plane(path, option));
    return true;
  }
  if (id == kStatisticsCsv) {
    complete(id, path, export_statistics(path));
    return true;
  }
  if (id == kDiagnostics) {
    if (option != kJson && option != kCsv) {
      return false;
    }
    complete(id, path, export_diagnostics(path, option));
    return true;
  }
  return run_session(id, path);
}

QString ExportActions::export_statistics(const QString& path) {
  // The panel's own Export CSV: the same call, so the same bytes (WI-2.488 AT2 as ruled on #1238), into a sibling
  // temporary file that replaces the target only once it is complete.
  QTemporaryFile part(path + QStringLiteral(".XXXXXX.part"));
  if (!part.open()) {
    return tr("Cannot write %1: %2").arg(path, part.errorString());
  }
  part.close();
  if (!statistics_->exportCsv(part.fileName())) {
    // exportCsv() opens the file only when the scope has analysed frames.
    return QFileInfo(part.fileName()).size() == 0 ? tr("Nothing to export in the panel's scope.")
                                                  : tr("Cannot write %1.").arg(path);
  }
  return finish_part(part, path);
}

namespace {

// RFC 4180 as the CLI's csv output (§12.1.4): a field with a comma, a quote, CR or LF is quoted, quotes doubled.
QString csv_field(const QString& s) {
  if (!s.contains(QLatin1Char(',')) && !s.contains(QLatin1Char('"')) && !s.contains(QLatin1Char('\n')) &&
      !s.contains(QLatin1Char('\r'))) {
    return s;
  }
  QString q = s;
  q.replace(QLatin1Char('"'), QStringLiteral("\"\""));
  return QLatin1Char('"') + q + QLatin1Char('"');
}

// The BitSpan a Diagnostic of the table can carry: a unit's bit span, or a file offset as bits; none for the other
// locations (a box path, a frame block), which the DiagnosticList does not hold.
std::optional<std::pair<std::uint64_t, std::uint32_t>> diagnostic_span(const DiagnosticLocation& where) {
  if (where.kind == DiagnosticLocation::Kind::UnitBits) {
    return std::pair{where.bit_offset, where.bit_length};
  }
  if (where.kind == DiagnosticLocation::Kind::FileOffset) {
    return std::pair{where.file_offset * 8U, std::uint32_t{0}};
  }
  return std::nullopt;
}

}  // namespace

// SPEC-ASSUMPTION(#1936): the CSV columns are the Diagnostic table's fields (severity, code, message, spec_ref, then
// the BitSpan's bit_offset and bit_length); the JSON is the DiagnosticList of the model's rows.
QString ExportActions::export_diagnostics(const QString& path, const QString& option) {
  // Every row, in the model's order; the filter proxy of the panel is not applied.
  std::vector<DiagnosticEntry> rows;
  for (int i = 0; i < diagnostics_->rowCount(); ++i) {
    rows.push_back(diagnostics_->entry(i));
  }
  QByteArray out;
  if (option == kCsv) {
    out = "severity,code,message,spec_ref,bit_offset,bit_length\n";
    for (const DiagnosticEntry& e : rows) {
      const auto span = diagnostic_span(e.location);
      const QString line = DiagnosticsModel::severity_name(e.severity) + QLatin1Char(',') + csv_field(e.code) +
                           QLatin1Char(',') + csv_field(e.message) + QLatin1Char(',') + csv_field(e.spec_ref) +
                           QLatin1Char(',') + (span ? QString::number(span->first) : QString()) + QLatin1Char(',') +
                           (span ? QString::number(span->second) : QString()) + QLatin1Char('\n');
      out += line.toUtf8();
    }
  } else {
    fb::DiagnosticListT list;
    for (const DiagnosticEntry& e : rows) {
      auto d = std::make_unique<fb::DiagnosticT>();
      d->severity = static_cast<fb::Severity>(static_cast<int>(e.severity));
      d->code = e.code.toStdString();
      d->message = e.message.toStdString();
      d->spec_ref = e.spec_ref.toStdString();
      if (const auto span = diagnostic_span(e.location)) {
        d->span = std::make_unique<fb::BitSpan>(span->first, span->second);
      }
      list.diagnostics.push_back(std::move(d));
    }
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(fb::DiagnosticList::Pack(fbb, &list));
    const std::span<const std::uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
    QString error;
    out = fb_json(std::vector<std::uint8_t>(bytes.begin(), bytes.end()), QStringLiteral("DiagnosticList"), error);
    if (!error.isEmpty()) {
      return error;
    }
  }
  QTemporaryFile part(path + QStringLiteral(".XXXXXX.part"));
  if (!part.open()) {
    return tr("Cannot write %1: %2").arg(path, part.errorString());
  }
  if (part.write(out) != out.size() || !part.flush()) {
    return tr("Cannot write %1: %2").arg(path, part.errorString());
  }
  part.close();
  return finish_part(part, path);
}

QString ExportActions::export_plane(const QString& path, const QString& option) {
  // ovt_picture_export_plane() of the shown picture (WI-2.488b), through the host's CPU copy of the frame; into a
  // sibling temporary file so that a failure leaves no partial export behind the target.
  QTemporaryFile part(path + QStringLiteral(".XXXXXX.part"));
  if (!part.open()) {
    return tr("Cannot write %1: %2").arg(path, part.errorString());
  }
  part.close();
  const int plane = plane_of(option).value_or(kAllPlanes);
  const QString format = plane >= 0 ? QStringLiteral("pgm") : kY4m;
  QString error;
  if (!QMetaObject::invokeMethod(picture_host_.data(), "exportPlane", Qt::DirectConnection,
                                 Q_RETURN_ARG(QString, error), Q_ARG(int, plane), Q_ARG(QString, format),
                                 Q_ARG(QString, part.fileName()))) {
    return tr("The Picture panel cannot export planes.");
  }
  if (!error.isEmpty()) {
    return error;
  }
  return finish_part(part, path);
}

QString ExportActions::finish_part(QTemporaryFile& part, const QString& path) {
  std::error_code ec;
  std::filesystem::rename(std::filesystem::path(part.fileName().toStdU16String()),
                          std::filesystem::path(path.toStdU16String()), ec);
  if (ec) {
    return tr("Cannot write %1: %2").arg(path, QString::fromStdString(ec.message()));
  }
  part.setAutoRemove(false);  // renamed
  // QTemporaryFile creates 0600; the export gets the mode of a new file under the umask.
  QFile::setPermissions(path, new_file_permissions());
  return {};
}

bool ExportActions::run_png(const QString& path, const QString& option) {
  quint64 request = 0;
  const int kind = option == kHdr ? kHdrPng16 : kSdrPng8;
  if (!QMetaObject::invokeMethod(picture_host_.data(), "requestPngExport", Qt::DirectConnection,
                                 Q_RETURN_ARG(quint64, request), Q_ARG(QString, path), Q_ARG(int, kind)) ||
      request == 0) {
    return false;
  }
  // The frame is the one the Picture shows now (#1662; the host keeps it for the request): if another file becomes the
  // active one first (Switch File, Close File, Close All Files; WI-1.454e), that would be another file's frame, so the
  // request fails then.
  StreamSession* s = session();
  if (s != nullptr) {
    connect(s, &StreamSession::closed, this, &ExportActions::on_session_closed, Qt::UniqueConnection);
    connect(s, &QObject::destroyed, this, &ExportActions::on_session_gone, Qt::UniqueConnection);
  }
  pending_png_.insert(request, Pending{kFramePng, path, s, nullptr, QString()});
  // A hidden or closed window may never render the frame: the request then fails instead of waiting forever.
  QTimer::singleShot(png_timeout_ms_, this, [this, request] {
    // Only once the host has withdrawn it: a request the renderer has already written completes with its report.
    if (pending_png_.contains(request) && cancel_png(request)) {
      const Pending p = pending_png_.take(request);
      complete(p.id, p.path, tr("The picture was not rendered, so the frame was not exported."));
    }
  });
  Q_EMIT busyChanged();
  return true;
}

bool ExportActions::cancel_png(quint64 request) {
  if (picture_host_ == nullptr) {
    return true;  // the host and its renderer are gone, so nothing writes the file
  }
  bool cancelled = false;
  if (!QMetaObject::invokeMethod(picture_host_.data(), "cancelPngExport", Qt::DirectConnection,
                                 Q_RETURN_ARG(bool, cancelled), Q_ARG(quint64, request))) {
    return true;  // a host without cancelPngExport (a test double) writes nothing on its own
  }
  return cancelled;
}

void ExportActions::fail_png(const QString& error) {
  // Every request is withdrawn from the host first, so a request reported failed is never written later (D1 on
  // WI-1.454e); one already written keeps its file, and fails here because its report would no longer reach us.
  const QList<quint64> ids = pending_png_.keys();
  for (const quint64 id : ids) {
    (void)cancel_png(id);
  }
  const QList<Pending> gone = pending_png_.values();
  pending_png_.clear();
  for (const Pending& p : gone) {
    complete(p.id, p.path, error);
  }
}

bool ExportActions::run_session(const QString& id, const QString& path) {
  StreamSession* s = session();
  auto request = std::make_shared<ExportCallRequest>();
  QString root;
  QString title;
  const auto unit = static_cast<std::uint32_t>(selection_ != nullptr ? selection_->unit_index() : 0);
  if (id == kSyntaxJson) {
    root = QStringLiteral("SyntaxNode");
    title = tr("Export syntax");
    request->call = [unit](StreamCoreApi& api, ovt_Stream* stream, ovt_Container* /*container*/,
                           std::vector<std::uint8_t>& out) { return api.unit_syntax(stream, unit, out); };
  } else if (id == kContainerJson) {
    root = QStringLiteral("ContainerTree");
    title = tr("Export container");
    request->tree_copy = true;
    request->call = [](StreamCoreApi& api, ovt_Stream* /*stream*/, ovt_Container* container,
                       std::vector<std::uint8_t>& out) { return api.container_tree(container, out); };
  } else {
    title = tr("Export unit");
    const char* framing = unit_format(s->codec()).framing;
    request->call = [unit, framing](StreamCoreApi& api, ovt_Stream* stream, ovt_Container* /*container*/,
                                    std::vector<std::uint8_t>& out) {
      return api.extract(stream, std::vector<std::uint32_t>{unit}, framing, out);
    };
  }
  const quint64 job = s->requestExport(title, request);
  if (job == 0) {
    return false;
  }
  connect(s, &StreamSession::exportFinished, this, &ExportActions::on_session_export, Qt::UniqueConnection);
  // exportFinished() is not emitted once the session leaves Ready: closing or deleting it fails what is pending.
  connect(s, &StreamSession::closed, this, &ExportActions::on_session_closed, Qt::UniqueConnection);
  connect(s, &QObject::destroyed, this, &ExportActions::on_session_gone, Qt::UniqueConnection);
  pending_.insert(job, Pending{id, path, s, request, root});
  Q_EMIT busyChanged();
  return true;
}

void ExportActions::on_session_export(quint64 job, int /*status*/) {
  if (!pending_.contains(job)) {
    return;
  }
  const Pending p = pending_.take(job);
  const ExportCallRequest& r = *p.request;
  if (r.status != OVT_OK) {
    complete(p.id, p.path,
             r.error.isEmpty() ? tr("The export failed (status %1).").arg(static_cast<int>(r.status)) : r.error);
    return;
  }
  if (r.bytes.empty()) {
    complete(p.id, p.path, tr("Nothing to export."));
    return;
  }
  QString error;
  const QByteArray out = p.json_root.isEmpty()
                             ? QByteArray(reinterpret_cast<const char*>(r.bytes.data()),  // NOLINT(*-reinterpret-cast)
                                          static_cast<qsizetype>(r.bytes.size()))
                             : fb_json(r.bytes, p.json_root, error);
  complete(p.id, p.path, error.isEmpty() ? write_file(p.path, out) : error);
}

void ExportActions::on_png_exported(quint64 request, bool ok, const QString& error) {
  if (!pending_png_.contains(request)) {
    return;
  }
  const Pending p = pending_png_.take(request);
  complete(p.id, p.path, ok ? QString() : (error.isEmpty() ? tr("The PNG export failed.") : error));
}

void ExportActions::on_session_closed() {
  on_session_gone(sender());
}

void ExportActions::on_session_gone(QObject* session) {
  std::vector<Pending> gone;
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (it->session == session) {
      gone.push_back(*it);
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }
  // A Frame as PNG fails only once the host has withdrawn it; one already written completes with its own report.
  for (auto it = pending_png_.begin(); it != pending_png_.end();) {
    if (it->session == session && cancel_png(it.key())) {
      gone.push_back(*it);
      it = pending_png_.erase(it);
    } else {
      ++it;
    }
  }
  for (const Pending& p : gone) {
    complete(p.id, p.path, tr("The file was closed before the export finished."));
  }
}

void ExportActions::on_active_changed() {
  if (pending_png_.isEmpty()) {
    return;
  }
  const QObject* now = session();
  std::vector<Pending> gone;
  for (auto it = pending_png_.begin(); it != pending_png_.end();) {
    if (it->session != now && cancel_png(it.key())) {  // as in on_session_gone
      gone.push_back(*it);
      it = pending_png_.erase(it);
    } else {
      ++it;
    }
  }
  for (const Pending& p : gone) {
    complete(p.id, p.path,
             tr("The file was closed or another file became the active one before the frame was exported."));
  }
}

void ExportActions::complete(const QString& id, const QString& path, const QString& error) {
  Q_EMIT busyChanged();
  Q_EMIT finished(id, path, error.isEmpty(), error);
}

}  // namespace ovt::app
