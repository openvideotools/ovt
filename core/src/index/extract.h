// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Unit extraction of ovt/index.h (chapter 12 §12.2.7 and §12.3.8, WI-1.508): the min-CVS unit list behind
// ovt_stream_min_cvs_units() (min_cvs.cpp) and the Annex B / Section 5 OBU / IVF writers behind
// ovt_stream_extract() (extract.cpp). Module-internal header (not installed); the tests link the module objects.

#ifndef OVT_INDEX_EXTRACT_H
#define OVT_INDEX_EXTRACT_H

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "ovt/status.h"
#include "ovt_model_generated.h"

struct ovt_Stream;

namespace ovt::index {

/// The `to_format` values of ovt_stream_extract(): "annexb" (4-byte start codes, H.264 / H.265), "obu" (AV1
/// Section 5 low-overhead OBUs with obu_size fields) and "ivf" (the same OBUs in IVF frames, one per temporal unit).
enum class ExtractFormat : uint8_t { AnnexB, Obu, Ivf };

/// nullopt for a name that is not one of the three.
[[nodiscard]] std::optional<ExtractFormat> parse_extract_format(std::string_view name) noexcept;
/// The canonical name of `format` ("annexb", "obu", "ivf").
[[nodiscard]] std::string_view extract_format_name(ExtractFormat format) noexcept;
/// Whether `format` frames the units of `codec`: annexb frames H.264 and H.265, obu and ivf frame AV1.
[[nodiscard]] bool extract_format_fits(ExtractFormat format, fb::Codec codec) noexcept;
/// The §12.2.7 default: annexb for H.264 / H.265, obu for AV1; nullopt for another codec.
[[nodiscard]] std::optional<ExtractFormat> default_extract_format(fb::Codec codec) noexcept;

/// The units of the smallest decodable sequence that contains frame `decode_index` (§12.2.7 "min-CVS", WI-1.508
/// step 2), ascending: the last parameter set of each (type, id) before the chain (AV1: the last sequence header),
/// then every unit from the first unit of the random access point at or before the target to the last unit of the
/// target, in decode order. An H.265 RASL target after a CRA / BLA_W_LP starts the chain at the RAP before that
/// one, which makes it decodable after a CRA that continues the stream, but not when that CRA is the first RAP
/// (the chain then starts at the CRA and the RASL picture stays undecodable) nor after a BLA_W_LP (broken link:
/// its RASL pictures are not decodable from any earlier RAP). An AV1 show_existing_frame target takes the RAP of
/// the frame it shows. SEI / metadata OBUs are dropped when
/// `with_sei` is false. OVT_E_INVALID_ARG when the index is not built or `decode_index` is out of range. The
/// index must have been built from `stream`'s container.
[[nodiscard]] ovt_status min_cvs_units(const ovt_Stream& stream, int decode_index, bool with_sei,
                                       std::vector<uint32_t>& out);

/// Re-frames `units` (any order; duplicates written once, in index order) as `format` into `out` (replaced).
/// OVT_E_INVALID_ARG when the index is not built or an index is out of range, OVT_E_UNSUPPORTED when `format` does
/// not fit the stream's codec, OVT_E_CORRUPT when a unit cannot be read as stored (outside the file, an OBU too
/// short for its header). May throw io::IoError and std::bad_alloc.
[[nodiscard]] ovt_status extract_units(const ovt_Stream& stream, std::span<const uint32_t> units, ExtractFormat format,
                                       std::vector<uint8_t>& out);

}  // namespace ovt::index

#endif  // OVT_INDEX_EXTRACT_H
