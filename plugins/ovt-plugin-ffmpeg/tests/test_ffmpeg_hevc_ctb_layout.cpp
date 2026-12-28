// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1810: the CTU level of the ffmpeg_hevc plugin's block tree, on data built by hand (no libavcodec involved):
//  - the CTB size, picture size and tile scan read from SPS / PPS / slice segment headers;
//  - the grouping of the side data's coding units under CTUs (tile scan, z-scan inside) and the renumbering of the grid
//    and the motion vectors to the pre-order ids of that tree.
// The whole plugin on real streams is checked by the conformance run (V-005, V-008, V-011, V-025).

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "hevc_ctb_layout.hpp"
#include "rbsp_bits.hpp"

namespace {

using ovt::ffmpeg::Box;
using ovt::ffmpeg::CtbLayout;
using ovt::ffmpeg::group_ctus;
using ovt::ffmpeg::HevcLayoutTracker;
using ovt::ffmpeg::MbBlock;
using ovt::ffmpeg::MbMotion;
using ovt::ffmpeg::SideData;

class BitWriter {
 public:
  BitWriter& u(unsigned n, uint32_t v) {
    for (unsigned i = n; i-- > 0;) {
      bit(((v >> i) & 1U) != 0);
    }
    return *this;
  }
  BitWriter& ue(uint32_t v) {
    const uint32_t x = v + 1;
    unsigned len = 0;
    while ((x >> (len + 1)) != 0) {
      ++len;
    }
    return u(len, 0).u(len + 1, x);
  }
  // rbsp_trailing_bits, emulation prevention, and the two-byte H.265 NAL header (layer 0, TemporalId 0) in front.
  std::vector<uint8_t> nal(uint8_t type, uint8_t layer = 0) {
    bit(true);
    while (fill_ != 0) {
      bit(false);
    }
    std::vector<uint8_t> out{static_cast<uint8_t>((type << 1U) | (layer >> 5U)),
                             static_cast<uint8_t>(((layer & 0x1FU) << 3U) | 1U)};
    int zeros = 0;
    for (const uint8_t b : bytes_) {
      if (zeros >= 2 && b <= 3) {
        out.push_back(3);
        zeros = 0;
      }
      out.push_back(b);
      zeros = b == 0 ? zeros + 1 : 0;
    }
    return out;
  }

 private:
  void bit(bool b) {
    cur_ = static_cast<uint8_t>((static_cast<unsigned>(cur_) << 1U) | (b ? 1U : 0U));
    if (++fill_ == 8) {
      bytes_.push_back(cur_);
      cur_ = 0;
      fill_ = 0;
    }
  }
  std::vector<uint8_t> bytes_;
  uint8_t cur_ = 0;
  unsigned fill_ = 0;
};

constexpr uint8_t kSps = 33;
constexpr uint8_t kPps = 34;
constexpr uint8_t kIdr = 19;   // IDR_W_RADL: no_output_of_prior_pics_flag in the slice header
constexpr uint8_t kTrail = 1;  // TRAIL_R

// An SPS (§7.3.2.2) up to log2_diff_max_min_luma_coding_block_size; MinCbLog2SizeY = 3 + min_cb_minus3.
std::vector<uint8_t> sps(uint32_t id, uint32_t w, uint32_t h, uint32_t min_cb_minus3, uint32_t diff,
                         uint32_t sub_layers_minus1 = 0) {
  BitWriter b;
  b.u(4, 0).u(3, sub_layers_minus1).u(1, 1);
  b.u(8, 1).u(32, 0x60000000).u(4, 0b1001).u(32, 0).u(12, 0).u(8, 93);  // Main, level 3.1
  for (uint32_t i = 0; i < sub_layers_minus1; ++i) {
    b.u(1, 1).u(1, 1);  // sub_layer_profile_present_flag, sub_layer_level_present_flag
  }
  if (sub_layers_minus1 > 0) {
    for (uint32_t i = sub_layers_minus1; i < 8; ++i) {
      b.u(2, 0);
    }
  }
  for (uint32_t i = 0; i < sub_layers_minus1; ++i) {
    b.u(32, 0x01600000).u(32, 0).u(24, 0).u(8, 90);
  }
  b.ue(id).ue(1).ue(w).ue(h).u(1, 1).ue(0).ue(1).ue(0).ue(2);  // 4:2:0, a conformance window
  b.ue(0).ue(0).ue(4).u(1, 1);
  for (uint32_t i = 0; i <= sub_layers_minus1; ++i) {
    b.ue(4).ue(2).ue(0);
  }
  b.ue(min_cb_minus3).ue(diff).ue(0).ue(3).ue(1).ue(1);  // and the start of what follows
  return b.nal(kSps);
}

// A PPS (§7.3.2.3.1) up to the tile syntax. cols / rows > 1 enable tiles; empty widths mean uniform spacing.
std::vector<uint8_t> pps(uint32_t id, uint32_t sps_id, uint32_t cols = 1, uint32_t rows = 1,
                         const std::vector<uint32_t>& col_w = {}, const std::vector<uint32_t>& row_h = {}) {
  BitWriter b;
  b.ue(id).ue(sps_id).u(1, 0).u(1, 0).u(3, 0).u(1, 1).u(1, 0).ue(0).ue(0).ue(0);  // init_qp_minus26 = se(0)
  b.u(1, 0).u(1, 0).u(1, 1).ue(1);  // cu_qp_delta_enabled_flag, diff_cu_qp_delta_depth
  b.ue(0).ue(0).u(1, 0).u(1, 0).u(1, 0).u(1, 0);
  const bool tiles = cols > 1 || rows > 1;
  b.u(1, tiles ? 1 : 0).u(1, 0);
  if (tiles) {
    b.ue(cols - 1).ue(rows - 1).u(1, col_w.empty() ? 1 : 0);
    for (const uint32_t c : col_w) {
      b.ue(c - 1);
    }
    for (const uint32_t r : row_h) {
      b.ue(r - 1);
    }
    b.u(1, 1);  // loop_filter_across_tiles_enabled_flag
  }
  b.u(1, 0).u(1, 0).u(1, 0);
  return b.nal(kPps);
}

std::vector<uint8_t> slice(uint8_t type, uint32_t pps_id, bool first = true) {
  BitWriter b;
  b.u(1, first ? 1 : 0);
  if (type >= 16 && type <= 23) {
    b.u(1, 0);
  }
  b.ue(pps_id).u(8, 0xA5);
  return b.nal(type);
}

void feed(HevcLayoutTracker& t, const std::vector<uint8_t>& nal, int32_t hint) {
  t.feed(nal, hint);
}

}  // namespace

TEST_CASE("#1810: the CTB size and picture size come from the SPS the slice's PPS names", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(0, 1920, 1080, 0, 3), -1);  // MinCb 8, CTB 64
  feed(t, sps(1, 200, 120, 1, 1), -1);    // MinCb 16, CTB 32
  feed(t, pps(0, 0), -1);
  feed(t, pps(3, 1), -1);
  feed(t, slice(kIdr, 0), 0);
  feed(t, slice(kIdr, 0, false), 0);  // a later slice segment of the same picture changes nothing
  feed(t, slice(kTrail, 3), 1);
  const CtbLayout a = t.layout(0);
  REQUIRE(a.known);
  CHECK(a.log2_ctb == 6);
  CHECK((a.pic_w == 1920 && a.pic_h == 1080));
  CHECK((a.ctbs_w() == 30 && a.ctbs_h() == 17));
  CHECK(a.col_w == std::vector<uint32_t>{30});
  CHECK(a.row_h == std::vector<uint32_t>{17});
  const CtbLayout b = t.layout(1);
  REQUIRE(b.known);
  CHECK(b.log2_ctb == 5);
  CHECK((b.ctbs_w() == 7 && b.ctbs_h() == 4));
  CHECK(!t.layout(2).known);  // never pushed
}

TEST_CASE("#1810: sub-layer profile_tier_level syntax is skipped", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(2, 352, 288, 0, 1, 2), -1);  // three temporal sub-layers, CTB 16
  feed(t, pps(1, 2), -1);
  feed(t, slice(kTrail, 1), 7);
  const CtbLayout l = t.layout(7);
  REQUIRE(l.known);
  CHECK(l.log2_ctb == 4);
  CHECK((l.ctbs_w() == 22 && l.ctbs_h() == 18));
}

TEST_CASE("#1810: the tile scan of uniform and explicit tiles", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(0, 128, 64, 1, 1), -1);      // 4 x 2 CTBs of 32
  feed(t, pps(0, 0, 2, 1), -1);            // two uniform columns of 2
  feed(t, pps(1, 0, 2, 2, {1}, {1}), -1);  // columns 1 + 3, rows 1 + 1
  feed(t, slice(kIdr, 0), 0);
  feed(t, slice(kTrail, 1), 1);
  const CtbLayout u = t.layout(0);
  REQUIRE(u.known);
  CHECK(u.col_w == std::vector<uint32_t>{2, 2});
  const std::vector<uint32_t> want_u{0, 1, 4, 5, 2, 3, 6, 7};
  for (uint32_t rs = 0; rs < 8; ++rs) {
    CAPTURE(rs);
    CHECK(u.rs_to_ts(rs) == want_u[rs]);
  }
  const CtbLayout e = t.layout(1);
  REQUIRE(e.known);
  CHECK(e.col_w == std::vector<uint32_t>{1, 3});
  CHECK(e.row_h == std::vector<uint32_t>{1, 1});
  const std::vector<uint32_t> want_e{0, 1, 2, 3, 4, 5, 6, 7};  // one CTB row per tile row: raster within each
  const std::vector<uint32_t> got{e.rs_to_ts(0), e.rs_to_ts(1), e.rs_to_ts(2), e.rs_to_ts(3),
                                  e.rs_to_ts(4), e.rs_to_ts(5), e.rs_to_ts(6), e.rs_to_ts(7)};
  CHECK(got == want_e);
}

TEST_CASE("#1810: a picture keeps the parameter sets it was pushed with", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(0, 128, 64, 1, 1), -1);
  feed(t, pps(0, 0), -1);
  feed(t, slice(kIdr, 0), 0);
  feed(t, sps(0, 128, 64, 0, 1), 1);  // a new SPS 0 (CTB 16) before picture 1, while picture 0 is still in flight
  feed(t, slice(kTrail, 0), 1);
  CHECK(t.layout(0).log2_ctb == 5);
  CHECK(t.layout(1).log2_ctb == 4);
}

TEST_CASE("#1810: hvcC parameter sets in Annex B, and what is ignored", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  std::vector<uint8_t> annexb;
  for (const auto& n : {sps(0, 64, 64, 1, 1), pps(0, 0)}) {
    annexb.insert(annexb.end(), {0, 0, 0, 1});
    annexb.insert(annexb.end(), n.begin(), n.end());
  }
  t.feed_annexb(annexb, -1);
  feed(t, slice(kTrail, 0), 0);
  CHECK(t.layout(0).known);

  HevcLayoutTracker u;
  feed(u, sps(0, 64, 64, 1, 1), -1);
  feed(u, pps(1, 5), -1);  // names an SPS never seen
  feed(u, slice(kTrail, 1), 0);
  feed(u, slice(kTrail, 2), 1);  // a PPS never seen
  BitWriter w;
  w.ue(0).ue(0).ue(1).ue(4).ue(6);  // an SPS of an enhancement layer: ignored
  feed(u, w.nal(kSps, 1), -1);
  feed(u, std::vector<uint8_t>{0x42}, -1);              // shorter than a header
  feed(u, std::vector<uint8_t>{0x42, 0x01, 0x01}, -1);  // a truncated SPS
  CHECK(!u.layout(0).known);
  CHECK(!u.layout(1).known);
}

namespace {

// The largest ue(v) Bits reads: 31 leading zeros, then 31 one bits after the marker.
BitWriter& ue_max(BitWriter& b) {
  return b.u(31, 0).u(1, 1).u(31, 0x7FFFFFFFU);
}

// A PPS with tiles on and the given raw num_tile_columns_minus1 / num_tile_rows_minus1 codes (D's B1 / B2).
std::vector<uint8_t> tile_pps(uint32_t id, bool huge_cols, bool huge_rows, bool uniform,
                              const std::vector<bool>& huge_widths = {}) {
  BitWriter b;
  b.ue(id).ue(0).u(1, 0).u(1, 0).u(3, 0).u(1, 1).u(1, 0).ue(0).ue(0).ue(0);
  b.u(1, 0).u(1, 0).u(1, 0);
  b.ue(0).ue(0).u(1, 0).u(1, 0).u(1, 0).u(1, 0);
  b.u(1, 1).u(1, 0);  // tiles_enabled_flag, entropy_coding_sync_enabled_flag
  if (huge_cols) {
    ue_max(b);
  } else {
    b.ue(static_cast<uint32_t>(huge_widths.size()));
  }
  if (huge_rows) {
    ue_max(b);
  } else {
    b.ue(0);
  }
  b.u(1, uniform ? 1 : 0);
  for (const bool huge : huge_widths) {
    if (huge) {
      ue_max(b);
    } else {
      b.ue(0);
    }
  }
  b.u(1, 1).u(1, 0).u(1, 0).u(1, 0);
  return b.nal(kPps);
}

}  // namespace

TEST_CASE("#1810: the largest ue(v) is 0xFFFFFFFE", "[plugin][ffmpeg][fast]") {
  BitWriter b;
  ue_max(b).u(1, 1);
  const std::vector<uint8_t> nal = b.nal(kPps);
  const std::vector<uint8_t> rbsp = ovt::ffmpeg::rbsp_of(nal, 2);
  ovt::ffmpeg::Bits r(rbsp);
  CHECK(r.ue() == 0xFFFFFFFEU);
  CHECK(!r.bad());
  const std::vector<uint8_t> zeros32{0, 0, 0, 0, 0x80};  // 32 leading zeros: rejected
  ovt::ffmpeg::Bits more(zeros32);
  CHECK(more.ue() == 0);
  CHECK(more.bad());
}

TEST_CASE("#1810: tile counts and sizes out of range make the layout unknown", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(0, 128, 64, 1, 1), -1);                     // 4 x 2 CTBs of 32
  feed(t, tile_pps(0, true, false, false), -1);           // num_tile_columns_minus1 = 0xFFFFFFFE, explicit sizes
  feed(t, tile_pps(1, false, true, false), -1);           // num_tile_rows_minus1 likewise
  feed(t, tile_pps(2, false, false, false, {true}), -1);  // two columns, the first 0xFFFFFFFF CTBs wide
  feed(t, tile_pps(3, false, false, false, {false, false, false, false}), -1);  // five columns over four CTBs
  feed(t, tile_pps(4, false, false, true, {false, false, false, false}), -1);   // the same, uniform
  feed(t, tile_pps(5, false, false, false, {false}), -1);                       // two columns 1 + 3: fine
  feed(t, tile_pps(6, false, false, false, {true, false}), -1);  // 0xFFFFFFFF + 1 CTBs: a 32-bit sum wraps to 0
  for (int32_t pps_id = 0; pps_id <= 6; ++pps_id) {
    feed(t, slice(kTrail, static_cast<uint32_t>(pps_id)), pps_id);
  }
  for (const int32_t pps_id : {0, 1, 2, 3, 4, 6}) {
    CAPTURE(pps_id);
    CHECK(!t.layout(pps_id).known);
  }
  const CtbLayout ok = t.layout(5);
  REQUIRE(ok.known);
  CHECK(ok.col_w == std::vector<uint32_t>{1, 3});
}

namespace {

// Coding units at (x, y, size), in the side data's order (raster order of their top-left corners), with a grid of
// cells_w x cells_h cells whose block_id is 1 + the CU index.
SideData make_side(uint32_t cells_w, uint32_t cells_h, const std::vector<Box>& cus) {
  SideData s;
  s.valid = true;
  s.cells_w = cells_w;
  s.cells_h = cells_h;
  s.block_id.assign(static_cast<std::size_t>(cells_w) * cells_h, 0);
  for (std::size_t i = 0; i < cus.size(); ++i) {
    MbBlock b;
    b.rect = cus[i];
    b.qp = static_cast<int16_t>(20 + i);
    s.mbs.push_back(b);
    for (int32_t y = cus[i].y / 4; y < (cus[i].y + cus[i].h) / 4; ++y) {
      for (int32_t x = cus[i].x / 4; x < (cus[i].x + cus[i].w) / 4; ++x) {
        s.block_id[(static_cast<std::size_t>(y) * cells_w) + static_cast<std::size_t>(x)] =
            static_cast<uint32_t>(i + 1);
      }
    }
  }
  return s;
}

CtbLayout raster_layout(uint8_t log2, uint32_t w, uint32_t h) {
  CtbLayout l;
  l.known = true;
  l.log2_ctb = log2;
  l.pic_w = w;
  l.pic_h = h;
  l.col_w = {l.ctbs_w()};
  l.row_h = {l.ctbs_h()};
  return l;
}

}  // namespace

TEST_CASE("#1810: coding units are grouped under CTUs, z-scan inside, ids renumbered", "[plugin][ffmpeg][fast]") {
  // 88x56 with 32x32 CTBs: 3 x 2 CTBs, the right column and the bottom row clipped.
  // CTB 0 holds 8x8, 8x8, 16x16 (top right), 8x8, 8x8, 16x16, 16x16; CTB 5 one 16x16. Side data order is raster by
  // top-left corner, so (16,0) comes before (0,8): z-scan puts the four 8x8 CUs first.
  const std::vector<Box> cus{{0, 0, 8, 8}, {8, 0, 8, 8},    {16, 0, 16, 16},  {0, 8, 8, 8},
                             {8, 8, 8, 8}, {0, 16, 16, 16}, {16, 16, 16, 16}, {64, 32, 16, 16}};
  SideData side = make_side(22, 14, cus);
  side.mvs = {MbMotion{.block_id = 8, .list = 0, .rect = {64, 32, 16, 16}},
              MbMotion{.block_id = 3, .list = 1, .rect = {16, 0, 16, 16}},
              MbMotion{.block_id = 4, .list = 0, .rect = {0, 8, 8, 8}}};
  const auto groups = group_ctus(raster_layout(5, 88, 56), &side);
  REQUIRE(groups.size() == 2);
  CHECK(groups[0].rs == 0);
  CHECK(groups[0].rect == Box{0, 0, 32, 32});
  CHECK(groups[0].cus == std::vector<uint32_t>{0, 1, 3, 4, 2, 5, 6});
  CHECK(groups[1].rs == 5);
  CHECK(groups[1].ts == 5);
  CHECK(groups[1].rect == Box{64, 32, 24, 24});  // clipped to the picture
  CHECK(groups[1].cus == std::vector<uint32_t>{7});
  // Pre-order ids: 1 = CTU 0, 2..8 its CUs in z-scan, 9 = CTU 5, 10 its CU.
  const auto cell = [&](int32_t x, int32_t y) {
    return side.block_id[(static_cast<std::size_t>(y / 4) * 22) + static_cast<std::size_t>(x / 4)];
  };
  CHECK(cell(0, 0) == 2);
  CHECK(cell(8, 0) == 3);
  CHECK(cell(0, 8) == 4);  // was CU 3 (id 4)
  CHECK(cell(8, 8) == 5);
  CHECK(cell(16, 0) == 6);  // was CU 2 (id 3)
  CHECK(cell(0, 16) == 7);
  CHECK(cell(16, 16) == 8);
  CHECK(cell(64, 32) == 10);
  CHECK(cell(40, 0) == 0);  // no CU: stays 0
  REQUIRE(side.mvs.size() == 3);
  CHECK(side.mvs[0].block_id == 4);  // sorted again by block_id
  CHECK(side.mvs[1].block_id == 6);
  CHECK(side.mvs[2].block_id == 10);
}

TEST_CASE("#1810: CTUs follow the tile scan", "[plugin][ffmpeg][fast]") {
  HevcLayoutTracker t;
  feed(t, sps(0, 128, 64, 1, 1), -1);  // 4 x 2 CTBs of 32
  feed(t, pps(0, 0, 2, 1), -1);        // two columns of 2
  feed(t, slice(kIdr, 0), 0);
  // One 32x32 CU per CTB, in raster order.
  std::vector<Box> cus;
  for (int32_t y = 0; y < 64; y += 32) {
    for (int32_t x = 0; x < 128; x += 32) {
      cus.push_back({x, y, 32, 32});
    }
  }
  SideData side = make_side(32, 16, cus);
  const auto groups = group_ctus(t.layout(0), &side);
  REQUIRE(groups.size() == 8);
  std::vector<uint32_t> rs;
  rs.reserve(groups.size());
  for (const auto& g : groups) {
    rs.push_back(g.rs);
  }
  CHECK(rs == std::vector<uint32_t>{0, 1, 4, 5, 2, 3, 6, 7});
  CHECK(side.block_id[0] == 2);                    // CTB rs 0: CTU id 1, CU id 2
  CHECK(side.block_id[8] == 4);                    // CTB rs 1
  CHECK(side.block_id[std::size_t{32} * 8] == 6);  // CTB rs 4 (second row, first tile) comes third
}

TEST_CASE("#1810: a CU that does not fit one CTB leaves the side data as it was", "[plugin][ffmpeg][fast]") {
  SideData side = make_side(16, 16, {{0, 0, 32, 32}, {32, 0, 32, 32}});
  const SideData before = side;
  CHECK(group_ctus(raster_layout(4, 64, 64), &side).empty());  // 32x32 CUs in 16x16 CTBs
  CHECK(side.block_id == before.block_id);
  CHECK(group_ctus(CtbLayout{}, &side).empty());  // unknown layout
  SideData none = make_side(16, 16, {});
  CHECK(group_ctus(raster_layout(4, 64, 64), &none).empty());
}
