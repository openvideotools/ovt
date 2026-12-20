// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt doctor` (chapter 12 §12.2.16, WI-4.544): the environment report for bug reports and first-run checks. The
// result is the DoctorReport of chapter 06 §6.3 (build, plugins, hardware decoders, GPU and displays, CPU features,
// OVT_* variables, cache). Every probe is wrapped: a failing or crashing one is a diagnostic, never a failure of the
// command (exit 0), unless --strict.

#ifndef OVT_CLI_CMD_DOCTOR_H
#define OVT_CLI_CMD_DOCTOR_H

#include <CLI/CLI.hpp>

#include <cstdio>
#include <string>
#include <vector>

#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
class Cli;
struct Globals;
}  // namespace ovt::cli

namespace ovt::cli::cmd {

// The bound variables of the `doctor` subcommand.
struct DoctorArgs {
  CLI::App* app = nullptr;
  bool no_gpu = false;           // --no-gpu: skip the Vulkan / display probe (gpu_json = "{}")
  bool gpu_probe_child = false;  // internal: print the GPU probe JSON only (see run_probe_isolated)
  bool strict = false;           // --strict: exit 1 when a probe failed
  std::string decode_test;       // --decode-test <path>
};

// Adds `doctor` to cli.app().
void add_doctor_command(Cli& cli, DoctorArgs& args);

struct DoctorOutcome {
  ExitCode code = ExitCode::Ok;
  std::vector<Diagnostic> diagnostics;
  bool write_failed = false;
};

[[nodiscard]] DoctorOutcome run_doctor(const DoctorArgs& args, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_DOCTOR_H
