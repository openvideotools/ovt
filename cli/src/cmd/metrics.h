// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt metrics` (chapter 12 §12.2.9, WI-3.530): the flags of §12.2.9 mapped onto one MetricsJobSpec per
// --distorted path (§12.3.13; one ovt_MetricsJob scores one distorted stream, #1621), the exit-9 partial semantics
// across them, the text / json / fb / csv renderings and --fail-below. --maps, --csv, the path templates and the
// normalisation shorthands follow in part d; -f vmaf-json / --vmaf-json in part b (WI-3.310a).

#ifndef OVT_CLI_CMD_METRICS_H
#define OVT_CLI_CMD_METRICS_H

#include <CLI/CLI.hpp>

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

// The bound variables of the `metrics` subcommand; the §12.2.9 alias spellings write into the same fields.
struct MetricsArgs {
  CLI::App* app = nullptr;
  std::string reference;
  std::string reference_raw;
  std::vector<std::string> distorted;
  std::string distorted_raw;
  std::string raw_format;            // §12.1.5 --raw-format: both sides unless --reference-raw/--distorted-raw
  std::vector<std::string> metrics;  // -m (repeatable, comma lists accepted) and --metrics a,b,c
  std::vector<std::string> models;   // --model spec; --vmaf-model <name> adds version=<name>
  std::string normalize;             // JSON text or @file.json
  std::string align = "auto";        // auto | N | none (--no-align, --offset write here)
  bool no_align = false;
  std::optional<int> offset;
  std::string pool = "mean,harmonic_mean,min";
  std::string vmaf_json;
  std::vector<std::string> fail_below;  // metric=value
  int subsample = 1;
  bool quick = false;
  std::vector<std::string> opts;  // <id>.<key>=<json>
  std::string group_by;
  std::string frames;
  int max_frames = 0;
  bool list = false;
};

// Adds `metrics` to cli.app().
void add_metrics_command(Cli& cli, MetricsArgs& args);

struct MetricsOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the envelope for json/fb; the caller prints them for text/csv
  std::optional<UsageIssue> usage;      // exit 2 found before any job ran
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] MetricsOutcome run_metrics(const MetricsArgs& args, const Globals& g, std::FILE* out);

// One --fail-below spec, `<metric>[.<output>]=<value>`; nullopt when malformed.
struct FailBelow {
  std::string metric;
  std::string output;  // empty = the metric's first output
  double value = 0.0;
};
[[nodiscard]] std::optional<FailBelow> parse_fail_below(std::string_view spec);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_METRICS_H
