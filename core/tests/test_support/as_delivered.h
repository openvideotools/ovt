// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// A raw plugin record as the analysis host delivers it (#1796, #1812). Chapter 7 §7.5.3 A6 rewrites the top level
// of every FrameAnalysis into the canonical form of chapter 6 §6.9 V-032 and copies the nested buffers (Block.ext,
// FrameInfo.ref_state, FrameAnalysis.filter_params) as the plugin wrote them. A unit test that validates the
// plugin's own output therefore sees a V-032 finding for the top level that no user ever sees. as_delivered()
// applies the host's half of the contract and nothing more, so every nested finding still surfaces.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace ovt::test {

/// @p raw, a finished FrameAnalysis buffer, with its top level in canonical form (object API UnPack + Pack, which
/// copies every `[ubyte]` nested buffer byte for byte) and the `OVTA` identifier. What `ovt analyze` would show.
std::vector<std::uint8_t> as_delivered(std::span<const std::uint8_t> raw);

}  // namespace ovt::test
