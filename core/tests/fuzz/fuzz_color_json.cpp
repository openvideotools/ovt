// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of ovt_color_from_json (chapter 12 §12.3.12; chapter 14 §14.7.1; WI-1.514, #1362): the whole input,
// NUL-terminated, is the text. Invariants, each an abort when violated: the status is OVT_OK or OVT_E_INVALID_ARG
// (no exception reaches the ABI, no OVT_E_INTERNAL); a failed read leaves the struct zeroed except struct_size; an
// accepted text gives a description whose ovt_color_to_json image reads back to the same 44 bytes and the same
// text (round trip, §0.7.5); the same text read twice gives the same bytes.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ovt/color.h"
#include "ovt/status.h"

namespace {

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

std::vector<uint8_t> image(const ovt_ColorDescription& c) {
  std::vector<uint8_t> b(sizeof(ovt_ColorDescription));
  std::memcpy(b.data(), &c, sizeof c);
  return b;
}

std::string to_json(const ovt_ColorDescription& c) {
  ovt_Buffer out{nullptr, 0};
  require(ovt_color_to_json(&c, &out) == OVT_OK && out.data != nullptr);
  std::string text(reinterpret_cast<const char*>(out.data), out.size);  // NOLINT(*-reinterpret-cast)
  ovt_buffer_free(&out);
  return text;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::string text(reinterpret_cast<const char*>(data), size);  // NOLINT(*-reinterpret-cast)
  ovt_ColorDescription c{};
  std::memset(&c, 0xA5, sizeof c);
  const ovt_status st = ovt_color_from_json(text.c_str(), &c);
  require(st == OVT_OK || st == OVT_E_INVALID_ARG);
  require(c.struct_size == sizeof(ovt_ColorDescription));
  if (st != OVT_OK) {
    ovt_ColorDescription zero{};
    zero.struct_size = sizeof(ovt_ColorDescription);
    require(image(c) == image(zero));
    return 0;
  }
  ovt_ColorDescription again{};
  require(ovt_color_from_json(text.c_str(), &again) == OVT_OK && image(again) == image(c));
  const std::string json = to_json(c);
  ovt_ColorDescription back{};
  require(ovt_color_from_json(json.c_str(), &back) == OVT_OK);
  require(image(back) == image(c));
  require(to_json(back) == json);
  return 0;
}
