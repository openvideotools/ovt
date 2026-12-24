// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The ISOBMFF validation driver (chapter 08 §8.5, WI-1.224a): the structural CNT-1011..CNT-1013 rules that need the
// whole box tree. CNT-1014 and CNT-1015 are raised by the hand decoders when they see the payload; the driver does not
// repeat them. The cross-track sample-layout rules (CNT-2016, CNT-2017) are check_sample_layout() below (WI-1.224b).

#ifndef OVT_CONTAINER_ISOBMFF_VALIDATE_H
#define OVT_CONTAINER_ISOBMFF_VALIDATE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "container/diagnostics.h"
#include "container/isobmff/box_walk.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"

namespace ovt::container::isobmff {

// `quick` runs the structural rules only (§8.5 groups 0 and 1). `standard` adds every rule that needs no sample reads.
// `deep` also reads sample bytes (the brand rows of brands.h, CNT-7004/7008/7009).
enum class ValidationLevel : uint8_t { Quick, Standard, Deep };

// Required, duplicate and wrong-parent box rules over `top_level` (the file-order top-level boxes of a walk). Findings
// are appended to the diagnostics of the box they describe (a missing child goes to its parent, with the span of the
// parent's header). Idempotent: a finding already on the node, with the same code and message, is not added again.
// A subtree with a walk error (CNT-0102..CNT-0110, CNT-0111) is not checked for missing boxes: its children are cut
// short, so a missing box there is a consequence, not a finding. Above `quick` it also runs the per-track header rules
// on each `tkhd` (WI-1.224e): CNT-1033 (tkhd/mdhd durations), CNT-1034 (presentation size against the sample entry)
// and CNT-1035 (no track_in_movie for a video/audio track), and CNT-1004 on every FullBox whose flags set a bit its
// registry row does not define. Returns the number of diagnostics added.
// Appends the registry diagnostic `code` with `message` to `n` (span: its header). False, and nothing added, when the
// node already holds the same code with the same message.
bool add_finding(fb::BoxNodeT& n, DiagCode code, std::string message);

size_t validate(BoxNodes& top_level, ValidationLevel level);

// The SampleTable of the trak at a 0-based ordinal (file order, as find_trak()), fragment part included; nullptr when
// there is none. The reader passes its cached tables (lazy.cpp).
using SampleTableSource = std::function<std::shared_ptr<const fb::SampleTableT>(size_t ordinal)>;

// The sample-layout rows (§8.4.1 step 6, WI-1.224b, WI-1.224d): CNT-2016 (two samples of the file overlap, within or
// across tracks; first 16 listed, then a count) and CNT-2017 (a moov sample outside every top-level `mdat` payload; a
// fragment sample there is CNT-4021 of the fragment timeline). They read the sample table of every `trak` of the first
// `moov` with its fragment part, from `tables` or, when empty, expanded here (build_fragments + append_fragment_samples
// when the file has moofs), so they run at Standard and Deep (Quick returns 0). At most kMaxLayoutSamples samples are
// collected. A file with a `rmra` reference movie is skipped, and so is a track whose `dref` names an external file.
// Findings go to the `trak` of the sample. Throws ovt::Cancelled when `cancel` is requested and io::IoError on a failed
// read. Returns the number of diagnostics added.
size_t check_sample_layout(const io::RandomAccessFile& file, BoxNodes& top_level, ValidationLevel level,
                           jobs::Cancel& cancel, const SampleTableSource& tables = {});

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_VALIDATE_H
