// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt frames` (chapter 12 §12.2.5, WI-1.506): the per-frame table of the StreamIndex as csv/text, or the
// FrameInfo records as json/fb. Reads the index from the cache or builds it (the load_index() of `ovt index`).

#ifndef OVT_CLI_CMD_FRAMES_H
#define OVT_CLI_CMD_FRAMES_H

#include <CLI/CLI.hpp>

#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "cmd/cache.h"  // UsageIssue
#include "cmd/index.h"
#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
class Cli;
struct Globals;
}  // namespace ovt::cli

namespace ovt::cli::cmd {

// The bound variables of the `frames` subcommand.
struct FramesArgs {
  CLI::App* app = nullptr;
  std::string file;
  int track = -1;  // -1 = first video track (FR-GEN-005)
  std::vector<std::string> frames;
  std::string order = "display";
  std::string columns;  // comma list; empty = all
  bool stats = false;
  bool refs = false;
};

// Adds `frames` to cli.app().
void add_frames_command(Cli& cli, FramesArgs& args);

struct FramesOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // in the envelope for json/fb; the caller prints them on stderr otherwise
  std::optional<UsageIssue> usage;
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] FramesOutcome run_frames(const FramesArgs& args, const Globals& g, std::FILE* out, IndexStderr err);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_FRAMES_H
