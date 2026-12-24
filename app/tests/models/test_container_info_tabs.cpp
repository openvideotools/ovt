// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Container panel's Encryption and HDR tabs and its box search (chapter 11 §11.3.7; WI-1.460d, #1433). Each tab
// is checked against an independent oracle: the fields the Boxes tree decodes from schm / tenc / pssh and colr / mdcv /
// clli of the same file (ovt_container_expand_all, then the ContainerTree), never the tab model's own source. The
// [fast] cases run on small files built here (the tree holds no encrypted or mdcv fixture); the [needs-corpus] case is
// the acceptance test on syn_mp4_cenc. WI-1.460f adds the context menu, Export box bytes and Validate.

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "demux/mp4_fixture.h"
#include "models/container_tree_model.h"
#include "models/diagnostics_model.h"
#include "models/encryption_model.h"
#include "models/hdr_metadata_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt/container.h"
#include "ovt/io.h"
#include "qt_test_app.h"
#include "test_support/corpus.h"

using namespace ovt::app;
using namespace std::chrono_literals;
namespace fx = ovt::test::demux_fixture;

namespace {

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
  explicit OpenFile(const std::string& path) { open(path); }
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

// One decoded field of the first box with this fourcc, from the fully expanded ContainerTree (the oracle).
struct OracleField {
  bool found = false;
  std::uint64_t u = 0;
  std::string s;
  std::vector<std::uint8_t> bytes;
};
// Appends `list` so that its first element is popped first (flatbuffers' reverse iterators do not satisfy libc++'s
// vector::insert).
template <typename T>
void push_reversed(std::vector<const T*>& stack, const flatbuffers::Vector<flatbuffers::Offset<T>>* list) {
  if (list == nullptr) {
    return;
  }
  const std::size_t at = stack.size();
  for (const T* item : *list) {
    stack.push_back(item);
  }
  std::reverse(stack.begin() + static_cast<std::ptrdiff_t>(at), stack.end());
}

OracleField oracle(const OpenFile& f, std::string_view fourcc, std::string_view name) {
  REQUIRE(ovt_container_expand_all(f.container, nullptr) == OVT_OK);
  const auto snapshot = verified_tree(f.source->tree());
  REQUIRE(snapshot != nullptr);
  std::vector<const ovt::fb::BoxNode*> boxes;
  push_reversed(boxes, snapshot->tree->root());
  while (!boxes.empty()) {
    const ovt::fb::BoxNode* box = boxes.back();
    boxes.pop_back();
    push_reversed(boxes, box->children());
    if (box->fourcc() == nullptr || box->fourcc()->string_view() != fourcc || box->fields() == nullptr) {
      continue;
    }
    std::vector<const ovt::fb::Field*> fields;
    push_reversed(fields, box->fields());
    while (!fields.empty()) {
      const ovt::fb::Field* field = fields.back();
      fields.pop_back();
      push_reversed(fields, field->children());
      if (field->name() != nullptr && field->name()->string_view() == name) {
        OracleField out{true, field->uvalue(), field->svalue() != nullptr ? field->svalue()->str() : std::string(), {}};
        if (field->bytes() != nullptr) {
          out.bytes.assign(field->bytes()->begin(), field->bytes()->end());
        }
        return out;
      }
    }
  }
  return {};
}

// The sizes of the box at `path` (fourccs from the top level) and of its ancestors grow by `child`'s size, and the
// child goes at the end of that box. The fixture's mdat precedes moov, so no sample offset moves.
std::size_t payload_start(std::string_view type) {
  if (type == "stsd") {
    return 8;  // full box header + entry_count
  }
  if (type == "avc1" || type == "encv") {
    return 78;  // VisualSampleEntry fields
  }
  return 0;
}
std::uint32_t be32(const fx::Bytes& b, std::size_t at) {
  return (std::uint32_t{b[at]} << 24U) | (std::uint32_t{b[at + 1]} << 16U) | (std::uint32_t{b[at + 2]} << 8U) |
         std::uint32_t{b[at + 3]};
}
void set_be32(fx::Bytes& b, std::size_t at, std::uint32_t v) {
  for (std::size_t i = 0; i < 4; ++i) {
    b[at + i] = static_cast<std::uint8_t>(v >> (24U - 8U * i));
  }
}
fx::Bytes append_child(fx::Bytes file, const std::vector<std::string_view>& path, const fx::Bytes& child) {
  std::size_t begin = 0;
  std::size_t end = file.size();
  std::vector<std::size_t> chain;
  for (const std::string_view type : path) {
    std::size_t at = begin;
    bool found = false;
    while (at + 8 <= end) {
      const std::uint32_t size = be32(file, at);
      if (std::string_view(reinterpret_cast<const char*>(&file[at + 4]), 4) == type) {  // NOLINT(*-reinterpret-cast)
        chain.push_back(at);
        begin = at + 8 + payload_start(type);
        end = at + size;
        found = true;
        break;
      }
      at += size;
    }
    REQUIRE(found);
  }
  for (const std::size_t at : chain) {
    set_be32(file, at, be32(file, at) + static_cast<std::uint32_t>(child.size()));
  }
  file.insert(file.begin() + static_cast<std::ptrdiff_t>(end), child.begin(), child.end());
  return file;
}
const std::vector<std::string_view> kEntry{"moov", "trak", "mdia", "minf", "stbl", "stsd", "avc1"};

fx::Bytes full_box(std::string_view type, std::uint32_t version_flags, const fx::Bytes& body) {
  fx::Bytes p;
  fx::put32(p, version_flags);
  p.insert(p.end(), body.begin(), body.end());
  return fx::box(type, p);
}

constexpr std::array<std::uint8_t, 16> kKid = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                               0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
constexpr std::array<std::uint8_t, 16> kWidevine = {0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6, 0x4a, 0xce,
                                                    0xa3, 0xc8, 0x27, 0xdc, 0xd5, 0x1d, 0x21, 0xed};

// The fixture's avc1 track as CENC: encv with sinf (frma avc1, schm cenc 1.0, schi/tenc with a default KID) and a
// version-1 Widevine pssh naming that KID in moov.
fx::Bytes encrypted_file() {
  fx::Bytes file = fx::make_mp4().bytes;
  fx::Bytes tenc;
  fx::put16(tenc, 0);  // reserved
  fx::put8(tenc, 1);   // default_isProtected
  fx::put8(tenc, 8);   // default_Per_Sample_IV_Size
  tenc.insert(tenc.end(), kKid.begin(), kKid.end());
  fx::Bytes frma;
  fx::put(frma, "avc1");
  fx::Bytes schm;
  fx::put(schm, "cenc");
  fx::put32(schm, 0x00010000);
  const fx::Bytes sinf = fx::box(
      "sinf", fx::cat({fx::box("frma", frma), full_box("schm", 0, schm), fx::box("schi", full_box("tenc", 0, tenc))}));
  file = append_child(file, kEntry, sinf);
  // avc1 → encv, in place.
  const std::string_view whole(reinterpret_cast<const char*>(file.data()), file.size());  // NOLINT(*-reinterpret-cast)
  const std::size_t at = whole.find("avc1", whole.find("stsd"));
  REQUIRE(at != std::string_view::npos);
  const std::string_view encv("encv");
  std::copy(encv.begin(), encv.end(), file.begin() + static_cast<std::ptrdiff_t>(at));
  fx::Bytes pssh;
  pssh.insert(pssh.end(), kWidevine.begin(), kWidevine.end());
  fx::put32(pssh, 1);
  pssh.insert(pssh.end(), kKid.begin(), kKid.end());
  fx::put32(pssh, 4);
  fx::put32(pssh, 0x08011201);
  return append_child(file, {"moov"}, full_box("pssh", 0x01000000, pssh));
}

// The fixture's avc1 entry with colr (nclx BT.2020 / PQ / BT.2020-NCL, limited), mdcv (P3-D65 display, 1000/0.005
// cd/m²) and clli (1000 / 400).
fx::Bytes hdr_file() {
  fx::Bytes colr;
  fx::put(colr, "nclx");
  fx::put16(colr, 9);
  fx::put16(colr, 16);
  fx::put16(colr, 9);
  fx::put8(colr, 0);
  fx::Bytes mdcv;
  for (const std::uint32_t v : {13250U, 34500U, 7500U, 3000U, 34000U, 16000U, 15635U, 16450U}) {
    fx::put16(mdcv, v);
  }
  fx::put32(mdcv, 10000000);
  fx::put32(mdcv, 50);
  fx::Bytes clli;
  fx::put16(clli, 1000);
  fx::put16(clli, 400);
  return append_child(fx::make_mp4().bytes, kEntry,
                      fx::cat({fx::box("colr", colr), fx::box("mdcv", mdcv), fx::box("clli", clli)}));
}

QString hex_of(const std::vector<std::uint8_t>& bytes) {
  return uuid_text(bytes.data(), bytes.size());
}

QString hdr_value(const HdrMetadataModel& hdr, const QString& item) {
  for (int r = 0; r < hdr.rowCount(); ++r) {
    const QModelIndex i = hdr.index(r, 0);
    if (hdr.data(i, HdrMetadataModel::ItemRole).toString() == item) {
      return hdr.data(i, HdrMetadataModel::ValueRole).toString();
    }
  }
  return {};
}

// The Encryption tab of track 0 equals the schm / tenc / pssh fields of the same file.
void check_encryption(ContainerTreeModel& model, const OpenFile& f) {
  model.loadEncryption(0);
  const EncryptionModel& enc = *model.encryption();
  REQUIRE(testing::spin_until([&] { return !enc.loading(); }, 10s));
  REQUIRE(enc.encrypted());
  const OracleField scheme = oracle(f, "schm", "scheme_type");
  REQUIRE(scheme.found);
  CHECK(enc.value(QStringLiteral("Scheme"), QStringLiteral("Scheme type")) == QString::fromStdString(scheme.s));
  const OracleField kid = oracle(f, "tenc", "default_KID");
  REQUIRE(kid.found);
  CHECK(enc.value(QStringLiteral("Scheme"), QStringLiteral("Default KID")) == hex_of(kid.bytes));
  const OracleField system = oracle(f, "pssh", "SystemID");
  REQUIRE(system.found);
  CHECK(enc.value(QStringLiteral("pssh 1 (moov)"), QStringLiteral("System ID")) == hex_of(system.bytes));
}

}  // namespace

TEST_CASE("Container Encryption tab: scheme, default KID and pssh equal the decoded boxes", "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(encrypted_file());
  JobsModel jobs{2};
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.setSource(f.source);
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  check_encryption(model, f);
  const EncryptionModel& enc = *model.encryption();
  CHECK(enc.value(QStringLiteral("Scheme"), QStringLiteral("Scheme type")) == QStringLiteral("cenc"));
  CHECK(enc.value(QStringLiteral("Scheme"), QStringLiteral("Default KID")) ==
        QStringLiteral("10111213-1415-1617-1819-1a1b1c1d1e1f"));
  CHECK(enc.value(QStringLiteral("pssh 1 (moov)"), QStringLiteral("System")) == QStringLiteral("Widevine"));
  CHECK(enc.value(QStringLiteral("pssh 1 (moov)"), QStringLiteral("KIDs")) ==
        QStringLiteral("10111213-1415-1617-1819-1a1b1c1d1e1f"));
  // A pssh row's box offset is that pssh box: clicking it makes the box current.
  qlonglong pssh = -1;
  for (int r = 0; r < enc.rowCount() && pssh < 0; ++r) {
    pssh = enc.data(enc.index(r), EncryptionModel::BoxOffsetRole).toLongLong();
  }
  REQUIRE(pssh > 0);
  REQUIRE(model.selectBoxAt(static_cast<qulonglong>(pssh)));
  CHECK(model.current_path().endsWith(QStringLiteral("pssh")));
  // A clear file has no scheme; no source clears the tab.
  const OpenFile clear(fx::make_mp4().bytes);
  model.setSource(clear.source);
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  model.loadEncryption(0);
  REQUIRE(testing::spin_until([&] { return !enc.loading(); }, 10s));
  CHECK_FALSE(enc.encrypted());
  CHECK(enc.rowCount() == 0);
  model.setSource(nullptr);
  CHECK(enc.track() == -1);
}

TEST_CASE("Container acceptance d-1: syn_mp4_cenc's Encryption tab equals its schm, tenc and pssh",
          "[gui][container][needs-corpus]") {
  testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_mp4_cenc");
  const OpenFile f(clip.string());
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  check_encryption(model, f);
  CHECK(model.encryption()->value(QStringLiteral("Scheme"), QStringLiteral("Scheme type")) == QStringLiteral("cenc"));
}

TEST_CASE("Container HDR tab: colour, mastering display and content light equal the decoded colr, mdcv and clli",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(hdr_file());
  JobsModel jobs{2};
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.setSource(f.source);
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  model.loadHdr(0);
  REQUIRE(testing::spin_until([&] { return !model.hdr_loading(); }, 10s));
  const HdrMetadataModel& hdr = *model.hdr();
  REQUIRE(hdr.has_metadata());
  CHECK(model.hdr_track() == 0);
  for (const auto& [field, item] : {std::pair{"colour_primaries", "Colour primaries"},
                                    std::pair{"transfer_characteristics", "Transfer characteristics"},
                                    std::pair{"matrix_coefficients", "Matrix coefficients"}}) {
    INFO(field);
    const OracleField o = oracle(f, "colr", field);
    REQUIRE(o.found);
    CHECK(hdr_value(hdr, QString::fromLatin1(item)).contains(QStringLiteral("(%1)").arg(o.u)));
  }
  const OracleField cll = oracle(f, "clli", "max_content_light_level");
  const OracleField fall = oracle(f, "clli", "max_pic_average_light_level");
  REQUIRE((cll.found && fall.found));
  CHECK(hdr.declared_max_cll() == static_cast<int>(cll.u));
  CHECK(hdr.declared_max_fall() == static_cast<int>(fall.u));
  const OracleField max = oracle(f, "mdcv", "max_display_mastering_luminance");
  const OracleField min = oracle(f, "mdcv", "min_display_mastering_luminance");
  REQUIRE((max.found && min.found));
  CHECK(hdr_value(hdr, QStringLiteral("Mastering luminance")) ==
        QStringLiteral("%1 – %2 cd/m²")
            .arg(static_cast<double>(min.u) * 0.0001, 0, 'g', 6)
            .arg(static_cast<double>(max.u) * 0.0001, 0, 'g', 6));
}

TEST_CASE("Container acceptance d-2: hdr_pq.mp4's HDR tab equals its colr", "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/hdr/hdr_pq.mp4");
  ContainerTreeModel model;
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  model.loadHdr(0);
  REQUIRE_FALSE(model.hdr_loading());
  const HdrMetadataModel& hdr = *model.hdr();
  REQUIRE(hdr.has_metadata());
  for (const auto& [field, item] : {std::pair{"colour_primaries", "Colour primaries"},
                                    std::pair{"transfer_characteristics", "Transfer characteristics"},
                                    std::pair{"matrix_coefficients", "Matrix coefficients"}}) {
    INFO(field);
    const OracleField o = oracle(f, "colr", field);
    REQUIRE(o.found);
    CHECK(hdr_value(hdr, QString::fromLatin1(item)).contains(QStringLiteral("(%1)").arg(o.u)));
  }
  CHECK(oracle(f, "colr", "transfer_characteristics").u == 16);  // the fixture is PQ
}

TEST_CASE("Container acceptance d-3: search finds a box by fourcc and by field name, and says when nothing matches",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/h264.mp4");
  SelectionModel selection;
  ContainerTreeModel model;
  model.set_selection(&selection);
  model.setSource(f.source);
  REQUIRE(model.state() == QStringLiteral("ready"));
  REQUIRE(model.findNext(QStringLiteral("TKHD")));
  CHECK(model.current_path() == QStringLiteral("moov/trak/tkhd"));
  // A field name (a part of it, any case): the first box after tkhd with such a field is current, the field selected.
  REQUIRE(model.findNext(QStringLiteral("Segment_Dur")));
  CHECK(model.current_path() == QStringLiteral("moov/trak/edts/elst"));
  CHECK(selection.is_container_field());
  CHECK(selection.field_path().startsWith(QStringLiteral("moov/trak/edts/elst/")));
  CHECK(selection.field_path().endsWith(QStringLiteral("segment_duration")));
  // Enter again goes on in tree order and wraps: every "duration" box is visited once before the first comes back.
  std::vector<QString> visited;
  for (int k = 0; k < 10; ++k) {
    REQUIRE(model.findNext(QStringLiteral("duration")));
    if (!visited.empty() && model.current_path() == visited.front()) {
      break;
    }
    visited.push_back(model.current_path());
  }
  CHECK(visited.size() >= 3);  // mvhd, tkhd, elst, mdhd: the order depends only on where the search started
  CHECK(std::find(visited.begin(), visited.end(), QStringLiteral("moov/mvhd")) != visited.end());
  // No match: false and the selection stays.
  const QString before = model.current_path();
  CHECK_FALSE(model.findNext(QStringLiteral("zzzz")));
  CHECK(model.current_path() == before);
  CHECK_FALSE(model.findNext(QStringLiteral("  ")));
}

// ---- WI-1.460f: context menu, Export box bytes, Validate ----------------------------------------------------------

namespace {

QByteArray file_bytes(const QString& path) {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// The fixture with its stco pointing past the end of the file (CNT-2007, like syn_mp4_broken_stco_beyond_eof).
fx::Bytes stco_beyond_eof_file() {
  fx::Bytes file = fx::make_mp4().bytes;
  const std::string_view whole(reinterpret_cast<const char*>(file.data()), file.size());  // NOLINT(*-reinterpret-cast)
  const std::size_t at = whole.find("stco");
  REQUIRE(at != std::string_view::npos);
  set_be32(file, at + 4 + 8, 0x7FFFFF00U);  // after fourcc: version/flags, entry_count, then chunk_offset[0]
  return file;
}

std::vector<QString> codes_of(const DiagnosticsModel& d) {
  std::vector<QString> out;
  for (int r = 0; r < d.rowCount(); ++r) {
    out.push_back(d.data(d.index(r, 0), DiagnosticsModel::CodeRole).toString());
  }
  return out;
}

}  // namespace

TEST_CASE("Container acceptance f-1: Export box bytes writes the box's span, atomically, and asks before replacing",
          "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/h264.mp4");
  JobsModel jobs{2};
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.setSource(f.source);
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  const QModelIndex tkhd = model.indexOfPath(QStringLiteral("moov/trak/tkhd"));
  REQUIRE(tkhd.isValid());
  const auto offset = model.data(tkhd, ContainerTreeModel::OffsetRole).toULongLong();
  const auto size = model.data(tkhd, ContainerTreeModel::SizeRole).toULongLong();
  // The oracle: the same span read through the session's byte source.
  std::vector<std::uint8_t> expected(size);
  REQUIRE(f.source->read(offset, expected.data(), expected.size()) == size);

  const QTemporaryDir dir;
  const QString path = dir.filePath(QStringLiteral("tkhd.bin"));
  QSignalSpy finished(&model, &ContainerTreeModel::exportFinished);
  REQUIRE(model.exportBoxBytes(tkhd, path));
  REQUIRE(testing::spin_until([&] { return finished.count() == 1; }, 5s));
  CHECK(finished.at(0).at(0).toBool());
  const QByteArray written = file_bytes(path);
  CHECK(written == QByteArray(reinterpret_cast<const char*>(expected.data()),  // NOLINT(*-reinterpret-cast)
                              static_cast<qsizetype>(expected.size())));
  CHECK(written.left(8).mid(4) == QByteArrayLiteral("tkhd"));
  CHECK(QDir(dir.path()).entryList(QDir::Files).size() == 1);  // no temporary file left behind

  // An existing target is not replaced without being asked; declining leaves it byte-identical.
  {
    QFile other(path);
    REQUIRE(other.open(QIODevice::WriteOnly));
    other.write("keep me");
  }
  CHECK(model.fileExists(path));
  CHECK_FALSE(model.exportBoxBytes(tkhd, path));
  CHECK(file_bytes(path) == QByteArrayLiteral("keep me"));
  REQUIRE(model.exportBoxBytes(tkhd, path, true));
  REQUIRE(testing::spin_until([&] { return finished.count() == 2; }, 5s));
  CHECK(file_bytes(path) == written);
  // A path that cannot be written reports the error and leaves no file.
  const QString bad = dir.filePath(QStringLiteral("missing/dir/x.bin"));
  REQUIRE(model.exportBoxBytes(tkhd, bad));
  REQUIRE(testing::spin_until([&] { return finished.count() == 3; }, 5s));
  CHECK_FALSE(finished.at(2).at(0).toBool());
  CHECK_FALSE(QFileInfo::exists(bad));
}

TEST_CASE("Container context menu: Copy JSON names the box, its fields and its children", "[fast][gui][container]") {
  testing::qt_app();
  const OpenFile f(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/h264.mp4");
  ContainerTreeModel model;
  model.setSource(f.source);
  const QJsonObject tkhd =
      QJsonDocument::fromJson(model.boxJson(model.indexOfPath(QStringLiteral("moov/trak/tkhd"))).toUtf8()).object();
  CHECK(tkhd.value(QStringLiteral("fourcc")).toString() == QStringLiteral("tkhd"));
  CHECK(tkhd.value(QStringLiteral("path")).toString() == QStringLiteral("moov/trak/tkhd"));
  bool duration = false;
  for (const QJsonValue v : tkhd.value(QStringLiteral("fields")).toArray()) {
    duration = duration || v.toObject().value(QStringLiteral("name")).toString() == QStringLiteral("duration");
  }
  CHECK(duration);
  const QJsonObject moov =
      QJsonDocument::fromJson(model.boxJson(model.indexOfPath(QStringLiteral("moov"))).toUtf8()).object();
  CHECK(moov.value(QStringLiteral("children")).toArray().contains(QStringLiteral("moov/trak")));
  CHECK(model.boxJson(QModelIndex()).isEmpty());
}

TEST_CASE("Container acceptance f-2: Validate lists CNT-2007 for an stco past the end, and no warning for a clean file",
          "[fast][gui][container]") {
  testing::qt_app();
  DiagnosticsModel diagnostics;
  JobsModel jobs{2};
  ContainerTreeModel model;
  model.set_jobs(&jobs);
  model.set_diagnostics(&diagnostics);
  QSignalSpy validated(&model, &ContainerTreeModel::validated);

  const OpenFile broken(stco_beyond_eof_file());
  model.setSource(broken.source, QStringLiteral("f0"));
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  REQUIRE(model.validate());
  CHECK(model.busy());
  CHECK_FALSE(model.validate());  // one at a time
  REQUIRE(testing::spin_until([&] { return validated.count() == 1; }, 10s));
  CHECK_FALSE(model.busy());
  const std::vector<QString> found = codes_of(diagnostics);
  CHECK(std::find(found.begin(), found.end(), QStringLiteral("CNT-2007")) != found.end());

  // Validate replaces the file's container findings: a clean file leaves none.
  const OpenFile clean(std::string(OVT_TEST_SOURCE_DIR) + "/core/tests/data/container_stream/h264.mp4");
  model.setSource(clean.source, QStringLiteral("f0"));
  REQUIRE(testing::spin_until([&] { return model.state() == QStringLiteral("ready"); }, 5s));
  REQUIRE(model.validate());
  REQUIRE(testing::spin_until([&] { return validated.count() == 2; }, 10s));
  // Only Info notes remain (h264.mp4: CNT-0003 moov after mdat, CNT-1007 a reserved hdlr field): no Warning or Error.
  CHECK(diagnostics.errorCount() == 0);
  CHECK(diagnostics.warningCount() == 0);
  for (int r = 0; r < diagnostics.rowCount(); ++r) {
    CHECK(diagnostics.data(diagnostics.index(r, 0), DiagnosticsModel::SeverityRole).toInt() == 0);
  }
  const std::vector<QString> clean_codes = codes_of(diagnostics);
  CHECK(std::find(clean_codes.begin(), clean_codes.end(), QStringLiteral("CNT-2007")) == clean_codes.end());
}

TEST_CASE("Container acceptance f-2: syn_mp4_broken_stco_beyond_eof validates to CNT-2007",
          "[gui][container][needs-corpus]") {
  testing::qt_app();
  const std::filesystem::path clip = ovt::test::corpus_or_skip("syn_mp4_broken_stco_beyond_eof");
  const OpenFile f(clip.string());
  DiagnosticsModel diagnostics;
  ContainerTreeModel model;
  model.set_diagnostics(&diagnostics);
  model.setSource(f.source, QStringLiteral("f0"));
  REQUIRE(model.validate());  // no JobsModel: runs at once
  const std::vector<QString> found = codes_of(diagnostics);
  CHECK(std::find(found.begin(), found.end(), QStringLiteral("CNT-2007")) != found.end());
}
