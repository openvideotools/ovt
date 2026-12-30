// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the HDR panel models (WI-1.462; chapter 11 §11.3.14, §11.3.15): the Metadata rows and provenance from an
// HdrMetadata FlatBuffer, the ⚠ row of the core's CNT-5001 (AT1, model half), the Dolby label, and the
// DisplayCaps table and status text of an SDR display (AT2, model half). The QML half is
// app/tests/qml/tst_HdrMetadataModel.qml. The "(#1262)" cases open real files through the app's session setup and are
// the real-file run of AT1 that #682 deferred.

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVariantMap>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "models/analysis_host.h"
#include "models/hdr_metadata_model.h"
#include "models/jobs_model.h"
#include "models/qt_test_app.h"
#include "models/selection_model.h"
#include "ovt/color.h"
#include "ovt_container_generated.h"
#include "project.h"
#include "stream_session.h"

using ovt::app::DisplayCapsInfo;
using ovt::app::DisplayCapsModel;
using ovt::app::HdrMetadataModel;

namespace {

// syn_h265_main10_pq_hdr_mismatch (chapter 14 §14.x row 23): `colr` nclc 1/1/1 (BT.709) wins for the colour fields,
// the SPS VUI says BT.2020/PQ, MDCV and CLL come from SEI, and the core attached CNT-5001.
QByteArray mismatch_buffer() {
  flatbuffers::FlatBufferBuilder b;
  ovt_ColorDescription c{};
  c.struct_size = sizeof c;
  c.primaries = 1;
  c.transfer = 1;
  c.matrix = 1;
  c.mdcv_primaries[0][0] = 34000;  // R
  c.mdcv_primaries[0][1] = 16000;
  c.mdcv_primaries[1][0] = 13250;  // G
  c.mdcv_primaries[1][1] = 34500;
  c.mdcv_primaries[2][0] = 7500;  // B
  c.mdcv_primaries[2][1] = 3000;
  c.mdcv_white_point[0] = 15635;
  c.mdcv_white_point[1] = 16450;
  c.mdcv_max_luminance = 10000000;
  c.mdcv_min_luminance = 1;
  c.max_cll = 1000;
  c.max_fall = 400;
  std::vector<std::uint8_t> bytes(sizeof c);
  std::memcpy(bytes.data(), &c, sizeof c);
  const auto color = b.CreateVector(bytes);
  const std::vector<flatbuffers::Offset<ovt::fb::HdrSignal>> signal_list{
      ovt::fb::CreateHdrSignalDirect(b, "colr", 1234, -1, -1, true, "nclc 1/1/1"),
      ovt::fb::CreateHdrSignalDirect(b, "sps_vui", -1, 0, 1, true, "BT.2020 / PQ / BT.2020-NCL"),
      ovt::fb::CreateHdrSignalDirect(b, "sei_137", -1, 0, 3, true, "MDCV"),
      ovt::fb::CreateHdrSignalDirect(b, "sei_144", -1, 0, 4, true, "CLL 1000/400"),
      ovt::fb::CreateHdrSignalDirect(b, "mdcv", -1, -1, -1, false, ""),
  };
  const auto sig = b.CreateVector(signal_list);
  const std::vector<flatbuffers::Offset<ovt::fb::Diagnostic>> diags{ovt::fb::CreateDiagnosticDirect(
      b, ovt::fb::Severity::Warning, "CNT-5001",
      "colr nclx 1/1/1 differs from SPS VUI 9/16/9 (decoders use the bitstream value)")};
  const auto dv = b.CreateVector(diags);
  ovt::fb::HdrMetadataBuilder m(b);
  m.add_track_id(1);
  m.add_kind(ovt::fb::HdrKind::HDR10);
  m.add_color(color);
  m.add_signals(sig);
  m.add_box_vs_bitstream_mismatch(true);
  m.add_diagnostics(dv);
  b.Finish(m.Finish());
  return {reinterpret_cast<const char*>(b.GetBufferPointer()),  // NOLINT(*-reinterpret-cast)
          static_cast<qsizetype>(b.GetSize())};
}

}  // namespace

TEST_CASE("HDR metadata rows carry value, provenance and the core's CNT-5001", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMetadataModel model;
  const QSignalSpy changed(&model, &HdrMetadataModel::metadataChanged);
  REQUIRE(model.setHdrMetadata(mismatch_buffer()));
  CHECK(changed.count() == 1);
  CHECK(model.has_metadata());
  CHECK(model.kind_text() == QStringLiteral("HDR10"));
  CHECK(model.declared_max_cll() == 1000);
  CHECK(model.declared_max_fall() == 400);

  // AT1 (model half): the ⚠ row with the core's diagnostic, verbatim.
  const int diag = model.findCode(QStringLiteral("CNT-5001"));
  REQUIRE(diag >= 0);
  const QVariantMap row = model.row(diag);
  CHECK(row.value(QStringLiteral("warning")).toBool());
  CHECK(row.value(QStringLiteral("item")).toString() == QStringLiteral("CNT-5001"));
  CHECK(row.value(QStringLiteral("value")).toString().startsWith(QStringLiteral("colr nclx 1/1/1 differs")));

  // The colour rows show the container's values (boxes win) with the ⚠ and the bitstream's own signal next to them.
  const QVariantMap primaries = model.row(1);
  CHECK(primaries.value(QStringLiteral("item")).toString() == QStringLiteral("Colour primaries"));
  CHECK(primaries.value(QStringLiteral("value")).toString() == QStringLiteral("BT.709 (1)"));
  CHECK(primaries.value(QStringLiteral("provenance")).toString() == QStringLiteral("container colr"));
  CHECK(primaries.value(QStringLiteral("warning")).toBool());
  CHECK(primaries.value(QStringLiteral("code")).toString() == QStringLiteral("CNT-5001"));
  bool bitstream_row = false;
  bool mdcv_row = false;
  bool cll_row = false;
  for (int i = 0; i < model.rowCount(); ++i) {
    const QVariantMap r = model.row(i);
    const QString item = r.value(QStringLiteral("item")).toString();
    if (item == QStringLiteral("Bitstream colour")) {
      bitstream_row = true;
      CHECK(r.value(QStringLiteral("provenance")).toString() == QStringLiteral("SPS VUI #1"));
    } else if (item == QStringLiteral("Mastering luminance")) {
      mdcv_row = true;
      CHECK(r.value(QStringLiteral("value")).toString() == QStringLiteral("0.0001 – 1000 cd/m²"));
      CHECK(r.value(QStringLiteral("provenance")).toString() == QStringLiteral("SEI #3"));
    } else if (item == QStringLiteral("Mastering display primaries")) {
      CHECK(r.value(QStringLiteral("value")).toString() ==
            QStringLiteral("R (0.6800, 0.3200)  G (0.2650, 0.6900)  B (0.1500, 0.0600)"));
    } else if (item == QStringLiteral("MaxCLL")) {
      cll_row = true;
      CHECK(r.value(QStringLiteral("value")).toString() == QStringLiteral("1000 cd/m²"));
      CHECK(r.value(QStringLiteral("provenance")).toString() == QStringLiteral("SEI #4"));
    }
  }
  CHECK(bitstream_row);
  CHECK(mdcv_row);
  CHECK(cll_row);
  CHECK(model.warning_count() >= 4);  // three colour rows, the bitstream row and the diagnostic
}

TEST_CASE("a buffer that does not verify clears the HDR metadata", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMetadataModel model;
  REQUIRE(model.setHdrMetadata(mismatch_buffer()));
  CHECK_FALSE(model.setHdrMetadata(QByteArray("not a flatbuffer")));
  CHECK_FALSE(model.has_metadata());
  CHECK(model.rowCount() == 0);
  CHECK_FALSE(model.setHdrMetadata(QByteArray()));
}

TEST_CASE("SDR content reads SDR (BT.709) and Dolby Vision gets its label", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMetadataModel model;
  REQUIRE(model.setFromJson({{QStringLiteral("kind"), QStringLiteral("SDR")},
                             {QStringLiteral("color"), QVariantMap{{QStringLiteral("primaries"), 1},
                                                                   {QStringLiteral("transfer"), 1},
                                                                   {QStringLiteral("matrix"), 1}}}}));
  CHECK(model.is_sdr());
  CHECK(model.kind_text() == QStringLiteral("SDR (BT.709)"));
  CHECK(model.dolby_label().isEmpty());
  CHECK(model.findCode(QStringLiteral("CNT-5001")) == -1);

  REQUIRE(model.setFromJson(
      {{QStringLiteral("kind"), 5},
       {QStringLiteral("dv_profile"), 8},
       {QStringLiteral("dv_bl_compat_id"), 1},
       {QStringLiteral("dv_level"), 6},
       {QStringLiteral("dv_rpu_present"), true},
       {QStringLiteral("signals"), QVariantList{QVariantMap{{QStringLiteral("source"), QStringLiteral("dvvC")},
                                                            {QStringLiteral("box_offset"), 900},
                                                            {QStringLiteral("present"), true}}}}}));
  CHECK(model.kind_text() == QStringLiteral("Dolby Vision"));
  CHECK(model.dolby_label() == QStringLiteral("Dolby Vision profile 8.1, level 6"));
  bool dv = false;
  for (int i = 0; i < model.rowCount(); ++i) {
    const QVariantMap r = model.row(i);
    if (r.value(QStringLiteral("item")).toString() == QStringLiteral("Dolby Vision")) {
      dv = true;
      CHECK(r.value(QStringLiteral("provenance")).toString() == QStringLiteral("container dvvC"));
    }
  }
  CHECK(dv);
  CHECK_FALSE(model.setFromJson({}));
  CHECK_FALSE(model.has_metadata());
}

TEST_CASE("the status bar label names PQ or HLG with the primaries and MaxCLL, or the Dolby label",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMetadataModel model;
  CHECK(model.status_label().isEmpty());  // no file
  const auto color = [](int primaries, int transfer, int max_cll) {
    return QVariantMap{{QStringLiteral("primaries"), primaries},
                       {QStringLiteral("transfer"), transfer},
                       {QStringLiteral("matrix"), primaries},
                       {QStringLiteral("max_cll"), max_cll}};
  };
  REQUIRE(model.setFromJson(
      {{QStringLiteral("kind"), QStringLiteral("HDR10")}, {QStringLiteral("color"), color(9, 16, 1000)}}));
  CHECK(model.status_label() == QStringLiteral("PQ BT.2020 · MaxCLL 1000"));
  REQUIRE(
      model.setFromJson({{QStringLiteral("kind"), QStringLiteral("HLG")}, {QStringLiteral("color"), color(9, 18, 0)}}));
  CHECK(model.status_label() == QStringLiteral("HLG BT.2020"));
  // The container says BT.709 and the bitstream PQ (CNT-5001): the classification still names the transfer.
  REQUIRE(model.setFromJson(
      {{QStringLiteral("kind"), QStringLiteral("HDR10")}, {QStringLiteral("color"), color(1, 1, 0)}}));
  CHECK(model.status_label() == QStringLiteral("PQ BT.709"));
  REQUIRE(
      model.setFromJson({{QStringLiteral("kind"), QStringLiteral("SDR")}, {QStringLiteral("color"), color(1, 1, 0)}}));
  CHECK(model.status_label().isEmpty());
  REQUIRE(model.setFromJson({{QStringLiteral("kind"), 5},
                             {QStringLiteral("dv_profile"), 8},
                             {QStringLiteral("dv_bl_compat_id"), 1},
                             {QStringLiteral("dv_level"), 6}}));
  CHECK(model.status_label() == QStringLiteral("Dolby Vision profile 8.1, level 6"));
}

TEST_CASE("only CNT-5001 marks the colour rows; an Info CNT-5003 does not", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrMetadataModel model;
  REQUIRE(model.setFromJson(
      {{QStringLiteral("kind"), QStringLiteral("DolbyVision")},
       {QStringLiteral("dv_profile"), 5},
       {QStringLiteral("color"),
        QVariantMap{{QStringLiteral("primaries"), 9}, {QStringLiteral("transfer"), 16}, {QStringLiteral("matrix"), 9}}},
       {QStringLiteral("diagnostics"),
        QVariantList{QVariantMap{{QStringLiteral("severity"), QStringLiteral("Info")},
                                 {QStringLiteral("code"), QStringLiteral("CNT-5003")},
                                 {QStringLiteral("message"), QStringLiteral("mdcv differs from SEI 137")}}}}}));
  for (int i = 0; i < model.rowCount(); ++i) {
    CHECK_FALSE(model.row(i).value(QStringLiteral("warning")).toBool());
  }
  CHECK(model.warning_count() == 0);
  CHECK(model.findCode(QStringLiteral("CNT-5003")) == -1);  // shown, but not as a warning row
  bool shown = false;
  for (int i = 0; i < model.rowCount(); ++i) {
    shown = shown || model.row(i).value(QStringLiteral("item")).toString() == QStringLiteral("CNT-5003");
  }
  CHECK(shown);
}

TEST_CASE("an SDR display: not capable, the reason, SDR status and unknown rows", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  DisplayCapsModel caps;
  DisplayCapsInfo sdr;
  sdr.reason = QStringLiteral("display has no EDR headroom");
  sdr.source = QStringLiteral("NSScreen");
  sdr.primaries_name = QStringLiteral("BT.709");
  sdr.platform_detail = QStringLiteral("macOS 15.5");
  caps.setProber([sdr] { return sdr; });
  caps.probeNow();
  CHECK_FALSE(caps.hdr_capable());
  CHECK(caps.reason() == QStringLiteral("display has no EDR headroom"));
  CHECK(caps.status_text() == QStringLiteral("SDR"));
  REQUIRE(caps.rowCount() == 13);  // one row per §10.4.5 "Panel contents" field
  CHECK(caps.row(1).value(QStringLiteral("value")).toString() == QStringLiteral("no (display has no EDR headroom)"));
  // Luminance unknown: "—" with the reason.
  CHECK(caps.row(6).value(QStringLiteral("unknown")).toBool());
  CHECK(caps.row(6).value(QStringLiteral("value")).toString() == QStringLiteral("— (display has no EDR headroom)"));
  CHECK(caps.reportText().contains(QStringLiteral("Source API: NSScreen")));
}

TEST_CASE("an XDR display: capable, headroom status, PQ pass-through and re-probe", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  DisplayCapsModel caps;
  DisplayCapsInfo xdr;
  xdr.hdr_capable = true;
  xdr.potential_headroom = 16.0F;
  xdr.sdr_white_nits = std::numeric_limits<float>::quiet_NaN();
  xdr.supports_pq = true;
  xdr.supports_scrgb = true;
  xdr.source = QStringLiteral("NSScreen");
  int probes = 0;
  caps.setProber([&probes, xdr] {
    ++probes;
    return xdr;
  });
  const QSignalSpy probing(&caps, &DisplayCapsModel::probingChanged);
  caps.reprobe();
  CHECK(caps.probing());
  REQUIRE(ovt::app::testing::spin_until([&caps] { return !caps.probing(); }, std::chrono::seconds(5)));
  CHECK(probes == 1);
  CHECK(probing.count() == 2);
  CHECK(caps.hdr_capable());
  CHECK(caps.reason().isEmpty());
  CHECK(caps.status_text() == QStringLiteral("HDR headroom 16.0×"));
  CHECK(caps.row(5).value(QStringLiteral("value")).toString() == QStringLiteral("relative"));
  CHECK(caps.row(7).value(QStringLiteral("value")).toString() == QStringLiteral("PQ, scRGB"));
  caps.set_output_encoding(QStringLiteral("Pq10"));
  CHECK(caps.status_text() == QStringLiteral("PQ pass-through"));
  CHECK(caps.row(3).value(QStringLiteral("value")).toString() == QStringLiteral("Pq10"));
}

// ---- #1262: the Metadata tab follows the active file ---------------------------------------------------------------
//
// Nothing in the app fed HdrMetadataModel. These cases go through the app's real session setup (Project, JobsModel and
// StreamSessions over the core, bound as Main.qml binds them), with the in-tree fixtures of
// core/tests/data/hdr/make_hdr_fixtures.sh: HDR10 (hdr_pq.mp4), HLG (hdr_hlg.mp4) and SDR (sdr_bt709.mp4).

namespace {

using namespace std::chrono_literals;

QString hdr_fixture(const char* name) {
  return QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/hdr/") + QString::fromLatin1(name);
}

struct HdrApp {
  QTemporaryDir dir;
  ovt::app::Project project{dir.filePath(QStringLiteral("cfg"))};
  ovt::app::JobsModel jobs{2};
  ovt::app::AnalysisHost host{nullptr};
  ovt::app::SelectionModel selection;
  ovt::app::StreamSessions sessions;
  HdrMetadataModel hdr;

  explicit HdrApp(std::shared_ptr<ovt::app::StreamCoreApi> api = ovt::app::coreStreamApi()) : sessions(std::move(api)) {
    sessions.bind(&project, &jobs, &host, &selection);
    hdr.setSessions(&sessions);
  }

  // Opens `path`, makes it the active file (a later file joins the project as File ▸ Open as reference does, then the
  // user switches to it) and waits for its index; returns the file id.
  QString open(const QString& path) {
    if (project.files().isEmpty()) {
      project.openFile(path);
    } else {
      project.openAs(path, ovt::app::Project::Reference);
      project.setActiveFile(project.files().constLast().id);
    }
    const QString id = project.activeFile();
    ovt::app::StreamSession* session = sessions.session(id);
    REQUIRE(session != nullptr);
    REQUIRE(ovt::app::testing::spin_until([&] { return session->state() != ovt::app::StreamSession::State::Indexing; },
                                          20s));
    REQUIRE(session->state() == ovt::app::StreamSession::State::Ready);
    return id;
  }

  // The value of the first row named `item`, or "<missing>".
  [[nodiscard]] QString value(const QString& item) const {
    for (const auto& r : hdr.rows()) {
      if (r.item == item) {
        return r.value;
      }
    }
    return QStringLiteral("<missing>");
  }
  // The provenance of the first row named `item`, or "<missing>".
  [[nodiscard]] QString source(const QString& item) const {
    for (const auto& r : hdr.rows()) {
      if (r.item == item) {
        return r.provenance;
      }
    }
    return QStringLiteral("<missing>");
  }
};

// The core API with ovt_stream_color left at StreamCoreApi's default (OVT_E_UNSUPPORTED): what the panel says when the
// bitstream gives no description either.
class NoStreamColorApi final : public ovt::app::StreamCoreApi {
 public:
  ovt_status file_open(const QString& path, ovt_File** out) override { return core_->file_open(path, out); }
  ovt_status container_open(ovt_File* file, ovt_Container** out) override { return core_->container_open(file, out); }
  int track_count(ovt_Container* container) override { return core_->track_count(container); }
  ovt_status track_info(ovt_Container* container, int track, std::vector<std::uint8_t>& out) override {
    return core_->track_info(container, track, out);
  }
  ovt_status stream_open(ovt_Container* container, int track, ovt_Stream** out) override {
    return core_->stream_open(container, track, out);
  }
  std::uint8_t stream_codec(ovt_Stream* stream) override { return core_->stream_codec(stream); }
  ovt_status build_index(ovt_Stream* stream, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    return core_->build_index(stream, job, out);
  }
  ovt_status analysis_open(ovt_Stream* stream, ovt_Analysis** out) override {
    return core_->analysis_open(stream, out);
  }
  std::unique_ptr<ovt::app::FrameAnalyzer> make_analyzer(ovt_Analysis* analysis) override {
    return core_->make_analyzer(analysis);
  }
  void analysis_close(ovt_Analysis* analysis) override { core_->analysis_close(analysis); }
  void stream_close(ovt_Stream* stream) override { core_->stream_close(stream); }
  void container_close(ovt_Container* container) override { core_->container_close(container); }
  void file_close(ovt_File* file) override { core_->file_close(file); }
  QString last_error() override { return core_->last_error(); }

 private:
  std::shared_ptr<ovt::app::StreamCoreApi> core_ = ovt::app::coreStreamApi();
};

// hdr_pq.mp4 with its `colr` nclx rewritten to BT.709 (1/1/1) against the BT.2020/PQ VUI: the container/bitstream
// mismatch of syn_h265_main10_pq_hdr_mismatch, written next to the test's project.
QString write_mismatch(const QTemporaryDir& dir) {
  QFile in(hdr_fixture("hdr_pq.mp4"));
  REQUIRE(in.open(QIODevice::ReadOnly));
  QByteArray bytes = in.readAll();
  const qsizetype at = bytes.indexOf("colrnclx");
  REQUIRE(at > 0);
  for (qsizetype k = 0; k < 3; ++k) {  // colour_primaries, transfer_characteristics, matrix_coefficients (u16 BE)
    bytes[at + 8 + 2 * k] = 0;
    bytes[at + 9 + 2 * k] = 1;
  }
  const QString path = dir.filePath(QStringLiteral("hdr_pq_colr709.mp4"));
  QFile out(path);
  REQUIRE(out.open(QIODevice::WriteOnly));
  REQUIRE(out.write(bytes) == bytes.size());
  return path;
}

}  // namespace

TEST_CASE("HdrMetadataModel: an HDR10 file opened through the app fills the Metadata tab (#1262)", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  CHECK_FALSE(app.hdr.has_metadata());
  CHECK(app.hdr.empty_text() == QStringLiteral("No HDR metadata (open a file)."));
  app.open(hdr_fixture("hdr_pq.mp4"));
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.kind_text() == QStringLiteral("HDR10"));
  CHECK_FALSE(app.hdr.is_sdr());
  CHECK(app.hdr.declared_max_cll() == 1000);
  CHECK(app.hdr.declared_max_fall() == 400);
  CHECK(app.value(QStringLiteral("Transfer characteristics")).contains(QStringLiteral("(16)")));
  CHECK(app.value(QStringLiteral("Colour primaries")).contains(QStringLiteral("(9)")));
  CHECK(app.value(QStringLiteral("Mastering luminance")) != QStringLiteral("<missing>"));
  CHECK(app.hdr.warning_count() == 0);
  app.project.closeAll();
  CHECK_FALSE(app.hdr.has_metadata());
  CHECK(app.hdr.rowCount() == 0);
  CHECK(app.hdr.empty_text() == QStringLiteral("No HDR metadata (open a file)."));
}

// WI-1.576 script 5 (§14.10.3) reads mdcvFromBox and mdcvFromSei; its in-tree file hdr10_boxes.mp4
// (core/tests/data/hdr/add_hdr_boxes.py) declares the mastering display in an `mdcv` box and in SEI 137.
TEST_CASE("HdrMetadataModel: the mastering display of the mdcv box and of the SEI side by side (WI-1.576)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  CHECK(app.hdr.mdcv_from_box().isEmpty());
  app.open(hdr_fixture("hdr10_boxes.mp4"));
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.declared_max_cll() == 1000);
  const QString box = app.hdr.mdcv_from_box();
  CHECK(box.contains(QStringLiteral("max 1000.0000 min 0.0001")));
  CHECK(box == app.hdr.mdcv_from_sei());
  // hdr_pq.mp4 has the SEI only: the box side is empty, so the two differ.
  app.project.closeAll();
  app.open(hdr_fixture("hdr_pq.mp4"));
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.mdcv_from_box().isEmpty());
  CHECK(app.hdr.mdcv_from_sei() == box);
}

TEST_CASE("HdrMetadataModel: HLG and SDR files opened through the app (#1262)", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  {
    HdrApp app;
    app.open(hdr_fixture("hdr_hlg.mp4"));
    REQUIRE(app.hdr.has_metadata());
    CHECK(app.hdr.kind_text() == QStringLiteral("HLG"));
    CHECK(app.value(QStringLiteral("Transfer characteristics")).contains(QStringLiteral("(18)")));
    CHECK(app.hdr.declared_max_cll() == 0);
    CHECK(app.value(QStringLiteral("Mastering luminance")) == QStringLiteral("<missing>"));
  }
  {
    HdrApp app;
    app.open(hdr_fixture("sdr_bt709.mp4"));
    REQUIRE(app.hdr.has_metadata());
    CHECK(app.hdr.is_sdr());
    CHECK(app.hdr.kind_text().startsWith(QStringLiteral("SDR")));
    CHECK(app.value(QStringLiteral("Transfer characteristics")).contains(QStringLiteral("(1)")));
    CHECK(app.hdr.declared_max_cll() == 0);
  }
}

TEST_CASE("HdrMetadataModel: a colr/VUI mismatch file shows the core's CNT-5001 warning row (#1262, #682 AT1)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  app.open(write_mismatch(app.dir));
  REQUIRE(app.hdr.has_metadata());
  // The container table reports the colr/VUI disagreement as CNT-5001 (WI-1.462 AT1, §11.3.14, #1269); DEC-HDR-0001
  // is the playback host's decode-time warning (WI-2.172) and never in HdrMetadata.
  const int row = app.hdr.findCode(QStringLiteral("CNT-5001"));
  REQUIRE(row >= 0);
  CHECK(app.hdr.row(row).value(QStringLiteral("warning")).toBool());
  CHECK(app.hdr.warning_count() > 0);
  CHECK(app.value(QStringLiteral("Bitstream colour")) != QStringLiteral("<missing>"));
  // The colour rows carry the code of the disagreement, not just the ⚠.
  bool primaries = false;
  for (int i = 0; i < app.hdr.rowCount(); ++i) {
    const QVariantMap r = app.hdr.row(i);
    if (r.value(QStringLiteral("item")).toString() == QStringLiteral("Colour primaries")) {
      primaries = true;
      CHECK(r.value(QStringLiteral("warning")).toBool());
      CHECK(r.value(QStringLiteral("code")).toString() == QStringLiteral("CNT-5001"));
    }
  }
  CHECK(primaries);
}

TEST_CASE("HdrMetadataModel: switching files never leaves the previous file's values (#1262)", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  const QString hdr10 = app.open(hdr_fixture("hdr_pq.mp4"));
  REQUIRE(app.hdr.kind_text() == QStringLiteral("HDR10"));
  // Every state the model passes through while the active file changes, as QML would see it on each signal.
  std::vector<QString> seen;
  QObject::connect(&app.hdr, &HdrMetadataModel::metadataChanged, [&] {
    seen.push_back(app.hdr.has_metadata()
                       ? app.hdr.kind_text() + QStringLiteral(" ") + QString::number(app.hdr.declared_max_cll())
                       : QStringLiteral("empty"));
  });
  const QString sdr = app.open(hdr_fixture("sdr_bt709.mp4"));
  CHECK(app.hdr.is_sdr());
  CHECK(app.hdr.declared_max_cll() == 0);
  // The HDR10 rows went before the next file's rows came: no state mixes HDR10 values into the SDR file.
  REQUIRE_FALSE(seen.empty());
  CHECK(seen.front() == QStringLiteral("empty"));
  for (const QString& state : seen) {
    CHECK_FALSE(state.startsWith(QStringLiteral("HDR10")));
  }
  seen.clear();
  app.project.setActiveFile(hdr10);
  CHECK(app.hdr.kind_text() == QStringLiteral("HDR10"));
  CHECK(app.hdr.declared_max_cll() == 1000);
  app.project.setActiveFile(sdr);
  CHECK(app.hdr.is_sdr());
  CHECK(app.hdr.declared_max_cll() == 0);
  app.open(hdr_fixture("hdr_hlg.mp4"));
  CHECK(app.hdr.kind_text() == QStringLiteral("HLG"));
  app.project.closeAll();
  CHECK_FALSE(app.hdr.has_metadata());
  CHECK(app.hdr.rowCount() == 0);
}

TEST_CASE("AT b1: a raw HEVC stream fills the Metadata tab from its own VUI and SEI (WI-1.240b)", "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  app.open(hdr_fixture("hdr_pq.265"));  // an elementary stream: no container table, ovt_stream_color answers
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.empty_text().isEmpty());
  CHECK(app.value(QStringLiteral("Transfer characteristics")).contains(QStringLiteral("(16)")));
  CHECK(app.value(QStringLiteral("Colour primaries")).contains(QStringLiteral("(9)")));
  CHECK(app.value(QStringLiteral("Matrix coefficients")).contains(QStringLiteral("(9)")));
  CHECK(app.value(QStringLiteral("Range")) == QStringLiteral("Limited"));
  CHECK(app.value(QStringLiteral("Chroma siting")) == QStringLiteral("Top-left (HEVC / AV1)"));
  CHECK(app.value(QStringLiteral("Mastering display primaries")) ==
        QStringLiteral("R (0.6800, 0.3200)  G (0.2650, 0.6900)  B (0.1500, 0.0600)"));
  CHECK(app.value(QStringLiteral("Mastering white point")) == QStringLiteral("(0.3127, 0.3290)"));
  CHECK(app.value(QStringLiteral("MaxCLL")) == QStringLiteral("1000 cd/m²"));
  CHECK(app.value(QStringLiteral("MaxFALL")) == QStringLiteral("400 cd/m²"));
  CHECK(app.value(QStringLiteral("Mastering luminance")) == QStringLiteral("0.0001 – 1000 cd/m²"));
  CHECK(app.hdr.declared_max_cll() == 1000);
  CHECK(app.hdr.declared_max_fall() == 400);
  // Every row comes from the bitstream; the core classifies the description too (WI-1.240d, FR-GUI-101).
  CHECK(app.source(QStringLiteral("Transfer characteristics")) == QStringLiteral("Bitstream"));
  CHECK(app.source(QStringLiteral("MaxCLL")) == QStringLiteral("Bitstream"));
  CHECK(app.source(QStringLiteral("Mastering display primaries")) == QStringLiteral("Bitstream"));
  CHECK(app.hdr.kind_text() == QStringLiteral("HDR10"));
  CHECK_FALSE(app.hdr.is_sdr());
  CHECK(app.hdr.warning_count() == 0);
  for (const auto& r : app.hdr.rows()) {
    CHECK_FALSE(r.value.contains(QStringLiteral("No HDR metadata")));
  }
}

TEST_CASE("HdrMetadataModel: a raw SDR stream and one without a description get the core's kind (WI-1.240d)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  app.open(hdr_fixture("sdr_bars.265"));  // BT.709-tagged VUI
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.kind_text() == QStringLiteral("SDR (BT.709)"));
  CHECK(app.hdr.is_sdr());
  app.open(hdr_fixture("sdr_unspecified.265"));  // every code unspecified
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.kind_text() == QStringLiteral("Unknown"));
  CHECK_FALSE(app.hdr.is_sdr());
}

TEST_CASE("AT b2: an ISOBMFF file after a raw stream shows the container table, CNT codes included (WI-1.240b)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  const QString raw = app.open(hdr_fixture("hdr_pq.265"));
  REQUIRE(app.source(QStringLiteral("MaxCLL")) == QStringLiteral("Bitstream"));
  app.open(write_mismatch(app.dir));
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.hdr.findCode(QStringLiteral("CNT-5001")) >= 0);
  CHECK(app.source(QStringLiteral("MaxCLL")) != QStringLiteral("Bitstream"));
  CHECK(app.value(QStringLiteral("Chroma siting")) == QStringLiteral("Top-left (HEVC / AV1)"));
  CHECK(app.source(QStringLiteral("Chroma siting")) == QStringLiteral("SPS VUI"));
  for (const auto& r : app.hdr.rows()) {
    CHECK(r.provenance != QStringLiteral("Bitstream"));
  }
  app.open(hdr_fixture("hdr_pq.mp4"));
  CHECK(app.hdr.kind_text() == QStringLiteral("HDR10"));
  CHECK(app.source(QStringLiteral("Transfer characteristics")) == QStringLiteral("container colr"));
  app.project.setActiveFile(raw);  // and back: the fallback rows again, nothing of the table left
  CHECK(app.source(QStringLiteral("Transfer characteristics")) == QStringLiteral("Bitstream"));
  CHECK(app.hdr.findCode(QStringLiteral("CNT-5001")) < 0);
}

TEST_CASE("HdrMetadataModel: an MPEG-TS stream has no container table and takes the bitstream rows (WI-1.240b)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app;
  app.open(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/hevc.mpegts"));
  REQUIRE(app.hdr.has_metadata());
  CHECK(app.source(QStringLiteral("Colour primaries")) == QStringLiteral("Bitstream"));
  CHECK(app.value(QStringLiteral("MaxCLL")) == QStringLiteral("<missing>"));
}

TEST_CASE("HdrMetadataModel: a file with neither a table nor a stream description says why (#1262, WI-1.240b)",
          "[fast][gui][hdr]") {
  ovt::app::testing::qt_app();
  HdrApp app(std::make_shared<NoStreamColorApi>());
  app.open(hdr_fixture("hdr_pq.265"));
  CHECK_FALSE(app.hdr.has_metadata());
  CHECK(app.hdr.rowCount() == 0);
  // A plain sentence, never a status code (Mac Mini check of #1262: it read "OVT_E_INVALID_ARG").
  CHECK(app.hdr.empty_text() ==
        QStringLiteral("No HDR metadata for this file. A raw elementary stream has no container metadata, and the core "
                       "found no colour description in its bitstream."));
  CHECK_FALSE(app.hdr.empty_text().contains(QStringLiteral("OVT_E_")));
}
