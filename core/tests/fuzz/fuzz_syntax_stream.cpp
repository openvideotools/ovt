// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the header-parser golden driver (chapter 14 §14.4.1, §14.7.1, WI-1.572 part d): a whole stream
// goes through parse_h264() / parse_h265() / parse_av1() of core/tests/syntax/golden/ (the parsers in decode order
// with the parameter sets, sequence header and reference slots carried from unit to unit, as the golden suite runs
// them) and then through ovt_elements(), which reads every element back from the trees. The per-unit targets
// (fuzz_h264_units, fuzz_h265_units, fuzz_av1_obus) parse one unit against canned contexts; this one keeps the
// cross-unit state. Byte 0 selects the codec as in fuzz_index_builder (low two bits: 0 AV1 Section 5, 2 H.264
// Annex B, 3 H.265 Annex B; 1 is read as AV1), so its seeds are the index_builder seeds. Invariants, each an abort:
// only ovt::ParseError is thrown inside the driver (it records it on the unit; for AV1 the driver may also refuse
// an OBU framing it cannot split), every element lies inside its unit's bits, and a second run gives the same
// elements.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "syntax_golden.h"

namespace {

namespace sg = ovt::test::syntax_golden;

std::vector<sg::ParsedUnit> parse(unsigned selector, std::span<const uint8_t> stream) {
  if (selector >= 2) {
    const std::vector<std::span<const uint8_t>> units = sg::annexb_units(stream);
    return selector == 2 ? sg::parse_h264(units) : sg::parse_h265(units);
  }
  std::vector<std::vector<uint8_t>> tus;  // split before every temporal delimiter (obu_type 2)
  ovt::syntax::scan_obu_low_overhead(
      stream, 0, ovt::syntax::kNoContainerSample, ovt::syntax::ObuSpanKind::Section5Stream,
      [&tus](const ovt::syntax::ScannedUnit& u) {
        if (tus.empty() || (!u.bytes.empty() && ((u.bytes[0] >> 3U) & 0xFU) == 2U)) {
          tus.emplace_back();
        }
        tus.back().insert(tus.back().end(), u.bytes.begin(), u.bytes.end());
      },
      [](const ovt::syntax::ScanDiagnostic&) {});
  return sg::parse_av1(tus);
}

std::vector<sg::Element> elements(unsigned selector, std::span<const uint8_t> stream) {
  const std::vector<sg::ParsedUnit> units = parse(selector, stream);
  std::vector<sg::Element> out =
      sg::ovt_elements(units, {}, {"uuid_iso_iec_11578", "user_data_payload_byte"}, selector < 2);
  std::map<uint32_t, const sg::ParsedUnit*> by_index;
  for (const sg::ParsedUnit& u : units) {
    by_index[u.index] = &u;
  }
  for (const sg::Element& e : out) {
    const auto it = by_index.find(e.unit);
    // Offsets count from the unit origin (AV1: after the OBU header, which keeps negative offsets).
    const int64_t start = it == by_index.end() ? -1 : e.bit_offset + static_cast<int64_t>(it->second->origin_bits);
    if (start < 0 || static_cast<uint64_t>(start) + e.bit_length > it->second->bit_length) {
      std::abort();
    }
  }
  return out;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const unsigned selector = data[0] & 3U;
  const std::span<const uint8_t> stream(data + 1, size - 1);
  try {
    if (elements(selector, stream) != elements(selector, stream)) {
      std::abort();
    }
  } catch (const ovt::ParseError&) {
    std::abort();  // the driver records a ParseError on its unit; one that escapes is a finding
  } catch (const std::runtime_error& e) {
    // The driver refuses a temporal unit whose OBU framing it cannot split (section5_obus(): an obu_size past the
    // end that the scanner cut short, or a header cut short); the golden suite only feeds it well-framed streams.
    const std::string_view what = e.what();
    if (selector >= 2 || (what != "bad obu_size" && what != "truncated OBU header")) {
      std::abort();
    }
  }
  return 0;
}
