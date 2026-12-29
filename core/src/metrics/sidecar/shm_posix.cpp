// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// POSIX shared-memory frames of the sidecar protocol (chapter 9 §9.7.3, §9.7.4; WI-4.304 steps 4 and 5).
//
// Names are "/ovt-<pid>-<job>-<role>-<slot>". The longest a host can make is "/ovt-" + 7 pid digits (Linux pid_max
// is at most 2^22) + "-" + 10 job digits + "-dist-1" = 30 characters, inside macOS's PSHMNAMLEN of 31; create()
// still refuses a longer name rather than let macOS fail with ENAMETOOLONG later.
//
// Stale objects: a host that crashed leaves its objects behind, and macOS has no way to list shm objects. So every
// host job first creates a ledger entry "<pid>-<job>" in a private per-user directory and holds an exclusive flock()
// on it while it owns objects; sweep_stale_shm() takes the objects of entries whose lock is free. A lock, unlike
// kill(pid, 0), also tells a live host in another pid namespace (Flatpak --device=shm, a container with --ipc=host)
// from a dead one, and is immune to pid reuse.
// §9.7.3 ledger paragraph (#1350, rc121), with Reviewer C's two conditions.

#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "metrics/sidecar/sidecar_host.h"
#include "ovt/status.h"

namespace ovt::metrics::sidecar {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxShmName = 31;  // macOS PSHMNAMLEN; Linux allows NAME_MAX (255)
constexpr size_t kAlign = 64;
constexpr std::array<std::string_view, 3> kRoles = {"ref", "dist", "map"};

constexpr size_t align_up(size_t v) noexcept {
  return (v + kAlign - 1) / kAlign * kAlign;
}

// strerror() is not thread-safe; the generic category's message is.
std::string errno_text(int err) {
  return std::error_code(err, std::generic_category()).message();
}

// "<pid>-<job>[-...]" → (pid, job), or nullopt.
std::optional<std::pair<pid_t, uint32_t>> pid_job(std::string_view s) noexcept {
  pid_t pid = 0;
  uint32_t job = 0;
  const char* end =
      s.data() + s.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): a [first, last) range
  const auto a = std::from_chars(s.data(), end, pid);
  if (a.ec != std::errc{} || a.ptr == end || *a.ptr != '-' || pid <= 0) {
    return std::nullopt;
  }
  const auto b = std::from_chars(a.ptr + 1, end, job);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  if (b.ec != std::errc{} || (b.ptr != end && *b.ptr != '-')) {
    return std::nullopt;
  }
  return std::make_pair(pid, job);
}

std::string base_dir() {
#ifdef __APPLE__
  std::array<char, 1024> buf{};
  const size_t n = ::confstr(_CS_DARWIN_USER_TEMP_DIR, buf.data(), buf.size());
  if (n > 0 && n <= buf.size()) {
    return std::string(buf.data()) + "/ovt-shm";
  }
#else
  const char* xdg = std::getenv("XDG_RUNTIME_DIR");  // NOLINT(concurrency-mt-unsafe): read-only lookup
  if (xdg != nullptr && std::string_view(xdg).starts_with('/')) {
    return std::string(xdg) + "/ovt-shm";
  }
#endif
  std::error_code ec;
  fs::path tmp = fs::temp_directory_path(ec);
  if (ec) {
    tmp = "/tmp";
  }
  return (tmp / ("ovt-shm-" + std::to_string(::getuid()))).string();
}

// Takes the entry's lock without waiting; the descriptor (to unlock by closing) or -1. After the lock, the file must
// still be the one at `path`: another sweeper may have taken, emptied and unlinked it between our open() and flock(),
// and a new host with the same "<pid>-<job>" may already have created a fresh entry there.
int lock_entry(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);  // NOLINT(cppcoreguidelines-pro-type-vararg)
  if (fd < 0) {
    return -1;
  }
  struct stat st{};
  struct stat now{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || ::flock(fd, LOCK_EX | LOCK_NB) != 0 ||
      ::lstat(path.c_str(), &now) != 0 || now.st_dev != st.st_dev || now.st_ino != st.st_ino) {
    ::close(fd);
    return -1;
  }
  return fd;
}

}  // namespace

std::string shm_name(pid_t pid, uint32_t job, std::string_view role, int slot) {
  return "/ovt-" + std::to_string(pid) + "-" + std::to_string(job) + "-" + std::string(role) + "-" +
         std::to_string(slot);
}

Result<void> private_dir(const std::string& path) {
  if (::mkdir(path.c_str(), S_IRWXU) != 0 && errno != EEXIST) {
    return Result<void>::error(OVT_E_IO, "cannot create ledger directory " + path + ": " + errno_text(errno));
  }
  struct stat st{};
  if (::lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
    return Result<void>::error(
        OVT_E_IO, "ledger directory " + path + " is not a private directory of this user (symlink, owner or mode)");
  }
  return Result<void>::ok();
}

namespace {

// set_ledger_dir_for_tests(): a test process's own ledger, so that other processes' sweeps never see what it plants.
struct LedgerDirOverride {
  std::mutex mutex;
  std::string dir;  // empty: base_dir()
};

LedgerDirOverride& ledger_dir_override() {
  static LedgerDirOverride o;
  return o;
}

// set_acquire_gap_hook_for_tests(): runs inside acquire(), between open() and flock().
struct AcquireGapHook {
  std::mutex mutex;
  std::function<void()> hook;
};

AcquireGapHook& acquire_gap_hook() {
  static AcquireGapHook h;
  return h;
}

void run_acquire_gap_hook() {
  std::function<void()> hook;
  {
    auto& h = acquire_gap_hook();
    const std::scoped_lock lock(h.mutex);
    hook = h.hook;
  }
  if (hook) {
    hook();
  }
}

constexpr int kAcquireAttempts = 3;

}  // namespace

void set_acquire_gap_hook_for_tests(std::function<void()> hook) {
  auto& h = acquire_gap_hook();
  const std::scoped_lock lock(h.mutex);
  h.hook = std::move(hook);
}

void set_ledger_dir_for_tests(std::string dir) {
  auto& o = ledger_dir_override();
  const std::scoped_lock lock(o.mutex);
  o.dir = std::move(dir);
}

namespace {

std::string chosen_dir() {
  auto& o = ledger_dir_override();
  const std::scoped_lock lock(o.mutex);
  return o.dir.empty() ? base_dir() : o.dir;
}

}  // namespace

Result<std::string> ledger_dir() {
  std::string dir = chosen_dir();
  if (auto r = private_dir(dir); !r) {
    return Result<std::string>::error(r.status(), r.message());
  }
  return Result<std::string>::ok(std::move(dir));
}

Result<std::unique_ptr<LedgerEntry>> LedgerEntry::acquire(pid_t pid, uint32_t job) {
  using R = Result<std::unique_ptr<LedgerEntry>>;
  auto dir = ledger_dir();
  if (!dir) {
    return R::error(dir.status(), dir.message());
  }
  std::string path = dir.value() + "/" + std::to_string(pid) + "-" + std::to_string(job);
  // A sweeper in another process may open our new entry between our open() and flock(), find its lock free and no
  // objects, and unlink it (#1883). Only a lock on the inode that is still at `path` protects the objects, so that
  // case is retried with a fresh entry: up to kAcquireAttempts in all. On a retry the sweeper may still be removing
  // the old file, so EEXIST is retried too; on the first attempt it is an error as before.
  for (int attempt = 1;; ++attempt) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open() is variadic
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (fd < 0) {
      const int err = errno;
      if (err == EEXIST && attempt > 1 && attempt < kAcquireAttempts) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      return R::error(OVT_E_IO, "cannot create ledger entry " + path + ": " + errno_text(err));
    }
    run_acquire_gap_hook();
    struct stat held{};
    struct stat named{};
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::fstat(fd, &held) == 0 && ::lstat(path.c_str(), &named) == 0 &&
        held.st_ino == named.st_ino && held.st_dev == named.st_dev) {
      return R::ok(std::unique_ptr<LedgerEntry>(new LedgerEntry(pid, job, std::move(path), fd)));
    }
    ::close(fd);
    if (attempt == kAcquireAttempts) {
      return R::error(OVT_E_IO, "ledger entry " + path + " was taken by another process " +
                                    std::to_string(kAcquireAttempts) + " times");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

LedgerEntry::~LedgerEntry() {
  ::unlink(path_.c_str());  // while still locked, so no sweeper sees a free entry with live objects
  ::close(fd_);
}

Result<std::unique_ptr<ShmObject>> ShmObject::create(const LedgerEntry& owner, std::string_view role, int slot,
                                                     size_t size) {
  using R = Result<std::unique_ptr<ShmObject>>;
  std::string name = shm_name(owner.pid(), owner.job(), role, slot);
  if (name.size() > kMaxShmName) {
    return R::error(OVT_E_INVALID_ARG, "shared-memory name " + name + " is longer than 31 characters");
  }
  if (size == 0) {
    return R::error(OVT_E_INVALID_ARG, "shared-memory object " + name + " of size 0");
  }
  // O_EXCL: a leftover object of the same name is never reused with stale contents. Another user's object under a
  // guessed name cannot be unlinked (sticky /dev/shm), so the retry fails too and the job is refused. Frames the host
  // writes are created read-only (0400; our own descriptor stays O_RDWR), so a child can open them only O_RDONLY and
  // cannot ftruncate() them under the host's memcpy; only the map, which the child fills, is 0600.
  const mode_t mode = role == "map" ? S_IRUSR | S_IWUSR : S_IRUSR;
  int fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, mode);
  if (fd < 0 && errno == EEXIST) {
    (void)::shm_unlink(name.c_str());
    fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, mode);
  }
  if (fd < 0) {
    return R::error(OVT_E_IO, "shm_open(" + name + "): " + errno_text(errno));
  }
  if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
    const int err = errno;
    ::close(fd);
    (void)::shm_unlink(name.c_str());
    return R::error(err == ENOMEM || err == ENOSPC ? OVT_E_NOMEM : OVT_E_IO,
                    "ftruncate(" + name + "): " + errno_text(err));
  }
  void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) {
    const int err = errno;
    ::close(fd);
    (void)::shm_unlink(name.c_str());
    return R::error(OVT_E_NOMEM, "mmap(" + name + "): " + errno_text(err));
  }
  return R::ok(std::unique_ptr<ShmObject>(new ShmObject(std::move(name), static_cast<uint8_t*>(p), size, fd)));
}

Result<size_t> ShmObject::read(std::span<uint8_t> out) const {
  const size_t n = std::min(out.size(), size_);
#ifdef __linux__
  // pread() on the descriptor, not the mapping: an object the child shrank gives a short read instead of SIGBUS.
  size_t got = 0;
  while (got < n) {
    const ssize_t r = ::pread(fd_, out.subspan(got).data(), n - got, static_cast<off_t>(got));
    if (r < 0 && errno == EINTR) {
      continue;
    }
    if (r <= 0) {
      break;
    }
    got += static_cast<size_t>(r);
  }
#else
  // macOS: shm objects support neither read() nor a second ftruncate(), so a sized object cannot shrink.
  std::copy_n(data_, n, out.begin());
  const size_t got = n;
#endif
  if (got < n) {
    return Result<size_t>::error(OVT_E_IO,
                                 "shared-memory object " + name_ + " is shorter than " + std::to_string(n) + " bytes");
  }
  return Result<size_t>::ok(got);
}

ShmObject::~ShmObject() {
  ::munmap(data_, size_);
  ::close(fd_);
  (void)::shm_unlink(name_.c_str());
}

bool ShmObject::intact() const noexcept {
  struct stat st{};
  return ::fstat(fd_, &st) == 0 && st.st_size >= static_cast<off_t>(size_);
}

size_t sweep_stale_shm() {
  size_t removed = 0;
  const auto dir = ledger_dir();
  if (!dir) {
    return 0;
  }
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir.value(), ec)) {
    const std::string file = entry.path().filename().string();
    const auto id = pid_job(file);
    if (!id) {
      continue;  // not an entry
    }
    const auto [pid, job] = *id;
    const int fd = lock_entry(entry.path().string());
    if (fd < 0) {
      continue;  // held by a live host, whatever its pid namespace
    }
    for (const std::string_view role : kRoles) {
      for (int slot = 0; slot < 2; ++slot) {
        removed += ::shm_unlink(shm_name(pid, job, role, slot).c_str()) == 0 ? 1U : 0U;
      }
    }
    ::unlink(entry.path().c_str());
    ::close(fd);
  }
  // There is deliberately no pass over /dev/shm for objects without a ledger entry: such an object may belong to a
  // live host in another container or pid namespace whose ledger is elsewhere, and no age limit is safe against a
  // long job. Every OVT host writes a ledger entry, so its own crashes are covered above; an object with no entry
  // (an older build, or a ledger directory that was deleted) stays until reboot (#1350).
  return removed;
}

size_t frame_object_size(const ovt_MetricPlanes& planes) {
  size_t size = sizeof(ShmFrameHeader);
  for (uint32_t p = 0; p < planes.planes && p < 3; ++p) {
    size = align_up(size) + (align_up(size_t{planes.width[p]} * planes.sample_bytes) * planes.height[p]);
  }
  return size;
}

Result<void> write_frame(ShmObject& object, const ovt_MetricPlanes& planes, uint32_t frame_number) {
  if (planes.planes < 1 || planes.planes > 3 || frame_object_size(planes) > object.size() ||
      frame_object_size(planes) > UINT32_MAX) {
    return Result<void>::error(OVT_E_INVALID_ARG, "frame does not fit shared-memory object " + object.name());
  }
  ShmFrameHeader h{};
  std::memcpy(h.magic.data(), "OVTSHM01", h.magic.size());
  h.width = planes.width[0];
  h.height = planes.height[0];
  h.planes = planes.planes;
  h.sample_format = planes.sample_format;
  h.bit_depth = planes.bit_depth;
  h.domain = planes.domain;
  h.frame_number = frame_number;
  if (planes.planes == 1) {
    h.chroma_format = 0;
  } else {
    // ovt_MetricPlanes has no chroma field, so the format follows from the sizes. A 1-pixel dimension is the same
    // subsampled or not and counts as subsampled.
    const bool sub_w = planes.width[1] == (planes.width[0] + 1) / 2;
    const bool sub_h = planes.height[1] == (planes.height[0] + 1) / 2;
    h.chroma_format = sub_w ? (sub_h ? 1 : 2) : 3;
  }
  const std::span<uint8_t> dst(object.data(), object.size());
  size_t offset = sizeof(ShmFrameHeader);
  for (uint32_t p = 0; p < planes.planes; ++p) {
    const size_t row = size_t{planes.width[p]} * planes.sample_bytes;
    const size_t stride = align_up(row);
    offset = align_up(offset);
    h.plane_offset.at(p) = static_cast<uint32_t>(offset);
    h.plane_stride.at(p) = static_cast<uint32_t>(stride);
    if (planes.data[p] == nullptr || planes.stride_bytes[p] < 0 ||
        static_cast<uint64_t>(planes.stride_bytes[p]) < row) {
      return Result<void>::error(OVT_E_INVALID_ARG, "plane " + std::to_string(p) + " has no data or a short stride");
    }
    const auto src_stride = static_cast<size_t>(planes.stride_bytes[p]);
    const size_t h_rows = planes.height[p];
    const std::span<const uint8_t> src(planes.data[p], h_rows == 0 ? 0 : (src_stride * (h_rows - 1)) + row);
    for (size_t y = 0; y < h_rows; ++y) {
      std::memcpy(dst.subspan(offset + (y * stride), row).data(), src.subspan(y * src_stride, row).data(), row);
    }
    offset += stride * planes.height[p];
  }
  std::memcpy(object.data(), &h, sizeof h);
  return Result<void>::ok();
}

}  // namespace ovt::metrics::sidecar
