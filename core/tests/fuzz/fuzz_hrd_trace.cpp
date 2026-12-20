// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the HRD buffer model (chapter 7 §7.4.8; chapter 14 §14.7.1; WI-4.112): bytes ->
// ovt_container_open() -> ovt_stream_open() -> ovt_stream_build_index() -> ovt_index_hrd_trace(). The first input
// byte picks the file name whose extension is the sniffer's hint (low two bits, as fuzz_stream_api: 0 = "f.obu",
// 1 = "f.ivf", 2 = "f.h264", 3 = "f.h265"), bit 2 selects the VCL HRD, bits 3-4 are sched_sel_idx and bit 5 sets the
// initial removal delay override; the rest is the file. Whatever the bytes are, a built stream must give OVT_OK or
// OVT_E_UNSUPPORTED, an OVT_OK buffer must verify as an HrdTrace with one point per modelled access unit and
// consistent counts, and a second call must give the same bytes. A crash, a sanitizer report, another status or a
// verifier failure is a finding.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <string>

#include <flatbuffers/flatbuffers.h>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/hrd.h"
#include "ovt/index.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

void check_trace(const ovt_Buffer& buf) {
  flatbuffers::Verifier verifier(buf.data, buf.size);
  if (!verifier.VerifyBuffer<ovt::fb::HrdTrace>(nullptr)) {
    std::abort();
  }
  const ovt::fb::HrdTrace& t = *flatbuffers::GetRoot<ovt::fb::HrdTrace>(buf.data);
  uint32_t overflows = 0;
  uint32_t underflows = 0;
  if (t.frame() != nullptr) {
    uint64_t prev_af = 0;
    for (const ovt::fb::HrdPoint* p : *t.frame()) {
      overflows += p->overflow() ? 1U : 0U;
      underflows += p->underflow() ? 1U : 0U;
      // Arrival never runs backwards (items 2 and 3 of §7.4.8).
      if (p->init_arrival_time_90k() < prev_af || p->final_arrival_time_90k() < p->init_arrival_time_90k()) {
        std::abort();
      }
      prev_af = p->final_arrival_time_90k();
    }
  }
  if (overflows != t.overflow_count() || underflows != t.underflow_count() || t.bit_rate_bps() == 0 ||
      (t.conformance_type() != 1 && t.conformance_type() != 2) || (t.conformance_type() == 2) != t.nal_hrd()) {
    std::abort();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  static constexpr std::array<const char*, 4> kNames = {"f.obu", "f.ivf", "f.h264", "f.h265"};
  const std::span<const uint8_t> bytes(data + 1, size - 1);
  ovt_File file;
  file.file = std::make_unique<ovt::io::MemoryFile>(bytes, std::string(kNames.at(data[0] & 3U)));
  ovt_Container* container = nullptr;
  if (ovt_container_open(&file, &container) != OVT_OK) {
    return 0;
  }
  ovt_Stream* stream = nullptr;
  if (ovt_stream_open(container, 0, &stream) == OVT_OK) {
    ovt_Buffer index{nullptr, 0};
    if (ovt_stream_build_index(stream, nullptr, &index) != OVT_OK) {
      std::abort();
    }
    // The module objects are linked without ovt_buffer_free(); a caller-owned buffer is a new[] array.
    const std::unique_ptr<const uint8_t[]> owned_index(index.data);  // NOLINT(*-avoid-c-arrays)
    ovt_HrdOptions opts{};
    opts.struct_size = sizeof(ovt_HrdOptions);
    opts.nal_hrd = (data[0] & 4U) != 0 ? 0 : 1;
    opts.sched_sel_idx = static_cast<int>((data[0] >> 3U) & 3U);
    opts.initial_removal_delay_override = (data[0] & 32U) != 0 ? 9000 : -1;
    ovt_Buffer a{nullptr, 0};
    ovt_Buffer b{nullptr, 0};
    const ovt_status sa = ovt_index_hrd_trace(stream, &opts, &a);
    const ovt_status sb = ovt_index_hrd_trace(stream, &opts, &b);
    const std::unique_ptr<const uint8_t[]> owned_a(a.data);  // NOLINT(*-avoid-c-arrays)
    const std::unique_ptr<const uint8_t[]> owned_b(b.data);  // NOLINT(*-avoid-c-arrays)
    if (sa != sb || (sa != OVT_OK && sa != OVT_E_UNSUPPORTED)) {
      std::abort();
    }
    if (sa == OVT_OK) {
      if (a.size == 0 || a.size != b.size || std::memcmp(a.data, b.data, a.size) != 0) {
        std::abort();
      }
      check_trace(a);
    } else if (a.data != nullptr || a.size != 0) {
      std::abort();
    }
  }
  ovt_stream_close(stream);
  ovt_container_close(container);
  return 0;
}
