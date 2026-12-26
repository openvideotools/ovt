// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the Diagnostics of an opened file as DiagnosticsModel rows (WI-1.453b; chapter 11 §11.3.16):
// acceptance tests 1 and 2 over built FlatBuffers. The app-shell cases (real file, failed open, close, project
// errors) are in test_stream_session.cpp.

#include <catch2/catch_test_macros.hpp>

#include <QPoint>
#include <QString>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "flatbuffers/flatbuffers.h"
#include "models/diagnostics_model.h"
#include "models/file_diagnostics.h"
#include "models/stream_index_adapter.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using ovt::app::DiagSeverity;
using Kind = ovt::app::DiagnosticLocation::Kind;

// Records where a double-click goes.
struct Sink final : ovt::app::NavigationSink {
  QString last;
  int unit = -1;
  std::uint64_t bit_offset = 0;
  std::uint32_t bit_length = 0;
  QString path;
  std::uint64_t offset = 0;
  void showUnitBits(int u, std::uint64_t off, std::uint32_t len, const QString& /*origin*/) override {
    last = QStringLiteral("unit");
    unit = u;
    bit_offset = off;
    bit_length = len;
  }
  void showBox(const QString& p, const QString& /*origin*/) override {
    last = QStringLiteral("box");
    path = p;
  }
  void showFrameBlock(int /*d*/, int /*p*/, std::uint32_t /*b*/, const QString& /*o*/) override {}
  void showFrameProbe(int /*d*/, int /*p*/, QPoint /*q*/, const QString& /*o*/) override {}
  void showFileOffset(std::uint64_t off, const QString& /*origin*/) override {
    last = QStringLiteral("offset");
    offset = off;
  }
};

std::unique_ptr<ovt::fb::DiagnosticT> diag(ovt::fb::Severity severity, const char* code, const char* message,
                                           const char* spec_ref = "", std::uint64_t bit_offset = 0,
                                           std::uint32_t bit_length = 0) {
  auto d = std::make_unique<ovt::fb::DiagnosticT>();
  d->severity = severity;
  d->code = code;
  d->message = message;
  d->spec_ref = spec_ref;
  d->span = std::make_unique<ovt::fb::BitSpan>(bit_offset, bit_length);
  return d;
}

std::unique_ptr<ovt::fb::BoxNodeT> box(const char* fourcc) {
  auto node = std::make_unique<ovt::fb::BoxNodeT>();
  node->fourcc = fourcc;
  return node;
}

TEST_CASE("File diagnostics: AT1 stream-level and unit-level diagnostics of a StreamIndex",
          "[fast][gui][diagnostics]") {
  ovt::fb::StreamIndexT index;
  index.schema_version = 1;
  index.diagnostics.push_back(diag(ovt::fb::Severity::Warning, "SYN-H265-0003", "stream is cut", "H.265 7.4.2"));
  for (std::uint32_t i = 0; i < 3; ++i) {
    auto unit = std::make_unique<ovt::fb::UnitT>();
    unit->index = i;
    if (i == 2) {
      unit->diagnostics.push_back(
          diag(ovt::fb::Severity::Error, "SYN-H265-0007", "bad field", "H.265 7.3.2.2.1", 102, 5));
    }
    index.units.push_back(std::move(unit));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, &index));
  const auto handle = ovt::app::StreamIndexHandle::adopt({fbb.GetBufferSpan().begin(), fbb.GetBufferSpan().end()});
  REQUIRE(handle != nullptr);

  const auto rows = ovt::app::index_diagnostics(handle->index());
  REQUIRE(rows.size() == 2);
  CHECK(rows[0].severity == DiagSeverity::Warning);
  CHECK(rows[0].code == QStringLiteral("SYN-H265-0003"));
  CHECK(rows[0].spec_ref == QStringLiteral("H.265 7.4.2"));
  CHECK(rows[0].location.kind == Kind::None);  // an empty span has no location
  CHECK(rows[1].severity == DiagSeverity::Error);
  CHECK(rows[1].message == QStringLiteral("bad field"));
  CHECK(rows[1].location.kind == Kind::UnitBits);
  CHECK(rows[1].location.unit_index == 2);
  CHECK(rows[1].location.bit_offset == 102);
  CHECK(rows[1].location.bit_length == 5);
  CHECK(rows[1].location.text() == QStringLiteral("unit #2 bit 102"));

  // A double-click on the unit row reaches the sink with the unit and its bits.
  ovt::app::DiagnosticsModel model;
  Sink sink;
  model.setNavigationSink(&sink);
  model.setSource(QStringLiteral("f1#1/index"), rows);
  CHECK_FALSE(model.activate(0));  // no location
  REQUIRE(model.activate(1));
  CHECK(sink.last == QStringLiteral("unit"));
  CHECK(sink.unit == 2);
  CHECK(sink.bit_offset == 102);
  CHECK(sink.bit_length == 5);
}

TEST_CASE("File diagnostics: the index walk stops at the limit", "[fast][gui][diagnostics]") {
  ovt::fb::StreamIndexT index;
  index.schema_version = 1;
  for (std::uint32_t i = 0; i < 5; ++i) {
    auto unit = std::make_unique<ovt::fb::UnitT>();
    unit->index = i;
    unit->diagnostics.push_back(diag(ovt::fb::Severity::Warning, "SYN-H264-0001", "odd"));
    index.units.push_back(std::move(unit));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, &index));
  const auto handle = ovt::app::StreamIndexHandle::adopt({fbb.GetBufferSpan().begin(), fbb.GetBufferSpan().end()});
  REQUIRE(handle != nullptr);
  CHECK(ovt::app::index_diagnostics(handle->index()).size() == 5);
  CHECK(ovt::app::index_diagnostics(handle->index(), 3).size() == 3);
}

TEST_CASE("File diagnostics: AT2 box and tree-level diagnostics of a ContainerTree", "[fast][gui][diagnostics]") {
  ovt::fb::ContainerTreeT tree;
  tree.format = "isobmff";
  auto moov = box("moov");
  for (int t = 0; t < 2; ++t) {
    auto trak = box("trak");
    auto stsz = box("stsz");
    if (t == 1) {
      stsz->diagnostics.push_back(diag(ovt::fb::Severity::Error, "CNT-0201", "sample sizes do not sum"));
      trak->diagnostics.push_back(diag(ovt::fb::Severity::Info, "CNT-0007", "moof not expanded"));  // not published
    }
    trak->children.push_back(std::move(stsz));
    moov->children.push_back(std::move(trak));
  }
  tree.root.push_back(std::move(moov));
  tree.diagnostics.push_back(
      diag(ovt::fb::Severity::Warning, "CNT-0002", "trailing bytes", "", std::uint64_t{8} * 0x1f4, 0));
  tree.diagnostics.push_back(diag(ovt::fb::Severity::Info, "CNT-0004", "no ftyp"));  // no extent known
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::ContainerTree::Pack(fbb, &tree));

  const auto rows = ovt::app::container_diagnostics(fbb.GetBufferPointer(), fbb.GetSize());
  REQUIRE(rows.size() == 3);
  CHECK(rows[0].code == QStringLiteral("CNT-0201"));
  CHECK(rows[0].location.kind == Kind::Box);
  CHECK(rows[0].location.box_path == QStringLiteral("moov/trak[1]/stsz"));  // [n] only among several of a fourcc
  CHECK(rows[0].location.text() == QStringLiteral("box moov/trak[1]/stsz"));
  CHECK(rows[1].code == QStringLiteral("CNT-0002"));
  CHECK(rows[1].location.kind == Kind::FileOffset);
  CHECK(rows[1].location.file_offset == 0x1f4);
  CHECK(rows[2].location.kind == Kind::None);

  ovt::app::DiagnosticsModel model;
  Sink sink;
  model.setNavigationSink(&sink);
  model.setSource(QStringLiteral("f1#1/container"), rows);
  REQUIRE(model.activate(0));
  CHECK(sink.last == QStringLiteral("box"));
  CHECK(sink.path == QStringLiteral("moov/trak[1]/stsz"));
  REQUIRE(model.activate(1));
  CHECK(sink.last == QStringLiteral("offset"));
  CHECK(sink.offset == 0x1f4);

  CHECK(ovt::app::container_diagnostics(nullptr, 0).empty());
  const std::vector<std::uint8_t> junk(64, 0x5a);
  CHECK(ovt::app::container_diagnostics(junk.data(), junk.size()).empty());
}

}  // namespace
