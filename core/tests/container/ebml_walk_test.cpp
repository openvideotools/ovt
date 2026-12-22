// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the EBML reader core (chapter 08 §8.6.7, WI-4.201): variable-size integers, the element walk, typed value
// decoding, unknown sizes, lazy Clusters, CRC-32 and the CNT-EBML-* diagnostics; and, on the Matroska test files, the
// element set against `mkvinfo -v -v -z`.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <clocale>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/ebml/ebml_walk.hpp"
#include "io/memory_file.hpp"
#include "test_support/corpus.h"

namespace {

namespace ebml = ovt::container::ebml;
using Bytes = std::vector<uint8_t>;

void append(Bytes& out, const Bytes& more) {
  out.insert(out.end(), more.begin(), more.end());
}

Bytes id_bytes(uint32_t id) {
  Bytes b;
  for (int shift = 24; shift >= 0; shift -= 8) {
    if (!b.empty() || ((id >> shift) & 0xFFU) != 0) {
      b.push_back(static_cast<uint8_t>(id >> shift));
    }
  }
  return b;
}

// The shortest size vint of `n` (RFC 8794 §4).
Bytes size_bytes(uint64_t n) {
  unsigned len = 1;
  while (len < 8 && n >= (1ULL << (7 * len)) - 1) {
    ++len;
  }
  Bytes b(len);
  for (unsigned i = 0; i < len; ++i) {
    b[len - 1 - i] = static_cast<uint8_t>(n >> (8 * i));
  }
  b[0] |= static_cast<uint8_t>(0x80U >> (len - 1));
  return b;
}

Bytes element(uint32_t id, const Bytes& payload) {
  Bytes b = id_bytes(id);
  append(b, size_bytes(payload.size()));
  append(b, payload);
  return b;
}

Bytes unknown_size_element(uint32_t id, const Bytes& payload) {
  Bytes b = id_bytes(id);
  b.push_back(0xFF);
  append(b, payload);
  return b;
}

Bytes uint_element(uint32_t id, uint64_t v, unsigned len = 1) {
  Bytes p(len);
  for (unsigned i = 0; i < len; ++i) {
    p[len - 1 - i] = static_cast<uint8_t>(v >> (8 * i));
  }
  return element(id, p);
}

Bytes text_element(uint32_t id, std::string_view s) {
  return element(id, Bytes(s.begin(), s.end()));
}

constexpr uint32_t kEbml = 0x1A45DFA3;
constexpr uint32_t kDocType = 0x4282;
constexpr uint32_t kSegment = 0x18538067;
constexpr uint32_t kInfo = 0x1549A966;
constexpr uint32_t kTimestampScale = 0x2AD7B1;
constexpr uint32_t kDuration = 0x4489;
constexpr uint32_t kDateUtc = 0x4461;
constexpr uint32_t kTitle = 0x7BA9;
constexpr uint32_t kSegmentUid = 0x73A4;
constexpr uint32_t kCluster = 0x1F43B675;
constexpr uint32_t kClusterTimestamp = 0xE7;
constexpr uint32_t kSimpleBlock = 0xA3;
constexpr uint32_t kCues = 0x1C53BB6B;
constexpr uint32_t kCrc32 = 0xBF;
constexpr uint32_t kVoid = 0xEC;
constexpr uint32_t kTracks = 0x1654AE6B;

Bytes header_element() {
  return element(kEbml, text_element(kDocType, "webm"));
}

struct Parsed {
  ebml::WalkResult result;
  std::unique_ptr<ovt::io::MemoryFile> file;
};

Parsed parse(const Bytes& bytes) {
  Parsed p;
  p.file = std::make_unique<ovt::io::MemoryFile>(std::span<const uint8_t>(bytes));
  p.result = ebml::walk(*p.file);
  return p;
}

const ebml::BoxNodes& kids(const ovt::fb::BoxNodeT& n) {
  return n.children;
}

bool has_code(const ovt::fb::BoxNodeT& n, std::string_view code) {
  for (const auto& d : n.diagnostics) {
    if (d->code == code) {
      return true;
    }
  }
  return false;
}

size_t count_nodes(const ebml::BoxNodes& nodes, std::string_view fourcc) {
  size_t n = 0;
  for (const auto& node : nodes) {
    n += node->fourcc == fourcc ? 1U : 0U;
    n += count_nodes(node->children, fourcc);
  }
  return n;
}

}  // namespace

TEST_CASE("ebml vint: lengths, values, markers and the all-ones pattern", "[container][ebml][fast]") {
  const std::vector<uint8_t> one = {0x81};
  auto v = ebml::read_vint(one);
  CHECK(v.status == ebml::VintStatus::Ok);
  CHECK((v.length == 1 && v.value == 1 && v.with_marker == 0x81 && !v.all_ones));

  const std::vector<uint8_t> four = {0x1A, 0x45, 0xDF, 0xA3};
  v = ebml::read_element_id(four);
  CHECK(v.status == ebml::VintStatus::Ok);
  CHECK((v.length == 4 && v.with_marker == 0x1A45DFA3));

  const std::vector<uint8_t> two = {0x40, 0x02};  // 2 in two bytes: not the shortest form, still legal
  v = ebml::read_vint(two);
  CHECK((v.status == ebml::VintStatus::Ok && v.length == 2 && v.value == 2));

  const std::vector<uint8_t> eight = {0x01, 0, 0, 0, 0, 0, 0x01, 0x00};
  v = ebml::read_vint(eight);
  CHECK((v.status == ebml::VintStatus::Ok && v.length == 8 && v.value == 0x100));

  const std::vector<uint8_t> unknown = {0xFF};
  v = ebml::read_element_size(unknown);
  CHECK((v.status == ebml::VintStatus::Ok && v.all_ones));
  const std::vector<uint8_t> unknown2 = {0x7F, 0xFF};
  CHECK(ebml::read_element_size(unknown2).all_ones);
  const std::vector<uint8_t> unknown8 = {0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(ebml::read_element_size(unknown8).all_ones);
  CHECK_FALSE(ebml::read_element_size(std::vector<uint8_t>{0xFE}).all_ones);
}

TEST_CASE("ebml vint: invalid, truncated and reserved forms", "[container][ebml][fast]") {
  CHECK(ebml::read_vint(std::vector<uint8_t>{0x00, 0x01}).status == ebml::VintStatus::Invalid);
  CHECK(ebml::read_vint({}).status == ebml::VintStatus::Truncated);
  CHECK(ebml::read_vint(std::vector<uint8_t>{0x40}).status == ebml::VintStatus::Truncated);
  CHECK(ebml::read_vint(std::vector<uint8_t>{0x01, 0, 0}).status == ebml::VintStatus::Truncated);
  // An element id is at most 4 bytes: a 5-byte marker is invalid, and so is the reserved all-ones id.
  CHECK(ebml::read_element_id(std::vector<uint8_t>{0x08, 1, 2, 3, 4}).status == ebml::VintStatus::Invalid);
  CHECK(ebml::read_element_id(std::vector<uint8_t>{0xFF}).status == ebml::VintStatus::Invalid);
  CHECK(ebml::read_element_id(std::vector<uint8_t>{0x1F, 0xFF, 0xFF, 0xFF}).status == ebml::VintStatus::Invalid);
}

TEST_CASE("ebml walk: header and segment spans, names and fourcc", "[container][ebml][fast]") {
  Bytes info;
  append(info, uint_element(kTimestampScale, 1'000'000, 3));
  Bytes segment_payload = element(kInfo, info);
  Bytes file = header_element();
  append(file, element(kSegment, segment_payload));
  const auto p = parse(file);
  const auto& top = p.result.top_level;
  REQUIRE(top.size() == 2);
  CHECK(p.result.diagnostics.empty());
  CHECK(top[0]->fourcc == "0x1A45DFA3");
  CHECK(top[0]->description == "EBML");
  CHECK((top[0]->file_span->offset() == 0 && top[0]->file_span->length() == header_element().size()));
  CHECK(top[0]->header_length == 5);
  REQUIRE(kids(*top[0]).size() == 1);
  CHECK(kids(*top[0])[0]->fourcc == "0x4282");
  CHECK(kids(*top[0])[0]->description == "DocType");
  CHECK(kids(*top[0])[0]->fields[0]->svalue == "webm");

  CHECK(top[1]->fourcc == "0x18538067");
  CHECK((top[1]->file_span->offset() == header_element().size() && top[1]->header_length == 4 + 1));
  CHECK(top[1]->file_span->offset() + top[1]->file_span->length() == file.size());
  const auto& info_node = *kids(*top[1])[0];
  CHECK(info_node.description == "Info");
  CHECK(info_node.file_span->offset() == top[1]->file_span->offset() + top[1]->header_length);
  const auto& scale = *kids(info_node)[0];
  CHECK(scale.fourcc == "0x2AD7B1");
  REQUIRE(scale.fields.size() == 1);
  CHECK(scale.fields[0]->name == "TimestampScale");
  CHECK(scale.fields[0]->uvalue == 1'000'000);
  // The value bytes are the field span, relative to the node: header (4 bytes) then 3 value bytes.
  CHECK((scale.fields[0]->span->bit_offset() == 32U && scale.fields[0]->span->bit_length() == 24U));
}

namespace {
std::vector<std::string> duration_texts() {
  Bytes info;
  append(info, element(kDuration, Bytes{0x3D, 0xCC, 0xCC, 0xCD}));                          // float32 0.1f
  append(info, element(kDuration, Bytes{0x3F, 0xF8, 0, 0, 0, 0, 0, 0}));                    // float64 1.5
  append(info, element(kDuration, Bytes{0x3F, 0xB9, 0x99, 0x99, 0x99, 0x99, 0x99, 0x9A}));  // float64 0.1
  Bytes file = header_element();
  append(file, element(kSegment, element(kInfo, info)));
  const auto p = parse(file);
  std::vector<std::string> out;
  for (const auto& n : kids(*kids(*p.result.top_level[1])[0])) {
    out.push_back(n->fields[0]->svalue);
  }
  return out;
}
}  // namespace

TEST_CASE("ebml walk: float text uses the precision of the stored width", "[container][ebml][fast]") {
  CHECK(duration_texts() == std::vector<std::string>{"0.1", "1.5", "0.1"});
}

TEST_CASE("ebml walk: float text ignores LC_NUMERIC", "[container][ebml][fast]") {
  const char* const old = std::setlocale(LC_ALL, nullptr);
  const std::string saved = old != nullptr ? old : "C";
  if (std::setlocale(LC_ALL, "de_DE.UTF-8") == nullptr) {
    std::setlocale(LC_ALL, saved.c_str());
    SKIP("de_DE.UTF-8 is not installed");
  }
  const auto texts = duration_texts();
  std::setlocale(LC_ALL, saved.c_str());
  CHECK(texts == std::vector<std::string>{"0.1", "1.5", "0.1"});
}

TEST_CASE("ebml walk: typed values", "[container][ebml][fast]") {
  Bytes info;
  append(info, element(kDuration, Bytes{0x42, 0xC8, 0x00, 0x00}));  // float32 100.0
  append(info, element(kDateUtc, Bytes{0x04, 0x38, 0x44, 0x66, 0xC3, 0x36, 0xA6, 0x00}));
  append(info, element(kTitle, Bytes{'h', 0xC3, 0xA9, 'y', 0xFF, 0x00, 0x00}));  // UTF-8 "héy", a bad byte, padding
  append(info, element(kSegmentUid, Bytes{1, 2, 3, 4}));
  append(info, element(0x7384, Bytes{'a', 'b', 0x01}));  // SegmentFilename (utf-8) with a control byte
  Bytes file = header_element();
  append(file, element(kSegment, element(kInfo, info)));
  const auto p = parse(file);
  const auto& fields = kids(*kids(*p.result.top_level[1])[0]);
  REQUIRE(fields.size() == 5);
  CHECK(fields[0]->fields[0]->svalue == "100");
  CHECK(fields[0]->fields[0]->bytes == Bytes({0x42, 0xC8, 0x00, 0x00}));
  CHECK(fields[1]->fields[0]->kind == ovt::fb::SyntaxValueKind::Int);
  CHECK(fields[1]->fields[0]->ivalue == 304068183LL * 1000000000LL);
  CHECK(fields[2]->fields[0]->svalue == "h\xC3\xA9y\xEF\xBF\xBD");
  CHECK(fields[3]->fields[0]->bytes == Bytes({1, 2, 3, 4}));
  CHECK(fields[4]->fields[0]->svalue == "ab?");
}

TEST_CASE("ebml walk: Void and CRC-32 are opaque, a zero-length uint takes the schema default",
          "[container][ebml][fast]") {
  Bytes file = header_element();
  Bytes seg = element(kVoid, Bytes(20, 0));
  append(seg, element(0xE7, Bytes{}));  // ClusterTimestamp with no bytes: default 0
  append(file, element(kSegment, seg));
  const auto p = parse(file);
  const auto& s = *p.result.top_level[1];
  REQUIRE(kids(s).size() == 2);
  CHECK(kids(s)[0]->fields.empty());
  REQUIRE(kids(s)[0]->payload_span != nullptr);
  CHECK(kids(s)[0]->payload_span->length() == 20);
  CHECK(kids(s)[1]->fields[0]->uvalue == 0);
}

TEST_CASE("ebml walk: unknown-size Segment and Clusters are walked to the next sibling", "[container][ebml][fast]") {
  // A live recording: Segment and every Cluster have an unknown size; the Cues follow the last Cluster.
  Bytes clusters;
  for (unsigned i = 0; i < 4; ++i) {
    Bytes c = uint_element(kClusterTimestamp, uint64_t{i} * 1000, 2);
    append(c, element(kSimpleBlock, Bytes{0x81, 0x00, 0x00, 0x80, 0xAA, 0xBB}));
    append(c, element(kSimpleBlock, Bytes{0x81, 0x00, 0x10, 0x00, 0xCC}));
    append(clusters, unknown_size_element(kCluster, c));
  }
  Bytes seg = element(kInfo, uint_element(kTimestampScale, 1000000, 3));
  append(seg, clusters);
  append(seg, element(kCues, Bytes{}));
  Bytes file = header_element();
  append(file, unknown_size_element(kSegment, seg));
  append(file, header_element());  // a second stream: ends the unknown-size Segment
  const auto p = parse(file);
  CHECK(p.result.diagnostics.empty());
  REQUIRE(p.result.top_level.size() == 3);
  const auto& segment = *p.result.top_level[1];
  CHECK(segment.file_span->offset() + segment.file_span->length() == file.size() - header_element().size());
  CHECK(count_nodes(segment.children, "0x1F43B675") == 4);
  size_t clusters_seen = 0;
  for (const auto& c : kids(segment)) {
    if (c->fourcc == "0x1F43B675") {
      ++clusters_seen;
      CHECK(c->diagnostics.empty());
      CHECK(c->children.empty());  // lazy
    }
  }
  CHECK(clusters_seen == 4);
  CHECK(kids(segment).back()->fourcc == "0x1C53BB6B");
  CHECK(p.result.top_level[2]->fourcc == "0x1A45DFA3");
}

TEST_CASE("ebml walk: a Cluster is lazy until expand_node", "[container][ebml][fast]") {
  Bytes c = uint_element(kClusterTimestamp, 7, 1);
  append(c, element(kSimpleBlock, Bytes{0x81, 0x00, 0x00, 0x80, 0xAA}));
  Bytes file = header_element();
  append(file, element(kSegment, element(kCluster, c)));
  auto p = parse(file);
  auto& segment = *p.result.top_level[1];
  auto& cluster = *kids(segment)[0];
  REQUIRE(ebml::is_cluster(cluster));
  CHECK(cluster.children.empty());
  ebml::expand_node(*p.file, cluster);
  REQUIRE(cluster.children.size() == 2);
  CHECK(cluster.children[0]->description == "Timestamp");
  CHECK(cluster.children[1]->description == "SimpleBlock");
  REQUIRE(cluster.children[1]->fields.size() == 1);
  CHECK(cluster.children[1]->fields[0]->bytes.size() == 5);
  ebml::expand_node(*p.file, cluster);  // idempotent
  CHECK(cluster.children.size() == 2);
  CHECK(cluster.diagnostics.empty());
  // Any other node is left alone.
  ebml::expand_node(*p.file, segment);
  CHECK(kids(segment).size() == 1);
}

TEST_CASE("ebml walk: CNT-EBML-0001 an undecodable header, and resync to the next level-1 element",
          "[container][ebml][fast]") {
  Bytes seg = Bytes(10, 0x0A);  // junk: a marker beyond the 4-byte id limit
  append(seg, element(kInfo, uint_element(kTimestampScale, 1000000, 3)));
  Bytes file = header_element();
  append(file, unknown_size_element(kSegment, seg));
  const auto p = parse(file);
  const auto& segment = *p.result.top_level[1];
  REQUIRE(segment.diagnostics.size() == 1);
  CHECK(segment.diagnostics[0]->code == "CNT-EBML-0001");
  CHECK(segment.diagnostics[0]->message.find("resynchronised") != std::string::npos);
  REQUIRE(kids(segment).size() == 1);
  CHECK(kids(segment)[0]->description == "Info");

  // With no level-1 id after the junk the level ends there.
  Bytes junk_only = header_element();
  append(junk_only, element(kSegment, Bytes(6, 0x0A)));
  const auto q = parse(junk_only);
  const auto& s2 = *q.result.top_level[1];
  CHECK(s2.children.empty());
  REQUIRE(s2.diagnostics.size() == 1);
  CHECK(s2.diagnostics[0]->code == "CNT-EBML-0001");
  // A top-level invalid id is reported on the tree.
  const auto r = parse(Bytes{0x00, 0x01, 0x02});
  REQUIRE(r.result.diagnostics.size() == 1);
  CHECK(r.result.diagnostics[0]->code == "CNT-EBML-0001");
  CHECK(r.result.diagnostics[0]->span->bit_offset() == 0);
}

TEST_CASE("ebml walk: CNT-EBML-0002 unknown size where it is not allowed", "[container][ebml][fast]") {
  Bytes file = header_element();
  Bytes seg = unknown_size_element(kInfo, uint_element(kTimestampScale, 1000000, 3));
  append(file, element(kSegment, seg));
  const auto p = parse(file);
  const auto& info = *kids(*p.result.top_level[1])[0];
  CHECK(has_code(info, "CNT-EBML-0002"));
  CHECK(info.file_span->offset() + info.file_span->length() == file.size());
}

TEST_CASE("ebml walk: CNT-EBML-0003 an element past its parent or the end of the file", "[container][ebml][fast]") {
  Bytes file = header_element();
  Bytes seg = element(kInfo, uint_element(kTimestampScale, 1000000, 3));
  seg.resize(seg.size() - 2);  // the TimestampScale value is cut by the end of the file
  Bytes seg_el = id_bytes(kSegment);
  append(seg_el, size_bytes(seg.size()));
  append(seg_el, seg);
  append(file, seg_el);
  const auto p = parse(file);
  const auto& segment = *p.result.top_level[1];
  const auto& info = *kids(segment)[0];
  CHECK(has_code(info, "CNT-EBML-0003"));  // Info declares more bytes than the Segment has
  CHECK(info.file_span->offset() + info.file_span->length() == file.size());

  // A cut header: the bytes of an element id with no size.
  Bytes cut = header_element();
  append(cut, Bytes{0x18, 0x53, 0x80});
  const auto q = parse(cut);
  REQUIRE(q.result.diagnostics.size() == 1);
  CHECK(q.result.diagnostics[0]->code == "CNT-EBML-0003");
}

TEST_CASE("ebml walk: CNT-EBML-0004 CRC-32 of a master", "[container][ebml][fast]") {
  // CRC-32 (zlib) of the bytes after the CRC element.
  Bytes body = uint_element(kTimestampScale, 1000000, 3);
  uint32_t crc = 0xFFFFFFFFU;
  for (const uint8_t b : body) {
    crc ^= b;
    for (int k = 0; k < 8; ++k) {
      crc = (crc & 1U) != 0 ? (crc >> 1U) ^ 0xEDB88320U : crc >> 1U;
    }
  }
  crc ^= 0xFFFFFFFFU;
  const auto build = [&](uint32_t stored) {
    Bytes info = element(kCrc32, Bytes{static_cast<uint8_t>(stored), static_cast<uint8_t>(stored >> 8),
                                       static_cast<uint8_t>(stored >> 16), static_cast<uint8_t>(stored >> 24)});
    append(info, body);
    Bytes file = header_element();
    append(file, element(kSegment, element(kInfo, info)));
    return file;
  };
  const auto good = parse(build(crc));
  CHECK(good.result.top_level[1]->children[0]->diagnostics.empty());
  CHECK(good.result.top_level[1]->children[0]->children[0]->payload_span != nullptr);
  const auto bad = parse(build(crc ^ 1U));
  CHECK(has_code(*bad.result.top_level[1]->children[0], "CNT-EBML-0004"));
}

TEST_CASE("ebml walk: CNT-EBML-0005 an id the schema does not define", "[container][ebml][fast]") {
  Bytes file = header_element();
  append(file, element(kSegment, element(0x3F3F3F, Bytes{1, 2, 3})));
  const auto p = parse(file);
  const auto& unknown = *kids(*p.result.top_level[1])[0];
  CHECK(unknown.fourcc == "0x3F3F3F");
  CHECK(unknown.description == "Unknown");
  REQUIRE(unknown.diagnostics.size() == 1);
  CHECK(unknown.diagnostics[0]->code == "CNT-EBML-0005");
  CHECK(unknown.payload_span->length() == 3);
}

TEST_CASE("ebml walk: elements whose size does not fit their type stay opaque", "[container][ebml][fast]") {
  Bytes file = header_element();
  Bytes info = element(kDuration, Bytes{1, 2, 3});      // float of 3 bytes
  append(info, element(kTimestampScale, Bytes(9, 1)));  // uint of 9 bytes
  append(file, element(kSegment, element(kInfo, info)));
  const auto p = parse(file);
  const auto& fields = kids(*kids(*p.result.top_level[1])[0]);
  REQUIRE(fields.size() == 2);
  for (const auto& f : fields) {
    CHECK(f->fields.empty());
    CHECK(f->payload_span != nullptr);
    CHECK(f->diagnostics.empty());
  }
}

TEST_CASE("ebml walk: nesting beyond the depth bound stays opaque and the walk ends", "[container][ebml][fast]") {
  // 200 nested Tracks/TrackEntry-like masters are not valid Matroska, but the walk must stay bounded.
  Bytes payload;
  for (unsigned i = 0; i < 200; ++i) {
    payload = element(kTracks, payload);
  }
  Bytes file = header_element();
  append(file, element(kSegment, payload));
  const auto p = parse(file);
  CHECK(p.result.bound_hit);
  CHECK(count_nodes(p.result.top_level, "0x1654AE6B") <= ebml::kMaxDepth);
}

TEST_CASE("ebml walk: the same bytes give the same tree", "[container][ebml][fast]") {
  Bytes file = header_element();
  append(file, unknown_size_element(kSegment, unknown_size_element(kCluster, uint_element(kClusterTimestamp, 7, 1))));
  const auto a = parse(file);
  const auto b = parse(file);
  CHECK(*a.result.top_level[1] == *b.result.top_level[1]);
  CHECK(*a.result.top_level[0] == *b.result.top_level[0]);
}

// ---- the Matroska test files against the mkvinfo goldens (tests/golden/ebml, tools/gen_ebml_goldens.py)
// --------------

namespace {

using Span = std::pair<uint64_t, uint64_t>;

struct Golden {
  std::set<Span> elements;          // `E`: (offset, size) of every element mkvinfo prints with a size
  std::set<uint64_t> unknown_size;  // `U`: unknown-size elements, which mkvinfo prints without a size
  std::vector<Span> excluded;       // `X`: mkvinfo's own recovery of a damaged file (test7 only)
};

Golden load_golden(int n) {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/ebml" /
                   ("mkv_test" + std::to_string(n) + ".mkvinfo-spans.txt"));
  REQUIRE(in.good());
  Golden g;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    char kind = '#';
    uint64_t offset = 0;
    uint64_t size = 0;
    if (!(ls >> kind >> offset) || kind == '#') {
      continue;
    }
    ls >> size;
    if (kind == 'E') {
      g.elements.emplace(offset, size);
    } else if (kind == 'U') {
      g.unknown_size.insert(offset);
    } else if (kind == 'X') {
      g.excluded.emplace_back(offset, size);
    }
  }
  return g;
}

// Every Cluster is expanded. `overruns` collects the offsets of nodes that carry CNT-EBML-0003.
void collect_spans(const ovt::io::RandomAccessFile& file, ebml::BoxNodes& nodes, std::set<Span>& out,
                   std::vector<uint64_t>& overruns, const Golden& golden) {
  for (auto& n : nodes) {
    ebml::expand_node(file, *n);
    const uint64_t offset = n->file_span->offset();
    if (has_code(*n, "CNT-EBML-0003")) {
      overruns.push_back(offset);
    }
    // mkvinfo omits CRC-32, labels Void differently and prints no size for unknown-size elements.
    if (n->fourcc != "0xEC" && n->fourcc != "0xBF" && !golden.unknown_size.contains(offset)) {
      out.insert({offset, n->file_span->length()});
    }
    collect_spans(file, n->children, out, overruns, golden);
  }
}

// AT1 for test<n>: the walker's (offset, size) set equals the golden. test7 (damaged) is compared without mkvinfo's
// own recovery entries (`X`, and what the walker found inside them) and without the one element that runs past its
// parent at 451451 (mkvinfo's junk entry starts a byte later); every other file has no such exclusion (#1213).
void compare_with_golden(int n) {
  const auto file = ovt::io::RandomAccessFile::open(ovt::test::corpus_or_skip("mkv_test" + std::to_string(n)).string());
  const Golden golden = load_golden(n);
  auto result = ebml::walk(*file);
  REQUIRE_FALSE(result.bound_hit);
  std::set<Span> mine;
  std::vector<uint64_t> overruns;
  collect_spans(*file, result.top_level, mine, overruns, golden);
  if (n == 7) {
    CHECK(overruns == std::vector<uint64_t>{451451});
    std::erase_if(mine, [&](const Span& s) {
      const auto inside = [&](const Span& x) { return s.first >= x.first && s.first + s.second <= x.first + x.second; };
      return s.first == 451451 || std::ranges::any_of(golden.excluded, inside);
    });
  } else {
    CHECK(golden.excluded.empty());
    CHECK(overruns.empty());
  }
  REQUIRE(golden.elements.size() > 100);
  std::vector<Span> missing;
  std::vector<Span> extra;
  std::ranges::set_difference(golden.elements, mine, std::back_inserter(missing));
  std::ranges::set_difference(mine, golden.elements, std::back_inserter(extra));
  INFO("elements: walker " << mine.size() << ", golden " << golden.elements.size());
  INFO("first only in the golden: " << (missing.empty() ? 0 : missing[0].first));
  INFO("first only in the walker: " << (extra.empty() ? 0 : extra[0].first));
  CHECK(missing.empty());
  CHECK(extra.empty());
}

}  // namespace

TEST_CASE("corpus: Matroska test files test1, test3, test5 equal the mkvinfo goldens",
          "[container][ebml][needs-corpus][fast]") {
  for (const int n : {1, 3, 5}) {
    DYNAMIC_SECTION("test" << n) {
      compare_with_golden(n);
    }
  }
}

TEST_CASE("corpus: Matroska test files test2, test6, test8 equal the mkvinfo goldens",
          "[container][ebml][needs-corpus][slow]") {
  for (const int n : {2, 6, 8}) {
    DYNAMIC_SECTION("test" << n) {
      compare_with_golden(n);
    }
  }
}

TEST_CASE("corpus: test4 (live recording, unknown-size Segment and Clusters) finds every Cluster",
          "[container][ebml][needs-corpus][slow]") {
  // The file starts with junk after the Segment header: the walk resynchronises (CNT-EBML-0001) like mkvinfo.
  compare_with_golden(4);
  const auto file = ovt::io::RandomAccessFile::open(ovt::test::corpus_or_skip("mkv_test4").string());
  const auto result = ebml::walk(*file);
  REQUIRE(result.top_level.size() == 2);
  CHECK(count_nodes(result.top_level, "0x1F43B675") == 36);
  bool resynced = false;
  for (const auto& d : result.top_level[1]->diagnostics) {
    resynced = resynced || d->code == "CNT-EBML-0001";
  }
  CHECK(resynced);
}

TEST_CASE("corpus: test7 (damaged file) equals mkvinfo on every element it reports as valid",
          "[container][ebml][needs-corpus][slow]") {
  compare_with_golden(7);  // without mkvinfo's recovery entries and the one overrun element (#1213)
  const auto file = ovt::io::RandomAccessFile::open(ovt::test::corpus_or_skip("mkv_test7").string());
  auto result = ebml::walk(*file);
  REQUIRE(result.top_level.size() == 2);
  size_t clusters = 0;
  for (auto& n : result.top_level[1]->children) {
    if (ebml::is_cluster(*n)) {
      ++clusters;
      ebml::expand_node(*file, *n);
    }
  }
  CHECK(clusters > 10);
  CHECK(count_nodes(result.top_level, "0x4001") > 0);  // the junk the file plants is reported, not skipped silently
}
