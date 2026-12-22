// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt extract` (chapter 12 §12.2.7, WI-1.508): unit, sample and frame ranges of one track written as a new
// elementary stream (Annex B, Section 5 OBUs or IVF), with the min-CVS decode chain for frames and the
// ExtractManifest result.

#ifndef OVT_CLI_CMD_EXTRACT_H
#define OVT_CLI_CMD_EXTRACT_H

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

// The bound variables of the `extract` subcommand.
struct ExtractArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;  // -1 = first video track (FR-GEN-005)
  std::vector<std::string> units;
  std::vector<std::string> samples;
  std::vector<std::string> frames;
  std::vector<std::string> unit_alias;   // --unit: merged into `units` by run_extract
  std::vector<std::string> frame_alias;  // --frame: merged into `frames` by run_extract
  bool raps = false;
  bool min_cvs = true;
  std::string to;  // "" = the codec's default (annexb for H.26x, obu for AV1)
  bool decode = false;
  bool with_sei = true;
  int temporal_id = -1;  // -1 = no filter
};

// Adds `extract` to cli.app().
void add_extract_command(Cli& cli, ExtractArgs& args);

// Where the stream and the manifest go (§12.2.7 "Output", the routing of `ovt dump`): with `-o <file>` the units go
// to the file and the manifest to `out`; with `-o -`, or no `-o`, the units go to `out` and the manifest to `err` as
// one JSON line.
struct ExtractStreams {
  std::FILE* out = stdout;
  std::FILE* err = stderr;
  bool output_given = false;
  bool stdout_tty = false;
  bool stderr_tty = false;
};

struct ExtractOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the manifest envelope for json/fb; the caller prints them otherwise
  bool diagnostics_written = false;     // true when the envelope carrying them was written
  std::optional<UsageIssue> usage;
  bool write_failed = false;
  std::string failed_path;  // the file a write failed on (CLI-0004)
};

[[nodiscard]] ExtractOutcome run_extract(const ExtractArgs& args, const Globals& g, const ExtractStreams& io);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_EXTRACT_H
