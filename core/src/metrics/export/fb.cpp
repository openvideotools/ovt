// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The report verifier shared by the exporters and the `.ovtm` FlatBuffers exporter of chapter 9 §9.9.3 (WI-3.312
// step 4): ovt_metrics_export_fb and exporter::verify_report / fb_document (export.h).

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "cache/zstd_io.hpp"
#include "metrics/export/export.h"
#include "ovt/cxx/cache/error.hpp"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::exporter {

namespace {

constexpr int kZstdMaxLevel = 22;

// flatbuffers::BufferHasIdentifier reads the four identifier bytes without a length check (a heap-buffer-overflow
// on a 1-byte input, found by fuzz_metrics_export), so look only when the buffer can hold a root offset, the
// optional size prefix and the identifier.
bool has_identifier(std::span<const uint8_t> buf, bool size_prefixed) {
  const size_t prefix = size_prefixed ? sizeof(flatbuffers::uoffset_t) : 0;
  const size_t needed = prefix + sizeof(flatbuffers::uoffset_t) + flatbuffers::kFileIdentifierLength;
  return buf.size() >= needed &&
         flatbuffers::BufferHasIdentifier(buf.data(), ovt::fb::MetricsReportIdentifier(), size_prefixed);
}

}  // namespace

const ovt::fb::MetricsReport& VerifiedReport::root() const noexcept {
  // verify_report() accepted `bytes`, so the root is never null.
  const ovt::fb::MetricsReport* root = size_prefixed
                                           ? flatbuffers::GetSizePrefixedRoot<ovt::fb::MetricsReport>(bytes.data())
                                           : flatbuffers::GetRoot<ovt::fb::MetricsReport>(bytes.data());
  return *root;  // NOLINT(clang-analyzer-core.uninitialized.UndefReturn): verified buffer
}

namespace {

std::vector<uint8_t> repack(const ovt::fb::MetricsReport& root, bool size_prefixed) {
  ovt::fb::MetricsReportT object;
  root.UnPackTo(&object);
  flatbuffers::FlatBufferBuilder fbb;
  const auto offset = ovt::fb::MetricsReport::Pack(fbb, &object);
  if (size_prefixed) {
    fbb.FinishSizePrefixed(offset, ovt::fb::MetricsReportIdentifier());
  } else {
    fbb.Finish(offset, ovt::fb::MetricsReportIdentifier());
  }
  const auto span = fbb.GetBufferSpan();
  return {span.begin(), span.end()};
}

}  // namespace

std::vector<uint8_t> VerifiedReport::plain() const {
  return size_prefixed ? repack(root(), false) : std::vector<uint8_t>(bytes.begin(), bytes.end());
}

std::vector<uint8_t> VerifiedReport::prefixed() const {
  return size_prefixed ? std::vector<uint8_t>(bytes.begin(), bytes.end()) : repack(root(), true);
}

Result<VerifiedReport> verify_report(std::span<const uint8_t> input) {
  using R = Result<VerifiedReport>;
  if (input.data() == nullptr || input.empty()) {
    return R::error(OVT_E_CORRUPT, "metrics export: empty report buffer");
  }
  // The verifier checks the alignment of a scalar against its offset in the buffer, so a caller's pointer that is not
  // 8-byte aligned (a fuzz input, a slice of a file) verifies and then loads doubles from misaligned addresses.
  // Verify and read a copy in that case.
  std::shared_ptr<const std::vector<uint64_t>> owned;
  std::span<const uint8_t> buf = input;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the address is only tested for alignment
  const bool misaligned = reinterpret_cast<std::uintptr_t>(input.data()) % alignof(uint64_t) != 0;
  if (misaligned) {
    auto copy = std::make_shared<std::vector<uint64_t>>((input.size() + sizeof(uint64_t) - 1) / sizeof(uint64_t));
    std::memcpy(copy->data(), input.data(), input.size());
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): byte view of the aligned copy
    buf = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(copy->data()), input.size());
    owned = std::move(copy);
  }
  {
    flatbuffers::Verifier verifier(buf.data(), buf.size());
    const bool has_id = has_identifier(buf, true);
    if (verifier.VerifySizePrefixedBuffer<ovt::fb::MetricsReport>(has_id ? ovt::fb::MetricsReportIdentifier()
                                                                         : nullptr)) {
      return R::ok(VerifiedReport{buf, true, owned});
    }
  }
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  const bool has_id = has_identifier(buf, false);
  if (verifier.VerifyBuffer<ovt::fb::MetricsReport>(has_id ? ovt::fb::MetricsReportIdentifier() : nullptr)) {
    return R::ok(VerifiedReport{buf, false, owned});
  }
  return R::error(OVT_E_CORRUPT, "metrics export: the bytes are not a MetricsReport FlatBuffer");
}

std::vector<uint8_t> fb_document(const VerifiedReport& report, int zstd_level) {
  std::vector<uint8_t> out = report.prefixed();
  if (zstd_level == 0) {
    return out;
  }
  cache::Compressor compressor;
  return compressor.compress(out, zstd_level);
}

Result<std::vector<uint8_t>> read_fb_document(std::span<const uint8_t> file, size_t max_bytes) {
  using R = Result<std::vector<uint8_t>>;
  constexpr std::array<uint8_t, 4> kZstdMagic{0x28, 0xB5, 0x2F, 0xFD};  // RFC 8878 §3.1.1, little-endian
  std::vector<uint8_t> inflated;
  std::span<const uint8_t> bytes = file;
  if (file.size() >= kZstdMagic.size() && std::equal(kZstdMagic.begin(), kZstdMagic.end(), file.begin())) {
    try {
      inflated = cache::decompress(file, max_bytes);
    } catch (const cache::CacheError& ex) {
      return R::error(OVT_E_CORRUPT, std::string(".ovtm: zstd frame rejected: ") + ex.what());
    }
    bytes = inflated;
  }
  const Result<VerifiedReport> report = verify_report(bytes);
  if (!report) {
    return R::error(OVT_E_CORRUPT, ".ovtm: " + report.message());
  }
  return R::ok(report.value().prefixed());
}

}  // namespace ovt::metrics::exporter

extern "C" {

OVT_API ovt_status ovt_metrics_export_fb(const void* report_fb, size_t report_size, int zstd_level,
                                         ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (report_fb == nullptr || out == nullptr || zstd_level < 0 || zstd_level > ovt::metrics::exporter::kZstdMaxLevel) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  return ovt::api::guarded("metrics", [&]() -> ovt_status {
    const std::span<const uint8_t> buf(static_cast<const uint8_t*>(report_fb), report_size);
    const auto report = ovt::metrics::exporter::verify_report(buf);
    if (!report) {
      ovt::api::set_last_error("API-0003", report.message(), "chapter 9 §9.9.3");
      return report.status();
    }
    // A zstd failure throws CacheError, which guarded() records with its own status (API-0004).
    const std::vector<uint8_t> bytes = ovt::metrics::exporter::fb_document(report.value(), zstd_level);
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  });
}

}  // extern "C"
