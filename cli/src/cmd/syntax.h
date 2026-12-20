// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt syntax` and its alias `ovt units` (chapter 12 §12.2.3, WI-1.504): the unit list, the SyntaxNode trees with
// bit spans, the hex view and the trace text of §12.2.3.1.

#ifndef OVT_CLI_CMD_SYNTAX_H
#define OVT_CLI_CMD_SYNTAX_H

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

struct SyntaxArgs {
  CLI::App* app = nullptr;    // `syntax`
  CLI::App* units = nullptr;  // `units`, the alias of `syntax --list`
  std::string file;
  int track = -1;  // -1 = first video track
  std::string order = "display";
  std::vector<long long> unit;
  std::vector<long long> frame;
  std::vector<std::string> type;
  bool list = false;
  int depth = -1;  // -1 = unlimited
  bool hex = false;
  bool trace = false;
  bool sei = false;
  bool parameter_sets = false;
  bool diagnostics_only = false;
  std::string filter;
  std::string fields;
  bool all_units = false;
};

void add_syntax_command(Cli& cli, SyntaxArgs& args);

struct SyntaxOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;
  std::optional<UsageIssue> usage;
  bool write_failed = false;
};

// Runs `syntax` (or `units` when `as_units`). `g.format` is the effective format: --trace has already forced text
// unless --format was given.
[[nodiscard]] SyntaxOutcome run_syntax(const SyntaxArgs& args, bool as_units, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_SYNTAX_H
