// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The sidecar protocol host (chapter 9 §9.7.1–§9.7.4; WI-4.304 steps 1, 2 and 5): manifests, the restricted
// launch, the handshake, double-buffered frame delivery and the timeout/kill rules. See sidecar_host.h.

#include "metrics/sidecar/sidecar_host.h"

#if defined(__GLIBC__)
#include <dlfcn.h>
#endif
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "index/source_hash.h"
#include "ovt/cxx/log.hpp"
#include "ovt/status.h"

#ifdef __APPLE__
#include <crt_externs.h>  // a dylib cannot reference environ directly on macOS: _NSGetEnviron()
#else
extern char** environ;  // NOLINT(readability-redundant-declaration): POSIX declares it in no header
#endif

namespace ovt::metrics::sidecar {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
constexpr std::string_view kModule = "metrics";
constexpr std::string_view kManifestSuffix = ".ovt-sidecar.json";
constexpr size_t kMaxManifestBytes = size_t{64} << 10;

bool valid_id(std::string_view id) noexcept {
  return !id.empty() && id.size() <= 32 && std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

bool inherited(std::string_view name) noexcept {
  static constexpr std::array<std::string_view, 6> kExact = {
      "PATH", "HOME", "LANG", "TMPDIR", "CUDA_VISIBLE_DEVICES", "OMP_NUM_THREADS"};
  return std::find(kExact.begin(), kExact.end(), name) != kExact.end() || name.rfind("XDG_", 0) == 0 ||
         name.rfind("PYTHON", 0) == 0;
}

#if defined(__GLIBC__)
// posix_spawn_file_actions_addchdir_np (glibc 2.29) and _addclosefrom_np (2.34) are newer than the manylinux_2_28
// wheels' glibc, so libovt_core must not import them (tools/ci/check_glibc_floor.py): they are looked up at run time,
// and a glibc without them gets the /bin/sh cwd trampoline and no closefrom, as a wheel build does.
struct GlibcSpawnFns {
  int (*addchdir)(posix_spawn_file_actions_t*, const char*) = nullptr;
  int (*addclosefrom)(posix_spawn_file_actions_t*, int) = nullptr;
};

const GlibcSpawnFns& glibc_spawn_fns() noexcept {
  static const GlibcSpawnFns fns = [] {
    GlibcSpawnFns f;
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): dlsym() returns void*, POSIX requires the cast
    f.addchdir = reinterpret_cast<decltype(f.addchdir)>(::dlsym(RTLD_DEFAULT, "posix_spawn_file_actions_addchdir_np"));
    f.addclosefrom =
        reinterpret_cast<decltype(f.addclosefrom)>(::dlsym(RTLD_DEFAULT, "posix_spawn_file_actions_addclosefrom_np"));
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    return f;
  }();
  return fns;
}
#endif

// Adds the child's working directory (and, on glibc 2.34+, closefrom(3)) to `fa`; true when the child has to enter
// `cwd` through the /bin/sh trampoline instead. posix_spawn_file_actions_addchdir_np() is glibc 2.29+ (macOS 10.15+);
// without it (manylinux_2_28 wheels) /bin/sh changes directory in the child and execs the sidecar, so the host process
// never calls chdir(), which would move every thread. A missing directory then fails the child with status 127.
bool add_spawn_cwd(posix_spawn_file_actions_t& fa, const std::optional<std::string>& cwd, bool force_shell) noexcept {
#if defined(__GLIBC__)
  const GlibcSpawnFns& fns = glibc_spawn_fns();
  if (fns.addclosefrom != nullptr) {
    fns.addclosefrom(&fa, 3);  // no other host descriptor leaks into the child either
  }
  const bool via_shell = cwd.has_value() && (force_shell || fns.addchdir == nullptr);
  if (cwd && !via_shell) {
    fns.addchdir(&fa, cwd->c_str());
  }
  return via_shell;
#elif defined(OVT_HAVE_SPAWN_ADDCHDIR)
  const bool via_shell = cwd.has_value() && force_shell;
  if (cwd && !via_shell) {
    ::posix_spawn_file_actions_addchdir_np(&fa, cwd->c_str());
  }
  return via_shell;
#else
  (void)fa;
  (void)force_shell;
  return cwd.has_value();
#endif
}

}  // namespace

// ---- Manifests ---------------------------------------------------------------------------------------------------

namespace {

bool valid_env_name(std::string_view n) noexcept {
  const auto word = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
  return !n.empty() && word(n[0]) &&
         std::all_of(n.begin(), n.end(), [&word](char c) { return word(c) || (c >= '0' && c <= '9'); });
}

bool all_strings(const json& v) {
  return std::all_of(v.begin(), v.end(), [](const json& a) { return a.is_string(); });
}

using KeyFn = std::optional<std::string> (*)(Manifest&, const json&);
using Why = std::optional<std::string>;

Why set_schema(Manifest& /*m*/, const json& v) {
  return v.is_number_integer() && v.get<int64_t>() == 1 ? Why() : Why("must be 1");
}

Why set_id(Manifest& m, const json& v) {
  if (!v.is_string() || !valid_id(v.get<std::string>())) {
    return "must match [a-z0-9_]{1,32}";
  }
  m.id = v.get<std::string>();
  return {};
}

Why set_exec(Manifest& m, const json& v) {
  if (!v.is_array() || v.empty() || !all_strings(v) || v[0].get<std::string>().empty()) {
    return "must be a non-empty array of strings";
  }
  m.exec = v.get<std::vector<std::string>>();
  return {};
}

Why set_cwd(Manifest& m, const json& v) {
  if (!v.is_null() && !v.is_string()) {
    return "must be a string or null";
  }
  m.cwd = v.is_string() ? std::optional<std::string>(v.get<std::string>()) : std::nullopt;
  return {};
}

Why set_env(Manifest& m, const json& v) {
  if (!v.is_object() || !all_strings(v)) {
    return "must be an object of strings";
  }
  for (const auto& item : v.items()) {
    if (!valid_env_name(item.key())) {
      return "has a variable name that is not [A-Za-z_][A-Za-z0-9_]*";
    }
    m.env.emplace_back(item.key(), item.value().get<std::string>());
  }
  return {};
}

Why seconds_value(const json& v, double& out) {
  if (!v.is_number() || !(v.get<double>() > 0.0) || v.get<double>() > 86400.0) {
    return "must be a number of seconds in (0, 86400]";
  }
  out = v.get<double>();
  return {};
}

Why set_handshake(Manifest& m, const json& v) {
  return seconds_value(v, m.handshake_timeout_s);
}

Why set_frame(Manifest& m, const json& v) {
  return seconds_value(v, m.frame_timeout_s);
}

Why set_shm(Manifest& /*m*/, const json& v) {
  return v == "posix" ? Why() : Why("must be \"posix\"");
}

constexpr std::array<std::pair<std::string_view, KeyFn>, 8> kManifestKeys = {{{"schema", set_schema},
                                                                              {"id", set_id},
                                                                              {"exec", set_exec},
                                                                              {"cwd", set_cwd},
                                                                              {"env", set_env},
                                                                              {"handshake_timeout_s", set_handshake},
                                                                              {"frame_timeout_s", set_frame},
                                                                              {"shm", set_shm}}};

// Applies one manifest key; the reason when its value is invalid or the key is unknown.
Why apply_manifest_key(Manifest& m, const std::string& key, const json& v) {
  const auto* it =
      std::find_if(kManifestKeys.begin(), kManifestKeys.end(), [&key](const auto& e) { return e.first == key; });
  return it == kManifestKeys.end() ? Why("is unknown") : it->second(m, v);
}

// The text of a manifest file, or the reason it is refused: only a regular file (a symlink to one is fine) of at most
// kMaxManifestBytes, so that a FIFO or device cannot block discovery and a huge file cannot exhaust memory. The type
// is checked on the opened descriptor (O_NONBLOCK, so opening a FIFO returns at once), not on the path.
Result<std::string> read_manifest(const fs::path& file) {
  using R = Result<std::string>;
  const int fd =
      ::open(file.c_str(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);  // NOLINT(cppcoreguidelines-pro-type-vararg)
  if (fd < 0) {
    return R::error(OVT_E_IO, "sidecar manifest cannot be opened");
  }
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is not a regular file");
  }
  std::string text(kMaxManifestBytes + 1, '\0');
  size_t used = 0;
  while (used < text.size()) {
    const ssize_t n = ::read(fd, std::span(text).subspan(used).data(), text.size() - used);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    used += static_cast<size_t>(n);
  }
  ::close(fd);
  if (used > kMaxManifestBytes) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is larger than 64 KiB");
  }
  text.resize(used);
  return R::ok(std::move(text));
}

// A manifest file read and parsed, or the reason it is refused.
Result<Manifest> load_manifest(const fs::path& file) {
  const auto text = read_manifest(file);
  if (!text) {
    return Result<Manifest>::error(text.status(), text.message());
  }
  auto m = parse_manifest(text.value(), file.string());
  if (m) {  // the descriptor cache key (#1585)
    ovt::index::Sha256 h;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): hashing the bytes of a string
    h.update(std::span(reinterpret_cast<const uint8_t*>(text.value().data()), text.value().size()));
    static constexpr std::string_view kHex = "0123456789abcdef";
    for (const uint8_t b : h.finish()) {
      m.value().sha256 += kHex[b >> 4U];
      m.value().sha256 += kHex[b & 0xFU];
    }
  }
  return m;
}

// The *.ovt-sidecar.json files of `dir`, sorted; none when it cannot be listed.
std::vector<fs::path> manifest_files(const std::string& dir) {
  std::vector<fs::path> files;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    const std::string name = entry.path().filename().string();
    if (name.size() > kManifestSuffix.size() && name.ends_with(kManifestSuffix)) {
      files.push_back(entry.path());  // the type and size are checked when it is read (read_manifest)
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

}  // namespace

Result<Manifest> parse_manifest(std::string_view text, std::string path) {
  using R = Result<Manifest>;
  const json j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest is not a JSON object");
  }
  Manifest m;
  m.path = std::move(path);
  for (const auto& item : j.items()) {
    if (auto why = apply_manifest_key(m, item.key(), item.value())) {
      return R::error(OVT_E_INVALID_ARG, "sidecar manifest key " + item.key() + " " + *why);
    }
  }
  if (!j.contains("schema") || m.id.empty() || m.exec.empty()) {
    return R::error(OVT_E_INVALID_ARG, "sidecar manifest: schema, id and exec are required");
  }
  return R::ok(std::move(m));
}

std::vector<std::string> manifest_dirs(const char* ovt_sidecar_path, const std::string& share_dir) {
  std::vector<std::string> dirs;
  if (ovt_sidecar_path != nullptr) {
    std::string_view rest(ovt_sidecar_path);
    while (!rest.empty()) {
      const size_t colon = rest.find(':');
      if (colon != 0) {
        dirs.emplace_back(rest.substr(0, colon));
      }
      rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
    }
  }
  if (!share_dir.empty()) {
    dirs.push_back(share_dir);
  }
  return dirs;
}

Discovery discover_manifests(const std::vector<std::string>& dirs) {
  Discovery d;
  std::map<std::string, Manifest> by_id;
  for (const std::string& dir : dirs) {
    for (const fs::path& file : manifest_files(dir)) {
      auto m = load_manifest(file);
      if (!m) {
        d.rejected.emplace_back(file.string(), m.message());
        OVT_LOG(ovt::log::Level::Warn, kModule, "sidecar manifest {} rejected: {}", file.string(), m.message());
        continue;
      }
      std::string id = m.value().id;
      if (by_id.contains(id)) {
        d.rejected.emplace_back(file.string(), "duplicate id " + id);
        continue;
      }
      d.ordered.push_back(m.value());
      by_id.emplace(std::move(id), std::move(m).value());
    }
  }
  d.manifests.reserve(by_id.size());
  for (auto& entry : by_id) {
    d.manifests.push_back(std::move(entry.second));
  }
  return d;
}

std::vector<std::string> restricted_environment(const char* const* parent, const Manifest& manifest) {
  std::map<std::string, std::string> vars;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): environ is a null-terminated C array
  for (const char* const* e = parent; e != nullptr && *e != nullptr; ++e) {
    const std::string_view kv(*e);
    const size_t eq = kv.find('=');
    if (eq != std::string_view::npos && eq > 0 && inherited(kv.substr(0, eq))) {
      vars[std::string(kv.substr(0, eq))] = std::string(kv.substr(eq + 1));
    }
  }
  for (const auto& [name, value] : manifest.env) {
    vars[name] = value;
  }
  vars["OVT_SIDECAR_PROTOCOL"] = "1";
  std::vector<std::string> out;
  out.reserve(vars.size());
  for (const auto& [name, value] : vars) {
    std::string kv;
    kv.reserve(name.size() + 1 + value.size());
    kv.append(name).append("=").append(value);
    out.push_back(std::move(kv));
  }
  return out;
}

// ---- Host --------------------------------------------------------------------------------------------------------

namespace {

constexpr std::array<std::string_view, 5> kDomainNames = {"code_value", "linear_light", "pu21", "ictcp", "model_rgb"};

char** process_environment() noexcept {
#ifdef __APPLE__
  return *_NSGetEnviron();
#else
  return environ;
#endif
}

std::string seconds(double s) {
  std::array<char, 32> buf{};
  (void)std::snprintf(buf.data(), buf.size(), "%g", s);
  return buf.data();
}

std::string errno_text(int err) {
  return std::error_code(err, std::generic_category()).message();  // strerror() is not thread-safe
}

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
constexpr int kSendFlags = MSG_DONTWAIT;  // SO_NOSIGPIPE is set on the socket (macOS)
#endif

void set_cloexec(int fd) noexcept {
  (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
}

void close_fd(int& fd) noexcept {
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
}

enum class Child : uint8_t { Running, Exited, Gone };

// Waits up to `ms` for the child to exit without reaping it (WNOWAIT): the zombie leader pins the group id, so
// kill(-pid) cannot reach a group that reused it. Gone: no such child (reaped elsewhere, or SIGCHLD set to SIG_IGN).
Child wait_exited(pid_t pid, std::chrono::milliseconds ms) {
  const auto end = std::chrono::steady_clock::now() + ms;
  for (;;) {
    siginfo_t info{};
    if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
      if (errno == EINTR) {
        continue;
      }
      return Child::Gone;
    }
    if (info.si_pid == pid) {
      return Child::Exited;
    }
    if (std::chrono::steady_clock::now() >= end) {
      return Child::Running;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

// Kills what is left of the exited leader's group, then reaps the leader; its wait status.
int finish_group(pid_t pid) {
  (void)::kill(-pid, SIGKILL);  // descendants that outlived the leader; the zombie still pins the group id
  int st = 0;
  while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
  return st;
}

std::string status_text(int st) {
  if (WIFEXITED(st)) {
    return std::to_string(WEXITSTATUS(st));
  }
  if (WIFSIGNALED(st)) {
    return "signal " + std::to_string(WTERMSIG(st));
  }
  return "unknown";
}

// The planes a frame of `c` has, with null data: what frame_object_size() needs.
ovt_MetricPlanes planes_for(const Configure& c) {
  ovt_MetricPlanes p{};
  p.struct_size = sizeof p;
  p.planes = static_cast<uint8_t>(std::clamp<uint32_t>(c.planes, 1, 3));
  p.sample_bytes = c.sample_format == OVT_METRIC_SAMPLE_FLOAT32 ? 4 : (c.bit_depth > 8 ? 2 : 1);
  const bool sub = c.domain == OVT_METRIC_DOMAIN_CODE_VALUE;
  const uint32_t sx = sub && (c.chroma_format == 1 || c.chroma_format == 2) ? 1 : 0;
  const uint32_t sy = sub && c.chroma_format == 1 ? 1 : 0;
  for (uint32_t i = 0; i < p.planes; ++i) {
    p.width[i] = i == 0 ? c.width : (c.width + sx) >> sx;
    p.height[i] = i == 0 ? c.height : (c.height + sy) >> sy;
  }
  return p;
}

// Typed lookups that never throw: a child's message can carry any JSON type under any key.
std::string str_or(const json& j, const char* key, std::string def) {
  const auto it = j.find(key);
  return it != j.end() && it->is_string() ? it->get<std::string>() : std::move(def);
}

bool true_at(const json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() && it->is_boolean() && it->get<bool>();
}

json at_or_null(const json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() ? *it : json();
}

std::atomic<uint32_t> g_next_job{1};
std::once_flag g_sweep_once;

}  // namespace

SidecarHost::SidecarHost(Manifest manifest, HostOptions options)
    : manifest_(std::move(manifest)), options_(options), job_(g_next_job.fetch_add(1)) {}

SidecarHost::~SidecarHost() {
  stop(/*graceful=*/true);
}

Result<std::unique_ptr<SidecarHost>> SidecarHost::start(const Manifest& manifest, HostOptions options) {
  using R = Result<std::unique_ptr<SidecarHost>>;
  std::call_once(g_sweep_once, [] {
    if (const size_t n = sweep_stale_shm(); n != 0) {
      OVT_LOG(ovt::log::Level::Info, kModule, "removed {} stale sidecar shared-memory objects", n);
    }
  });
  std::unique_ptr<SidecarHost> host(new SidecarHost(manifest, options));
  // #1351: a name that cannot exist on every platform is refused before anything is spawned; and the ledger entry is
  // taken (and locked) before any object exists, so a concurrent sweep never sees our objects without it.
  if (const std::string longest = shm_name(::getpid(), host->job_, "dist", 1); longest.size() > kMaxShmNameBytes) {
    return R::error(OVT_E_INVALID_ARG, "sidecar " + host->id() + ": shared-memory name " + longest +
                                           " is longer than " + std::to_string(kMaxShmNameBytes) + " characters");
  }
  auto ledger = LedgerEntry::acquire(::getpid(), host->job_);
  if (!ledger) {
    return R::error(ledger.status(), "sidecar " + host->id() + ": " + ledger.message());
  }
  host->ledger_ = std::move(ledger).value();
  if (auto r = host->spawn(); !r) {
    return R::error(r.status(), r.message());
  }
  if (auto r = host->handshake(); !r) {
    return R::error(r.status(), r.message());
  }
  return R::ok(std::move(host));
}

Result<void> SidecarHost::spawn() {
  std::array<int, 2> sv{-1, -1};
  std::array<int, 2> ep{-1, -1};
  // Atomic close-on-exec where possible (Linux): a spawn on another thread must not inherit our ends (no EOF then).
#if defined(SOCK_CLOEXEC)
  const bool made =
      ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv.data()) == 0 && ::pipe2(ep.data(), O_CLOEXEC) == 0;
#else
  const bool made = ::socketpair(AF_UNIX, SOCK_STREAM, 0, sv.data()) == 0 && ::pipe(ep.data()) == 0;
#endif
  if (!made) {
    const int err = errno;
    for (int& fd : sv) {
      close_fd(fd);
    }
    for (int& fd : ep) {
      close_fd(fd);
    }
    return Result<void>::error(OVT_E_IO, "sidecar " + id() + ": cannot create pipes: " + errno_text(err));
  }
  for (const int fd : {sv[0], sv[1], ep[0], ep[1]}) {
    set_cloexec(fd);  // macOS (no SOCK_CLOEXEC); dup2() onto 0/1/2 in the child clears the flag on the copies
  }
#ifdef SO_NOSIGPIPE
  const int one = 1;
  (void)::setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
  posix_spawn_file_actions_t fa{};
  posix_spawnattr_t attr{};
  ::posix_spawn_file_actions_init(&fa);
  ::posix_spawnattr_init(&attr);
  ::posix_spawn_file_actions_adddup2(&fa, sv[1], STDIN_FILENO);
  ::posix_spawn_file_actions_adddup2(&fa, sv[1], STDOUT_FILENO);
  ::posix_spawn_file_actions_adddup2(&fa, ep[1], STDERR_FILENO);
  const bool via_shell = add_spawn_cwd(fa, manifest_.cwd, options_.chdir_via_shell);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
  constexpr int kCloexecDefault = POSIX_SPAWN_CLOEXEC_DEFAULT;  // macOS: no other host descriptor leaks into the child
#else
  constexpr int kCloexecDefault = 0;
#endif
  const int flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | kCloexecDefault;
  ::posix_spawnattr_setflags(&attr, static_cast<short>(flags));
  ::posix_spawnattr_setpgroup(&attr, 0);  // its own process group: kill(-pid) reaches every descendant
  sigset_t none{};
  sigset_t defaults{};
  sigemptyset(&none);
  sigemptyset(&defaults);
  for (const int s : {SIGPIPE, SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGCHLD, SIGUSR1, SIGUSR2}) {
    sigaddset(&defaults, s);
  }
  ::posix_spawnattr_setsigmask(&attr, &none);
  ::posix_spawnattr_setsigdefault(&attr, &defaults);

  std::vector<std::string> env =
      restricted_environment(options_.environment != nullptr ? options_.environment : process_environment(), manifest_);
  std::vector<char*> envp;
  std::vector<char*> argv;
  envp.reserve(env.size() + 1);
  for (std::string& s : env) {
    envp.push_back(s.data());
  }
  envp.push_back(nullptr);
  std::vector<std::string> args = manifest_.exec;
  // sh -c '…' ovt-sidecar <cwd> <exec…>: $1 is the directory, "$@" after the shift the command. CDPATH is emptied
  // for the cd alone, so a relative cwd means the same as with addchdir_np, and cd prints nothing onto stdout (the
  // protocol stream). On this path a bare exec[0] is looked up in the child's PATH, where posix_spawnp uses the
  // host's; the two differ only when the manifest's env sets PATH.
  if (via_shell) {
    args.insert(args.begin(), {"/bin/sh", "-c", R"(CDPATH= cd -- "$1" >/dev/null || exit 127; shift; exec "$@")",
                               "ovt-sidecar", *manifest_.cwd});
  }
  argv.reserve(args.size() + 1);
  for (std::string& s : args) {
    argv.push_back(s.data());
  }
  argv.push_back(nullptr);
  pid_t pid = -1;
  const int rc = via_shell ? ::posix_spawn(&pid, argv[0], &fa, &attr, argv.data(), envp.data())
                           : ::posix_spawnp(&pid, argv[0], &fa, &attr, argv.data(), envp.data());
  ::posix_spawn_file_actions_destroy(&fa);
  ::posix_spawnattr_destroy(&attr);
  close_fd(sv[1]);
  close_fd(ep[1]);
  if (rc != 0) {
    close_fd(sv[0]);
    close_fd(ep[0]);
    return Result<void>::error(OVT_E_PLUGIN, "VQ-SIDE-0004 sidecar " + id() + " exited with status " +
                                                 std::to_string(127) + "; last stderr: cannot start " +
                                                 manifest_.exec[0] + ": " + errno_text(rc));
  }
  pid_ = pid;
  io_fd_ = sv[0];
  stderr_fd_ = ep[0];
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): non-blocking, as macOS ignores MSG_DONTWAIT on AF_UNIX (R4)
  if (const int fl = ::fcntl(io_fd_, F_GETFL); fl < 0 || ::fcntl(io_fd_, F_SETFL, fl | O_NONBLOCK) != 0) {
    return Result<void>::error(OVT_E_IO, "sidecar " + id() + ": cannot make its socket non-blocking");
  }
  OVT_LOG(ovt::log::Level::Debug, kModule, "sidecar {} started as pid {}", id(), pid_);
  return Result<void>::ok();
}

Result<void> SidecarHost::handshake() {
  const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                           std::chrono::duration<double>(manifest_.handshake_timeout_s));
  auto msg = receive(deadline, "VQ-SIDE-0001", "no handshake within " + seconds(manifest_.handshake_timeout_s) + " s");
  if (!msg) {
    return Result<void>::error(msg.status(), msg.message());
  }
  const json& h = msg.value();
  if (!h.contains("ovt_sidecar") || h["ovt_sidecar"] != 1 || !h.contains("descriptor") ||
      !h["descriptor"].is_object() || !h["descriptor"].contains("id") || h["descriptor"]["id"] != manifest_.id) {
    auto f = fail("VQ-SIDE-0003", "protocol error: first message is not a handshake for id " + manifest_.id);
    return Result<void>::error(f.status(), f.message());
  }
  descriptor_ = h["descriptor"];
  engine_ = str_or(descriptor_, "version", "").empty() ? id() : id() + " " + str_or(descriptor_, "version", "");
  capabilities_ = at_or_null(h, "capabilities");
  if (!capabilities_.is_object()) {
    capabilities_ = json::object();
  }
  full_reference_ = str_or(descriptor_, "kind", "FullReference") != "NoReference";
  const json shm = at_or_null(capabilities_, "shm");
  if (!shm.is_array() || std::find(shm.begin(), shm.end(), "posix") == shm.end()) {
    stop(/*graceful=*/true);
    return Result<void>::error(OVT_E_UNSUPPORTED, "sidecar " + id() + ": offers no \"posix\" shared memory");
  }
  return Result<void>::ok();
}

namespace {

// The configure reply's optional "engine" (#1520): absent keeps `engine`; present must be 1 to kMaxEngineBytes bytes.
bool engine_from(const json& reply, std::string& engine) {
  const auto e = reply.find("engine");
  if (e == reply.end()) {
    return true;
  }
  if (!e->is_string() || e->get_ref<const std::string&>().empty() ||
      e->get_ref<const std::string&>().size() > kMaxEngineBytes) {
    return false;
  }
  engine = e->get<std::string>();
  return true;
}

}  // namespace

Result<void> SidecarHost::configure(const Configure& c) {
  if (!running() || configured_) {
    return Result<void>::error(OVT_E_INVALID_ARG, "sidecar " + id() + ": not running or already configured");
  }
  json options = json::parse(c.options_json, nullptr, false);
  if (options.is_discarded() || !options.is_object() || c.width == 0 || c.height == 0 ||
      c.domain >= kDomainNames.size()) {
    return Result<void>::error(OVT_E_INVALID_ARG, "sidecar " + id() + ": invalid options or geometry");
  }
  const size_t frame_size = frame_object_size(planes_for(c));
  const size_t map_size = size_t{(c.width + 15) / 16} * ((c.height + 15) / 16) * sizeof(float);
  const bool want_map = true_at(capabilities_, "map");
  for (size_t slot = 0; slot < 2; ++slot) {
    const auto make = [&](std::unique_ptr<ShmObject>& dst, std::string_view role, size_t size) -> Result<void> {
      auto o = ShmObject::create(*ledger_, role, static_cast<int>(slot), size);
      if (!o) {
        return Result<void>::error(o.status(), "sidecar " + id() + ": " + o.message());
      }
      dst = std::move(o).value();
      return Result<void>::ok();
    };
    for (const auto& r : {full_reference_ ? make(ref_.at(slot), "ref", frame_size) : Result<void>::ok(),
                          make(dist_.at(slot), "dist", frame_size),
                          want_map ? make(map_.at(slot), "map", map_size) : Result<void>::ok()}) {
      if (!r) {
        stop(/*graceful=*/true);
        return r;
      }
    }
  }
  // SPEC-ASSUMPTION(#1351): geometry also carries bit_depth and chroma_format (ruled), so that a code_value sidecar
  // can find its chroma planes; "map" in the score message names the map object to fill.
  json geometry = {{"width", c.width},
                   {"height", c.height},
                   {"planes", c.planes},
                   {"sample_format", c.sample_format == OVT_METRIC_SAMPLE_FLOAT32 ? "float32" : "uint"},
                   {"bit_depth", c.bit_depth},
                   {"chroma_format", c.chroma_format},
                   {"domain", kDomainNames.at(c.domain)},
                   {"fps", c.fps},
                   {"color",
                    {{"primaries", c.color.primaries},
                     {"transfer", c.color.transfer},
                     {"matrix", c.color.matrix},
                     {"full_range", c.color.full_range}}}};
  const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                           std::chrono::duration<double>(manifest_.handshake_timeout_s));
  // SPEC-ASSUMPTION(#1351): configure waits handshake_timeout_s; a miss is VQ-SIDE-0001 (ruled template).
  const std::string late = "no configure reply within " + seconds(manifest_.handshake_timeout_s) + " s";
  if (auto r =
          send({{"cmd", "configure"}, {"options", options}, {"display_model", c.display_model}, {"geometry", geometry}},
               deadline, "VQ-SIDE-0001", late);
      !r) {
    return r;
  }
  auto reply = receive(deadline, "VQ-SIDE-0001", late);
  if (!reply) {
    return Result<void>::error(reply.status(), reply.message());
  }
  return configure_reply(reply.value());
}

Result<void> SidecarHost::configure_reply(const json& reply) {
  if (true_at(reply, "ok")) {
    // SPEC-ASSUMPTION(#1520): an optional "engine" names what really scored (MetricsResult.engine); protocol 1.
    if (!engine_from(reply, engine_)) {
      auto f = fail("VQ-SIDE-0003", "protocol error: \"engine\" must be a string of 1 to 1024 bytes");
      return Result<void>::error(f.status(), f.message());
    }
    configured_ = true;
    return Result<void>::ok();
  }
  if (reply.contains("error")) {
    const json& e = reply["error"];
    stop(/*graceful=*/true);
    return Result<void>::error(OVT_E_PLUGIN, "sidecar " + id() + ": configure refused: " + str_or(e, "code", "error") +
                                                 ": " + str_or(e, "message", e.dump()));
  }
  auto f = fail("VQ-SIDE-0003", "protocol error: unexpected reply to configure");
  return Result<void>::error(f.status(), f.message());
}

Result<std::vector<FrameResult>> SidecarHost::submit(const ovt_MetricPlanes* ref, const ovt_MetricPlanes& dist,
                                                     ovt_FrameId id_in) {
  using R = Result<std::vector<FrameResult>>;
  if (!running() || !configured_ || (full_reference_ && ref == nullptr)) {
    return R::error(OVT_E_INVALID_ARG, "sidecar " + id() + ": not configured, stopped, or reference missing");
  }
  std::vector<FrameResult> done;
  if (in_flight_.size() == 2) {  // both slots busy: the older one is free once its reply arrived (§9.7.3)
    auto r = collect_oldest();
    if (!r) {
      return R::error(r.status(), r.message());
    }
    done.push_back(std::move(r).value());
  }
  const size_t slot = next_slot_;
  next_slot_ ^= 1U;
  const auto frame = static_cast<uint32_t>(id_in.decode_index);
  // The child runs as this user and could shrink an object; writing past its end would be SIGBUS in the host.
  for (const auto* o : {dist_.at(slot).get(), ref_.at(slot).get(), map_.at(slot).get()}) {
    if (o != nullptr && !o->intact()) {
      auto e = fail("VQ-SIDE-0003", "protocol error: shared-memory object " + o->name() + " was resized");
      return R::error(e.status(), e.message());
    }
  }
  for (const auto& r : {write_frame(*dist_.at(slot), dist, frame),
                        full_reference_ ? write_frame(*ref_.at(slot), *ref, frame) : Result<void>::ok()}) {
    if (!r) {
      return R::error(r.status(), "sidecar " + id() + ": " + r.message());
    }
  }
  const auto url = [](const std::unique_ptr<ShmObject>& o) { return o ? json("shm://" + o->name()) : json(nullptr); };
  if (auto r = send({{"cmd", "score"},
                     {"frame", id_in.decode_index},
                     {"ref", full_reference_ ? url(ref_.at(slot)) : json(nullptr)},
                     {"dist", url(dist_.at(slot))},
                     {"map", url(map_.at(slot))},
                     {"display_index", id_in.display_index}},
                    frame_deadline(), "VQ-SIDE-0002", frame_late(id_in.decode_index));
      !r) {
    return R::error(r.status(), r.message());
  }
  in_flight_.push_back({id_in, slot});
  return R::ok(std::move(done));
}

Result<FrameResult> SidecarHost::collect_oldest() {
  using R = Result<FrameResult>;
  const InFlight f = in_flight_.front();
  auto msg = receive(frame_deadline(), "VQ-SIDE-0002", frame_late(f.id.decode_index));
  if (!msg) {
    return R::error(msg.status(), msg.message());
  }
  const json& m = msg.value();
  if (!m.contains("frame") || m["frame"] != f.id.decode_index) {
    auto e = fail("VQ-SIDE-0003", "protocol error: expected the reply for frame " + std::to_string(f.id.decode_index));
    return R::error(e.status(), e.message());
  }
  in_flight_.pop_front();
  FrameResult out;
  out.id = f.id;
  if (m.contains("error")) {
    const json& e = m["error"];
    const std::string text = str_or(e, "message", e.dump());
    out.values.assign(value_count_, std::numeric_limits<double>::quiet_NaN());
    diagnostics_.push_back(
        {"VQ-SIDE-0005", 1,
         "sidecar " + id() + ": frame " + std::to_string(f.id.decode_index) + " scored NaN (" + text + ")"});
    // SPEC-ASSUMPTION(#1351): the third consecutive error abandons the metric with VQ-SIDE-0006 (Error, ruled).
    if (++consecutive_errors_ >= kMaxConsecutiveFrameErrors) {
      auto x = fail("VQ-SIDE-0006", std::to_string(consecutive_errors_) +
                                        " consecutive frame errors, metric abandoned (last: " + text + ")");
      return R::error(x.status(), x.message());
    }
    return R::ok(std::move(out));
  }
  const json values = at_or_null(m, "values");
  if (!values.is_array() || values.empty() ||
      !std::all_of(values.begin(), values.end(), [](const json& v) { return v.is_number() || v.is_null(); })) {
    auto e =
        fail("VQ-SIDE-0003", "protocol error: frame " + std::to_string(f.id.decode_index) + " has no values array");
    return R::error(e.status(), e.message());
  }
  for (const json& v : values) {
    out.values.push_back(v.is_null() ? std::numeric_limits<double>::quiet_NaN() : v.get<double>());
  }
  // SPEC-ASSUMPTION(#1351): a map reply names the object it was given (ruled); the object is checked with fstat
  // and read with pread() (ShmObject::read), never through the mapping.
  out.map = at_or_null(m, "map");
  if (!out.map.is_null()) {
    const ShmObject* given = map_.at(f.slot).get();
    std::vector<uint8_t> bytes(given != nullptr ? given->size() : 0);
    if (given == nullptr || out.map != json("shm://" + given->name()) || !given->intact() || !given->read(bytes)) {
      auto e =
          fail("VQ-SIDE-0003", "protocol error: frame " + std::to_string(f.id.decode_index) + ": map object mismatch");
      return R::error(e.status(), e.message());
    }
    out.map_values.resize(bytes.size() / sizeof(float));
    std::memcpy(out.map_values.data(), bytes.data(), out.map_values.size() * sizeof(float));
  }
  value_count_ = out.values.size();
  consecutive_errors_ = 0;
  return R::ok(std::move(out));
}

Result<std::vector<FrameResult>> SidecarHost::drain() {
  using R = Result<std::vector<FrameResult>>;
  std::vector<FrameResult> out;
  while (!in_flight_.empty()) {
    auto r = collect_oldest();
    if (!r) {
      return R::error(r.status(), r.message());
    }
    out.push_back(std::move(r).value());
  }
  return R::ok(std::move(out));
}

Result<SidecarHost::Finished> SidecarHost::finish() {
  using R = Result<Finished>;
  if (!running() || !configured_) {
    return R::error(OVT_E_INVALID_ARG, "sidecar " + id() + ": not configured or stopped");
  }
  auto drained = drain();
  if (!drained) {
    return R::error(drained.status(), drained.message());
  }
  Finished out;
  out.frames = std::move(drained).value();
  if (auto r = send({{"cmd", "finish"}}, frame_deadline(), "VQ-SIDE-0002", frame_late(std::nullopt)); !r) {
    return R::error(r.status(), r.message());
  }
  auto msg = receive(frame_deadline(), "VQ-SIDE-0002", frame_late(std::nullopt));
  if (!msg) {
    return R::error(msg.status(), msg.message());
  }
  const json values = at_or_null(msg.value(), "values");
  if (values.is_array() && std::all_of(values.begin(), values.end(), [](const json& v) { return v.is_number(); })) {
    out.sequence = values.get<std::vector<double>>();
  } else if (!values.is_null()) {
    auto e = fail("VQ-SIDE-0003", "protocol error: finish reply has no values array or null");
    return R::error(e.status(), e.message());
  }
  return R::ok(std::move(out));
}

std::vector<std::string> SidecarHost::shm_names() const {
  std::vector<std::string> names;
  for (const auto* set : {&ref_, &dist_, &map_}) {
    for (const auto& o : *set) {
      if (o) {
        names.push_back(o->name());
      }
    }
  }
  return names;
}

// ---- I/O ---------------------------------------------------------------------------------------------------------

SidecarHost::Clock::time_point SidecarHost::frame_deadline() const {
  return Clock::now() +
         std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(manifest_.frame_timeout_s));
}

std::string SidecarHost::frame_late(std::optional<int32_t> frame) const {
  return "no response for frame " + (frame ? std::to_string(*frame) : std::string("(finish)")) + " within " +
         seconds(manifest_.frame_timeout_s) + " s";
}

Result<void> SidecarHost::send(const json& message, Clock::time_point deadline, std::string_view timeout_code,
                               const std::string& timeout_text) {
  const std::string line = to_line(message);
  size_t off = 0;
  while (off < line.size() && io_fd_ >= 0) {
    const std::string_view rest = std::string_view(line).substr(off);
    // Non-blocking, so a child that stops reading its input (a full socket buffer) runs into the same deadline as
    // a missing reply instead of hanging the host inside send() (#1400 R4).
    const ssize_t n = ::send(io_fd_, rest.data(), rest.size(), kSendFlags);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == ENOBUFS)) {  // EAGAIN == EWOULDBLOCK
      // macOS AF_UNIX gives ENOBUFS yet still polls writable: wait a fixed 2 ms step there instead of spinning.
      const bool nobufs = errno == ENOBUFS;
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
      if (left.count() <= 0) {
        auto f = fail(timeout_code, timeout_text);
        return Result<void>::error(f.status(), f.message());
      }
      pollfd p{io_fd_, POLLOUT, 0};
      (void)::poll(nobufs ? nullptr : &p, nobufs ? 0 : 1,
                   static_cast<int>(std::min<std::chrono::milliseconds::rep>(left.count(), nobufs ? 2 : 60000)));
      continue;
    }
    if (n <= 0) {
      // The child closed its end: report the exit with its stderr (§9.7.4), like an EOF on stdout.
      close_fd(io_fd_);
      auto f = fail("VQ-SIDE-0004", "");
      return Result<void>::error(f.status(), f.message());
    }
    off += static_cast<size_t>(n);
  }
  if (io_fd_ < 0) {
    return Result<void>::error(OVT_E_PLUGIN, "sidecar " + id() + ": not running");
  }
  return Result<void>::ok();
}

std::optional<Result<json>> SidecarHost::buffered_message() {
  while (auto line = stdout_lines_.next()) {
    auto msg = parse_message(*line);
    if (!msg) {
      return fail("VQ-SIDE-0003", "protocol error: " + msg.message());
    }
    const json& m = msg.value();
    if (m.contains("status") && m.size() <= 2 && (m.size() == 1 || m.contains("message"))) {
      OVT_LOG(ovt::log::Level::Debug, kModule, "sidecar {}: {} {}", id(), m["status"].dump(),
              at_or_null(m, "message").dump());
      continue;  // a heartbeat (§9.7.2): proof of life, not an answer; SPEC-ASSUMPTION(#1351): extends no deadline
    }
    return {std::move(msg)};
  }
  if (stdout_lines_.overflowed()) {
    return fail("VQ-SIDE-0003", "protocol error: line longer than " + std::to_string(kMaxLineBytes) + " bytes");
  }
  return std::nullopt;
}

Result<json> SidecarHost::receive(Clock::time_point deadline, std::string_view timeout_code,
                                  const std::string& timeout_text) {
  for (;;) {
    if (auto msg = buffered_message()) {
      return std::move(*msg);
    }
    if (io_fd_ < 0) {
      return fail("VQ-SIDE-0004", "");
    }
    const auto now = Clock::now();
    if (now >= deadline) {
      return fail(timeout_code, timeout_text);
    }
    if (!pump(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now) + std::chrono::milliseconds(1))) {
      return fail("VQ-SIDE-0004", "");
    }
  }
}

bool SidecarHost::pump(std::chrono::milliseconds wait) {
  std::array<char, 65536> buf{};
  std::array<pollfd, 2> fds{pollfd{io_fd_, POLLIN, 0}, pollfd{stderr_fd_, POLLIN, 0}};
  const int n = ::poll(fds.data(), stderr_fd_ >= 0 ? 2 : 1, static_cast<int>(std::min<int64_t>(wait.count(), 60000)));
  if (n < 0) {
    return errno == EINTR;
  }
  constexpr short kReady = POLLIN | POLLHUP | POLLERR;
  if (stderr_fd_ >= 0 && (fds[1].revents & kReady) != 0) {
    const ssize_t r = ::read(stderr_fd_, buf.data(), buf.size());
    if (r <= 0) {
      close_fd(stderr_fd_);
    } else {
      stderr_bytes({buf.data(), static_cast<size_t>(r)});
    }
  }
  if ((fds[0].revents & kReady) != 0) {
    const ssize_t r = ::read(io_fd_, buf.data(), buf.size());
    if (r > 0) {
      stdout_lines_.feed({buf.data(), static_cast<size_t>(r)});
    } else if (r == 0 || (errno != EINTR && errno != EAGAIN)) {
      close_fd(io_fd_);  // EOF: the child exited or closed stdout; lines already read are still delivered
    }
  }
  return true;
}

Result<json> SidecarHost::fail(std::string_view code, std::string message, ovt_status status) {
  if (code == "VQ-SIDE-0004") {
    // An exit: collect what it wrote to stderr and its status before composing the diagnostic.
    drain_stderr(1000);
    std::optional<int> st;
    if (pid_ > 0) {
      switch (wait_exited(pid_, std::chrono::milliseconds(2000))) {
        case Child::Exited:
          st = finish_group(pid_);
          break;
        case Child::Gone:
          pid_ = -1;  // reaped elsewhere: its group id may be reused, so no group kill
          break;
        case Child::Running:
          break;
      }
    }
    std::string tail;
    for (const std::string& l : stderr_tail_) {
      tail += (tail.empty() ? "" : "\n") + l;
    }
    if (st) {
      pid_ = -1;
    }
    message = "exited with status " +
              (st ? status_text(*st) : std::string(pid_ > 0 ? "unknown (still running)" : "unknown")) +
              "; last stderr: " + tail;
  }
  std::string text = "sidecar " + id() + (code == "VQ-SIDE-0004" ? " " : ": ") + message;
  OVT_LOG_CODE(ovt::log::Level::Error, kModule, code, "{}", text);
  diagnostics_.push_back({std::string(code), 2, text});
  stop(/*graceful=*/false);
  return Result<json>::error(status, std::string(code) + " " + text);
}

void SidecarHost::stderr_bytes(std::string_view bytes) {
  stderr_lines_.feed(bytes);
  if (stderr_lines_.overflowed()) {
    stderr_lines_ = LineReader{};  // an overlong stderr line is dropped, never fatal
  }
  while (auto line = stderr_lines_.next()) {
    OVT_LOG(ovt::log::Level::Info, kModule, "sidecar {}: {}", id(), *line);
    stderr_tail_.push_back(std::move(*line));
    if (stderr_tail_.size() > kStderrTailLines) {
      stderr_tail_.pop_front();
    }
  }
}

void SidecarHost::drain_stderr(int timeout_ms) {
  std::array<char, 65536> buf{};
  const auto end = Clock::now() + std::chrono::milliseconds(timeout_ms);
  while (stderr_fd_ >= 0 && Clock::now() < end) {
    pollfd p{stderr_fd_, POLLIN, 0};
    if (::poll(&p, 1, 50) <= 0) {
      continue;  // nothing yet: the child may still be writing its last words
    }
    const ssize_t r = ::read(stderr_fd_, buf.data(), buf.size());
    if (r <= 0) {
      close_fd(stderr_fd_);
    } else {
      stderr_bytes({buf.data(), static_cast<size_t>(r)});
    }
  }
  if (!stderr_lines_.partial().empty()) {
    stderr_bytes("\n");
  }
}

void SidecarHost::kill_group() {
  if (pid_ <= 0) {
    return;
  }
  Child c = wait_exited(pid_, std::chrono::milliseconds(0));
  if (c == Child::Running) {
    (void)::kill(-pid_, SIGTERM);
    c = wait_exited(pid_, options_.term_grace);
  }
  if (c == Child::Running) {
    (void)::kill(-pid_, SIGKILL);
    c = wait_exited(pid_, std::chrono::milliseconds(10000));
  }
  if (c == Child::Exited) {
    (void)finish_group(pid_);
  } else {
    OVT_LOG(ovt::log::Level::Warn, kModule, "sidecar {}: pid {} {}", id(), pid_,
            c == Child::Gone ? "was reaped elsewhere; group kill skipped" : "survived SIGKILL for 10 s; left unreaped");
  }
  pid_ = -1;
}

void SidecarHost::stop(bool graceful) {
  if (pid_ > 0) {
    if (graceful && io_fd_ >= 0) {
      const std::string quit = to_line({{"cmd", "quit"}});
      (void)::send(io_fd_, quit.data(), quit.size(), kSendFlags);  // best effort: never blocks
      if (const Child c = wait_exited(pid_, options_.quit_grace); c != Child::Running) {
        if (c == Child::Exited) {
          (void)finish_group(pid_);
        }
        pid_ = -1;
      }
    }
    kill_group();
  }
  close_fd(io_fd_);
  close_fd(stderr_fd_);
  in_flight_.clear();
  configured_ = false;
  release_shm();
}

void SidecarHost::release_shm() {
  for (auto* set : {&ref_, &dist_, &map_}) {
    for (auto& o : *set) {
      o.reset();
    }
  }
  ledger_.reset();  // after the objects: the entry must outlive them
}

}  // namespace ovt::metrics::sidecar
