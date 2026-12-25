// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of ovt_syntax_parse_unit (chapter 12 §12.3.8; chapter 14 §14.7.1; WI-1.513, #1362, #1615): both
// buffers of the stateless parse are fuzzed. Byte 0 selects the codec (bits 0-1: 0 H.264, 1 H.265, 2 AV1, 3 H.264
// again) and has_prefix (bit 2); bytes 1-2 are the little-endian length of the context, clamped to what is left;
// the context follows, the rest is the unit. Invariants, each an abort when violated: the status is OVT_OK,
// OVT_E_INVALID_ARG or OVT_E_CORRUPT (no exception reaches the ABI, no OVT_E_INTERNAL, no OVT_E_NOMEM for inputs this
// small); a failed call leaves the out-buffer zeroed; a returned buffer verifies as a SyntaxNode; the same call made
// twice gives the same status and bytes (§0.7.5).

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"

namespace {

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

std::vector<uint8_t> take(ovt_Buffer& out) {
  std::vector<uint8_t> bytes;
  if (out.data != nullptr) {
    bytes.assign(out.data, out.data + out.size);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
  ovt_buffer_free(&out);
  return bytes;
}

ovt_status call(uint8_t codec, const uint8_t* unit, size_t len, int has_prefix, const uint8_t* context,
                size_t context_len, std::vector<uint8_t>& bytes) {
  ovt_Buffer out{nullptr, 0};
  const ovt_status st = ovt_syntax_parse_unit(codec, unit, len, has_prefix, context, context_len, &out);
  require(st == OVT_OK || st == OVT_E_INVALID_ARG || st == OVT_E_CORRUPT);
  if (st != OVT_OK) {
    require(out.data == nullptr && out.size == 0);
  } else if (out.data != nullptr) {
    flatbuffers::Verifier verifier(out.data, out.size);
    require(verifier.VerifyBuffer<ovt::fb::SyntaxNode>(nullptr));
  }
  bytes = take(out);
  return st;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 3) {
    return 0;
  }
  const uint8_t selector = data[0];
  const auto codec = static_cast<uint8_t>((selector & 3U) == 1U ? 2 : ((selector & 3U) == 2U ? 3 : 1));
  const int has_prefix = (selector & 4U) != 0 ? 1 : 0;
  const size_t rest = size - 3;
  const size_t context_len =
      std::min<size_t>(static_cast<size_t>(data[1]) | (static_cast<size_t>(data[2]) << 8U), rest);
  const uint8_t* context =
      context_len > 0 ? data + 3 : nullptr;      // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const uint8_t* unit = data + 3 + context_len;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const size_t len = rest - context_len;
  std::vector<uint8_t> first;
  std::vector<uint8_t> second;
  const ovt_status a = call(codec, unit, len, has_prefix, context, context_len, first);
  const ovt_status b = call(codec, unit, len, has_prefix, context, context_len, second);
  require(a == b && first == second);
  return 0;
}
