// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `-` as an input path (chapter 12 §12.1.5, FR-CLI-012, FR-CLI-106, WI-1.516): the one place that turns standard
// input into a file the commands can open by path.
//
// Every subcommand binds its positional input to an option named `file`. run() calls prepare_stdin_input() once
// after the command line is parsed: when a parsed subcommand's `file` is `-`, stdin is copied to a private
// temporary file under `<cache-dir>/spool` and the option is rewritten to that path, so a command (and one added
// later) needs no code of its own. Three consequences:
//   * the spool file is mode 0600, and is removed when the StdinSpool goes out of scope (success, error,
//     cancellation) and by the second-signal handler (a hard stop);
//   * Globals::no_cache is forced on, so no cache entry is created under the temporary path;
//   * display_input() maps the spool path back to `-` in the envelope input path and in diagnostics.

#ifndef OVT_CLI_INPUT_SPOOL_H
#define OVT_CLI_INPUT_SPOOL_H

#include <optional>
#include <string>

#include "app.h"
#include "input_display.h"

namespace ovt::cli {

// Owns the spool file of one run. Not copyable; the destructor removes the file.
class StdinSpool {
 public:
  StdinSpool() = default;
  StdinSpool(const StdinSpool&) = delete;
  StdinSpool& operator=(const StdinSpool&) = delete;
  StdinSpool(StdinSpool&&) = delete;
  StdinSpool& operator=(StdinSpool&&) = delete;
  ~StdinSpool();

  [[nodiscard]] const std::string& path() const noexcept { return path_; }

 private:
  friend std::optional<int> prepare_stdin_input(Cli&, Globals&, Context&, StdinSpool&);
  void adopt(std::string path);
  void release() noexcept;
  std::string path_;
};

// Spools stdin when a parsed subcommand's `file` is `-`. Returns nullopt to continue, or the exit code after the
// error has been printed: CLI-0007 (exit 2) when `-` is given twice or stdin is a terminal or directory, CLI-0004
// (exit 3) when the spool file cannot be created or written (full disk), exit 7 when interrupted.
[[nodiscard]] std::optional<int> prepare_stdin_input(Cli& cli, Globals& g, Context& ctx, StdinSpool& spool);

// Async-signal-safe: unlinks the spool file of this run, if any (the second-signal handler's last act).
void unlink_spool_signal_safe() noexcept;

}  // namespace ovt::cli

#endif  // OVT_CLI_INPUT_SPOOL_H
