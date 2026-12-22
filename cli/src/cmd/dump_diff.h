// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt dump --diff <A> <B>` (chapter 12 §12.2.6, WI-1.507b): the structural FlatBuffers diff of two stored records
// through ovt_fb_structural_diff (ovt/syntax.h, §12.3.8). No input stream is opened; `-o` is the report.
#ifndef OVT_CLI_CMD_DUMP_DIFF_H
#define OVT_CLI_CMD_DUMP_DIFF_H

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "cmd/cache.h"  // UsageIssue
#include "cmd/dump.h"
#include "exit_codes.h"
#include "output/envelope.h"

namespace ovt::cli {
struct Globals;
}  // namespace ovt::cli

namespace ovt::cli::cmd {

// A record loaded for the diff: a finished, not size-prefixed FlatBuffer and its root table ("ovt.fb.FrameAnalysis").
struct DiffRecord {
  std::string root_type;
  std::vector<std::uint8_t> fb;
};

// Why a file gave no record: exit 3 (cannot be read), 4 (not a recognised record) or the status of the JSON import.
struct DiffLoadError {
  ExitCode code = ExitCode::Unsupported;
  std::string why;
};

// Loads one `--diff` operand (#1199 item 3): a JSON export (one record, or a CLI envelope whose result is one record),
// optionally zstd-compressed; an `fb` stream with exactly one result record; or a bare record, size-prefixed or
// plain, whose file identifier names its root type (OVTA, OVTI, OVTC, OVTR).
[[nodiscard]] std::optional<DiffLoadError> load_diff_record(const std::string& path, DiffRecord& out);

// CLI-0006 for the flags that cannot go with --diff (§12.2.6, #1199 item 2); nullopt when the command line is fine.
[[nodiscard]] std::optional<UsageIssue> check_diff_usage(const DumpArgs& args, const Globals& g);

struct DiffOutcome {
  ExitCode code = ExitCode::Ok;         // 0 identical, 8 different, else the failure
  std::vector<Diagnostic> diagnostics;  // printed by the caller (the json envelope carries them too)
  bool diagnostics_written = false;
  bool write_failed = false;
};

// Writes the report to `out`: `text` one `path: a != b` line per difference, `json` the envelope whose result is
// {root_type, differences:[{path, a, b}]}.
[[nodiscard]] DiffOutcome run_dump_diff(const DumpArgs& args, const Globals& g, std::FILE* out);

}  // namespace ovt::cli::cmd

#endif  // OVT_CLI_CMD_DUMP_DIFF_H
