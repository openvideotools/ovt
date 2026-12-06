// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The sample-layout rows of the validation driver (chapter 08 §8.4.1 step 6, §8.5; WI-1.224b): CNT-2016 (two samples
// of the file overlap, within or across tracks) and CNT-2017 (a sample outside every top-level `mdat` payload). They
// need the expanded sample tables of all tracks at once, so they run here and not in the box decoders (#784).

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "container/diagnostics.h"
#include "container/isobmff/sample_table.h"
#include "container/isobmff/validate.h"

namespace ovt::container::isobmff {
namespace {

using fb::BoxNodeT;

// Both rules list this many findings per file, then one summary line (the cap of CNT-2007, §8.4.1 step 6).
constexpr uint64_t kMaxListed = kMaxListedOutOfFile;
// Samples collected over all tracks. A longer file is checked over its first samples only: sorting is O(n log n) and a
// 24-byte record per sample must stay bounded for hostile input (the fuzz build lowers it, as kMaxSamples).
#ifdef OVT_ENABLE_FUZZ
constexpr uint64_t kMaxLayoutSamples = 1'000'000;
#else
constexpr uint64_t kMaxLayoutSamples = 8'000'000;
#endif

struct Span {
  uint64_t begin = 0;
  uint64_t end = 0;
  uint32_t track = 0;  // ordinal of the trak
  uint64_t sample = 0;
};

struct Payload {
  uint64_t begin = 0;
  uint64_t end = 0;
};

const BoxNodeT* child(const BoxNodeT& n, std::string_view fourcc) {
  const auto it = std::ranges::find_if(n.children, [&](const auto& c) { return c && c->fourcc == fourcc; });
  return it == n.children.end() ? nullptr : it->get();
}

// §8.4.1 step 6: QuickTime reference movies and tracks whose `dref` names an external file (`url `/`urn ` without the
// self-contained flag) hold samples that are not in this file's `mdat`.
bool has_external_data(const BoxNodeT& trak) {
  const BoxNodeT* mdia = child(trak, "mdia");
  const BoxNodeT* minf = mdia != nullptr ? child(*mdia, "minf") : nullptr;
  const BoxNodeT* dinf = minf != nullptr ? child(*minf, "dinf") : nullptr;
  const BoxNodeT* dref = dinf != nullptr ? child(*dinf, "dref") : nullptr;
  if (dref == nullptr) {
    return false;
  }
  return std::ranges::any_of(dref->children, [](const auto& e) {
    return e && (e->fourcc == "url " || e->fourcc == "urn " || e->fourcc == "alis") && e->flags >= 0 &&
           (e->flags & 1) == 0;
  });
}

std::string where(const Span& s) {
  return "sample " + std::to_string(s.sample) + " of track " + std::to_string(s.track);
}

}  // namespace

size_t check_sample_layout(const io::RandomAccessFile& file, BoxNodes& top_level, ValidationLevel level,
                           jobs::Cancel& cancel) {
  if (level == ValidationLevel::Quick) {
    return 0;  // §8.5: Quick is the structural pass; the layout rules need the expanded sample tables
  }
  const auto moov =
      std::ranges::find_if(top_level, [](const auto& b) { return b && b->fourcc == "moov" && b->file_span; });
  if (moov == top_level.end() || child(**moov, "rmra") != nullptr) {
    return 0;
  }
  std::vector<Payload> payloads;
  for (const auto& b : top_level) {
    if (b && b->fourcc == "mdat" && b->file_span) {
      const uint64_t begin = b->file_span->offset() + b->header_length;
      payloads.push_back({begin, b->file_span->offset() + b->file_span->length()});
    }
  }
  std::ranges::sort(payloads, {}, &Payload::begin);

  std::vector<Span> spans;
  std::vector<BoxNodeT*> traks;
  uint32_t ordinal = 0;
  for (size_t i = 0; const fb::BoxNodeT* trak = find_trak(top_level, i); ++i) {
    traks.push_back(const_cast<BoxNodeT*>(trak));  // findings are appended to the trak; the table is read-only
    const auto table = expand_sample_table(file, *trak, cancel);
    const bool external = has_external_data(*trak);
    for (uint64_t s = 0; s < table->count && s < table->offset.size() && s < table->size.size(); ++s) {
      if (external || table->size[s] == 0 || spans.size() >= kMaxLayoutSamples) {
        continue;
      }
      spans.push_back({table->offset[s], table->offset[s] + table->size[s], ordinal, s});
    }
    ++ordinal;
  }

  size_t added = 0;
  // CNT-2017: the first sample byte or the last one is outside the payload of the `mdat` that holds the first byte.
  uint64_t outside = 0;
  for (const Span& s : spans) {
    const auto it = std::ranges::upper_bound(payloads, s.begin, {}, &Payload::begin);
    const bool inside = it != payloads.begin() && s.end <= std::prev(it)->end;
    if (inside) {
      continue;
    }
    if (++outside <= kMaxListed) {
      added += add_finding(*traks[s.track], DiagCode::CNT_2017, where(s) + " is outside every mdat payload") ? 1U : 0U;
    }
  }
  if (outside > kMaxListed) {
    added += add_finding(*traks[0], DiagCode::CNT_2017,
                         std::to_string(outside) + " samples outside every mdat payload in all")
                 ? 1U
                 : 0U;
  }

  // CNT-2016: sorted by start, a sample that begins before the furthest end seen so far overlaps an earlier one.
  std::ranges::sort(spans, [](const Span& a, const Span& b) {
    return a.begin != b.begin ? a.begin < b.begin : (a.track != b.track ? a.track < b.track : a.sample < b.sample);
  });
  uint64_t overlaps = 0;
  const Span* reach = nullptr;
  for (const Span& s : spans) {
    if (reach != nullptr && s.begin < reach->end) {
      if (++overlaps <= kMaxListed) {
        added += add_finding(*traks[s.track], DiagCode::CNT_2016,
                             where(s) + " overlaps " + where(*reach) + " at offset " + std::to_string(s.begin))
                     ? 1U
                     : 0U;
      }
    }
    if (reach == nullptr || s.end > reach->end) {
      reach = &s;
    }
  }
  if (overlaps > kMaxListed) {
    added +=
        add_finding(*traks[0], DiagCode::CNT_2016, std::to_string(overlaps) + " overlapping samples in all") ? 1U : 0U;
  }
  return added;
}

}  // namespace ovt::container::isobmff
