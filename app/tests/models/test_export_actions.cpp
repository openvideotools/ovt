// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of ExportActions (WI-2.488; chapter 11 §11.2.3 File ▸ Export) over a stub of the ovt_* calls and, for the unit
// bytes and the syntax JSON, the real core on a checked-in H.264 stream (ovt_stream_extract in the framing `ovt extract
// --units <n>` uses). WI-2.488b: Plane as PGM/Y4M over the host stand-in (the core call itself is tested in
// picture/test_picture_decode_feed.cpp and core/tests/api/test_picture_export.cpp). AT2 (as ruled on #1238): Statistics
// CSV is byte-identical to the panel's own Export CSV. AT1 (the HDR PNG carries cICP) renders through the Picture host:
// app/tests/picture/test_picture_host.cpp.

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QVariantMap>

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "export_actions.h"
#include "flatbuffers/flatbuffers.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stats_aggregator.h"
#include "models/stream_index_adapter.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/syntax.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "platform/file_mode.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "synthetic_index.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::ExportActions;
using ovt::app::JobsModel;
using ovt::app::SelectionModel;
using ovt::app::StreamIndexAdapter;
using ovt::app::StreamSession;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

const QString kFramePng = QStringLiteral("file.export.framePng");
const QString kPlane = QStringLiteral("file.export.plane");
const QString kStatisticsCsv = QStringLiteral("file.export.statisticsCsv");
const QString kMetrics = QStringLiteral("file.export.metrics");
const QString kSyntaxJson = QStringLiteral("file.export.syntaxJson");
const QString kContainerJson = QStringLiteral("file.export.containerJson");
const QString kUnitBytes = QStringLiteral("file.export.unitBytes");

template <typename T, typename Pack>
Bytes finish(const T& object, Pack pack) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(pack(fbb, &object));
  const std::span<const std::uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

Bytes syntax_node(const std::string& name) {
  ovt::fb::SyntaxNodeT node;
  node.name = name;
  node.descriptor = "u(1)";
  auto child = std::make_unique<ovt::fb::SyntaxNodeT>();
  child->name = "forbidden_zero_bit";
  child->descriptor = "f(1)";
  node.children.push_back(std::move(child));
  return finish(node, [](auto& fbb, const auto* o) { return ovt::fb::SyntaxNode::Pack(fbb, o); });
}

Bytes make_container_tree() {
  ovt::fb::ContainerTreeT tree;
  tree.format = "annexb";
  return finish(tree, [](auto& fbb, const auto* o) { return ovt::fb::ContainerTree::Pack(fbb, o); });
}

// ovt_fb_to_json(pretty) of a buffer: what the JSON exports must write.
QByteArray fb_json(const Bytes& bytes, const char* root) {
  ovt_Buffer text{nullptr, 0};
  REQUIRE(ovt_fb_to_json(bytes.data(), bytes.size(), root, 1, &text) == OVT_OK);
  QByteArray out(reinterpret_cast<const char*>(text.data),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                 static_cast<qsizetype>(text.size));
  ovt_buffer_free(&text);
  return out;
}

QByteArray read_file(const QString& path) {
  QFile f(path);
  REQUIRE(f.open(QIODevice::ReadOnly));
  return f.readAll();
}

QByteArray as_bytes(const Bytes& b) {
  return {reinterpret_cast<const char*>(b.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
          static_cast<qsizetype>(b.size())};
}

class FakeCore final : public ovt::app::StreamCoreApi {
 public:
  std::uint8_t codec = 1;  // H.264
  ovt_status extract_status = OVT_OK;
  std::vector<std::uint32_t> extracted_units;
  std::string extracted_format;
  std::uint32_t syntax_unit = 0xFFFFFFFFU;
  std::atomic<bool> hold{false};  // extract() waits while set (an export still running)

  ovt_status file_open(const QString& /*path*/, ovt_File** out) override {
    *out = reinterpret_cast<ovt_File*>(tokens_.data());  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  ovt_status container_open(ovt_File* /*file*/, ovt_Container** out) override {
    *out = reinterpret_cast<ovt_Container*>(&tokens_[1]);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  int track_count(ovt_Container* /*container*/) override { return 0; }
  ovt_status track_info(ovt_Container* /*container*/, int /*track*/, Bytes& /*out*/) override {
    return OVT_E_UNSUPPORTED;
  }
  ovt_status stream_open(ovt_Container* /*container*/, int /*track*/, ovt_Stream** out) override {
    *out = reinterpret_cast<ovt_Stream*>(&tokens_[2]);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  std::uint8_t stream_codec(ovt_Stream* /*stream*/) override { return codec; }
  ovt_status build_index(ovt_Stream* /*stream*/, ovt_Job* /*job*/, Bytes& out) override {
    out = ovt::app::testing::build_index(ovt::app::testing::gop60(10, 1), 1, 25);
    return OVT_OK;
  }
  ovt_status analysis_open(ovt_Stream* /*stream*/, ovt_Analysis** /*out*/) override { return OVT_E_UNSUPPORTED; }
  std::unique_ptr<ovt::app::FrameAnalyzer> make_analyzer(ovt_Analysis* /*analysis*/) override { return nullptr; }
  void analysis_close(ovt_Analysis* /*analysis*/) override {}
  ovt_status unit_syntax(ovt_Stream* /*stream*/, std::uint32_t unit, Bytes& out) override {
    syntax_unit = unit;
    out = syntax_node("nal_unit_header");
    return OVT_OK;
  }
  ovt_status extract(ovt_Stream* /*stream*/, const std::vector<std::uint32_t>& units, const char* to_format,
                     Bytes& out) override {
    while (hold) {
      std::this_thread::sleep_for(1ms);
    }
    extracted_units = units;
    extracted_format = to_format;
    if (extract_status != OVT_OK) {
      return extract_status;
    }
    out = {0, 0, 0, 1, 0x65, 0x88, static_cast<std::uint8_t>(units.front())};
    return OVT_OK;
  }
  ovt_status container_tree(ovt_Container* /*container*/, Bytes& out) override {
    out = container_tree_bytes;
    return OVT_OK;
  }
  void stream_close(ovt_Stream* /*stream*/) override {}
  void container_close(ovt_Container* /*container*/) override {}
  void file_close(ovt_File* /*file*/) override {}
  QString last_error() override {
    return extract_status != OVT_OK ? QStringLiteral("IDX-0001: no such unit") : QString();
  }

  Bytes container_tree_bytes = make_container_tree();

 private:
  std::array<int, 3> tokens_{};
};

struct Fixture {
  std::shared_ptr<FakeCore> core;
  JobsModel jobs{2};
  StreamSession session;
  SelectionModel selection;
  ExportActions actions;
  QTemporaryDir dir;

  explicit Fixture(std::shared_ptr<FakeCore> c = std::make_shared<FakeCore>(),
                   const QString& path = QStringLiteral("/clips/clip.264"))
      : core(c), session(QStringLiteral("f0"), path, 0, &jobs, std::move(c)) {
    ovt::app::testing::qt_app();
    REQUIRE(dir.isValid());
    session.open();
    REQUIRE(spin_until([&] { return session.state() != StreamSession::State::Indexing; }, 5s));
    REQUIRE(session.state() == StreamSession::State::Ready);
    selection.setIndex(std::make_shared<StreamIndexAdapter>(session.index()));
    actions.bind(nullptr, &selection);
    actions.setFixedSession(&session);
  }

  // Runs `id` into `name` in the temporary directory and waits for finished(); returns {ok, message}.
  std::pair<bool, QString> run(const QString& id, const QString& name, bool replace = false) {
    QSignalSpy spy(&actions, &ExportActions::finished);
    REQUIRE(actions.run(id, dir.filePath(name), QString(), replace));
    REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 5s));
    const QList<QVariant> args = spy.takeFirst();
    CHECK(args.at(0).toString() == id);
    CHECK(args.at(1).toString() == dir.filePath(name));
    CHECK_FALSE(actions.busy());
    return {args.at(2).toBool(), args.at(3).toString()};
  }
};

// A stand-in for the Picture panel's PictureHost: the properties and the request/signal pair ExportActions uses.
class FakePictureHost : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool hasPicture MEMBER has_picture NOTIFY pictureChanged)
  Q_PROPERTY(int pictureTransfer MEMBER transfer NOTIFY pictureChanged)

 public:
  bool has_picture = true;
  int transfer = 16;  // PQ
  QString last_path;
  int last_kind = -1;
  quint64 next = 7;

  Q_INVOKABLE quint64 requestPngExport(const QString& path, int kind) {
    last_path = path;
    last_kind = kind;
    return next;
  }
  // PictureHost::exportPlane: records the call and writes a stand-in file (ExportActions renames it over the target).
  int last_plane = -9;
  QString last_format;
  QString last_plane_path;
  QString plane_error;
  Q_INVOKABLE QString exportPlane(int plane, const QString& format, const QString& path) {
    last_plane = plane;
    last_format = format;
    last_plane_path = path;
    if (!plane_error.isEmpty()) {
      return plane_error;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
      return f.errorString();
    }
    f.write(format == QStringLiteral("pgm") ? "P5\n1 1\n255\n\x40"
                                            : "YUV4MPEG2 W1 H1 F25:1 Ip A0:0 Cmono\nFRAME\n\x40");
    return {};
  }
  // PictureHost::cancelPngExport: records the call; `cancel_result` false stands for a request already written.
  QList<quint64> cancelled;
  bool cancel_result = true;
  Q_INVOKABLE bool cancelPngExport(quint64 id) {
    cancelled.append(id);
    return cancel_result;
  }
  void finish(bool ok, const QString& error) { Q_EMIT pngExported(next, ok, error); }

 Q_SIGNALS:
  void pictureChanged();
  // NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name): moc's definition names them _t1.._t3
  void pngExported(quint64 id, bool ok, const QString& error);
};

}  // namespace

TEST_CASE("ExportActions: the §11.2.3 items; Metrics stays disabled with a reason", "[fast][gui][export]") {
  ovt::app::testing::qt_app();
  ExportActions actions;
  CHECK(actions.items() ==
        QStringList({kFramePng, kPlane, kStatisticsCsv, kMetrics, kSyntaxJson, kContainerJson, kUnitBytes}));
  CHECK(actions.title(kFramePng) == QStringLiteral("Frame as PNG (SDR/HDR)…"));
  CHECK(actions.title(kUnitBytes) == QStringLiteral("Selected Unit bytes…"));
  CHECK(actions.enabledItems().isEmpty());  // no file, no panels
  for (const QString& id : actions.items()) {
    INFO(id.toStdString());
    CHECK_FALSE(actions.unavailableReason(id).isEmpty());
    CHECK_FALSE(actions.run(id, QStringLiteral("/tmp/never-written"), QString()));
  }
  CHECK(actions.unavailableReason(kPlane) == QStringLiteral("No Picture panel."));
  CHECK(actions.unavailableReason(kMetrics).contains(QStringLiteral("Metrics")));
  CHECK(actions.unavailableReason(kFramePng) == QStringLiteral("No Picture panel."));
}

TEST_CASE("ExportActions: Plane as PGM/Y4M runs ovt_picture_export_plane through the Picture host (WI-2.488b)",
          "[fast][gui][export]") {
  Fixture f;
  FakePictureHost host;
  f.actions.setPictureHost(&host);
  f.selection.selectFrame(5, 4, QStringLiteral("timeline"));
  REQUIRE(f.actions.enabledItems().contains(kPlane));
  CHECK(f.actions.title(kPlane) == QStringLiteral("Plane as PGM/Y4M…"));
  CHECK(f.actions.defaultOption(kPlane) == QStringLiteral("pgm:0"));
  const QVariantList options = f.actions.options(kPlane);
  REQUIRE(options.size() == 4);
  CHECK(options.at(0).toMap().value(QStringLiteral("value")) == QStringLiteral("pgm:0"));
  CHECK(options.at(3).toMap().value(QStringLiteral("value")) == QStringLiteral("y4m"));
  const int display = f.selection.frame_display_index();
  CHECK(f.actions.defaultFileName(kPlane, QStringLiteral("pgm:0")) == QStringLiteral("clip_5_%1_Y.pgm").arg(display));
  CHECK(f.actions.defaultFileName(kPlane, QStringLiteral("pgm:2")) == QStringLiteral("clip_5_%1_V.pgm").arg(display));
  CHECK(f.actions.defaultFileName(kPlane, QStringLiteral("y4m")) == QStringLiteral("clip_5_%1.y4m").arg(display));
  CHECK(f.actions.hdrNote(kPlane).isEmpty());  // the plane export keeps the code values: no tone-mapping note

  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  const QString u_path = f.dir.filePath(QStringLiteral("u.pgm"));
  REQUIRE(f.actions.run(kPlane, u_path, QStringLiteral("pgm:1")));
  REQUIRE(spy.size() == 1);
  CHECK(spy.at(0).at(2).toBool());
  CHECK(host.last_plane == 1);
  CHECK(host.last_format == QStringLiteral("pgm"));
  // The host wrote a sibling temporary file that now stands at the target, with the usual permissions.
  CHECK(host.last_plane_path != u_path);
  CHECK(host.last_plane_path.startsWith(u_path));
  CHECK_FALSE(QFile::exists(host.last_plane_path));
  CHECK(read_file(u_path).startsWith("P5\n"));
  CHECK(QFile::permissions(u_path).testFlag(QFileDevice::ReadGroup));

  const QString y4m_path = f.dir.filePath(QStringLiteral("f.y4m"));
  REQUIRE(f.actions.run(kPlane, y4m_path, QStringLiteral("y4m")));
  REQUIRE(spy.size() == 2);
  CHECK(spy.at(1).at(2).toBool());
  CHECK(host.last_plane == -1);
  CHECK(host.last_format == QStringLiteral("y4m"));
  CHECK(read_file(y4m_path).startsWith("YUV4MPEG2 "));

  // The core's error reaches finished() and no file appears.
  host.plane_error = QStringLiteral("plane 2 is not present in a 4:0:0 picture");
  const QString v_path = f.dir.filePath(QStringLiteral("v.pgm"));
  REQUIRE(f.actions.run(kPlane, v_path, QStringLiteral("pgm:2")));
  REQUIRE(spy.size() == 3);
  CHECK_FALSE(spy.at(2).at(2).toBool());
  CHECK(spy.at(2).at(3).toString() == host.plane_error);
  CHECK_FALSE(QFile::exists(v_path));

  // An unknown variant does not start; without a shown picture the item is disabled.
  CHECK_FALSE(f.actions.run(kPlane, f.dir.filePath(QStringLiteral("x.pgm")), QStringLiteral("pgm:3")));
  CHECK(spy.size() == 3);
  host.has_picture = false;
  CHECK(f.actions.unavailableReason(kPlane) == QStringLiteral("No picture is shown."));
  f.actions.setPictureHost(nullptr);
  CHECK(f.actions.unavailableReason(kPlane) == QStringLiteral("No Picture panel."));
}

TEST_CASE("ExportActions: Selected Unit bytes are ovt_stream_extract of the unit in the codec's default framing",
          "[fast][gui][export]") {
  Fixture f;
  CHECK(f.actions.enabledItems() == QStringList({kContainerJson}));  // no unit selected yet
  CHECK(f.actions.unavailableReason(kUnitBytes).contains(QStringLiteral("Select a unit")));
  f.selection.selectUnit(2, QStringLiteral("units"));
  CHECK(f.actions.enabledItems() == QStringList({kSyntaxJson, kContainerJson, kUnitBytes}));
  CHECK(f.actions.defaultFileName(kUnitBytes, QString()) == QStringLiteral("clip_unit2.h264"));

  const auto [ok, message] = f.run(kUnitBytes, QStringLiteral("u.h264"));
  CHECK(ok);
  CHECK(message.isEmpty());
  CHECK(f.core->extracted_units == std::vector<std::uint32_t>{2});
  CHECK(f.core->extracted_format == "annexb");
  CHECK(read_file(f.dir.filePath(QStringLiteral("u.h264"))) == as_bytes({0, 0, 0, 1, 0x65, 0x88, 2}));
}

TEST_CASE("ExportActions: AV1 units are written as OBUs", "[fast][gui][export]") {
  auto core = std::make_shared<FakeCore>();
  core->codec = 3;  // AV1
  Fixture f(core, QStringLiteral("/clips/clip.ivf"));
  f.selection.selectUnit(1, QStringLiteral("units"));
  CHECK(f.actions.defaultFileName(kUnitBytes, QString()) == QStringLiteral("clip_unit1.obu"));
  CHECK(f.run(kUnitBytes, QStringLiteral("u.obu")).first);
  CHECK(f.core->extracted_format == "obu");
}

TEST_CASE("ExportActions: a failed extract reports the core error and writes nothing", "[fast][gui][export]") {
  auto core = std::make_shared<FakeCore>();
  core->extract_status = OVT_E_INVALID_ARG;
  Fixture f(core);
  f.selection.selectUnit(2, QStringLiteral("units"));
  const auto [ok, message] = f.run(kUnitBytes, QStringLiteral("u.h264"));
  CHECK_FALSE(ok);
  CHECK(message == QStringLiteral("IDX-0001: no such unit"));
  CHECK_FALSE(QFile::exists(f.dir.filePath(QStringLiteral("u.h264"))));
}

TEST_CASE("ExportActions: an existing file is replaced only when asked", "[fast][gui][export]") {
  Fixture f;
  const QString path = f.dir.filePath(QStringLiteral("c.json"));
  {
    QFile old(path);
    REQUIRE(old.open(QIODevice::WriteOnly));
    REQUIRE(old.write("keep") == 4);
  }
  CHECK(f.actions.exists(path));
  CHECK_FALSE(f.actions.exists(f.dir.filePath(QStringLiteral("none.json"))));
  CHECK_FALSE(f.actions.run(kContainerJson, path, QString()));  // replace = false
  CHECK_FALSE(f.actions.busy());
  CHECK(read_file(path) == "keep");
  CHECK(f.run(kContainerJson, QStringLiteral("c.json"), true).first);
  CHECK(read_file(path) == fb_json(make_container_tree(), "ContainerTree"));
}

TEST_CASE("ExportActions: closing the file mid-export finishes the export with an error", "[fast][gui][export]") {
  auto core = std::make_shared<FakeCore>();
  Fixture f(core);
  f.session.setCancelWait(20ms);  // closed() comes at once or, if the held job outlives the wait, once it returns
  f.selection.selectUnit(2, QStringLiteral("units"));
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  core->hold = true;
  REQUIRE(f.actions.run(kUnitBytes, f.dir.filePath(QStringLiteral("u.h264")), QString()));
  CHECK(f.actions.busy());
  f.session.close();
  core->hold = false;
  REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 5s));
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(spy.at(0).at(3).toString().contains(QStringLiteral("closed")));
  CHECK_FALSE(f.actions.busy());
  CHECK_FALSE(QFile::exists(f.dir.filePath(QStringLiteral("u.h264"))));
}

TEST_CASE("ExportActions: deleting the session mid-export finishes the export with an error", "[fast][gui][export]") {
  auto core = std::make_shared<FakeCore>();
  Fixture f(core);
  JobsModel jobs(1);
  auto session =
      std::make_unique<StreamSession>(QStringLiteral("f1"), QStringLiteral("/clips/two.264"), 0, &jobs, core);
  session->open();
  REQUIRE(spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 5s));
  f.actions.setFixedSession(session.get());
  f.selection.selectUnit(2, QStringLiteral("units"));
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  core->hold = true;
  REQUIRE(f.actions.run(kUnitBytes, f.dir.filePath(QStringLiteral("u.h264")), QString()));
  CHECK(f.actions.busy());
  core->hold = false;
  session.reset();  // waits for its job, then goes
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK_FALSE(f.actions.busy());
}

TEST_CASE("ExportActions: Syntax and Container as JSON are ovt_fb_to_json of the core buffers", "[fast][gui][export]") {
  Fixture f;
  f.selection.selectUnit(4, QStringLiteral("syntax"));
  CHECK(f.actions.defaultFileName(kSyntaxJson, QString()) == QStringLiteral("clip_unit4_syntax.json"));
  CHECK(f.actions.defaultFileName(kContainerJson, QString()) == QStringLiteral("clip_container.json"));

  CHECK(f.run(kSyntaxJson, QStringLiteral("s.json")).first);
  CHECK(f.core->syntax_unit == 4);
  const QByteArray syntax = read_file(f.dir.filePath(QStringLiteral("s.json")));
  CHECK(syntax == fb_json(syntax_node("nal_unit_header"), "SyntaxNode"));
  CHECK(syntax.contains("\"forbidden_zero_bit\""));

  CHECK(f.run(kContainerJson, QStringLiteral("c.json")).first);
  CHECK(read_file(f.dir.filePath(QStringLiteral("c.json"))) == fb_json(make_container_tree(), "ContainerTree"));

  f.core->container_tree_bytes = {1, 2, 3};  // does not verify as a ContainerTree
  const auto [ok, message] = f.run(kContainerJson, QStringLiteral("bad.json"));
  CHECK_FALSE(ok);
  CHECK(message.contains(QStringLiteral("ContainerTree")));
  CHECK_FALSE(QFile::exists(f.dir.filePath(QStringLiteral("bad.json"))));
}

TEST_CASE("ExportActions: a content:// URI is written through its write descriptor with the file's bytes",
          "[fast][gui][export]") {  // WI-A.452c AT1 (host half: the bytes; the SAF provider half runs on a device)
  Fixture f;
  const QString target = f.dir.filePath(QStringLiteral("provider-file.json"));
  QFile existing(target);
  REQUIRE(existing.open(QIODevice::WriteOnly));
  existing.write(QByteArray(4096, 'x'));  // a longer document the user picked: the export must truncate it
  existing.close();
  // The opener is static and its lambdas capture locals: restore the default on every exit.
  struct OpenerGuard {
    ~OpenerGuard() { ExportActions::setContentWriteOpener({}); }
  } const guard;
  QStringList opened;
  ExportActions::setContentWriteOpener([&](const QString& uri) {
    opened << uri;
    return ::open(target.toLocal8Bit().constData(), O_WRONLY | O_TRUNC | O_CLOEXEC);
  });
  const QString uri = QStringLiteral("content://com.example.documents/document/42");
  QSignalSpy spy(&f.actions, &ExportActions::finished);
  REQUIRE(f.actions.run(kContainerJson, uri, QString(), true));
  REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 5s));
  const QList<QVariant> args = spy.takeFirst();
  CHECK(args.at(1).toString() == uri);
  CHECK(args.at(2).toBool());
  CHECK(opened == QStringList({uri}));
  CHECK(read_file(target) == fb_json(make_container_tree(), "ContainerTree"));  // the desktop export's bytes

  // A provider that refuses the descriptor fails the export with a message and writes nothing.
  ExportActions::setContentWriteOpener([](const QString&) { return -1; });
  REQUIRE(f.actions.run(kContainerJson, uri, QString(), true));
  REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 5s));
  const QList<QVariant> failed = spy.takeFirst();
  CHECK_FALSE(failed.at(2).toBool());
  CHECK(failed.at(3).toString().contains(QStringLiteral("for writing")));
}

TEST_CASE("ExportActions: Frame as PNG asks the Picture host for SdrPng8 or HdrPng16 and notes HDR input",
          "[fast][gui][export]") {
  Fixture f;
  FakePictureHost host;
  f.actions.setPictureHost(&host);
  f.selection.selectFrame(5, 4, QStringLiteral("timeline"));
  CHECK(f.actions.enabledItems().contains(kFramePng));
  CHECK(f.actions.defaultOption(kFramePng) == QStringLiteral("sdr"));
  CHECK(f.actions.options(kFramePng).size() == 2);
  // Chapter 10 §10.8: <stream>_<decode_index>_<display_index>_<kind>.png (the selection maps decode 5 to its display
  // index through the index).
  REQUIRE(f.selection.frame_decode_index() == 5);
  const int display = f.selection.frame_display_index();
  CHECK(f.actions.defaultFileName(kFramePng, QStringLiteral("hdr")) ==
        QStringLiteral("clip_5_%1_HdrPng16.png").arg(display));
  CHECK(f.actions.defaultFileName(kFramePng, QStringLiteral("sdr")) ==
        QStringLiteral("clip_5_%1_SdrPng8.png").arg(display));
  // FR-AND-017: an HDR picture gets the note that the SDR PNG is tone-mapped, and the HDR alternative.
  CHECK(f.actions.hdrNote(kFramePng).contains(QStringLiteral("PQ")));
  CHECK(f.actions.hdrNote(kSyntaxJson).isEmpty());

  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("a.png")), QStringLiteral("hdr")));
  CHECK(host.last_kind == 0);  // HdrPng16
  CHECK(f.actions.busy());
  host.finish(true, QString());
  REQUIRE(spy.size() == 1);
  CHECK(spy.at(0).at(2).toBool());
  CHECK_FALSE(f.actions.busy());

  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("b.png")), QStringLiteral("sdr")));
  CHECK(host.last_kind == 1);  // SdrPng8
  host.finish(false, QStringLiteral("export_png: no picture in slot A"));
  REQUIRE(spy.size() == 2);
  CHECK_FALSE(spy.at(1).at(2).toBool());
  CHECK(spy.at(1).at(3).toString() == QStringLiteral("export_png: no picture in slot A"));

  host.transfer = 1;  // BT.709: no note
  CHECK(f.actions.hdrNote(kFramePng).isEmpty());
  host.has_picture = false;
  CHECK_FALSE(f.actions.enabledItems().contains(kFramePng));
  f.actions.setPictureHost(nullptr);
  CHECK(f.actions.unavailableReason(kFramePng) == QStringLiteral("No Picture panel."));
}

TEST_CASE("ExportActions: a Frame as PNG request fails when the host goes, is replaced or never renders",
          "[fast][gui][export]") {
  Fixture f;
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  auto host = std::make_unique<FakePictureHost>();
  f.actions.setPictureHost(host.get());
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("a.png")), QStringLiteral("sdr")));
  CHECK(f.actions.busy());
  host.reset();  // the Picture panel closes
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(spy.at(0).at(3).toString().contains(QStringLiteral("closed")));
  CHECK_FALSE(f.actions.busy());
  CHECK(f.actions.unavailableReason(kFramePng) == QStringLiteral("No Picture panel."));

  FakePictureHost first;
  FakePictureHost second;
  f.actions.setPictureHost(&first);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("b.png")), QStringLiteral("sdr")));
  f.actions.setPictureHost(&second);  // another view takes over
  REQUIRE(spy.size() == 2);
  CHECK(spy.at(1).at(3).toString().contains(QStringLiteral("changed")));
  first.finish(true, QString());  // a late answer from the old host is ignored
  CHECK(spy.size() == 2);
  CHECK_FALSE(f.actions.busy());

  f.actions.setPngTimeout(50);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("c.png")), QStringLiteral("hdr")));
  REQUIRE(spin_until([&] { return spy.size() == 3; }, 5s));  // the window never renders
  CHECK(spy.at(2).at(3).toString().contains(QStringLiteral("not rendered")));
  CHECK_FALSE(f.actions.busy());
  second.finish(true, QString());
  CHECK(spy.size() == 3);
}

// D1 on WI-1.454e: a request ExportActions reports failed is withdrawn from the host first, so the renderer can't write
// it later (test_picture_host.cpp checks the host side with a real renderer). One the host already wrote is not
// reported failed on a timeout: its own report completes it.
TEST_CASE("ExportActions: a failed Frame as PNG request is withdrawn from the Picture host", "[fast][gui][export]") {
  Fixture f;
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  FakePictureHost first;
  FakePictureHost second;
  f.actions.setPictureHost(&first);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("a.png")), QStringLiteral("sdr")));
  f.actions.setPictureHost(&second);  // another view takes over
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(first.cancelled == QList<quint64>{first.next});

  f.actions.setPngTimeout(50);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("b.png")), QStringLiteral("sdr")));
  REQUIRE(spin_until([&] { return spy.size() == 2; }, 5s));
  CHECK(spy.at(1).at(3).toString().contains(QStringLiteral("not rendered")));
  CHECK(second.cancelled == QList<quint64>{second.next});

  second.cancel_result = false;  // the renderer wrote the file just before the timeout
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("c.png")), QStringLiteral("sdr")));
  REQUIRE(spin_until([&] { return second.cancelled.size() == 2; }, 5s));
  CHECK(spy.size() == 2);  // not reported failed
  CHECK(f.actions.busy());
  second.finish(true, QString());  // its report arrives
  REQUIRE(spy.size() == 3);
  CHECK(spy.at(2).at(2).toBool());
  CHECK_FALSE(f.actions.busy());
}

TEST_CASE("ExportActions: a Frame as PNG request fails when its file closes", "[fast][gui][export]") {
  // WI-1.454e: Close File or Close All Files while a frame waits to be exported; the answer of the host comes too late.
  Fixture f;
  FakePictureHost host;
  f.actions.setPictureHost(&host);
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  REQUIRE(f.actions.run(kFramePng, f.dir.filePath(QStringLiteral("a.png")), QStringLiteral("sdr")));
  CHECK(f.actions.busy());
  f.session.close();
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(spy.at(0).at(3).toString().contains(QStringLiteral("closed")));
  CHECK_FALSE(f.actions.busy());
  host.finish(true, QString());  // ignored
  CHECK(spy.size() == 1);
}

TEST_CASE("ExportActions: a Frame as PNG request fails when another file becomes the active one",
          "[fast][gui][export]") {
  // WI-1.454e: the Picture would render the other file's frame next, so the request must not wait for it.
  ovt::app::testing::qt_app();
  QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const auto touch = [&dir](const char* name) {
    const QString path = dir.filePath(QString::fromLatin1(name));
    QFile out(path);
    REQUIRE(out.open(QIODevice::WriteOnly));
    out.write("x");
    return path;
  };
  auto core = std::make_shared<FakeCore>();
  ovt::app::Project project(dir.filePath(QStringLiteral("cfg")));
  JobsModel jobs(2);
  SelectionModel selection;
  ovt::app::StreamSessions sessions(core);
  sessions.bind(&project, &jobs, nullptr, &selection);
  project.openFile(touch("a.264"));
  project.openAs(touch("b.264"), ovt::app::Project::Reference);
  REQUIRE(project.fileCount() == 2);
  const QString a = project.files().at(0).id;
  const QString b = project.files().at(1).id;
  const auto ready = [&](const QString& id) {
    return sessions.session(id) != nullptr && sessions.session(id)->state() == StreamSession::State::Ready;
  };
  REQUIRE(spin_until([&] { return ready(a) && ready(b); }, 5s));
  REQUIRE(sessions.activeSession() == sessions.session(a));

  ExportActions actions;
  actions.bind(&sessions, &selection);
  FakePictureHost host;
  actions.setPictureHost(&host);
  const QSignalSpy spy(&actions, &ExportActions::finished);
  REQUIRE(actions.run(kFramePng, dir.filePath(QStringLiteral("a.png")), QStringLiteral("sdr")));
  project.setActiveFile(b);
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(spy.at(0).at(3).toString().contains(QStringLiteral("active")));
  CHECK_FALSE(actions.busy());
  host.finish(true, QString());  // a late answer for a.264's frame is ignored
  CHECK(spy.size() == 1);

  // The active file stays: the request is answered by the host as before.
  REQUIRE(actions.run(kFramePng, dir.filePath(QStringLiteral("b.png")), QStringLiteral("sdr")));
  host.finish(true, QString());
  REQUIRE(spy.size() == 2);
  CHECK(spy.at(1).at(2).toBool());

  // Close All Files fails what is pending, and nothing is written.
  REQUIRE(actions.run(kFramePng, dir.filePath(QStringLiteral("c.png")), QStringLiteral("sdr")));
  project.closeAll();
  REQUIRE(spy.size() == 3);
  CHECK_FALSE(spy.at(2).at(2).toBool());
  CHECK(spy.at(2).at(3).toString().contains(QStringLiteral("closed")));
  CHECK_FALSE(actions.busy());
  CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("c.png"))));
}

namespace {

// Delivers a FrameAnalysis of an 8 x 8 cell grid with a FrameInfo.
class GridAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  ovt_status analyse(int decode_index, ovt_Job* /*job*/, Bytes& out) override {
    ovt::fb::FrameAnalysisT fa;
    fa.schema_version = 1;
    fa.frame = std::make_unique<ovt::fb::FrameInfoT>();
    fa.frame->id = std::make_unique<ovt::fb::FrameId>(decode_index, decode_index);
    fa.frame->shown = true;
    fa.frame->coded_size = std::make_unique<ovt::fb::Rect>(0, 0, 32, 32);
    fa.grid = std::make_unique<ovt::fb::CellGridT>();
    fa.grid->cells_w = 8;
    fa.grid->cells_h = 8;
    fa.grid->pred.assign(64, 2);
    fa.grid->qp.assign(64, static_cast<std::int16_t>(20 + decode_index));
    out = finish(fa, [](auto& fbb, const auto* o) { return ovt::fb::FrameAnalysis::Pack(fbb, o); });
    return OVT_OK;
  }
};

}  // namespace

TEST_CASE("ExportActions: AT2 Statistics CSV is byte-identical to the panel's own Export CSV", "[fast][gui][export]") {
  // AT2 as amended by #1238 (the panel-table / `ovt stats` comparison is WI-2.524's).
  Fixture f;
  GridAnalyzer analyzer;
  ovt::app::FrameAnalysisStore store(&f.jobs, &analyzer);
  for (const int i : {0, 1, 2}) {
    ovt::app::FrameId id;
    id.decode_index = i;
    id.display_index = i;
    store.request(id, true);
    REQUIRE(spin_until([&] { return store.contains(id); }, 3s));
  }
  ovt::app::StatisticsModel model;
  CHECK(f.actions.unavailableReason(kStatisticsCsv).contains(QStringLiteral("Statistics panel")));
  f.actions.setStatistics(&model);
  CHECK_FALSE(f.actions.enabledItems().contains(kStatisticsCsv));  // no analysis store yet
  model.setStore(&store);
  model.setIndex(f.session.index());
  model.setScope(ovt::app::StatisticsModel::Range);
  model.setRangeFirst(0);
  model.setRangeLast(2);
  CHECK(f.actions.enabledItems().contains(kStatisticsCsv));
  CHECK(f.actions.defaultFileName(kStatisticsCsv, QString()) == QStringLiteral("clip_statistics.csv"));

  const QString panel = f.dir.filePath(QStringLiteral("panel.csv"));
  REQUIRE(model.exportCsv(panel));  // the panel's Export CSV button
  const auto [ok, message] = f.run(kStatisticsCsv, QStringLiteral("menu.csv"));
  CHECK(ok);
  CHECK(message.isEmpty());
  const QByteArray menu = read_file(f.dir.filePath(QStringLiteral("menu.csv")));
  CHECK(QFile::permissions(f.dir.filePath(QStringLiteral("menu.csv"))) == ovt::app::new_file_permissions());
  CHECK(menu == read_file(panel));
  // The panel writes the §12.2.20 statistics CSV now (WI-2.524a); the YUView bytes check
  // moved to test_stats_aggregator.cpp, against the core writer.
  CHECK(menu.startsWith("histogram,bin,count,area_pct\n"));

  // A directory that cannot be written: a write error, not "nothing to export", and no stray part file.
  const QString missing = f.dir.filePath(QStringLiteral("no/such/dir/menu.csv"));
  const QSignalSpy spy(&f.actions, &ExportActions::finished);
  REQUIRE(f.actions.run(kStatisticsCsv, missing, QString()));
  REQUIRE(spy.size() == 1);
  CHECK_FALSE(spy.at(0).at(2).toBool());
  CHECK(spy.at(0).at(3).toString().startsWith(QStringLiteral("Cannot write")));
  // An empty scope: nothing to export; the existing file stays as it was.
  model.setRangeLast(9);
  model.setRangeFirst(9);
  REQUIRE(f.actions.run(kStatisticsCsv, f.dir.filePath(QStringLiteral("menu.csv")), QString(), true));
  REQUIRE(spy.size() == 2);
  CHECK(spy.at(1).at(3).toString().contains(QStringLiteral("Nothing to export")));
  CHECK(read_file(f.dir.filePath(QStringLiteral("menu.csv"))) == read_file(panel));
}

TEST_CASE("ExportActions: real core, the unit bytes equal ovt_stream_extract and the syntax its unit tree",
          "[fast][gui][export]") {
  const QString clip = QStringLiteral(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264.264");
  ovt::app::testing::qt_app();
  JobsModel jobs(2);
  StreamSession session(QStringLiteral("f0"), clip, 0, &jobs, ovt::app::coreStreamApi());
  session.open();
  REQUIRE(spin_until([&] { return session.state() != StreamSession::State::Indexing; }, 10s));
  REQUIRE(session.state() == StreamSession::State::Ready);
  SelectionModel selection;
  selection.setIndex(std::make_shared<StreamIndexAdapter>(session.index()));
  ExportActions actions;
  actions.bind(nullptr, &selection);
  actions.setFixedSession(&session);
  selection.selectUnit(1, QStringLiteral("units"));
  REQUIRE(selection.unit_index() == 1);
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());

  // The reference: the calls `ovt extract --units 1` (default framing annexb for H.264) and the Syntax panel make.
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  REQUIRE(ovt_file_open(clip.toUtf8().constData(), &file) == OVT_OK);
  REQUIRE(ovt_container_open(file, &container) == OVT_OK);
  REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
  ovt_Buffer index{nullptr, 0};
  REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
  ovt_buffer_free(&index);
  const std::array<std::uint32_t, 1> units{1};
  ovt_Buffer extracted{nullptr, 0};
  REQUIRE(ovt_stream_extract(stream, units.data(), units.size(), "annexb", &extracted) == OVT_OK);
  const Bytes expected_unit(extracted.data, extracted.data + extracted.size);  // NOLINT(*-pointer-arithmetic)
  ovt_buffer_free(&extracted);
  ovt_Buffer tree{nullptr, 0};
  REQUIRE(ovt_stream_unit_syntax(stream, 1, &tree) == OVT_OK);
  const Bytes expected_tree(tree.data, tree.data + tree.size);  // NOLINT(*-pointer-arithmetic)
  ovt_buffer_free(&tree);
  ovt_stream_close(stream);
  ovt_container_close(container);
  ovt_file_close(file);
  REQUIRE_FALSE(expected_unit.empty());
  REQUIRE_FALSE(expected_tree.empty());

  for (const auto& [id, name] :
       {std::pair{kUnitBytes, QStringLiteral("u.h264")}, std::pair{kSyntaxJson, QStringLiteral("s.json")}}) {
    QSignalSpy spy(&actions, &ExportActions::finished);
    REQUIRE(actions.run(id, dir.filePath(name), QString()));
    REQUIRE(spin_until([&] { return !spy.isEmpty(); }, 10s));
    INFO(spy.at(0).at(3).toString().toStdString());
    CHECK(spy.at(0).at(2).toBool());
  }
  CHECK(read_file(dir.filePath(QStringLiteral("u.h264"))) == as_bytes(expected_unit));
  CHECK(read_file(dir.filePath(QStringLiteral("s.json"))) == fb_json(expected_tree, "SyntaxNode"));
  session.close();
  REQUIRE(spin_until([&] { return session.state() == StreamSession::State::Closed; }, 5s));
}

#if defined(__unix__) || defined(__APPLE__)
TEST_CASE("ExportActions: an export gets the mode of a new file under the umask", "[fast][gui][export]") {
  // main()'s capture_umask() keeps the startup mask (the fallback off Linux).
  const mode_t saved = ovt::app::detail::startup_umask();
  const mode_t before = ::umask(027);
  ovt::app::capture_umask();
  ::umask(before);
  CHECK(ovt::app::detail::startup_umask() == 027);
  ovt::app::detail::startup_umask() = saved;

  const QFileDevice::Permissions p = ovt::app::new_file_permissions(027);  // not the process's cached mask
  CHECK(p.testFlag(QFileDevice::ReadOwner));
  CHECK(p.testFlag(QFileDevice::WriteOwner));
  CHECK(p.testFlag(QFileDevice::ReadGroup));
  CHECK_FALSE(p.testFlag(QFileDevice::WriteGroup));
  CHECK_FALSE(p.testFlag(QFileDevice::ReadOther));
  CHECK_FALSE(p.testFlag(QFileDevice::WriteOther));
  CHECK_FALSE(p.testFlag(QFileDevice::ExeOwner));
}
#endif

#include "test_export_actions.moc"
