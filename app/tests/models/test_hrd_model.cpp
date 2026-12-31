// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of HrdModel (WI-4.470; chapter 11 §11.3.20, FR-GUI-032): AT1 to AT4 over a stub of the ovt_* calls returning
// synthetic HrdTrace buffers, the cache, the VCL fall back, the curve envelope and the navigation; the real streams are
// the [needs-corpus] cases, run on the Mini (docs/acceptance/wi/WI-4.470.md).

#include <catch2/catch_test_macros.hpp>

#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

#include "fb_round_trip.h"
#include "flatbuffers/flatbuffers.h"
#include "models/diagnostics_model.h"
#include "models/hrd_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "synthetic_index.h"
#include "test_support/corpus.h"

namespace {

using namespace std::chrono_literals;
using ovt::app::DiagnosticsModel;
using ovt::app::HrdModel;
using ovt::app::JobsModel;
using ovt::app::SelectionModel;
using ovt::app::StreamIndexAdapter;
using ovt::app::StreamSession;
using ovt::app::testing::spin_until;
using Bytes = std::vector<std::uint8_t>;

constexpr int kFrames = 120;
constexpr std::uint64_t kCpbSize = 100000;
constexpr std::int64_t kTicksPerFrame = 3600;  // 25 fps on the 90 kHz clock

std::uint64_t fullness_of(int i) {
  return 40000U + static_cast<std::uint64_t>((i * 7919) % 30000);
}

Bytes make_trace(int n, int underflow_from = -1, bool cbr = true) {
  ovt::fb::HrdTraceT trace;
  trace.bit_rate_bps = 2000000;
  trace.cpb_size_bits = kCpbSize;
  trace.cbr = cbr;
  trace.nal_hrd = true;
  trace.conformance_type = 2;
  for (int i = 0; i < n; ++i) {
    auto p = std::make_unique<ovt::fb::HrdPointT>();
    p->decode_index = static_cast<std::uint32_t>(i);
    p->removal_time_90k = static_cast<std::uint64_t>((i + 1) * kTicksPerFrame);
    p->init_arrival_time_90k = p->removal_time_90k - 1000;
    p->final_arrival_time_90k = p->removal_time_90k - 10;
    p->cpb_fullness_bits = fullness_of(i);
    p->underflow = underflow_from >= 0 && i >= underflow_from;
    trace.frame.push_back(std::move(p));
  }
  if (underflow_from >= 0) {
    trace.underflow_count = static_cast<std::uint32_t>(n - underflow_from);
    auto d = std::make_unique<ovt::fb::DiagnosticT>();
    d->severity = ovt::fb::Severity::Error;
    d->code = "DEC-HRD-0011";
    d->message = "CPB underflow";
    trace.diagnostics.push_back(std::move(d));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::HrdTrace::Pack(fbb, &trace));
  const auto bytes = fbb.GetBufferSpan();
  return {bytes.begin(), bytes.end()};
}

class FakeCore final : public ovt::app::StreamCoreApi {
 public:
  std::atomic<int> hrd_calls{0};
  Bytes nal_trace;
  Bytes vcl_trace;  // empty = the stream has no VCL HRD
  ovt_status nal_status = OVT_OK;
  QString nal_error;

  ovt_status file_open(const QString& /*path*/, ovt_File** out) override {
    *out = reinterpret_cast<ovt_File*>(tokens_.data());  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  ovt_status container_open(ovt_File* /*file*/, ovt_Container** out) override {
    *out = reinterpret_cast<ovt_Container*>(&tokens_[1]);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  int track_count(ovt_Container* /*container*/) override { return 0; }  // an elementary stream
  ovt_status track_info(ovt_Container* /*container*/, int /*track*/, Bytes& /*out*/) override {
    return OVT_E_UNSUPPORTED;
  }
  ovt_status stream_open(ovt_Container* /*container*/, int /*track*/, ovt_Stream** out) override {
    *out = reinterpret_cast<ovt_Stream*>(&tokens_[2]);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    return OVT_OK;
  }
  std::uint8_t stream_codec(ovt_Stream* /*stream*/) override { return 1; }  // H.264
  ovt_status build_index(ovt_Stream* /*stream*/, ovt_Job* /*job*/, Bytes& out) override {
    out = ovt::app::testing::build_index(ovt::app::testing::gop60(kFrames, 1), 1, 25);
    return OVT_OK;
  }
  ovt_status analysis_open(ovt_Stream* /*stream*/, ovt_Analysis** /*out*/) override { return OVT_E_UNSUPPORTED; }
  std::unique_ptr<ovt::app::FrameAnalyzer> make_analyzer(ovt_Analysis* /*analysis*/) override { return nullptr; }
  void analysis_close(ovt_Analysis* /*analysis*/) override {}
  ovt_status hrd_trace(ovt_Stream* /*stream*/, int sched, bool nal, Bytes& out) override {
    ++hrd_calls;
    if (nal) {
      if (nal_status != OVT_OK) {
        return nal_status;
      }
      out = sched == 0 ? nal_trace : Bytes{};
      return sched == 0 ? OVT_OK : OVT_E_UNSUPPORTED;
    }
    out = vcl_trace;
    return vcl_trace.empty() ? OVT_E_UNSUPPORTED : OVT_OK;
  }
  void stream_close(ovt_Stream* /*stream*/) override {}
  void container_close(ovt_Container* /*container*/) override {}
  void file_close(ovt_File* /*file*/) override {}
  QString last_error() override { return nal_error; }

 private:
  std::array<int, 3> tokens_{};
};

struct Fixture {
  std::shared_ptr<FakeCore> core = std::make_shared<FakeCore>();
  JobsModel jobs{2};
  StreamSession session{QStringLiteral("f0"), QStringLiteral("clip.264"), 0, &jobs, core};
  SelectionModel selection;
  DiagnosticsModel diagnostics;
  HrdModel model;

  Fixture() {
    ovt::app::testing::qt_app();
    core->nal_trace = make_trace(kFrames);
    session.open();
    REQUIRE(spin_until([&] { return session.state() != StreamSession::State::Indexing; }, 5s));
    REQUIRE(session.state() == StreamSession::State::Ready);
    selection.setIndex(std::make_shared<StreamIndexAdapter>(session.index()));
    model.setSelection(&selection);
    model.setDiagnostics(&diagnostics);
  }

  QString show() {
    model.setSession(&session);
    REQUIRE(spin_until([&] { return model.state() != QStringLiteral("computing"); }, 5s));
    return model.state();
  }
};

}  // namespace

TEST_CASE("HrdModel: AT1 the cursor follows the selected frame with its fullness and percentage", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  CHECK(f.model.cursorPoint() == -1);  // nothing selected yet
  f.selection.selectFrame(100, -1, QStringLiteral("timeline"));
  CHECK(f.model.cursorPoint() == 100);
  CHECK(f.model.cursorFullnessBits() == static_cast<qlonglong>(fullness_of(100)));
  const double expected =
      std::round(static_cast<double>(fullness_of(100)) * 1000.0 / static_cast<double>(kCpbSize)) / 10.0;
  CHECK(f.model.cursorPercent() == expected);
  CHECK(f.model.cursorText().contains(QString::number(fullness_of(100))));
  CHECK(f.model.cursorText().contains(QString::number(expected, 'f', 1)));
  f.selection.selectFrame(3, -1, QStringLiteral("timeline"));
  CHECK(f.model.cursorPoint() == 3);
  CHECK(f.model.cpbSizeBits() == static_cast<qlonglong>(kCpbSize));
}

TEST_CASE("HrdModel: AT2 one point per access unit and no marker", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  CHECK(f.model.pointCount() == kFrames);
  CHECK(f.model.events().isEmpty());
  CHECK(f.model.underflowCount() == 0);
  CHECK(f.model.curve(1000, 100).size() == kFrames);
  CHECK(f.model.cbr());
  CHECK(f.model.conformanceType() == 2);
}

TEST_CASE("HrdModel: AT3 an underflow marker at the first flagged access unit, double-click seeks",
          "[fast][gui][hrd]") {
  Fixture f;
  f.core->nal_trace = make_trace(kFrames, 42);
  REQUIRE(f.show() == QStringLiteral("ready"));
  REQUIRE(f.model.events().size() == kFrames - 42);
  const QVariantMap first = f.model.events().front().toMap();
  CHECK(first.value(QStringLiteral("kind")).toString() == QStringLiteral("underflow"));
  CHECK(first.value(QStringLiteral("point")).toInt() == 42);
  CHECK(first.value(QStringLiteral("decodeIndex")).toInt() == 42);
  CHECK(f.model.underflowCount() == kFrames - 42);
  CHECK(f.diagnostics.rowCount() == 1);
  f.model.activateEvent(0);
  CHECK(f.selection.frame_decode_index() == 42);
  CHECK(f.selection.origin() == HrdModel::kOrigin);
  CHECK(f.model.cursorPoint() == 42);
}

TEST_CASE("HrdModel: AT4 a stream without HRD parameters shows the empty state and no failed job", "[fast][gui][hrd]") {
  Fixture f;
  f.core->nal_status = OVT_E_UNSUPPORTED;
  f.core->nal_error = QStringLiteral("SYN-HRD-0001: no hrd_parameters()");
  REQUIRE(f.show() == QStringLiteral("empty"));
  CHECK(f.model.message() == QStringLiteral("No HRD parameters in this stream"));
  CHECK(f.model.pointCount() == 0);
  CHECK(f.core->hrd_calls == 2);  // the NAL request, then the VCL fall back
  for (int row = 0; row < f.jobs.rowCount(); ++row) {
    CHECK(f.jobs.data(f.jobs.index(row), JobsModel::StateRole).toString() != QStringLiteral("failed"));
  }
}

TEST_CASE("HrdModel: a stream with only a VCL HRD falls back to it until the user chooses the type",
          "[fast][gui][hrd]") {
  Fixture f;
  f.core->nal_status = OVT_E_UNSUPPORTED;
  f.core->nal_error = QStringLiteral("SYN-HRD-0001: no NAL hrd_parameters()");
  f.core->vcl_trace = make_trace(kFrames, -1, false);
  REQUIRE(f.show() == QStringLiteral("ready"));
  CHECK_FALSE(f.model.nalHrd());
  CHECK_FALSE(f.model.cbr());
  f.model.setNalHrd(true);  // the user asks for the NAL HRD: no fall back this time
  REQUIRE(spin_until([&] { return f.model.state() != QStringLiteral("computing"); }, 5s));
  CHECK(f.model.state() == QStringLiteral("empty"));
}

TEST_CASE("HrdModel: one trace per (schedule, type) pair is cached", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  CHECK(f.core->hrd_calls == 1);
  f.model.setSchedSelIdx(1);  // the stub has no second schedule
  REQUIRE(spin_until([&] { return f.model.state() != QStringLiteral("computing"); }, 5s));
  CHECK(f.model.state() == QStringLiteral("error"));
  CHECK(f.core->hrd_calls == 2);
  f.model.setSchedSelIdx(0);  // answered from the cache
  CHECK(f.model.state() == QStringLiteral("ready"));
  CHECK(f.core->hrd_calls == 2);
}

TEST_CASE("HrdModel: the curve keeps the minimum and maximum of every pixel column", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  const qreal width = 20;  // 120 points over 20 columns: more than two per column
  const qreal height = 100;
  const QList<QPointF> line = f.model.curve(width, height);
  CHECK(line.size() <= static_cast<int>(2 * (width + 1)));  // the last point sits on column `width`
  CHECK(line.size() >= static_cast<int>(width));
  qreal lowest = 0;
  qreal highest = height;
  for (const QPointF& p : line) {
    lowest = std::max(lowest, p.y());    // the smallest fullness is the largest y
    highest = std::min(highest, p.y());  // the largest fullness is the smallest y
  }
  std::uint64_t min_bits = ~0ULL;
  std::uint64_t max_bits = 0;
  for (int i = 0; i < kFrames; ++i) {
    min_bits = std::min(min_bits, fullness_of(i));
    max_bits = std::max(max_bits, fullness_of(i));
  }
  CHECK(lowest == f.model.yOfBits(static_cast<qlonglong>(min_bits), height));
  CHECK(highest == f.model.yOfBits(static_cast<qlonglong>(max_bits), height));
}

TEST_CASE("HrdModel: a click selects the nearest access unit's frame", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  const QPointF at = f.model.position(60, 1190, 100);  // 119 gaps over 1190 px: 10 px per access unit
  CHECK(f.model.nearestPoint(at.x() + 3, 1190) == 60);
  f.model.selectPoint(f.model.nearestPoint(at.x() + 3, 1190));
  CHECK(f.selection.frame_decode_index() == 60);
  CHECK(f.model.cursorPoint() == 60);
}

TEST_CASE("HrdModel: a closed session returns to the idle state", "[fast][gui][hrd]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  f.model.setSession(nullptr);
  CHECK(f.model.state() == QStringLiteral("idle"));
  CHECK(f.model.pointCount() == 0);
  CHECK(f.diagnostics.rowCount() == 0);
}

namespace {

struct CoreFixture {
  JobsModel jobs{2};
  std::unique_ptr<StreamSession> session;
  SelectionModel selection;
  HrdModel model;

  DiagnosticsModel diagnostics;

  explicit CoreFixture(const char* corpus_id) : CoreFixture(ovt::test::corpus_or_skip(corpus_id)) {}

  explicit CoreFixture(const std::filesystem::path& clip) {
    session = std::make_unique<StreamSession>(QStringLiteral("f0"), QString::fromStdString(clip.string()), 0, &jobs,
                                              ovt::app::coreStreamApi());
    session->open();
    REQUIRE(spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 60s));
    REQUIRE(session->state() == StreamSession::State::Ready);
    selection.setIndex(std::make_shared<StreamIndexAdapter>(session->index()));
    model.setSelection(&selection);
    model.setDiagnostics(&diagnostics);
    model.setSession(session.get());
    REQUIRE(spin_until([&] { return model.state() != QStringLiteral("computing"); }, 60s));
  }
  CoreFixture(const CoreFixture&) = delete;
  CoreFixture& operator=(const CoreFixture&) = delete;
  CoreFixture(CoreFixture&&) = delete;
  CoreFixture& operator=(CoreFixture&&) = delete;
  ~CoreFixture() {
    model.setSession(nullptr);
    session->close();
  }
};

// The oracle of the real-stream cases: a fresh ovt_index_hrd_trace over a second file/container/stream chain, with the
// panel's own schedule and NAL/VCL choice, never the model's cached buffer.
void check_against_library(CoreFixture& f, const std::filesystem::path& clip) {
  const std::shared_ptr<ovt::app::StreamCoreApi> api = ovt::app::coreStreamApi();
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  REQUIRE(api->file_open(QString::fromStdString(clip.string()), &file) == OVT_OK);
  REQUIRE(api->container_open(file, &container) == OVT_OK);
  REQUIRE(api->stream_open(container, 0, &stream) == OVT_OK);
  Bytes index;
  Bytes bytes;
  REQUIRE(api->build_index(stream, nullptr, index) == OVT_OK);
  REQUIRE(api->hrd_trace(stream, f.model.schedSelIdx(), f.model.nalHrd(), bytes) == OVT_OK);
  api->stream_close(stream);
  api->container_close(container);
  api->file_close(file);

  REQUIRE(flatbuffers::Verifier(bytes.data(), bytes.size()).VerifyBuffer<ovt::fb::HrdTrace>(nullptr));
  const auto* trace = flatbuffers::GetRoot<ovt::fb::HrdTrace>(bytes.data());
  const auto count = static_cast<int>(trace->frame()->size());
  REQUIRE(f.model.pointCount() == count);
  CHECK(f.model.cpbSizeBits() == static_cast<qlonglong>(trace->cpb_size_bits()));
  CHECK(f.model.underflowCount() == static_cast<int>(trace->underflow_count()));
  int first_underflow = -1;
  for (int i = 0; i < count; ++i) {
    if (trace->frame()->Get(static_cast<flatbuffers::uoffset_t>(i))->underflow()) {
      first_underflow = i;
      break;
    }
  }
  const QVariantList events = f.model.events();
  const auto flagged = std::ranges::find_if(events, [](const QVariant& e) {
    return e.toMap().value(QStringLiteral("kind")).toString() == QStringLiteral("underflow");
  });
  if (first_underflow < 0) {
    CHECK(flagged == events.end());
  } else {
    REQUIRE(flagged != events.end());
    CHECK(flagged->toMap().value(QStringLiteral("point")).toInt() == first_underflow);
    CHECK(flagged->toMap().value(QStringLiteral("decodeIndex")).toInt() ==
          static_cast<int>(trace->frame()->Get(static_cast<flatbuffers::uoffset_t>(first_underflow))->decode_index()));
  }
  for (int i = 0; i < count; ++i) {
    f.model.selectPoint(i);
    REQUIRE(f.model.cursorPoint() == i);
    const auto expected =
        static_cast<qlonglong>(trace->frame()->Get(static_cast<flatbuffers::uoffset_t>(i))->cpb_fullness_bits());
    CHECK(f.model.cursorFullnessBits() == expected);
  }
}

}  // namespace

TEST_CASE("HrdModel: AT1/AT2 over the library on syn_h264_hrd_cbr (recipe 65)", "[gui][hrd][needs-corpus]") {
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_h264_hrd_cbr");
  CoreFixture f{clip};
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  REQUIRE(f.model.pointCount() > 100);
  check_against_library(f, clip);
  CHECK(f.model.pointCount() == static_cast<int>(f.session->index()->index().frames()->size()));
  CHECK(f.model.cpbSizeBits() > 0);
  CHECK(f.model.cbr());
  f.selection.selectFrame(100, -1, QStringLiteral("timeline"));
  CHECK(f.model.cursorPoint() == 100);
  CHECK(f.model.cursorPercent() == std::round(static_cast<double>(f.model.cursorFullnessBits()) * 1000.0 /
                                              static_cast<double>(f.model.cpbSizeBits())) /
                                       10.0);
}

TEST_CASE("HrdModel: AT4 over the library on syn_h264_gop60_1080p (recipe 26, no HRD parameters)",
          "[gui][hrd][needs-corpus]") {
  const CoreFixture f("syn_h264_gop60_1080p");
  CHECK(f.model.state() == QStringLiteral("empty"));
  CHECK(f.model.message() == QStringLiteral("No HRD parameters in this stream"));
  for (int row = 0; row < f.jobs.rowCount(); ++row) {
    CHECK(f.jobs.data(f.jobs.index(row), JobsModel::StateRole).toString() != QStringLiteral("failed"));
  }
}

TEST_CASE("HrdModel: AT2 over the library on jctvc_HRD_A_Fujitsu_3: one point per access unit, no marker",
          "[gui][hrd][needs-corpus]") {
  const std::filesystem::path clip = ovt::test::corpus_or_skip("jctvc_HRD_A_Fujitsu_3");
  CoreFixture f{clip};
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  check_against_library(f, clip);
  CHECK(f.model.pointCount() == static_cast<int>(f.session->index()->index().frames()->size()));
  CHECK(f.model.events().isEmpty());
  CHECK(f.model.underflowCount() == 0);
  CHECK(f.model.overflowCount() == 0);
}

// The patched copy of chapter 14 §14.11 phase 4: tools/hevc_halve_bit_rate.py halves bit_rate_value_minus1 of every
// SPS of the clip, so the CPB drains at half the declared rate.
TEST_CASE("HrdModel: AT3 over the library on the Fujitsu clip with a halved bit rate: an underflow marker",
          "[gui][hrd][needs-corpus]") {
  const std::filesystem::path clip = ovt::test::corpus_or_skip("jctvc_HRD_A_Fujitsu_3");
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const QString patched = dir.filePath(QStringLiteral("HRD_A_Fujitsu_3_half_rate.bit"));
  const QString python =
      QProcessEnvironment::systemEnvironment().value(QStringLiteral("OVT_PYTHON"), QStringLiteral("python3"));
  QProcess script;
  script.start(python, {QStringLiteral(OVT_TEST_SOURCE_DIR "/tools/hevc_halve_bit_rate.py"),
                        QString::fromStdString(clip.string()), patched});
  REQUIRE(script.waitForFinished(60000));
  INFO(script.readAllStandardError().toStdString());
  REQUIRE(script.exitCode() == 0);

  CoreFixture f{std::filesystem::path(patched.toStdString())};
  REQUIRE(f.model.state() == QStringLiteral("ready"));
  check_against_library(f, std::filesystem::path(patched.toStdString()));
  REQUIRE_FALSE(f.model.events().isEmpty());
  const QVariantMap first = f.model.events().front().toMap();
  CHECK(first.value(QStringLiteral("kind")).toString() == QStringLiteral("underflow"));
  CHECK(f.model.underflowCount() > 0);
  CHECK(f.diagnostics.rowCount() > 0);  // DEC-HRD-0011 reached the Diagnostics model
}

TEST_CASE("HrdModel: Copy as JSON is the HrdTrace with only the point under the cursor, and it round-trips",
          "[fast][gui][hrd][copyjson]") {
  Fixture f;
  REQUIRE(f.show() == QStringLiteral("ready"));
  f.selection.selectFrame(7, -1, QStringLiteral("timeline"));
  REQUIRE(f.model.cursorPoint() == 7);
  const auto back = ovt::app::testing::parse_back<ovt::fb::HrdTrace>(f.model.recordJson(), ovt::model::SchemaId::Model,
                                                                     "ovt.fb.HrdTrace");
  CHECK(back->cpb_size_bits == kCpbSize);
  REQUIRE(back->frame.size() == 1);
  CHECK(back->frame[0]->decode_index == 7);
  CHECK(back->frame[0]->cpb_fullness_bits == fullness_of(7));
}
