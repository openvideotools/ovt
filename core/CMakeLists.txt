# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# libovt-core (chapter 13 §13.2.1). In WI-0.000 it holds only the version and status entry points; WI-0.002
# links the vcpkg-manifest libraries it will use (chapter 13 §13.3.1).

# The shared library's SONAME follows the C API major version (chapter 12 §12.3.2), read from the header
# so that ovt/version.h stays the single source.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/ovt/version.h" _ovt_api_lines
     REGEX "^#define OVT_API_VERSION_(MAJOR|MINOR|PATCH) [0-9]+$")
foreach(_part MAJOR MINOR PATCH)
  string(REGEX MATCH "OVT_API_VERSION_${_part} ([0-9]+)" _m "${_ovt_api_lines}")
  set(OVT_API_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
unset(_ovt_api_lines)
unset(_part)
unset(_m)

add_library(ovt_core SHARED src/status.cpp src/version.cpp)
add_library(ovt::core ALIAS ovt_core)

target_include_directories(
  ovt_core PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
                  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>" PRIVATE "${OVT_GENERATED_DIR}")
target_link_libraries(ovt_core PRIVATE ovt::flags)
# A sanitized libovt_core calls into the sanitizer runtime, which Clang on Linux links only into executables, not
# into shared libraries. An installed consumer must therefore link with the same -fsanitize flags, so the exported
# target carries them as a usage requirement (OVT_INSTALL_SANITIZER_LINK_FLAGS, cmake/OvtTesting.cmake). In-tree
# targets get the plain flags from ovt::flags already.
if(OVT_INSTALL_SANITIZER_LINK_FLAGS)
  target_link_options(ovt_core INTERFACE "$<INSTALL_INTERFACE:${OVT_INSTALL_SANITIZER_LINK_FLAGS}>")
endif()
add_dependencies(ovt_core ovt_version_header)

# Platform id in the preset spelling (linux-x64, macos-arm64, macos-x86_64, android-arm64, ...).
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(_os "macos")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Android")
  set(_os "android")
else()
  string(TOLOWER "${CMAKE_SYSTEM_NAME}" _os)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  list(GET CMAKE_OSX_ARCHITECTURES 0 _arch)
elseif(ANDROID AND CMAKE_ANDROID_ARCH_ABI)
  set(_arch "${CMAKE_ANDROID_ARCH_ABI}")
else()
  set(_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
string(TOLOWER "${_arch}" _arch)
if(_arch MATCHES "^(aarch64|arm64|arm64-v8a)$")
  set(_arch "arm64")
elseif(_arch MATCHES "^(x86_64|amd64)$")
  if(_os STREQUAL "linux")
    set(_arch "x64")
  else()
    set(_arch "x86_64")
  endif()
endif()
if(CMAKE_BUILD_TYPE)
  string(TOLOWER "${CMAKE_BUILD_TYPE}" _profile)
else()
  set(_profile "default")
endif()

# Third-party versions the build carries (FR-GEN-010, chapter 13 §13.3.7), written at configure time as the JSON
# array "third_party" of ovt_build_info_json(). A dependency built from third_party/<dep>.cmake reports its
# VERSIONS.md pin (ovt_tp_declare() set OVT_TP_VERSION_tp_<dep>); one taken from the system (OVT_SYSTEM_<DEP>=ON)
# reports the version pkg-config found, as "<version> (system)"; one the build does not contain (a plugin or
# render option OFF) is left out. Qt is not linked by core: the GUI adds its own entry (WI-1.515).
# SPEC-ASSUMPTION(#1369): the array is the build's own list, not the libraries a plugin loaded at run time uses.
set(_ovt_tp_json "")
set(_ovt_tp_sep "")
foreach(_ovt_tp_entry
        "ffmpeg|ovt_system_ffmpeg_libavformat_VERSION" "libaom|ovt_system_aom_VERSION" "dav1d|ovt_system_dav1d_VERSION"
        "libde265|ovt_system_de265_VERSION" "libvmaf|ovt_system_vmaf_VERSION" "libplacebo|ovt_system_placebo_VERSION")
  string(REPLACE "|" ";" _ovt_tp_entry "${_ovt_tp_entry}")
  list(GET _ovt_tp_entry 0 _dep)
  list(GET _ovt_tp_entry 1 _ovt_tp_sysvar)
  set(_ovt_tp_ver "")
  get_property(_ovt_tp_declared GLOBAL PROPERTY OVT_TP_VERSION_tp_${_dep} SET)
  if(_ovt_tp_declared AND OVT_TP_${_dep}_VERSION MATCHES "^[A-Za-z0-9._+-]+")
    set(_ovt_tp_ver "${CMAKE_MATCH_0}")
  elseif(NOT "${${_ovt_tp_sysvar}}" STREQUAL "")
    string(REGEX REPLACE "[^A-Za-z0-9._+~:-]" "" _ovt_tp_clean "${${_ovt_tp_sysvar}}")
    set(_ovt_tp_ver "${_ovt_tp_clean} (system)")
  endif()
  if(NOT _ovt_tp_ver STREQUAL "")
    string(APPEND _ovt_tp_json "${_ovt_tp_sep}{\\\"name\\\":\\\"${_dep}\\\",\\\"version\\\":\\\"${_ovt_tp_ver}\\\"}")
    set(_ovt_tp_sep ",")
  endif()
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/ovt_build_third_party.h" CONTENT
     "#define OVT_BUILD_THIRD_PARTY_JSON \"[${_ovt_tp_json}]\"\n" @ONLY)
target_include_directories(ovt_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
unset(_ovt_tp_json)
unset(_ovt_tp_sep)
unset(_ovt_tp_entry)
unset(_ovt_tp_sysvar)
unset(_ovt_tp_ver)
unset(_ovt_tp_clean)
unset(_ovt_tp_declared)
unset(_dep)

target_compile_definitions(
  ovt_core
  PRIVATE OVT_VERSION_MAJOR_VALUE=${PROJECT_VERSION_MAJOR}
          OVT_VERSION_MINOR_VALUE=${PROJECT_VERSION_MINOR}
          OVT_VERSION_PATCH_VALUE=${PROJECT_VERSION_PATCH}
          "OVT_VERSION_STRING_VALUE=\"${PROJECT_VERSION}${OVT_VERSION_SUFFIX}\""
          "OVT_BUILD_PROFILE_VALUE=\"${_profile}\""
          "OVT_BUILD_PLATFORM_VALUE=\"${_os}-${_arch}\"")
unset(_os)
unset(_arch)
unset(_profile)

set_target_properties(
  ovt_core
  PROPERTIES OUTPUT_NAME ovt_core EXPORT_NAME core
             VERSION "${OVT_API_VERSION_MAJOR}.${OVT_API_VERSION_MINOR}.${OVT_API_VERSION_PATCH}"
             SOVERSION "${OVT_API_VERSION_MAJOR}")
ovt_set_license(ovt_core "${OVT_CORE_LICENSE}")
# The C API is the whole export set (chapter 12 §12.3.2, WI-1.511): core/ovt_core.map on ELF, core/ovt_core.exports
# on Mach-O, both kept equal to the headers by tools/check_c_api.py (the CTest c_api_export_list).
ovt_core_apply_export_list(ovt_core)

# Dependencies from the vcpkg manifest (WI-0.002, chapter 13 §13.3.2). The triplets build them as static
# libraries that ovt_core absorbs, so they stay PRIVATE: a downstream find_package(ovt) never sees them
# (chapter 13 §13.2.6). SPDX ids are the ports' "license" fields.
# vcpkg.json carries only the ports some target links; later WIs add theirs (chapter 13 §13.3.2).
ovt_find_package(fmt SPDX "MIT" TARGETS fmt::fmt)
ovt_find_package(spdlog SPDX "MIT" TARGETS spdlog::spdlog)
ovt_find_package(flatbuffers SPDX "Apache-2.0" TARGETS flatbuffers::flatbuffers NAMES FlatBuffers)
# The vcpkg triplets build zstd as a PIC static library that ovt_core absorbs. A distribution's static libzstd is
# usually not PIC and cannot go into a shared library, so a system build (OVT_USE_VCPKG=OFF) links the shared one.
if(OVT_USE_VCPKG)
  set(_ovt_zstd_targets zstd::libzstd_static zstd::libzstd)
else()
  set(_ovt_zstd_targets zstd::libzstd zstd::libzstd_shared zstd::libzstd_static)
endif()
ovt_find_package(zstd SPDX "BSD-3-Clause OR GPL-2.0-only" TARGETS ${_ovt_zstd_targets})
unset(_ovt_zstd_targets)
ovt_find_package(nlohmann_json SPDX "MIT" TARGETS nlohmann_json::nlohmann_json HEADER_ONLY)
# JSON Schema validation of NormalizationConfig (chapter 9 §9.2.4, WI-3.300); 2.4.0 exports ::validator, older
# releases the bare name.
ovt_find_package(nlohmann_json_schema_validator SPDX "MIT" TARGETS nlohmann_json_schema_validator::validator
                 nlohmann_json_schema_validator)
ovt_find_package(hwy SPDX "Apache-2.0" TARGETS hwy::hwy)
# zimg (WTFPL, vcpkg port zimg) resizes and converts range/colour in the metrics normalisation stage (WI-3.302,
# chapter 9 §9.2.4). The vcpkg port ships a pkg-config module and no CMake config.
ovt_find_package(zimg SPDX "WTFPL" TARGETS zimg::zimg PKG_CONFIG zimg PKG_CONFIG_IN_VCPKG)
ovt_find_package(xxHash SPDX "BSD-2-Clause" TARGETS xxHash::xxhash PKG_CONFIG libxxhash)
# XML reader of the DASH MPD parser (WI-4.208, chapter 8 §8.10). The vcpkg triplets build it as a PIC static
# library; a distribution's static libpugixml.a is usually not PIC, so a system build links the shared one.
if(OVT_USE_VCPKG)
  set(_ovt_pugixml_targets pugixml::static pugixml::pugixml)
else()
  set(_ovt_pugixml_targets pugixml::shared pugixml::pugixml pugixml::static)
endif()
ovt_find_package(pugixml SPDX "MIT" TARGETS ${_ovt_pugixml_targets})
unset(_ovt_pugixml_targets)
# HTTP(S) fetches of the DASH/HLS virtual file (WI-4.210, chapter 8 §8.6.7): libcurl on every platform. The vcpkg
# port exports CURL::libcurl; a distribution without a CMake config is found through pkg-config.
ovt_find_package(CURL SPDX "curl" TARGETS CURL::libcurl PKG_CONFIG libcurl)
# libcurl's own dependencies reach the licence manifest as imported targets of their own (vcpkg's curl[ssl] links
# OpenSSL and zlib on Linux; the Android build has neither).
if(OVT_USE_VCPKG)
  set(_ovt_curl_dep_source vcpkg)
else()
  set(_ovt_curl_dep_source system)
endif()
ovt_set_dependency_license(OpenSSL::SSL SOURCE ${_ovt_curl_dep_source} SPDX "Apache-2.0")
ovt_set_dependency_license(OpenSSL::Crypto SOURCE ${_ovt_curl_dep_source} SPDX "Apache-2.0")
ovt_set_dependency_license(ZLIB::ZLIB SOURCE ${_ovt_curl_dep_source} SPDX "Zlib")
unset(_ovt_curl_dep_source)
# $<BUILD_INTERFACE:...> keeps them out of the exported ovt-targets.cmake even when a system build
# (OVT_USE_VCPKG=OFF) links them as shared libraries (WI-0.008).
foreach(
  _dep
  ${fmt_TARGET}
  ${spdlog_TARGET}
  ${flatbuffers_TARGET}
  ${zstd_TARGET}
  ${nlohmann_json_TARGET}
  ${hwy_TARGET}
  ${zimg_TARGET}
  ${xxHash_TARGET}
  ${nlohmann_json_schema_validator_TARGET}
  ${pugixml_TARGET}
  ${CURL_TARGET})
  target_link_libraries(ovt_core PRIVATE "$<BUILD_INTERFACE:${_dep}>")
endforeach()
unset(_dep)

# Module sources (WI-1.100 onwards) compile once into the OBJECT library ovt_core_objects, which ovt_core
# absorbs. The unit tests of core/tests/<module>/ link ovt_core_objects directly: ovt_core is built with
# hidden visibility and exports only the C API (chapter 12 §12.3.2), so the C++ classes of the modules are
# not reachable through the shared library. SPEC-ASSUMPTION(#62): this layout.
add_library(ovt_core_objects OBJECT)
target_include_directories(ovt_core_objects PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
                                                   "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
# size_t/off_t are 64-bit everywhere (chapter 7 WI-1.100 notes).
target_compile_definitions(ovt_core_objects PUBLIC "$<$<PLATFORM_ID:Linux>:_FILE_OFFSET_BITS=64>")
# The fuzz build lowers the container sample-count bound (core/src/container/isobmff/sample_table.h, WI-1.238).
if(OVT_ENABLE_FUZZ)
  target_compile_definitions(ovt_core_objects PUBLIC OVT_ENABLE_FUZZ=1)
  # The libFuzzer executables share these objects through one shared library, ovt_fuzz_core
  # (core/tests/fuzz/CMakeLists.txt), so its C++ symbols need default visibility. libovt_core still exports only the
  # C API: its version script (cmake/OvtExport.cmake) hides the rest.
  set_target_properties(ovt_core_objects PROPERTIES OVT_DEFAULT_VISIBILITY ON C_VISIBILITY_PRESET default
                                                    CXX_VISIBILITY_PRESET default VISIBILITY_INLINES_HIDDEN OFF)
endif()
find_package(Threads REQUIRED)
target_link_libraries(ovt_core_objects PUBLIC Threads::Threads PRIVATE ovt::flags)
# The module headers use fmt (ovt/cxx/log.hpp, WI-1.512), so module code and the tests that link the objects
# need it: PUBLIC, and inside BUILD_INTERFACE so it never reaches an export set (core-objects rule 1, #62).
target_link_libraries(ovt_core_objects PUBLIC "$<BUILD_INTERFACE:${fmt_TARGET}>")
ovt_set_license(ovt_core_objects "${OVT_CORE_LICENSE}")
target_link_libraries(ovt_core PRIVATE ovt_core_objects)

# FlatBuffers schemas and their generated code: target ovt_schemas (WI-0.003).
add_subdirectory(schema)

# One directory per module of chapter 0 §0.3 (NFR-030); each fills its own CMakeLists.txt.
foreach(
  _module
  io
  log
  bitreader
  container
  demux
  syntax
  index
  decode
  analysis
  model
  color
  metrics
  cache
  jobs
  api)
  add_subdirectory(src/${_module})
endforeach()
unset(_module)

# No dependency may put the C++ runtime on libovt-core's link line (cmake/OvtCxxRuntime.cmake): it aborted the
# Linux wheels, which link the runtime statically, on the first exception.
include(OvtCxxRuntime)
get_target_property(_ovt_core_links ovt_core LINK_LIBRARIES)
get_target_property(_ovt_core_object_links ovt_core_objects LINK_LIBRARIES)
ovt_assert_no_cxx_runtime(${_ovt_core_links} ${_ovt_core_object_links})
unset(_ovt_core_links)
unset(_ovt_core_object_links)

if(OVT_BUILD_TESTS)
  add_subdirectory(tests)
endif()
