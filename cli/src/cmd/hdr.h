// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt hdr` (chapter 12 §12.2.11, WI-3.532): the HDR / colour report. Declared metadata from the container and the
// bitstream (ovt_container_hdr_metadata), measured light levels per frame (ovt_hdr_measure over a software decode),
// per-frame HDR10+ / Dolby Vision RPU presence records and the declared-versus-measured verdict (VQ-HDR-0002).

#ifndef OVT_CLI_CMD_HDR_H
#define OVT_CLI_CMD_HDR_H

#include <CLI/CLI.hpp>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "cmd/cache.h"  // UsageIssue
#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
class Cli;
struct Globals;
}  // namespace ovt::cli

namespace ovt::cli::cmd {

// The bound variables of the `hdr` subcommand.
struct HdrArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;  // §12.1.5: the first video track
  bool metadata = false;
  bool measure = false;
  double threshold = 1000.0;
  bool dynamic = false;
  bool compare_declared = false;
  std::vector<std::string> frames;  // §12.1.5 selectors, unioned; empty = all
};

// Adds `hdr` to cli.app().
void add_hdr_command(Cli& cli, HdrArgs& args);

struct HdrOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the envelope for json/fb; the caller prints them for text/csv
  std::optional<UsageIssue> usage;      // exit 2 found after parsing (flag combinations, selectors)
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] HdrOutcome run_hdr(const HdrArgs& args, const Globals& g, std::FILE* out);

// --compare-declared (§12.2.11; chapter 09 §9.11.4 VQ-HDR-0002): one Warning per quantity whose CTA-861.3 sequence
// value measured from the decoded pictures exceeds the declared one by more than 5 %; a declared 0 (absent) is never
// compared. Exposed for the unit test of the rule.
[[nodiscard]] std::vector<Diagnostic> compare_declared(std::uint16_t declared_max_cll, std::uint16_t declared_max_fall,
                                                       float measured_max_cll, float measured_max_fall);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_HDR_H
