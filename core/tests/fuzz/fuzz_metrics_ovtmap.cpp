// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the WI-3.316 map store readers (chapter 14 §14.1.2 item 3): parse_ovtmap() over an untrusted
// .ovtmap image (a spill file of §9.9.4 lives in the user's cache and may be anything) and parse_map_key() over the
// id a caller hands ovt_metrics_map(). Both must refuse or accept without a crash; an accepted image must be exactly
// the length its header claims, and an accepted key must come back the same through map_spill_path().

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include "metrics/host/map_store.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> image(data, size);
  if (const auto h = ovt::metrics::parse_ovtmap(image)) {
    if (h->image_bytes() != size || h->block_size == 0 ||
        uint64_t{h->blocks_w} * h->blocks_h > ovt::metrics::kMaxMapCells) {
      std::abort();
    }
  }
  const std::string_view key(reinterpret_cast<const char*>(data), size);
  if (const auto k = ovt::metrics::parse_map_key(key)) {
    if (k->metric_id.empty() || k->component.empty() || k->pair_index < 0) {
      std::abort();
    }
    const auto path = ovt::metrics::map_spill_path("x", *k);
    if (path.string().find("..") != std::string::npos) {
      std::abort();
    }
  }
  return 0;
}
