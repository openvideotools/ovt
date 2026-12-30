// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The §12.1.5 selector grammar (`N`, `A-B`, `A-`, `A-B/S`, `rap`, `every:N`, `all`), shared by the `ovt` subcommands
// and by Studio's Extract dialog (WI-2.492b, #1936): internal to the GPL-3.0 `ovt_cli_shared` library.

#ifndef OVT_CLI_SHARED_SELECTOR_H
#define OVT_CLI_SHARED_SELECTOR_H

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace ovt::cli::cmd {

// One comma-separated part of a §12.1.5 selector.
struct SelectorPart {
  enum class Kind : std::uint8_t { All, Rap, Every, Range } kind = Kind::All;
  std::uint64_t first = 0;
  std::uint64_t last = UINT64_MAX;
  std::uint64_t step = 1;
};
// nullopt when `s` does not parse.
[[nodiscard]] std::optional<std::vector<SelectorPart>> parse_selector(std::string_view s);
// Whether index `i` is selected; `sync` = the item is a RAP / sync sample.
[[nodiscard]] bool selected(const std::vector<SelectorPart>& parts, std::uint64_t i, bool sync);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_SHARED_SELECTOR_H
