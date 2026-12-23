// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the moov SampleTable expansion (chapter 08 §8.4.1 and §8.9.4, WI-1.218, WI-1.238). The whole input is
// the file, read through an in-memory RandomAccessFile and walked once; expand_sample_table() then runs on every `trak`
// (capped, so one input stays fast). The sample-table boxes are the ones fuzz_isobmff_tree reaches only through valid
// outer boxes: here the mutator also gets the cheap path (stts/stsc/stsz/stco/ctts/stss counts and offsets).
// Invariants, each an abort when violated: no exception escapes (the Cancel is never requested, and the file is in
// memory); the count stays within kMaxSamples (1 M in the fuzz build); every per-sample column has `count` entries; the
// serialised table verifies, and expanding the same trak again gives byte-identical bytes; a slice of the table
// verifies and has the clamped count of §8.4.1 (a range past the end is empty, not an error); the diagnostics carry a
// code.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "container/isobmff/sample_table.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace {

namespace iso = ovt::container::isobmff;

constexpr size_t kMaxTracks = 16;

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

void check_shape(const ovt::fb::SampleTableT& t) {
  require(t.count <= iso::kMaxSamples);
  for (const size_t n : {t.dts.size(), t.duration.size(), t.offset.size(), t.size.size(), t.is_sync.size()}) {
    require(n == t.count);
  }
  for (const auto& d : t.diagnostics) {
    require(d != nullptr && !d->code.empty());
  }
}

std::vector<uint8_t> bytes_of(const ovt::fb::SampleTableT& t) {
  const flatbuffers::DetachedBuffer buf = iso::serialise(t);
  flatbuffers::Verifier v(buf.data(), buf.size());
  require(v.VerifyBuffer<ovt::fb::SampleTable>(nullptr));
  return {buf.data(), buf.data() + buf.size()};
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    const ovt::io::MemoryFile file{std::span<const uint8_t>(data, size)};
    auto walked = iso::walk(file);
    for (size_t i = 0; i < kMaxTracks; ++i) {
      const ovt::fb::BoxNodeT* trak = iso::find_trak(walked.top_level, i);
      if (trak == nullptr) {
        break;
      }
      const auto table = iso::expand_sample_table(file, *trak, ovt::jobs::Cancel::never());
      require(table != nullptr);
      check_shape(*table);
      const std::vector<uint8_t> first = bytes_of(*table);
      require(first == bytes_of(*iso::expand_sample_table(file, *trak, ovt::jobs::Cancel::never())));
      // Slices: the whole table, the middle, a range that runs past the end and one that starts beyond it.
      const uint64_t n = table->count;
      for (const auto& [from, count] :
           {std::pair<uint64_t, uint64_t>{0, 0}, {n / 2, 3}, {n > 0 ? n - 1 : 0, 100}, {n + 7, 1}}) {
        const auto slice = iso::slice_sample_table(*table, from, count);
        require(slice != nullptr);
        check_shape(*slice);
        const uint64_t start = std::min(from, n);
        const uint64_t want = count == 0 ? n - start : std::min(count, n - start);
        require(slice->count == want);
        static_cast<void>(bytes_of(*slice));
      }
    }
  } catch (...) {
    std::abort();
  }
  return 0;
}
