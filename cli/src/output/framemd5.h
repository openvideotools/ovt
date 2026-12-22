// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The MD5 digests of `ovt dump --md5` (chapter 12 §12.2.6, WI-1.507): one per written picture over its sample bytes
// (the layout of `ffmpeg -f framemd5`: cropped Y, U, V, little-endian 16-bit above 8 bits) and the sequence digest over
// all of them in output order (`aomdec --md5`, `dav1d --muxer md5`). The MD5 is libovt-core's own RFC 1321 code
// (core/src/decode/picture_hash.cpp, compiled into the CLI).

#ifndef OVT_CLI_OUTPUT_FRAMEMD5_H
#define OVT_CLI_OUTPUT_FRAMEMD5_H

#include <cstdint>
#include <span>
#include <string>

#include "decode/picture_hash.hpp"

namespace ovt::cli {

class FrameMd5 {
 public:
  // The digest of one picture's bytes (lower-case hex); also feeds the sequence digest.
  std::string frame(std::span<const std::uint8_t> bytes);
  // The sequence digest; call once, after the last frame.
  [[nodiscard]] std::string sequence();

 private:
  ovt::decode::Md5 sequence_;
};

// One line of the --md5 text and --md5-file layout: "<display_index>,<decode_index>,<md5>\n".
[[nodiscard]] std::string md5_line(std::int32_t display_index, std::int32_t decode_index, const std::string& md5);
// The last line: "sequence,<md5>\n".
[[nodiscard]] std::string md5_sequence_line(const std::string& md5);

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_FRAMEMD5_H
