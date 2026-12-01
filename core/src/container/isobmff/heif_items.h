// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// HEIF/AVIF item index (chapter 08 §8.3.6, WI-4.213): the `ItemInfo` table of `ContainerRoot.items`, built from the
// `meta` box of a file (`pitm`, `iinf`/`infe`, `iloc`, `iref`, `iprp`/`ipco`/`ipma`, `idat`), the payload decoders of
// the derived items `grid` and `iovl`, and the item payload view behind ovt_container_item_bytes.
//
// The index reads the boxes' bytes itself instead of the decoded fields of the tree: the field decoders materialise
// only some elements of a long table (§8.2.5), the index needs all of them.

#ifndef OVT_CONTAINER_ISOBMFF_HEIF_ITEMS_H
#define OVT_CONTAINER_ISOBMFF_HEIF_ITEMS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

// `grid` payload (23008-12 §6.6.2.3): `flags & 1` selects 32-bit output dimensions. Rows and columns are stored as
// `_minus_one` bytes, so 1..256 and held in 16 bits.
struct GridPayload {
  uint16_t rows = 0;
  uint16_t columns = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
};

// `iovl` payload (23008-12 §6.6.2.2): the canvas, then one offset pair per `dimg` input.
struct OverlayPayload {
  std::array<uint16_t, 4> canvas_fill_value{};
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  std::vector<std::pair<int32_t, int32_t>> offsets;  // horizontal, vertical; one per input image
};

// nullopt when `payload` is shorter than the structure needs or its version is not 0.
[[nodiscard]] std::optional<GridPayload> decode_grid(std::span<const uint8_t> payload);
// `inputs` is the number of `dimg` references of the item (the offsets array length).
[[nodiscard]] std::optional<OverlayPayload> decode_overlay(std::span<const uint8_t> payload, size_t inputs);

using ItemList = std::vector<std::unique_ptr<fb::ItemInfoT>>;

// The items of the first top-level `meta` that has an `iinf`; empty when the file has none. Items come in `infe`
// order; a repeated item_ID keeps its first `infe`. Extents are absolute file spans (construction method 0 and 1;
// method 2 and external data references give no extents). An extent that leaves the file or the `idat` (CNT-8003) is
// kept as a span that starts at the end of the file, so that reading it fails. Throws io::IoError on an I/O failure.
[[nodiscard]] ItemList build_item_index(const io::RandomAccessFile& file, const BoxNodes& top_level);

// `items` as a ContainerRoot buffer that carries only the `items` vector.
[[nodiscard]] std::vector<uint8_t> serialise_items(const ItemList& items);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_HEIF_ITEMS_H
