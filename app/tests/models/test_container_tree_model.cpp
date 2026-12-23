// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ContainerTreeModel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460a). The tree comes from the real core
// (ovt_container_open over a small MP4 written to a temporary file), so the lazy expansion is the one the application
// gets.

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>
#include <QTemporaryFile>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "demux/mp4_fixture.h"
#include "models/container_tree_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt/container.h"
#include "ovt/io.h"
#include "qt_test_app.h"

namespace {

using namespace ovt::app;  // NOLINT(google-build-using-namespace): test file
using namespace std::chrono_literals;
namespace fx = ovt::test::demux_fixture;

// The file and container handles of one test, closed in reverse order.
struct OpenFile {
  QTemporaryFile tmp;
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  std::shared_ptr<CoreContainerSource> source;

  explicit OpenFile(const fx::Bytes& bytes) {
    REQUIRE(tmp.open());
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes as chars
    tmp.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
    tmp.flush();
    open(tmp.fileName().toStdString());
  }
  // A fixture of core/tests/data/container_stream/.
  explicit OpenFile(const char* fixture) {
    open(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/" + fixture);
  }
  void open(const std::string& path) {
    REQUIRE(ovt_file_open(path.c_str(), &file) == OVT_OK);
    REQUIRE(ovt_container_open(file, &container) == OVT_OK);
    source = std::make_shared<CoreContainerSource>(container);
  }
  OpenFile(const OpenFile&) = delete;
  OpenFile& operator=(const OpenFile&) = delete;
  OpenFile(OpenFile&&) = delete;
  OpenFile& operator=(OpenFile&&) = delete;
  ~OpenFile() {
    source->detach();
    ovt_container_close(container);
    ovt_file_close(file);
  }
};

QString cell(const ContainerTreeModel& model, const QModelIndex& index, int column) {
  return model.data(model.index(index.row(), column, index.parent())).toString();
}

// ftyp, moov (mvhd, mvex/trex) and 70 moof + mdat pairs: past the core's eager limit (64, §8.2.4 rule 3) the moofs
// stay header-only until expanded.
fx::Bytes fragmented_file() {
  const auto full_box = [](std::initializer_list<std::uint32_t> words) {
    fx::Bytes b;
    fx::put32s(b, words);
    return b;
  };
  fx::Bytes ftyp_payload;
  fx::put(ftyp_payload, "iso6");
  fx::put32(ftyp_payload, 0);
  fx::Bytes out = fx::cat(
      {fx::box("ftyp", ftyp_payload), fx::box("moov", fx::cat({fx::box("mvhd", fx::Bytes(100, 0)),
                                                               fx::box("mvex", fx::box("trex", fx::Bytes(24, 0)))}))});
  for (std::uint32_t seq = 1; seq <= 70; ++seq) {
    const fx::Bytes traf =
        fx::box("traf", fx::cat({fx::box("tfhd", full_box({0, 1})), fx::box("tfdt", full_box({0, seq * 100})),
                                 fx::box("trun", full_box({0, 0}))}));
    out = fx::cat({out, fx::box("moof", fx::cat({fx::box("mfhd", full_box({0, seq})), traf})),
                   fx::box("mdat", fx::Bytes(16, 0xAA))});
  }
  return out;
}

// A ContainerSource whose expand fails, for the error path.
class FailingSource final : public ContainerSource {
 public:
  explicit FailingSource(std::shared_ptr<ContainerSource> inner) : inner_(std::move(inner)) {}
  std::vector<std::uint8_t> tree() override { return inner_->tree(); }
  ovt_status expand(std::uint64_t /*box_offset*/) override { return OVT_E_CORRUPT; }

 private:
  std::shared_ptr<ContainerSource> inner_;
};

// A source with no boxes: what an elementary stream gives.
class EmptySource final : public ContainerSource {
 public:
  std::vector<std::uint8_t> tree() override {
    flatbuffers::FlatBufferBuilder fbb;
    const auto format = fbb.CreateString("annexb");
    ovt::fb::ContainerTreeBuilder b(fbb);
    b.add_format(format);
    fbb.Finish(b.Finish());
    const auto span = fbb.GetBufferSpan();
    return {span.begin(), span.end()};
  }
  ovt_status expand(std::uint64_t /*box_offset*/) override { return OVT_E_UNSUPPORTED; }
};

}  // namespace

TEST_CASE("Container tree: the top-level boxes with offset, size and the FR-GUI-015 columns",
          "[fast][gui][container]") {
  testing::qt_app();
  const fx::Mp4 mp4 = fx::make_mp4();
  const OpenFile f(mp4.bytes);
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  REQUIRE(model.format() == QStringLiteral("isobmff"));
  REQUIRE(model.columnCount() == ContainerTreeModel::ColumnCount);
  REQUIRE(model.rowCount() == 3);
  const QModelIndex ftyp = model.index(0, 0);
  const QModelIndex mdat = model.index(1, 0);
  const QModelIndex moov = model.index(2, 0);
  REQUIRE(cell(model, ftyp, ContainerTreeModel::ColName) == QStringLiteral("ftyp"));
  REQUIRE(cell(model, ftyp, ContainerTreeModel::ColOffset) == QStringLiteral("0"));
  REQUIRE(model.data(mdat, ContainerTreeModel::OffsetRole).toULongLong() == 24U);
  REQUIRE(cell(model, mdat, ContainerTreeModel::ColName) == QStringLiteral("mdat"));
  REQUIRE(cell(model, mdat, ContainerTreeModel::ColSummary).startsWith(QStringLiteral("(not parsed)")));
  // mdat is never expanded or read (§11.3.7 Performance).
  REQUIRE_FALSE(model.hasChildren(mdat));
  REQUIRE_FALSE(model.requestExpand(mdat));
  REQUIRE(cell(model, ftyp, ContainerTreeModel::ColSummary).startsWith(QStringLiteral("isom")));
  // moov is decoded eagerly: its children are there without an expand.
  REQUIRE(model.hasChildren(moov));
  REQUIRE(model.rowCount(moov) == 2);
  const QModelIndex tkhd = model.indexOfPath(QStringLiteral("moov/trak/tkhd"));
  REQUIRE(tkhd.isValid());
  REQUIRE(model.indexOfPath(QStringLiteral("moov/trak[0]/tkhd")) == tkhd);
  REQUIRE(cell(model, tkhd, ContainerTreeModel::ColVersionFlags) == QStringLiteral("v0 · 0x000003"));
  REQUIRE(cell(model, tkhd, ContainerTreeModel::ColSummary).startsWith(QStringLiteral("16")));
  REQUIRE(model.data(tkhd, ContainerTreeModel::PathRole).toString() == QStringLiteral("moov/trak/tkhd"));
  REQUIRE(model.parent(tkhd).parent() == moov);
  REQUIRE_FALSE(model.indexOfPath(QStringLiteral("moov/trak[1]")).isValid());
}

TEST_CASE("Container tree: a header-only moof expands lazily in a job and inserts its children",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(fragmented_file());
  JobsModel jobs;
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.setSource(f.source, QStringLiteral("owner-1"));
  REQUIRE(model.state() == QStringLiteral("loading"));
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5000ms));

  const QModelIndex moof = model.indexOfPath(QStringLiteral("moof[1]"));
  REQUIRE(moof.isValid());
  REQUIRE(model.data(moof, ContainerTreeModel::UnexpandedRole).toBool());
  REQUIRE(model.hasChildren(moof));
  const int before = model.rowCount(moof);
  REQUIRE(model.indexOfPath(QStringLiteral("moof[1]/traf")) == QModelIndex());
  REQUIRE(cell(model, moof, ContainerTreeModel::ColSummary).startsWith(QStringLiteral("(not expanded)")));

  const QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
  QSignalSpy expanded(&model, &ContainerTreeModel::expanded);
  const QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
  REQUIRE(model.requestExpand(moof));
  REQUIRE(model.data(moof, ContainerTreeModel::PendingRole).toBool());
  REQUIRE(model.requestExpand(moof));  // a second open while pending starts no second job
  REQUIRE(testing::spin_until([&] { return expanded.count() == 1; }, 5000ms));
  REQUIRE(reset.count() == 0);  // the view keeps its state: rows are inserted, not reset
  const QModelIndex again = model.indexOfPath(QStringLiteral("moof[1]"));
  REQUIRE(expanded.at(0).at(0).value<QModelIndex>() == again);
  REQUIRE_FALSE(model.data(again, ContainerTreeModel::PendingRole).toBool());
  REQUIRE_FALSE(model.data(again, ContainerTreeModel::UnexpandedRole).toBool());
  REQUIRE(model.rowCount(again) > before);
  const QModelIndex tfdt = model.indexOfPath(QStringLiteral("moof[1]/traf/tfdt"));
  REQUIRE(tfdt.isValid());
  // The other moof stays header-only (only the opened box was expanded).
  REQUIRE(model.data(model.indexOfPath(QStringLiteral("moof[0]")), ContainerTreeModel::UnexpandedRole).toBool());
  REQUIRE(inserted.count() >= 1);
  // A loaded box needs no expand job.
  REQUIRE_FALSE(model.requestExpand(again));
}

TEST_CASE("Container tree: bytes selected elsewhere mark the containing box; a click selects the box",
          "[fast][gui][container]") {
  testing::qt_app();
  const fx::Mp4 mp4 = fx::make_mp4();
  const OpenFile f(mp4.bytes);
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  model.setSource(f.source);
  const QModelIndex stsz = model.indexOfPath(QStringLiteral("moov/trak/mdia/minf/stbl/stsz"));
  REQUIRE(stsz.isValid());
  const auto at = model.data(stsz, ContainerTreeModel::OffsetRole).toULongLong();
  const QSignalSpy current(&model, &ContainerTreeModel::currentChanged);
  selection.setBytes(ByteSpan{at + 10U, 2}, QStringLiteral("hex"));
  REQUIRE(current.count() == 1);
  REQUIRE(model.current_path() == QStringLiteral("moov/trak/mdia/minf/stbl/stsz"));
  // A click here makes the box current and selects its bytes (Hex highlights the box).
  REQUIRE(model.selectByPath(QStringLiteral("moov/trak/tkhd")));
  REQUIRE(model.current_size() == 92U);  // 8-byte header + the 84-byte version 0 payload
  REQUIRE(static_cast<std::uint64_t>(selection.byte_offset()) == model.current_offset());
  REQUIRE(static_cast<std::uint64_t>(selection.byte_length()) == 92U);
}

TEST_CASE("Container tree: elementary streams, expand failures and closing", "[fast][gui][container]") {
  testing::qt_app();
  ContainerTreeModel model;
  REQUIRE(model.state() == QStringLiteral("none"));
  model.setSource(std::make_shared<EmptySource>());
  REQUIRE(model.state() == QStringLiteral("elementary"));  // the §11.8 "no container" sentence
  REQUIRE(model.rowCount() == 0);

  const OpenFile f(fragmented_file());
  model.setSource(std::make_shared<FailingSource>(f.source));
  REQUIRE(model.state() == QStringLiteral("ready"));
  const QModelIndex moof = model.indexOfPath(QStringLiteral("moof[0]"));
  REQUIRE(model.requestExpand(moof));
  REQUIRE_FALSE(model.error_text().isEmpty());
  REQUIRE(model.state() == QStringLiteral("ready"));
  REQUIRE_FALSE(model.data(model.indexOfPath(QStringLiteral("moof[0]")), ContainerTreeModel::PendingRole).toBool());

  // The real core: Annex B and IVF. Only a format without boxes is "elementary".
  for (const char* name : {"h264.264", "hevc.265"}) {
    const OpenFile es(name);
    model.setSource(es.source);
    INFO(name);
    REQUIRE(model.state() == QStringLiteral("elementary"));
    REQUIRE(model.format() == QStringLiteral("annexb"));
  }
  {
    const OpenFile ivf("av1.ivf");
    model.setSource(ivf.source);
    REQUIRE(model.state() == QStringLiteral("ready"));
    REQUIRE(model.indexOfPath(QStringLiteral("IVF ")).isValid());
    model.setSource(nullptr);
  }

  // A damaged MP4 (moov cut short) never claims to have no container.
  {
    const fx::Mp4 mp4 = fx::make_mp4();
    fx::Bytes cut(mp4.bytes.begin(), mp4.bytes.end() - 40);
    const OpenFile damaged(cut);
    model.setSource(damaged.source);
    REQUIRE(model.state() != QStringLiteral("elementary"));
    model.setSource(nullptr);
  }

  // A detached source (the file closed) reads nothing.
  f.source->detach();
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("error"));
  model.setSource(nullptr);
  REQUIRE(model.state() == QStringLiteral("none"));
  REQUIRE(model.current_path().isEmpty());
}
