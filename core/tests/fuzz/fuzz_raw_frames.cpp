// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the raw YUV / Y4M picture reader (WI-3.322, SPEC-ASSUMPTION(#1389)). Byte 0 selects the format
// string (none, so the Y4M header or the heuristics decide, or one of several fixed raw formats); the rest is the
// file, so truncated last frames are the common case. Invariants, each an abort when violated: no exception
// escapes; a frame inside frame_count reads and has the planes the info announces; the frame past the end is
// OVT_E_INVALID_ARG; reading is deterministic.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>

#include "container/raw_frames.h"
#include "io/memory_file.hpp"

namespace {

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

constexpr std::array<std::string_view, 8> kFormats = {
    "",           "16x8:yuv420p",    "16x8:nv12:30000/1001", "8x8:yuv420p10le",
    "8x6:p010le", "9x7:yuv422p12be", "8x8:gray16le",         "8x4:yuyv422",
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  try {
    const std::string_view fmt = kFormats[data[0] % kFormats.size()];
    const ovt::io::MemoryFile file(std::span<const uint8_t>(data + 1, size - 1));
    auto r = ovt::container::raw::RawFrames::open(file, fmt);
    if (!r) {
      require(r.status() != OVT_OK);
      return 0;
    }
    const auto& rf = *r.value();
    const auto& info = rf.info();
    const uint64_t n = info.frame_count;
    for (uint64_t i = 0; i < n && i < 4; ++i) {
      auto a = rf.picture(i);
      auto b = rf.picture(i);
      require(a.has_value() && b.has_value());
      require(a.value().storage == b.value().storage);
      require(a.value().width == info.width && a.value().height == info.height);
      require(a.value().sample_bytes == info.sample_bytes && a.value().chroma_format == info.chroma_format);
      require(a.value().plane_w[0] == info.width);
      require(a.value().storage.size() <= static_cast<size_t>(info.width) * info.height * 8U + 64U);
      require(info.fps_num != 0 && info.fps_den != 0);
    }
    require(rf.picture(n).status() == OVT_E_INVALID_ARG);
  } catch (...) {
    std::abort();
  }
  return 0;
}
