// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the group F hand decoders (chapter 08 §8.3.6, WI-1.214): `meta` dialects, `pitm`, `iinf`/`infe` v0 to v3
// with `fdel`, `iloc` v0 to v2, `ipma` with 7 and 15 bit indices, `iref`, the `ipco` properties, the cross-box checks
// CNT-8001 to CNT-8005, and the comparison with the MP4Box golden of the Nokia grid image and the 10-bit AVIF still.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "test_support/corpus.h"
#include "test_support/golden_compare.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;
using ovt::fb::BoxNodeT;
using ovt::fb::FieldT;

Bytes be(uint64_t v, unsigned nbytes) {
  Bytes b;
  for (unsigned i = nbytes; i > 0; --i) {
    const unsigned shift = 8U * (i - 1U);
    b.push_back(shift < 64U ? static_cast<uint8_t>(v >> shift) : uint8_t{0});  // zero padding past 8 bytes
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
Bytes ftyp() {
  return box("ftyp", cat({text("heic"), be(0, 4), text("mif1")}));
}
// A minimal `infe` v2 of an `hvc1` item.
Bytes infe_hvc1(uint32_t id) {
  return full("infe", 2, 0, cat({be(id, 2), be(0, 2), text("hvc1"), cstr("img")}));
}
Bytes iinf_of(std::initializer_list<Bytes> infes, uint32_t declared) {
  Bytes kids;
  for (const Bytes& i : infes) {
    kids.insert(kids.end(), i.begin(), i.end());
  }
  return full("iinf", 0, 0, cat({be(declared, 2), kids}));
}
Bytes meta_iso(std::initializer_list<Bytes> kids) {
  return full("meta", 0, 0, cat(kids));
}

iso::WalkResult walk_bytes(const Bytes& data) {
  const ovt::io::MemoryFile file(data);
  return iso::walk(file);
}

// The walk of ftyp + `meta_box`; meta_of() is its top-level `meta`.
iso::WalkResult walk_meta(const Bytes& meta_box) {
  return walk_bytes(cat({ftyp(), meta_box}));
}
BoxNodeT& meta_of(iso::WalkResult& w) {
  const auto it = std::ranges::find_if(w.top_level, [](const auto& b) { return b->fourcc == "meta"; });
  REQUIRE(it != w.top_level.end());
  return **it;
}

BoxNodeT* node_at(BoxNodeT& n, std::string_view path) {
  BoxNodeT* cur = &n;
  while (cur != nullptr && !path.empty()) {
    const size_t slash = path.find('/');
    const std::string_view head = path.substr(0, slash);
    const auto it = std::ranges::find_if(cur->children, [&](const auto& c) { return c->fourcc == head; });
    cur = it == cur->children.end() ? nullptr : it->get();
    path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
  }
  return cur;
}

const FieldT* child(const std::vector<std::unique_ptr<FieldT>>& fields, std::string_view name) {
  const auto it = std::ranges::find_if(fields, [&](const auto& f) { return f->name == name; });
  return it == fields.end() ? nullptr : it->get();
}

const FieldT& field(const BoxNodeT& n, std::string_view path) {
  const std::vector<std::unique_ptr<FieldT>>* level = &n.fields;
  const FieldT* f = nullptr;
  while (!path.empty()) {
    const size_t slash = path.find('/');
    f = child(*level, path.substr(0, slash));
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

bool any_code(const BoxNodeT& n, std::string_view code) {
  return has_code(n, code) || std::ranges::any_of(n.children, [&](const auto& c) { return any_code(*c, code); });
}

}  // namespace

TEST_CASE("meta: ISO FullBox and QuickTime dialects (AT3, CNT-1006)", "[container][decoders][heif][fast]") {
  const Bytes hdlr = full("hdlr", 0, 0, cat({be(0, 4), text("pict"), be(0, 12), cstr("")}));
  auto iso_style = walk_meta(meta_iso({hdlr}));
  CHECK_FALSE(has_code(meta_of(iso_style), "CNT-1006"));
  CHECK(meta_of(iso_style).version == 0);
  REQUIRE(node_at(meta_of(iso_style), "hdlr") != nullptr);

  // QuickTime `meta`: no version/flags, the first child begins at the payload.
  const Bytes qt_hdlr = full("hdlr", 0, 0, cat({text("mhlr"), text("mdta"), be(0, 12), cstr("")}));
  auto qt = walk_bytes(cat({box("ftyp", cat({text("qt  "), be(0, 4)})), box("meta", qt_hdlr)}));
  BoxNodeT& meta = *qt.top_level.at(1);
  CHECK(has_code(meta, "CNT-1006"));
  CHECK(meta.version == -1);
  REQUIRE(node_at(meta, "hdlr") != nullptr);
  // SPEC-ASSUMPTION(#905): the renaming of `ilst` children by their `keys` entry is WI-1.215; AT3 asserts CNT-1006
  // here.
}

TEST_CASE("pitm: item_ID of 16 and 32 bits", "[container][decoders][heif][fast]") {
  auto v0 = walk_meta(meta_iso({full("pitm", 0, 0, be(0x1234, 2))}));
  CHECK(field(*node_at(meta_of(v0), "pitm"), "item_ID").uvalue == 0x1234);
  auto v1 = walk_meta(meta_iso({full("pitm", 1, 0, be(0x12345678, 4))}));
  CHECK(field(*node_at(meta_of(v1), "pitm"), "item_ID").uvalue == 0x12345678);
}

TEST_CASE("infe v0 to v3, fdel and the hidden flag", "[container][decoders][heif][fast]") {
  const Bytes v0 = full("infe", 0, 0, cat({be(7, 2), be(0, 2), cstr("name"), cstr("image/jpeg"), cstr("gzip")}));
  const Bytes fdel =
      cat({text("fdel"), cstr("loc"), cstr("md5"), be(1000, 8), be(1200, 8), be(2, 1), be(5, 4), be(6, 4)});
  const Bytes v1 = full("infe", 1, 0, cat({be(8, 2), be(0, 2), cstr("n"), cstr("t"), cstr("e"), fdel}));
  const Bytes mime =
      full("infe", 2, 0, cat({be(9, 2), be(0, 2), text("mime"), cstr("xmp"), cstr("application/rdf+xml")}));
  const Bytes uri = full("infe", 2, 0, cat({be(10, 2), be(0, 2), text("uri "), cstr("u"), cstr("urn:x")}));
  const Bytes v3 = full("infe", 3, 1, cat({be(0x10000, 4), be(0, 2), text("grid"), cstr("g")}));
  auto w = walk_meta(meta_iso({iinf_of({v0, v1, mime, uri, v3}, 5)}));
  BoxNodeT& iinf = *node_at(meta_of(w), "iinf");
  CHECK_FALSE(has_code(iinf, "CNT-8001"));
  REQUIRE(iinf.children.size() == 5);
  CHECK(field(*iinf.children[0], "content_encoding").svalue == "gzip");
  CHECK(field(*iinf.children[1], "fdel/content_length").uvalue == 1000);
  CHECK(field(*iinf.children[1], "fdel/group_ids/group_id[1]").uvalue == 6);
  CHECK(field(*iinf.children[2], "content_type").svalue == "application/rdf+xml");
  CHECK(field(*iinf.children[3], "item_uri_type").svalue == "urn:x");
  CHECK(field(*iinf.children[4], "item_ID").uvalue == 0x10000);
  CHECK(field(*iinf.children[4], "flags").svalue == "hidden");
  CHECK(field(*iinf.children[4], "item_type.derived").svalue == "image grid derived image");
  auto bad = walk_meta(meta_iso({iinf_of({infe_hvc1(1)}, 3)}));  // CNT-8001: three declared, one infe
  CHECK(has_code(*node_at(meta_of(bad), "iinf"), "CNT-8001"));
}

TEST_CASE("iloc v0, v1 and v2 with variable field sizes", "[container][decoders][heif][fast]") {
  SECTION("v0, offsets relative to base_offset") {
    // offset_size 4, length_size 4, base_offset_size 4, reserved 0; one item with two extents.
    const Bytes body = cat({be(0x4440, 2), be(1, 2), be(77, 2), be(0, 2), be(100, 4), be(2, 2), be(10, 4), be(20, 4),
                            be(40, 4), be(8, 4)});
    auto w = walk_meta(meta_iso({full("iloc", 0, 0, body)}));
    BoxNodeT& iloc = *node_at(meta_of(w), "iloc");
    CHECK(field(iloc, "items/item[0]/item_ID").uvalue == 77);
    CHECK(field(iloc, "items/item[0]/base_offset").uvalue == 100);
    CHECK(field(iloc, "items/item[0]/extents/extent[1]/extent_offset").uvalue == 40);
    CHECK(field(iloc, "items/item[0]/extents/extent[0]/file_offset").uvalue == 110);
    CHECK(field(iloc, "items/item[0]/extents/extent[0]/file_end").uvalue == 130);
  }
  SECTION("v1 with extent_index and construction_method 1, v2 with 32-bit item_ID") {
    // offset_size 4, length_size 4, base_offset_size 0, index_size 4.
    const Bytes item = cat({be(5, 2), be(1, 2), be(0, 2), be(1, 2), be(3, 4), be(0, 4), be(6, 4)});
    const Bytes v1 = cat({be(0x4404, 2), be(1, 2), item});
    auto w1 = walk_meta(meta_iso({full("iloc", 1, 0, v1)}));
    BoxNodeT& iloc = *node_at(meta_of(w1), "iloc");
    CHECK(field(iloc, "items/item[0]/construction_method").svalue == "idat offset");
    CHECK(field(iloc, "items/item[0]/extents/extent[0]/extent_index").uvalue == 3);
    const Bytes v2 =
        cat({be(0x4400, 2), be(1, 4), be(0x20000, 4), be(0x0000, 2), be(0, 2), be(1, 2), be(4, 4), be(8, 4)});
    auto w2 = walk_meta(meta_iso({full("iloc", 2, 0, v2)}));
    CHECK(field(*node_at(meta_of(w2), "iloc"), "items/item[0]/item_ID").uvalue == 0x20000);
  }
  SECTION("a size field of 3 bytes is not decoded (CNT-8002)") {
    auto w = walk_meta(meta_iso({full("iloc", 0, 0, cat({be(0x3400, 2), be(0, 2)}))}));
    CHECK(has_code(*node_at(meta_of(w), "iloc"), "CNT-8002"));
  }
  SECTION("a huge item_count is bounded by the payload (CNT-1014)") {
    auto w = walk_meta(meta_iso({full("iloc", 0, 0, cat({be(0x4440, 2), be(0xFFFF, 2), be(1, 2)}))}));
    CHECK(has_code(*node_at(meta_of(w), "iloc"), "CNT-1014"));
  }
}

TEST_CASE("iloc extents outside the file or the idat box (CNT-8003)", "[container][decoders][heif][fast]") {
  const auto iloc_for = [](uint8_t version, uint32_t method, uint32_t offset, uint32_t length) {
    const Bytes item =
        cat({be(1, 2), be(method, version >= 1 ? 2 : 0), be(0, 2), be(1, 2), be(offset, 4), be(length, 4)});
    return full("iloc", version, 0, cat({be(0x4400, 2), be(1, 2), item}));
  };
  auto outside = walk_meta(meta_iso({iloc_for(0, 0, 0xFFFFFF, 16)}));
  CHECK(has_code(*node_at(meta_of(outside), "iloc"), "CNT-8003"));
  auto inside = walk_meta(meta_iso({iloc_for(0, 0, 4, 16)}));
  CHECK_FALSE(has_code(*node_at(meta_of(inside), "iloc"), "CNT-8003"));
  const Bytes idat = box("idat", Bytes(32, 0xAA));
  auto fits = walk_meta(meta_iso({iloc_for(1, 1, 8, 24), idat}));
  CHECK_FALSE(has_code(*node_at(meta_of(fits), "iloc"), "CNT-8003"));
  auto beyond = walk_meta(meta_iso({iloc_for(1, 1, 8, 25), idat}));
  CHECK(has_code(*node_at(meta_of(beyond), "iloc"), "CNT-8003"));
  auto missing = walk_meta(meta_iso({iloc_for(1, 1, 0, 1)}));
  CHECK(has_code(*node_at(meta_of(missing), "iloc"), "CNT-8003"));
}

TEST_CASE("ipma resolves properties; 7 and 15 bit indices; CNT-8004", "[container][decoders][heif][fast]") {
  const Bytes ispe = full("ispe", 0, 0, cat({be(640, 4), be(480, 4)}));
  const Bytes ipco = box("ipco", cat({ispe, full("pixi", 0, 0, cat({be(3, 1), be(8, 1), be(8, 1), be(8, 1)}))}));
  SECTION("v0, 7-bit indices; index 0 means no property") {
    const Bytes ipma = full("ipma", 0, 0, cat({be(1, 4), be(1, 2), be(3, 1), be(0x81, 1), be(0x02, 1), be(0, 1)}));
    auto w = walk_meta(meta_iso({box("iprp", cat({ipco, ipma}))}));
    BoxNodeT& iprp = *node_at(meta_of(w), "iprp");
    const BoxNodeT& m = *node_at(iprp, "ipma");
    CHECK_FALSE(has_code(m, "CNT-8004"));
    CHECK(field(m, "entries/entry[0]/associations/association[0]/essential").uvalue == 1);
    CHECK(field(m, "entries/entry[0]/associations/association[0]/property_index").uvalue == 1);
    CHECK(field(m, "entries/entry[0]/properties").svalue == "ispe,pixi");
    CHECK(node_at(iprp, "ipco/pixi")->description.ends_with("(property 2)"));
  }
  SECTION("v1 with flags 1 reads 15-bit indices; a too large index is CNT-8004") {
    const Bytes ipma = full("ipma", 1, 1, cat({be(1, 4), be(0x10001, 4), be(2, 1), be(0x8001, 2), be(0x0003, 2)}));
    auto w = walk_meta(meta_iso({box("iprp", cat({ipco, ipma}))}));
    const BoxNodeT& m = *node_at(meta_of(w), "iprp/ipma");
    CHECK(field(m, "entries/entry[0]/item_ID").uvalue == 0x10001);
    CHECK(has_code(m, "CNT-8004"));
  }
}

TEST_CASE("iref children and dangling references (CNT-8005)", "[container][decoders][heif][fast]") {
  const Bytes iinf = iinf_of({infe_hvc1(1), infe_hvc1(2), infe_hvc1(3)}, 3);
  const Bytes dimg = box("dimg", cat({be(3, 2), be(2, 2), be(1, 2), be(2, 2)}));
  auto ok = walk_meta(meta_iso({full("pitm", 0, 0, be(3, 2)), iinf, full("iref", 0, 0, dimg)}));
  CHECK_FALSE(any_code(meta_of(ok), "CNT-8005"));
  BoxNodeT& ref = *node_at(meta_of(ok), "iref/dimg");
  CHECK(field(ref, "from_item_ID").uvalue == 3);
  CHECK(field(ref, "to_item_IDs/to_item_ID[1]").uvalue == 2);
  CHECK(field(ref, "reference_type").svalue == "dimg: derived image");

  const Bytes dangling = box("thmb", cat({be(9, 4), be(1, 2), be(1, 4)}));
  auto bad = walk_meta(meta_iso({full("pitm", 1, 0, be(42, 4)), iinf, full("iref", 1, 0, dangling)}));
  CHECK(has_code(*node_at(meta_of(bad), "pitm"), "CNT-8005"));
  CHECK(has_code(*node_at(meta_of(bad), "iref/thmb"), "CNT-8005"));
  CHECK(field(*node_at(meta_of(bad), "iref/thmb"), "from_item_ID").uvalue == 9);
}

TEST_CASE("ipco properties", "[container][decoders][heif][fast]") {
  const Bytes props = cat({
      full("ispe", 0, 0, cat({be(1280, 4), be(720, 4)})),
      full("pixi", 0, 0, cat({be(2, 1), be(10, 1), be(8, 1)})),
      box("irot", be(3, 1)),
      box("imir", be(1, 1)),
      full("auxC", 0, 0, cat({cstr("urn:mpeg:mpegB:cicp:systems:auxiliary:alpha"), be(0xAB, 1)})),
      full("rloc", 0, 0, cat({be(10, 4), be(20, 4)})),
      box("lsel", be(2, 2)),
      box("a1op", be(1, 1)),
      box("a1lx", cat({be(0, 1), be(10, 2), be(20, 2), be(30, 2)})),
      box("a1lx", cat({be(1, 1), be(100000, 4), be(0, 4), be(0, 4)})),
  });
  auto w = walk_meta(meta_iso({box("iprp", box("ipco", props))}));
  BoxNodeT& ipco = *node_at(meta_of(w), "iprp/ipco");
  REQUIRE(ipco.children.size() == 10);
  CHECK(field(*ipco.children[0], "image_height").uvalue == 720);
  CHECK(field(*ipco.children[1], "bits_per_channel/bits_per_channel[0]").uvalue == 10);
  CHECK(field(*ipco.children[2], "angle").svalue == "270° anti-clockwise");
  CHECK(field(*ipco.children[3], "axis").svalue == "mirror about the horizontal axis");
  CHECK(field(*ipco.children[4], "aux_type.derived").svalue == "alpha plane");
  CHECK(field(*ipco.children[4], "aux_subtype").bytes == Bytes{0xAB});
  CHECK(field(*ipco.children[5], "vertical_offset").uvalue == 20);
  CHECK(field(*ipco.children[6], "layer_id").uvalue == 2);
  CHECK(field(*ipco.children[7], "op_index").uvalue == 1);
  CHECK(field(*ipco.children[8], "layer_size[2]").uvalue == 30);
  CHECK(field(*ipco.children[9], "layer_size[0]").uvalue == 100000);
}

// ---- corpus checks ----

namespace {

using Fields = std::vector<std::unique_ptr<FieldT>>;
using Keys = std::initializer_list<const char*>;

nlohmann::json pick(const Fields& fields, Keys keys) {
  nlohmann::json o = nlohmann::json::object();
  for (const char* k : keys) {
    const FieldT* f = child(fields, k);
    o[k] = f != nullptr ? f->uvalue : 0U;  // an absent size-0 field reads as 0 in the oracle
  }
  return o;
}

// One object per element of the array field `name`; `flatten` appends the elements of every element's sub-array.
nlohmann::json pick_each(const Fields& fields, std::string_view name, Keys keys, std::string_view sub = {},
                         Keys sub_keys = {}, nlohmann::json* flat = nullptr) {
  nlohmann::json a = nlohmann::json::array();
  for (const auto& e : child(fields, name)->children) {
    a.push_back(pick(e->children, keys));
    if (flat != nullptr) {
      for (const auto& x : child(e->children, sub)->children) {
        flat->push_back(pick(x->children, sub_keys));
      }
    }
  }
  return a;
}

// The fields of the MP4Box golden normalisation (tests/oracles/normalize/gpac_field_map.json), built from the OVT tree.
nlohmann::json golden_shape(const BoxNodeT& n) {
  nlohmann::json o = nlohmann::json::object();
  if (n.fourcc == "pitm") {
    o = pick(n.fields, {"item_ID"});
  } else if (n.fourcc == "iloc") {
    o = pick(n.fields, {"offset_size", "length_size", "base_offset_size", "index_size"});
    nlohmann::json extents = nlohmann::json::array();
    o["items"] = pick_each(n.fields, "items", {"item_ID", "data_reference_index", "base_offset", "construction_method"},
                           "extents", {"extent_index", "extent_offset", "extent_length"}, &extents);
    o["extents"] = extents;
  } else if (n.fourcc == "ipma") {
    nlohmann::json assoc = nlohmann::json::array();
    o["entries"] = pick_each(n.fields, "entries", {"item_ID", "association_count"}, "associations",
                             {"essential", "property_index"}, &assoc);
    o["associations"] = assoc;
  } else if (n.fourcc == "dimg") {
    o = pick(n.fields, {"from_item_ID"});
    o["to_item_IDs"] = nlohmann::json::array();
    for (const auto& t : child(n.fields, "to_item_IDs")->children) {
      o["to_item_IDs"].push_back(t->uvalue);
    }
  }
  return o;
}

}  // namespace

TEST_CASE("heif_heic_grid matches the MP4Box golden and every dimg reference resolves (AT1)",
          "[container][decoders][heif][golden][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("heif_heic_grid");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult walked = iso::walk(*file);
  BoxNodeT* meta = &meta_of(walked);
  for (const char* code : {"CNT-8001", "CNT-8002", "CNT-8003", "CNT-8004", "CNT-8005"}) {
    CHECK_FALSE(any_code(*meta, code));  // CNT-8005: every `dimg` and `pitm` reference resolves
  }
  // SPEC-ASSUMPTION(#911): a still image has no `moov`, and that is not an error.
  CHECK(std::ranges::none_of(walked.diagnostics, [](const auto& d) { return d->code == "CNT-0004"; }));

  std::ifstream gf(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests/golden/heif/heif_heic_grid.mp4box-diso.json");
  REQUIRE(gf.good());
  const auto golden = nlohmann::json::parse(gf);
  size_t compared = 0;
  for (const auto& g : golden) {
    const std::string p = g.at("path").get<std::string>();
    if (!p.starts_with("meta/") || !g.contains("fields")) {
      continue;
    }
    const BoxNodeT* n = node_at(*meta, p.substr(5));
    if (n == nullptr) {
      continue;
    }
    const nlohmann::json mine = golden_shape(*n);
    if (mine.empty()) {
      continue;
    }
    INFO(p);
    nlohmann::json want = nlohmann::json::object();
    for (const auto& [k, v] : g.at("fields").items()) {
      if (mine.contains(k)) {
        want[k] = v;
      }
    }
    const auto diffs = ovt::test::compare_canonical(want, mine);
    for (const auto& d : diffs) {
      UNSCOPED_INFO(d.path + ": " + d.message);
    }
    CHECK(diffs.empty());
    ++compared;
  }
  CHECK(compared == 4);  // pitm, iloc, ipma, iref/dimg
}

TEST_CASE("syn_avif_10bit: av1C.high_bitdepth is 1 and ispe matches ffprobe (AT2)",
          "[container][decoders][heif][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("syn_avif_10bit");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  iso::WalkResult walked = iso::walk(*file);
  BoxNodeT* meta = &meta_of(walked);
  const BoxNodeT* av1c = node_at(*meta, "iprp/ipco/av1C");
  const BoxNodeT* ispe = node_at(*meta, "iprp/ipco/ispe");
  REQUIRE(av1c != nullptr);
  REQUIRE(ispe != nullptr);
  CHECK(field(*av1c, "high_bitdepth").uvalue == 1);
  // ffprobe reports the primary image as the only stream.
  const std::string cmd =
      "ffprobe -v error -show_entries stream=width,height -of csv=p=0 '" + path.string() + "' 2>/dev/null";
  // NOLINTNEXTLINE(cert-env33-c): fixed command line, the path comes from the corpus cache
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(popen(cmd.c_str(), "r"), pclose);
  REQUIRE(pipe != nullptr);
  std::string out(32, '\0');
  out.resize(std::fread(out.data(), 1, out.size(), pipe.get()));
  const size_t comma = out.find(',');
  if (comma == std::string::npos) {
    SKIP("ffprobe is not available");
  }
  const auto w = std::strtoul(out.c_str(), nullptr, 10);
  const auto h = std::strtoul(out.c_str() + comma + 1, nullptr, 10);
  CHECK(field(*ispe, "image_width").uvalue == w);
  CHECK(field(*ispe, "image_height").uvalue == h);
}

TEST_CASE("every Nokia and AVIF corpus file decodes without item diagnostics",
          "[container][decoders][heif][slow][needs-corpus]") {
  size_t files = 0;
  for (const auto& e : std::filesystem::directory_iterator(ovt::test::corpora_dir())) {
    const std::string id = e.path().filename().string();
    if (!id.starts_with("heif_")) {
      continue;
    }
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      continue;
    }
    INFO(id);
    const auto file = ovt::io::RandomAccessFile::open(path->string());
    iso::WalkResult walked = iso::walk(*file);
    for (const auto& b : walked.top_level) {
      CHECK_FALSE(any_code(*b, "CNT-8002"));
      CHECK_FALSE(any_code(*b, "CNT-8003"));
      CHECK_FALSE(any_code(*b, "CNT-8004"));
      CHECK_FALSE(any_code(*b, "CNT-1002"));
    }
    ++files;
  }
  if (files == 0) {
    SKIP("no heif corpus files in the cache");
  }
}
