// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt index` (chapter 12 §12.2.4, WI-1.505): builds the StreamIndex of one track through ovt/index.h, or reads it
// from the on-disk cache (chapter 06 §6.7), and prints it, a summary, the GOP list, the reference graph or the
// §6.9 validation findings.

#ifndef OVT_CLI_CMD_INDEX_H
#define OVT_CLI_CMD_INDEX_H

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

// The bound variables of the `index` subcommand.
struct IndexArgs {
  CLI::App* app = nullptr;
  CLI::Option* with_units_opt = nullptr;  // given or not: the default depends on the format
  std::string file;
  int track = -1;  // -1 = first video track (FR-GEN-005)
  bool rebuild = false;
  bool summary = false;
  bool with_units = false;
  bool with_headers = false;
  bool gop = false;
  bool refgraph = false;
  bool validate = false;
};

// Adds `index` to cli.app().
void add_index_command(Cli& cli, IndexArgs& args);

struct IndexOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the envelope for json/fb; the caller prints them on stderr otherwise
  std::optional<UsageIssue> usage;
  bool write_failed = false;
};

// Where `ovt index` reports progress (--progress, §12.1.2).
struct IndexStderr {
  std::FILE* err = stderr;
  bool tty = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] IndexOutcome run_index(const IndexArgs& args, const Globals& g, std::FILE* out, IndexStderr err);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_INDEX_H
