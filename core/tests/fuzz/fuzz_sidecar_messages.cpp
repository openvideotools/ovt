// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the sidecar protocol's untrusted-input parsers (chapter 9 §9.7.1, chapter 14 §14.7.1, WI-4.304a):
// the child's stdout through LineReader (a 256-byte cap here, so overflow is reachable) and parse_message(), and the
// whole input as a *.ovt-sidecar.json manifest. A line either parses into a JSON object or fails with
// OVT_E_CORRUPT; a manifest either parses with a valid id and exec or fails with OVT_E_INVALID_ARG.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "metrics/sidecar/sidecar_host.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  namespace sc = ovt::metrics::sidecar;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the fuzzer hands out raw bytes
  const std::string_view text(reinterpret_cast<const char*>(data), size);

  constexpr size_t kCap = 256;
  sc::LineReader reader(kCap);
  // Feed in two pieces so that a line split across reads is exercised.
  reader.feed(text.substr(0, size / 2));
  reader.feed(text.substr(size / 2));
  while (auto line = reader.next()) {
    if (line->size() > kCap) {
      std::abort();
    }
    const auto msg = sc::parse_message(*line);
    if (msg ? !msg.value().is_object() : msg.status() != OVT_E_CORRUPT) {
      std::abort();
    }
    if (msg && sc::to_line(msg.value()).find('\n') + 1 != sc::to_line(msg.value()).size()) {
      std::abort();  // a message always serialises to exactly one line
    }
  }
  if (reader.partial().size() > kCap) {
    std::abort();
  }

  const auto m = sc::parse_manifest(text);
  if (!m) {
    if (m.status() != OVT_E_INVALID_ARG) {
      std::abort();
    }
  } else if (m.value().id.empty() || m.value().id.size() > 32 || m.value().exec.empty() ||
             !(m.value().frame_timeout_s > 0.0) || !(m.value().handshake_timeout_s > 0.0)) {
    std::abort();
  }
  return 0;
}
