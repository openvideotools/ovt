// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the phase-4 hand decoders (chapter 08 §8.3, WI-4.214): the audio codec configurations `dfLa`, `dac3`,
// `dec3` and `chnl`, the spatial-media boxes, the rare ISO boxes, the 3GPP asset boxes, the QuickTime leftovers and
// the Sony/Canon `MTDT` table. All inputs are built in memory and walked through the whole walker, so the registry
// rows, the container kinds and the decoders are exercised together.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/isobmff/box_registry.h"
#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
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
Bytes zeros(size_t n) {
  return Bytes(n, 0);
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), text(type), payload});
}
Bytes full(std::string_view type, const Bytes& body, uint8_t version = 0, uint32_t flags = 0) {
  return box(type, cat({be(version, 1), be(flags, 3), body}));
}

// Packs (value, bit count) pairs MSB first, padding the last byte with zero bits.
Bytes bits(std::initializer_list<std::pair<uint64_t, unsigned>> fields) {
  Bytes out;
  unsigned used = 0;
  for (const auto& [value, n] : fields) {
    for (unsigned i = n; i > 0; --i) {
      if (used % 8U == 0) {
        out.push_back(0);
      }
      if (((value >> (i - 1U)) & 1U) != 0) {
        out.back() = static_cast<uint8_t>(out.back() | (0x80U >> (used % 8U)));
      }
      ++used;
    }
  }
  return out;
}

constexpr uint32_t kEng = 0x15C7;  // the packed language code of "eng"

Bytes ftyp() {
  return box("ftyp", cat({text("isom"), be(0, 4), text("isom")}));
}
Bytes hdlr(std::string_view handler) {
  return full("hdlr", cat({be(0, 4), text(handler), zeros(12), cstr("")}));
}
Bytes sample_prefix() {
  return cat({zeros(6), be(1, 2)});
}
Bytes audio_entry_body(uint16_t channels) {
  return cat({sample_prefix(), zeros(8), be(channels, 2), be(16, 2), zeros(4), be(48000U << 16U, 4)});
}
Bytes visual_entry_body() {
  return cat({sample_prefix(), zeros(16), be(64, 2), be(64, 2), be(0x480000, 4), be(0x480000, 4), zeros(4), be(1, 2),
              zeros(32), be(24, 2), be(0xFFFF, 2)});
}

// moov/trak/mdia{hdlr, minf/stbl/stsd{entry}}.
Bytes file_with_entry(std::string_view handler, std::string_view entry_type, const Bytes& entry_body) {
  const Bytes stsd = full("stsd", cat({be(1, 4), box(entry_type, entry_body)}));
  return cat({ftyp(), box("moov", box("trak", box("mdia", cat({hdlr(handler), box("minf", box("stbl", stsd))}))))});
}

iso::WalkResult walk_bytes(const Bytes& data) {
  const ovt::io::MemoryFile file(data);
  return iso::walk(file);
}

BoxNodeT* child_named(BoxNodeT& n, std::string_view name) {
  const auto it = std::ranges::find_if(n.children, [&](const auto& c) { return c->fourcc == name; });
  return it == n.children.end() ? nullptr : it->get();
}

BoxNodeT* node_at(iso::WalkResult& w, std::string_view path) {
  const size_t first = path.find('/');
  const std::string_view head = path.substr(0, first);
  const auto it = std::ranges::find_if(w.top_level, [&](const auto& b) { return b->fourcc == head; });
  BoxNodeT* cur = it == w.top_level.end() ? nullptr : it->get();
  path = first == std::string_view::npos ? std::string_view{} : path.substr(first + 1);
  while (cur != nullptr && !path.empty()) {
    const size_t slash = path.find('/');
    cur = child_named(*cur, path.substr(0, slash));
    path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
  }
  return cur;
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

constexpr std::string_view kStsd = "moov/trak/mdia/minf/stbl/stsd/";

// Walks a file whose single sample entry has `children` after the entry fields and returns the entry node.
struct Entry {
  iso::WalkResult walked;
  BoxNodeT* node = nullptr;
};
Entry walk_entry(std::string_view handler, std::string_view type, const Bytes& entry_fields, const Bytes& children) {
  Entry e;
  e.walked = walk_bytes(file_with_entry(handler, type, cat({entry_fields, children})));
  e.node = node_at(e.walked, std::string(kStsd) + std::string(type));
  REQUIRE(e.node != nullptr);
  return e;
}

}  // namespace

// ---- audio codec configurations --------------------------------------------------------------------------------

TEST_CASE("dec3 built from the Annex F layout decodes data_rate, num_ind_sub and the Atmos flag (AT1)",
          "[container][decoders][phase4][fast]") {
  // data_rate 768 kbit/s, num_ind_sub 1 (two independent substreams), the first with one dependent substream, and
  // flag_ec3_extension_type_a 1 with complexity index 16.
  const Bytes dec3 =
      bits({{768, 13}, {1, 3},  // data_rate, num_ind_sub
            {0, 2},    {16, 5}, {0, 1}, {0, 1}, {0, 3}, {7, 3}, {1, 1}, {0, 3}, {1, 4}, {0x1A5, 9}, {0, 2}, {16, 5},
            {0, 1},    {0, 1},  {0, 3}, {2, 3}, {0, 1}, {0, 3}, {0, 4}, {0, 1}, {0, 7}, {1, 1},     {16, 8}});
  Entry e = walk_entry("soun", "ec-3", audio_entry_body(6), box("dec3", dec3));
  BoxNodeT* d = child_named(*e.node, "dec3");
  REQUIRE(d != nullptr);
  CHECK(field(*d, "data_rate").uvalue == 768);
  CHECK(field(*d, "data_rate").svalue == "768 kbit/s");
  CHECK(field(*d, "num_ind_sub").uvalue == 1);
  CHECK(field(*d, "substreams/substream[0]/fscod").svalue == "48000 Hz");
  CHECK(field(*d, "substreams/substream[0]/acmod").uvalue == 7);
  CHECK(field(*d, "substreams/substream[0]/acmod").svalue == "3/2 (L, C, R, SL, SR)");
  CHECK(field(*d, "substreams/substream[0]/lfeon").svalue == "LFE present");
  CHECK(field(*d, "substreams/substream[0]/num_dep_sub").uvalue == 1);
  CHECK(field(*d, "substreams/substream[0]/chan_loc").uvalue == 0x1A5);
  CHECK(field(*d, "substreams/substream[1]/acmod").uvalue == 2);
  CHECK(find_field(field(*d, "substreams/substream[1]").children, "chan_loc") == nullptr);
  CHECK(field(*d, "flag_ec3_extension_type_a").uvalue == 1);
  CHECK(field(*d, "flag_ec3_extension_type_a").svalue == "Dolby Atmos (JOC)");
  CHECK(field(*d, "complexity_index_type_a").uvalue == 16);
  CHECK(d->diagnostics.empty());
}

TEST_CASE("dec3 without the extension and with chan_loc absent when num_dep_sub is 0",
          "[container][decoders][phase4][fast]") {
  const Bytes dec3 =
      bits({{192, 13}, {0, 3}, {1, 2}, {8, 5}, {0, 1}, {0, 1}, {0, 3}, {2, 3}, {0, 1}, {0, 3}, {0, 4}, {0, 1}});
  Entry e = walk_entry("soun", "ec-3", audio_entry_body(2), box("dec3", dec3));
  BoxNodeT* d = child_named(*e.node, "dec3");
  REQUIRE(d != nullptr);
  CHECK(field(*d, "substreams/substream[0]/fscod").svalue == "44100 Hz");
  CHECK(field(*d, "substreams/substream[0]/acmod").svalue == "2/0 (L, R)");
  CHECK(find_field(d->fields, "flag_ec3_extension_type_a") == nullptr);
  CHECK(d->diagnostics.empty());
}

TEST_CASE("dac3 fields with their derived names", "[container][decoders][phase4][fast]") {
  const Bytes dac3 = bits({{0, 2}, {8, 5}, {0, 3}, {7, 3}, {1, 1}, {18, 5}, {0, 5}});
  Entry e = walk_entry("soun", "ac-3", audio_entry_body(6), box("dac3", dac3));
  BoxNodeT* d = child_named(*e.node, "dac3");
  REQUIRE(d != nullptr);
  CHECK(field(*d, "fscod").svalue == "48000 Hz");
  CHECK(field(*d, "bsid").uvalue == 8);
  CHECK(field(*d, "bsmod").svalue == "complete main (CM)");
  CHECK(field(*d, "acmod").svalue == "3/2 (L, C, R, SL, SR)");
  CHECK(field(*d, "lfeon").uvalue == 1);
  CHECK(field(*d, "bit_rate_code").svalue == "640 kbit/s");
  CHECK(d->diagnostics.empty());
}

TEST_CASE("dfLa: STREAMINFO decodes sample rate, channels and bit depth", "[container][decoders][phase4][fast]") {
  const Bytes info = cat({be(4096, 2), be(4096, 2), be(0, 3), be(15000, 3),
                          bits({{44100, 20}, {1, 3}, {15, 5}, {441000, 36}}), Bytes(16, 0xAB)});
  const Bytes blocks = cat({be(0x80, 1), be(34, 3), info});
  Entry e = walk_entry("soun", "fLaC", audio_entry_body(2), full("dfLa", blocks));
  BoxNodeT* d = child_named(*e.node, "dfLa");
  REQUIRE(d != nullptr);
  CHECK(field(*d, "metadata_block[0]/last_metadata_block_flag").uvalue == 1);
  CHECK(field(*d, "metadata_block[0]/block_type").svalue == "STREAMINFO");
  CHECK(field(*d, "metadata_block[0]/sample_rate").uvalue == 44100);
  CHECK(field(*d, "metadata_block[0]/channels_minus1").svalue == "2 channels");
  CHECK(field(*d, "metadata_block[0]/bps_minus1").svalue == "16 bits per sample");
  CHECK(field(*d, "metadata_block[0]/total_samples").uvalue == 441000);
  CHECK(field(*d, "metadata_block[0]/max_frame_size").uvalue == 15000);
  CHECK(field(*d, "metadata_block[0]/md5").bytes == Bytes(16, 0xAB));
  CHECK(d->diagnostics.empty());
}

TEST_CASE("dfLa: a block longer than the box is CNT-1014", "[container][decoders][phase4][fast]") {
  Entry e = walk_entry("soun", "fLaC", audio_entry_body(2), full("dfLa", cat({be(0x04, 1), be(9999, 3), zeros(4)})));
  BoxNodeT* d = child_named(*e.node, "dfLa");
  REQUIRE(d != nullptr);
  CHECK(has_code(*d, "CNT-1014"));
}

TEST_CASE("chnl: defined layout, explicit speakers and objects", "[container][decoders][phase4][fast]") {
  SECTION("defined layout 6 (5.1)") {
    Entry e = walk_entry("soun", "mp4a", audio_entry_body(6), full("chnl", cat({be(1, 1), be(6, 1), be(0, 8)})));
    BoxNodeT* d = child_named(*e.node, "chnl");
    REQUIRE(d != nullptr);
    CHECK(field(*d, "definedLayout").svalue == "C L R Ls Rs LFE");
    CHECK(field(*d, "omittedChannelsMap").uvalue == 0);
  }
  SECTION("explicit speaker positions use the channel count of the entry") {
    const Bytes body = cat({be(1, 1), be(0, 1), be(0, 1), be(126, 1), be(0xFFB0, 2), be(10, 1)});
    Entry e = walk_entry("soun", "mp4a", audio_entry_body(2), full("chnl", body));
    BoxNodeT* d = child_named(*e.node, "chnl");
    REQUIRE(d != nullptr);
    CHECK(field(*d, "speakers/speaker[0]/speaker_position").svalue == "L");
    CHECK(field(*d, "speakers/speaker[1]/speaker_position").svalue == "explicit position");
    CHECK(field(*d, "speakers/speaker[1]/azimuth").ivalue == -80);
    CHECK(field(*d, "speakers/speaker[1]/elevation").ivalue == 10);
    CHECK(d->diagnostics.empty());
  }
  SECTION("object structure") {
    Entry e = walk_entry("soun", "mp4a", audio_entry_body(2), full("chnl", cat({be(2, 1), be(12, 1)})));
    CHECK(field(*child_named(*e.node, "chnl"), "object_count").uvalue == 12);
  }
}

// ---- spatial media --------------------------------------------------------------------------------------------

TEST_CASE("sv3d: proj/equi bounds decode, st3d names the stereo mode (AT2)", "[container][decoders][phase4][fast]") {
  const Bytes equi = full("equi", cat({be(0, 4), be(0, 4), be(0x40000000, 4), be(0x40000000, 4)}));
  const Bytes proj = box("proj", cat({full("prhd", cat({be(0x00100000, 4), be(0, 4), be(0xFFF00000, 4)})), equi}));
  const Bytes sv3d = box("sv3d", cat({full("svhd", cstr("OVT test")), proj}));
  Entry e = walk_entry("vide", "avc1", visual_entry_body(), cat({full("st3d", be(1, 1)), sv3d}));
  CHECK(field(*child_named(*e.node, "st3d"), "stereo_mode").svalue == "top-bottom");
  BoxNodeT* s = child_named(*e.node, "sv3d");
  REQUIRE(s != nullptr);
  CHECK(field(*child_named(*s, "svhd"), "metadata_source").svalue == "OVT test");
  BoxNodeT* p = child_named(*s, "proj");
  REQUIRE(p != nullptr);
  CHECK(field(*child_named(*p, "prhd"), "pose_yaw_degrees").svalue == "16.0");
  CHECK(field(*child_named(*p, "prhd"), "pose_roll_degrees").svalue == "-16.0");
  BoxNodeT* q = child_named(*p, "equi");
  REQUIRE(q != nullptr);
  CHECK(field(*q, "projection_bounds_top").uvalue == 0);
  CHECK(field(*q, "projection_bounds_left").uvalue == 0x40000000);
  CHECK(field(*q, "projection_bounds_left").svalue == "0.25");
  CHECK(q->diagnostics.empty());
}

TEST_CASE("cbmp: layout and padding", "[container][decoders][phase4][fast]") {
  Entry e = walk_entry("vide", "avc1", visual_entry_body(),
                       box("sv3d", box("proj", full("cbmp", cat({be(0, 4), be(2, 4)})))));
  BoxNodeT* c = node_at(e.walked, std::string(kStsd) + "avc1/sv3d/proj/cbmp");
  REQUIRE(c != nullptr);
  CHECK(field(*c, "layout").uvalue == 0);
  CHECK(field(*c, "padding").uvalue == 2);
}

// ---- rare ISO boxes -------------------------------------------------------------------------------------------

TEST_CASE("ccst bit fields", "[container][decoders][phase4][fast]") {
  auto w = walk_bytes(cat(
      {box("meta", cat({be(0, 4), box("iprp", box("ipco", full("ccst", bits({{1, 1}, {0, 1}, {3, 4}, {0, 26}}))))})),
       ftyp()}));
  BoxNodeT* c = node_at(w, "meta/iprp/ipco/ccst");
  REQUIRE(c != nullptr);
  CHECK(field(*c, "all_ref_pics_intra").uvalue == 1);
  CHECK(field(*c, "intra_pred_used").uvalue == 0);
  CHECK(field(*c, "max_ref_per_pic").uvalue == 3);
}

TEST_CASE("padb, stdp and stsh in stbl", "[container][decoders][phase4][fast]") {
  const Bytes stbl =
      box("stbl", cat({full("padb", cat({be(3, 4), be(0x12, 1), be(0x30, 1)})), full("stdp", cat({be(7, 2), be(9, 2)})),
                       full("stsh", cat({be(2, 4), be(5, 4), be(1, 4), be(9, 4), be(4, 4)}))}));
  auto w = walk_bytes(cat({ftyp(), box("moov", box("trak", box("mdia", box("minf", stbl))))}));
  const std::string base = "moov/trak/mdia/minf/stbl/";
  BoxNodeT* padb = node_at(w, base + "padb");
  REQUIRE(padb != nullptr);
  CHECK(field(*padb, "sample_count").uvalue == 3);
  CHECK(field(*padb, "entries/entry[0]/pad1").uvalue == 1);
  CHECK(field(*padb, "entries/entry[0]/pad2").uvalue == 2);
  CHECK(field(*padb, "entries/entry[1]/pad1").uvalue == 3);
  CHECK(padb->diagnostics.empty());
  BoxNodeT* stdp = node_at(w, base + "stdp");
  REQUIRE(stdp != nullptr);
  CHECK(field(*stdp, "priorities/priority[1]").uvalue == 9);
  BoxNodeT* stsh = node_at(w, base + "stsh");
  REQUIRE(stsh != nullptr);
  CHECK(field(*stsh, "entries/entry[1]/sync_sample_number").uvalue == 4);
  CHECK(has_code(*stsh, "CNT-1030"));
  CHECK_FALSE(has_code(*stsh, "CNT-1014"));
}

TEST_CASE("stsh and padb with a count beyond the payload are CNT-1014", "[container][decoders][phase4][fast]") {
  const Bytes stbl = box("stbl", cat({full("stsh", cat({be(100, 4), be(1, 4), be(2, 4)})), full("padb", be(9000, 4))}));
  auto w = walk_bytes(cat({ftyp(), box("moov", box("trak", box("mdia", box("minf", stbl))))}));
  const std::string base = "moov/trak/mdia/minf/stbl/";
  CHECK(has_code(*node_at(w, base + "stsh"), "CNT-1014"));
  CHECK(has_code(*node_at(w, base + "padb"), "CNT-1014"));
}

TEST_CASE("trgr and grpl are walked: track groups and entity groups", "[container][decoders][phase4][fast]") {
  const Bytes trgr = box("trgr", full("msrc", be(77, 4)));
  const Bytes grpl = box("grpl", cat({full("altr", cat({be(5, 4), be(2, 4), be(10, 4), be(11, 4)})),
                                      full("ster", cat({be(6, 4), be(1, 4), be(12, 4)}))}));
  auto w = walk_bytes(cat({ftyp(), box("moov", box("trak", trgr)), box("meta", cat({be(0, 4), grpl}))}));
  BoxNodeT* msrc = node_at(w, "moov/trak/trgr/msrc");
  REQUIRE(msrc != nullptr);
  CHECK(field(*msrc, "track_group_id").uvalue == 77);
  BoxNodeT* altr = node_at(w, "meta/grpl/altr");
  REQUIRE(altr != nullptr);
  CHECK(field(*altr, "group_id").uvalue == 5);
  CHECK(field(*altr, "num_entities_in_group").uvalue == 2);
  CHECK(field(*altr, "entity_ids/entity_id[1]").uvalue == 11);
  CHECK(field(*node_at(w, "meta/grpl/ster"), "entity_ids/entity_id[0]").uvalue == 12);
}

TEST_CASE("ipro lists its sinf children", "[container][decoders][phase4][fast]") {
  const Bytes sinf = box("sinf", cat({box("frma", text("avc1")), full("schm", cat({text("cenc"), be(0x10000, 4)}))}));
  auto w = walk_bytes(cat({ftyp(), box("meta", cat({be(0, 4), full("ipro", cat({be(1, 2), sinf}))}))}));
  BoxNodeT* ipro = node_at(w, "meta/ipro");
  REQUIRE(ipro != nullptr);
  CHECK(field(*ipro, "protection_count").uvalue == 1);
  REQUIRE(ipro->children.size() == 1);
  CHECK(ipro->children[0]->fourcc == "sinf");
  CHECK(node_at(w, "meta/ipro/sinf/frma") != nullptr);
}

TEST_CASE("xml and bxml: the text, a preview past 256 characters, the binary payload",
          "[container][decoders][phase4][fast]") {
  const std::string longtext(300, 'x');
  auto w = walk_bytes(cat({ftyp(), box("meta", cat({be(0, 4), full("xml ", text("<a/>")), full("xml ", text(longtext)),
                                                    full("bxml", Bytes{1, 2, 3})}))}));
  BoxNodeT* meta = node_at(w, "meta");
  REQUIRE(meta != nullptr);
  REQUIRE(meta->children.size() == 3);
  CHECK(field(*meta->children[0], "xml").svalue == "<a/>");
  CHECK(find_field(meta->children[0]->fields, "xml.derived") == nullptr);
  CHECK(field(*meta->children[1], "xml").svalue == longtext);
  CHECK(field(*meta->children[1], "xml.derived").svalue == std::string(256, 'x') + "...");
  CHECK(field(*meta->children[2], "data").bytes == Bytes{1, 2, 3});
}

// ---- 3GPP asset boxes -----------------------------------------------------------------------------------------

TEST_CASE("3GPP asset boxes: language and strings, UTF-16 with a byte order mark",
          "[container][decoders][phase4][fast]") {
  const Bytes utf16 = cat({be(0xFEFF, 2), be('H', 2), be(0xE9, 2), be(0xD83D, 2), be(0xDE00, 2), be(0, 2)});
  const Bytes loci = cat({be(kEng, 2), cstr("Home"), be(1, 1), be(0x00020000, 4), be(0xFFFF0000, 4), be(0x000A8000, 4),
                          cstr("Earth"), cstr("note")});
  auto w =
      walk_bytes(cat({ftyp(), box("moov", box("udta", cat({full("titl", cat({be(kEng, 2), cstr("My Title")})),
                                                           full("dscp", cat({be(kEng, 2), utf16})),
                                                           full("albm", cat({be(kEng, 2), cstr("Album"), be(4, 1)})),
                                                           full("yrrc", be(2026, 2)), full("loci", loci)})))}));
  BoxNodeT* udta = node_at(w, "moov/udta");
  REQUIRE(udta != nullptr);
  REQUIRE(udta->children.size() == 5);
  CHECK(field(*udta->children[0], "language").svalue == "eng");
  CHECK(field(*udta->children[0], "title").svalue == "My Title");
  CHECK(field(*udta->children[1], "description").svalue == "H\xC3\xA9\xF0\x9F\x98\x80");
  CHECK(field(*udta->children[2], "album_title").svalue == "Album");
  CHECK(field(*udta->children[2], "track_number").uvalue == 4);
  CHECK(field(*udta->children[3], "recording_year").uvalue == 2026);
  const BoxNodeT& l = *udta->children[4];
  CHECK(field(l, "name").svalue == "Home");
  CHECK(field(l, "role").svalue == "real location");
  CHECK(field(l, "longitude").svalue == "2.0");
  CHECK(field(l, "latitude").svalue == "-1.0");
  CHECK(field(l, "altitude").svalue == "10.5");
  CHECK(field(l, "astronomical_body").svalue == "Earth");
  CHECK(field(l, "additional_notes").svalue == "note");
  for (const auto& c : udta->children) {
    CHECK(c->diagnostics.empty());
  }
}

TEST_CASE("3GPP kywd, rtng and clsf", "[container][decoders][phase4][fast]") {
  const Bytes kywd = cat({be(kEng, 2), be(2, 1), be(4, 1), cstr("one"), be(4, 1), cstr("two")});
  auto w = walk_bytes(cat(
      {ftyp(), box("moov", box("udta", cat({full("kywd", kywd),
                                            full("rtng", cat({text("ESRB"), text("crit"), be(kEng, 2), cstr("E")})),
                                            full("clsf", cat({text("ENT1"), be(3, 2), be(kEng, 2), cstr("x")}))})))}));
  BoxNodeT* udta = node_at(w, "moov/udta");
  REQUIRE(udta != nullptr);
  REQUIRE(udta->children.size() == 3);
  CHECK(field(*udta->children[0], "keywords/keyword[1]/keyword_info").svalue == "two");
  CHECK(field(*udta->children[1], "rating_entity").svalue == "ESRB");
  CHECK(field(*udta->children[1], "rating_info").svalue == "E");
  CHECK(field(*udta->children[2], "classification_table").uvalue == 3);
  CHECK(field(*udta->children[2], "classification_info").svalue == "x");
}

TEST_CASE("3GPP UTF-16 text: unpaired surrogates become U+FFFD, kywd keywords may be UTF-16",
          "[container][decoders][phase4][fast]") {
  // Little endian with a byte order mark: a lone low surrogate, a high surrogate not followed by a low one, then "A".
  const Bytes lone = cat({Bytes{0xFF, 0xFE}, Bytes{0x00, 0xDE}, Bytes{0x3D, 0xD8}, Bytes{0x41, 0x00}, Bytes{0, 0}});
  // A high surrogate followed by a plain letter must not swallow the letter.
  const Bytes high_then_a = cat({be(0xFEFF, 2), be(0xD83D, 2), be('B', 2), be(0, 2)});
  const Bytes utf16_keyword = cat({be(0xFEFF, 2), be('k', 2), be(0xE9, 2)});
  const Bytes kywd = cat({be(kEng, 2), be(1, 1), be(6, 1), utf16_keyword});
  auto w = walk_bytes(cat(
      {ftyp(), box("moov", box("udta", cat({full("titl", cat({be(kEng, 2), lone})),
                                            full("dscp", cat({be(kEng, 2), high_then_a})), full("kywd", kywd)})))}));
  BoxNodeT* udta = node_at(w, "moov/udta");
  REQUIRE(udta != nullptr);
  REQUIRE(udta->children.size() == 3);
  CHECK(field(*udta->children[0], "title").svalue ==
        "\xEF\xBF\xBD\xEF\xBF\xBD"
        "A");
  CHECK(field(*udta->children[1], "description").svalue ==
        "\xEF\xBF\xBD"
        "B");
  CHECK(field(*udta->children[2], "keywords/keyword[0]/keyword_info").svalue == "k\xC3\xA9");
  for (const auto& c : udta->children) {
    CHECK(c->diagnostics.empty());
  }
}

TEST_CASE("an iTunes gnre item keeps its data atom and is not read as a 3GPP FullBox",
          "[container][decoders][phase4][fast]") {
  const Bytes data = box("data", cat({be(0, 4), be(0, 4), be(0x0015, 2)}));
  auto w = walk_bytes(cat(
      {ftyp(), box("moov", box("udta", box("meta", cat({be(0, 4), hdlr("mdir"), box("ilst", box("gnre", data))}))))}));
  BoxNodeT* gnre = node_at(w, "moov/udta/meta/ilst/gnre");
  REQUIRE(gnre != nullptr);
  CHECK(find_field(gnre->fields, "language") == nullptr);
  CHECK(child_named(*gnre, "data") != nullptr);
}

// ---- QuickTime leftovers --------------------------------------------------------------------------------------

TEST_CASE("QuickTime text sample entry", "[container][decoders][phase4][fast]") {
  const Bytes body =
      cat({sample_prefix(), be(0x4000, 4), be(1, 4),      be(0xFFFF, 2), be(0, 2), be(0, 2),      be(0, 2),
           be(0, 2),        be(480, 2),    be(640, 2),    zeros(8),      be(3, 2), be(1, 2),      be(0, 1),
           be(0, 2),        be(0x1111, 2), be(0x2222, 2), be(0x3333, 2), be(4, 1), text("Geneva")});
  auto w = walk_bytes(file_with_entry("text", "text", body));
  BoxNodeT* t = node_at(w, std::string(kStsd) + "text");
  REQUIRE(t != nullptr);
  CHECK(field(*t, "display_flags").uvalue == 0x4000);
  CHECK(field(*t, "text_justification").svalue == "center");
  CHECK(field(*t, "background_color/background_color[0]").uvalue == 0xFFFF);
  CHECK(field(*t, "default_text_box/bottom").ivalue == 480);
  CHECK(field(*t, "font_number").uvalue == 3);
  CHECK(field(*t, "foreground_color/foreground_color[2]").uvalue == 0x3333);
  CHECK(field(*t, "text_name_length").uvalue == 4);
  CHECK(field(*t, "text_name").svalue == "Gene");
}

TEST_CASE("tcmi, load, clip/crgn, matt/kmat and glbl", "[container][decoders][phase4][fast]") {
  const Bytes tcmi = full("tcmi", cat({be(1, 2), be(2, 2), be(12, 2), be(1, 2), be(2, 2), be(3, 2), be(4, 2), be(5, 2),
                                       be(6, 2), be(4, 1), text("Mono")}));
  const Bytes gmhd = box("gmhd", box("tmcd", tcmi));
  const Bytes load = box("load", cat({be(0xFFFFFFFF, 4), be(500, 4), be(1, 4), be(0x20, 4)}));
  const Bytes clip =
      box("clip", box("crgn", cat({be(14, 2), be(1, 2), be(2, 2), be(3, 2), be(4, 2), Bytes{9, 8, 7, 6}})));
  const Bytes matt = box("matt", full("kmat", Bytes{5, 5, 5}));
  auto w = walk_bytes(cat({ftyp(), box("moov", box("trak", cat({load, clip, matt, box("mdia", box("minf", gmhd))})))}));
  const std::string trak = "moov/trak/";
  BoxNodeT* t = node_at(w, trak + "mdia/minf/gmhd/tmcd/tcmi");
  REQUIRE(t != nullptr);
  CHECK(field(*t, "text_size").uvalue == 12);
  CHECK(field(*t, "background_color/background_color[2]").uvalue == 6);
  CHECK(field(*t, "font_name").svalue == "Mono");
  BoxNodeT* l = node_at(w, trak + "load");
  REQUIRE(l != nullptr);
  CHECK(field(*l, "preload_duration").ivalue == 500);
  CHECK(field(*l, "preload_flags").svalue == "preload always");
  BoxNodeT* c = node_at(w, trak + "clip/crgn");
  REQUIRE(c != nullptr);
  CHECK(field(*c, "region_size").uvalue == 14);
  CHECK(field(*c, "region_boundary_box/right").ivalue == 4);
  CHECK(field(*c, "clip_region_data").bytes == Bytes{9, 8, 7, 6});
  CHECK(c->diagnostics.empty());
  BoxNodeT* k = node_at(w, trak + "matt/kmat");
  REQUIRE(k != nullptr);
  CHECK(field(*k, "matte_data").bytes == Bytes{5, 5, 5});

  Entry g = walk_entry("vide", "avc1", visual_entry_body(), box("glbl", Bytes{1, 2, 3, 4}));
  CHECK(field(*child_named(*g.node, "glbl"), "global_header").bytes == Bytes{1, 2, 3, 4});
}

// ---- Sony / Canon ---------------------------------------------------------------------------------------------

TEST_CASE("USMT uuid container holds an MTDT table", "[container][decoders][phase4][fast]") {
  const Bytes usertype = {0x55, 0x53, 0x4D, 0x54, 0x21, 0xD2, 0x4F, 0xCE,
                          0xBB, 0x88, 0x69, 0x5C, 0xFA, 0xC9, 0xC7, 0x40};
  const Bytes entries = cat({be(2, 2), be(8 + 3, 2), be(0x15C7, 2), be(1, 2), be(0, 2), text("abc"), be(8 + 1, 2),
                             be(0, 2), be(0, 2), be(2, 2), Bytes{0x7F}});
  auto w = walk_bytes(cat({ftyp(), box("moov", box("uuid", cat({usertype, box("MTDT", entries)})))}));
  BoxNodeT* mtdt = node_at(w, "moov/uuid/MTDT");
  REQUIRE(mtdt != nullptr);
  CHECK(field(*mtdt, "entry_count").uvalue == 2);
  CHECK(field(*mtdt, "entries/entry[0]/language").uvalue == 0x15C7);
  CHECK(field(*mtdt, "entries/entry[0]/value").bytes == text("abc"));
  CHECK(field(*mtdt, "entries/entry[1]/type").uvalue == 2);
  CHECK(mtdt->diagnostics.empty());
}

TEST_CASE("MTDT: an entry larger than the box is CNT-1014", "[container][decoders][phase4][fast]") {
  const Bytes usertype = {0x55, 0x53, 0x4D, 0x54, 0x21, 0xD2, 0x4F, 0xCE,
                          0xBB, 0x88, 0x69, 0x5C, 0xFA, 0xC9, 0xC7, 0x40};
  auto w = walk_bytes(
      cat({ftyp(), box("moov", box("uuid", cat({usertype, box("MTDT", cat({be(1, 2), be(500, 2), zeros(6)}))})))}));
  CHECK(has_code(*node_at(w, "moov/uuid/MTDT"), "CNT-1014"));
}

// ---- registry --------------------------------------------------------------------------------------------------

TEST_CASE("every phase-4 fourcc has a hand decoder in its context", "[container][decoders][phase4][fast]") {
  struct Row {
    std::string_view fourcc;
    std::vector<std::string_view> chain;
  };
  const std::vector<Row> rows = {
      {"dfLa", {"stsd", "fLaC"}},
      {"dac3", {"stsd", "ac-3"}},
      {"dec3", {"stsd", "ec-3"}},
      {"chnl", {"stsd", "mp4a"}},
      {"ccst", {"meta", "iprp", "ipco"}},
      {"st3d", {"stsd", "avc1"}},
      {"svhd", {"stsd", "avc1", "sv3d"}},
      {"prhd", {"avc1", "sv3d", "proj"}},
      {"equi", {"avc1", "sv3d", "proj"}},
      {"cbmp", {"avc1", "sv3d", "proj"}},
      {"padb", {"stbl"}},
      {"stdp", {"stbl"}},
      {"stsh", {"stbl"}},
      {"altr", {"meta", "grpl"}},
      {"ipro", {"meta"}},
      {"xml ", {"meta"}},
      {"bxml", {"meta"}},
      {"titl", {"moov", "udta"}},
      {"dscp", {"moov", "udta"}},
      {"perf", {"moov", "udta"}},
      {"auth", {"moov", "udta"}},
      {"gnre", {"moov", "udta"}},
      {"albm", {"moov", "udta"}},
      {"yrrc", {"moov", "udta"}},
      {"kywd", {"moov", "udta"}},
      {"rtng", {"moov", "udta"}},
      {"clsf", {"moov", "udta"}},
      {"loci", {"moov", "udta"}},
      {"text", {"stsd"}},
      {"tcmi", {"gmhd", "tmcd"}},
      {"load", {"trak"}},
      {"crgn", {"trak", "clip"}},
      {"kmat", {"trak", "matt"}},
      {"glbl", {"stsd", "avc1"}},
      {"MTDT", {"moov", "uuid"}},
      {"msrc", {"trak", "trgr"}},
  };
  for (const Row& r : rows) {
    iso::BoxContext ctx;
    for (const std::string_view s : r.chain) {
      iso::FourCC cc{};
      std::copy_n(s.begin(), cc.size(), cc.begin());
      ctx.ancestors.push_back(cc);
    }
    const iso::RegistryEntry* e = iso::lookup(r.fourcc, ctx);
    INFO(r.fourcc);
    REQUIRE(e != nullptr);
    CHECK(e->decoder != nullptr);
  }
}

// ---- corpus files (needs-corpus: skipped when the Mini cache lacks them)
// ----------------------------------------------

namespace {

Bytes read_corpus_file(const std::string& id) {
  const auto path = ovt::test::corpus_or_skip(id);
  std::ifstream in(path, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Every node named `name` anywhere under `n`.
void collect(BoxNodeT& n, std::string_view name, std::vector<BoxNodeT*>& out) {
  if (n.fourcc == name) {
    out.push_back(&n);
  }
  for (const auto& c : n.children) {
    collect(*c, name, out);
  }
}

}  // namespace

TEST_CASE("syn_3gp_asset: a real 3GP file's titl and loci decode with the language tag (AT1)",
          "[container][decoders][phase4][needs-corpus][fast]") {
  auto w = walk_bytes(read_corpus_file("syn_3gp_asset"));
  std::vector<BoxNodeT*> titl;
  std::vector<BoxNodeT*> loci;
  for (const auto& top : w.top_level) {
    collect(*top, "titl", titl);
    collect(*top, "loci", loci);
  }
  REQUIRE(titl.size() == 1);
  REQUIRE(loci.size() == 1);
  CHECK(field(*titl[0], "title").svalue == "Title");
  CHECK_FALSE(field(*titl[0], "language").svalue.empty());
  CHECK_FALSE(field(*loci[0], "language").svalue.empty());
  CHECK(std::abs(std::stod(field(*loci[0], "latitude").svalue) - 48.8584) < 1e-3);
  CHECK(std::abs(std::stod(field(*loci[0], "longitude").svalue) - 2.2945) < 1e-3);
  CHECK(titl[0]->diagnostics.empty());
  CHECK(loci[0]->diagnostics.empty());
}

TEST_CASE("syn_mov_text_chapters: the QuickTime text sample entry decodes (AT2)",
          "[container][decoders][phase4][needs-corpus][fast]") {
  auto w = walk_bytes(read_corpus_file("syn_mov_text_chapters"));
  std::vector<BoxNodeT*> stsds;
  for (const auto& top : w.top_level) {
    collect(*top, "stsd", stsds);
  }
  BoxNodeT* text = nullptr;
  for (BoxNodeT* stsd : stsds) {
    if (BoxNodeT* t = child_named(*stsd, "text")) {
      text = t;
    }
  }
  REQUIRE(text != nullptr);
  CHECK(field(*text, "data_reference_index").uvalue == 1);
  CHECK(field(*text, "display_flags").uvalue == 1);
  CHECK(find_field(text->fields, "default_text_box") != nullptr);
  // FFmpeg's chapter track writes a 3GPP timed-text (tx3g) layout under the `text` fourcc, so the reserved fields of
  // the QTFF layout read non-zero (CNT-1007): the fields decode, the diagnostics are expected for this producer.
  for (const auto& d : text->diagnostics) {
    CHECK(d->code == "CNT-1007");
  }
}

// ---- goldens (WI-4.214c): the box tree of the phase-4 synthetic files against MP4Box and mp4ff ---------------------

namespace {

using Tree = std::vector<std::pair<std::string, uint64_t>>;  // path ("moov/trak[2]/mdia") and box size, in file order

// The golden paths: a `[n]` index only among same-fourcc siblings (chapter 14 §14.4.0).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the box depth
void tree_of(const std::vector<std::unique_ptr<BoxNodeT>>& boxes, const std::string& parent, Tree& out) {
  std::map<std::string, int> total;
  for (const auto& b : boxes) {
    ++total[b->fourcc];
  }
  std::map<std::string, int> seen;
  for (const auto& b : boxes) {
    std::string path = parent.empty() ? b->fourcc : parent + "/" + b->fourcc;
    if (total[b->fourcc] > 1) {
      path += "[" + std::to_string(++seen[b->fourcc]) + "]";
    }
    out.emplace_back(path, b->file_span->length());
    tree_of(b->children, path, out);
  }
}

Tree golden_tree(const std::string& id, std::string_view oracle) {
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/isobmff" /
                   (id + "." + std::string(oracle) + ".json"));
  REQUIRE(in.good());
  Tree t;
  for (const auto& b : nlohmann::json::parse(in)) {
    t.emplace_back(b.at("path").get<std::string>(), b.at("size").get<uint64_t>());
  }
  return t;
}

// The paths of the KNOWN_DIFFS.md rows `| id | only-in:mp4box-diso | path |` of `id`: boxes only MP4Box lists.
std::set<std::string, std::less<>> only_in_diso(const std::string& id) {
  std::set<std::string, std::less<>> paths;
  std::ifstream in(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/isobmff/KNOWN_DIFFS.md");
  for (std::string line; std::getline(in, line);) {
    std::vector<std::string> cells;
    for (size_t at = line.find('|'); at != std::string::npos && at + 1 < line.size();) {
      const size_t next = line.find('|', at + 1);
      std::string c = line.substr(at + 1, next - at - 1);
      std::erase_if(c, [](char ch) { return ch == '`' || ch == ' '; });
      cells.push_back(c);
      at = next;
    }
    if (cells.size() >= 3 && cells[0] == id && cells[1] == "only-in:mp4box-diso") {
      // The rows write the golden path with a leading `*/`; a row matches the box whose path ends in the rest.
      paths.insert(cells[2].substr(cells[2].starts_with("*/") ? 2 : 0));
    }
  }
  return paths;
}

bool ends_with_path(const std::string& path, const std::string& tail) {
  return path == tail || (path.size() > tail.size() && path.ends_with("/" + tail));
}

}  // namespace

TEST_CASE("isobmff_phase4: box trees of the phase-4 corpus files match the MP4Box and mp4ff goldens (AT1)",
          "[container][decoders][phase4][golden][needs-corpus]") {
  const std::string id = GENERATE(as<std::string>{}, "syn_3gp_asset", "syn_mov_text_chapters", "syn_mp4_sv3d_equi");
  INFO(id);
  const auto w = walk_bytes(read_corpus_file(id));
  Tree ours;
  tree_of(w.top_level, "", ours);
  // MP4Box -diso lists every box OVT does, down to the leaves.
  CHECK(ours == golden_tree(id, "mp4box-diso"));
  // mp4ff-info v0.48.0 stops descending at a few boxes; KNOWN_DIFFS.md lists what only MP4Box shows.
  const auto only_diso = only_in_diso(id);
  const auto excused = [&](const std::pair<std::string, uint64_t>& b) {
    return std::ranges::any_of(only_diso, [&](const std::string& tail) { return ends_with_path(b.first, tail); });
  };
  std::erase_if(ours, excused);
  CHECK(ours == golden_tree(id, "mp4ff-info"));
}
