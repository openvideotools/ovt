// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the group G hand decoders (chapter 08 §8.3.7, WI-1.215): `cprt`, `kind`, Nero `chpl`, the QuickTime
// `©xyz` location and the other international text list atoms, `name`, the iTunes `ilst` items with their `data`,
// `mean` and `name` atoms, and the QuickTime `keys` table that names numeric `ilst` items. The acceptance tests run
// on hand-built boxes (fast lane) and, when the corpus is present, on the synthetic iTunes `.m4a`, the Nero chapter
// file and the Pixel camera `.mp4`.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "test_support/corpus.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;
using ovt::fb::BoxNodeT;
using ovt::fb::FieldT;

Bytes be(uint64_t v, unsigned nbytes) {
  Bytes b;
  for (unsigned i = nbytes; i > 0; --i) {
    const unsigned shift = 8U * (i - 1U);
    b.push_back(shift < 64U ? static_cast<uint8_t>(v >> shift) : uint8_t{0});
  }
  return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    b.insert(b.end(), p.begin(), p.end());
  }
  return b;
}
Bytes text(std::string_view s) {
  return Bytes(s.begin(), s.end());
}
Bytes cstr(std::string_view s) {
  Bytes b = text(s);
  b.push_back(0);
  return b;
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), text(type), payload});
}
Bytes full(std::string_view type, uint8_t version, uint32_t flags, const Bytes& body) {
  return box(type, cat({be(version, 1), be(flags, 3), body}));
}

// The packed QuickTime / ISO language code of "eng".
constexpr uint32_t kEng = 0x15C7;

// Types the tests spell with the Latin-1 copyright sign (the walker shows them as UTF-8, "©nam").
const std::string kNam = "\xA9nam";
const std::string kArt = std::string("\xA9") + "ART";
const std::string kXyz = "\xA9xyz";
const std::string kNamShown = "\xC2\xA9nam";
const std::string kXyzShown = "\xC2\xA9xyz";
const std::string kCmt = std::string("\xA9") + "cmt";
const std::string kCmtShown = std::string("\xC2\xA9") + "cmt";

Bytes ftyp(std::string_view brand = "isom") {
  return box("ftyp", cat({text(brand), be(0, 4), text(brand)}));
}
Bytes hdlr_meta(std::string_view handler) {
  return full("hdlr", 0, 0, cat({be(0, 4), text(handler), be(0, 12), cstr("")}));
}

iso::WalkResult walk_bytes(const Bytes& data) {
  const ovt::io::MemoryFile file(data);
  return iso::walk(file);
}

// ftyp + moov{udta{kids}}; udta_of() is the `udta`.
iso::WalkResult walk_udta(std::initializer_list<Bytes> kids) {
  return walk_bytes(cat({ftyp(), box("moov", box("udta", cat(kids)))}));
}

BoxNodeT* child_named(BoxNodeT& n, std::string_view name) {
  const auto it = std::ranges::find_if(n.children, [&](const auto& c) { return c->fourcc == name; });
  return it == n.children.end() ? nullptr : it->get();
}

BoxNodeT* node_at(BoxNodeT& n, std::string_view path) {
  BoxNodeT* cur = &n;
  while (cur != nullptr && !path.empty()) {
    const size_t slash = path.find('/');
    cur = child_named(*cur, path.substr(0, slash));
    path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
  }
  return cur;
}

BoxNodeT& top(iso::WalkResult& w, std::string_view fourcc) {
  const auto it = std::ranges::find_if(w.top_level, [&](const auto& b) { return b->fourcc == fourcc; });
  REQUIRE(it != w.top_level.end());
  return **it;
}

const FieldT* find_field(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  const auto it = std::ranges::find_if(fields, [&](const auto& f) { return f->name == name; });
  return it == fields.end() ? nullptr : it->get();
}

const FieldT& field(const BoxNodeT& n, std::string_view path) {
  const std::vector<std::unique_ptr<FieldT>>* level = &n.fields;
  const FieldT* f = nullptr;
  while (!path.empty()) {
    const size_t slash = path.find('/');
    f = find_field(*level, path.substr(0, slash));
    REQUIRE(f != nullptr);
    level = &f->children;
    path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
  }
  REQUIRE(f != nullptr);
  return *f;
}

bool has_code(const BoxNodeT& n, std::string_view code) {
  return std::ranges::any_of(n.diagnostics, [&](const auto& d) { return d->code == code; });
}

// A QuickTime international text list entry.
Bytes qt_text(std::string_view s, uint32_t lang = kEng) {
  return cat({be(s.size(), 2), be(lang, 2), text(s)});
}

// An iTunes / QuickTime `data` atom: type indicator (type set 0 + 24 bit well-known type), locale, value.
Bytes data_atom(uint32_t type, const Bytes& value) {
  return box("data", cat({be(type, 4), be(0, 4), value}));
}

}  // namespace

TEST_CASE("cprt: language and notice, UTF-8 and UTF-16", "[container][decoders][udta][fast]") {
  const Bytes utf16 = cat({be(kEng, 2), be(0xFEFF, 2), be('H', 2), be('i', 2), be(0xE9, 2)});
  auto w = walk_udta({full("cprt", 0, 0, cat({be(kEng, 2), cstr("(c) OVT")})), full("cprt", 0, 0, utf16)});
  BoxNodeT& udta = *node_at(top(w, "moov"), "udta");
  REQUIRE(udta.children.size() == 2);
  CHECK(field(*udta.children[0], "language").svalue == "eng");
  CHECK(field(*udta.children[0], "notice").svalue == "(c) OVT");
  CHECK(field(*udta.children[1], "notice").svalue == "Hi\xC3\xA9");
  CHECK(udta.children[0]->description == "copyright");
}

TEST_CASE("kind: DASH role values are named", "[container][decoders][udta][fast]") {
  auto w = walk_udta({full("kind", 0, 0, cat({cstr("urn:mpeg:dash:role:2011"), cstr("commentary")})),
                      full("kind", 0, 0, cat({cstr("urn:other"), cstr("x")}))});
  BoxNodeT& udta = *node_at(top(w, "moov"), "udta");
  REQUIRE(udta.children.size() == 2);
  CHECK(field(*udta.children[0], "schemeURI").svalue == "urn:mpeg:dash:role:2011");
  CHECK(field(*udta.children[0], "value").svalue == "commentary");
  CHECK(field(*udta.children[0], "value.derived").svalue == "DASH role: commentary");
  CHECK(find_field(udta.children[1]->fields, "value.derived") == nullptr);
}

TEST_CASE("chpl: Nero chapters v0 and v1 with start times in seconds (AT3)", "[container][decoders][udta][fast]") {
  const Bytes chapters = cat({be(0, 8), be(5, 1), text("Intro"), be(125000000, 8), be(3, 1), text("Two")});
  auto w = walk_udta(
      {full("chpl", 0, 0, cat({be(2, 1), chapters})), full("chpl", 1, 0, cat({be(0, 4), be(2, 1), chapters}))});
  BoxNodeT& udta = *node_at(top(w, "moov"), "udta");
  REQUIRE(udta.children.size() == 2);
  for (const auto& c : udta.children) {
    INFO("chpl version " << c->version);
    CHECK(field(*c, "chapter_count").uvalue == 2);
    CHECK(field(*c, "chapters/chapter[0]/start_time").svalue == "0.000 s");
    CHECK(field(*c, "chapters/chapter[0]/title").svalue == "Intro");
    CHECK(field(*c, "chapters/chapter[1]/start_time").uvalue == 125000000);
    CHECK(field(*c, "chapters/chapter[1]/start_time").svalue == "12.500 s");
    CHECK(field(*c, "chapters/chapter[1]/title").svalue == "Two");
    CHECK_FALSE(has_code(*c, "CNT-1002"));
  }
}

TEST_CASE("chpl: a chapter count beyond the payload is a truncation", "[container][decoders][udta][fast]") {
  auto w = walk_udta({full("chpl", 0, 0, cat({be(9, 1), be(0, 8), be(1, 1), text("a")}))});
  BoxNodeT& chpl = *node_at(top(w, "moov"), "udta/chpl");
  CHECK(has_code(chpl, "CNT-1002"));
  CHECK(field(chpl, "chapters/chapter[0]/title").svalue == "a");
}

TEST_CASE("©xyz: ISO 6709 to decimal degrees (AT2)", "[container][decoders][udta][fast]") {
  const auto xyz = [](std::string_view loc) { return box(kXyz, qt_text(loc)); };
  auto w = walk_udta({xyz("+37.3349-122.0090/"), xyz("+48.8584+002.2945+035.000CRSWGS_84/"), xyz("+4821.50-00212.25/"),
                      xyz("+483000-0021000/"), xyz("hello")});
  BoxNodeT& udta = *node_at(top(w, "moov"), "udta");
  REQUIRE(udta.children.size() == 5);
  CHECK(udta.children[0]->fourcc == kXyzShown);
  CHECK(field(*udta.children[0], "location").svalue == "+37.3349-122.0090/");
  CHECK(field(*udta.children[0], "language").svalue == "eng");
  CHECK(field(*udta.children[0], "latitude").svalue == "37.3349");
  CHECK(field(*udta.children[0], "longitude").svalue == "-122.0090");
  CHECK(find_field(udta.children[0]->fields, "altitude") == nullptr);
  CHECK(field(*udta.children[1], "latitude").svalue == "48.8584");
  CHECK(field(*udta.children[1], "longitude").svalue == "2.2945");
  CHECK(field(*udta.children[1], "altitude").svalue == "35.0");
  CHECK(field(*udta.children[2], "latitude").svalue == "48.358333");   // 48 deg 21.5 min
  CHECK(field(*udta.children[2], "longitude").svalue == "-2.204167");  // 2 deg 12.25 min
  CHECK(field(*udta.children[3], "latitude").svalue == "48.5000");
  CHECK(field(*udta.children[3], "longitude").svalue == "-2.166667");
  CHECK(field(*udta.children[4], "location.derived").svalue == "not an ISO 6709 location");
}

TEST_CASE("©xyz: a location longer than the box is a truncation", "[container][decoders][udta][fast]") {
  auto w = walk_udta({box(kXyz, cat({be(40, 2), be(kEng, 2), text("+1.0+2.0/")}))});
  CHECK(has_code(*node_at(top(w, "moov"), "udta/" + kXyzShown), "CNT-1002"));
}

TEST_CASE("QuickTime text list atoms and udta name", "[container][decoders][udta][fast]") {
  auto w = walk_udta({box(kNam, cat({qt_text("Title"), qt_text("Titre", 0x15C7)})), box(kArt, qt_text("Artist")),
                      box("name", text("Clip 1"))});
  BoxNodeT& udta = *node_at(top(w, "moov"), "udta");
  REQUIRE(udta.children.size() == 3);
  const BoxNodeT& nam = *udta.children[0];
  CHECK(field(nam, "entry[0]/size").uvalue == 5);
  CHECK(field(nam, "entry[0]/language").svalue == "eng");
  CHECK(field(nam, "entry[0]/text").svalue == "Title");
  CHECK(field(nam, "entry[1]/text").svalue == "Titre");
  CHECK(field(*udta.children[1], "entry[0]/text").svalue == "Artist");
  CHECK(field(*udta.children[2], "text").svalue == "Clip 1");
}

TEST_CASE("itunes_tagged.m4a: ilst/©nam/data and trkn derived 3/12 (AT1)", "[container][decoders][udta][fast]") {
  const Bytes trkn = cat({be(0, 2), be(3, 2), be(12, 2), be(0, 2)});
  const Bytes ilst =
      box("ilst", cat({box(kNam, data_atom(1, text("Title"))), box("trkn", data_atom(0, trkn)),
                       box("tmpo", data_atom(21, be(120, 2))), box("gnre", data_atom(0, be(17, 2))),
                       box("covr", data_atom(14, cat({be(0x89504E47, 4), be(0, 4)}))),
                       box("----", cat({full("mean", 0, 0, text("com.apple.iTunes")), full("name", 0, 0, text("MOOD")),
                                        data_atom(1, text("calm"))}))}));
  auto w =
      walk_bytes(cat({ftyp("M4A "), box("moov", box("udta", full("meta", 0, 0, cat({hdlr_meta("mdir"), ilst}))))}));
  BoxNodeT& ilst_node = *node_at(top(w, "moov"), "udta/meta/ilst");
  REQUIRE(ilst_node.children.size() == 6);

  const BoxNodeT* nam = child_named(ilst_node, kNamShown);
  REQUIRE(nam != nullptr);
  REQUIRE(nam->children.size() == 1);
  const BoxNodeT& nam_data = *nam->children[0];
  CHECK(nam_data.fourcc == "data");
  CHECK(field(nam_data, "well_known_type").uvalue == 1);
  CHECK(field(nam_data, "well_known_type").svalue == "UTF-8");
  CHECK(field(nam_data, "value").svalue == "Title");

  const BoxNodeT& trkn_node = *child_named(ilst_node, "trkn");
  CHECK(trkn_node.description == "iTunes metadata item: track number");
  REQUIRE(trkn_node.children.size() == 1);
  CHECK(field(*trkn_node.children[0], "well_known_type").uvalue == 0);
  CHECK(field(*trkn_node.children[0], "value").svalue == "3/12");

  CHECK(field(*child_named(ilst_node, "tmpo")->children[0], "value").ivalue == 120);
  CHECK(field(*child_named(ilst_node, "gnre")->children[0], "value").uvalue == 17);
  CHECK(field(*child_named(ilst_node, "covr")->children[0], "value").svalue == "PNG image, 8 bytes");

  const BoxNodeT& free_form = *child_named(ilst_node, "----");
  REQUIRE(free_form.children.size() == 3);
  CHECK(field(*free_form.children[0], "text").svalue == "com.apple.iTunes");
  CHECK(field(*free_form.children[1], "text").svalue == "MOOD");
  CHECK(field(*free_form.children[2], "value").svalue == "calm");
  for (const auto& c : ilst_node.children) {
    CHECK_FALSE(has_code(*c, "CNT-1002"));
  }
}

TEST_CASE("data: the well-known type table", "[container][decoders][udta][fast]") {
  const Bytes ilst = box("ilst", cat({box("desc", data_atom(2, cat({be(0x48, 2), be(0xE9, 2)}))),  // UTF-16BE "Hé"
                                      box("ldes", data_atom(22, be(0x010203, 3))),                 // unsigned, 3 bytes
                                      box("purd", data_atom(23, be(0x3FC00000, 4))),               // float32 1.5
                                      box("soal", data_atom(24, be(0x4000000000000000ULL, 8))),    // float64 2.0
                                      box("sonm", data_atom(66, be(0xFFFE, 2))),                   // int16 -2
                                      box("soar", data_atom(77, be(7, 4))),                        // uint32
                                      box("tvsh", data_atom(13, Bytes(5, 0xFF))),                  // JPEG
                                      box("tven", data_atom(99, Bytes(3, 1))),                     // unknown type
                                      box(kCmt, data_atom(1, text("note")))}));
  auto w =
      walk_bytes(cat({ftyp("M4A "), box("moov", box("udta", full("meta", 0, 0, cat({hdlr_meta("mdir"), ilst}))))}));
  BoxNodeT& ilst_node = *node_at(top(w, "moov"), "udta/meta/ilst");
  const auto value = [&](std::string_view item) -> const FieldT& {
    BoxNodeT* it = child_named(ilst_node, item);
    REQUIRE(it != nullptr);
    REQUIRE(it->children.size() == 1);
    return field(*it->children[0], "value");
  };
  CHECK(value("desc").svalue == "H\xC3\xA9");
  CHECK(value("ldes").uvalue == 0x010203);
  CHECK(value("purd").svalue == "1.5");
  CHECK(value("soal").svalue == "2.0");
  CHECK(value("sonm").ivalue == -2);
  CHECK(value("soar").uvalue == 7);
  CHECK(value("tvsh").svalue == "JPEG image, 5 bytes");
  CHECK(value("tven").bytes.size() == 3);
  CHECK(field(*child_named(ilst_node, "tven")->children[0], "well_known_type").svalue == "unknown");
  CHECK(value(kCmtShown).svalue == "note");
}

TEST_CASE("QuickTime keys name the numeric ilst items (CNT-1006)", "[container][decoders][udta][fast]") {
  const std::string k1 = "com.apple.quicktime.location.ISO6709";
  const std::string k2 = "com.android.version";
  const Bytes keys =
      full("keys", 0, 0,
           cat({be(2, 4), be(8 + k1.size(), 4), text("mdta"), text(k1), be(8 + k2.size(), 4), text("mdta"), text(k2)}));
  const auto numeric_item = [](uint32_t index, std::string_view value) {
    const Bytes type = be(index, 4);
    return cat({be(8 + 8 + 8 + value.size(), 4), type, be(8 + 8 + value.size(), 4), text("data"), be(1, 4), be(0, 4),
                text(value)});
  };
  const Bytes ilst = box(
      "ilst", cat({numeric_item(1, "+37.3349-122.0090+012.345/"), numeric_item(2, "13"), numeric_item(3, "orphan")}));
  const Bytes meta = box("meta", cat({hdlr_meta("mdta"), keys, ilst}));  // QuickTime style: no version/flags
  auto w = walk_bytes(cat({ftyp("qt  "), box("moov", meta)}));
  BoxNodeT& m = *node_at(top(w, "moov"), "meta");
  CHECK(has_code(m, "CNT-1006"));
  const BoxNodeT& kb = *node_at(m, "keys");
  CHECK(field(kb, "entry_count").uvalue == 2);
  CHECK(field(kb, "entries/entry[0]/key_value").svalue == k1);
  CHECK(field(kb, "entries/entry[1]/key_namespace").svalue == "mdta");
  BoxNodeT& ilst_node = *node_at(m, "ilst");
  REQUIRE(ilst_node.children.size() == 3);
  CHECK(ilst_node.children[0]->description == k1);
  CHECK(field(*ilst_node.children[0], "key").svalue == k1);
  CHECK(field(*ilst_node.children[0], "key_index").svalue == "1");
  CHECK(ilst_node.children[1]->description == k2);
  CHECK(ilst_node.children[2]->description.find("no such key") != std::string::npos);
  REQUIRE(ilst_node.children[0]->children.size() == 1);
  CHECK(field(*ilst_node.children[0]->children[0], "value").svalue == "+37.3349-122.0090+012.345/");
  CHECK(field(*ilst_node.children[1]->children[0], "value").svalue == "13");
}

TEST_CASE("keys: a count beyond the payload and a key_size below 8", "[container][decoders][udta][fast]") {
  const Bytes too_many = full("keys", 0, 0, cat({be(1000, 4), be(12, 4), text("mdta"), text("abcd")}));
  const Bytes tiny = full("keys", 0, 0, cat({be(2, 4), be(4, 4), text("mdta"), be(12, 4), text("mdta"), text("abcd")}));
  auto w = walk_bytes(cat({ftyp("qt  "), box("moov", box("meta", cat({hdlr_meta("mdta"), too_many, tiny})))}));
  BoxNodeT& m = *node_at(top(w, "moov"), "meta");
  REQUIRE(m.children.size() == 3);
  CHECK(has_code(*m.children[1], "CNT-1014"));
  CHECK(has_code(*m.children[2], "CNT-1014"));
}

TEST_CASE("a keys list of the outer meta does not name the items of a nested one",
          "[container][decoders][udta][fast]") {
  const Bytes keys = full("keys", 0, 0, cat({be(1, 4), be(9, 4), text("mdta"), text("k")}));
  const Bytes item =
      cat({be(8 + 8 + 8 + 1, 4), be(1, 4), be(8 + 8 + 1, 4), text("data"), be(1, 4), be(0, 4), text("v")});
  const Bytes trak_meta = box("meta", cat({hdlr_meta("mdta"), box("ilst", item)}));
  auto w = walk_bytes(
      cat({ftyp("qt  "), box("moov", cat({box("meta", cat({hdlr_meta("mdta"), keys})), box("trak", trak_meta)}))}));
  BoxNodeT& ilst = *node_at(top(w, "moov"), "trak/meta/ilst");
  REQUIRE(ilst.children.size() == 1);
  CHECK(ilst.children[0]->description.find("no such key") != std::string::npos);
}

// ---- corpus checks --------------------------------------------------------------------------------------------

namespace {

std::string run_command(const std::string& cmd) {
  // NOLINTNEXTLINE(cert-env33-c): fixed command line, the path comes from the corpus cache
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(popen(cmd.c_str(), "r"), pclose);
  std::string out;
  if (pipe == nullptr) {
    return out;
  }
  std::array<char, 512> buf{};
  while (const size_t n = std::fread(buf.data(), 1, buf.size(), pipe.get())) {
    out.append(buf.data(), n);
  }
  return out;
}

}  // namespace

TEST_CASE("syn_m4a_itunes: ©nam is Title with well_known_type 1 (AT1)",
          "[container][decoders][udta][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_m4a_itunes");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult w = iso::walk(*file);
  BoxNodeT* ilst = node_at(top(w, "moov"), "udta/meta/ilst");
  REQUIRE(ilst != nullptr);
  const BoxNodeT* nam = child_named(*ilst, kNamShown);
  REQUIRE(nam != nullptr);
  REQUIRE(nam->children.size() == 1);
  CHECK(field(*nam->children[0], "value").svalue == "Title");
  CHECK(field(*nam->children[0], "well_known_type").uvalue == 1);
  // SPEC-ASSUMPTION(#936): recipe 70 writes no track tag, so the corpus file has no `trkn`; when a regenerated file has
  // one it reads 3/12 (the hand-built ilst test above covers the derivation).
  if (const BoxNodeT* trkn = child_named(*ilst, "trkn")) {
    CHECK(field(*trkn->children.at(0), "value").svalue == "3/12");
  }
}

TEST_CASE("syn_mp4_nero_chapters: chpl start times match ffprobe's chapters (AT3)",
          "[container][decoders][udta][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_mp4_nero_chapters");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult w = iso::walk(*file);
  BoxNodeT* chpl = node_at(top(w, "moov"), "udta/chpl");
  REQUIRE(chpl != nullptr);
  const uint64_t count = field(*chpl, "chapter_count").uvalue;
  REQUIRE(count >= 1);
  const std::string out = run_command("ffprobe -v error -show_chapters -of csv=p=0 -show_entries chapter=start_time '" +
                                      path.string() + "' 2>/dev/null");
  if (out.empty()) {
    SKIP("ffprobe is not available");
  }
  std::istringstream lines(out);
  std::string line;
  uint64_t i = 0;
  while (std::getline(lines, line) && !line.empty()) {
    REQUIRE(i < count);
    const double want = std::strtod(line.c_str(), nullptr);
    const double got =
        static_cast<double>(field(*chpl, "chapters/chapter[" + std::to_string(i) + "]/start_time").uvalue) / 1e7;
    CHECK(std::abs(want - got) < 0.001);
    ++i;
  }
  CHECK(i == count);
}

TEST_CASE("misc_pixel_motion_photo: ©xyz equals ffprobe's location tag to 4 decimals (AT2)",
          "[container][decoders][udta][needs-corpus][slow]") {
  const auto path = ovt::test::corpus_or_skip("misc_pixel_motion_photo");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult w = iso::walk(*file);
  BoxNodeT* xyz = node_at(top(w, "moov"), "udta/" + kXyzShown);
  REQUIRE(xyz != nullptr);
  const std::string tag = run_command("ffprobe -v error -show_entries format_tags=location -of csv=p=0 '" +
                                      path.string() + "' 2>/dev/null");
  if (tag.empty()) {
    SKIP("ffprobe is not available or reports no location");
  }
  char* end = nullptr;
  const double lat = std::strtod(tag.c_str(), &end);
  const double lon = std::strtod(end, nullptr);
  CHECK(std::abs(std::strtod(field(*xyz, "latitude").svalue.c_str(), nullptr) - lat) < 0.00005);
  CHECK(std::abs(std::strtod(field(*xyz, "longitude").svalue.c_str(), nullptr) - lon) < 0.00005);
}
