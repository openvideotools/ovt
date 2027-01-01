// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the §9.9 exporters (chapter 14 §14.1.2 item 3; WI-3.312). The input is a MetricsReport buffer as
// the C API accepts it (size-prefixed or plain). A buffer the verifier rejects is OVT_E_CORRUPT and nothing else
// runs; one it accepts must go through the CSV tables, the §9.9.2 JSON document and the `.ovtm` re-emission without
// a crash or a throw other than std::bad_alloc. The two text exporters (CSV, JSON) refuse a verified buffer whose
// string is not UTF-8 with OVT_E_CORRUPT (FR-VQ-014, §6.8.1); the `.ovtm` form passes the bytes through (§9.9.3).
// The libvmaf-compatible document (WI-3.310a, §9.5.8) refuses a report without a libvmaf result with
// OVT_E_UNSUPPORTED and a non-UTF-8 descriptor string with OVT_E_CORRUPT; anything else it writes is one JSON object.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <span>
#include <string>
#include <vector>

#include "metrics/export/export.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> buf(data, size);
  const auto report = ovt::metrics::exporter::verify_report(buf);
  if (!report) {
    if (report.status() != OVT_E_CORRUPT) {
      std::abort();
    }
    return 0;
  }
  try {
    // Both text exporters may refuse a verified buffer with OVT_E_CORRUPT for exactly two reasons: a string that is
    // not UTF-8, or to_json's work budget. Any other refusal is a finding.
    const auto refused_for_a_known_reason = [](ovt_status status, const std::string& message) {
      return status == OVT_E_CORRUPT &&
             (message.find("UTF-8") != std::string::npos || message.find("budget") != std::string::npos);
    };
    const auto tables = ovt::metrics::exporter::csv_tables(report.value().root());
    if (!tables) {
      if (!refused_for_a_known_reason(tables.status(), tables.message())) {
        std::abort();
      }
    } else if (tables.value().frames.empty() || tables.value().summary.empty()) {
      std::abort();  // both carry at least their header row
    }
    const auto json = ovt::metrics::exporter::json_document(report.value(), false);
    if (!json) {
      if (!refused_for_a_known_reason(json.status(), json.message())) {
        std::abort();
      }
    } else if (json.value().empty() || json.value().front() != '{' || json.value().back() != '}') {
      std::abort();  // one JSON object on one line
    }
    const auto vmaf_json = ovt::metrics::exporter::vmaf_json_document(report.value());
    if (!vmaf_json) {
      if (vmaf_json.status() != OVT_E_UNSUPPORTED &&
          !refused_for_a_known_reason(vmaf_json.status(), vmaf_json.message())) {
        std::abort();
      }
    } else if (vmaf_json.value().empty() || vmaf_json.value().front() != '{' || vmaf_json.value().back() != '}' ||
               vmaf_json.value().find('\n') != std::string::npos) {
      std::abort();  // one JSON object on one line
    }
    const std::vector<uint8_t> fb = ovt::metrics::exporter::fb_document(report.value(), 0);
    const auto again = ovt::metrics::exporter::verify_report(fb);
    if (!again || !again.value().size_prefixed) {
      std::abort();  // the re-emitted form verifies as a size-prefixed report
    }
  } catch (const std::bad_alloc&) {
    return 0;
  }
  return 0;
}
