// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// POSIX shared-memory frames of the sidecar protocol (chapter 9 §9.7.3, §9.7.4; WI-4.304 steps 4 and 5).
//
// Names are "/ovt-<pid>-<job>-<role>-<slot>". The longest a host can make is "/ovt-" + 7 pid digits (Linux pid_max
// is at most 2^22) + "-" + 10 job digits + "-dist-1" = 30 characters, inside macOS's PSHMNAMLEN of 31; create()
// still refuses a longer name rather than let macOS fail with ENAMETOOLONG later.
//
// Stale objects: a host that crashed leaves its objects behind. Linux lists them in /dev/shm; macOS has no way to
// list shm objects, so every host also writes a ledger file "<pid>-<job>" under <tmp>/ovt-shm-<uid>/ while it owns
// objects. sweep_stale_shm() unlinks the objects of every ledger entry and /dev/shm object whose pid is dead.
// SPEC-ASSUMPTION(#1350): the ledger is how the start-up sweep of §9.7.4 finds stale objects on macOS.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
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

bool pid_alive(pid_t pid) noexcept {
  return pid > 0 && (::kill(pid, 0) == 0 || errno != ESRCH);
}

fs::path ledger_dir() {
  std::error_code ec;
  fs::path tmp = fs::temp_directory_path(ec);
  if (ec) {
    tmp = "/tmp";
  }
  return tmp / ("ovt-shm-" + std::to_string(::getuid()));
}

// "<pid>-..." → pid, or 0 when the text does not start with digits and a '-'.
pid_t leading_pid(std::string_view s) noexcept {
  pid_t pid = 0;
  size_t i = 0;
  for (; i < s.size() && i < 10 && s[i] >= '0' && s[i] <= '9'; ++i) {
    pid = (pid * 10) + (s[i] - '0');
  }
  return (i > 0 && i < s.size() && s[i] == '-') ? pid : 0;
}

}  // namespace

std::string shm_name(pid_t pid, uint32_t job, std::string_view role, int slot) {
  return "/ovt-" + std::to_string(pid) + "-" + std::to_string(job) + "-" + std::string(role) + "-" +
         std::to_string(slot);
}

Result<std::unique_ptr<ShmObject>> ShmObject::create(std::string name, size_t size) {
  using R = Result<std::unique_ptr<ShmObject>>;
  if (name.size() > kMaxShmName || name.size() < 2 || name[0] != '/') {
    return R::error(OVT_E_INVALID_ARG, "shared-memory name " + name + " is not /<name> of at most 31 characters");
  }
  if (size == 0) {
    return R::error(OVT_E_INVALID_ARG, "shared-memory object " + name + " of size 0");
  }
  // O_EXCL: a leftover object of the same name (a recycled pid) is never reused with stale contents.
  int fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
  if (fd < 0 && errno == EEXIST) {
    (void)::shm_unlink(name.c_str());
    fd = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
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
  ::close(fd);
  if (p == MAP_FAILED) {
    const int err = errno;
    (void)::shm_unlink(name.c_str());
    return R::error(OVT_E_NOMEM, "mmap(" + name + "): " + errno_text(err));
  }
  return R::ok(std::unique_ptr<ShmObject>(new ShmObject(std::move(name), static_cast<uint8_t*>(p), size)));
}

ShmObject::~ShmObject() {
  ::munmap(data_, size_);
  (void)::shm_unlink(name_.c_str());
}

void ledger_add(pid_t pid, uint32_t job) {
  std::error_code ec;
  const fs::path dir = ledger_dir();
  fs::create_directories(dir, ec);
  std::ofstream((dir / (std::to_string(pid) + "-" + std::to_string(job))).string()).put('\n');
}

void ledger_remove(pid_t pid, uint32_t job) {
  std::error_code ec;
  fs::remove(ledger_dir() / (std::to_string(pid) + "-" + std::to_string(job)), ec);
}

size_t sweep_stale_shm() {
  size_t removed = 0;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(ledger_dir(), ec)) {
    const std::string file = entry.path().filename().string();
    const pid_t pid = leading_pid(file);
    if (pid == 0 || pid_alive(pid)) {
      continue;
    }
    uint32_t job = 0;
    const std::string_view rest = std::string_view(file).substr(file.find('-') + 1);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): from_chars takes a [first, last) range
    if (std::from_chars(rest.data(), rest.data() + rest.size(), job).ec != std::errc{}) {
      continue;
    }
    for (const std::string_view role : kRoles) {
      for (int slot = 0; slot < 2; ++slot) {
        removed += ::shm_unlink(shm_name(pid, job, role, slot).c_str()) == 0 ? 1U : 0U;
      }
    }
    std::error_code rm;
    fs::remove(entry.path(), rm);
  }
#ifdef __linux__
  for (const auto& entry : fs::directory_iterator("/dev/shm", ec)) {
    const std::string file = entry.path().filename().string();
    if (file.rfind("ovt-", 0) != 0) {
      continue;
    }
    const pid_t pid = leading_pid(std::string_view(file).substr(4));
    if (pid != 0 && !pid_alive(pid)) {
      removed += ::shm_unlink(("/" + file).c_str()) == 0 ? 1U : 0U;
    }
  }
#endif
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
