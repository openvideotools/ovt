// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "input_spool.h"

#include <sys/stat.h>
#include <unistd.h>

#include <fcntl.h>
#include <sys/file.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "output/envelope.h"

namespace ovt::cli {

// SPEC-ASSUMPTION(#1369, ruled by Reviewer C): stdin is always copied to a spool file, whether or not it is seekable
// (FR-CLI-012 says "when the input is not seekable"; one path keeps pipes and `< file` the same), under
// `<cache-dir>/spool` for every format (FR-CLI-106 names that directory for ISOBMFF; the format is not known before the
// copy). When that directory cannot be created or is not ours (lstat: a real directory, our uid, not group/other
// writable), the system temporary directory is used. There is no size option: the copy stops with CLI-0004 (exit 3)
// before free space drops below min(1 GiB, 5 % of capacity), checked every 64 MiB; a failed write or close is CLI-0004
// too. A file left by a crash is swept by the next run (flock + age, sweep_stale_spool).
// SPEC-ASSUMPTION(#1369): `--raw-format` is not wired into any subcommand yet, so headerless YUV from stdin is not
// covered by this item (WI-1.516b).

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kPathMax = 4096;
constexpr std::size_t kChunk = 1U << 20U;
constexpr std::uintmax_t kCheckEvery = 64ULL << 20U;  // free space is checked every 64 MiB written
constexpr std::uintmax_t kReserveCap = 1ULL << 30U;
constexpr std::chrono::seconds kStaleAfter{600};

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

// The parsed subcommands, outermost first (an explicit stack: no recursion).
std::vector<CLI::App*> parsed_subcommands(CLI::App& app) {
  std::vector<CLI::App*> all;
  std::vector<CLI::App*> pending{&app};
  while (!pending.empty()) {
    CLI::App* cur = pending.back();
    pending.pop_back();
    for (CLI::App* sub : cur->get_subcommands(nullptr)) {
      all.push_back(sub);
      pending.push_back(sub);
    }
  }
  return all;
}

// The `file` options of the parsed subcommands that were given.
void collect_file_options(CLI::App& app, std::vector<CLI::Option*>& out) {
  for (CLI::App* sub : parsed_subcommands(app)) {
    if (CLI::Option* o = sub->get_option_no_throw("file"); o != nullptr && o->count() > 0) {
      out.push_back(o);
    }
  }
}

// Number of positional values equal to `-` over the parsed subcommands (CLI-0007 when more than one).
std::size_t count_dash(CLI::App& app) {
  std::size_t n = 0;
  for (CLI::App* sub : parsed_subcommands(app)) {
    for (const CLI::Option* o : sub->get_options()) {
      if (o->get_positional()) {
        n += static_cast<std::size_t>(std::count(o->results().begin(), o->results().end(), std::string("-")));
      }
    }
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

void StdinSpool::adopt(std::string path, int fd) {
  path_ = std::move(path);
  fd_ = fd;
  g_alias = path_;
  static_cast<void>(std::snprintf(g_unlink_path.data(), g_unlink_path.size(), "%s", path_.c_str()));
}

int StdinSpool::close_checked() {
  const int rc = ::close(fd_);
  const int saved = errno;
  fd_ = -1;
  errno = saved;
  return rc;
}

void StdinSpool::relock() {
  fd_ = ::open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd_ >= 0) {
    static_cast<void>(::flock(fd_, LOCK_EX));
  }
}

void StdinSpool::release() noexcept {
  if (!path_.empty()) {
    static_cast<void>(::unlink(path_.c_str()));
    path_.clear();
  }
  if (fd_ >= 0) {
    static_cast<void>(::close(fd_));  // drops the flock
    fd_ = -1;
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

bool spool_directory_trusted(const fs::path& dir) {
  struct stat st{};
  // lstat: a symlink is never trusted, whatever it points at.
  return ::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() &&
         (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

void sweep_stale_spool(const fs::path& dir, std::chrono::seconds min_age) {
  std::error_code ec;
  const fs::directory_iterator it(dir, ec);
  if (ec) {
    return;
  }
  const auto now = std::time(nullptr);
  for (const auto& entry : it) {
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("stdin-")) {
      continue;
    }
    struct stat before{};
    if (::lstat(entry.path().c_str(), &before) != 0 || !S_ISREG(before.st_mode) || before.st_uid != ::geteuid() ||
        now - before.st_mtime < min_age.count()) {
      continue;
    }
    const int fd = ::open(entry.path().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    struct stat after{};
    // A running ovt holds LOCK_EX on its file; the inode check keeps a file replaced since the lstat.
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::fstat(fd, &after) == 0 && after.st_ino == before.st_ino &&
        after.st_dev == before.st_dev) {
      static_cast<void>(::unlink(entry.path().c_str()));
    }
    static_cast<void>(::close(fd));
  }
}

std::uintmax_t spool_reserve_bytes(std::uintmax_t capacity) noexcept {
  return std::min<std::uintmax_t>(kReserveCap, capacity / 20);
}

namespace {

// The directory of the spool files: <cache-dir>/spool when it is ours, else the system temporary directory.
fs::path spool_directory(const Globals& g, bool& own_dir) {
  std::error_code ec;
  own_dir = false;
  if (!g.cache_dir.empty()) {
    const fs::path dir = fs::path(g.cache_dir) / "spool";
    fs::create_directories(dir.parent_path(), ec);
    // mkdir is a no-op when the entry exists; whatever is there is then judged by lstat, never followed.
    static_cast<void>(::mkdir(dir.c_str(), S_IRWXU));
    if (spool_directory_trusted(dir)) {
      own_dir = true;
      return dir;
    }
  }
  return fs::temp_directory_path(ec);
}

// CLI-0004 text when the next `lookahead` bytes would leave less than the reserve free in `dir`, else empty.
std::string reserve_error(const fs::path& dir, std::uintmax_t lookahead) {
  std::error_code ec;
  const fs::space_info sp = fs::space(dir, ec);
  if (ec) {
    return {};
  }
  const std::uintmax_t reserve = spool_reserve_bytes(sp.capacity);
  if (sp.available >= reserve + lookahead) {
    return {};
  }
  return fmt::format("stdin spool stopped: less than {} MiB free in '{}'; write the input to a file and pass its path",
                     reserve >> 20U, dir.string());
}

}  // namespace

namespace {

std::string errno_text(int e) {
  return std::generic_category().message(e);
}

int io_error(const Context& ctx, const std::string& message) {
  report_diag(ctx, "CLI-0004", message);
  return static_cast<int>(ExitCode::Io);
}

// 0, or the errno of the first failed write.
int write_all(int fd, std::span<const char> data) {
  for (std::size_t off = 0; off < data.size();) {
    const auto rest = data.subspan(off);
    const ssize_t w = ::write(fd, rest.data(), rest.size());
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      return errno;
    }
    off += static_cast<std::size_t>(w);
  }
  return 0;
}

// Copies in_fd to out_fd; nullopt when all of it was copied, else the exit code (the error is already printed).
std::optional<int> copy_stdin(int in_fd, int out_fd, const fs::path& dir, const Context& ctx) {
  std::vector<char> buf(kChunk);
  std::uintmax_t written = 0;
  std::uintmax_t next_check = 0;
  const std::string to = fmt::format("cannot spool stdin to '{}': ", dir.string());
  for (;;) {
    if (written >= next_check) {
      next_check = written + kCheckEvery;
      if (const std::string msg = reserve_error(dir, written == 0 ? 0 : kCheckEvery); !msg.empty()) {
        return io_error(ctx, msg);
      }
    }
    // SIGINT/SIGTERM are installed without SA_RESTART on purpose: this read returns EINTR so a cancel is seen.
    const ssize_t n = ::read(in_fd, buf.data(), buf.size());
    if (n < 0 && errno != EINTR) {
      return io_error(ctx, "cannot read stdin: " + errno_text(errno));
    }
    if (n == 0) {
      return std::nullopt;
    }
    if (n > 0) {
      if (const int e = write_all(out_fd, std::span<const char>(buf).first(static_cast<std::size_t>(n))); e != 0) {
        return io_error(ctx, to + errno_text(e));
      }
      written += static_cast<std::uintmax_t>(n);
    }
    if (cancel_requested()) {
      return static_cast<int>(ExitCode::Cancelled);
    }
  }
}

// The parsed `file` options whose value is `-`.
std::vector<CLI::Option*> dash_options(CLI::App& app) {
  std::vector<CLI::Option*> files;
  collect_file_options(app, files);
  std::vector<CLI::Option*> dashes;
  for (CLI::Option* o : files) {
    if (o->results().size() == 1 && o->results().front() == "-") {
      dashes.push_back(o);
    }
  }
  return dashes;
}

bool stdin_unusable(const Context& ctx, int in_fd) {
  struct stat st{};
  return ctx.stdin_tty || in_fd < 0 || ::fstat(in_fd, &st) != 0 || S_ISDIR(st.st_mode);
}

}  // namespace

std::optional<int> prepare_stdin_input(Cli& cli, Globals& g, Context& ctx, StdinSpool& spool) {
  const std::vector<CLI::Option*> dashes = dash_options(cli.app());
  if (dashes.empty()) {
    return std::nullopt;
  }
  const std::string command = innermost_name(cli.app());
  const int in_fd = ::fileno(ctx.in);
  if (count_dash(cli.app()) > 1 || stdin_unusable(ctx, in_fd)) {
    return usage_error(ctx, command, std::string(kStdinRule));
  }

  bool own_dir = false;
  const fs::path dir = spool_directory(g, own_dir);
  if (own_dir) {
    sweep_stale_spool(dir, kStaleAfter);  // files left by a crashed run
  }
  std::string templ = (dir / "stdin-XXXXXX").string();
  const int out_fd = ::mkstemp(templ.data());  // mode 0600
  if (out_fd < 0) {
    return io_error(ctx,
                    fmt::format("cannot create a spool file for stdin in '{}': {}", dir.string(), errno_text(errno)));
  }
  // Held until the spool is released: a later run's sweep leaves a locked file alone.
  static_cast<void>(::flock(out_fd, LOCK_EX));
  spool.adopt(templ, out_fd);

  std::optional<int> failure = copy_stdin(in_fd, out_fd, dir, ctx);
  // close() is where a delayed write error (NFS, quota) shows up; the lock is retaken on a read-only descriptor.
  if (!failure && spool.close_checked() != 0) {
    failure = io_error(ctx, fmt::format("cannot spool stdin to '{}': {}", dir.string(), errno_text(errno)));
  }
  if (failure) {
    spool.release();
    return failure;
  }
  spool.relock();

  for (CLI::Option* o : dashes) {
    o->clear();
    o->add_result(spool.path());
    o->run_callback();
  }
  g.no_cache = true;  // the temporary path must not become a cache key
  return std::nullopt;
}

}  // namespace ovt::cli
