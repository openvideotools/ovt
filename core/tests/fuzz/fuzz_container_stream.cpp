// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the container-backed ovt_Stream (WI-1.131, chapter 14 §14.7.1): bytes -> ovt_container_open() of an
// ISOBMFF file -> ovt_stream_open() -> ovt_stream_build_index(), which walks the track's SampleTable sample by sample
// and splits every sample with split_units (§8.7.4). The low two bits of the first byte pick the track (-1, 0, 1, 2);
// the rest is the file. Inputs the sniffer does not take for ISOBMFF are dropped, so the libavformat path (fuzzed by
// demuxer_open) stays out. A stream that opens must build with OVT_OK, pass ovt::model::validate_stream_index, and
// ovt_stream_unit_bytes() must return every unit's file span as stored, except that an AV1 OBU stored without obu_size
// comes back re-framed with obu_has_size_field = 1 and a leb128 obu_size (its documented contract). A crash, a
// sanitizer report, another status or a mismatch is a finding.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

// The module objects are linked without ovt_buffer_free(); a caller-owned buffer is a new[] array.
using Owned = std::unique_ptr<const uint8_t[]>;  // NOLINT(*-avoid-c-arrays)

// The bytes ovt_stream_unit_bytes() must return for a unit stored as `stored` (AV1 §5.3.1 / §4.10.5 leb128).
std::vector<uint8_t> expected_raw(bool av1, std::span<const uint8_t> stored) {
  std::vector<uint8_t> out(stored.begin(), stored.end());
  if (!av1 || stored.empty() || (stored[0] & 0x02U) != 0) {
    return out;
  }
  const std::size_t header_len = (stored[0] & 0x04U) != 0 ? 2U : 1U;
  if (stored.size() < header_len) {
    return out;  // unit_bytes refuses it with OVT_E_CORRUPT, which check_units reports
  }
  out.assign(stored.begin(), stored.begin() + static_cast<std::ptrdiff_t>(header_len));
  out[0] = static_cast<uint8_t>(out[0] | 0x02U);
  for (uint64_t v = stored.size() - header_len;; v >>= 7U) {
    const auto byte = static_cast<uint8_t>(v & 0x7fU);
    if (v < 0x80U) {
      out.push_back(byte);
      break;
    }
    out.push_back(static_cast<uint8_t>(byte | 0x80U));
  }
  out.insert(out.end(), stored.begin() + static_cast<std::ptrdiff_t>(header_len), stored.end());
  return out;
}

void check_units(ovt_Stream* stream, const ovt::fb::StreamIndex& index, std::span<const uint8_t> file) {
  if (index.units() == nullptr) {
    return;
  }
  const bool av1 = index.codec() == ovt::fb::Codec::AV1;
  for (const ovt::fb::Unit* u : *index.units()) {
    ovt_Buffer raw{nullptr, 0};
    if (ovt_stream_unit_bytes(stream, u->index(), &raw, nullptr) != OVT_OK) {
      std::abort();
    }
    const Owned owned(raw.data);
    const ovt::fb::ByteSpan* span = u->file_span();
    if (span->offset() > file.size() || span->length() > file.size() - span->offset()) {
      std::abort();
    }
    const std::vector<uint8_t> want = expected_raw(av1, file.subspan(span->offset(), span->length()));
    if (raw.size != want.size() || (raw.size != 0 && std::memcmp(raw.data, want.data(), raw.size) != 0)) {
      std::abort();
    }
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const int track = static_cast<int>(data[0] & 3U) - 1;
  const std::span<const uint8_t> bytes(data + 1, size - 1);
  ovt_File file;
  file.file = std::make_unique<ovt::io::MemoryFile>(bytes, std::string("f.mp4"));
  ovt_Container* container = nullptr;
  if (ovt_container_open(&file, &container) != OVT_OK) {
    return 0;
  }
  ovt_Stream* stream = nullptr;
  if (std::string_view(ovt_container_format(container)) == "isobmff" &&
      ovt_stream_open(container, track, &stream) == OVT_OK) {
    ovt_Buffer out{nullptr, 0};
    if (ovt_stream_build_index(stream, nullptr, &out) != OVT_OK) {
      std::abort();
    }
    const Owned owned(out.data);
    if (!ovt::model::validate_stream_index({out.data, out.size}).empty()) {
      std::abort();
    }
    check_units(stream, *flatbuffers::GetRoot<ovt::fb::StreamIndex>(out.data), bytes);
    ovt_stream_close(stream);
  }
  ovt_container_close(container);
  return 0;
}
