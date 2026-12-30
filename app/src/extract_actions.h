// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// File ▸ Extract… (chapter 11 §11.2.3, WI-2.492, FR-GUI-028 / FR-SYN-018): the Extract dialog's model. It exposes the
// selectors of `ovt extract` (chapter 12 §12.2.7) - exact units, frames (display indices, §12.1.5 grammar) with or
// without their minimum coded video sequence, every RAP picture, or the whole track - over ovt_stream_extract() and
// ovt_stream_min_cvs_units(), and writes the units re-framed (Annex B, OBU or IVF) exactly as the CLI does. The unit
// selection below mirrors cli/src/cmd/extract.cpp (the CLI is not linked into the app), so the bytes are identical for
// the same selection; the test runs both. The call runs as a job of the file's StreamSession and the file is written
// atomically (a sibling temporary file renamed over the target, with the mode of a new file under the umask).
//   ExtractActions is the QML singleton `ExtractActions`.

#ifndef OVT_APP_EXTRACT_ACTIONS_H
#define OVT_APP_EXTRACT_ACTIONS_H

#include <QtQml/qqmlregistration.h>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QtGlobal>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/status.h"
#include "ovt_model_generated.h"

struct ovt_Stream;

namespace ovt::app {

class SelectionModel;
class StreamCoreApi;
class StreamSession;
class StreamSessions;
struct ExportCallRequest;

// One comma-separated part of a §12.1.5 selector: `all`, `rap`, `every:N`, `N`, `A-B`, `A-` and `A-B/S`.
struct SelectorPart {
  enum class Kind : std::uint8_t { All, Rap, Every, Range };
  Kind kind = Kind::All;
  std::uint64_t first = 0;
  std::uint64_t last = UINT64_MAX;
  std::uint64_t step = 1;
};

// nullopt when `text` does not parse.
[[nodiscard]] std::optional<std::vector<SelectorPart>> parse_selector(std::string_view text);
// Whether index `i` is selected; `sync` = the item is a RAP.
[[nodiscard]] bool selector_matches(const std::vector<SelectorPart>& parts, std::uint64_t i, bool sync);

// What the dialog extracts.
enum class ExtractBy : std::uint8_t {
  Track,   // every unit of the track
  Units,   // exactly these units (Unit.index)
  Frames,  // these frames (display indices), with their minimum CVS unless `min_cvs` is off
  Raps,    // every RAP picture with its parameter sets (= frames `rap`, no min-CVS, with SEI)
};

struct ExtractPlan {
  ExtractBy by = ExtractBy::Track;
  std::vector<SelectorPart> parts;
  bool min_cvs = true;
  bool with_sei = true;
  int temporal_id = -1;  // < 0: every layer
  std::string to;        // "annexb", "obu" or "ivf"; never empty in a valid plan
};

// The framing `ovt extract` uses without --to: "annexb" for H.264/H.265, "obu" for AV1, "" for any other codec.
[[nodiscard]] const char* default_framing(std::uint8_t codec);
// The file extension of a framing for a codec ("h264", "h265", "obu", "ivf").
[[nodiscard]] QString framing_extension(std::uint8_t codec, const QString& to);

// Validates the dialog's input against the index and fills `plan`; "" when valid, else the message the dialog shows
// (the CLI-0003 / CLI-0012 wording of `ovt extract`). `to` "" = the codec's default.
[[nodiscard]] QString plan_extract(const fb::StreamIndex& index, ExtractBy by, const QString& selector, bool min_cvs,
                                   bool with_sei, int temporal_id, const QString& to, ExtractPlan& plan);

// The unit indices a valid plan selects, ascending (the §12.2.7 rules, mirroring cli/src/cmd/extract.cpp); OVT_OK, or
// the status of a failed min-CVS call with `error` set. Runs in a session job, which holds the stream.
[[nodiscard]] ovt_status resolve_extract_units(StreamCoreApi& api, ovt_Stream* stream, const fb::StreamIndex& index,
                                               const ExtractPlan& plan, std::vector<std::uint32_t>& units,
                                               QString& error);

class ExtractActions : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  // True while an extraction runs (the dialog's Extract button waits).
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  // "" while the dialog can run, else why not (the File ▸ Extract… item is disabled with it).
  Q_PROPERTY(QString unavailableReason READ unavailableReason NOTIFY availabilityChanged)

 public:
  explicit ExtractActions(QObject* parent = nullptr);
  ~ExtractActions() override;
  ExtractActions(const ExtractActions&) = delete;
  ExtractActions& operator=(const ExtractActions&) = delete;
  ExtractActions(ExtractActions&&) = delete;
  ExtractActions& operator=(ExtractActions&&) = delete;

  // Connects to the application's singletons (Main.qml); QObject* so QML can pass them.
  Q_INVOKABLE void bind(QObject* sessions, QObject* selection);
  // Extracts from this session instead of the StreamSessions' one (the tests, without a Project).
  void setFixedSession(StreamSession* session);

  [[nodiscard]] bool busy() const { return !pending_.isEmpty(); }
  [[nodiscard]] QString unavailableReason() const;

  // The "what" choices as [{value, text}]: "units", "frames", "raps", "track".
  Q_INVOKABLE [[nodiscard]] QVariantList modes() const;
  // The framings the stream's codec allows as [{value, text}]; the first ("") is the codec's default.
  Q_INVOKABLE [[nodiscard]] QVariantList framings() const;
  // The selector text the dialog starts with: the selected unit for "units", the shown frame for "frames", ""
  // otherwise.
  Q_INVOKABLE [[nodiscard]] QString defaultSelector(const QString& mode) const;
  // "Units 0-412 · frames 0-299": what the selectors may name.
  Q_INVOKABLE [[nodiscard]] QString rangeHint() const;
  // The suggested file name (no directory): `<stream>_<mode>.<ext>`.
  Q_INVOKABLE [[nodiscard]] QString defaultFileName(const QString& mode, const QString& to) const;
  // "" when the input is valid, else why not (`ovt extract`'s CLI-0003 / CLI-0012 wording).
  Q_INVOKABLE [[nodiscard]] QString check(const QString& mode, const QString& selector, bool minCvs, bool withSei,
                                          int temporalId, const QString& to) const;
  // True when `path` names an existing file (the dialog then asks before replacing it).
  // NOLINTNEXTLINE(readability-convert-member-functions-to-static): Q_INVOKABLE on the QML singleton
  Q_INVOKABLE [[nodiscard]] bool exists(const QString& path) const;
  // Starts the extraction: "" when it started (finished() follows), else the error and nothing runs. An existing file
  // is replaced only with `replace`.
  Q_INVOKABLE QString start(const QString& mode, const QString& selector, bool minCvs, bool withSei, int temporalId,
                            const QString& to, const QString& path, bool replace = false);

 Q_SIGNALS:
  void busyChanged();
  void availabilityChanged();
  // `message` is the error, or "" on success; `units` and `bytes` describe what was written.
  void finished(const QString& path, bool ok, const QString& message, int units, qint64 bytes);

 private Q_SLOTS:
  void on_session_export(quint64 job, int status);
  // StreamSession::closed and QObject::destroyed: every extraction still pending on the session fails.
  void on_session_closed();
  void on_session_gone(QObject* session);

 private:  // NOLINT(readability-redundant-access-specifiers): Q_SLOTS expands to nothing outside moc
  struct Pending {
    QString path;
    const QObject* session = nullptr;  // compared only: may be gone
    std::shared_ptr<ExportCallRequest> request;
    std::shared_ptr<int> units;  // the unit count, filled by the job
  };

  [[nodiscard]] StreamSession* session() const;
  [[nodiscard]] QString streamBaseName() const;
  void complete(const QString& path, const QString& error, int units = 0, qint64 bytes = 0);

  QPointer<StreamSessions> sessions_;
  QPointer<SelectionModel> selection_;
  QPointer<StreamSession> fixed_session_;
  QHash<quint64, Pending> pending_;  // by session job id
};

}  // namespace ovt::app

#endif  // OVT_APP_EXTRACT_ACTIONS_H
