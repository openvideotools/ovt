// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt analyze` (chapter 12 §12.2.8, WI-2.521a): block-level FrameAnalysis export over the analysis path
// (ovt/analysis.h, ADR-009). Part a of the #1289 split: the frame selectors, --order, --plugin, --fields and the
// --no-* switches, streamed fb/json/csv/mv-csv output and the text summary. --format yuview/aom-inspect and
// --validate are WI-2.521b, --planes WI-2.521c and --verify-with WI-2.521d; until those parts land their flags are
// unknown options (CLI-0001) and the two formats exit 4 with one Error CLI-0012.

#ifndef OVT_CLI_CMD_ANALYZE_H
#define OVT_CLI_CMD_ANALYZE_H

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

// The bound variables of the `analyze` subcommand.
struct AnalyzeArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;                   // -1 = first video track
  std::vector<int> frame;           // --frame <n>, repeatable
  std::vector<std::string> range;   // --range <sel> (alias --frames), repeatable
  bool all = false;                 // --all
  std::string order = "display";    // --order display|decode (alias --include-hidden = decode)
  bool include_hidden = false;      // --include-hidden
  std::string plugin;               // --plugin <id>; empty = the codec's default
  std::vector<std::string> fields;  // --fields <list> (alias --grid), comma lists, repeatable
  bool no_blocks = false;
  bool no_mvs = false;
  bool no_symbols = false;
  bool no_ext = false;
  bool include_parts = false;  // --blocks/--mvs/--symbols/--ext: accepted no-ops (§12.2.0 alias table)
  std::string csv_rows;        // --csv-rows cell|mv; empty = not given (cell)
};

// Adds `analyze` to cli.app().
void add_analyze_command(Cli& cli, AnalyzeArgs& args);

struct AnalyzeOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // printed by the caller unless diagnostics_written
  bool diagnostics_written = false;     // true when the json envelope carrying them was written
  std::optional<UsageIssue> usage;
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] AnalyzeOutcome run_analyze(const AnalyzeArgs& args, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_ANALYZE_H
