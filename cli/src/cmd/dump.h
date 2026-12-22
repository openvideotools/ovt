// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt dump` / `ovt decode` (chapter 12 §12.2.6, WI-1.507): decoded pictures of the playback path (`--stage recon`)
// written as Y4M or headerless planar YUV, with per-frame and sequence MD5 and the DumpManifest result.

#ifndef OVT_CLI_CMD_DUMP_H
#define OVT_CLI_CMD_DUMP_H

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

// The bound variables of the `dump` subcommand.
struct DumpArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;  // -1 = first video track
  std::vector<std::string> stages;
  std::string plugin;
  std::string container = "y4m";
  bool raw = false;  // --raw = --container yuv
  bool y4m = false;  // --y4m = --container y4m
  std::string bitdepth = "native";
  std::string order = "display";
  bool display_order = false;
  bool crop = true;
  bool md5 = false;
  std::string md5_file;
  bool hw = false;
  bool sw = false;
  std::string plane = "all";
  std::vector<std::string> frames;
  int seek = -1;
  std::vector<std::string> diff;  // --diff <A> <B> (WI-1.507b, cmd/dump_diff.h)
};

// Adds `dump` (alias `decode`) to cli.app().
void add_dump_command(Cli& cli, DumpArgs& args);

// Where the pictures and the manifest go (§12.2.6 "Output"): with `-o <file>` the pictures go to the file and the
// manifest to `out`; with an explicit `-o -` the pictures go to `out` and the manifest to `err` as one JSON line;
// without `-o` only --md5 has something to write, to `out`.
struct DumpStreams {
  std::FILE* out = stdout;
  std::FILE* err = stderr;
  bool output_given = false;
  bool stdout_tty = false;
  bool stderr_tty = false;
};

struct DumpOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the manifest envelope for json/fb; the caller prints them otherwise
  bool diagnostics_written = false;     // true when the envelope carrying them was written
  std::optional<UsageIssue> usage;
  bool write_failed = false;
  std::string failed_path;  // the file a write failed on (CLI-0004)
};

[[nodiscard]] DumpOutcome run_dump(const DumpArgs& args, const Globals& g, const DumpStreams& io);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_DUMP_H
