// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The mode a newly created file gets (0666 under the process umask). Exports are written to a QTemporaryFile, which
// creates 0600, and renamed over the target; they then take this mode, as a file opened for writing would have
// (#1279 review follow-up).

#ifndef OVT_APP_PLATFORM_FILE_MODE_H
#define OVT_APP_PLATFORM_FILE_MODE_H

#include <QFileDevice>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/stat.h>

#include <array>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#endif

namespace ovt::app {

#if defined(__unix__) || defined(__APPLE__)
namespace detail {

// The umask capture_umask() read at startup; 022 until then (the usual default).
inline mode_t& startup_umask() {
  static mode_t mask = 022;
  return mask;
}

// Linux (Android included) reports the umask in /proc/self/status, which reads it without changing it.
inline std::optional<mode_t> proc_umask() {
#if defined(__linux__)
  std::ifstream status("/proc/self/status");
  for (std::string line; std::getline(status, line);) {
    if (line.starts_with("Umask:")) {
      return static_cast<mode_t>(std::stoul(line.substr(6), nullptr, 8));
    }
  }
#endif
  return std::nullopt;
}

}  // namespace detail

// Reads the process umask once. Call it at the top of main(): without /proc/self/status, reading it means setting it
// and restoring it, and a file another thread created in between would get the wrong mode.
inline void capture_umask() {
  if (const auto m = detail::proc_umask()) {
    detail::startup_umask() = *m;
    return;
  }
  const mode_t m = ::umask(022);
  ::umask(m);
  detail::startup_umask() = m;
}

// The process umask: /proc/self/status where there is one, else the value capture_umask() read at startup.
inline mode_t process_umask() {
  return detail::proc_umask().value_or(detail::startup_umask());
}

// 0666 & ~umask as Qt permissions (the Owner and User bits alike).
inline QFileDevice::Permissions new_file_permissions(mode_t umask) {
  const mode_t allowed = 0666 & ~umask;
  QFileDevice::Permissions p;
  using P = QFileDevice::Permissions;
  const std::array<std::pair<mode_t, P>, 6> bits{{
      {S_IRUSR, P(QFileDevice::ReadOwner) | QFileDevice::ReadUser},
      {S_IWUSR, P(QFileDevice::WriteOwner) | QFileDevice::WriteUser},
      {S_IRGRP, P(QFileDevice::ReadGroup)},
      {S_IWGRP, P(QFileDevice::WriteGroup)},
      {S_IROTH, P(QFileDevice::ReadOther)},
      {S_IWOTH, P(QFileDevice::WriteOther)},
  }};
  for (const auto& [bit, perm] : bits) {
    if ((allowed & bit) != 0) {
      p |= perm;
    }
  }
  return p;
}

// The mode of a new file under the process umask.
inline QFileDevice::Permissions new_file_permissions() {
  return new_file_permissions(process_umask());
}
#else
inline void capture_umask() {}

// No umask: read and write for the owner.
inline QFileDevice::Permissions new_file_permissions() {
  return QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser;
}
#endif

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_FILE_MODE_H
