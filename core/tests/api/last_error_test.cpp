// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.511b acceptance test 3: the boundary guard of chapter 12 §12.3.1 rule 8 records a library error as API-0004
// with its own status and text, and the next call that enters the guard on the same thread clears it, including
// calls that fail an argument check before reaching the module and entry points that WI-1.511 left unguarded.
// Links libovt_core alone, through the exported C API.

#include <unistd.h>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "ovt/ovt.h"

namespace {

// The last error's JSON without its whitespace (ovt_last_error_json() is the pretty §6.8.1 text).
std::string json() {
  std::string text;
  for (const char c : std::string_view{ovt_last_error_json()}) {
    if (c != ' ' && c != '\n') {
      text.push_back(c);
    }
  }
  return text;
}

// Leaves an IoError (API-0004) as the calling thread's last error.
void fail_open() {
  ovt_File* file = nullptr;
  REQUIRE(ovt_file_open("/nonexistent/ovt-last-error-test/missing.bin", &file) == OVT_E_IO);
  REQUIRE(file == nullptr);
  REQUIRE(json().find("\"code\":\"API-0004\"") != std::string::npos);
}

}  // namespace

TEST_CASE("last error: ovt_file_open on a missing path is API-0004 with the IoError text", "[fast][api]") {
  fail_open();
  REQUIRE(ovt_last_error().size > 0);
  REQUIRE(json().find("\"severity\":\"Error\"") != std::string::npos);
  REQUIRE(json().find("missing.bin") != std::string::npos);

  SECTION("reading the last error does not clear it") {
    const std::string first = ovt_last_error_json();
    REQUIRE(std::string(ovt_last_error_json()) == first);
  }
  SECTION("a following successful call clears it") {
    const auto path =
        std::filesystem::temp_directory_path() / ("ovt_last_error_test_" + std::to_string(::getpid()) + ".bin");
    std::ofstream(path, std::ios::binary) << "ovt";
    ovt_File* file = nullptr;
    REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
    REQUIRE(ovt_last_error().size == 0);
    REQUIRE(json() == "null");
    ovt_file_close(file);
    std::filesystem::remove(path);
  }
}

TEST_CASE("last error: every guarded entry point clears it on entry", "[fast][api]") {
  SECTION("a call rejected by its argument check") {
    fail_open();
    ovt_Container* container = nullptr;
    REQUIRE(ovt_container_open(nullptr, &container) == OVT_E_INVALID_ARG);
    REQUIRE(json() == "null");
  }
  SECTION("ovt_stream_open with a NULL container") {
    fail_open();
    ovt_Stream* stream = nullptr;
    REQUIRE(ovt_stream_open(nullptr, 0, &stream) == OVT_E_INVALID_ARG);
    REQUIRE(json() == "null");
  }
  SECTION("the cache defaults") {
    fail_open();
    const int enabled = ovt_cache_enabled();
    REQUIRE(json() == "null");
    fail_open();
    REQUIRE(ovt_cache_set_enabled(enabled) == OVT_OK);
    REQUIRE(json() == "null");
  }
  SECTION("the jobs entry points") {
    fail_open();
    ovt_Job* job = nullptr;
    REQUIRE(ovt_job_create(&job) == OVT_OK);
    REQUIRE(json() == "null");
    fail_open();
    ovt_job_reset(job);
    REQUIRE(json() == "null");
    ovt_job_free(job);
  }
  SECTION("the log level") {
    fail_open();
    ovt_set_log_level(OVT_LOG_WARN);
    REQUIRE(json() == "null");
  }
}

// SPEC-ASSUMPTION(#1671): the §12.3.7 slice rule names both numbers in the last error.
TEST_CASE("last error: a sample-table slice past the last sample is INVALID_ARG and names the counts", "[fast][api]") {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / ("ovt-last-error-slice-" + std::to_string(getpid()) + ".y4m");
  {
    std::ofstream out(path, std::ios::binary);
    const std::string_view frame = "FRAME\n\x10\x10\x10\x10\x80\x80";
    out << "YUV4MPEG2 W2 H2 F25:1 Ip A1:1 C420\n" << frame << frame;
  }
  ovt_File* file = nullptr;
  REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
  ovt_Container* c = nullptr;
  REQUIRE(ovt_container_open(file, &c) == OVT_OK);
  ovt_Buffer table{};
  REQUIRE(ovt_container_sample_table(c, 0, 3, 0, &table) == OVT_E_INVALID_ARG);
  REQUIRE(table.data == nullptr);
  REQUIRE(json().find("first3ispastthetrack's2samples") != std::string::npos);  // json() strips spaces
  REQUIRE(ovt_container_sample_table(c, 0, 2, 0, &table) == OVT_OK);  // at the end: empty table, last error cleared
  ovt_buffer_free(&table);
  REQUIRE(json() == "null");
  ovt_container_close(c);
  ovt_file_close(file);
  std::filesystem::remove(path);
}
