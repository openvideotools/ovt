// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt index` (chapter 12 §12.2.4, WI-1.505): builds the StreamIndex of one track through ovt/index.h, or reads it
// from the on-disk cache (chapter 06 §6.7), and prints it, a summary, the GOP list, the reference graph or the
// §6.9 validation findings.

#ifndef OVT_CLI_CMD_INDEX_H
#define OVT_CLI_CMD_INDEX_H

#include <CLI/CLI.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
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

// An index obtained for a file: from the cache or freshly built (`ovt index` and `ovt frames`, §12.2.5).
struct LoadedIndex {
  std::vector<std::uint8_t> bytes;     // a cached StreamIndex (identifier "OVTI"); empty for a fresh build
  std::span<const std::uint8_t> view;  // the StreamIndex: `bytes` or the open stream's own buffer (fresh build, #2072)
  std::shared_ptr<void> owner;         // keeps that stream open as long as `view` is used
  bool cache_hit = false;
  std::uint64_t file_size = 0;
  double index_ms = 0;
};

// Opens `file`, reads the default-track index from the cache or builds it (`track` < 0 = first video track; an
// explicit track always builds), storing a fresh one. On false `o.code` and `o.diagnostics` say why; a cancelled
// build keeps its partial index in `out` with `o.code` = Cancelled and returns true. `out.bytes` holds the index,
// unless `keep_stream` is set (#2072: `ovt index` only): then a fresh build leaves it in the open stream and `out.view`
// (valid while `out.owner` lives) is the only way to read it. Every other caller keeps the copy in `out.bytes`.
[[nodiscard]] bool load_index(const std::string& file, int track, bool rebuild, const Globals& g, IndexStderr err,
                              LoadedIndex& out, IndexOutcome& o, bool keep_stream = false);

// Runs the parsed subcommand, writing its result to `out`.
[[nodiscard]] IndexOutcome run_index(const IndexArgs& args, const Globals& g, std::FILE* out, IndexStderr err);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_INDEX_H
