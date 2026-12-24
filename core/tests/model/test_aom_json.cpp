// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-0.090: the libaom `inspect`-compatible JSON exporter (chapter 06 §6.8.3). Acceptance test 1 compares the
// export of tiny64_av1.fa with core/tests/golden/tiny64_av1.inspect.json (written by gen_fixtures from the
// §6.8.3 rules, WI-0.093) and its per-frame key set with aom_inspect_keys.txt. Acceptance test 2 (the
// aomanalyzer smoke script) is the CTest test_aom_json_smoke, registered next to this executable.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ovt/cxx/model/aom_inspect_json.hpp"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<std::uint8_t>;

std::string read_text(const std::string& name) {
  std::ifstream in(std::filesystem::path(OVT_GOLDEN_DIR) / name, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Bytes read_bytes(const std::string& name) {
  const std::string text = read_text(name);
  return {text.begin(), text.end()};
}

const fb::FrameAnalysis* root_of(const Bytes& bytes) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  REQUIRE(fb::VerifyFrameAnalysisBuffer(verifier));
  return fb::GetFrameAnalysis(bytes.data());
}

std::string export_json(std::vector<const fb::FrameAnalysis*> frames, const ovt::model::AomJsonOptions& options) {
  std::ostringstream out;
  ovt::model::write_aom_inspect_json(out, frames, options);
  return out.str();
}

ovt::model::AomJsonOptions golden_options() {
  ovt::model::AomJsonOptions options;
  options.ovt_version = "0.0.0";  // the golden is version-independent
  return options;
}

std::vector<std::string> key_file() {
  std::istringstream in(read_text("aom_inspect_keys.txt"));
  std::vector<std::string> keys;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty()) {
      keys.push_back(line);
    }
  }
  return keys;
}

std::vector<std::string> keys_of(const nlohmann::ordered_json& frame) {
  std::vector<std::string> keys;
  for (const auto& item : frame.items()) {
    keys.push_back(item.key());
  }
  return keys;
}

// tiny64_av1.fa with accounting added: two positions, three aggregated SymbolCost records.
Bytes with_symbols(const Bytes& fixture) {
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(fixture.data())->UnPackTo(&native);
  native.symbol_names = {"read_partition", "read_skip", "read\"quoted\\name"};
  const auto add = [&](std::uint16_t x4, std::uint16_t y4, std::uint16_t id, std::uint32_t bits, std::uint32_t count) {
    auto cost = std::make_unique<fb::SymbolCostT>();
    cost->x4 = x4;
    cost->y4 = y4;
    cost->symbol_id = id;
    cost->bits_x8 = bits;
    cost->count = count;
    native.symbols.push_back(std::move(cost));
  };
  add(0, 0, 0, 24, 1);
  add(0, 0, 1, 9, 2);
  add(8, 0, 2, 40, 3);
  flatbuffers::FlatBufferBuilder builder;
  fb::FinishFrameAnalysisBuffer(builder, fb::FrameAnalysis::Pack(builder, &native));
  return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

}  // namespace

TEST_CASE("test_aom_json: tiny64_av1.fa exports byte for byte as tiny64_av1.inspect.json", "[model][golden][fast]") {
  const Bytes fixture = read_bytes("tiny64_av1.fa");
  const std::string json = export_json({root_of(fixture)}, golden_options());
  CHECK(json == read_text("tiny64_av1.inspect.json"));
  // Determinism (§0.7.5): a second export is identical.
  CHECK(export_json({root_of(fixture)}, golden_options()) == json);
}

TEST_CASE("test_aom_json: the per-frame key set is inspect -A's", "[model][golden][fast]") {
  const std::vector<std::string> expected = key_file();
  const std::set<std::string> forbidden{"sb", "mm", "cfl", "ibc", "plt", "uvp", "cdef"};
  for (const auto& key : expected) {
    CHECK_FALSE(forbidden.contains(key));
  }

  // SPEC-ASSUMPTION(#269): without symbols the accounting keys are absent (§6.8.3), so AT1 drops them.
  SECTION("tiny64_av1.fa has no accounting: every key but symbolsMap and symbols, in order") {
    const Bytes fixture = read_bytes("tiny64_av1.fa");
    const auto doc = nlohmann::ordered_json::parse(export_json({root_of(fixture)}, golden_options()));
    REQUIRE(doc.is_array());
    REQUIRE(doc.size() == 2);
    CHECK(doc.back().is_null());
    std::vector<std::string> without_accounting;
    for (const auto& key : expected) {
      if (key != "symbolsMap" && key != "symbols") {
        without_accounting.push_back(key);
      }
    }
    CHECK(keys_of(doc.front()) == without_accounting);
  }

  SECTION("with symbols: the full key set, and the accounting layer in inspect.c's shape") {
    const Bytes fixture = with_symbols(read_bytes("tiny64_av1.fa"));
    const std::string json = export_json({root_of(fixture)}, golden_options());
    const auto doc = nlohmann::ordered_json::parse(json);
    CHECK(keys_of(doc.front()) == expected);
    CHECK(json.find("  \"symbolsMap\": [\"read_partition\",\"read_skip\",\"read\\\"quoted\\\\name\"],\n") !=
          std::string::npos);
    CHECK(json.find("  \"symbols\": [\n    [0,0],[0,24,1],[1,9,2],[8,0],[2,40,3]],\n") != std::string::npos);
    CHECK(doc.front()["symbolsMap"][2] == "read\"quoted\\name");
  }
}

TEST_CASE("test_aom_json: layer values follow §6.8.3", "[model][fast]") {
  const Bytes fixture = read_bytes("tiny64_av1.fa");
  const auto doc = nlohmann::ordered_json::parse(export_json({root_of(fixture)}, golden_options()));
  const auto& frame = doc.front();
  // 64x64 = 16x16 MI; one row of the grid crosses the intra (cols 0..7) and the NEWMV block (cols 8..15).
  REQUIRE(frame["mode"].size() == 16);
  REQUIRE(frame["mode"][0].size() == 16);
  CHECK(frame["mode"][0][0] == 0);      // DC_PRED
  CHECK(frame["mode"][0][8] == 16);     // NEWMV
  CHECK(frame["mode"][8][0] == 15);     // GLOBALMV
  CHECK(frame["mode"][8][8] == 17);     // NEAREST_NEARESTMV
  CHECK(frame["uv_mode"][0][0] == 13);  // UV_CFL_PRED
  CHECK(frame["uv_mode"][0][8] == 14);  // UV_MODE_INVALID for inter blocks
  // Mv (-5, 7) in 1/8 sample, row first in the model, col first in inspect.c.
  CHECK(frame["motionVectors"][0][8] == nlohmann::json::array({7, -5, 0, 0}));
  CHECK(frame["referenceFrame"][8][8] == nlohmann::json::array({1, 7}));
  CHECK(frame["referenceFrame"][0][0] == nlohmann::json::array({0, -1}));
  CHECK(frame["blockSize"][15][15] == 9);  // BLOCK_32X32
  CHECK(frame["frame"] == 0);
  CHECK(frame["config"] == nlohmann::json{{"MI_SIZE", 4}});
}

// SPEC-ASSUMPTION(#1406): libaom's MI grid is 8-aligned (mi_cols = 2 * ceil(cells_w / 2), rows alike). tiny64_av1.fa
// grown to 66x64, 64x66 or 66x66 by an edge strip of leaves: per odd side an 8x8 leaf straddling the edge (cells
// 16..17 of rows/cols 0..1), a 4x4 in-frame leaf at cell 16 of row/col 2, a 4x4 leaf wholly in the padding at cell
// 17 beside it with another mode, skip and TxSize (left out for the clamp fallback), and one filler leaf for the
// rest of the strip.
struct Leaf {
  int x, y, w, h;
  fb::Av1BlockSize bsize;
  fb::Av1YMode mode;
  std::uint8_t skip;
  fb::Av1TxSize tx;
};

constexpr int kBlock8x8 = 3;
constexpr int kBlock4x4 = 0;
constexpr int kFillerMode = 9;  // SMOOTH_PRED

std::vector<Leaf> strip_leaves(bool odd_w, bool odd_h, bool with_padding_leaf) {
  std::vector<Leaf> leaves;
  using S = fb::Av1BlockSize;
  using M = fb::Av1YMode;
  using T = fb::Av1TxSize;
  const int h = odd_h ? 72 : 64;
  if (odd_w) {
    leaves.push_back({64, 0, 8, 8, S::BLOCK_8X8, M::D45_PRED, 0, T::TX_8X8});
    leaves.push_back({64, 8, 4, 4, S::BLOCK_4X4, M::DC_PRED, 0, T::TX_4X4});
    if (with_padding_leaf) {
      leaves.push_back({68, 8, 4, 4, S::BLOCK_4X4, M::V_PRED, 1, T::TX_8X4});
    }
    leaves.push_back({64, 12, 8, h - 12, S::BLOCK_8X16, M::SMOOTH_PRED, 0, T::TX_8X16});
  }
  if (odd_h) {
    leaves.push_back({0, 64, 8, 8, S::BLOCK_8X8, M::D45_PRED, 0, T::TX_8X8});
    leaves.push_back({8, 64, 4, 4, S::BLOCK_4X4, M::DC_PRED, 0, T::TX_4X4});
    if (with_padding_leaf) {
      leaves.push_back({8, 68, 4, 4, S::BLOCK_4X4, M::V_PRED, 1, T::TX_8X4});
    }
    leaves.push_back({12, 64, 52, 8, S::BLOCK_16X8, M::SMOOTH_PRED, 0, T::TX_16X8});
  }
  return leaves;
}

Bytes grown(bool odd_w, bool odd_h, bool with_padding_leaf) {
  const Bytes fixture = read_bytes("tiny64_av1.fa");
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(fixture.data())->UnPackTo(&native);
  REQUIRE(native.grid);
  REQUIRE(native.frame);
  REQUIRE(native.grid->cells_w == 16);
  const std::uint32_t w = odd_w ? 17 : 16;
  const std::uint32_t h = odd_h ? 17 : 16;
  const std::vector<Leaf> leaves = strip_leaves(odd_w, odd_h, with_padding_leaf);
  const auto first = static_cast<std::uint32_t>(native.blocks.size());
  for (const Leaf& leaf : leaves) {
    fb::Av1BlockT ext;
    ext.bsize = leaf.bsize;
    ext.YMode = leaf.mode;
    ext.skip = leaf.skip;
    ext.TxSize = leaf.tx;
    flatbuffers::FlatBufferBuilder inner;
    inner.Finish(fb::Av1Block::Pack(inner, &ext));
    auto block = std::make_unique<fb::BlockT>();
    block->id = static_cast<std::uint32_t>(native.blocks.size());
    block->parent = 1;
    block->kind = fb::BlockKind::Block;
    block->rect = std::make_unique<fb::Rect>(leaf.x, leaf.y, leaf.w, leaf.h);
    block->ext_type = "Av1Block";
    block->ext.assign(inner.GetBufferPointer(), std::next(inner.GetBufferPointer(), inner.GetSize()));
    native.blocks.push_back(std::move(block));
  }
  std::vector<std::uint32_t> ids;
  for (std::uint32_t y4 = 0; y4 < h; ++y4) {
    for (std::uint32_t x4 = 0; x4 < w; ++x4) {
      if (x4 < 16 && y4 < 16) {
        ids.push_back(native.grid->block_id.at((y4 * 16) + x4));
        continue;
      }
      const auto px = static_cast<int>(x4 * 4);
      const auto py = static_cast<int>(y4 * 4);
      const auto it = std::find_if(leaves.begin(), leaves.end(), [&](const Leaf& l) {
        return px >= l.x && px < l.x + l.w && py >= l.y && py < l.y + l.h;
      });
      REQUIRE(it != leaves.end());
      ids.push_back(first + static_cast<std::uint32_t>(std::distance(leaves.begin(), it)));
    }
  }
  native.grid->block_id = ids;
  native.grid->cells_w = w;
  native.grid->cells_h = h;
  native.frame->coded_size = std::make_unique<fb::Rect>(0, 0, odd_w ? 66 : 64, odd_h ? 66 : 64);
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, &native), fb::FrameAnalysisIdentifier());
  return {fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), fbb.GetSize())};
}

// Checks one padding side (the padding column when `column`, else the padding row) of an exported odd-grid frame.
void check_padding_side(const nlohmann::ordered_json& f, bool column, bool with_padding_leaf) {
  // (col, row) of the straddling 8x8, the in-frame 4x4 and the padding 4x4 along one odd side.
  const auto at = [&](const char* layer, std::size_t along, std::size_t across) {
    return column ? f[layer][along][across] : f[layer][across][along];
  };
  INFO("padding " << (column ? "column" : "row"));
  // (b) the straddling 8x8 fills its in-frame and its padding cells.
  for (const std::size_t along : {std::size_t{0}, std::size_t{1}}) {
    for (const std::size_t across : {std::size_t{16}, std::size_t{17}}) {
      CHECK(at("blockSize", along, across) == kBlock8x8);
      CHECK(at("mode", along, across) == 3);  // D45_PRED
    }
  }
  CHECK(at("blockSize", 2, 16) == kBlock4x4);
  CHECK(at("mode", 2, 16) == 0);
  if (with_padding_leaf) {
    // (a) the leaf wholly in the padding carries its own values.
    CHECK(at("blockSize", 2, 17) == kBlock4x4);
    CHECK(at("mode", 2, 17) == 1);  // V_PRED
    CHECK(at("skip", 2, 17) == 1);
    CHECK(at("transformSize", 2, 17) == 6);  // TX_8X4
  } else {
    // (c) without it, the padding cell repeats the nearest in-frame cell.
    CHECK(at("mode", 2, 17) == at("mode", 2, 16));
    CHECK(at("skip", 2, 17) == at("skip", 2, 16));
    CHECK(at("transformSize", 2, 17) == at("transformSize", 2, 16));
  }
  CHECK(at("mode", 5, 17) == kFillerMode);  // the filler straddles too
}

TEST_CASE("test_aom_json: an odd cell grid pads to libaom's 8-aligned MI grid", "[model][fast]") {
  for (const auto& [odd_w, odd_h] : {std::pair{true, false}, std::pair{false, true}, std::pair{true, true}}) {
    for (const bool with_padding_leaf : {true, false}) {
      INFO("odd_w " << odd_w << ", odd_h " << odd_h << ", padding leaf " << with_padding_leaf);
      const Bytes record = grown(odd_w, odd_h, with_padding_leaf);
      const auto doc = nlohmann::ordered_json::parse(export_json({root_of(record)}, golden_options()));
      const auto& f = doc.front();
      const std::size_t mi_cols = odd_w ? 18 : 16;
      const std::size_t mi_rows = odd_h ? 18 : 16;
      for (const char* layer : {"blockSize", "mode", "skip", "transformSize", "motionVectors"}) {
        INFO(layer);
        REQUIRE(f[layer].size() == mi_rows);
        for (const auto& row : f[layer]) {
          REQUIRE(row.size() == mi_cols);
        }
      }
      if (odd_w) {
        check_padding_side(f, true, with_padding_leaf);
      }
      if (odd_h) {
        check_padding_side(f, false, with_padding_leaf);
      }
      // The corner cell (mi_cols - 1, mi_rows - 1) lies in a filler leaf in all three shapes.
      CHECK(f["mode"][mi_rows - 1][mi_cols - 1] == kFillerMode);
      CHECK(f["tileCols"] == 16);  // unchanged: the fixture's tile rect stays 64x64
      CHECK(f["tileRows"] == 16);
    }
  }
}

using LeafPick = std::function<bool(const fb::BlockT&, const fb::Av1BlockT&)>;

// `fixture` with `mutate` applied to the Av1Block ext of every leaf for which `pick` is true.
Bytes with_leaves_of(const Bytes& fixture, const LeafPick& pick, const std::function<void(fb::Av1BlockT&)>& mutate) {
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(fixture.data())->UnPackTo(&native);
  for (auto& block : native.blocks) {
    if (block->kind != fb::BlockKind::Block || block->ext_type != "Av1Block") {
      continue;
    }
    fb::Av1BlockT ext;
    flatbuffers::GetRoot<fb::Av1Block>(block->ext.data())->UnPackTo(&ext);
    if (!pick(*block, ext)) {
      continue;
    }
    mutate(ext);
    flatbuffers::FlatBufferBuilder inner;
    inner.Finish(fb::Av1Block::Pack(inner, &ext));
    block->ext.assign(inner.GetBufferPointer(), std::next(inner.GetBufferPointer(), inner.GetSize()));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, &native), fb::FrameAnalysisIdentifier());
  return {fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), fbb.GetSize())};
}

// tiny64_av1.fa with `mutate` applied to the leaves `pick` chooses.
Bytes with_leaves(const LeafPick& pick, const std::function<void(fb::Av1BlockT&)>& mutate) {
  return with_leaves_of(read_bytes("tiny64_av1.fa"), pick, mutate);
}

// SPEC-ASSUMPTION(#1423): libaom v3.12.1 read_cfl_alphas() (av1/decoder/decodemv.c:149-166) builds cfl_alpha_idx as
// (alpha_u_symbol << 4) + alpha_v_symbol, reading a component's symbol (|alpha| - 1) only when its sign is not
// CFL_SIGN_ZERO, so a zero alpha adds 0. Hand-derived: U = 2, V = 0 -> (1 << 4) + 0 = 16; U = 0, V = 2 -> 0 + 1 = 1;
// U = V = 0 -> 0; U = 0, |V| = 1 -> 0; U = 0, |V| = 2 -> 1; |U| = 3, V = 0 -> (2 << 4) = 32; |U| = 3, |V| = 2 -> 33.
// Two of them are cells of libaom inspect's own output for aom_av1_1_b10_00_quantizer_00 (tests/golden/av1): 16 and 0.
TEST_CASE("test_aom_json: cfl_alpha_idx of a zero alpha component is 0", "[model][fast]") {
  struct Case {
    std::int8_t u, v;
    int idx;
  };
  for (const Case c : {Case{2, 0, 16}, Case{0, 2, 1}, Case{0, 0, 0}, Case{0, 1, 0}, Case{0, -2, 1}, Case{-3, 0, 32},
                       Case{3, -2, 33}}) {
    INFO("CflAlphaU " << int{c.u} << ", CflAlphaV " << int{c.v});
    const Bytes record = with_leaves([](const fb::BlockT&, const fb::Av1BlockT& b) { return b.UVMode == 13; },
                                     [&](fb::Av1BlockT& b) {
                                       b.CflAlphaU = c.u;
                                       b.CflAlphaV = c.v;
                                     });
    const auto doc = nlohmann::ordered_json::parse(export_json({root_of(record)}, golden_options()));
    CHECK(doc.front()["uv_mode"][0][0] == 13);  // the fixture's CfL block covers cols 0..7 of rows 0..7
    CHECK(doc.front()["cfl_alpha_idx"][0][0] == c.idx);
  }
}

// SPEC-ASSUMPTION(#1423): libaom v3.12.1 read_cdef() (av1/decoder/decodemv.c:68-81) writes the index it reads into the
// MB_MODE_INFO at the 64x64 CDEF unit's top-left MI only, and inspection.c:144-149 reports
// cdef_strengths[mbmi->cdef_strength] per MI, so every other leaf of the unit shows cdef_strengths[0]; an all-skip
// unit (cdef_idx -1) reads no index and OVT writes cdef_strengths[0] (no libaom state from earlier frames). inspect's
// own output shows the rule: in tests/golden/av1/aom_av1_1_b8_01_size_66x66 frame 0 the 4x8 at the origin of unit
// (64, 0) reports pri/sec 10/1 and the 4x8 beside it 0/4.
// tiny64_av1.fa has one unit and four 32x32 leaves with cdef_idx 2; its tables are cdef_y_pri_strength {0, 2, 5, 9}
// and cdef_y_sec_strength {0, 1, 3, 2}, a coded 3 exported as 4. Hand-derived:
//   top-left leaf (origin):        index 2 -> pri 5, sec 3 -> 4;     with index 1 -> pri 2, sec 1
//   the other three (not origin):  index 0 -> pri 0, sec 0, whatever their own cdef_idx
//   origin with cdef_idx -1:       index 0 -> pri 0, sec 0
TEST_CASE("test_aom_json: cdef_* come from the block at the CDEF unit's origin only", "[model][fast]") {
  const auto at_origin = [](const fb::BlockT& node, const fb::Av1BlockT&) {
    return node.rect && node.rect->x() == 0 && node.rect->y() == 0;
  };
  const auto others = [&](const fb::BlockT& node, const fb::Av1BlockT& b) { return !at_origin(node, b); };
  struct Case {
    std::int8_t origin_idx, other_idx;
    int origin_pri, origin_sec;
  };
  for (const Case c : {Case{2, 2, 5, 4}, Case{1, 3, 2, 1}, Case{-1, 2, 0, 0}}) {
    INFO("origin cdef_idx " << int{c.origin_idx} << ", other blocks " << int{c.other_idx});
    const Bytes step = with_leaves(at_origin, [&](fb::Av1BlockT& b) { b.cdef_idx = c.origin_idx; });
    const Bytes record = with_leaves_of(step, others, [&](fb::Av1BlockT& b) { b.cdef_idx = c.other_idx; });
    const auto doc = nlohmann::ordered_json::parse(export_json({root_of(record)}, golden_options()));
    const auto& f = doc.front();
    CHECK(f["cdef_level"][0][0] == c.origin_pri);
    CHECK(f["cdef_strength"][0][0] == c.origin_sec);
    CHECK(f["cdef_level"][7][7] == c.origin_pri);  // the whole top-left 32x32
    for (const auto& [y4, x4] : {std::pair<std::size_t, std::size_t>{0, 8}, {8, 0}, {15, 15}}) {
      INFO("cell (" << x4 << ", " << y4 << ")");
      CHECK(f["cdef_level"][y4][x4] == 0);     // cdef_y_pri_strength[0]
      CHECK(f["cdef_strength"][y4][x4] == 0);  // cdef_y_sec_strength[0]
    }
  }
}

// `fixture` with the CDEF strength tables replaced: index 0 gets (pri 7, sec 2) so that "index 0" is not "zero".
Bytes with_cdef_index0(const Bytes& fixture) {
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(fixture.data())->UnPackTo(&native);
  fb::Av1FilterParamsT params;
  flatbuffers::GetRoot<fb::Av1FilterParams>(native.filter_params.data())->UnPackTo(&params);
  params.cdef->cdef_y_pri_strength[0] = 7;
  params.cdef->cdef_y_sec_strength[0] = 2;
  flatbuffers::FlatBufferBuilder inner;
  inner.Finish(fb::Av1FilterParams::Pack(inner, &params));
  native.filter_params.assign(inner.GetBufferPointer(), std::next(inner.GetBufferPointer(), inner.GetSize()));
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, &native), fb::FrameAnalysisIdentifier());
  return {fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), fbb.GetSize())};
}

// SPEC-ASSUMPTION(#1423). With cdef_y_pri_strength[0] = 7 and cdef_y_sec_strength[0] = 2 (patched), an all-skip unit
// (origin leaf cdef_idx -1, no index read) shows cdef_strengths[0] on every leaf, by hand: level 7, strength 2 on all
// four leaves, whatever the other leaves' own cdef_idx.
TEST_CASE("test_aom_json: an all-skip CDEF unit shows cdef_strengths[0] on every leaf", "[model][fast]") {
  const Bytes tables = with_cdef_index0(read_bytes("tiny64_av1.fa"));
  const Bytes record = with_leaves_of(
      tables, [](const fb::BlockT&, const fb::Av1BlockT&) { return true; }, [](fb::Av1BlockT& b) { b.cdef_idx = -1; });
  const Bytes mixed = with_leaves_of(
      record,
      [](const fb::BlockT& n, const fb::Av1BlockT&) { return n.rect && (n.rect->x() != 0 || n.rect->y() != 0); },
      [](fb::Av1BlockT& b) { b.cdef_idx = 3; });
  const auto doc = nlohmann::ordered_json::parse(export_json({root_of(mixed)}, golden_options()));
  const auto& f = doc.front();
  for (const auto& [y4, x4] : {std::pair<std::size_t, std::size_t>{0, 0}, {0, 8}, {8, 0}, {8, 8}, {15, 15}}) {
    INFO("cell (" << x4 << ", " << y4 << ")");
    CHECK(f["cdef_level"][y4][x4] == 7);
    CHECK(f["cdef_strength"][y4][x4] == 2);
  }
}

TEST_CASE("test_aom_json: framing, ordinals and configString over several records", "[model][fast]") {
  const Bytes fixture = read_bytes("tiny64_av1.fa");
  const auto* fa = root_of(fixture);
  ovt::model::AomJsonOptions options;
  options.decode_index_offset = 7;
  const std::string json = export_json({fa, nullptr, fa}, options);
  CHECK(json.rfind("[\n{\n", 0) == 0);
  CHECK(json.size() > 12);
  CHECK(json.substr(json.size() - 10) == "},\nnull\n]\n");
  const auto doc = nlohmann::ordered_json::parse(json);
  REQUIRE(doc.size() == 3);  // the null pointer is skipped
  CHECK(doc[0]["frame"] == 0);
  CHECK(doc[1]["frame"] == 1);
  CHECK(doc[2].is_null());
  const std::string expected_config = std::string("ovt ") + OVT_TEST_PRODUCT_VERSION + "; plugin " +
                                      fa->plugin_id()->str() + " " + fa->plugin_version()->str() +
                                      "; decode_index_offset 7";
  CHECK(doc[0]["configString"] == expected_config);

  CHECK(export_json({}, options) == "[\nnull\n]\n");
}

TEST_CASE("test_aom_json: records that are not AV1 are rejected", "[model][fast]") {
  const Bytes hevc = read_bytes("tiny16_hevc.fa");
  std::ostringstream out;
  const std::vector<const fb::FrameAnalysis*> frames{root_of(hevc)};
  CHECK_THROWS_AS(ovt::model::write_aom_inspect_json(out, frames), std::invalid_argument);
}
