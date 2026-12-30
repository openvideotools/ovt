// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the ffmpeg_hevc plugin's own H.265 header reading (#1810, chapter 14 §14.7.1): HevcLayoutTracker over
// an Annex B input (SPS / PPS / first slice segments), then group_ctus() over coding units laid out from the input's
// bytes. Pure: no libavcodec. Invariants, each an abort when violated: a known layout has a CTB size of 16..64, tile
// columns and rows that cover the picture, and a tile scan that is a permutation of the raster scan; group_ctus()
// either leaves the side data as it was or puts every CU in exactly one CTU with pre-order ids. No exception escapes
// but std::bad_alloc.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numeric>
#include <span>
#include <vector>

#include "hevc_ctb_layout.hpp"

namespace {

using ovt::ffmpeg::Box;
using ovt::ffmpeg::CtbLayout;
using ovt::ffmpeg::MbBlock;
using ovt::ffmpeg::SideData;

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

constexpr uint32_t kMaxScanCheck = 4096;  // CTBs whose tile scan is checked (a 1080p picture of 32x32 CTBs has 2040)

void check_layout(const CtbLayout& l) {
  require(l.log2_ctb >= 4 && l.log2_ctb <= 6);
  // In 64 bits, so that widths that wrap a 32-bit sum are caught (D's B2); every tile has at least one CTB.
  require(std::accumulate(l.col_w.begin(), l.col_w.end(), uint64_t{0}) == l.ctbs_w());
  require(std::accumulate(l.row_h.begin(), l.row_h.end(), uint64_t{0}) == l.ctbs_h());
  require(std::ranges::none_of(l.col_w, [](uint32_t w) { return w == 0; }));
  require(std::ranges::none_of(l.row_h, [](uint32_t h) { return h == 0; }));
  const uint32_t n = l.ctbs_w() * l.ctbs_h();
  if (n > kMaxScanCheck) {
    return;
  }
  std::vector<bool> seen(n, false);
  for (uint32_t rs = 0; rs < n; ++rs) {
    const uint32_t ts = l.rs_to_ts(rs);
    require(ts < n && !seen[ts]);
    seen[ts] = true;
  }
}

// Coding units of the picture of @p l from the input: each byte pair is (cell offset, log2 size 3..6).
SideData side_from(const CtbLayout& l, std::span<const uint8_t> data) {
  SideData s;
  s.valid = true;
  s.cells_w = (l.pic_w + 3) / 4;
  s.cells_h = (l.pic_h + 3) / 4;
  if (static_cast<uint64_t>(s.cells_w) * s.cells_h > (1U << 20)) {
    return s;  // large pictures: the tracker was exercised, the grouping needs no 16 MiB grid
  }
  s.block_id.assign(static_cast<size_t>(s.cells_w) * s.cells_h, 0);
  for (size_t i = 0; i + 1 < data.size() && s.mbs.size() < 64; i += 2) {
    const auto size = static_cast<int32_t>(1U << (3U + (data[i + 1] % 4U)));
    const uint32_t cell = (static_cast<uint32_t>(data[i]) * 131U) % (s.cells_w * s.cells_h);
    const Box r{static_cast<int32_t>(cell % s.cells_w) * 4 / size * size,
                static_cast<int32_t>(cell / s.cells_w) * 4 / size * size, size, size};
    if (static_cast<uint32_t>(r.x + r.w) > s.cells_w * 4 || static_cast<uint32_t>(r.y + r.h) > s.cells_h * 4) {
      continue;
    }
    MbBlock b;
    b.rect = r;
    s.mbs.push_back(b);  // overlaps are allowed: the grid keeps the last CU, group_ctus must not care
    for (int32_t y = r.y / 4; y < (r.y + r.h) / 4; ++y) {
      for (int32_t x = r.x / 4; x < (r.x + r.w) / 4; ++x) {
        s.block_id[(static_cast<size_t>(y) * s.cells_w) + static_cast<size_t>(x)] = static_cast<uint32_t>(s.mbs.size());
      }
    }
  }
  return s;
}

void check_grouping(const CtbLayout& l, std::span<const uint8_t> data) {
  SideData side = side_from(l, data);
  const SideData before = side;
  const auto groups = ovt::ffmpeg::group_ctus(l, &side);
  if (groups.empty()) {
    require(side.block_id == before.block_id);
    return;
  }
  std::vector<uint32_t> owner(side.mbs.size() + 1, 0);
  uint32_t id = 1;
  uint32_t last_ts = 0;
  for (size_t g = 0; g < groups.size(); ++g) {
    require(g == 0 || groups[g].ts > last_ts);
    last_ts = groups[g].ts;
    require(!groups[g].cus.empty());
    ++id;  // the CTU
    for (const uint32_t cu : groups[g].cus) {
      require(cu < side.mbs.size() && owner[cu + 1] == 0);
      const Box& r = side.mbs[cu].rect;
      const Box& c = groups[g].rect;
      require(r.x >= c.x && r.y >= c.y && r.x + r.w <= c.x + (1 << l.log2_ctb) && r.y + r.h <= c.y + (1 << l.log2_ctb));
      owner[cu + 1] = id++;
    }
  }
  for (size_t i = 1; i < owner.size(); ++i) {
    require(owner[i] != 0);  // every CU is in a group
  }
  for (size_t i = 0; i < side.block_id.size(); ++i) {
    require(side.block_id[i] == owner[before.block_id[i]]);
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> in(data, size);
  try {
    ovt::ffmpeg::HevcLayoutTracker t;
    // Each Annex B NAL unit of the input is its own access unit (hint 0, 1, ...): SPS and PPS have no hint of their
    // own, so their hints are left unused.
    int32_t hint = 0;
    size_t start = 0;
    for (size_t i = 0; i + 3 <= in.size(); ++i) {
      if (in[i] == 0 && in[i + 1] == 0 && in[i + 2] == 1) {
        t.feed_annexb(in.subspan(start, i - start), hint++);
        start = i;
      }
    }
    t.feed_annexb(in.subspan(start), hint++);
    for (int32_t h = 0; h < hint; ++h) {
      const CtbLayout l = t.layout(h);
      if (l.known) {
        check_layout(l);
        check_grouping(l, in.subspan(in.size() / 2));
      }
    }
  } catch (const std::bad_alloc&) {
    // allowed
  }
  return 0;
}
