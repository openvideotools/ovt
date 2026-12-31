// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ABI facts of the C API (chapter 12 §12.3.1 rule 7, §12.3.2, §12.3.3; WI-1.511). This translation unit includes the
// umbrella header as C++ under ovt::flags (-Wall -Wextra -Wpedantic -Werror): compiling it is acceptance test 3.
// It links libovt_core alone, so every call below goes through the exported C surface.

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>

#include "ovt/ovt.h"

// ---- Layout: value types and the struct_size rule (rule 7) --------------------------------------------------------
static_assert(sizeof(void*) == 8, "every OVT target is 64-bit (chapter 0 D5); the sizes below are 64-bit sizes");
static_assert(sizeof(ovt_Buffer) == 16, "ovt_Buffer {data,size} is a frozen value type");
static_assert(sizeof(ovt_FrameId) == 8, "ovt_FrameId {decode_index,display_index} is a frozen value type");

#define OVT_RULE7(T, size)                                                                           \
  static_assert(offsetof(T, struct_size) == 0, #T " must begin with uint32_t struct_size (rule 7)"); \
  static_assert(sizeof(T) == (size), #T ": a public-layout struct only grows; record the new size here")
OVT_RULE7(ovt_PlaneView, 40);
OVT_RULE7(ovt_Picture, 232);
OVT_RULE7(ovt_ColorDescription, 44);
OVT_RULE7(ovt_HdrMeasurement, 280);
OVT_RULE7(ovt_JobProgress, 40);
OVT_RULE7(ovt_HrdOptions, 24);
OVT_RULE7(ovt_DecoderOptions, 16);  // WI-1.507d, #1207
OVT_RULE7(ovt_BdResult, 96);
OVT_RULE7(ovt_MapView, 24);
OVT_RULE7(ovt_PlanePair, 248);  // WI-3.316b, #2032 ruling 5: three planes a side, before the first release
OVT_RULE7(ovt_AnalysisCaps, 56);
OVT_RULE7(ovt_AnalysisDecoderApi, 72);
OVT_RULE7(ovt_MetricApi, 48);
OVT_RULE7(ovt_MetricPlanes, 128);
#undef OVT_RULE7
// Frozen because embedded by value (rule 7): ovt_ColorDescription and ovt_PlaneView inside ovt_Picture.
static_assert(offsetof(ovt_Picture, opaque) == 224, "ovt_Picture.opaque stays the last member");
static_assert(offsetof(ovt_DecoderOptions, decoder_id) == 8, "ovt_DecoderOptions.decoder_id at offset 8 (#1207)");
static_assert(sizeof(ovt_status) == sizeof(int), "ovt_status is a plain C enum");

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

// A file that exists, for a call that succeeds through the boundary guard.
std::filesystem::path existing_file() {
  const auto path =
      std::filesystem::temp_directory_path() / ("ovt_c_api_abi_test_" + std::to_string(::getpid()) + ".bin");
  std::ofstream(path, std::ios::binary) << "ovt";
  return path;
}

}  // namespace

TEST_CASE("c api: version macros and runtime version agree", "[fast][api]") {
  REQUIRE(ovt_check_version(OVT_API_VERSION) == OVT_OK);
  REQUIRE(ovt_check_version(((OVT_API_VERSION_MAJOR + 1) << 16)) == OVT_E_UNSUPPORTED);
  REQUIRE(std::string_view{ovt_status_string(OVT_E_CORRUPT)} == "OVT_E_CORRUPT");
  // A value that is no enumerator, through a variable: GCC 13 -Wconversion rejects the constant cast (OVT_WERROR).
  // 15 stays inside the enumeration's range of values (0..15 for enumerators 0..8, [dcl.enum]), so the load in
  // ovt_status_string is defined; UBSan (-fsanitize=enum) rejects a value such as 99 outside it.
  int unknown = 15;
  REQUIRE(std::string_view{ovt_status_string(static_cast<ovt_status>(unknown))} == "OVT_E_UNKNOWN");
  int major = -1;
  ovt_version(&major, nullptr, nullptr);
  REQUIRE(major >= 0);
}

TEST_CASE("c api: last error is a Diagnostic, cleared by the next guarded call", "[fast][api]") {
  ovt_File* file = nullptr;
  REQUIRE(ovt_file_open("/nonexistent/ovt-c-api-abi-test/missing.bin", &file) != OVT_OK);
  REQUIRE(file == nullptr);
  const ovt_Buffer detail = ovt_last_error();
  REQUIRE(detail.data != nullptr);
  REQUIRE(detail.size > 0);
  REQUIRE(json() != "null");
  REQUIRE(json().find("\"code\":\"API-0004\"") != std::string::npos);
  REQUIRE(json().find("\"severity\":\"Error\"") != std::string::npos);
  REQUIRE(json().find("missing.bin") != std::string::npos);

  const auto path = existing_file();
  REQUIRE(ovt_file_open(path.string().c_str(), &file) == OVT_OK);
  REQUIRE(ovt_last_error().size == 0);
  REQUIRE(json() == "null");
  ovt_file_close(file);
  std::filesystem::remove(path);
}

TEST_CASE("c api: last error is thread-local", "[fast][api]") {
  ovt_File* file = nullptr;
  REQUIRE(ovt_file_open("/nonexistent/ovt-c-api-abi-test/other.bin", &file) != OVT_OK);
  REQUIRE(json() != "null");
  std::string seen_elsewhere;
  std::thread([&seen_elsewhere] { seen_elsewhere = ovt_last_error_json(); }).join();
  REQUIRE(seen_elsewhere == "null");
  REQUIRE(json().find("other.bin") != std::string::npos);
}
