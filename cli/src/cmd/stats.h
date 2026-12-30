// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt stats` (chapter 12 §12.2.20, WI-2.524b): block statistics and coding-tool usage over a frame range, from the
// FrameAnalysis records of an analysis plugin, aggregated and written by the core statistics writer the Studio
// Statistics panel also uses (core/src/analysis/stats_csv.h, WI-2.524a), so the two CSV files are byte-identical.

#ifndef OVT_CLI_CMD_STATS_H
#define OVT_CLI_CMD_STATS_H

#include <CLI/CLI.hpp>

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

// The bound variables of the `stats` subcommand.
struct StatsArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;  // -1 = first video track (FR-GEN-005)
  std::vector<std::string> frames;
  std::string order = "display";
  std::string plugin;  // empty = the codec's default plugin
  std::string by = "all";
  bool toolset = false;
};

// Adds `stats` to cli.app().
void add_stats_command(Cli& cli, StatsArgs& args);

struct StatsOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the envelope for json; the caller prints them on stderr otherwise
  std::optional<UsageIssue> usage;
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] StatsOutcome run_stats(const StatsArgs& args, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_STATS_H
