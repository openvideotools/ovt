// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the group D part 2 hand decoders (chapter 08 §8.3.4, WI-1.210): `sgpd`, `sbgp`, `subs`, `saiz`, `saio`,
// `padb`, `stdp`, `stsh` and the checks between `sgpd`, `sbgp` and the sample count (CNT-2020, CNT-2021, CNT-2022).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;
using ovt::fb::BoxNodeT;
using ovt::fb::FieldT;

void put(Bytes& b, uint64_t v, unsigned nbytes) {
  for (unsigned i = nbytes; i > 0; --i) {
    b.push_back(static_cast<uint8_t>(v >> (8U * (i - 1U))));
  }
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    b.insert(b.end(), p.begin(), p.end());
  }
  return b;
}
Bytes be(uint64_t v, unsigned n) {
  Bytes b;
  put(b, v, n);
  return b;
}
Bytes u32s(std::initializer_list<uint32_t> values) {
  Bytes b;
  for (const uint32_t v : values) {
    put(b, v, 4);
  }
  return b;
}
Bytes str(std::string_view s) {
  return Bytes(s.begin(), s.end());
}
Bytes box(std::string_view type, const Bytes& payload) {
  return cat({be(8 + payload.size(), 4), str(type), payload});
}
Bytes full(std::string_view type, uint8_t version, uint32_t flags, const Bytes& payload) {
  return box(type, cat({Bytes{version}, be(flags, 3), payload}));
}

Bytes ftyp() {
  return box("ftyp", cat({str("isom"), u32s({0})}));
}

// moov/trak/mdia/minf/stbl(children).
Bytes stbl_file(const std::vector<Bytes>& children) {
  Bytes c;
  for (const Bytes& x : children) {
    c.insert(c.end(), x.begin(), x.end());
  }
  return cat({ftyp(), box("moov", box("trak", box("mdia", box("minf", box("stbl", c))))), box("mdat", Bytes(64, 0))});
}

// moof/traf(tfhd, children): the moof starts at offset 24 (after the 16-byte ftyp... see moof_offset in the tests).
Bytes traf_file(const std::vector<Bytes>& children) {
  Bytes c = full("tfhd", 0, 0x020000, u32s({1}));
  for (const Bytes& x : children) {
    c.insert(c.end(), x.begin(), x.end());
  }
  return cat({ftyp(), box("moof", cat({full("mfhd", 0, 0, u32s({1})), box("traf", c)}))});
}

const BoxNodeT* child(const BoxNodeT& n, std::string_view type) {
  const auto it = std::ranges::find_if(n.children, [&](const auto& c) { return c->fourcc == type; });
  return it == n.children.end() ? nullptr : it->get();
}

struct Walked {
  iso::WalkResult result;
  const BoxNodeT* parent = nullptr;  // stbl or traf
};

Walked walk_bytes(const Bytes& data, std::initializer_list<std::string_view> path) {
  const ovt::io::MemoryFile f(data);
  Walked w;
  w.result = iso::walk(f);
  const BoxNodeT* n = nullptr;
  for (const auto& top : w.result.top_level) {
    if (top->fourcc == *path.begin()) {
      n = top.get();
    }
  }
  for (const auto* it = path.begin() + 1; it != path.end(); ++it) {
    REQUIRE(n != nullptr);
    n = child(*n, *it);
  }
  REQUIRE(n != nullptr);
  w.parent = n;
  return w;
}
Walked walk_stbl(const Bytes& d) {
  return walk_bytes(d, {"moov", "trak", "mdia", "minf", "stbl"});
}
Walked walk_traf(const Bytes& d) {
  return walk_bytes(d, {"moof", "traf"});
}

const BoxNodeT& box_of(const Walked& w, std::string_view type) {
  const BoxNodeT* n = child(*w.parent, type);
  REQUIRE(n != nullptr);
  return *n;
}

const FieldT* field(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  const auto it = std::ranges::find_if(fields, [&](const auto& f) { return f->name == name; });
  return it == fields.end() ? nullptr : it->get();
}
const FieldT& need(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  const FieldT* f = field(fields, name);
  INFO(name);
  REQUIRE(f != nullptr);
  return *f;
}
const FieldT& entry(const BoxNodeT& n, std::string_view array, std::string_view elem, uint32_t i) {
  return need(need(n.fields, array).children, std::string(elem) + "[" + std::to_string(i) + "]");
}

bool has(const BoxNodeT& n, std::string_view code) {
  return std::ranges::any_of(n.diagnostics, [&](const auto& d) { return d->code == code; });
}

std::string hex(const std::vector<uint8_t>& b) {
  std::string out;
  for (const uint8_t v : b) {
    out += "0123456789abcdef"[v >> 4U];
    out += "0123456789abcdef"[v & 15U];
  }
  return out;
}

const Bytes kKid = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};

Bytes seig_entry(uint8_t crypt, uint8_t skip, uint8_t is_protected, uint8_t iv_size, const Bytes& constant_iv = {}) {
  Bytes b = {0, static_cast<uint8_t>((crypt << 4U) | skip), is_protected, iv_size};
  b.insert(b.end(), kKid.begin(), kKid.end());
  if (is_protected == 1 && iv_size == 0) {
    b.push_back(static_cast<uint8_t>(constant_iv.size()));
    b.insert(b.end(), constant_iv.begin(), constant_iv.end());
  }
  return b;
}

}  // namespace

TEST_CASE("sgpd(seig) v1: pattern, IV size and KID of every entry", "[container][decoders][sgpd]") {
  const Bytes second = seig_entry(1, 9, 1, 0, Bytes(16, 0xAB));
  const Bytes data = stbl_file({full("sgpd", 1, 0, cat({str("seig"), u32s({0, 2}), seig_entry(1, 9, 1, 8), be(0, 0)})),
                                full("sgpd", 1, 0, cat({str("seig"), u32s({0, 1}), be(second.size(), 4), second}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& sgpd = *w.parent->children[0];
  CHECK(need(sgpd.fields, "grouping_type").svalue == "seig");
  CHECK(need(sgpd.fields, "default_length").uvalue == 0);
  // default_length 0 means every entry has a description_length; the first box above lacks it, so it is truncated.
  CHECK_FALSE(sgpd.diagnostics.empty());

  const BoxNodeT& rot = *w.parent->children[1];
  const FieldT& e0 = entry(rot, "entries", "entry", 0);
  CHECK(need(e0.children, "description_length").uvalue == second.size());
  CHECK(need(e0.children, "crypt_byte_block").uvalue == 1);
  CHECK(need(e0.children, "skip_byte_block").uvalue == 9);
  CHECK(need(e0.children, "isProtected").uvalue == 1);
  CHECK(need(e0.children, "Per_Sample_IV_Size").uvalue == 0);
  CHECK(need(e0.children, "KID").svalue == "00112233445566778899aabbccddeeff");
  CHECK(need(e0.children, "constant_IV_size").uvalue == 16);
  CHECK(need(e0.children, "constant_IV").bytes.size() == 16);
}

// SPEC-ASSUMPTION(#878): AT2 is covered by synthetic roll/rap entries only until the owner rules on its oracle.
TEST_CASE("sgpd v1 with default_length: roll, rap and the pre-roll text", "[container][decoders][sgpd]") {
  const Bytes data = stbl_file({full("sgpd", 1, 0, cat({str("roll"), u32s({2, 2}), be(0xFFFF, 2), be(5, 2)})),
                                full("sgpd", 1, 0, cat({str("rap "), u32s({1, 2}), Bytes{0x80 | 3}, Bytes{0x00}})),
                                full("sgpd", 2, 0, cat({str("sync"), u32s({1, 1}), Bytes{0x21}})),
                                full("sgpd", 0, 0, cat({str("tsas"), u32s({3})}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& roll = *w.parent->children[0];
  CHECK(need(roll.fields, "default_length").uvalue == 2);
  const FieldT& r0 = entry(roll, "entries", "entry", 0);
  CHECK(need(r0.children, "roll_distance").ivalue == -1);
  CHECK(need(r0.children, "roll_distance").svalue == "pre-roll 1 samples");
  CHECK(need(entry(roll, "entries", "entry", 1).children, "roll_distance").svalue == "post-roll 5 samples");

  const BoxNodeT& rap = *w.parent->children[1];
  const FieldT& p0 = entry(rap, "entries", "entry", 0);
  CHECK(need(p0.children, "num_leading_samples_known").uvalue == 1);
  CHECK(need(p0.children, "num_leading_samples").uvalue == 3);
  CHECK(need(entry(rap, "entries", "entry", 1).children, "num_leading_samples").uvalue == 0);

  const BoxNodeT& sync = *w.parent->children[2];
  CHECK(need(sync.fields, "default_sample_description_index").uvalue == 1);
  CHECK(need(entry(sync, "entries", "entry", 0).children, "NAL_unit_type").uvalue == 33);

  const BoxNodeT& tsas = *w.parent->children[3];  // no fields at all: three empty entries
  CHECK(need(tsas.fields, "entry_count").uvalue == 3);
  CHECK(tsas.diagnostics.empty());
}

TEST_CASE("sgpd: tscl, tele, alst and the AV1 groups", "[container][decoders][sgpd]") {
  Bytes tscl = {3, 0x41};  // temporalLayerId 3, profile_space 1 tier 0 idc 1
  tscl = cat(
      {tscl, u32s({0x60000000}), be(0xB00000000000ULL, 6), Bytes{93}, be(1000, 2), be(900, 2), Bytes{1}, be(2500, 2)});
  const Bytes alst = cat({be(2, 2), be(1, 2), u32s({4, 8}), be(1, 2), be(3, 2), be(2, 2), be(4, 2)});
  const Bytes data = stbl_file({full("sgpd", 0, 0, cat({str("tscl"), u32s({1}), tscl})),
                                full("sgpd", 0, 0, cat({str("tele"), u32s({1}), Bytes{0x80}})),
                                full("sgpd", 0, 0, cat({str("alst"), u32s({1}), alst})),
                                full("sgpd", 0, 0, cat({str("av1f"), u32s({2}), Bytes{3, 4}})),
                                full("sgpd", 0, 0, cat({str("av1M"), u32s({2})}))});
  const Walked w = walk_stbl(data);
  const FieldT& t = entry(*w.parent->children[0], "entries", "entry", 0);
  CHECK(need(t.children, "temporalLayerId").uvalue == 3);
  CHECK(need(t.children, "tlprofile_space").uvalue == 1);
  CHECK(need(t.children, "tlconstraint_indicator_flags").uvalue == 0xB00000000000ULL);
  CHECK(need(t.children, "tllevel_idc").uvalue == 93);
  CHECK(need(t.children, "tlAvgFrameRate").uvalue == 2500);
  CHECK(need(entry(*w.parent->children[1], "entries", "entry", 0).children, "level_independently_decodable").uvalue ==
        1);
  const FieldT& a = entry(*w.parent->children[2], "entries", "entry", 0);
  CHECK(need(a.children, "roll_count").uvalue == 2);
  CHECK(need(a.children, "first_output_sample").uvalue == 1);
  CHECK(need(a.children, "num_total_samples").uvalue == 3);
  CHECK(need(entry(*w.parent->children[3], "entries", "entry", 1).children, "fwd_distance").uvalue == 4);
  for (const auto& b : w.parent->children) {
    CHECK(b->diagnostics.empty());
  }
}

TEST_CASE("sgpd v0 with an unknown grouping type raises CNT-2020 and stops; v1 keeps the bytes",
          "[container][decoders][sgpd]") {
  const Bytes data = stbl_file({full("sgpd", 0, 0, cat({str("zzzz"), u32s({2}), Bytes{1, 2, 3, 4}})),
                                full("sgpd", 1, 0, cat({str("zzzz"), u32s({3, 1}), Bytes{9, 8, 7}}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& v0 = *w.parent->children[0];
  CHECK(has(v0, "CNT-2020"));
  CHECK(need(v0.fields, "grouping_type").svalue == "zzzz");
  const BoxNodeT& v1 = *w.parent->children[1];
  CHECK_FALSE(has(v1, "CNT-2020"));
  CHECK(need(entry(v1, "entries", "entry", 0).children, "description").bytes == Bytes{9, 8, 7});
}

TEST_CASE("sgpd: a description_length beyond the box is truncation; an entry longer than its length is CNT-1014",
          "[container][decoders][sgpd]") {
  const Bytes data = stbl_file({full("sgpd", 1, 0, cat({str("roll"), u32s({0, 1}), u32s({100})})),
                                full("sgpd", 1, 0, cat({str("seig"), u32s({0, 1}), u32s({2}), Bytes{0, 0}})),
                                full("sgpd", 1, 0, cat({str("roll"), u32s({4, 1}), be(1, 2), be(0, 2)})),
                                full("sgpd", 1, 0, cat({str("roll"), u32s({1, 1}), Bytes{7}})),
                                full("sgpd", 1, 0, cat({str("roll"), u32s({0, 50000})}))});
  const Walked w = walk_stbl(data);
  CHECK(has(*w.parent->children[0], "CNT-1002"));
  CHECK(has(*w.parent->children[1], "CNT-1014"));
  const BoxNodeT& padded = *w.parent->children[2];
  CHECK(need(entry(padded, "entries", "entry", 0).children, "padding").bytes.size() == 2);
  CHECK((has(*w.parent->children[3], "CNT-1002") || has(*w.parent->children[3], "CNT-1014")));
  CHECK(has(*w.parent->children[4], "CNT-1014"));
}

TEST_CASE("sgpd with four billion empty entries visits only the materialised ones", "[container][decoders][sgpd]") {
  const Bytes data = stbl_file({full("sgpd", 0, 0, cat({str("tsas"), u32s({0xFFFFFFFFU})}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& sgpd = *w.parent->children[0];
  CHECK(need(sgpd.fields, "entries").uvalue == 0xFFFFFFFFU);
  CHECK(need(sgpd.fields, "entries").children.size() == 64 + 16);
  CHECK(sgpd.diagnostics.empty());
}

TEST_CASE("sbgp v0 and v1: runs, the no-group index and the total", "[container][decoders][sbgp]") {
  const Bytes data =
      stbl_file({full("stsz", 0, 0, u32s({0, 10})), full("sbgp", 0, 0, cat({str("roll"), u32s({2, 6, 0, 4, 1})})),
                 full("sbgp", 1, 0, cat({str("seig"), u32s({7, 1, 10, 1})}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& a = box_of(w, "sbgp");
  CHECK(need(entry(a, "entries", "entry", 0).children, "group_description_index").svalue == "no group");
  CHECK(need(entry(a, "entries", "entry", 1).children, "sample_count").uvalue == 4);
  CHECK(need(a.fields, "entries.derived").svalue == "10 samples in 2 runs");
  CHECK(a.diagnostics.empty());
  const BoxNodeT& b = *w.parent->children[2];
  CHECK(need(b.fields, "grouping_type_parameter").uvalue == 7);
  CHECK(b.diagnostics.empty());
}

TEST_CASE("sbgp: the run total must equal the sample count (CNT-2022), whatever the box order",
          "[container][decoders][sbgp]") {
  const Bytes data =
      stbl_file({full("sbgp", 0, 0, cat({str("roll"), u32s({1, 9, 0})})),
                 full("sgpd", 1, 0, cat({str("roll"), u32s({2, 1}), be(1, 2)})), full("stsz", 0, 0, u32s({0, 10}))});
  const Walked w = walk_stbl(data);
  CHECK_FALSE(has(*w.parent->children[0], "CNT-2022"));  // 9 of 10 samples: allowed (§8.9.2)

  const Bytes more =
      stbl_file({full("sbgp", 0, 0, cat({str("roll"), u32s({1, 11, 0})})), full("stsz", 0, 0, u32s({0, 10}))});
  CHECK(has(*walk_stbl(more).parent->children[0], "CNT-2022"));
}

TEST_CASE("sgpd v1: an entry longer than description_length does not shift the next one",
          "[container][decoders][sgpd]") {
  // First entry: roll needs 2 bytes, the length says 1; second entry is a good one.
  const Bytes data =
      stbl_file({full("sgpd", 1, 0, cat({str("roll"), u32s({0, 2}), u32s({1}), Bytes{7}, u32s({2}), be(0xFFFE, 2)}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& g = *w.parent->children[0];
  CHECK(has(g, "CNT-1014"));
  CHECK_FALSE(has(g, "CNT-1002"));
  CHECK(need(entry(g, "entries", "entry", 1).children, "roll_distance").ivalue == -2);
}

TEST_CASE("sbgp states pair with their boxes when an earlier sbgp stops early", "[container][decoders][sbgp]") {
  const Bytes data = stbl_file({full("stsz", 0, 0, u32s({0, 10})), full("sbgp", 5, 0, u32s({0})),
                                full("sbgp", 0, 0, cat({str("roll"), u32s({1, 20, 0})}))});
  const Walked w = walk_stbl(data);
  CHECK_FALSE(has(*w.parent->children[1], "CNT-2022"));
  CHECK(has(*w.parent->children[2], "CNT-2022"));
}

TEST_CASE("sbgp: an index above the entries of the sgpd is CNT-2021", "[container][decoders][sbgp]") {
  const Bytes data = stbl_file({full("sgpd", 1, 0, cat({str("roll"), u32s({2, 2}), be(1, 2), be(2, 2)})),
                                full("sbgp", 0, 0, cat({str("roll"), u32s({1, 4, 2})})),
                                full("sbgp", 0, 0, cat({str("roll"), u32s({1, 4, 3})}))});
  const Walked w = walk_stbl(data);
  CHECK_FALSE(has(*w.parent->children[1], "CNT-2021"));
  CHECK(has(*w.parent->children[2], "CNT-2021"));
}

TEST_CASE("sbgp in a traf: indices from 0x10001 name the local sgpd", "[container][decoders][sbgp]") {
  const Bytes trun = full("trun", 0, 0, u32s({6}));
  const Bytes data = traf_file({full("sgpd", 1, 0, cat({str("roll"), u32s({2, 1}), be(1, 2)})),
                                full("sbgp", 0, 0, cat({str("roll"), u32s({2, 3, 0x10001, 3, 5})})),
                                full("sbgp", 0, 0, cat({str("roll"), u32s({1, 6, 0x10002})})), trun});
  const Walked w = walk_traf(data);
  const BoxNodeT& ok = *w.parent->children[2];
  CHECK(need(entry(ok, "entries", "entry", 0).children, "group_description_index").svalue ==
        "traf-local description 1");
  CHECK(need(entry(ok, "entries", "entry", 1).children, "group_description_index").svalue == "description 5");
  CHECK(ok.diagnostics.empty());
  const BoxNodeT& bad = *w.parent->children[3];
  CHECK(has(bad, "CNT-2021"));
  CHECK_FALSE(has(bad, "CNT-2022"));  // 6 samples, the trun has 6
}

TEST_CASE("sbgp with thousands of runs: the middle is summarised and the total still counts every run",
          "[container][decoders][sbgp]") {
  Bytes entries;
  for (uint32_t i = 0; i < 3000; ++i) {
    entries = cat({entries, u32s({1, i % 3})});
  }
  const Bytes data =
      stbl_file({full("stsz", 0, 0, u32s({0, 3000})), full("sbgp", 0, 0, cat({str("roll"), u32s({3000}), entries}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& s = box_of(w, "sbgp");
  CHECK(need(s.fields, "entries.derived").svalue == "3000 samples in 3000 runs");
  const FieldT& arr = need(s.fields, "entries");
  CHECK(arr.children.size() < 3000);
  CHECK(s.diagnostics.empty());
}

TEST_CASE("subs v0 and v1: subsample sizes, priority and codec parameters", "[container][decoders][subs]") {
  const Bytes v0 =
      cat({u32s({1}), u32s({1}), be(2, 2), be(100, 2), Bytes{1, 0}, u32s({0x11}), be(50, 2), Bytes{2, 1}, u32s({0})});
  const Bytes v1 = cat({u32s({1}), u32s({3}), be(1, 2), u32s({70000}), Bytes{0, 1}, u32s({5})});
  const Bytes data = stbl_file({full("subs", 0, 0, v0), full("subs", 1, 0, v1)});
  const Walked w = walk_stbl(data);
  const BoxNodeT& a = *w.parent->children[0];
  const FieldT& e = entry(a, "entries", "entry", 0);
  CHECK(need(e.children, "sample_delta").uvalue == 1);
  CHECK(need(e.children, "subsample_count").uvalue == 2);
  const FieldT& s0 = need(need(e.children, "subsamples").children, "subsample[0]");
  CHECK(need(s0.children, "subsample_size").uvalue == 100);
  CHECK(need(s0.children, "subsample_priority").uvalue == 1);
  CHECK(need(s0.children, "codec_specific_parameters").uvalue == 0x11);
  CHECK(need(need(need(e.children, "subsamples").children, "subsample[1]").children, "discardable").uvalue == 1);
  CHECK(need(a.fields, "flags.derived").svalue.starts_with("subsamples are NAL units"));
  CHECK(a.diagnostics.empty());
  const FieldT& s1 =
      need(need(entry(*w.parent->children[1], "entries", "entry", 0).children, "subsamples").children, "subsample[0]");
  CHECK(need(s1.children, "subsample_size").uvalue == 70000);
}

TEST_CASE("subs: an entry count the payload cannot hold is CNT-1014; a cut entry is CNT-1002",
          "[container][decoders][subs]") {
  const Bytes data =
      stbl_file({full("subs", 0, 0, u32s({1000})), full("subs", 0, 0, cat({u32s({1, 1}), be(3, 2), be(1, 2)}))});
  const Walked w = walk_stbl(data);
  CHECK(has(*w.parent->children[0], "CNT-1014"));
  CHECK(has(*w.parent->children[1], "CNT-1002"));
}

TEST_CASE("saiz: a default size, per-sample sizes and the aux_info_type", "[container][decoders][saiz]") {
  const Bytes data =
      stbl_file({full("saiz", 0, 0, cat({Bytes{16}, u32s({100})})),
                 full("saiz", 0, 1, cat({str("cbcs"), u32s({0}), Bytes{0}, u32s({4}), Bytes{8, 8, 16, 24}})),
                 full("saiz", 0, 0, cat({Bytes{0}, u32s({50000})}))});
  const Walked w = walk_stbl(data);
  const BoxNodeT& a = *w.parent->children[0];
  CHECK(need(a.fields, "default_sample_info_size").uvalue == 16);
  CHECK(need(a.fields, "sample_count").svalue == "100 samples of 16 bytes (total 1600)");
  CHECK(need(a.fields, "aux_info_type.derived").svalue.starts_with("absent"));
  const BoxNodeT& b = *w.parent->children[1];
  CHECK(need(b.fields, "aux_info_type").svalue == "cbcs");
  CHECK(need(b.fields, "aux_info_type.derived").svalue.starts_with("cbcs (Common Encryption"));
  CHECK(need(b.fields, "sample_info_sizes.derived").svalue == "4 samples, total 56 bytes");
  CHECK(need(need(need(b.fields, "sample_info_sizes").children, "sample_info_size[3]").children, "sample_info_size")
            .uvalue == 24);
  CHECK(has(*w.parent->children[2], "CNT-1014"));
}

TEST_CASE("saio: v0 and v1 offsets, absolute in a traf", "[container][decoders][saio]") {
  const Bytes in_stbl = stbl_file({full("saio", 0, 0, cat({u32s({2}), u32s({100, 200})})),
                                   full("saio", 1, 1, cat({str("cenc"), u32s({0, 1}), be(0x100000000ULL, 8)}))});
  const Walked s = walk_stbl(in_stbl);
  const BoxNodeT& a = *s.parent->children[0];
  CHECK(need(a.fields, "entry_count").uvalue == 2);
  CHECK(need(need(need(a.fields, "offsets").children, "offset[1]").children, "offset").uvalue == 200);
  CHECK(need(need(need(s.parent->children[1]->fields, "offsets").children, "offset[0]").children, "offset").uvalue ==
        0x100000000ULL);

  const Bytes in_traf = traf_file({full("saio", 0, 0, cat({u32s({1}), u32s({40})}))});
  const Walked t = walk_traf(in_traf);
  const BoxNodeT& b = box_of(t, "saio");
  const FieldT& off = need(need(need(b.fields, "offsets").children, "offset[0]").children, "offset");
  CHECK(off.uvalue == 40);
  CHECK(off.svalue.starts_with("absolute "));
  CHECK(off.svalue.ends_with(" (base: moof start)"));
}

TEST_CASE("padb, stdp and stsh", "[container][decoders][stdp]") {
  const Bytes data = stbl_file({full("padb", 0, 0, cat({u32s({3}), Bytes{0x35, 0x40}})),
                                full("stdp", 0, 0, cat({be(7, 2), be(9, 2), be(11, 2)})),
                                full("stsh", 0, 0, cat({u32s({1}), u32s({5, 2})}))});
  const Walked w = walk_stbl(data);
  const FieldT& p = entry(*w.parent->children[0], "entries", "entry", 0);
  CHECK(need(p.children, "pad1").uvalue == 3);
  CHECK(need(p.children, "pad2").uvalue == 5);
  CHECK(need(entry(*w.parent->children[0], "entries", "entry", 1).children, "pad1").uvalue == 4);
  CHECK(w.parent->children[0]->diagnostics.empty());
  CHECK(need(need(need(w.parent->children[1]->fields, "priorities").children, "priority[2]").children, "priority")
            .uvalue == 11);
  const BoxNodeT& stsh = *w.parent->children[2];
  CHECK(need(entry(stsh, "entries", "entry", 0).children, "sync_sample_number").uvalue == 2);
  CHECK(has(stsh, "CNT-1030"));
}

TEST_CASE("unknown versions leave the payload undecoded (CNT-1003)", "[container][decoders][sgpd]") {
  const Bytes data = stbl_file({full("sgpd", 3, 0, cat({str("roll"), u32s({0, 0})})), full("sbgp", 2, 0, u32s({0})),
                                full("saio", 2, 0, u32s({0})), full("padb", 1, 0, u32s({0}))});
  const Walked w = walk_stbl(data);
  for (const auto& b : w.parent->children) {
    CHECK(has(*b, "CNT-1003"));
    CHECK(field(b->fields, "entry_count") == nullptr);
  }
}

TEST_CASE("cenc_cbcs_keyrotation: sgpd(seig) shows crypt 1, skip 9 and a KID per entry",
          "[container][decoders][sgpd][needs-corpus]") {
  const auto path = ovt::test::corpus_or_skip("syn_mp4_cbcs_keyrot");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult r = iso::walk(*file);
  size_t seen = 0;
  const auto visit = [&](const auto& self, const BoxNodeT& n) -> void {
    if (n.fourcc == "sgpd" && field(n.fields, "grouping_type") != nullptr &&
        field(n.fields, "grouping_type")->svalue == "seig") {
      const FieldT& entries = need(n.fields, "entries");
      for (const auto& e : entries.children) {
        CHECK(need(e->children, "crypt_byte_block").uvalue == 1);
        CHECK(need(e->children, "skip_byte_block").uvalue == 9);
        const std::string kid = need(e->children, "KID").svalue;  // recipe 68: two keys, rotated every 60 samples
        CHECK((kid == "0123456789abcdef0123456789abcdef" || kid == "fedcba9876543210fedcba9876543210"));
        CHECK(need(e->children, "isProtected").uvalue == 1);
        CHECK(need(e->children, "Per_Sample_IV_Size").uvalue == 0);
        CHECK(need(e->children, "constant_IV_size").uvalue == 16);
        CHECK(hex(need(e->children, "constant_IV").bytes) == "0a610676cb88f3020a610676cb88f302");
        ++seen;
      }
    }
    for (const auto& c : n.children) {
      self(self, *c);
    }
  };
  for (const auto& top : r.top_level) {
    visit(visit, *top);
  }
  CHECK(seen > 0);
}

TEST_CASE("mpegff_video_cenc_roll_frag1s: every sample group box decodes without a finding",
          "[container][decoders][sgpd][needs-corpus]") {
  const auto path = ovt::test::corpus_or_skip("mpegff_video_cenc_roll_frag1s");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult r = iso::walk(*file);
  size_t seen = 0;
  const auto visit = [&](const auto& self, const BoxNodeT& n) -> void {
    if (n.fourcc == "sgpd" || n.fourcc == "sbgp" || n.fourcc == "saiz" || n.fourcc == "saio") {
      ++seen;
      CHECK_FALSE(n.fields.empty());
      for (const auto& d : n.diagnostics) {
        INFO(n.fourcc << " " << d->code << " " << d->message);
        CHECK(d->code != "CNT-1002");
        CHECK(d->code != "CNT-1014");
        CHECK(d->code != "CNT-2020");
      }
    }
    for (const auto& c : n.children) {
      self(self, *c);
    }
  };
  for (const auto& top : r.top_level) {
    visit(visit, *top);
  }
  CHECK(seen > 0);
}

namespace {

struct RapBoxes {
  std::vector<const BoxNodeT*> sgpd;
  std::vector<const BoxNodeT*> sbgp;
};

RapBoxes find_rap_boxes(const iso::WalkResult& r) {
  RapBoxes out;
  const auto visit = [&](const auto& self, const BoxNodeT& n) -> void {
    const FieldT* type = field(n.fields, "grouping_type");
    if (type != nullptr && type->svalue == "rap ") {
      (n.fourcc == "sgpd" ? out.sgpd : out.sbgp).push_back(&n);
    }
    for (const auto& c : n.children) {
      self(self, *c);
    }
  };
  for (const auto& top : r.top_level) {
    visit(visit, *top);
  }
  return out;
}

using Runs = std::vector<std::pair<uint64_t, uint64_t>>;  // {sample_count, group_description_index}

// The `rap ` values of MP4Box -diso (MPEG FileFormatConformance, *_gpac.json): one sgpd entry with
// num_leading_samples_known = no, and the sbgp runs.
void check_rap_file(std::string_view id, const Runs& runs) {
  const auto path = ovt::test::corpus_or_skip(id);
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const iso::WalkResult r = iso::walk(*file);
  const RapBoxes rap = find_rap_boxes(r);
  REQUIRE(rap.sgpd.size() == 1);
  REQUIRE(rap.sbgp.size() == 1);
  CHECK(rap.sgpd[0]->diagnostics.empty());
  CHECK(rap.sbgp[0]->diagnostics.empty());
  const FieldT& e0 = entry(*rap.sgpd[0], "entries", "entry", 0);
  CHECK(need(e0.children, "num_leading_samples_known").uvalue == 0);
  CHECK(need(e0.children, "num_leading_samples").uvalue == 0);
  for (uint32_t i = 0; i < runs.size(); ++i) {
    const FieldT& run = entry(*rap.sbgp[0], "entries", "entry", i);
    CHECK(need(run.children, "sample_count").uvalue == runs[i].first);
    CHECK(need(run.children, "group_description_index").uvalue == runs[i].second);
  }
}

}  // namespace

// WI-1.210 AT2 (rap half): HEVC files with a `rap ` sample group, against MP4Box -diso. (`roll` has no public HEVC
// file; its test above is synthetic, SPEC-ASSUMPTION(#878).)
TEST_CASE("mpegff_alst_hvc1: sgpd and sbgp of 'rap ' equal the MP4Box values",
          "[container][decoders][sgpd][needs-corpus][slow]") {
  check_rap_file(
      "mpegff_alst_hvc1",
      {{25, 0}, {1, 1}, {31, 0}, {1, 1}, {31, 0}, {1, 1}, {31, 0}, {1, 1}, {31, 0}, {1, 1}, {31, 0}, {1, 1}, {14, 0}});
}

TEST_CASE("mpegff_subs_slice_hvc1: sgpd and sbgp of 'rap ' equal the MP4Box values",
          "[container][decoders][sgpd][needs-corpus][slow]") {
  check_rap_file("mpegff_subs_slice_hvc1", {{25, 0}, {1, 1}, {38, 0}});
}
