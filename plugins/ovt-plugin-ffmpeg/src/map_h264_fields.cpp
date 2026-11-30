// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "map_h264_fields.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace ovt::ffmpeg {

namespace {

constexpr int32_t kMbSize = 16;
constexpr int32_t kCellsPerMb = 4;
constexpr uint8_t kNone = 255;
constexpr uint16_t kFlagField = 1U << 4;  // ovt.fb.MotionVector.flags

int32_t mb_columns(const SideData& s) {
  return static_cast<int32_t>((s.cells_w + 3U) / 4U);
}

int32_t mb_rows(const SideData& s) {
  return static_cast<int32_t>((s.cells_h + 3U) / 4U);
}

// The slice partitions of @p blocks rebuilt from its macroblocks: first_mb is the smallest mb_addr, the rect the
// bounding box of the macroblock rects of @p side, the slice type is kept.
void rebuild_slices(const SideData& side, BlockParams* blocks) {
  for (SliceSpan& s : blocks->slices) {
    s.first_mb = 0;
    s.mb_count = 0;
    s.rect = Box{};
  }
  for (size_t i = 0; i < blocks->mbs.size(); ++i) {
    const AvcMbInfo& m = blocks->mbs[i];
    if (!m.decoded || m.slice_index >= blocks->slices.size()) {
      continue;
    }
    SliceSpan& s = blocks->slices[m.slice_index];
    const Box& r = side.mbs[i].rect;
    if (s.mb_count == 0) {
      s.first_mb = m.mb_addr;
      s.rect = r;
    } else {
      const int32_t x1 = std::max(s.rect.x + s.rect.w, r.x + r.w);
      const int32_t y1 = std::max(s.rect.y + s.rect.h, r.y + r.h);
      s.first_mb = std::min(s.first_mb, m.mb_addr);
      s.rect.x = std::min(s.rect.x, r.x);
      s.rect.y = std::min(s.rect.y, r.y);
      s.rect.w = x1 - s.rect.x;
      s.rect.h = y1 - s.rect.y;
    }
    ++s.mb_count;
  }
}

// out[i] = in[source[i]] for a per-cell vector; empty stays empty.
template <typename T>
std::vector<T> gather(const std::vector<T>& in, const std::vector<size_t>& source) {
  std::vector<T> out;
  if (in.empty()) {
    return out;
  }
  out.reserve(source.size());
  for (const size_t s : source) {
    out.push_back(in[s]);
  }
  return out;
}

}  // namespace

void apply_frame_structure(PicStructure s, SideData* side, BlockParams* blocks) {
  if (!side->valid || !blocks->valid || blocks->mbs.size() != side->mbs.size() ||
      (s != PicStructure::Frame && s != PicStructure::Mbaff)) {
    return;
  }
  const int32_t mb_w = mb_columns(*side);
  const auto columns = static_cast<size_t>(mb_w);
  if (s == PicStructure::Frame) {
    for (AvcMbInfo& m : blocks->mbs) {
      m.mb_field_decoding_flag = kNone;
    }
    for (MbMotion& mv : side->mvs) {
      mv.flags = static_cast<uint16_t>(mv.flags & ~kFlagField);
    }
    return;
  }
  // MBAFF: a pair is two table rows 2k and 2k + 1 of one column.
  // The cells stay with the macroblock of their table row (chapter 06 §6.2.4 item 2), not
  // interleaved, and the vector rects are not stretched x2 (V-015 would fail); only Block.rect becomes the pair rect.
  for (size_t i = 0; i < blocks->mbs.size(); ++i) {
    const size_t row = i / columns;
    const size_t col = i % columns;
    const bool bottom = (row & 1U) != 0;
    const size_t partner = bottom ? i - columns : i + columns;
    const bool has_partner = partner < blocks->mbs.size();
    AvcMbInfo& m = blocks->mbs[i];
    m.mb_addr = static_cast<uint32_t>((2 * (((row / 2) * columns) + col)) + (bottom ? 1 : 0));
    const bool field =
        (m.decoded && m.mb_field_decoding_flag == 1) ||
        (has_partner && blocks->mbs[partner].decoded && blocks->mbs[partner].mb_field_decoding_flag == 1);
    if (field) {
      side->mbs[i].rect = Box{static_cast<int32_t>(col) * kMbSize, static_cast<int32_t>(row & ~size_t{1}) * kMbSize,
                              kMbSize, 2 * kMbSize};
      m.pair_parity = bottom ? 1 : 0;
    }
  }
  rebuild_slices(*side, blocks);
}

bool extract_field(  // NOLINT(readability-function-cognitive-complexity): one mapping of every per-cell table
    const SideData& side, const BlockParams& blocks, int parity, SideData* out_side, BlockParams* out_blocks) {
  const int32_t mb_w = mb_columns(side);
  const int32_t mb_h = mb_rows(side);
  if (!side.valid || mb_w <= 0 || mb_h <= 0 || (mb_h % 2) != 0 || (parity != 0 && parity != 1) ||
      side.mbs.size() != static_cast<size_t>(mb_w) * static_cast<size_t>(mb_h) ||
      (blocks.valid && blocks.mbs.size() != side.mbs.size())) {
    return false;
  }
  const int32_t field_mb_h = mb_h / 2;
  const auto columns = static_cast<size_t>(mb_w);
  const auto field_mbs = columns * static_cast<size_t>(field_mb_h);
  // The frame macroblock of field macroblock fi, and the frame cell of each field cell.
  const auto frame_mb = [&](size_t fi) {
    return ((((fi / columns) * 2) + static_cast<size_t>(parity)) * columns) + (fi % columns);
  };
  const uint32_t field_cells_h = side.cells_h / 2;
  std::vector<size_t> cell_source;
  cell_source.reserve(static_cast<size_t>(side.cells_w) * field_cells_h);
  for (uint32_t cy = 0; cy < field_cells_h; ++cy) {
    const size_t frame_row =
        (static_cast<size_t>((cy / kCellsPerMb) * 2 + static_cast<uint32_t>(parity)) * kCellsPerMb) +
        (cy % kCellsPerMb);
    for (uint32_t cx = 0; cx < side.cells_w; ++cx) {
      cell_source.push_back((frame_row * side.cells_w) + cx);
    }
  }
  // The block id (1 + frame macroblock) of a frame cell -> 1 + field macroblock.
  const auto field_block_id = [&](uint32_t id) {
    const size_t fm = id - 1U;
    return static_cast<uint32_t>(1U + (((fm / columns) / 2) * columns) + (fm % columns));
  };

  SideData s;
  s.valid = true;
  s.cells_w = side.cells_w;
  s.cells_h = field_cells_h;
  s.block_id = gather(side.block_id, cell_source);
  for (uint32_t& id : s.block_id) {
    id = field_block_id(id);
  }
  s.pred = gather(side.pred, cell_source);
  s.qp = gather(side.qp, cell_source);
  for (size_t l = 0; l < 2; ++l) {
    s.mv_x.at(l) = gather(side.mv_x.at(l), cell_source);
    s.mv_y.at(l) = gather(side.mv_y.at(l), cell_source);
    s.ref.at(l) = gather(side.ref.at(l), cell_source);
    s.usage_cells.at(l) =
        static_cast<uint32_t>(std::count(s.ref.at(l).begin(), s.ref.at(l).end(), static_cast<int8_t>(l)));
  }
  s.mbs.reserve(field_mbs);
  for (size_t fi = 0; fi < field_mbs; ++fi) {
    MbBlock b = side.mbs[frame_mb(fi)];
    b.rect = Box{static_cast<int32_t>(fi % columns) * kMbSize, static_cast<int32_t>(fi / columns) * kMbSize, kMbSize,
                 kMbSize};
    s.mbs.push_back(b);
  }
  for (const MbMotion& mv : side.mvs) {
    const size_t fm = mv.block_id - 1U;
    const size_t frame_row = fm / columns;
    if (static_cast<int>(frame_row & 1U) != parity) {
      continue;
    }
    MbMotion f = mv;
    f.block_id = field_block_id(mv.block_id);
    f.rect.y =
        mv.rect.y - (static_cast<int32_t>(frame_row) * kMbSize) + (static_cast<int32_t>(frame_row / 2) * kMbSize);
    f.flags = static_cast<uint16_t>(f.flags | kFlagField);
    s.mvs.push_back(f);  // block ids stay ascending: the order of §6.3.7 holds
  }
  s.qp_hist = side.qp_hist.empty() ? std::vector<uint32_t>{} : qp_histogram(s.qp);

  BlockParams b;
  if (blocks.valid) {
    b.valid = true;
    // Both fields of a pair share the slot table of the frame; usage_cells is counted per field.
    b.ref_slots = blocks.ref_slots;
    b.mbs.reserve(field_mbs);
    for (size_t fi = 0; fi < field_mbs; ++fi) {
      AvcMbInfo m = blocks.mbs[frame_mb(fi)];
      m.mb_addr = static_cast<uint32_t>(fi);
      m.mb_field_decoding_flag = kNone;  // 255 outside MBAFF, field pictures included
      m.slice_index = static_cast<uint16_t>(m.slice_index / 2);
      b.mbs.push_back(std::move(m));
    }
    b.partition_id = gather(blocks.partition_id, cell_source);
    for (uint16_t& p : b.partition_id) {
      p = static_cast<uint16_t>(p / 2);
    }
    b.intra_mode_y = gather(blocks.intra_mode_y, cell_source);
    b.intra_mode_c = gather(blocks.intra_mode_c, cell_source);
    b.tx_log2 = gather(blocks.tx_log2, cell_source);
    b.cbf = gather(blocks.cbf, cell_source);
    // The slices of this field: index k of the field is 2k + parity in the layout.
    for (size_t k = 0; (2 * k) + static_cast<size_t>(parity) < blocks.slices.size(); ++k) {
      SliceSpan span;
      span.slice_type = blocks.slices[(2 * k) + static_cast<size_t>(parity)].slice_type;
      b.slices.push_back(span);
    }
    rebuild_slices(s, &b);
    b.usage_cells.assign(blocks.usage_cells.size(), 0);
    for (size_t l = 0; l < 2; ++l) {
      for (const int8_t r : s.ref.at(l)) {
        if (r >= 0 && static_cast<size_t>(r) < b.usage_cells.size()) {
          ++b.usage_cells[static_cast<size_t>(r)];
        }
      }
    }
  }
  *out_side = std::move(s);
  *out_blocks = std::move(b);
  return true;
}

Diag unpaired_field_diag(int parity) {
  return Diag{1, "",  // ovt.fb.Severity.Warning
              std::string(parity == 0 ? "top" : "bottom") +
                  " field has no second field of the same frame in the stream; reported as an unpaired field"};
}

}  // namespace ovt::ffmpeg
