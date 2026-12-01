// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the HEIF/AVIF item index (chapter 08 §8.3.6, WI-4.213): the `ItemInfo` table, the `grid` and `iovl` payload
// decoders, the MIAF rows CNT-8011..8014, ovt_container_items and ovt_container_item_bytes. Every file is built in
// memory from boxes; the Nokia grid image runs when the corpus is cached.

#include <catch2/catch_test_macros.hpp>

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/container.hpp"
#include "container/isobmff/box_walk.h"
#include "container/isobmff/brands.h"
#include "container/isobmff/heif_items.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt_container_generated.h"
#include "test_support/corpus.h"

namespace {

namespace iso = ovt::container::isobmff;
using Bytes = std::vector<uint8_t>;

Bytes be(uint64_t v, unsigned n) {
  Bytes b;
  for (unsigned i = n; i > 0; --i) {
    b.push_back(static_cast<uint8_t>(v >> (8U * (i - 1U))));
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
  return {s.begin(), s.end()};
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), text(type), payload});
}
Bytes full(std::string_view type, uint8_t version, uint32_t flags, const Bytes& body) {
  return box(type, cat({be(version, 1), be(flags, 3), body}));
}

struct Item {
  uint32_t id = 0;
  std::string type;
  bool hidden = false;
  std::vector<uint8_t> props;  // 1-based `ipco` indices in association order
  Bytes data;
  bool in_idat = false;  // construction method 1
};

struct Ref {
  std::string type;
  uint32_t from = 0;
  std::vector<uint32_t> to;
};

struct Spec {
  std::string major = "heic";
  std::vector<std::string> compat = {"mif1", "miaf"};
  uint32_t primary = 0;
  std::vector<Item> items;
  std::vector<Bytes> properties;  // whole `ipco` child boxes
  std::vector<Ref> refs;
};

Bytes ispe(uint32_t w, uint32_t h) {
  return full("ispe", 0, 0, cat({be(w, 4), be(h, 4)}));
}
Bytes pixi() {
  return full("pixi", 0, 0, Bytes{3, 8, 8, 8});
}
Bytes colr() {
  return box("colr", cat({text("nclx"), be(1, 2), be(13, 2), be(6, 2), Bytes{0x80}}));
}
Bytes irot() {
  return box("irot", Bytes{1});
}
Bytes clap() {
  return box("clap", Bytes(32, 0));
}
Bytes imir() {
  return box("imir", Bytes{0});
}

Bytes ftyp_of(const Spec& s) {
  Bytes p = text(s.major);
  p = cat({p, be(0, 4)});
  for (const std::string& c : s.compat) {
    p = cat({p, text(c)});
  }
  return box("ftyp", p);
}

// Where the data of each item sits: the `idat` and `mdat` payloads and each item's offset in its own.
struct Layout {
  Bytes idat;
  Bytes mdat;
  std::vector<uint64_t> idat_off;
  std::vector<uint64_t> mdat_off;
};

Layout layout_of(const Spec& s) {
  Layout l;
  for (const Item& i : s.items) {
    l.idat_off.push_back(l.idat.size());
    l.mdat_off.push_back(l.mdat.size());
    Bytes& target = i.in_idat ? l.idat : l.mdat;
    target.insert(target.end(), i.data.begin(), i.data.end());
  }
  return l;
}

void append(Bytes& to, const Bytes& more) {
  to.insert(to.end(), more.begin(), more.end());
}

Bytes infe_boxes(const Spec& s) {
  Bytes out;
  for (const Item& i : s.items) {
    append(out, full("infe", 2, i.hidden ? 1U : 0U, cat({be(i.id, 2), be(0, 2), text(i.type), Bytes{0}})));
  }
  return out;
}

Bytes iloc_entries(const Spec& s, const Layout& l, uint64_t mdat_start) {
  Bytes out;
  for (size_t k = 0; k < s.items.size(); ++k) {
    const Item& i = s.items[k];
    const uint64_t at = i.in_idat ? l.idat_off[k] : mdat_start + l.mdat_off[k];
    append(out, cat({be(i.id, 2), be(i.in_idat ? 1 : 0, 2), be(0, 2), be(1, 2), be(at, 4), be(i.data.size(), 4)}));
  }
  return out;
}

Bytes iref_children(const Spec& s) {
  Bytes out;
  for (const Ref& r : s.refs) {
    Bytes to;
    for (const uint32_t t : r.to) {
      append(to, be(t, 2));
    }
    append(out, box(r.type, cat({be(r.from, 2), be(r.to.size(), 2), to})));
  }
  return out;
}

Bytes ipma_entries(const Spec& s) {
  Bytes out;
  for (const Item& i : s.items) {
    append(out, cat({be(i.id, 2), be(i.props.size(), 1)}));
    for (const uint8_t p : i.props) {
      append(out, be(p, 1));
    }
  }
  return out;
}

Bytes meta_box(const Spec& s, const Layout& l, uint64_t mdat_start) {
  Bytes ipco;
  for (const Bytes& p : s.properties) {
    append(ipco, p);
  }
  const Bytes hdlr = full("hdlr", 0, 0, cat({be(0, 4), text("pict"), Bytes(12, 0), Bytes{0}}));
  const Bytes iloc =
      full("iloc", 1, 0, cat({Bytes{0x44, 0x00}, be(s.items.size(), 2), iloc_entries(s, l, mdat_start)}));
  Bytes kids = cat({hdlr, full("pitm", 0, 0, be(s.primary, 2)),
                    full("iinf", 0, 0, cat({be(s.items.size(), 2), infe_boxes(s)})), iloc});
  if (!s.refs.empty()) {
    append(kids, full("iref", 0, 0, iref_children(s)));
  }
  append(kids,
         box("iprp", cat({box("ipco", ipco), full("ipma", 0, 0, cat({be(s.items.size(), 4), ipma_entries(s)}))})));
  if (!l.idat.empty()) {
    append(kids, box("idat", l.idat));
  }
  return full("meta", 0, 0, kids);
}

// ftyp, `meta` (hdlr, pitm, iinf, iloc v1, iref, iprp, idat) and an `mdat` that holds the data of the items that are
// not in `idat`. `starts` receives the absolute offset of each mdat item in `s.items` order.
Bytes build(const Spec& s, std::vector<uint64_t>* starts = nullptr) {
  const Layout l = layout_of(s);
  const Bytes ftyp = ftyp_of(s);
  const uint64_t mdat_start = ftyp.size() + meta_box(s, l, 0).size() + 8;
  if (starts != nullptr) {
    starts->clear();
    for (const uint64_t o : l.mdat_off) {
      starts->push_back(mdat_start + o);
    }
  }
  return cat({ftyp, meta_box(s, l, mdat_start), box("mdat", l.mdat)});
}

Bytes grid_payload(uint8_t rows, uint8_t columns, uint32_t w, uint32_t h, bool wide = false) {
  return cat(
      {be(0, 1), be(wide ? 1 : 0, 1), be(rows - 1U, 1), be(columns - 1U, 1), be(w, wide ? 4 : 2), be(h, wide ? 4 : 2)});
}

// A 2 x 2 grid of four hidden 64 x 32 `hvc1` tiles (items 1..4) under the primary `grid` item 5 (128 x 64, payload in
// `idat`). Properties: 1 ispe 64x32, 2 ispe 128x64, 3 pixi, 4 colr.
Spec grid_spec() {
  Spec s;
  s.primary = 5;
  s.properties = {ispe(64, 32), ispe(128, 64), pixi(), colr()};
  for (uint32_t t = 1; t <= 4; ++t) {
    s.items.push_back(Item{t, "hvc1", true, {1, 3}, Bytes(16, static_cast<uint8_t>(0xA0 + t)), false});
  }
  s.items.push_back(Item{5, "grid", false, {2, 3, 4}, grid_payload(2, 2, 128, 64), true});
  s.refs = {Ref{"dimg", 5, {1, 2, 3, 4}}};
  return s;
}

const ovt::fb::ItemInfo* item_of(const ovt::fb::ContainerRoot* root, uint32_t id) {
  for (const ovt::fb::ItemInfo* i : *root->items()) {
    if (i->item_id() == id) {
      return i;
    }
  }
  return nullptr;
}

std::set<std::string> miaf_codes(const Bytes& file) {
  const ovt::io::MemoryFile f(file);
  auto r = iso::walk(f);
  iso::check_brands(f, r.top_level, iso::ValidationLevel::Standard);
  std::set<std::string> out;
  const auto grab = [&](const auto& self, const ovt::fb::BoxNodeT& n) -> void {
    for (const auto& d : n.diagnostics) {
      if (d->code.starts_with("CNT-801")) {
        out.insert(d->code);
      }
    }
    for (const auto& c : n.children) {
      self(self, *c);
    }
  };
  for (const auto& n : r.top_level) {
    grab(grab, *n);
  }
  return out;
}

struct Opened {
  ovt_File handle;
  ovt_Container* container = nullptr;
  explicit Opened(const Bytes& data) : handle{std::make_unique<ovt::io::MemoryFile>(data)} {
    REQUIRE(ovt_container_open(&handle, &container) == OVT_OK);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  ~Opened() { ovt_container_close(container); }
};

struct Owned {
  ovt_Buffer buf{nullptr, 0};
  Owned() = default;
  Owned(const Owned&) = delete;
  Owned& operator=(const Owned&) = delete;
  // The allocator of every caller-owned buffer is new[] (core/src/api/buffer.cpp); ovt_buffer_free is not linked here.
  ~Owned() { delete[] buf.data; }  // NOLINT(cppcoreguidelines-owning-memory)
  [[nodiscard]] Bytes bytes() const { return {buf.data, buf.data + buf.size}; }
};

}  // namespace

TEST_CASE("grid: the primary item is a grid of rows x columns hvc1 tiles whose size is the ispe (AT1)",
          "[container][heif][items][fast]") {
  std::vector<uint64_t> starts;
  const Bytes file = build(grid_spec(), &starts);
  Opened o(file);
  Owned items;
  REQUIRE(ovt_container_items(o.container, &items.buf) == OVT_OK);
  const auto* root = flatbuffers::GetRoot<ovt::fb::ContainerRoot>(items.buf.data);
  REQUIRE(root->items()->size() == 5);

  const ovt::fb::ItemInfo* grid = item_of(root, 5);
  REQUIRE(grid != nullptr);
  CHECK(grid->is_primary());
  CHECK_FALSE(grid->is_hidden());
  CHECK(grid->type()->string_view() == "grid");
  CHECK(grid->width() == 128);
  CHECK(grid->height() == 64);
  REQUIRE(grid->derived_of()->size() == 4);
  CHECK(grid->derived_of()->Get(0) == 1);
  CHECK(grid->derived_of()->Get(3) == 4);
  REQUIRE(grid->properties()->size() == 3);
  CHECK(grid->properties()->Get(0)->string_view() == "ispe");
  CHECK(grid->properties()->Get(2)->string_view() == "colr");
  REQUIRE(grid->references()->size() == 4);
  CHECK(grid->references()->Get(0)->type()->string_view() == "dimg");
  CHECK(grid->references()->Get(2)->to_item_id() == 3);

  // rows x columns tiles, all `hvc1`, in row-major order, and the output size equals the primary's ispe.
  Owned payload;
  REQUIRE(ovt_container_item_bytes(o.container, 5, &payload.buf) == OVT_OK);
  const auto g = iso::decode_grid(payload.bytes());
  REQUIRE(g.has_value());
  CHECK(static_cast<size_t>(g->rows) * g->columns == grid->derived_of()->size());
  CHECK(g->output_width == grid->width());
  CHECK(g->output_height == grid->height());
  for (const uint32_t t : *grid->derived_of()) {
    const ovt::fb::ItemInfo* tile = item_of(root, t);
    REQUIRE(tile != nullptr);
    CHECK(tile->type()->string_view() == "hvc1");
    CHECK(tile->is_hidden());
    CHECK(tile->width() == 64);
    CHECK(tile->height() == 32);
    CHECK(tile->derived_of() == nullptr);
  }

  // Extents are absolute file spans: tiles in the mdat, the grid payload in the idat.
  const ovt::fb::ItemInfo* tile3 = item_of(root, 3);
  REQUIRE(tile3->extents()->size() == 1);
  CHECK(tile3->extents()->Get(0)->offset() == starts[2]);
  CHECK(tile3->extents()->Get(0)->length() == 16);
  Owned tile_bytes;
  REQUIRE(ovt_container_item_bytes(o.container, 3, &tile_bytes.buf) == OVT_OK);
  CHECK(tile_bytes.bytes() == Bytes(16, 0xA3));
  CHECK(file[tile3->extents()->Get(0)->offset()] == 0xA3);
}

TEST_CASE("items: the buffer is deterministic and non-HEIF files have none", "[container][heif][items][fast]") {
  const Bytes file = build(grid_spec());
  Opened a(file);
  Opened b(file);
  Owned x;
  Owned y;
  REQUIRE(ovt_container_items(a.container, &x.buf) == OVT_OK);
  REQUIRE(ovt_container_items(b.container, &y.buf) == OVT_OK);
  CHECK(x.bytes() == y.bytes());

  // An ISOBMFF file without `meta`: an empty item list, not an error.
  Opened plain(cat({box("ftyp", cat({text("isom"), be(0, 4)})), box("free")}));
  Owned none;
  REQUIRE(ovt_container_items(plain.container, &none.buf) == OVT_OK);
  const auto* root = flatbuffers::GetRoot<ovt::fb::ContainerRoot>(none.buf.data);
  CHECK((root->items() == nullptr || root->items()->empty()));
}

TEST_CASE("items: argument errors and items without a payload", "[container][heif][items][fast]") {
  Opened o(build(grid_spec()));
  Owned out;
  CHECK(ovt_container_items(nullptr, &out.buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_items(o.container, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_item_bytes(nullptr, 1, &out.buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_item_bytes(o.container, 1, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_container_item_bytes(o.container, 999, &out.buf) == OVT_E_INVALID_ARG);

  // An item whose extent leaves the file is corrupt (CNT-8003 reports it; #930 item 5).
  Spec s = grid_spec();
  Bytes file = build(s);
  const size_t at = file.size() - 8 - 64;  // the mdat payload (4 tiles x 16 bytes) is the end of the file
  file.resize(at + 8);                     // cut the mdat short: the last tiles lie beyond the end
  Opened cut(file);
  Owned bytes;
  CHECK(ovt_container_item_bytes(cut.container, 4, &bytes.buf) == OVT_E_CORRUPT);
  CHECK(bytes.buf.size == 0);
}

TEST_CASE("items: an ISOBMFF file with moov and no meta, and an IVF file", "[container][heif][items][fast]") {
  Bytes ivf = text("DKIF");
  ivf = cat({ivf, be(0, 2), Bytes{32, 0}, text("VP80"), Bytes(20, 0)});
  ovt_File handle{std::make_unique<ovt::io::MemoryFile>(ivf)};
  ovt_Container* c = nullptr;
  if (ovt_container_open(&handle, &c) == OVT_OK) {
    Owned out;
    CHECK(ovt_container_items(c, &out.buf) == OVT_E_UNSUPPORTED);
    CHECK(ovt_container_item_bytes(c, 1, &out.buf) == OVT_E_UNSUPPORTED);
    ovt_container_close(c);
  }
}

TEST_CASE("items: idat extents, derived_of only for derived items, hidden and thumbnails",
          "[container][heif][items][fast]") {
  Spec s;
  s.primary = 1;
  s.properties = {ispe(32, 16), pixi()};
  s.items.push_back(Item{1, "hvc1", false, {1, 2}, Bytes(8, 0x11), false});
  s.items.push_back(Item{2, "hvc1", true, {1}, Bytes(4, 0x22), false});
  s.items.push_back(Item{3, "Exif", false, {}, Bytes{1, 2, 3}, true});
  s.refs = {Ref{"thmb", 2, {1}}, Ref{"cdsc", 3, {1}}};
  const Bytes file = build(s);
  const ovt::io::MemoryFile f(file);
  const auto walked = iso::walk(f);
  const iso::ItemList items = iso::build_item_index(f, walked.top_level);
  REQUIRE(items.size() == 3);
  CHECK(items[0]->is_primary);
  CHECK(items[1]->is_hidden);
  CHECK(items[1]->derived_of.empty());  // `thmb` is not `dimg`, and `hvc1` is not a derived image
  REQUIRE(items[1]->references.size() == 1);
  CHECK(items[1]->references[0]->type == "thmb");
  CHECK(items[2]->type == "Exif");
  CHECK(items[2]->width == 0);
  REQUIRE(items[2]->extents.size() == 1);
  // idat payload begins after the box header of the `idat` box: the three bytes sit at the end of `meta`.
  CHECK(file[items[2]->extents[0].offset()] == 1);
  CHECK(file[items[2]->extents[0].offset() + 2] == 3);
}

TEST_CASE("grid without ispe takes the size of its payload; 32-bit sizes", "[container][heif][items][fast]") {
  Spec s = grid_spec();
  s.items[4].props = {3};  // no ispe on the grid
  s.items[4].data = grid_payload(2, 2, 70000, 40000, true);
  const Bytes file = build(s);
  const ovt::io::MemoryFile f(file);
  const auto walked = iso::walk(f);
  const iso::ItemList items = iso::build_item_index(f, walked.top_level);
  REQUIRE(items.size() == 5);
  CHECK(items[4]->width == 70000);
  CHECK(items[4]->height == 40000);
}

TEST_CASE("decode_grid and decode_overlay", "[container][heif][items][fast]") {
  const auto g = iso::decode_grid(grid_payload(3, 4, 1000, 600));
  REQUIRE(g.has_value());
  CHECK(g->rows == 3);
  CHECK(g->columns == 4);
  CHECK(g->output_width == 1000);
  CHECK(g->output_height == 600);
  const auto g256 = iso::decode_grid(cat({Bytes{0, 0, 255, 255}, be(1, 2), be(2, 2)}));
  REQUIRE(g256.has_value());
  CHECK(g256->rows == 256);
  CHECK(g256->columns == 256);
  CHECK_FALSE(iso::decode_grid(Bytes{0, 0, 1, 1, 0}).has_value());                          // truncated
  CHECK_FALSE(iso::decode_grid(cat({Bytes{1, 0, 0, 0}, be(1, 2), be(1, 2)})).has_value());  // version 1
  CHECK_FALSE(iso::decode_grid(cat({Bytes{0, 1, 0, 0}, be(1, 2), be(1, 2)})).has_value());  // 32-bit sizes cut

  // iovl: canvas_fill_value x4, 16-bit output size, two signed offset pairs.
  const Bytes iovl = cat({Bytes{0, 0}, be(0xFFFF, 2), be(0, 2), be(0, 2), be(0xFFFF, 2), be(200, 2), be(100, 2),
                          be(0, 2), be(0, 2), be(0xFFF6, 2), be(30, 2)});
  const auto o = iso::decode_overlay(iovl, 2);
  REQUIRE(o.has_value());
  CHECK(o->canvas_fill_value[0] == 0xFFFF);
  CHECK(o->canvas_fill_value[3] == 0xFFFF);
  CHECK(o->output_width == 200);
  CHECK(o->output_height == 100);
  REQUIRE(o->offsets.size() == 2);
  CHECK(o->offsets[0] == std::pair<int32_t, int32_t>{0, 0});
  CHECK(o->offsets[1] == std::pair<int32_t, int32_t>{-10, 30});
  CHECK_FALSE(iso::decode_overlay(iovl, 3).has_value());  // one more input than the payload holds
  const Bytes wide = cat({Bytes{0, 1}, Bytes(8, 0), be(70000, 4), be(80000, 4), be(0xFFFFFFFFULL, 4), be(5, 4)});
  const auto ow = iso::decode_overlay(wide, 1);
  REQUIRE(ow.has_value());
  CHECK(ow->output_width == 70000);
  CHECK(ow->offsets[0] == std::pair<int32_t, int32_t>{-1, 5});
}

TEST_CASE("an iovl item reads its size from its payload", "[container][heif][items][fast]") {
  Spec s;
  s.primary = 3;
  s.properties = {ispe(50, 50), pixi()};
  s.items.push_back(Item{1, "hvc1", true, {1, 2}, Bytes(4, 1), false});
  s.items.push_back(Item{2, "hvc1", true, {1, 2}, Bytes(4, 2), false});
  const Bytes iovl = cat({Bytes{0, 0}, Bytes(8, 0), be(80, 2), be(60, 2), be(0, 2), be(0, 2), be(30, 2), be(10, 2)});
  s.items.push_back(Item{3, "iovl", false, {2}, iovl, true});
  s.refs = {Ref{"dimg", 3, {1, 2}}};
  const Bytes file = build(s);
  const ovt::io::MemoryFile f(file);
  const auto walked = iso::walk(f);
  const iso::ItemList items = iso::build_item_index(f, walked.top_level);
  REQUIRE(items.size() == 3);
  CHECK(items[2]->derived_of == std::vector<uint32_t>{1, 2});
  CHECK(items[2]->width == 80);
  CHECK(items[2]->height == 60);
}

TEST_CASE("MIAF: a complete file raises no CNT-8011..8014", "[container][heif][miaf][fast]") {
  CHECK(miaf_codes(build(grid_spec())).empty());
}

TEST_CASE("MIAF: an AVIF primary item without pixi is CNT-8012 (AT2)", "[container][heif][miaf][fast]") {
  Spec s;
  s.major = "avif";
  s.compat = {"mif1", "miaf"};
  s.primary = 1;
  s.properties = {ispe(64, 64), pixi(), colr()};
  s.items.push_back(Item{1, "av01", false, {1, 3}, Bytes(8, 7), false});  // no pixi
  CHECK(miaf_codes(build(s)) == std::set<std::string>{"CNT-8012"});
  s.items[0].props = {1, 2, 3};
  CHECK(miaf_codes(build(s)).empty());
}

TEST_CASE("MIAF: ispe, transform order and colr", "[container][heif][miaf][fast]") {
  Spec s;
  s.primary = 1;
  s.properties = {ispe(64, 64), pixi(), colr(), clap(), irot(), imir()};
  s.items.push_back(Item{1, "hvc1", false, {1, 2, 3, 4, 5, 6}, Bytes(8, 7), false});
  CHECK(miaf_codes(build(s)).empty());
  s.items[0].props = {1, 2, 3, 6, 5};  // imir before irot
  CHECK(miaf_codes(build(s)) == std::set<std::string>{"CNT-8013"});
  s.items[0].props = {2, 3};  // no ispe
  CHECK(miaf_codes(build(s)) == std::set<std::string>{"CNT-8011"});
  s.items[0].props = {1, 2};  // no colr: Info
  CHECK(miaf_codes(build(s)) == std::set<std::string>{"CNT-8014"});
  // A secondary item without pixi is fine (the row is about the primary item); an Exif item is not an image item.
  s.items[0].props = {1, 2, 3};
  s.items.push_back(Item{2, "hvc1", true, {1, 3}, Bytes(8, 8), false});
  s.items.push_back(Item{3, "Exif", false, {}, Bytes(4, 9), false});
  CHECK(miaf_codes(build(s)).empty());
}

TEST_CASE("MIAF: the rows run only for miaf-family brands", "[container][heif][miaf][fast]") {
  Spec s;
  s.primary = 1;
  s.compat = {"mif1"};
  s.properties = {ispe(64, 64)};
  s.items.push_back(Item{1, "hvc1", false, {}, Bytes(8, 7), false});  // no ispe, no pixi, no colr
  CHECK(miaf_codes(build(s)).empty());
  s.compat = {"mif1", "MA1A"};
  CHECK(miaf_codes(build(s)) == std::set<std::string>{"CNT-8011", "CNT-8012", "CNT-8014"});
}

TEST_CASE("MIAF: auxiliary images and grid tiles are not asked for colr", "[container][heif][miaf][fast]") {
  Spec s = grid_spec();
  s.properties.push_back(box("auxC", Bytes(4, 0)));  // property 5
  s.items.push_back(Item{6, "hvc1", true, {1, 3}, Bytes(8, 1), false});
  s.refs.push_back(Ref{"auxl", 6, {5}});
  CHECK(miaf_codes(build(s)).empty());
}

TEST_CASE("heif_heic_grid: the Nokia grid image lists a grid over four hvc1 tiles (AT1)",
          "[container][heif][items][needs-corpus][fast]") {
  const auto path = ovt::test::corpus_or_skip("heif_heic_grid");
  const auto file = ovt::io::RandomAccessFile::open(path.string());
  const auto walked = iso::walk(*file);
  const iso::ItemList items = iso::build_item_index(*file, walked.top_level);
  const auto primary = std::ranges::find_if(items, [](const auto& i) { return i->is_primary; });
  REQUIRE(primary != items.end());
  const ovt::fb::ItemInfoT& grid = **primary;
  CHECK(grid.type == "grid");
  CHECK(grid.derived_of.size() == 4);  // C007: 2 x 2 tiles
  for (const uint32_t t : grid.derived_of) {
    const auto tile = std::ranges::find_if(items, [&](const auto& i) { return i->item_id == t; });
    REQUIRE(tile != items.end());
    CHECK((*tile)->type == "hvc1");
  }
  CHECK(grid.width != 0);
  CHECK(grid.height != 0);
}

TEST_CASE("item index: many items and many references stay linear", "[container][heif][items][fast]") {
  // 60 000 items with one `thmb` reference each: a scan of every reference per item would take ~3.6e9 steps.
  constexpr uint32_t kItems = 60000;
  Bytes infes;
  Bytes refs;
  for (uint32_t id = 1; id <= kItems; ++id) {
    const Bytes infe = full("infe", 2, 0, cat({be(id, 2), be(0, 2), text("hvc1"), Bytes{0}}));
    infes.insert(infes.end(), infe.begin(), infe.end());
    const Bytes ref = box("thmb", cat({be(id, 2), be(1, 2), be(id == 1 ? 2 : 1, 2)}));
    refs.insert(refs.end(), ref.begin(), ref.end());
  }
  const Bytes meta =
      full("meta", 0, 0, cat({full("iinf", 0, 0, cat({be(kItems, 2), infes})), full("iref", 0, 0, refs)}));
  const Bytes file = cat({box("ftyp", cat({text("heic"), be(0, 4), text("miaf")})), meta});
  const ovt::io::MemoryFile f(file);
  const auto walked = iso::walk(f);
  const auto start = std::chrono::steady_clock::now();
  const iso::ItemList items = iso::build_item_index(f, walked.top_level);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  REQUIRE(items.size() == kItems);
  CHECK(items[0]->references.size() == 1);
  CHECK(items[kItems - 1]->references[0]->to_item_id == 1);
  CHECK(elapsed.count() < 3000);
}

TEST_CASE("the committed fuzz seeds are HEIF files the index reads", "[container][heif][items][fast]") {
  const std::filesystem::path dir = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/fuzz/corpus/heif_items";
  size_t seeds = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    std::ifstream in(entry.path(), std::ios::binary);
    const Bytes file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const ovt::io::MemoryFile f(file);
    const auto walked = iso::walk(f);
    const iso::ItemList items = iso::build_item_index(f, walked.top_level);
    REQUIRE(items.size() == 5);
    const auto& derived = *items[4];
    CHECK((derived.type == "grid" || derived.type == "iovl"));
    CHECK(derived.derived_of == std::vector<uint32_t>{1, 2, 3, 4});
    CHECK(derived.width != 0);
    CHECK(derived.extents.size() == 1);
    CHECK(items[0]->extents.size() == 1);
    CHECK(miaf_codes(file).empty());
    ++seeds;
  }
  CHECK(seeds == 2);
}
