// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "input_spool.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "output/envelope.h"

namespace ovt::cli {

// SPEC-ASSUMPTION(#1369): stdin is always copied to a spool file, whether or not it is seekable (FR-CLI-012 says "when
// the input is not seekable"; one path keeps the behaviour the same for pipes and `< file`), under `<cache-dir>/spool`
// for every format (FR-CLI-106 names that directory for ISOBMFF; the format is not known before the copy). The spec
// sets no size limit, so none is applied: a full disk is CLI-0004, exit 3. A spool file left by SIGKILL is not
// collected. SPEC-ASSUMPTION(#1369): `--raw-format` is not wired into any subcommand yet, so headerless YUV from stdin
// is not covered by this item.

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kPathMax = 4096;
constexpr std::size_t kChunk = 1U << 20U;

// The path the second-signal handler unlinks (async-signal-safe: a fixed buffer, no allocation).
std::array<char, kPathMax> g_unlink_path{};
std::string g_alias;  // the spool path of this run; read by display_input()

void report_diag(const Context& ctx, std::string_view code, const std::string& message) {
  const std::string line = fmt::format("error: {} {}\n", code, message);
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), ctx.err));
}

int usage_error(const Context& ctx, const std::string& command, const std::string& message) {
  const std::string line = fmt::format("error: CLI-0007 {}. See '{} --help'.\n", message, command);
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), ctx.err));
  return static_cast<int>(ExitCode::Usage);
}

constexpr std::string_view kStdinRule = "stdin ('-') may be used for one input only and must be a regular file or pipe";

// The `file` options of the parsed subcommands, depth first.
void collect_file_options(CLI::App& app, std::vector<CLI::Option*>& out) {
  for (CLI::App* sub : app.get_subcommands(nullptr)) {
    if (CLI::Option* o = sub->get_option_no_throw("file"); o != nullptr && o->count() > 0) {
      out.push_back(o);
    }
    collect_file_options(*sub, out);
  }
}

// Number of positional values equal to `-` over the parsed subcommands (CLI-0007 when more than one).
std::size_t count_dash(CLI::App& app) {
  std::size_t n = 0;
  for (CLI::App* sub : app.get_subcommands(nullptr)) {
    for (const CLI::Option* o : sub->get_options()) {
      if (o->get_positional()) {
        n += static_cast<std::size_t>(std::count(o->results().begin(), o->results().end(), std::string("-")));
      }
    }
    n += count_dash(*sub);
  }
  return n;
}

std::string innermost_name(CLI::App& app) {
  std::string name = "ovt";
  const CLI::App* sub = &app;
  while (!sub->get_subcommands(nullptr).empty()) {
    sub = sub->get_subcommands(nullptr).front();
    name += " " + sub->get_name();
  }
  return name;
}

}  // namespace

StdinSpool::~StdinSpool() {
  release();
}

void StdinSpool::adopt(std::string path) {
  path_ = std::move(path);
  g_alias = path_;
  std::snprintf(g_unlink_path.data(), g_unlink_path.size(), "%s", path_.c_str());
}

void StdinSpool::release() noexcept {
  if (!path_.empty()) {
    static_cast<void>(::unlink(path_.c_str()));
    path_.clear();
  }
  g_unlink_path[0] = '\0';
  g_alias.clear();
}

void unlink_spool_signal_safe() noexcept {
  if (g_unlink_path[0] != '\0') {
    static_cast<void>(::unlink(g_unlink_path.data()));
  }
}

std::string display_input(std::string_view text) {
  std::string out(text);
  if (g_alias.empty()) {
    return out;
  }
  for (std::size_t pos = out.find(g_alias); pos != std::string::npos; pos = out.find(g_alias, pos + 1)) {
    out.replace(pos, g_alias.size(), "-");
  }
  return out;
}

namespace {

// The directory of the spool files: <cache-dir>/spool, else the system temporary directory.
fs::path spool_directory(const Globals& g) {
  std::error_code ec;
  if (!g.cache_dir.empty()) {
    const fs::path dir = fs::path(g.cache_dir) / "spool";
    if (fs::is_directory(dir, ec)) {
      return dir;
    }
    if (fs::create_directories(dir, ec) || fs::is_directory(dir, ec)) {
      fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
      return dir;
    }
  }
  return fs::temp_directory_path(ec);
}

}  // namespace

std::optional<int> prepare_stdin_input(Cli& cli, Globals& g, Context& ctx, StdinSpool& spool) {
  std::vector<CLI::Option*> files;
  collect_file_options(cli.app(), files);
  std::vector<CLI::Option*> dashes;
  for (CLI::Option* o : files) {
    if (o->results().size() == 1 && o->results().front() == "-") {
      dashes.push_back(o);
    }
  }
  if (dashes.empty()) {
    return std::nullopt;
  }
  const std::string command = innermost_name(cli.app());
  if (count_dash(cli.app()) > 1) {
    return usage_error(ctx, command, std::string(kStdinRule));
  }
  const int in_fd = ::fileno(ctx.in);
  struct stat st{};
  if (ctx.stdin_tty || in_fd < 0 || ::fstat(in_fd, &st) != 0 || S_ISDIR(st.st_mode)) {
    return usage_error(ctx, command, std::string(kStdinRule));
  }

  const fs::path dir = spool_directory(g);
  std::string templ = (dir / "stdin-XXXXXX").string();
  const int out_fd = ::mkstemp(templ.data());  // mode 0600
  if (out_fd < 0) {
    report_diag(ctx, "CLI-0004",
                fmt::format("cannot create a spool file for stdin in '{}': {}", dir.string(), std::strerror(errno)));
    return static_cast<int>(ExitCode::Io);
  }
  spool.adopt(templ);

  std::vector<char> buf(kChunk);
  std::optional<int> failure;
  while (!failure) {
    const ssize_t n = ::read(in_fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        if (cancel_requested()) {
          failure = static_cast<int>(ExitCode::Cancelled);
        }
        continue;
      }
      report_diag(ctx, "CLI-0004", fmt::format("cannot read stdin: {}", std::strerror(errno)));
      failure = static_cast<int>(ExitCode::Io);
      break;
    }
    if (n == 0) {
      break;
    }
    for (std::size_t off = 0; off < static_cast<std::size_t>(n);) {
      const ssize_t w = ::write(out_fd, buf.data() + off, static_cast<std::size_t>(n) - off);
      if (w < 0) {
        if (errno == EINTR) {
          continue;
        }
        report_diag(ctx, "CLI-0004", fmt::format("cannot spool stdin to '{}': {}", dir.string(), std::strerror(errno)));
        failure = static_cast<int>(ExitCode::Io);
        break;
      }
      off += static_cast<std::size_t>(w);
    }
    if (!failure && cancel_requested()) {
      failure = static_cast<int>(ExitCode::Cancelled);
    }
  }
  if (::close(out_fd) != 0 && !failure) {
    report_diag(ctx, "CLI-0004", fmt::format("cannot spool stdin to '{}': {}", dir.string(), std::strerror(errno)));
    failure = static_cast<int>(ExitCode::Io);
  }
  if (failure) {
    spool.release();
    return failure;
  }

  for (CLI::Option* o : dashes) {
    o->clear();
    o->add_result(spool.path());
    o->run_callback();
  }
  g.no_cache = true;  // the temporary path must not become a cache key
  return std::nullopt;
}

}  // namespace ovt::cli
