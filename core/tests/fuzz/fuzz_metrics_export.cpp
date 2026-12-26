// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the §9.9 exporters (chapter 14 §14.1.2 item 3; WI-3.312). The input is a MetricsReport buffer as
// the C API accepts it (size-prefixed or plain). A buffer the verifier rejects is OVT_E_CORRUPT and nothing else
// runs; one it accepts must go through the CSV tables, the §9.9.2 JSON document and the `.ovtm` re-emission without
// a crash or a throw other than std::bad_alloc; a verified buffer whose string is not UTF-8 is OVT_E_CORRUPT from
// the JSON document only.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <span>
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
    const auto tables = ovt::metrics::exporter::csv_tables(report.value().root());
    if (tables.frames.empty() || tables.summary.empty()) {
      std::abort();  // both carry at least their header row
    }
    const auto json = ovt::metrics::exporter::json_document(report.value(), false);
    if (!json) {
      if (json.status() != OVT_E_CORRUPT) {
        std::abort();  // only a string that is not UTF-8 refuses a verified buffer
      }
    } else if (json.value().empty() || json.value().front() != '{' || json.value().back() != '}') {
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
