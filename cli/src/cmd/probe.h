// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt probe` (chapter 12 §12.2.2, WI-1.503): the container box tree with every decoded field, plus the derived views
// of chapter 08 on request.

#ifndef OVT_CLI_CMD_PROBE_H
#define OVT_CLI_CMD_PROBE_H

#include <CLI/CLI.hpp>

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cmd/cache.h"  // UsageIssue
#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
class Cli;
struct Globals;
}  // namespace ovt::cli

namespace ovt::cli::cmd {

// The bound variables of the `probe` subcommand.
struct ProbeArgs {
  CLI::App* app = nullptr;
  std::string file;
  std::string expand = "all";
  bool boxes = false;
  bool tree = false;  // alias of --boxes --expand all
  std::optional<std::uint64_t> offset;
  bool tracks = false;
  CLI::Option* samples_opt = nullptr;
  std::string samples;  // empty with samples_opt given = all
  bool fragments = false;
  bool hdr = false;
  bool edits = false;
  bool enc = false;
  bool brands = false;
  std::string bitrate;
  bool demux_check = false;
  bool validate = false;
  std::string validate_level = "standard";
  std::optional<int> track;  // the track of the per-track views (default: the first video track)
  std::string bytes;         // OFFSET:LEN
  bool list_diagnostics = false;
};

// One comma-separated part of a §12.1.5 selector (`N`, `A-B`, `A-`, `A-B/S`, `rap`, `every:N`, `all`).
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

// Adds `probe` to cli.app().
void add_probe_command(Cli& cli, ProbeArgs& args);

// Checks the flag combination before any output is opened (exit 2 when set).
[[nodiscard]] std::optional<UsageIssue> check_probe_args(const ProbeArgs& args, const Globals& g);

struct ProbeOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // also shown on stderr by the caller for text and csv output
  std::optional<UsageIssue> usage;      // exit 2 found only after opening the file (an --offset with no box)
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`; warnings that are not diagnostics (the > 100k rows note of
// --samples) go to `err` unless quiet.
[[nodiscard]] ProbeOutcome run_probe(const ProbeArgs& args, const Globals& g, std::FILE* out, std::FILE* err);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_PROBE_H
