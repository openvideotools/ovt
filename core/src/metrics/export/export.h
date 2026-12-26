// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The exporters behind the ovt_metrics_export_* functions of ovt/metrics.h (chapter 9 §9.9; WI-3.312): the pure
// functions that turn a verified MetricsReport into CSV text or the `.ovtm` bytes (the §9.9.2 JSON document is part
// b), so that the tests and the fuzz target reach them without the C boundary or the file system. Internal header of
// the metrics module (not installed).

#ifndef OVT_SRC_METRICS_EXPORT_EXPORT_H
#define OVT_SRC_METRICS_EXPORT_EXPORT_H

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "ovt/cxx/result.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::exporter {

// A verified MetricsReport buffer: size-prefixed with the "OVTR" identifier (what ovt_metrics_job_results returns)
// or plain. The two forms differ in alignment (the builder aligns scalars to the end of the buffer, so stripping or
// adding the 4-byte prefix misaligns every 8-byte scalar), so the other form is produced by re-packing through the
// object API, never by slicing.
struct VerifiedReport {
  std::span<const uint8_t> bytes;  // the caller's bytes
  bool size_prefixed = false;

  [[nodiscard]] const ovt::fb::MetricsReport& root() const noexcept;
  // The plain form (finished with the identifier): `bytes` copied when not size-prefixed, else re-packed.
  [[nodiscard]] std::vector<uint8_t> plain() const;
  // The size-prefixed form of §9.9.3: `bytes` copied when size-prefixed, else re-packed.
  [[nodiscard]] std::vector<uint8_t> prefixed() const;
};

// Verifies `buf` in either form (the identifier is checked when the buffer carries one). OVT_E_CORRUPT otherwise.
[[nodiscard]] Result<VerifiedReport> verify_report(std::span<const uint8_t> buf);

struct CsvTables {
  std::string frames;   // `<base>_frames.csv`
  std::string summary;  // `<base>_summary.csv`
};

// The two §9.9.1 tables of a verified report, header rows included, CRLF line ends.
[[nodiscard]] CsvTables csv_tables(const ovt::fb::MetricsReport& report);

// The §9.9.3 bytes: the size-prefixed form, zstd-compressed as one frame when `zstd_level` != 0.
[[nodiscard]] std::vector<uint8_t> fb_document(const VerifiedReport& report, int zstd_level);

}  // namespace ovt::metrics::exporter

#endif  // OVT_SRC_METRICS_EXPORT_EXPORT_H
