// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The sample-layout rows of the validation driver (chapter 08 §8.4.1 step 6, §8.5; WI-1.224b): CNT-2016 (two samples
// of the file overlap, within or across tracks) and CNT-2017 (a sample outside every top-level `mdat` payload). They
// need the expanded sample tables of all tracks at once, so they run here and not in the box decoders (#784).

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "container/diagnostics.h"
#include "container/isobmff/fragments.h"
#include "container/isobmff/sample_table.h"
#include "container/isobmff/tracks.h"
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
  bool fragment = false;  // a trun sample: CNT-4021 of §8.4.3 owns its containment, not CNT-2017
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

// offset + size, saturating at 2^64 - 1: a hostile table may hold offsets near the top of the range.
uint64_t saturating_end(uint64_t offset, uint64_t size) {
  return size > UINT64_MAX - offset ? UINT64_MAX : offset + size;
}

std::vector<Payload> mdat_payloads(const BoxNodes& top_level) {
  std::vector<Payload> payloads;
  for (const auto& b : top_level) {
    if (b && b->fourcc == "mdat" && b->file_span) {
      payloads.push_back({saturating_end(b->file_span->offset(), b->header_length),
                          saturating_end(b->file_span->offset(), b->file_span->length())});
    }
  }
  std::ranges::sort(payloads, {}, &Payload::begin);
  return payloads;
}

// The SampleTable of the trak at `ordinal` with its fragment part (§8.4.1 step 6 covers both), built here when the
// caller has no cached one: the moov expansion, then build_fragments + append_fragment_samples when the file has moofs.
std::shared_ptr<const fb::SampleTableT> full_table(const io::RandomAccessFile& file, const BoxNodes& top_level,
                                                   const fb::BoxNodeT& trak, size_t ordinal,
                                                   const std::vector<std::unique_ptr<fb::TrackInfoT>>& tracks,
                                                   jobs::Cancel& cancel) {
  std::shared_ptr<fb::SampleTableT> table = expand_sample_table(file, trak, cancel);
  const bool moofs = std::ranges::any_of(top_level, [](const auto& b) { return b && b->fourcc == "moof"; });
  if (moofs && ordinal < tracks.size() && tracks[ordinal]) {
    FragmentBuild build =
        build_fragments(file, top_level, fragment_track_input(file, top_level, *tracks[ordinal], *table), cancel);
    append_fragment_samples(*table, build.timeline, std::move(build.samples));
  }
  return table;
}

// The non-empty samples of every `trak` (ordinal = position in `traks`), moov and fragment part, skipping tracks with
// external data. `tables` gives the reader's cached tables; empty, they are built here.
std::vector<Span> collect_spans(const io::RandomAccessFile& file, const BoxNodes& top_level,
                                std::vector<BoxNodeT*>& traks, const SampleTableSource& tables, jobs::Cancel& cancel) {
  std::vector<Span> spans;
  const auto tracks = tables ? std::vector<std::unique_ptr<fb::TrackInfoT>>{} : build_tracks(file, top_level);
  for (size_t i = 0;; ++i) {
    const fb::BoxNodeT* trak = find_trak(top_level, i);
    if (trak == nullptr) {
      return spans;
    }
    traks.push_back(const_cast<BoxNodeT*>(trak));  // findings are appended to the trak; the table is read-only
    const std::shared_ptr<const fb::SampleTableT> table =
        tables ? tables(i) : full_table(file, top_level, *trak, i, tracks, cancel);
    if (!table || has_external_data(*trak)) {
      continue;
    }
    const uint64_t n = std::min({uint64_t{table->count}, uint64_t{table->offset.size()}, uint64_t{table->size.size()}});
    for (uint64_t s = 0; s < n && spans.size() < kMaxLayoutSamples; ++s) {
      // A moov sample without a chunk (chunk_index 0, fragment_index -1, CNT-2015) has no offset, so no bytes to
      // overlap or misplace. Fragment samples also have chunk_index 0 (§8.4.1) and keep their trun offsets.
      const bool moov_sample = s >= table->fragment_index.size() || table->fragment_index[s] < 0;
      const bool chunkless = moov_sample && s < table->chunk_index.size() && table->chunk_index[s] == 0;
      if (table->size[s] != 0 && !chunkless) {
        spans.push_back({table->offset[s], saturating_end(table->offset[s], table->size[s]), static_cast<uint32_t>(i),
                         s, !moov_sample});
      }
      if ((s & 0xFFFFU) == 0xFFFFU) {
        cancel.throw_if_requested();
      }
    }
  }
}

// Adds a finding and counts it; `count` is the number of findings of this rule so far (listed up to kMaxListed).
size_t list_finding(BoxNodeT& trak, DiagCode code, std::string message, uint64_t& count) {
  return ++count <= kMaxListed && add_finding(trak, code, std::move(message)) ? 1U : 0U;
}

// CNT-2017: a moov sample that is not inside the payload of one top-level `mdat`. A fragment sample outside every
// `mdat` is CNT-4021 of the fragment timeline (§8.4.3 step 2.6), which wins (§8.4.1 step 6).
size_t check_containment(const std::vector<Span>& spans, const std::vector<Payload>& payloads,
                         std::vector<BoxNodeT*>& traks) {
  size_t added = 0;
  uint64_t outside = 0;
  for (const Span& s : spans) {
    if (s.fragment) {
      continue;
    }
    const auto it = std::ranges::upper_bound(payloads, s.begin, {}, &Payload::begin);
    if (it == payloads.begin() || s.end > std::prev(it)->end) {
      added += list_finding(*traks[s.track], DiagCode::CNT_2017, where(s) + " is outside every mdat payload", outside);
    }
  }
  if (outside > kMaxListed) {
    added += add_finding(*traks[0], DiagCode::CNT_2017, std::to_string(outside) + " samples outside every mdat payload")
                 ? 1U
                 : 0U;
  }
  return added;
}

// CNT-2016: sorted by start, a sample that begins before the furthest end seen so far overlaps an earlier one.
size_t check_overlap(std::vector<Span>& spans, std::vector<BoxNodeT*>& traks) {
  std::ranges::sort(spans, [](const Span& a, const Span& b) {
    return a.begin != b.begin ? a.begin < b.begin : (a.track != b.track ? a.track < b.track : a.sample < b.sample);
  });
  size_t added = 0;
  uint64_t overlaps = 0;
  const Span* reach = nullptr;
  for (const Span& s : spans) {
    if (reach != nullptr && s.begin < reach->end) {
      const std::string message = where(s) + " overlaps " + where(*reach) + " at offset " + std::to_string(s.begin);
      added += list_finding(*traks[s.track], DiagCode::CNT_2016, message, overlaps);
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

}  // namespace

size_t check_sample_layout(const io::RandomAccessFile& file, BoxNodes& top_level, ValidationLevel level,
                           jobs::Cancel& cancel, const SampleTableSource& tables) {
  if (level == ValidationLevel::Quick) {
    return 0;  // §8.5: Quick is the structural pass; the layout rules need the expanded sample tables
  }
  const auto moov =
      std::ranges::find_if(top_level, [](const auto& b) { return b && b->fourcc == "moov" && b->file_span; });
  if (moov == top_level.end() || child(**moov, "rmra") != nullptr) {
    return 0;
  }
  std::vector<BoxNodeT*> traks;
  std::vector<Span> spans = collect_spans(file, top_level, traks, tables, cancel);
  return check_containment(spans, mdat_payloads(top_level), traks) + check_overlap(spans, traks);
}

}  // namespace ovt::container::isobmff
