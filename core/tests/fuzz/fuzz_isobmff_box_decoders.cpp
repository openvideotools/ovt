// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the ISOBMFF hand box decoders (chapter 08 §8.3, chapter 14 §14.7; WI-1.205 group A): every row of
// kCases (fuzz_box_cases.inc) behind one executable. Byte 0 selects the row (position in the table), the rest is the
// input of fuzz_box_decoder.h (version, flags, context bits, payload; the invariants are listed there). The same rows
// also exist as one executable each (gen/fuzz_box_<fourcc>.cpp, WI-1.238), which libFuzzer can steer without a
// selector byte. Later decoder WIs append their boxes to fuzz_box_cases.inc (the corpus seeds are indexed by position).

#include <cstddef>
#include <cstdint>

#include "fuzz_box_decoder.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  namespace box = ovt::fuzz::box;
  if (size < 1) {
    return 0;
  }
  return box::run_case(box::kCases.at(data[0] % box::kCases.size()), data + 1, size - 1);
}
