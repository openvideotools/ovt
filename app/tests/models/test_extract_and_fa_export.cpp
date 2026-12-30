// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.492 (chapter 11 §11.2.3, FR-GUI-028): File ▸ Extract… and Export ▸ Diagnostics.
//   AT1  Extract… with minimum CVS writes the bytes `ovt extract --frames N` writes; the same for exact units, RAPs,
//   the
//        whole track, --no-min-cvs --no-sei and AV1 in IVF (the built `ovt`, skipped in a build without the CLI).
//   AT3  Export ▸ Diagnostics as JSON parses as a DiagnosticList and lists every row of the Diagnostics model; CSV has
//        the same rows.
// AT2 (Export ▸ FrameAnalysis as YUView CSV) is part b of WI-2.492 (SPEC-ASSUMPTION(#1936): split per §16.2.6).

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QVariantMap>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "export_actions.h"
#include "extract_actions.h"
#include "flatbuffers/flatbuffers.h"
#include "models/diagnostics_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"
#include "stream_session.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::DiagnosticEntry;
using ovt::app::DiagnosticLocation;
using ovt::app::DiagnosticsModel;
using ovt::app::DiagSeverity;
using ovt::app::ExportActions;
using ovt::app::ExtractActions;
using ovt::app::ExtractBy;
using ovt::app::JobsModel;
using ovt::app::SelectionModel;
using ovt::app::StreamIndexAdapter;
using ovt::app::StreamSession;
using ovt::app::testing::spin_until;

const QString kDiagnostics = QStringLiteral("file.export.diagnostics");

QString fixture(const char* name) {
  return QStringLiteral(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromUtf8(name);
}

QByteArray read_file(const QString& path) {
  QFile f(path);
  REQUIRE(f.open(QIODevice::ReadOnly));
  return f.readAll();
}

// An indexed real stream and the dialog's model over it.
struct Clip {
  JobsModel jobs{2};
  StreamSession session;
  SelectionModel selection;
  ExtractActions actions;
  QTemporaryDir dir;
  QString path;

  explicit Clip(const char* name)
      : session(QStringLiteral("f0"), fixture(name), 0, &jobs, ovt::app::coreStreamApi()), path(fixture(name)) {
    ovt::app::testing::qt_app();
    REQUIRE(dir.isValid());
    session.open();
    REQUIRE(spin_until([&] { return session.state() != StreamSession::State::Indexing; }, 10s));
    REQUIRE(session.state() == StreamSession::State::Ready);
    selection.setIndex(std::make_shared<StreamIndexAdapter>(session.index()));
    actions.bind(nullptr, &selection);
    actions.setFixedSession(&session);
  }

  ~Clip() {
    session.close();
    spin_until([&] { return session.state() == StreamSession::State::Closed; }, 5s);
  }
  Clip(const Clip&) = delete;
  Clip& operator=(const Clip&) = delete;
  Clip(Clip&&) = delete;
  Clip& operator=(Clip&&) = delete;

  [[nodiscard]] std::uint32_t shown() const {
    const auto* order = session.index()->index().display_order();
    return order == nullptr ? 0 : order->size();
  }

  // Runs the dialog's extraction into `name`; returns the finished() arguments {ok, message}.
  std::pair<bool, QString> extract(const QString& mode, const QString& selector, bool min_cvs, bool with_sei,
                                   int temporal, const QString& to, const QString& name) {
    QSignalSpy spy(&actions, &ExtractActions::finished);
    const QString error = actions.start(mode, selector, min_cvs, with_sei, temporal, to, dir.filePath(name));
    REQUIRE(error.isEmpty());
    REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 10s));
    CHECK_FALSE(actions.busy());
    const QList<QVariant> args = spy.takeFirst();
    CHECK(args.at(0).toString() == dir.filePath(name));
    return {args.at(1).toBool(), args.at(2).toString()};
  }

  // `ovt extract <clip> <args> -o <name>`: the file it wrote.
  QByteArray cli(const QStringList& args, const QString& name) const {
#if !defined(OVT_TEST_CLI_EXE)
    (void)args;
    (void)name;
    SKIP("this build has no `ovt` CLI (OVT_BUILD_CLI=OFF)");
    return {};
#else
    QProcess proc;
    proc.setProcessChannelMode(QProcess::SeparateChannels);
    QStringList all{QStringLiteral("extract"), path};
    all += args;
    all += {QStringLiteral("-o"), dir.filePath(name), QStringLiteral("--no-cache")};
    proc.start(QString::fromUtf8(OVT_TEST_CLI_EXE), all);
    REQUIRE(proc.waitForFinished(60000));
    INFO("ovt stderr: " << proc.readAllStandardError().toStdString());
    REQUIRE(proc.exitStatus() == QProcess::NormalExit);
    REQUIRE(proc.exitCode() == 0);
    return read_file(dir.filePath(name));
#endif
  }
};

}  // namespace

TEST_CASE("WI-2.492: the §12.1.5 selector grammar", "[fast][gui][extract]") {
  using ovt::app::parse_selector;
  using ovt::app::selector_matches;
  const auto parts = parse_selector("2,5-7,10-/4,every:3");
  REQUIRE(parts.has_value());
  CHECK(selector_matches(*parts, 2, false));
  CHECK(selector_matches(*parts, 6, false));
  CHECK_FALSE(selector_matches(*parts, 4, false));
  CHECK(selector_matches(*parts, 14, false));  // 10-/4: 10, 14, 18
  CHECK(selector_matches(*parts, 9, false));   // every:3
  CHECK_FALSE(selector_matches(*parts, 11, false));
  const auto rap = parse_selector("rap");
  REQUIRE(rap.has_value());
  CHECK(selector_matches(*rap, 3, true));
  CHECK_FALSE(selector_matches(*rap, 3, false));
  CHECK(parse_selector("all").has_value());
  CHECK_FALSE(parse_selector("7-3").has_value());
  CHECK_FALSE(parse_selector("every:0").has_value());
  CHECK_FALSE(parse_selector("a-b").has_value());
  CHECK_FALSE(parse_selector("3/0").has_value());
}

TEST_CASE("WI-2.492: the dialog's input is checked as ovt extract checks it", "[fast][gui][extract]") {
  Clip clip("h264_4gop.264");
  const QString none;
  CHECK(clip.actions.unavailableReason().isEmpty());
  CHECK(clip.actions.check(QStringLiteral("frames"), QStringLiteral("0"), true, true, -1, none).isEmpty());
  CHECK(clip.actions.check(QStringLiteral("raps"), QString(), true, true, -1, none).isEmpty());
  CHECK(clip.actions.check(QStringLiteral("track"), QString(), true, true, -1, none).isEmpty());
  CHECK_FALSE(clip.actions.check(QStringLiteral("frames"), QStringLiteral("x"), true, true, -1, none).isEmpty());
  CHECK_FALSE(clip.actions.check(QStringLiteral("frames"), QString(), true, true, -1, none).isEmpty());
  const QString past =
      clip.actions.check(QStringLiteral("frames"), QString::number(clip.shown() + 500), true, true, -1, none);
  CHECK(past.contains(QString::number(clip.shown() + 500)));
  CHECK_FALSE(clip.actions.check(QStringLiteral("units"), QStringLiteral("0"), true, true, -2, none).isEmpty());
  // Annex B suits H.264; OBU and IVF do not.
  CHECK(clip.actions.check(QStringLiteral("units"), QStringLiteral("0"), true, true, -1, QStringLiteral("annexb"))
            .isEmpty());
  CHECK_FALSE(clip.actions.check(QStringLiteral("units"), QStringLiteral("0"), true, true, -1, QStringLiteral("ivf"))
                  .isEmpty());
  CHECK(clip.actions.framings().size() == 1);

  // Nothing runs, and nothing is written, for input that does not pass.
  const QString error = clip.actions.start(QStringLiteral("frames"), QStringLiteral("zz"), true, true, -1, none,
                                           clip.dir.filePath(QStringLiteral("x.h264")));
  CHECK_FALSE(error.isEmpty());
  CHECK_FALSE(QFile::exists(clip.dir.filePath(QStringLiteral("x.h264"))));
  CHECK_FALSE(clip.actions.busy());
}

TEST_CASE("WI-2.492 AT1: Extract… with minimum CVS writes the bytes of ovt extract --frames N",
          "[fast][gui][extract]") {
  Clip clip("h264_4gop.264");
  REQUIRE(clip.shown() >= 3);
  for (const std::uint32_t d : {std::uint32_t{0}, clip.shown() / 2, clip.shown() - 1}) {
    const QString name = QStringLiteral("f%1.h264").arg(d);
    const auto [ok, message] =
        clip.extract(QStringLiteral("frames"), QString::number(d), true, true, -1, QString(), name);
    INFO(message.toStdString());
    REQUIRE(ok);
    const QByteArray mine = read_file(clip.dir.filePath(name));
    CHECK_FALSE(mine.isEmpty());
    CHECK(mine == clip.cli({QStringLiteral("--frames"), QString::number(d)}, QStringLiteral("cli_%1.h264").arg(d)));
  }
}

TEST_CASE("WI-2.492: units, RAPs, the whole track and the sub-selections equal ovt extract", "[fast][gui][extract]") {
  Clip clip("h264_4gop.264");
  struct Case {
    QString mode;
    QString selector;
    bool min_cvs;
    bool with_sei;
    int temporal;
    QStringList cli;
  };
  const std::vector<Case> cases{
      {QStringLiteral("units"),
       QStringLiteral("1-3"),
       true,
       true,
       -1,
       {QStringLiteral("--units"), QStringLiteral("1-3")}},
      {QStringLiteral("units"),
       QStringLiteral("0,2,4"),
       true,
       true,
       -1,
       {QStringLiteral("--units"), QStringLiteral("0,2,4")}},
      {QStringLiteral("raps"), QString(), true, true, -1, {QStringLiteral("--raps")}},
      {QStringLiteral("track"), QString(), true, true, -1, {}},
      {QStringLiteral("frames"),
       QStringLiteral("rap"),
       true,
       true,
       -1,
       {QStringLiteral("--frames"), QStringLiteral("rap")}},
      {QStringLiteral("frames"),
       QStringLiteral("1-4"),
       false,
       false,
       -1,
       {QStringLiteral("--frames"), QStringLiteral("1-4"), QStringLiteral("--no-min-cvs"), QStringLiteral("--no-sei")}},
      {QStringLiteral("frames"),
       QStringLiteral("2"),
       true,
       false,
       0,
       {QStringLiteral("--frames"), QStringLiteral("2"), QStringLiteral("--no-sei"), QStringLiteral("--temporal-id"),
        QStringLiteral("0")}},
  };
  int n = 0;
  for (const Case& c : cases) {
    INFO("case " << n << ": " << c.mode.toStdString() << " " << c.selector.toStdString());
    const QString name = QStringLiteral("c%1.h264").arg(n);
    const auto [ok, message] = clip.extract(c.mode, c.selector, c.min_cvs, c.with_sei, c.temporal, QString(), name);
    INFO(message.toStdString());
    REQUIRE(ok);
    CHECK(read_file(clip.dir.filePath(name)) == clip.cli(c.cli, QStringLiteral("cli_c%1.h264").arg(n)));
    ++n;
  }
}

TEST_CASE("WI-2.492: AV1 is written as OBUs or IVF, as ovt extract --to", "[fast][gui][extract]") {
  Clip clip("av1.ivf");
  const auto framings = clip.actions.framings();
  REQUIRE(framings.size() == 2);
  CHECK(clip.actions.defaultFileName(QStringLiteral("frames"), QString()).endsWith(QStringLiteral(".obu")));
  CHECK(clip.actions.defaultFileName(QStringLiteral("frames"), QStringLiteral("ivf")).endsWith(QStringLiteral(".ivf")));
  CHECK_FALSE(
      clip.actions.check(QStringLiteral("frames"), QStringLiteral("0"), true, true, -1, QStringLiteral("annexb"))
          .isEmpty());
  for (const QString& to : {QString(), QStringLiteral("ivf")}) {
    const QString ext = to.isEmpty() ? QStringLiteral("obu") : to;
    const QString name = QStringLiteral("a.") + ext;
    const auto [ok, message] = clip.extract(QStringLiteral("frames"), QStringLiteral("0-1"), true, true, -1, to, name);
    INFO(message.toStdString());
    REQUIRE(ok);
    QStringList args{QStringLiteral("--frames"), QStringLiteral("0-1")};
    if (!to.isEmpty()) {
      args += {QStringLiteral("--to"), to};
    }
    CHECK(read_file(clip.dir.filePath(name)) == clip.cli(args, QStringLiteral("cli_") + name));
  }
}

TEST_CASE("WI-2.492: an existing file is replaced only when asked, and a closed file ends the extraction",
          "[fast][gui][extract]") {
  Clip clip("h264_4gop.264");
  const QString target = clip.dir.filePath(QStringLiteral("t.h264"));
  {
    QFile f(target);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("old");
  }
  CHECK(clip.actions.exists(target));
  CHECK_FALSE(clip.actions.start(QStringLiteral("track"), QString(), true, true, -1, QString(), target).isEmpty());
  CHECK(read_file(target) == "old");
  QSignalSpy spy(&clip.actions, &ExtractActions::finished);
  REQUIRE(clip.actions.start(QStringLiteral("units"), QStringLiteral("0"), true, true, -1, QString(), target, true)
              .isEmpty());
  REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 10s));
  CHECK(spy.at(0).at(1).toBool());
  CHECK(read_file(target) != "old");
  // The byte count and unit count reported are those written.
  CHECK(spy.at(0).at(3).toInt() == 1);
  CHECK(spy.at(0).at(4).toLongLong() == QFile(target).size());
}

TEST_CASE("WI-2.492 AT3: Export ▸ Diagnostics as JSON parses as a DiagnosticList of every row the panel holds",
          "[fast][gui][extract]") {
  ovt::app::testing::qt_app();
  DiagnosticsModel model;
  DiagnosticEntry unit;
  unit.severity = DiagSeverity::Error;
  unit.code = QStringLiteral("SYN-H265-0007");
  unit.message = QStringLiteral("a message, with \"quotes\" and a comma");
  unit.spec_ref = QStringLiteral("H.265 7.3.2.2.1");
  unit.location.kind = DiagnosticLocation::Kind::UnitBits;
  unit.location.unit_index = 4;
  unit.location.bit_offset = 102;
  unit.location.bit_length = 3;
  DiagnosticEntry box;
  box.severity = DiagSeverity::Warning;
  box.code = QStringLiteral("CNT-2007");
  box.message = QStringLiteral("stco beyond EOF");
  box.location.kind = DiagnosticLocation::Kind::Box;
  box.location.box_path = QStringLiteral("moov/trak[1]/stbl/stco");
  DiagnosticEntry info;
  info.severity = DiagSeverity::Info;
  info.code = QStringLiteral("CNT-0003");
  info.message = QStringLiteral("note");
  info.location.kind = DiagnosticLocation::Kind::FileOffset;
  info.location.file_offset = 0x1f4;
  model.setSource(QStringLiteral("f0/index"), {unit, box});
  model.setSource(QStringLiteral("f0/container"), {info});
  REQUIRE(model.rowCount() == 3);

  ExportActions actions;
  CHECK_FALSE(actions.unavailableReason(kDiagnostics).isEmpty());  // no model yet
  actions.setDiagnostics(&model);
  CHECK(actions.unavailableReason(kDiagnostics).isEmpty());
  CHECK(actions.enabledItems().contains(kDiagnostics));
  CHECK(actions.options(kDiagnostics).size() == 2);
  CHECK(actions.defaultOption(kDiagnostics) == QStringLiteral("json"));
  CHECK(actions.defaultFileName(kDiagnostics, QStringLiteral("csv")) == QStringLiteral("ovt_diagnostics.csv"));
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());

  const QString json_path = dir.filePath(QStringLiteral("d.json"));
  QSignalSpy spy(&actions, &ExportActions::finished);
  REQUIRE(actions.run(kDiagnostics, json_path, QStringLiteral("json")));
  REQUIRE(spy.size() == 1);
  INFO(spy.at(0).at(3).toString().toStdString());
  REQUIRE(spy.at(0).at(2).toBool());
  const QByteArray json = read_file(json_path);
  ovt_Buffer fb{nullptr, 0};
  REQUIRE(ovt_json_to_fb(json.constData(), "DiagnosticList", &fb) == OVT_OK);
  flatbuffers::Verifier verifier(fb.data, fb.size);
  REQUIRE(verifier.VerifyBuffer<ovt::fb::DiagnosticList>(nullptr));
  const auto* list = flatbuffers::GetRoot<ovt::fb::DiagnosticList>(fb.data);
  REQUIRE(list->diagnostics() != nullptr);
  REQUIRE(list->diagnostics()->size() == 3);
  for (int row = 0; row < model.rowCount(); ++row) {
    const DiagnosticEntry& want = model.entry(row);
    const ovt::fb::Diagnostic* got = list->diagnostics()->Get(static_cast<flatbuffers::uoffset_t>(row));
    CHECK(QString::fromStdString(got->code()->str()) == want.code);
    CHECK(QString::fromStdString(got->message()->str()) == want.message);
    CHECK(static_cast<int>(got->severity()) == static_cast<int>(want.severity));
  }
  const ovt::fb::Diagnostic* first = list->diagnostics()->Get(0);
  REQUIRE(first->span() != nullptr);
  CHECK(first->span()->bit_offset() == 102);
  CHECK(first->span()->bit_length() == 3);
  CHECK(list->diagnostics()->Get(1)->span() == nullptr);  // a box path is not a BitSpan
  REQUIRE(list->diagnostics()->Get(2)->span() != nullptr);
  CHECK(list->diagnostics()->Get(2)->span()->bit_offset() == 0x1f4U * 8U);
  ovt_buffer_free(&fb);

  // CSV: RFC 4180, a header and one row per diagnostic.
  const QString csv_path = dir.filePath(QStringLiteral("d.csv"));
  REQUIRE(actions.run(kDiagnostics, csv_path, QStringLiteral("csv")));
  REQUIRE(spy.size() == 2);
  REQUIRE(spy.at(1).at(2).toBool());
  const QList<QByteArray> lines = read_file(csv_path).split('\n');
  REQUIRE(lines.size() == 5);  // header, three rows, the empty tail after the final newline
  CHECK(lines.at(0) == "severity,code,message,spec_ref,bit_offset,bit_length");
  CHECK(lines.at(1) == "Error,SYN-H265-0007,\"a message, with \"\"quotes\"\" and a comma\",H.265 7.3.2.2.1,102,3");
  CHECK(lines.at(2) == "Warning,CNT-2007,stco beyond EOF,,,");
  CHECK(lines.at(3).startsWith("Info,CNT-0003,note,,4000,0"));

  // An unknown variant starts nothing, and an empty model has nothing to export.
  CHECK_FALSE(actions.run(kDiagnostics, dir.filePath(QStringLiteral("x")), QStringLiteral("xml")));
  model.clear();
  CHECK_FALSE(actions.unavailableReason(kDiagnostics).isEmpty());
  CHECK_FALSE(actions.enabledItems().contains(kDiagnostics));
}
