// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Key-rotation summary of an EncryptionInfo (chapter 08 §8.4.4 rule 7, WI-4.212b, #1309). Key rotation is not a
// table field: `ovt probe --enc` and the Container panel derive the KID runs from the `samples[]` the FlatBuffer
// already carries, through this one Qt-free helper, so the derivation is implemented once.
// C++ helper header (D22): semi-public, no ABI promise, never included from a C header; no export-map entry.

#ifndef OVT_CXX_MODEL_KEY_ROTATION_HPP
#define OVT_CXX_MODEL_KEY_ROTATION_HPP

#include <cstdint>
#include <span>
#include <vector>

#include "ovt_container_generated.h"

namespace ovt::model {

/// One maximal run of consecutive samples that share a KID.
struct KeyRun {
  std::vector<std::uint8_t> kid;  ///< 16 bytes; empty for a run of unprotected samples
  std::uint64_t first_sample = 0;
  std::uint64_t last_sample = 0;  ///< inclusive
};

/// The key-rotation summary of `info.samples` (the requested range, complete when the caller asked for all samples):
/// the maximal runs of consecutive entries with the same KID in sample order, unprotected samples as runs with an
/// empty KID. A gap in `sample_index` ends a run. Deterministic; never throws on a verified buffer.
[[nodiscard]] std::vector<KeyRun> key_rotation(const fb::EncryptionInfo& info);

/// True when the track rotates keys (§8.4.4 rule 7): `runs` (the result of key_rotation(info)) has more than one
/// entry, or one entry whose KID differs from `info.default_kid`. No runs: false.
[[nodiscard]] bool rotates_keys(const fb::EncryptionInfo& info, std::span<const KeyRun> runs);

}  // namespace ovt::model

#endif  // OVT_CXX_MODEL_KEY_ROTATION_HPP
