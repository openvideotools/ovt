// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the `.ovtm` reader (chapter 9 §9.9.3; WI-3.316b; chapter 14 §14.1.2 item 3): an untrusted file,
// zstd-compressed or plain, must be refused with OVT_E_CORRUPT or come back as a verified size-prefixed
// MetricsReport that verifies again and round-trips through fb_document() unchanged. The inflate bound is kept
// small so a frame that claims a huge size is refused rather than allocated.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

#include "metrics/export/export.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  constexpr size_t kMaxInflate = size_t{16} << 20U;  // 16 MiB
  const std::span<const uint8_t> file(data, size);
  const auto doc = ovt::metrics::exporter::read_fb_document(file, kMaxInflate);
  if (!doc) {
    if (doc.status() != OVT_E_CORRUPT) {
      std::abort();
    }
    return 0;
  }
  const auto again = ovt::metrics::exporter::verify_report(doc.value());
  if (!again || !again.value().size_prefixed) {
    std::abort();
  }
  if (ovt::metrics::exporter::fb_document(again.value(), 0) != doc.value()) {
    std::abort();
  }
  return 0;
}
