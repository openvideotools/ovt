// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/io.h entry points (chapter 12 §12.3.6, chapter 7 §7.1.3, WI-1.101): thin noexcept wrappers around
// ovt::io::RandomAccessFile. Exceptions never cross the ABI (§12.3.1 rule 8).
// SPEC-ASSUMPTION(#110): both opens use OpenMode::Pread; ovt_file_open_fd dup()s a borrowed fd; an
// IoError maps to its own code (INVALID_ARG, IO or UNSUPPORTED).
// WI-1.513 (#1362): ovt_file_open_memory wraps the caller's bytes in an ovt::io::MemoryFile, copied or borrowed.

#if defined(__APPLE__)
#include <sys/fcntl.h>  // macOS declares open(2), fcntl(2) and the O_/F_ constants here
#else
#include <fcntl.h>
#endif
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <utility>

#include "api/last_error.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/io.h"
#include "ovt/status.h"

namespace {

// Runs `fn` and turns any exception into an ovt_status, recording it as the thread's last error (§12.3.3).
template <class Fn>
ovt_status guarded(Fn&& fn) noexcept {
  return ovt::api::guarded("io", std::forward<Fn>(fn));
}

void close_fd(int fd) noexcept {
  ::close(fd);
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_file_open(const char* path, ovt_File** out) noexcept {
  ovt::api::clear_last_error();
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  if (path == nullptr || *path == '\0') {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    auto file = ovt::io::RandomAccessFile::open(path, ovt::io::OpenMode::Pread);
    auto handle = std::make_unique<ovt_File>(ovt_File{std::move(file)});
    *out = handle.release();
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_file_open_fd(int fd, uint64_t size, int take_ownership, const char* display_name,
                                    ovt_File** out) noexcept {
  ovt::api::clear_last_error();
  if (out == nullptr || fd < 0) {
    if (take_ownership != 0 && fd >= 0) {
      close_fd(fd);  // ownership passes at the call, even when the call fails
    }
    if (out != nullptr) {
      *out = nullptr;
    }
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;

  // Name the caller's descriptor, not the duplicate made below.
  std::string name;
  try {
    name = display_name != nullptr ? std::string(display_name) : std::string();
    if (name.empty()) {
      name = "fd:" + std::to_string(fd);
    }
  } catch (...) {  // std::bad_alloc
    if (take_ownership != 0) {
      close_fd(fd);
    }
    return OVT_E_NOMEM;
  }

  int owned = fd;
  if (take_ownership == 0) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): fcntl(2) is variadic
    owned = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (owned < 0) {
      return OVT_E_IO;  // EBADF (a closed descriptor) or EMFILE
    }
  }
  return guarded([&] {
    // open_fd closes `owned` if it throws; the RandomAccessFile closes it if allocating the handle throws.
    auto file = ovt::io::RandomAccessFile::open_fd(owned, size, true, std::move(name), ovt::io::OpenMode::Pread);
    auto handle = std::make_unique<ovt_File>(ovt_File{std::move(file)});
    *out = handle.release();
    return OVT_OK;
  });
}

OVT_API ovt_status ovt_file_open_memory(const uint8_t* data, size_t size, int copy, ovt_File** out) noexcept {
  ovt::api::clear_last_error();
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  if ((data == nullptr && size > 0) || copy < 0 || copy > 1) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    // SPEC-ASSUMPTION(#1362): the display name is "memory:<size>"; an empty span is a valid (empty) file.
    const std::span<const uint8_t> bytes(size > 0 ? data : nullptr, size);
    std::string name = "memory:" + std::to_string(size);
    std::unique_ptr<ovt::io::RandomAccessFile> file;
    if (copy != 0) {
      file = std::make_unique<ovt::io::MemoryFile>(bytes, std::move(name));
    } else {
      file = std::make_unique<ovt::io::MemoryFile>(ovt::io::MemoryFile::Borrow{}, bytes, std::move(name));
    }
    auto handle = std::make_unique<ovt_File>(ovt_File{std::move(file)});
    *out = handle.release();
    return OVT_OK;
  });
}

OVT_API uint64_t ovt_file_size(const ovt_File* file) noexcept {
  return file != nullptr ? file->file->size() : 0;
}

OVT_API ovt_status ovt_file_read(ovt_File* file, uint64_t offset, uint8_t* dst, size_t len, size_t* out_read) noexcept {
  ovt::api::clear_last_error();
  if (out_read != nullptr) {
    *out_read = 0;
  }
  if (file == nullptr || (dst == nullptr && len > 0)) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    const size_t n = file->file->read(offset, len, dst);
    if (out_read != nullptr) {
      *out_read = n;
    }
    return OVT_OK;
  });
}

OVT_API const char* ovt_file_display_name(const ovt_File* file) noexcept {
  return file != nullptr ? file->file->info().display_name.c_str() : nullptr;
}

OVT_API void ovt_file_close(ovt_File* file) noexcept {
  delete file;  // NOLINT(cppcoreguidelines-owning-memory): the handle came from unique_ptr::release()
}

}  // extern "C"
