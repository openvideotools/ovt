// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.110: field pictures and MBAFF frames in the plugin, on data built by hand (no libavcodec involved):
//  - the picture structure read from SPS / PPS / slice headers, and the pairing of field pictures;
//  - the MBAFF pair rects, pair_parity and mb_addr;
//  - the extraction of one field of a frame-layout mapping (coordinates, cells, vectors, slices, reference usage).
// The comparison with libavcodec's output and JM's traces runs in test_ffmpeg_blockparams.cpp (acceptance test 2).

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "h264_picture_structure.hpp"
#include "map_h264_fields.hpp"

namespace {

using ovt::ffmpeg::apply_frame_structure;
using ovt::ffmpeg::AvcMbInfo;
using ovt::ffmpeg::BlockParams;
using ovt::ffmpeg::Box;
using ovt::ffmpeg::extract_field;
using ovt::ffmpeg::MbMotion;
using ovt::ffmpeg::PicStructure;
using ovt::ffmpeg::PictureStructureTracker;
using ovt::ffmpeg::SideData;

// ---- header bits --------------------------------------------------------------------------------------------------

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
    while (len < 31 && (x >> (len + 1)) != 0) {  // x >> 32 would be undefined (#1833 codes up to 0xFFFFFFFE)
      ++len;
    }
    return u(len, 0).u(len + 1, x);
  }
  BitWriter& se(int32_t v) { return ue(v > 0 ? static_cast<uint32_t>((2 * v) - 1) : static_cast<uint32_t>(-2 * v)); }
  // rbsp_trailing_bits and the bytes with a NAL header in front.
  std::vector<uint8_t> nal(uint8_t header) {
    bit(true);
    while (fill_ != 0) {
      bit(false);
    }
    std::vector<uint8_t> out{header};
    int zeros = 0;
    for (const uint8_t b : bytes_) {
      if (zeros >= 2 && b <= 3) {
        out.push_back(3);  // emulation prevention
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

// An SPS: profile 66 (no chroma fields) or 100 with a scaling list present, log2_max_frame_num 6 (or the coded
// log2_max_frame_num_minus4 given), POC type 0.
std::vector<uint8_t> sps(uint32_t id, bool frame_mbs_only, bool mbaff, bool high = false,
                         uint32_t log2_max_frame_num_minus4 = 2) {
  BitWriter w;
  w.u(8, high ? 100 : 66).u(8, 0).u(8, 30).ue(id);
  if (high) {
    w.ue(1).ue(0).ue(0).u(1, 0);
    w.u(1, 1);  // seq_scaling_matrix_present_flag
    for (int i = 0; i < 8; ++i) {
      if (i == 1) {  // one explicit 4x4 list: sixteen deltas
        w.u(1, 1);
        for (int j = 0; j < 16; ++j) {
          w.se(j == 0 ? 2 : 0);
        }
      } else {
        w.u(1, 0);
      }
    }
  }
  w.ue(log2_max_frame_num_minus4);  // 2: 6 bits
  w.ue(0).ue(4);                    // pic_order_cnt_type 0, log2_max_pic_order_cnt_lsb_minus4
  w.ue(2).u(1, 0).ue(9).ue(8);      // max_num_ref_frames, gaps, width, height in map units
  w.u(1, frame_mbs_only ? 1 : 0);
  if (!frame_mbs_only) {
    w.u(1, mbaff ? 1 : 0);
  }
  w.u(1, 1).u(1, 0).u(1, 0);  // direct_8x8_inference, frame_cropping, vui
  return w.nal(0x67);
}

std::vector<uint8_t> pps(uint32_t id, uint32_t sps_id) {
  BitWriter w;
  w.ue(id).ue(sps_id).u(1, 0).u(1, 0).ue(0);
  return w.nal(0x68);
}

// The first slice of a picture: P slice, frame_num, and field_pic_flag / bottom_field_flag when the SPS has them.
std::vector<uint8_t> slice(uint32_t pps_id, uint32_t frame_num, bool has_field_bits, bool field, bool bottom,
                           uint8_t nal_ref_idc = 2) {
  BitWriter w;
  w.ue(0).ue(0).ue(pps_id).u(6, frame_num);
  if (has_field_bits) {
    w.u(1, field ? 1 : 0);
    if (field) {
      w.u(1, bottom ? 1 : 0);
    }
  }
  w.ue(1).u(1, 0);  // whatever follows is not read
  return w.nal(static_cast<uint8_t>((static_cast<unsigned>(nal_ref_idc) << 5U) | 1U));
}

}  // namespace

TEST_CASE("h264 picture structure: frame, MBAFF and field pictures from the first slice", "[fast]") {
  PictureStructureTracker t;
  t.feed(sps(0, false, true), 0);
  t.feed(pps(0, 0), 0);
  t.feed(slice(0, 1, true, false, false), 0);  // field_pic_flag 0 with mb_adaptive_frame_field_flag 1: MBAFF frame
  t.feed(slice(0, 1, true, false, false), 0);  // a later slice of the same access unit changes nothing
  t.feed(slice(0, 2, true, true, false), 1);
  t.feed(slice(0, 2, true, true, true), 2);
  CHECK(t.info(0).known);
  CHECK(t.info(0).structure == PicStructure::Mbaff);
  CHECK(t.info(0).frame_num == 1);
  CHECK(t.info(1).structure == PicStructure::TopField);
  CHECK(t.info(2).structure == PicStructure::BottomField);
  CHECK_FALSE(t.info(7).known);

  PictureStructureTracker progressive;
  progressive.feed(sps(0, true, false), 0);
  progressive.feed(pps(0, 0), 0);
  progressive.feed(slice(0, 3, false, false, false), 0);
  CHECK(progressive.info(0).structure == PicStructure::Frame);
  CHECK(progressive.info(0).frame_num == 3);

  PictureStructureTracker paff;  // frame_mbs_only 0 and no MBAFF: frame pictures are plain frames
  paff.feed(sps(0, false, false), 0);
  paff.feed(pps(0, 0), 0);
  paff.feed(slice(0, 0, true, false, false), 0);
  CHECK(paff.info(0).structure == PicStructure::Frame);
}

TEST_CASE("h264 picture structure: scaling lists and emulation prevention in the SPS", "[fast]") {
  PictureStructureTracker t;
  t.feed(sps(3, false, true, /*high=*/true), 0);
  t.feed(pps(5, 3), 0);
  t.feed(slice(5, 9, true, true, true), 4);
  CHECK(t.info(4).structure == PicStructure::BottomField);
  CHECK(t.info(4).frame_num == 9);
}

TEST_CASE("h264 picture structure: malformed units are ignored", "[fast]") {
  PictureStructureTracker t;
  t.feed({}, 0);
  t.feed(std::vector<uint8_t>{0x67}, 0);
  t.feed(std::vector<uint8_t>{0x68, 0x00}, 0);
  t.feed(std::vector<uint8_t>{0x65, 0xFF, 0xFF}, 0);  // a slice that names no PPS
  CHECK_FALSE(t.info(0).known);
  t.feed(sps(0, false, true), 1);
  t.feed(pps(0, 0), 1);
  t.feed(std::vector<uint8_t>{0x41, 0x88}, 1);  // truncated slice header
  CHECK_FALSE(t.info(1).known);
}

// #1833: a coded log2_max_frame_num_minus4 above 12 rejects the SPS, also one whose + 4 wraps past 32 bits (ue() reads
// up to 0xFFFFFFFE from a 31-zero prefix) and would leave a 0..2-bit frame_num that a check on the sum lets through.
TEST_CASE("h264 picture structure: log2_max_frame_num_minus4 out of range rejects the SPS", "[fast]") {
  for (const uint32_t coded : {13U, 0xFFFFFFFCU, 0xFFFFFFFDU, 0xFFFFFFFEU}) {
    CAPTURE(coded);
    PictureStructureTracker t;
    t.feed(sps(0, false, true, false, coded), 0);
    t.feed(pps(0, 0), 0);
    t.feed(slice(0, 1, true, false, false), 0);
    CHECK_FALSE(t.info(0).known);
  }
  PictureStructureTracker edge;  // 12, a 16-bit frame_num, is the largest the standard allows
  edge.feed(sps(0, true, false, false, 12), 0);
  edge.feed(pps(0, 0), 0);
  BitWriter w;
  w.ue(0).ue(0).ue(0).u(16, 1).ue(1).u(1, 0);
  edge.feed(w.nal(0x41), 0);
  CHECK(edge.info(0).known);
}

TEST_CASE("h264 picture structure: a field pair needs opposite parity, one frame_num and one reference status",
          "[fast]") {
  PictureStructureTracker t;
  t.feed(sps(0, false, true), 0);
  t.feed(pps(0, 0), 0);
  t.feed(slice(0, 4, true, true, false), 10);
  t.feed(slice(0, 4, true, true, true), 11);  // pairs with 10
  t.feed(slice(0, 5, true, true, false), 12);
  t.feed(slice(0, 5, true, true, false), 13);  // same parity: no pair
  t.feed(slice(0, 6, true, true, true), 14);
  t.feed(slice(0, 7, true, true, false), 15);  // other frame_num: no pair
  t.feed(slice(0, 8, true, true, false, 2), 16);
  t.feed(slice(0, 8, true, true, true, 0), 17);  // reference first field, non-reference second: two unpaired fields
  t.feed(slice(0, 9, true, false, false), 18);
  CHECK(t.second_field_of(10) == 11);
  CHECK(t.second_field_of(11) == -1);  // the next unit is not its partner
  CHECK(t.second_field_of(12) == -1);
  CHECK(t.second_field_of(14) == -1);
  CHECK(t.second_field_of(16) == -1);
  CHECK(t.second_field_of(17) == -1);
  CHECK(t.second_field_of(18) == -1);  // a frame
  CHECK(t.second_field_of(99) == -1);  // unknown
}

TEST_CASE("h264 picture structure: only the newest access units are remembered", "[fast]") {
  PictureStructureTracker t;
  t.feed(sps(0, true, false), 0);
  t.feed(pps(0, 0), 0);
  const auto n = static_cast<int32_t>(PictureStructureTracker::kMaxAccessUnits);
  for (int32_t i = 0; i < n + 10; ++i) {
    t.feed(slice(0, 1, false, false, false), i);
  }
  CHECK_FALSE(t.info(0).known);
  CHECK(t.info(n + 9).known);
}

// ---- the layout of two fields -------------------------------------------------------------------------------------

namespace {

constexpr int kMbW = 2;
constexpr int kMbH = 4;  // two field rows of macroblocks per field

// A frame-layout mapping of a 32x64 picture in which macroblock n carries QP 10 + n, slice key (2 * slice + parity)
// and, for decoded ones, one 16x16 vector of its own list at its table position.
struct Layout {
  SideData side;
  BlockParams blocks;
};

Layout make_layout(bool mbaff_field_pairs) {
  Layout l;
  SideData& s = l.side;
  s.valid = true;
  s.cells_w = kMbW * 4;
  s.cells_h = kMbH * 4;
  const size_t cells = static_cast<size_t>(s.cells_w) * s.cells_h;
  s.block_id.assign(cells, 0);
  s.pred.assign(cells, ovt::ffmpeg::kPredInter);
  s.qp.assign(cells, 0);
  for (size_t k = 0; k < 2; ++k) {
    s.mv_x.at(k).assign(cells, 0);
    s.mv_y.at(k).assign(cells, 0);
    s.ref.at(k).assign(cells, -1);
  }
  BlockParams& b = l.blocks;
  b.valid = true;
  b.partition_id.assign(cells, 0);
  b.intra_mode_y.assign(cells, -1);
  b.intra_mode_c.assign(cells, -1);
  b.tx_log2.assign(cells, 2);
  b.cbf.assign(cells, 0);
  b.ref_slots = {2, 1};
  b.usage_cells.assign(3, 0);
  b.slices.resize(4);
  for (int row = 0; row < kMbH; ++row) {
    for (int col = 0; col < kMbW; ++col) {
      const int n = (row * kMbW) + col;
      const int parity = row % 2;
      ovt::ffmpeg::MbBlock mb;
      mb.rect = Box{col * 16, row * 16, 16, 16};
      mb.qp = static_cast<int16_t>(10 + n);
      mb.pred = ovt::ffmpeg::kPredInter;
      s.mbs.push_back(mb);
      AvcMbInfo m;
      m.decoded = true;
      m.mb_addr = static_cast<uint32_t>(n);
      m.mb_field_decoding_flag = 1;
      m.slice_index = static_cast<uint16_t>((2 * (row / 2)) + parity);  // slice (row / 2) of the field
      b.mbs.push_back(m);
      for (int cy = 0; cy < 4; ++cy) {
        for (int cx = 0; cx < 4; ++cx) {
          const size_t cell = (static_cast<size_t>((row * 4) + cy) * s.cells_w) + static_cast<size_t>((col * 4) + cx);
          s.block_id[cell] = static_cast<uint32_t>(1 + n);
          s.qp[cell] = mb.qp;
          b.partition_id[cell] = m.slice_index;
          b.intra_mode_y[cell] = static_cast<int16_t>(n);
        }
      }
      MbMotion mv;
      mv.block_id = static_cast<uint32_t>(1 + n);
      mv.list = static_cast<uint8_t>(parity);
      mv.ref = static_cast<int8_t>(parity == 0 ? 1 : 2);  // L0[1], or L1[0] = slot 2
      mv.rect = Box{col * 16, (row * 16) + 8, 16, 8};     // the lower half of the macroblock
      mv.mv_x = static_cast<int16_t>(n);
      mv.mv_y = static_cast<int16_t>(-n);
      mv.flags = 0;
      s.mvs.push_back(mv);
      for (int cy = 2; cy < 4; ++cy) {
        for (int cx = 0; cx < 4; ++cx) {
          const size_t cell = (static_cast<size_t>((row * 4) + cy) * s.cells_w) + static_cast<size_t>((col * 4) + cx);
          s.mv_x.at(mv.list)[cell] = mv.mv_x;
          s.mv_y.at(mv.list)[cell] = mv.mv_y;
          s.ref.at(mv.list)[cell] = mv.ref;
          ++b.usage_cells[static_cast<size_t>(mv.ref)];
        }
      }
    }
  }
  b.slices[0].slice_type = 0;
  b.slices[1].slice_type = 1;
  b.slices[2].slice_type = 2;
  b.slices[3].slice_type = 0;
  (void)mbaff_field_pairs;
  return l;
}

}  // namespace

TEST_CASE("h264 fields: one field of a frame layout is a half-height picture of its own", "[fast]") {
  const Layout l = make_layout(false);
  SideData s;
  BlockParams b;
  REQUIRE(extract_field(l.side, l.blocks, 1, &s, &b));  // the bottom field: table rows 1 and 3
  CHECK(s.cells_w == 8);
  CHECK(s.cells_h == 8);
  REQUIRE(s.mbs.size() == 4);
  // Field macroblock n is table macroblock (2 * (n / 2) + 1) * 2 + n % 2: QPs 12 + n
  CHECK(s.mbs[0].qp == 12);
  CHECK(s.mbs[1].qp == 13);
  CHECK(s.mbs[2].qp == 16);
  CHECK(s.mbs[3].qp == 17);
  CHECK(s.mbs[2].rect == Box{0, 16, 16, 16});
  CHECK(s.mbs[3].rect == Box{16, 16, 16, 16});
  // The cell at field cell (5, 6) is macroblock 3 of the field, whose block id is 1 + 3.
  CHECK(s.block_id[(6 * 8) + 5] == 4);
  CHECK(s.qp[(6 * 8) + 5] == 17);
  CHECK(s.block_id[0] == 1);
  // Vectors: those of the bottom field's macroblocks (list 1, slot 2) only, with the field flag, ids and rects of the
  // field.
  REQUIRE(s.mvs.size() == 4);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(s.mvs[i].block_id == i + 1);
    CHECK(s.mvs[i].list == 1);
    CHECK(s.mvs[i].ref == 2);
    CHECK((s.mvs[i].flags & 0x10) != 0);
    CHECK(s.mvs[i].rect.y == static_cast<int32_t>((i / 2) * 16) + 8);
    CHECK(s.mvs[i].rect.h == 8);
  }
  CHECK(s.mvs[3].mv_x == 7);  // table macroblock n = 7: mv_x = n
  CHECK(s.ref[1][(6 * 8) + 5] == 2);
  CHECK(s.ref[0][(6 * 8) + 5] == -1);
  CHECK(s.usage_cells[1] == 0);  // the pseudo slot of list 1 is not used: its vectors name slot 2
  REQUIRE(b.usage_cells.size() == 3);
  CHECK(b.usage_cells[2] == 32);  // 4 macroblocks x 2 cell rows x 4 cells use slot 2
}

TEST_CASE("h264 fields: block params of a field carry the field's macroblocks, slices and slot usage", "[fast]") {
  const Layout l = make_layout(false);
  SideData s;
  BlockParams b;
  REQUIRE(extract_field(l.side, l.blocks, 0, &s, &b));  // the top field: table rows 0 and 2
  REQUIRE(b.valid);
  REQUIRE(b.mbs.size() == 4);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(b.mbs[i].mb_addr == i);
    CHECK(b.mbs[i].mb_field_decoding_flag == 255);
    CHECK(b.mbs[i].slice_index == i / 2);  // layout key 2 * slice + parity 0 -> slice
  }
  CHECK(b.partition_id[0] == 0);
  CHECK(b.partition_id[static_cast<size_t>(5 * 8)] == 1);
  CHECK(b.intra_mode_y[static_cast<size_t>((4 * 8) + 4)] == 5);  // table macroblock 5
  REQUIRE(b.slices.size() == 2);
  CHECK(b.slices[0].slice_type == 0);  // layout slice 0
  CHECK(b.slices[1].slice_type == 2);  // layout slice 2
  CHECK(b.slices[0].mb_count == 2);
  CHECK(b.slices[0].first_mb == 0);
  CHECK(b.slices[0].rect == Box{0, 0, 32, 16});
  CHECK(b.slices[1].first_mb == 2);
  CHECK(b.slices[1].rect == Box{0, 16, 32, 16});
  CHECK(b.ref_slots == l.blocks.ref_slots);
  // The top field's macroblocks (table rows 0, 2) use list 0 slot 1: 4 macroblocks x 8 cells.
  REQUIRE(b.usage_cells.size() == 3);
  CHECK(b.usage_cells[0] == 0);
  CHECK(b.usage_cells[1] == 32);
  CHECK(b.usage_cells[2] == 0);
}

TEST_CASE("h264 fields: a layout that is not a whole number of pairs, or has no side data, is not split", "[fast]") {
  Layout l = make_layout(false);
  SideData s;
  BlockParams b;
  CHECK_FALSE(extract_field(l.side, l.blocks, 2, &s, &b));
  CHECK_FALSE(extract_field(SideData{}, l.blocks, 0, &s, &b));
  l.side.cells_h = 12;  // three macroblock rows
  l.side.mbs.resize(6);
  l.blocks.mbs.resize(6);
  CHECK_FALSE(extract_field(l.side, l.blocks, 0, &s, &b));
}

TEST_CASE("h264 fields: without block params a field is split from the side data alone", "[fast]") {
  Layout l = make_layout(false);
  l.blocks = BlockParams{};
  SideData s;
  BlockParams b;
  REQUIRE(extract_field(l.side, l.blocks, 0, &s, &b));
  CHECK_FALSE(b.valid);
  CHECK(s.mbs.size() == 4);
}

// ---- MBAFF --------------------------------------------------------------------------------------------------------

TEST_CASE("h264 fields: an MBAFF field macroblock pair gets the pair rect, its parity and the pair address", "[fast]") {
  Layout l = make_layout(true);
  // Pair (column 0, pair row 0) is a field pair, pair (1, 0) a frame pair, pair row 1 is field pairs again.
  for (const size_t i : {size_t{1}, size_t{3}}) {
    l.blocks.mbs[i].mb_field_decoding_flag = 0;
  }
  apply_frame_structure(PicStructure::Mbaff, &l.side, &l.blocks);
  const auto& mbs = l.blocks.mbs;
  // Table row 0 holds the top macroblocks of the pairs, row 1 the bottom ones.
  CHECK(mbs[0].mb_addr == 0);
  CHECK(mbs[2].mb_addr == 1);
  CHECK(mbs[1].mb_addr == 2);
  CHECK(mbs[3].mb_addr == 3);
  CHECK(mbs[4].mb_addr == 4);
  CHECK(mbs[6].mb_addr == 5);
  CHECK(mbs[0].pair_parity == 0);
  CHECK(mbs[2].pair_parity == 1);
  CHECK(mbs[1].pair_parity == 255);  // a frame pair
  CHECK(mbs[3].pair_parity == 255);
  CHECK(l.side.mbs[0].rect == Box{0, 0, 16, 32});
  CHECK(l.side.mbs[2].rect == Box{0, 0, 16, 32});
  CHECK(l.side.mbs[1].rect == Box{16, 0, 16, 16});
  CHECK(l.side.mbs[3].rect == Box{16, 16, 16, 16});
  CHECK(l.side.mbs[4].rect == Box{0, 32, 16, 32});
  CHECK(l.side.mbs[6].rect == Box{0, 32, 16, 32});
  // The cells stay with the macroblock of their table row, and the vectors keep their layout rects (V-012, V-015).
  CHECK(l.side.block_id[0] == 1);
  CHECK(l.side.block_id[static_cast<size_t>(4 * 8)] == 1 + 2);
  for (const ovt::ffmpeg::MbMotion& mv : l.side.mvs) {
    CHECK(mv.rect.h == 8);
  }
  // Slices follow the pair rects.
  const ovt::ffmpeg::SliceSpan& s0 = l.blocks.slices[0];
  CHECK(s0.rect == Box{0, 0, 32, 32});
  CHECK(s0.first_mb == 0);
}

TEST_CASE("h264 fields: a frame picture has no macroblock field flag and no field vectors", "[fast]") {
  Layout l = make_layout(false);
  for (ovt::ffmpeg::MbMotion& mv : l.side.mvs) {
    mv.flags = 0x11;  // field + bi-pred
  }
  apply_frame_structure(PicStructure::Frame, &l.side, &l.blocks);
  for (const AvcMbInfo& m : l.blocks.mbs) {
    CHECK(m.mb_field_decoding_flag == 255);
  }
  for (const ovt::ffmpeg::MbMotion& mv : l.side.mvs) {
    CHECK(mv.flags == 0x01);
  }
}

TEST_CASE("h264 fields: apply_frame_structure leaves a layout without block params alone", "[fast]") {
  Layout l = make_layout(false);
  const SideData before = l.side;
  l.blocks = BlockParams{};
  apply_frame_structure(PicStructure::Mbaff, &l.side, &l.blocks);
  CHECK(l.side.mbs[0].rect == before.mbs[0].rect);
  CHECK(l.side.mvs.size() == before.mvs.size());
}

TEST_CASE("h264 fields: an unpaired field is reported with a warning that names its parity", "[fast]") {
  const ovt::ffmpeg::Diag top = ovt::ffmpeg::unpaired_field_diag(0);
  const ovt::ffmpeg::Diag bottom = ovt::ffmpeg::unpaired_field_diag(1);
  CHECK(top.severity == 1);  // ovt.fb.Severity.Warning
  CHECK(top.code.empty());
  CHECK(top.message.find("top field") == 0);
  CHECK(bottom.message.find("bottom field") == 0);
  CHECK(top.message.find("unpaired") != std::string::npos);
}
