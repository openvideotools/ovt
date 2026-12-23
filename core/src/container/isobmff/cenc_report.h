// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The report parts of EncryptionInfo that sit on top of the per-sample map (chapter 08 §8.10, WI-4.212): the
// `pssh` payload summaries and the key-rotation summary. Internal header (not installed).

#ifndef OVT_CONTAINER_ISOBMFF_CENC_REPORT_H
#define OVT_CONTAINER_ISOBMFF_CENC_REPORT_H

#include <cstdint>
#include <span>
#include <vector>

#include "ovt_container_generated.h"

namespace ovt::container::isobmff {

// Sets `info.summary` from the system id and the `Data` bytes of a `pssh` box (`info.system_id`, `info.system_name`
// and `info.kids` are already filled): the Widevine and PlayReady payload decoders' one-line texts (see
// `pssh_data_summary`); for any other system the system name (or the SystemID when it has none) and, for a v1 box,
// ` key_ids=[<uuid>,...]`. Never throws.
void fill_pssh_summary(fb::PsshInfoT& info, std::span<const uint8_t> data);

// SPEC-ASSUMPTION(#1309): key_rotation() is internal; the WI's step 3 output (CLI/JSON) waits for a schema field in a
// follow-up work item.
//
// One run of consecutive samples that share a KID.
struct KeyRun {
  std::vector<uint8_t> kid;  // empty for a run of unprotected samples
  uint64_t first_sample = 0;
  uint64_t last_sample = 0;  // inclusive
};

// The key-rotation summary of the samples of `info` (the requested range): maximal runs of consecutive entries with
// the same KID in sample order, unprotected samples as runs with an empty KID. More than one run with a KID, or a KID
// different from `info.default_kid`, means the track rotates keys. Deterministic.
[[nodiscard]] std::vector<KeyRun> key_rotation(const fb::EncryptionInfoT& info);

}  // namespace ovt::container::isobmff

#endif  // OVT_CONTAINER_ISOBMFF_CENC_REPORT_H
