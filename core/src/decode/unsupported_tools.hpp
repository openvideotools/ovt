// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The coding tools of an indexed stream that the libavcodec decoders behind playback (§7.6.3) and block analysis
// (h264_analysis.cpp) do not decode (#1538). Such a stream is refused with OVT_E_UNSUPPORTED and DEC-PLAY-0004, so
// that no picture is passed off as right; the index, syntax and hex views come from OVT's own parsers and stay.
// Internal header (not installed).

#ifndef OVT_SRC_DECODE_UNSUPPORTED_TOOLS_HPP
#define OVT_SRC_DECODE_UNSUPPORTED_TOOLS_HPP

#include <string>
#include <string_view>

#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_model_generated.h"

namespace ovt::decode {

/// DEC-PLAY-0004's code and the tool names it reports.
inline constexpr std::string_view kUnsupportedToolCode = "DEC-PLAY-0004";
inline constexpr std::string_view kToolFmo = "FMO (slice groups)";

/// The first tool of `index` that the decoders do not support, or empty. H.264 FMO: a slice refers to a picture
/// parameter set with num_slice_groups_minus1 > 0 (§7.3.2.2; libavcodec h264_ps.c rejects such a set). Only a PPS
/// with slice groups costs any slice reads; other streams are answered from their parameter sets alone. Never throws.
/// Best-effort on damaged streams: a unit that cannot be read or parsed counts as not using the tool, and the decoder
/// then reports what it meets.
[[nodiscard]] std::string_view unsupported_tool(const ovt::fb::StreamIndex& index,
                                                const ovt::io::RandomAccessFile& file) noexcept;

/// DEC-PLAY-0004's message: "the stream uses <tool>, which the playback decoder does not support".
[[nodiscard]] std::string unsupported_tool_message(std::string_view tool);

}  // namespace ovt::decode

#endif  // OVT_SRC_DECODE_UNSUPPORTED_TOOLS_HPP
