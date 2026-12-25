// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt plugins` (chapter 12 §12.2.14, WI-2.520): the registered analysis decoders and metric plugins, the search
// path, and `--check`.

#ifndef OVT_CLI_CMD_PLUGINS_H
#define OVT_CLI_CMD_PLUGINS_H

#include <CLI/CLI.hpp>

#include <cstdio>
#include <vector>

#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
class Cli;
class JsonWriter;
struct Globals;
}  // namespace ovt::cli

namespace ovt::fb {
struct PluginListT;
}  // namespace ovt::fb

namespace ovt::cli::cmd {

// The bound variables of the `plugins` subcommand.
struct PluginsArgs {
  CLI::App* app = nullptr;
  bool analysis = false;  // --analysis: analysis decoders only
  bool metrics = false;   // --metrics: metric plugins only
  bool decoders = false;  // --decoders: playback decoders only
  bool verbose = false;   // --verbose: notes, grid_fields, plane_stages, path and SHA-256
  bool check = false;     // --check: load every file of the search path; exit 6 when one fails
};

// Adds `plugins` to cli.app().
void add_plugins_command(Cli& cli, PluginsArgs& args);

struct PluginsOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;  // also shown on stderr by the caller for text output
  bool write_failed = false;
};

// Runs the parsed subcommand, writing its result to `out`. Applies the --plugin-dir / OVT_PLUGIN_PATH resolution
// of `g` to the plugin host first (apply_plugin_search_path).
[[nodiscard]] PluginsOutcome run_plugins(const PluginsArgs& args, const Globals& g, std::FILE* out);

// Writes `list` as the JSON object of a PluginList (`plugins`, `search_paths`; the non-verbose form), for `ovt doctor`.
void write_plugin_list_json(JsonWriter& w, const fb::PluginListT& list);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_PLUGINS_H
