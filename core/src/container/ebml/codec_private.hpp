// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// A Matroska CodecPrivate through the ISOBMFF group C decoders (chapter 08 §8.6.7, WI-4.202c). The bytes of a
// CodecPrivate (`avcC`, `hvcC`, `av1C`) or of a Dolby Vision BlockAddIDExtraData (`dvcC`, `dvvC`) are the payload of
// the ISOBMFF box of that name, so the same decoder reads them. Internal header (not installed).

#ifndef OVT_CONTAINER_EBML_CODEC_PRIVATE_HPP
#define OVT_CONTAINER_EBML_CODEC_PRIVATE_HPP

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "ovt_container_generated.h"

namespace ovt::container::ebml {

// Decodes `record` with the group C decoder of `fourcc` under `BoxContext.ancestors = ["mkv ","CPrv"]` (the spec's
// ["mkv","CodecPrivate"]; a BoxContext ancestor is a fourcc). The result is a BoxNode with the fields of the ISOBMFF
// decode of the same bytes. It stands for the record as if it were the box `fourcc` with an 8-byte header placed
// immediately before the record: `file_span` is (`record_begin` - 8, 8 + size), `header_length` 8, and field spans
// (relative to `file_span`) address the real bytes of the record. Returns null for an unknown fourcc, an empty record
// or a `record_begin` below 8. Never throws for malformed bytes.
[[nodiscard]] std::unique_ptr<fb::BoxNodeT> decode_codec_private(std::string_view fourcc,
                                                                 std::span<const uint8_t> record,
                                                                 uint64_t record_begin);

}  // namespace ovt::container::ebml

#endif  // OVT_CONTAINER_EBML_CODEC_PRIVATE_HPP
