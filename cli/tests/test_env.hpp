// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The environment the in-process CLI tests give ovt::cli::Context (#1555). The tests stay independent of the
// developer's or runner's environment (no OVT_THREADS, OVT_LOG_LEVEL, HOME, ...), except for OVT_CACHE_DIR: CTest
// sets it to a folder of the build tree (the `default` test preset), so `ovt index` and the other commands that
// open the cache through Globals::cache_dir use that folder instead of a default cache root that persists between
// runs (on the self-hosted Mac Mini, /Library/Caches/org.openvideotools.ovt/ when HOME is not passed on).

#ifndef OVT_CLI_TESTS_TEST_ENV_HPP
#define OVT_CLI_TESTS_TEST_ENV_HPP

#include <cstdlib>
#include <optional>
#include <string>

namespace ovt::cli::testing {

/// Context::getenv for a test: OVT_CACHE_DIR from the process environment when it is set, nothing else.
inline std::optional<std::string> isolated_getenv(const std::string& name) {
  if (name != "OVT_CACHE_DIR") {
    return std::nullopt;
  }
  const char* v = std::getenv(name.c_str());  // NOLINT(concurrency-mt-unsafe): read before the command runs
  return v != nullptr && *v != '\0' ? std::optional<std::string>(v) : std::nullopt;
}

}  // namespace ovt::cli::testing

#endif  // OVT_CLI_TESTS_TEST_ENV_HPP
