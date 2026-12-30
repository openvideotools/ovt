// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt analyze` (chapter 12 §12.2.8): block-level FrameAnalysis export over the analysis path (ovt/analysis.h,
// ADR-009). WI-2.521a: the frame selectors, --order, --plugin, --fields and the --no-* switches, streamed
// fb/json/csv/mv-csv output and the text summary. WI-2.521b: --format yuview/aom-inspect and --validate (also on a
// stored input). WI-2.521d: --verify-with <id>, the oracle plugin's analysis handle and the ovt_verify_* handle of
// ovt/analysis.h, whose VER-* Diagnostics join the emitted records (exit 8 on any mismatch). WI-2.521c: --planes
// <stages> and --planes-dir (output/planes_dir.h).

#ifndef OVT_CLI_CMD_ANALYZE_H
#define OVT_CLI_CMD_ANALYZE_H

#include <CLI/CLI.hpp>

#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "cmd/cache.h"  // UsageIssue
#include "exit_codes.h"
#include "output/envelope.h"
#include "ovt/analysis.h"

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
  bool include_parts = false;             // --blocks/--mvs/--symbols/--ext: accepted no-ops (§12.2.0 alias table)
  std::string csv_rows;                   // --csv-rows cell|mv; empty = not given (cell)
  std::vector<std::string> yuview_types;  // --yuview-types <list>, comma lists, repeatable; empty = all types
  std::string yuview_poc_column;          // --yuview-poc-column display_index|poc; empty = not given
  bool validate = false;                  // --validate
  std::string verify_with;      // --verify-with <id>: the oracle plugin of chapter 07 §7.6.4 verify mode (WI-2.521d)
  std::string planes = "none";  // --planes <stages>: comma list of PlaneStage names, or none (WI-2.521c)
  std::string planes_dir;       // --planes-dir <dir>; empty = <output>.planes/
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

struct AnalysisDeleter {
  void operator()(ovt_Analysis* a) const noexcept { ovt_analysis_close(a); }
};

// Opens the analysis handle on --plugin (or the codec's default), or fills `o` with the failure (exit 6 for a plugin
// that is not loaded or serves another codec, CLI-0008) and answers null. Shared with `ovt dump` (WI-2.521c).
[[nodiscard]] std::unique_ptr<ovt_Analysis, AnalysisDeleter> open_primary(const std::string& plugin, ovt_Stream* stream,
                                                                          AnalyzeOutcome& o);

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] AnalyzeOutcome run_analyze(const AnalyzeArgs& args, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_ANALYZE_H
