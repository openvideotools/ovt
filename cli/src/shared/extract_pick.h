// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The unit picking that `ovt extract --frames/--raps --no-min-cvs` (chapter 12 §12.2.7) and Studio's Extract dialog
// (WI-2.492b, #1936) share: internal to the GPL-3.0 `ovt_cli_shared` library.

#ifndef OVT_CLI_SHARED_EXTRACT_PICK_H
#define OVT_CLI_SHARED_EXTRACT_PICK_H

#include <cstdint>
#include <set>
#include <vector>

#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

// `--no-min-cvs`: marks (pick[u] = 1) the frame's own units except those in `sei`; with `raps` it adds the parameter
// sets they depend on (the last of each (type, id) before the picture's first VCL unit, AV1: the last sequence
// header, as core/src/index/min_cvs.cpp does). `pick` has one entry per unit of the index.
void pick_own_units(bool raps, const ovt::fb::StreamIndex& idx, const ovt::fb::FrameInfo& frame,
                    const std::set<std::uint32_t>& sei, std::vector<char>& pick);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_SHARED_EXTRACT_PICK_H
