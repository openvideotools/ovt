// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the phase-4 hand decoders (chapter 08 §8.3, WI-4.214): the audio codec configurations `dfLa`, `dac3`,
// `dec3` and `chnl`, the spatial-media boxes, the rare ISO boxes, . All inputs are built in memory and walked through
// the whole walker, so the registry rows, the container kinds and the decoders are exercised together.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "container/isobmff/box_registry.h"
#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"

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

// SPEC-ASSUMPTION(#959): AT2 says "a 360° MP4 with sv3d" but no corpus entry has one; boxes are hand-built per Google
// Spatial Media.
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
      {"padb", {"stbl"}},
      {"stdp", {"stbl"}},
      {"stsh", {"stbl"}},
      {"st3d", {"stsd", "avc1"}},
      {"svhd", {"stsd", "avc1", "sv3d"}},
      {"prhd", {"avc1", "sv3d", "proj"}},
      {"equi", {"avc1", "sv3d", "proj"}},
      {"cbmp", {"avc1", "sv3d", "proj"}},
      {"altr", {"meta", "grpl"}},
      {"ipro", {"meta"}},
      {"xml ", {"meta"}},
      {"bxml", {"meta"}},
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
