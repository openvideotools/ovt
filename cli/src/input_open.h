// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// How a subcommand opens the container of its input (chapter 12 §12.1.5, FR-CLI-012, WI-1.516b): the input-selection
// options `--input-format`, `--raw-format` and `--raw-candidates` are added to every subcommand that has a `file`
// positional (Cli::Cli(), so a command added later gets them), and open_container() is the one call that honours them.
// A command that reads its input calls open_container() where it would call ovt_container_open().
//
//   neither option                      ovt_container_open() (sniffing)
//   --input-format <f>                  ovt_container_open_format(f)
//   --raw-format <g> or --raw-candidates  ovt_container_open_format("raw", g or NULL): the sidecar and heuristics of
//                                       chapter 08 §8.6.6 when no geometry is given

#ifndef OVT_CLI_INPUT_OPEN_H
#define OVT_CLI_INPUT_OPEN_H

#include <string>

#include <CLI/CLI.hpp>

#include "output/envelope.h"
#include "ovt/container.h"
#include "ovt/io.h"

namespace ovt::cli {

struct InputOptions {
  std::string input_format;  // "" = sniff
  std::string raw_format;    // "WxH:pix_fmt[:fps_num/fps_den]"; "" = none
  bool raw_candidates = false;
};

// The options of the current run (one run per process; Cli::Cli() resets them).
[[nodiscard]] InputOptions& input_options() noexcept;

// Adds the three options to `app` (and its subcommands) wherever there is a `file` option.
void add_input_options(CLI::App& app);

// ovt_container_open() or ovt_container_open_format() according to input_options().
[[nodiscard]] ovt_status open_container(ovt_File* file, ovt_Container** out);

// The Diagnostic behind a failed open_container(): CNT-RAW-0002 (the candidate geometries of §8.6.6) when the raw
// format is undetermined, else nullopt. Call it right after the failure, on the same thread.
[[nodiscard]] std::optional<Diagnostic> raw_open_diagnostic();

// The Diagnostic behind a failed open_container() that the core reports as the last error and that leaves the exit
// code as it is: CNT-OBU-0001 (a raw OBU stream without obu_has_size_field, §8.6.4 step 1), else nullopt. Call it right
// after the failure, on the same thread (#1484).
[[nodiscard]] std::optional<Diagnostic> format_open_diagnostic();

}  // namespace ovt::cli

#endif  // OVT_CLI_INPUT_OPEN_H
