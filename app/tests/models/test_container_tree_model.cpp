// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ContainerTreeModel and FieldTableModel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460a/b/c/e/g). The tree comes from the
// real core (ovt_container_open over a small MP4 written to a temporary file, or a fixture opened through the app's
// session chain), so the lazy expansion and the field spans are the ones the application gets.

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "copy_as_json.h"
#include "demux/mp4_fixture.h"
#include "fb_round_trip.h"
#include "models/analysis_host.h"
#include "models/container_tree_model.h"
#include "models/edit_list_model.h"
#include "models/field_table_model.h"
#include "models/fragment_model.h"
#include "models/hex_model.h"
#include "models/jobs_model.h"
#include "models/sample_table_model.h"
#include "models/selection_model.h"
#include "ovt/container.h"
#include "ovt/io.h"
#include "project.h"
#include "qt_test_app.h"
#include "stream_session.h"
#include "test_support/corpus.h"

namespace {

using namespace ovt::app;  // NOLINT(google-build-using-namespace): test file
using namespace std::chrono_literals;
namespace fx = ovt::test::demux_fixture;

// The file and container handles of one test, closed in reverse order.
struct OpenFile {
  QTemporaryFile tmp;
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  std::shared_ptr<ContainerGuard> source;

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
    source = std::make_shared<ContainerGuard>(container);
  }
  OpenFile(const OpenFile&) = delete;
  OpenFile& operator=(const OpenFile&) = delete;
  OpenFile(OpenFile&&) = delete;
  OpenFile& operator=(OpenFile&&) = delete;
  ~OpenFile() {
    source->invalidate();
    ovt_container_close(container);
    ovt_file_close(file);
  }
};

QString cell(const ContainerTreeModel& model, const QModelIndex& index, int column) {
  return model.data(model.index(index.row(), column, index.parent())).toString();
}

QVariant hex_cell(const HexModel& model, std::uint64_t offset, int role) {
  return model.data(model.index(model.rowOfOffset(static_cast<qlonglong>(offset)),
                                HexModel::ColByte0 + static_cast<int>(offset % 16)),
                    role);
}

// The application chain (Project, JobsModel, StreamSessions) with a Container and a Hex panel on one Selection.
struct ContainerApp {
  QTemporaryDir dir;
  Project project{dir.filePath(QStringLiteral("cfg"))};
  JobsModel jobs{2};
  AnalysisHost host{nullptr};
  SelectionModel selection;
  StreamSessions sessions{coreStreamApi()};
  HexModel hex;
  ContainerTreeModel boxes;

  ContainerApp() {
    sessions.bind(&project, &jobs, &host, &selection);
    hex.setSessions(&sessions);
    hex.set_selection(&selection);
    boxes.set_selection(&selection);
    boxes.set_jobs(&jobs);
    boxes.set_sessions(&sessions);
  }
  void open(const char* fixture) {
    project.openAs(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + fixture,
                   Project::Distorted);
    const QString id = project.files().constLast().id;
    StreamSession* session = sessions.session(id);
    REQUIRE(session != nullptr);
    REQUIRE(testing::spin_until([&] { return session->state() != StreamSession::State::Indexing; }, 20s));
    project.setActiveFile(id);
    REQUIRE(testing::spin_until([&] { return boxes.state() == QStringLiteral("ready"); }, 20s));
  }
};

// Every top-level moof is a Fragments row, and each row's base decode time is the tfdt the Boxes tree decoded for that
// moof (an oracle independent of the core's FragmentTimeline). Returns the base decode times.
std::vector<std::uint64_t> check_fragments(ContainerTreeModel& model, int track) {
  model.loadFragments(track);
  const FragmentModel& fragments = *model.fragments();
  int moofs = 0;
  for (int row = 0; row < model.rowCount(); ++row) {
    moofs += cell(model, model.index(row, 0), ContainerTreeModel::ColName) == QStringLiteral("moof") ? 1 : 0;
  }
  REQUIRE(moofs > 0);
  REQUIRE(fragments.rowCount() == moofs);
  std::vector<std::uint64_t> times;
  for (int k = 0; k < moofs; ++k) {
    INFO("moof " << k);
    const QString moof = moofs == 1 ? QStringLiteral("moof") : QStringLiteral("moof[%1]").arg(k);
    REQUIRE(fragments.data(fragments.index(k, 0), FragmentModel::MoofOffsetRole).toULongLong() ==
            model.data(model.indexOfPath(moof), ContainerTreeModel::OffsetRole).toULongLong());
    if (!model.indexOfPath(moof + QStringLiteral("/traf/tfdt")).isValid()) {
      model.requestExpand(model.indexOfPath(moof));  // a header-only moof
    }
    REQUIRE(model.selectByPath(moof + QStringLiteral("/traf/tfdt")));
    const QModelIndex field = model.fields()->indexOfPath(QStringLiteral("baseMediaDecodeTime"));
    const QString text = model.fields()->data(model.fields()->index(field.row(), FieldTableModel::ColValue)).toString();
    const std::uint64_t tfdt =
        text.section(QLatin1Char('('), 0, 0).remove(QRegularExpression(QStringLiteral("\\D"))).toULongLong();
    INFO("tfdt text " << text.toStdString());
    REQUIRE(fragments.base_decode_time(k) == tfdt);
    times.push_back(tfdt);
  }
  return times;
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

// §14.12 tst_ContainerTreeModel (WI-1.576 part d, #1535 G4): every level's rows tile their parent's payload, the
// size role closes the file, and select() moves currentOffset/currentSize to the row's span.
TEST_CASE("Container tree: rows per level tile their parent; select() sets the current span",
          "[fast][gui][container]") {
  testing::qt_app();
  const fx::Mp4 mp4 = fx::make_mp4();
  const OpenFile f(mp4.bytes);
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  const auto offset = [&](const QModelIndex& i) { return model.data(i, ContainerTreeModel::OffsetRole).toULongLong(); };
  const auto size = [&](const QModelIndex& i) { return model.data(i, ContainerTreeModel::SizeRole).toULongLong(); };

  // Top level: ftyp (24 bytes), mdat, moov, back to back to the end of the file.
  REQUIRE(model.rowCount() == 3);
  REQUIRE(size(model.index(0, 0)) == 24U);
  qulonglong end = 0;
  for (int row = 0; row < model.rowCount(); ++row) {
    const QModelIndex box = model.index(row, 0);
    CHECK(offset(box) == end);
    end = offset(box) + size(box);
  }
  REQUIRE(end == mp4.bytes.size());

  // Each container on the path to stbl: its children start after its 8-byte header, follow one another, and end
  // with it.
  const std::array<QString, 5> path{QStringLiteral("moov"), QStringLiteral("moov/trak"),
                                    QStringLiteral("moov/trak/mdia"), QStringLiteral("moov/trak/mdia/minf"),
                                    QStringLiteral("moov/trak/mdia/minf/stbl")};
  for (const QString& p : path) {
    INFO(p.toStdString());
    const QModelIndex parent = model.indexOfPath(p);
    REQUIRE(parent.isValid());
    REQUIRE(model.rowCount(parent) > 0);
    qulonglong next = offset(parent) + 8U;
    for (int row = 0; row < model.rowCount(parent); ++row) {
      const QModelIndex child = model.index(row, 0, parent);
      CHECK(model.parent(child) == parent);
      CHECK(model.data(child, ContainerTreeModel::PathRole).toString().startsWith(p + QLatin1Char('/')));
      CHECK(offset(child) == next);
      next = offset(child) + size(child);
    }
    CHECK(next == offset(parent) + size(parent));
  }

  // select() on an index (the view's click) makes that row current: its span, its path, one notification.
  const QModelIndex stsz = model.indexOfPath(QStringLiteral("moov/trak/mdia/minf/stbl/stsz"));
  REQUIRE(stsz.isValid());
  const QSignalSpy current(&model, &ContainerTreeModel::currentChanged);
  model.select(stsz);
  REQUIRE(current.count() == 1);
  CHECK(model.current_path() == QStringLiteral("moov/trak/mdia/minf/stbl/stsz"));
  CHECK(model.current_offset() == offset(stsz));
  CHECK(model.current_size() == size(stsz));
  CHECK(model.property("currentOffset").toULongLong() == offset(stsz));
  CHECK(model.property("currentSize").toULongLong() == size(stsz));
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
    const fx::Bytes cut(mp4.bytes.begin(), mp4.bytes.end() - 40);
    const OpenFile damaged(cut);
    model.setSource(damaged.source);
    REQUIRE(model.state() != QStringLiteral("elementary"));
    model.setSource(nullptr);
  }

  // The same guard serves the Hex panel's bytes; once the file closes, it reads nothing.
  std::array<std::uint8_t, 8> head{};
  REQUIRE(f.source->read(0, head.data(), head.size()) == head.size());
  REQUIRE(std::string(std::next(head.begin(), 4), head.end()) == "ftyp");
  f.source->invalidate();
  REQUIRE(f.source->size() == 0);
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("error"));
  model.setSource(nullptr);
  REQUIRE(model.state() == QStringLiteral("none"));
  REQUIRE(model.current_path().isEmpty());
}

TEST_CASE("Container acceptance 2: clicking tkhd.duration highlights the field's bytes in Hex",
          "[fast][gui][container][hex]") {
  testing::qt_app();
  ContainerApp app;
  app.open("h264.mp4");
  REQUIRE(app.boxes.selectByPath(QStringLiteral("moov/trak/tkhd")));
  const std::uint64_t tkhd_at = app.boxes.current_offset();
  const std::uint64_t tkhd_size = app.boxes.current_size();
  REQUIRE(cell(app.boxes, app.boxes.indexOfPath(QStringLiteral("moov/trak/tkhd")), ContainerTreeModel::ColVersionFlags)
              .startsWith(QStringLiteral("v0")));
  // Hex gets the box bands and the current box through the session: Box scope shows exactly tkhd.
  REQUIRE(app.hex.lookup(static_cast<qlonglong>(tkhd_at + 8U)).value(QStringLiteral("box")).toInt() >= 0);
  app.hex.set_scope(HexModel::ScopeBox);
  REQUIRE(app.hex.rowOfOffset(static_cast<qlonglong>(tkhd_at)) == 0);
  REQUIRE(app.hex.rowOfOffset(static_cast<qlonglong>(tkhd_at + tkhd_size)) == -1);
  app.hex.set_scope(HexModel::ScopeUnit);

  FieldTableModel* fields = app.boxes.fields();
  REQUIRE(fields->box_path() == QStringLiteral("moov/trak/tkhd"));
  const QModelIndex duration = fields->indexOfPath(QStringLiteral("duration"));
  REQUIRE(duration.isValid());
  // Version 0 tkhd: header 8, version/flags 4, creation 4, modification 4, track_ID 4, reserved 4 → duration at +28.
  REQUIRE(fields->data(fields->index(duration.row(), FieldTableModel::ColBits, duration.parent())).toString() ==
          QStringLiteral("224:32"));
  fields->select(duration, QStringLiteral("container"));

  REQUIRE(app.selection.is_container_field());
  REQUIRE(app.selection.field_path() == QStringLiteral("moov/trak/tkhd/duration"));
  REQUIRE(static_cast<std::uint64_t>(app.selection.bit_offset()) == (tkhd_at + 28U) * 8U);
  REQUIRE(static_cast<std::uint64_t>(app.selection.byte_offset()) == tkhd_at + 28U);
  REQUIRE(app.selection.byte_length() == 4);
  // Hex leaves Unit scope for file offsets and highlights exactly the four bytes of the field, whole.
  REQUIRE(app.hex.scope() == HexModel::ScopeFile);
  for (std::uint64_t off = tkhd_at + 26U; off < tkhd_at + 34U; ++off) {
    INFO("offset " << off);
    const bool inside = off >= tkhd_at + 28U && off < tkhd_at + 32U;
    REQUIRE(hex_cell(app.hex, off, HexModel::HighlightRole).toInt() == (inside ? 0xFF : 0));
  }
  REQUIRE(app.boxes.current_path() == QStringLiteral("moov/trak/tkhd"));  // the field's own box stays current
}

TEST_CASE("Container field: the §11.4.1 rules and a field that starts inside a byte", "[fast][gui][container][hex]") {
  testing::qt_app();
  SelectionModel selection;
  HexModel hex;
  hex.set_selection(&selection);
  hex.openBytes(QByteArray(64, '\0'));
  selection.setSample(3, QStringLiteral("test"));
  // 3 bits at bits 21..23 (inside byte 2), then a field that crosses a byte boundary.
  selection.setContainerField(QStringLiteral("moov/x/flag"), BitSpan{21, 3}, QStringLiteral("test"));
  REQUIRE(selection.is_container_field());
  REQUIRE(selection.unit_index() == -1);
  REQUIRE(selection.sample_index() == -1);
  REQUIRE(hex_cell(hex, 2, HexModel::HighlightRole).toInt() == 0x07);
  REQUIRE(hex_cell(hex, 3, HexModel::HighlightRole).toInt() == 0);
  selection.setContainerField(QStringLiteral("moov/x/span"), BitSpan{36, 8}, QStringLiteral("test"));
  REQUIRE(selection.byte_offset() == 4);
  REQUIRE(selection.byte_length() == 2);
  REQUIRE(hex_cell(hex, 4, HexModel::HighlightRole).toInt() == 0x0F);
  REQUIRE(hex_cell(hex, 5, HexModel::HighlightRole).toInt() == 0xF0);
  // setField without a unit and setContainerField without bits are no-ops.
  const QSignalSpy changed(&selection, &SelectionModel::changed);
  selection.setField(-1, QStringLiteral("slice_header/x"), BitSpan{8, 8}, QStringLiteral("test"));
  selection.setContainerField(QStringLiteral("moov/x/none"), BitSpan{8, 0}, QStringLiteral("test"));
  REQUIRE(changed.isEmpty());
  REQUIRE(selection.field_path() == QStringLiteral("moov/x/span"));
  // Every other setter ends the container field.
  const auto again = [&] {
    selection.setContainerField(QStringLiteral("moov/x/span"), BitSpan{36, 8}, QStringLiteral("test"));
    REQUIRE(selection.is_container_field());
  };
  selection.setBytes(ByteSpan{1, 2}, QStringLiteral("test"));
  REQUIRE_FALSE(selection.is_container_field());
  again();
  selection.setUnit(0, QStringLiteral("test"));
  REQUIRE_FALSE(selection.is_container_field());
  again();
  selection.setFrame(FrameId{}, QStringLiteral("test"));
  REQUIRE_FALSE(selection.is_container_field());
  again();
  selection.setSample(1, QStringLiteral("test"));
  REQUIRE_FALSE(selection.is_container_field());
}

TEST_CASE("Container tabs: the Tracks row of an Annex B stream says codec H264 and duration unknown (#1669)",
          "[fast][gui][container]") {
  testing::qt_app();
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  const OpenFile f("h264.264");  // elementary stream: one track, no sample entry, no container clock
  model.setSource(f.source);
  const TrackTableModel& tracks = *model.tracks();
  REQUIRE(tracks.rowCount() == 1);
  CHECK(tracks.data(tracks.index(0, TrackTableModel::ColHandler)).toString() == QStringLiteral("vide"));
  CHECK(tracks.data(tracks.index(0, TrackTableModel::ColCodec)).toString() == QStringLiteral("H264"));
  CHECK(tracks.data(tracks.index(0, TrackTableModel::ColDuration)).toString() == QObject::tr("unknown"));
  CHECK(tracks.data(tracks.index(0, TrackTableModel::ColSize)).toString().isEmpty());
}

TEST_CASE("Container tabs: Tracks lists the tracks; Fragments lists every moof with its tfdt",
          "[fast][gui][container]") {
  testing::qt_app();
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  const QString path = QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264_frag.mp4");
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  const QByteArray bytes = file.readAll();
  const OpenFile f(fx::Bytes(bytes.begin(), bytes.end()));
  model.setSource(f.source);
  const TrackTableModel& tracks = *model.tracks();
  REQUIRE(tracks.rowCount() == 1);
  REQUIRE(tracks.data(tracks.index(0, TrackTableModel::ColHandler)).toString() == QStringLiteral("vide"));
  REQUIRE(tracks.data(tracks.index(0, TrackTableModel::ColCodec)).toString().startsWith(QStringLiteral("avc1")));
  REQUIRE(tracks.data(tracks.index(0, TrackTableModel::ColSize)).toString() == QStringLiteral("64×48"));
  // A Tracks row click makes the trak box current.
  REQUIRE(model.selectBoxAt(tracks.data(tracks.index(0, 0), TrackTableModel::TrakOffsetRole).toULongLong()));
  REQUIRE(model.current_path() == QStringLiteral("moov/trak"));

  const std::vector<std::uint64_t> times = check_fragments(model, 0);
  REQUIRE(times.size() > 1);
  REQUIRE(std::is_sorted(times.begin(), times.end()));
  // A Fragments row click makes the moof current.
  REQUIRE(model.selectBoxAt(
      model.fragments()->data(model.fragments()->index(1, 0), FragmentModel::MoofOffsetRole).toULongLong()));
  REQUIRE(model.current_path() == QStringLiteral("moof[1]"));
  // A track without fragments, and a source without a file, give no rows.
  model.loadFragments(5);
  REQUIRE(model.fragments()->rowCount() == 0);
  model.setSource(nullptr);
  REQUIRE(tracks.rowCount() == 0);
}

// A source whose fragments() for track 0 waits for a gate, so a later request can finish first.
class GatedSource final : public ContainerSource {
 public:
  explicit GatedSource(std::shared_ptr<ContainerSource> inner) : inner_(std::move(inner)) {}
  std::vector<std::uint8_t> tree() override { return inner_->tree(); }
  ovt_status expand(std::uint64_t box_offset) override { return inner_->expand(box_offset); }
  std::vector<std::uint8_t> fragments(int track) override {
    if (track == 0) {
      gate_.wait();
    }
    auto bytes = inner_->fragments(track);
    if (track == 0) {
      gated_done = true;
    }
    return bytes;
  }
  void open() { opened_.set_value(); }
  std::atomic<bool> gated_done{false};

 private:
  std::shared_ptr<ContainerSource> inner_;
  std::promise<void> opened_;
  std::shared_future<void> gate_ = opened_.get_future().share();
};

TEST_CASE("Container tabs: a slower job for an earlier track does not replace the later track's fragments",
          "[fast][gui][container]") {
  testing::qt_app();
  const QString path = QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264_frag.mp4");
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  const QByteArray bytes = file.readAll();
  const OpenFile f(fx::Bytes(bytes.begin(), bytes.end()));
  auto gated = std::make_shared<GatedSource>(f.source);
  JobsModel jobs{2};
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.setSource(gated);
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5000ms));
  const FragmentModel& fragments = *model.fragments();
  model.loadFragments(0);  // waits at the gate
  model.loadFragments(5);  // no such track: finishes first with no rows
  REQUIRE(testing::spin_until([&] { return !fragments.loading(); }, 5000ms));
  REQUIRE(fragments.track() == 5);
  gated->open();
  REQUIRE(testing::spin_until([&] { return gated->gated_done.load(); }, 5000ms));
  testing::spin_until([] { return false; }, 300ms);  // let track 0's completion arrive
  CHECK(fragments.track() == 5);
  CHECK(fragments.rowCount() == 0);
  CHECK_FALSE(fragments.loading());
}

TEST_CASE("Container acceptance 1: syn_mp4_frag_cmaf lists every moof with the right base decode time",
          "[gui][container][needs-corpus]") {
  testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_mp4_frag_cmaf");
  QFile file(QString::fromStdString(clip.string()));
  REQUIRE(file.open(QIODevice::ReadOnly));
  const QByteArray bytes = file.readAll();
  const OpenFile f(fx::Bytes(bytes.begin(), bytes.end()));
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.tracks()->rowCount() == 1);
  const std::vector<std::uint64_t> times = check_fragments(model, 0);
  // Recipe 21: three RAP-aligned segments of 20 frames at 30 fps, back to back from 0.
  REQUIRE(times.size() == 3);
  const std::uint64_t timescale = model.tracks()
                                      ->data(model.tracks()->index(0, TrackTableModel::ColTimescale))
                                      .toString()
                                      .remove(QRegularExpression(QStringLiteral("\\D")))
                                      .toULongLong();
  for (std::size_t k = 0; k < times.size(); ++k) {
    INFO("segment " << k);
    REQUIRE(times[k] == k * 20U * timescale / 30U);
  }
}

// ---- WI-1.460e: the Samples tab, and the Tracks tab's totals for fragmented tracks (#1466) -------------------------

namespace samples_tab {

fx::Bytes read_fixture(const char* name) {
  QFile file(QString::fromUtf8(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/") + QString::fromUtf8(name));
  REQUIRE(file.open(QIODevice::ReadOnly));
  const QByteArray bytes = file.readAll();
  return {bytes.begin(), bytes.end()};
}

void put_u32(fx::Bytes& b, std::size_t at, std::uint32_t v) {
  for (std::size_t i = 0; i < 4; ++i) {
    b[at + i] = static_cast<std::uint8_t>(v >> (24U - (8U * i)));
  }
}

std::uint32_t get_u32(const fx::Bytes& b, std::size_t at) {
  return (std::uint32_t{b[at]} << 24U) | (std::uint32_t{b[at + 1]} << 16U) | (std::uint32_t{b[at + 2]} << 8U) |
         std::uint32_t{b[at + 3]};
}

// h264_frag.mp4 (4 moofs × 3 samples of 512 ticks at 12 800 Hz, movie timescale 1000, no mehd) with a version-0
// mehd declaring `declared` movie ticks inserted as mvex's first child: moov at 28, mvex at 654 (fixture layout).
fx::Bytes frag_with_mehd(std::uint32_t declared) {
  fx::Bytes b = read_fixture("h264_frag.mp4");
  REQUIRE(get_u32(b, 654 + 4) == 0x6D766578U);  // "mvex"
  fx::Bytes mehd(16, 0);
  put_u32(mehd, 0, 16);
  put_u32(mehd, 4, 0x6D656864U);  // "mehd"
  put_u32(mehd, 12, declared);
  b.insert(b.begin() + 662, mehd.begin(), mehd.end());
  put_u32(b, 28, get_u32(b, 28) + 16);
  put_u32(b, 654, get_u32(b, 654) + 16);
  return b;
}

// The inner source, except that every SampleTable read fails: the fragments are never summed.
class NoSamplesSource final : public ContainerSource {
 public:
  explicit NoSamplesSource(std::shared_ptr<ContainerSource> inner) : inner_(std::move(inner)) {}
  std::vector<std::uint8_t> tree() override { return inner_->tree(); }
  ovt_status expand(std::uint64_t box_offset) override { return inner_->expand(box_offset); }

 private:
  std::shared_ptr<ContainerSource> inner_;
};

QString cell(const TrackTableModel& tracks, int column, int role = Qt::DisplayRole) {
  return tracks.data(tracks.index(0, column), role).toString();
}

}  // namespace samples_tab

TEST_CASE("Container Samples tab: rows equal ovt_container_sample_table, and a row click selects the sample",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f("h264.mp4");
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));

  ovt_Buffer buffer{nullptr, 0};
  REQUIRE(ovt_container_sample_table(f.container, 0, 0, 0, &buffer) == OVT_OK);
  const std::vector<std::uint8_t> oracle_bytes(buffer.data,
                                               std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  flatbuffers::Verifier verifier(oracle_bytes.data(), oracle_bytes.size());
  REQUIRE(verifier.VerifyBuffer<ovt::fb::SampleTable>(nullptr));
  const auto* oracle = flatbuffers::GetRoot<ovt::fb::SampleTable>(oracle_bytes.data());
  REQUIRE(oracle->count() > 1);

  model.loadSamples(0);
  const SampleTableModel& samples = *model.samples();
  REQUIRE_FALSE(samples.loading());
  REQUIRE(samples.track() == 0);
  REQUIRE(static_cast<std::uint64_t>(samples.rowCount()) == oracle->count());
  const auto text = [&](int row, int column) { return samples.data(samples.index(row, column)).toString(); };
  const auto number = [](std::uint64_t v) { return QString::number(v); };
  for (int row = 0; row < samples.rowCount(); ++row) {
    const auto i = static_cast<flatbuffers::uoffset_t>(row);
    INFO("sample " << row);
    CHECK(text(row, SampleTableModel::ColIndex) == number(i));
    CHECK(samples.data(samples.index(row, 0), SampleTableModel::OffsetRole).toULongLong() == oracle->offset()->Get(i));
    CHECK(samples.data(samples.index(row, 0), SampleTableModel::SizeRole).toULongLong() == oracle->size()->Get(i));
    CHECK(text(row, SampleTableModel::ColSize).remove(QChar(0x2009)) == number(oracle->size()->Get(i)));
    CHECK(text(row, SampleTableModel::ColDts).remove(QChar(0x2009)) == QString::number(oracle->dts()->Get(i)));
    CHECK(text(row, SampleTableModel::ColCts).remove(QChar(0x2009)) ==
          QString::number(oracle->dts()->Get(i) + oracle->cts_offset()->Get(i)));
    CHECK(text(row, SampleTableModel::ColDuration).remove(QChar(0x2009)) == number(oracle->duration()->Get(i)));
    CHECK(text(row, SampleTableModel::ColSync).isEmpty() == !oracle->is_sync()->Get(i));
    CHECK(text(row, SampleTableModel::ColChunk).remove(QChar(0x2009)) == number(oracle->chunk_index()->Get(i)));
  }
  CHECK(text(0, SampleTableModel::ColSync) == QStringLiteral("sync"));

  // A row click: no stream index here, so the sample's bytes are the selection.
  selection.setSource(QStringLiteral("test"), 0, QStringLiteral("test"));
  model.selectSample(0, 1);
  CHECK(selection.byte_range().offset == oracle->offset()->Get(1));
  CHECK(selection.byte_range().length == oracle->size()->Get(1));
  // A track without samples, and a closed source, give no rows.
  model.loadSamples(5);
  CHECK(samples.rowCount() == 0);
  model.setSource(nullptr);
  CHECK(samples.track() == -1);
}

TEST_CASE("Container acceptance e-1: a fragmented track's Samples and Duration count every trun (#1466)",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(samples_tab::read_fixture("h264_frag.mp4"));
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  const TrackTableModel& tracks = *model.tracks();
  REQUIRE(tracks.rowCount() == 1);
  // 4 moofs × 3 trun samples, none in stsz; 12 × 512 ticks at 12 800 Hz.
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColSamples) == QStringLiteral("12 (incl. fragments)"));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration) == QStringLiteral("0.480 s (incl. fragments)"));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColBitrate).endsWith(QStringLiteral("kb/s (incl. fragments)")));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration, Qt::ToolTipRole).isEmpty());  // no mehd
  // The Samples tab lists the same 12, each in its moof.
  model.loadSamples(0);
  REQUIRE(model.samples()->rowCount() == 12);
  CHECK(model.samples()->data(model.samples()->index(11, SampleTableModel::ColChunk)).toString() ==
        QStringLiteral("moof[3]"));
}

TEST_CASE("Container acceptance e-2: a mehd that disagrees shows the summed duration and says so in the tooltip",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(samples_tab::frag_with_mehd(10000));  // 10 s at the movie timescale 1000, against 0.480 s summed
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  const TrackTableModel& tracks = *model.tracks();
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration) == QStringLiteral("0.480 s (incl. fragments)"));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration, Qt::ToolTipRole) ==
        QStringLiteral("mehd declares 10.000 s"));

  // Within one sample (512 / 12 800 s = 40 ms) of the sum: no tooltip.
  const OpenFile close(samples_tab::frag_with_mehd(500));
  model.setSource(close.source);
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration, Qt::ToolTipRole).isEmpty());
}

TEST_CASE("Container acceptance e-3: unread fragments show the moov part as a lower bound, or mehd's duration",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile plain(samples_tab::read_fixture("h264_frag.mp4"));
  ContainerTreeModel model;
  model.setSource(std::make_shared<samples_tab::NoSamplesSource>(plain.source));
  REQUIRE(model.state() == QStringLiteral("ready"));
  const TrackTableModel& tracks = *model.tracks();
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColSamples) == QStringLiteral("≥ 0 (fragments not all read)"));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration) == QStringLiteral("≥ 0.000 s"));

  const OpenFile declared(samples_tab::frag_with_mehd(10000));
  model.setSource(std::make_shared<samples_tab::NoSamplesSource>(declared.source));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColDuration) == QStringLiteral("10.000 s (mehd)"));
  CHECK(samples_tab::cell(tracks, TrackTableModel::ColSamples) == QStringLiteral("≥ 0 (fragments not all read)"));
}

// ---- #1480: byte reads and long container calls -------------------------------------------------------------------

TEST_CASE("Container guard: Hex byte reads do not wait for a container call in flight (#1480)",
          "[fast][gui][container][threads]") {
  const OpenFile f("h264.mp4");
  auto guard = std::make_shared<ContainerGuard>(f.container, f.file);
  std::array<std::uint8_t, 8> want{};
  REQUIRE(ovt_file_read(f.file, 0, want.data(), want.size(), nullptr) == OVT_OK);
  REQUIRE(guard->size() == ovt_file_size(f.file));
  {
    const auto held = guard->exclusive();  // stands for a long ovt_container_sample_table
    auto read = std::async(std::launch::async, [&] {
      std::array<std::uint8_t, 8> got{};
      return guard->read(0, got.data(), got.size()) == got.size() && got == want;
    });
    REQUIRE(read.wait_for(5s) == std::future_status::ready);
    CHECK(read.get());
  }

  // Container calls and byte reads from two threads at once (the TSan lane runs this).
  std::atomic<bool> reads_ok{true};
  auto reader = std::async(std::launch::async, [&] {
    for (int i = 0; i < 2000; ++i) {
      std::array<std::uint8_t, 8> got{};
      if (guard->read(0, got.data(), got.size()) != got.size() || got != want) {
        reads_ok = false;
      }
    }
  });
  std::atomic<bool> calls_ok{true};  // Catch2 assertions are not thread-safe: the threads only set flags
  auto caller = std::async(std::launch::async, [&] {
    for (int i = 0; i < 20; ++i) {
      if (guard->samples(0).empty() || guard->tree().empty()) {
        calls_ok = false;
      }
    }
  });
  reader.get();
  caller.get();
  CHECK(reads_ok);
  CHECK(calls_ok);

  guard->invalidate();
  std::array<std::uint8_t, 8> after{};
  CHECK(guard->read(0, after.data(), after.size()) == 0);
  CHECK(guard->size() == 0);
}

// ---- Edit list tab (WI-1.460g) -------------------------------------------------------------------------------------

namespace edit_list_tab {

struct Edit {
  std::uint32_t duration;
  std::int32_t media_time;  // -1: an empty edit
};

// make_mp4() (10 samples, one tick each, CTS = DTS, timescale 25 for movie and track) with an edts/elst after tkhd.
fx::Bytes with_edits(const std::vector<Edit>& edits) {
  fx::Bytes file = fx::make_mp4().bytes;
  fx::Bytes elst;
  fx::put32s(elst, {0, static_cast<std::uint32_t>(edits.size())});
  for (const Edit& e : edits) {
    fx::put32s(elst, {e.duration, static_cast<std::uint32_t>(e.media_time), 0x00010000});
  }
  const fx::Bytes edts = fx::box("edts", fx::box("elst", elst));
  const auto find = [&](std::string_view type) {
    const auto it = std::search(file.begin(), file.end(), type.begin(), type.end());
    REQUIRE(it != file.end());
    return static_cast<std::size_t>(it - file.begin()) - 4;  // the box's size field
  };
  const auto size_at = [&](std::size_t at) {
    return (std::uint32_t{file[at]} << 24U) | (std::uint32_t{file[at + 1]} << 16U) |
           (std::uint32_t{file[at + 2]} << 8U) | std::uint32_t{file[at + 3]};
  };
  const auto grow = [&](std::size_t at) {
    const std::uint32_t size = size_at(at) + static_cast<std::uint32_t>(edts.size());
    for (std::size_t k = 0; k < 4; ++k) {
      file[at + k] = static_cast<std::uint8_t>(size >> (24U - 8U * k));
    }
  };
  const std::size_t moov = find("moov");
  const std::size_t trak = find("trak");
  const std::size_t tkhd = find("tkhd");
  const std::size_t after_tkhd = tkhd + size_at(tkhd);
  grow(moov);  // moov is the last box, so no sample offset moves
  grow(trak);
  file.insert(file.begin() + static_cast<std::ptrdiff_t>(after_tkhd), edts.begin(), edts.end());
  return file;
}

QString text(const EditListModel& model, int row, int column) {
  return model.data(model.index(row, column)).toString().remove(QChar(0x2009));
}

}  // namespace edit_list_tab

TEST_CASE("Container Edit list tab: rows equal ovt_container_edit_list on h264.mp4", "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f("h264.mp4");
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));

  ovt_Buffer buffer{nullptr, 0};
  REQUIRE(ovt_container_edit_list(f.container, 0, nullptr, &buffer) == OVT_OK);
  const std::vector<std::uint8_t> oracle_bytes(buffer.data,
                                               std::next(buffer.data, static_cast<std::ptrdiff_t>(buffer.size)));
  ovt_buffer_free(&buffer);
  flatbuffers::Verifier verifier(oracle_bytes.data(), oracle_bytes.size());
  REQUIRE(verifier.VerifyBuffer<ovt::fb::EditList>(nullptr));
  const auto* oracle = flatbuffers::GetRoot<ovt::fb::EditList>(oracle_bytes.data());
  REQUIRE(oracle->segments() != nullptr);

  model.loadEditList(0);
  const EditListModel& list = *model.edit_list();
  REQUIRE_FALSE(list.loading());
  REQUIRE(list.track() == 0);
  CHECK(list.present());
  REQUIRE(static_cast<flatbuffers::uoffset_t>(list.rowCount()) == oracle->segments()->size());
  for (int row = 0; row < list.rowCount(); ++row) {
    INFO("segment " << row);
    const ovt::fb::EditSegment* seg = oracle->segments()->Get(static_cast<flatbuffers::uoffset_t>(row));
    using edit_list_tab::text;
    CHECK(text(list, row, EditListModel::ColKind) == QString::fromStdString(seg->kind()->str()));
    CHECK(text(list, row, EditListModel::ColMediaTime) == QString::number(seg->media_time()));
    CHECK(text(list, row, EditListModel::ColDuration) == QString::number(seg->segment_duration()));
    CHECK(text(list, row, EditListModel::ColRate) == QString::number(seg->media_rate()));
    CHECK(text(list, row, EditListModel::ColPresentation) ==
          QStringLiteral("%1 – %2").arg(seg->presentation_start()).arg(seg->presentation_end()));
    CHECK(list.data(list.index(row, 0), EditListModel::FirstSampleRole).toLongLong() == seg->first_sample());
    CHECK(list.data(list.index(row, 0), EditListModel::LastSampleRole).toLongLong() == seg->last_sample());
  }
  // h264.mp4's edit (media time 1024) removes exactly the initial composition delay: no sample is skipped.
  CHECK(oracle->negative_cts_compensation());
  CHECK(list.summary().contains(QStringLiteral("removes the initial composition delay")));
  CHECK(list.summary().remove(QChar(0x2009)).contains(QString::number(oracle->total_presentation_duration())));
  CHECK(edit_list_tab::text(list, 0, EditListModel::ColSkips).isEmpty());
  CHECK(list.findings().size() ==
        static_cast<qsizetype>(oracle->diagnostics() != nullptr ? oracle->diagnostics()->size() : 0));

  // A track without samples, and a closed source, give no rows.
  model.loadEditList(5);
  CHECK(list.rowCount() == 0);
  model.setSource(nullptr);
  CHECK(list.track() == -1);
}

TEST_CASE("Container Edit list tab: an empty edit, then a normal edit that skips samples at both ends",
          "[fast][gui][container]") {
  testing::qt_app();
  using edit_list_tab::text;
  // 2 ticks of nothing, then 5 ticks of the media from media time 3: samples 3..7 play, 0..2 and 8..9 do not.
  const OpenFile f(edit_list_tab::with_edits({{2, -1}, {5, 3}}));
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  model.loadEditList(0);
  const EditListModel& list = *model.edit_list();
  REQUIRE(list.rowCount() == 2);
  CHECK(list.present());
  CHECK(text(list, 0, EditListModel::ColKind) == QStringLiteral("empty"));
  CHECK(text(list, 0, EditListModel::ColMediaTime).isEmpty());
  CHECK(text(list, 0, EditListModel::ColSamples).isEmpty());
  CHECK(text(list, 0, EditListModel::ColSkips).isEmpty());
  CHECK(text(list, 0, EditListModel::ColPresentation) == QStringLiteral("0 – 2"));
  CHECK(text(list, 1, EditListModel::ColKind) == QStringLiteral("normal"));
  CHECK(text(list, 1, EditListModel::ColMediaTime) == QStringLiteral("3"));
  CHECK(text(list, 1, EditListModel::ColPresentation) == QStringLiteral("2 – 7"));
  CHECK(text(list, 1, EditListModel::ColSamples) == QStringLiteral("3 – 7"));
  CHECK(text(list, 1, EditListModel::ColSkips) == QStringLiteral("skips 3 sample(s), 2 at the end"));
  CHECK(list.summary().contains(QStringLiteral("Presentation duration 7 ")));
  CHECK(list.summary().contains(QStringLiteral("starts at media time 3 ")));

  // A row click selects the segment's first sample; an empty edit selects nothing.
  selection.setSource(QStringLiteral("test"), 0, QStringLiteral("test"));
  model.loadSamples(0);
  model.selectEditSegment(0, -1);
  CHECK(selection.byte_range().length == 0);
  model.selectEditSegment(0, list.data(list.index(1, 0), EditListModel::FirstSampleRole).toLongLong());
  const fx::Mp4 mp4 = fx::make_mp4();
  CHECK(selection.byte_range().offset == mp4.offsets.at(3));
  CHECK(selection.byte_range().length == mp4.sizes.at(3));
}

TEST_CASE("Container Edit list tab: a track without elst shows the implicit edit over every sample",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(fx::make_mp4().bytes);
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  model.loadEditList(0);
  const EditListModel& list = *model.edit_list();
  REQUIRE(list.rowCount() == 1);
  CHECK_FALSE(list.present());
  CHECK(edit_list_tab::text(list, 0, EditListModel::ColKind) == QStringLiteral("normal (implicit)"));
  CHECK(edit_list_tab::text(list, 0, EditListModel::ColSamples) == QStringLiteral("0 – 9"));
  CHECK(edit_list_tab::text(list, 0, EditListModel::ColSkips).isEmpty());
}

TEST_CASE("Container Edit list skips: unverifiable buffers give no counts; a dwell ends what was shown",
          "[fast][gui][container]") {
  CHECK(edit_list_skips({}, {}).empty());
  CHECK(edit_list_skips({1, 2, 3}, {4, 5, 6}).empty());
  // Hand-built EditList and SampleTable: 6 samples with CTS 0..5; normal 0..1, dwell on 3, normal 4..4.
  flatbuffers::FlatBufferBuilder lb;
  std::vector<flatbuffers::Offset<ovt::fb::EditSegment>> segs;
  const auto seg = [&](const char* kind, std::int64_t first, std::int64_t last) {
    segs.push_back(ovt::fb::CreateEditSegmentDirect(lb, 1, 0, 1.0, 0, 1, first, last, kind));
  };
  seg("normal", 0, 1);
  seg("dwell", 3, 3);
  seg("normal", 4, 4);
  lb.Finish(ovt::fb::CreateEditListDirect(lb, 1, &segs));
  const std::vector<std::uint8_t> list(lb.GetBufferPointer(), std::next(lb.GetBufferPointer(), lb.GetSize()));
  flatbuffers::FlatBufferBuilder tb;
  const std::vector<std::int64_t> dts{0, 1, 2, 3, 4, 5};
  const auto dts_vec = tb.CreateVector(dts);
  ovt::fb::SampleTableBuilder t(tb);
  t.add_count(6);
  t.add_dts(dts_vec);
  tb.Finish(t.Finish());
  const std::vector<std::uint8_t> samples(tb.GetBufferPointer(), std::next(tb.GetBufferPointer(), tb.GetSize()));
  const std::vector<SegmentSkips> skips = edit_list_skips(list, samples);
  REQUIRE(skips.size() == 3);
  CHECK(skips[0].before == 0);
  CHECK(skips[0].after == 0);
  CHECK(skips[1].before == 0);  // only normal segments skip
  CHECK(skips[2].before == 0);  // the dwell showed sample 3, so nothing lies between it and sample 4
  CHECK(skips[2].after == 1);   // sample 5
}

TEST_CASE("Container tree: Copy as JSON is the box's BoxNode table and it round-trips",
          "[fast][gui][container][copyjson]") {
  const fx::Mp4 mp4 = fx::make_mp4();
  const OpenFile f(mp4.bytes);
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  const QModelIndex moov = model.index(2, 0);
  const QString json = model.boxTableJson(moov);
  const auto back =
      ovt::app::testing::parse_back<ovt::fb::BoxNode>(json, ovt::model::SchemaId::Container, "ovt.fb.BoxNode");
  CHECK(back->fourcc == "moov");
  // JSON → table → JSON is the identity: nothing the copy printed is lost or invented by the schema.
  CHECK(ovt::app::fb_native_json<ovt::fb::BoxNode>(*back, ovt::fb::BoxNodeTypeTable()) == json);
  CHECK(model.boxTableJson(QModelIndex()).isEmpty());
}
