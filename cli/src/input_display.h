// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// How an input read from stdin is named in output (WI-1.516): see input_spool.h.

#ifndef OVT_CLI_INPUT_DISPLAY_H
#define OVT_CLI_INPUT_DISPLAY_H

#include <string>
#include <string_view>

namespace ovt::cli {

// `text` with the spool path of this run replaced by `-` (identity when nothing was spooled).
[[nodiscard]] std::string display_input(std::string_view text);

}  // namespace ovt::cli

#endif  // OVT_CLI_INPUT_DISPLAY_H
