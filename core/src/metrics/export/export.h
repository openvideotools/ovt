// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The exporters behind the ovt_metrics_export_* functions of ovt/metrics.h (chapter 9 §9.9; WI-3.312): the pure
// functions that turn a verified MetricsReport into CSV text, the §9.9.2 JSON document or the `.ovtm` bytes, so that
// the tests and the fuzz target reach them without the C boundary or the file system. Internal header of the metrics
// module (not installed).

#ifndef OVT_SRC_METRICS_EXPORT_EXPORT_H
#define OVT_SRC_METRICS_EXPORT_EXPORT_H

#include <cstdint>
#include <memory>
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
  std::span<const uint8_t> bytes;  // the caller's bytes, or `owned` when the caller's were not 8-byte aligned
  bool size_prefixed = false;
  // Set by verify_report() when the caller's pointer is not 8-byte aligned: the FlatBuffers verifier checks scalar
  // alignment against buffer offsets, not addresses, so reading a double through a misaligned pointer would be
  // undefined behaviour. `bytes` then views this copy.
  std::shared_ptr<const std::vector<uint64_t>> owned;

  [[nodiscard]] const ovt::fb::MetricsReport& root() const noexcept;
  // The plain form (finished with the identifier): `bytes` copied when not size-prefixed, else re-packed.
  [[nodiscard]] std::vector<uint8_t> plain() const;
  // The size-prefixed form of §9.9.3: `bytes` copied when size-prefixed, else re-packed.
  [[nodiscard]] std::vector<uint8_t> prefixed() const;
};

// Verifies `buf` in either form (the identifier is checked when the buffer carries one). OVT_E_CORRUPT otherwise.
[[nodiscard]] Result<VerifiedReport> verify_report(std::span<const uint8_t> input);

struct CsvTables {
  std::string frames;   // `<base>_frames.csv`
  std::string summary;  // `<base>_summary.csv`
};

// The two §9.9.1 tables of a verified report, header rows included, CRLF line ends. OVT_E_CORRUPT when a string the
// tables copy (descriptor.id, descriptor.outputs[], map_blob_id, groups[].key) is not UTF-8 (FR-VQ-014, §12.1.4;
// the FlatBuffers verifier does not check encodings).
[[nodiscard]] Result<CsvTables> csv_tables(const ovt::fb::MetricsReport& report);

// The §9.9.3 bytes: the size-prefixed form, zstd-compressed as one frame when `zstd_level` != 0.
[[nodiscard]] std::vector<uint8_t> fb_document(const VerifiedReport& report, int zstd_level);

// The largest `.ovtm` a reader inflates (WI-3.316b): a zstd frame whose header claims more is OVT_E_CORRUPT.
inline constexpr size_t kMaxOvtmBytes = size_t{1} << 30U;  // 1 GiB

// The `.ovtm` reader (WI-3.316b): `file` is what fb_document() wrote, in either form (a zstd frame, recognised by its
// magic number, is inflated first). The result is the verified size-prefixed MetricsReport, byte for byte the bytes
// fb_document(report, 0) produced (acceptance test 2). OVT_E_CORRUPT when the zstd frame is damaged, does not state
// its size, claims more than `max_bytes`, or when the buffer does not verify as a MetricsReport.
[[nodiscard]] Result<std::vector<uint8_t>> read_fb_document(std::span<const uint8_t> file,
                                                            size_t max_bytes = kMaxOvtmBytes);

// The §9.9.2 document (WI-3.312b): the reflected report wrapped with `ovt_metrics`, `engine_versions`, `spec`,
// `normalization` and `scenes`; NaN and the infinities as null. Pretty: two-space indent and a trailing newline;
// else one line. Keys in schema order. OVT_E_CORRUPT when the reflection export refuses the buffer (a string that
// is not UTF-8, which the FlatBuffers verifier does not check; §6.8.1).
[[nodiscard]] Result<std::string> json_document(const VerifiedReport& report, bool pretty);

// The libvmaf-compatible document of §9.5.8 (WI-3.310a; libvmaf 3.x `vmaf --json` layout): `version`, `fps`,
// `frames[].frameNum` (the distorted display index) with `metrics` keyed by libvmaf's names, `pooled_metrics` with
// `min`, `max`, `mean` and `harmonic_mean`, and an empty `aggregate_metrics`; numbers `%.6f`, non-finite values
// null, one line without a trailing newline. Only results whose engine starts with "libvmaf " are written
// (spec-question #2107 ruling). OVT_E_UNSUPPORTED when the report holds none; OVT_E_CORRUPT when a descriptor id or
// output name is not UTF-8.
[[nodiscard]] Result<std::string> vmaf_json_document(const VerifiedReport& report);

}  // namespace ovt::metrics::exporter

#endif  // OVT_SRC_METRICS_EXPORT_EXPORT_H
