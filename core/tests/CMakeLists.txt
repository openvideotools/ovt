# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of libovt-core (chapter 14 §14.2, WI-0.550).
#
# Catch2 linkage rule (D24, chapter 14 §14.2.1): every test executable links Catch2::Catch2WithMain and
# has no main of its own, except the golden runner ovt_core_tests, which links Catch2::Catch2 and brings
# main.cpp (logger hook, OVT_UPDATE_GOLDEN / OVT_REQUIRE_CORPORA / OVT_CORPORA_DIR).
#
# Tests are registered with ovt_catch_discover_tests() (cmake/OvtTesting.cmake): Catch2 tags become CTest
# labels, so the lane presets of CMakePresets.json (pr = label fast, …) select them. Every test case
# carries exactly one speed tag, [fast] or [slow] (chapter 14 §14.2.5).
#
# A module's tests go in core/tests/<module>/ with their own executable ovt_tests_<module> (linking
# ovt_test_support and Catch2WithMain), or into ovt_core_tests when they compare golden files.

ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)
if(NOT TARGET Catch2::Catch2)
  message(FATAL_ERROR "Catch2::Catch2 (without main) is required for the golden runner ovt_core_tests.")
endif()

# ---- Test-only SHA-256 (golden/sha256.hpp): the WI-0.093 fixture hashes and the corpus input report (#1816) ------
add_library(ovt_test_sha256 STATIC golden/sha256.cpp)
target_include_directories(ovt_test_sha256 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/golden")
target_link_libraries(ovt_test_sha256 PRIVATE ovt::flags)
ovt_set_license(ovt_test_sha256 "LGPL-2.1-or-later")

# ---- Test support library: corpus lookup, golden comparison, normalisation -----------------------
add_library(
  ovt_test_support STATIC test_support/as_delivered.cpp test_support/corpus.cpp test_support/env.cpp
                          test_support/fb_normalize.cpp test_support/golden.cpp test_support/golden_compare.cpp)
target_include_directories(ovt_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(ovt_test_support PRIVATE "OVT_TEST_DEFAULT_CORPORA_DIR=\"${OVT_CORPORA_DIR}\"")
# Catch2::Catch2 (not WithMain): the support code uses SKIP/FAIL/WARN; the executable decides about main.
# nlohmann_json is PUBLIC: golden_compare.h and fb_normalize.h expose nlohmann::json (WI-0.556). ovt_schemas (the
# generated FlatBuffers headers) is private: the family writers read the tables, callers see forward declarations.
target_link_libraries(ovt_test_support PUBLIC Catch2::Catch2 ${nlohmann_json_TARGET}
                      PRIVATE ovt::flags ${fmt_TARGET} ${flatbuffers_TARGET} ovt_schemas ovt_test_sha256)
ovt_set_license(ovt_test_support "LGPL-2.1-or-later")

# ---- Golden runner: the one test executable with its own main -------------------------------------
add_executable(ovt_core_tests main.cpp test_support_corpus.cpp test_support_flatbuffer.cpp test_support_golden.cpp
                              test_golden_compare.cpp test_fb_normalize_families.cpp)
target_link_libraries(ovt_core_tests PRIVATE ovt::core ovt::flags ovt_test_support ovt_schemas Catch2::Catch2
                                             ${flatbuffers_TARGET} ${nlohmann_json_TARGET})
target_compile_definitions(ovt_core_tests PRIVATE "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\""
                                                  "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
ovt_set_license(ovt_core_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_core_tests)

# ---- Ordinary test executables (Catch2WithMain) ---------------------------------------------------
add_executable(ovt_tests_version test_version.cpp)
target_link_libraries(ovt_tests_version PRIVATE ovt::core ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_version "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_version)

# ovt::Result<T> (WI-1.512): header only; linked against the module objects for their include paths.
add_executable(ovt_tests_result test_result.cpp)
target_link_libraries(ovt_tests_result PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_result "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_result)

# Test discovery itself: names with ";" or an unbalanced "[" or "]" must reach ctest (cmake/OvtCatchAddTests.cmake).
add_executable(ovt_tests_catch_discovery test_catch_discovery.cpp)
target_link_libraries(ovt_tests_catch_discovery PRIVATE ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_catch_discovery "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_catch_discovery)
add_test(
  NAME catch_discovery_registers_every_test_case
  COMMAND
    "${CMAKE_COMMAND}" -D "TEST_EXECUTABLE=$<TARGET_FILE:ovt_tests_catch_discovery>" -D
    "SCRIPT=${PROJECT_SOURCE_DIR}/cmake/OvtCatchAddTests.cmake" -D "WORK=${CMAKE_CURRENT_BINARY_DIR}" -P
    "${CMAKE_CURRENT_SOURCE_DIR}/check_catch_discovery.cmake")
set_tests_properties(catch_discovery_registers_every_test_case PROPERTIES LABELS "fast;unit")

# The speed-tag guard of the same script (chapter 14 §14.2.5): a test case without [fast], [slow] or [golden] must
# get a failing lane_label_missing test. ovt_tests_catch_lane_guard holds such a case on purpose, so it is not
# registered with ovt_catch_discover_tests().
add_executable(ovt_tests_catch_lane_guard test_catch_lane_guard.cpp)
target_link_libraries(ovt_tests_catch_lane_guard PRIVATE ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_catch_lane_guard "LGPL-2.1-or-later")
add_test(
  NAME catch_discovery_flags_a_case_without_speed_tag
  COMMAND
    "${CMAKE_COMMAND}" -D "TEST_EXECUTABLE=$<TARGET_FILE:ovt_tests_catch_lane_guard>" -D
    "SCRIPT=${PROJECT_SOURCE_DIR}/cmake/OvtCatchAddTests.cmake" -D "WORK=${CMAKE_CURRENT_BINARY_DIR}" -P
    "${CMAKE_CURRENT_SOURCE_DIR}/check_catch_lane_guard.cmake")
set_tests_properties(catch_discovery_flags_a_case_without_speed_tag PROPERTIES LABELS "fast;unit")

# ---- C API surface (WI-1.511) ---------------------------------------------------------------------
# The §12.3.15 example as C11 with -Wall -Werror -pedantic (acceptance test 2), linked against libovt_core alone so
# that a symbol missing from core/ovt_core.map fails the link. The test runs it on the AV1 IVF seed of the fuzz corpus
# and checks the frame count ovt_stream_frame_count() reports (WI-1.125c, #1361).
add_executable(ovt_api_example api_example.c)
target_link_libraries(ovt_api_example PRIVATE ovt::core ovt::flags)
set_target_properties(ovt_api_example PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(ovt_api_example PRIVATE -std=c11 -Wall -Werror -pedantic)
# The one in-tree C consumer of libovt_core: like an installed C program it links with the C driver, which on Clang
# leaves out the C++ parts of the sanitizer runtime (UBSan vptr checks) that the sanitized library calls, so it takes
# the installed-consumer link flags (OVT_INSTALL_SANITIZER_LINK_FLAGS, cmake/OvtTesting.cmake); empty otherwise.
if(OVT_INSTALL_SANITIZER_LINK_FLAGS)
  target_link_options(ovt_api_example PRIVATE ${OVT_INSTALL_SANITIZER_LINK_FLAGS})
endif()
ovt_set_license(ovt_api_example "LGPL-2.1-or-later")
add_test(NAME c_api_example COMMAND ovt_api_example "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/ivf/seed_0_av1_gop.ivf")
set_tests_properties(c_api_example PROPERTIES LABELS "fast;api" PASS_REGULAR_EXPRESSION "^frames: [0-9]+\n")

# ABI facts (rule 7 static asserts, recorded struct sizes, the thread-local last error); includes ovt/ovt.h as C++
# under ovt::flags (acceptance test 3) and links libovt_core alone.
add_executable(ovt_tests_c_api_abi test_c_api_abi.cpp)
target_link_libraries(ovt_tests_c_api_abi PRIVATE ovt::core ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_c_api_abi "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_c_api_abi)

# Acceptance test 1: every exported symbol of libovt_core begins with ovt_, and the headers, core/ovt_core.map and
# core/ovt_core.exports name exactly that set (tools/check_c_api.py).
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME c_api_export_list COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/check_c_api.py"
                                          --source-dir "${PROJECT_SOURCE_DIR}" --library "$<TARGET_FILE:ovt_core>")
  set_tests_properties(c_api_export_list PROPERTIES LABELS "fast;api")
endif()

# ---- Module tests ---------------------------------------------------------------------------------
add_subdirectory(io)
add_subdirectory(analysis)
add_subdirectory(plugins) # WI-2.520: the fake (abi_version 2) plugin
add_subdirectory(api) # WI-1.130: ovt_stream_unit_bytes
add_subdirectory(bitreader)
add_subdirectory(cache)
add_subdirectory(color) # WI-3.532: ovt_hdr_measure over synthetic pictures
add_subdirectory(container)
add_subdirectory(demux) # WI-1.230: the libavformat Demuxer; WI-1.231: the unit splitter
add_subdirectory(decode) # WI-2.171c: the playback host behind ovt/decode.h; WI-4.106a: the D.3.19 picture hashes
# Before fuzz: fuzz_syntax_stream links ovt_syntax_golden, which the licence manifest must know when fuzz/ ends.
add_subdirectory(syntax)
add_subdirectory(fuzz) # WI-0.557: libFuzzer targets and their replay tests
add_subdirectory(golden) # WI-0.093: hand-built FrameAnalysis fixtures and their generator
add_subdirectory(index) # WI-1.119: AV1 reference slot model and frame boundaries
add_subdirectory(jobs)
add_subdirectory(log)
add_subdirectory(metrics)
add_subdirectory(model)

# ---- Schema code generation (WI-0.003) ---------------------------------------------------------------
add_subdirectory(schema)
add_subdirectory(verify) # WI-4.596: picture hash verification over the corrupt set

# ---- Third-party probes (build scripts of chapter 13 §13.3) ---------------------------------------
# WI-0.011: tp::dav1d (Meson wrapper) links into a test that calls dav1d_version().
if(TARGET tp::dav1d)
  add_executable(ovt_tests_dav1d_probe test_dav1d_probe.cpp)
  target_link_libraries(ovt_tests_dav1d_probe PRIVATE tp::dav1d ovt::flags ${Catch2_TARGET})
  ovt_set_license(ovt_tests_dav1d_probe "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_dav1d_probe)
endif()

# WI-0.013: tp::aom (bundled libaom with CONFIG_INSPECTION) is the pinned version and accepts the inspection
# callback. aom_inspection_check is acceptance test 2: the OVT_SYSTEM_LIBAOM configure check rejects a libaom
# without inspection (fake_libaom) and accepts the bundled one. Both need the bundled build, so they are not
# registered with OVT_SYSTEM_LIBAOM=ON; the configure check cannot run a probe in a cross build.
#
# WI-2.154: test_aom_inspection_smoke.cpp is the inspection-callback smoke program (acceptance test 1): one callback
# per frame of av1-1-b8-01-size-16x16, read through av1/decoder/inspection.h from LIBAOM_SOURCE_DIR
# (tp::aom_inspection). Acceptance test 2 (a broken patch fails the build naming it) is
# tools/tests/test_libaom_patches.py.
if(TARGET tp::aom AND TARGET tp_libaom)
  add_executable(ovt_tests_aom_probe test_aom_probe.cpp test_aom_inspection_smoke.cpp)
  target_link_libraries(ovt_tests_aom_probe PRIVATE tp::aom_inspection ovt_test_support ovt::flags ${Catch2_TARGET})
  target_compile_definitions(ovt_tests_aom_probe PRIVATE "OVT_AOM_PINNED_VERSION=\"${OVT_TP_libaom_VERSION}\"")
  ovt_set_license(ovt_tests_aom_probe "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_aom_probe)

  if(NOT CMAKE_CROSSCOMPILING)
    add_library(ovt_test_fake_aom STATIC aom_inspection_check/fake_libaom.c)
    target_link_libraries(ovt_test_fake_aom PRIVATE tp::aom ovt::flags)
    ovt_set_license(ovt_test_fake_aom "LGPL-2.1-or-later")
    get_target_property(_ovt_aom_include tp::aom INTERFACE_INCLUDE_DIRECTORIES)
    get_target_property(_ovt_aom_library tp::aom IMPORTED_LOCATION)
    add_test(
      NAME aom_inspection_check
      COMMAND
        "${CMAKE_COMMAND}" -D "OVT_CMAKE_DIR=${PROJECT_SOURCE_DIR}/cmake" -D
        "CHECK_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/aom_inspection_check" -D
        "WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/aom_inspection_check" -D "GENERATOR=${CMAKE_GENERATOR}" -D
        "C_COMPILER=${CMAKE_C_COMPILER}" -D "C_FLAGS=${OVT_TP_SANITIZER_C_FLAGS}" -D
        "LINK_FLAGS=${OVT_TP_SANITIZER_LINK_FLAGS}" -D "AOM_INCLUDE_DIR=${_ovt_aom_include}" -D
        "FAKE_LIBRARY=$<TARGET_FILE:ovt_test_fake_aom>" -D "REAL_LIBRARY=${_ovt_aom_library}" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/aom_inspection_check/run_check.cmake")
    # Two configures of a one-file C project: a few seconds, so it runs in the fast lane.
    set_tests_properties(aom_inspection_check PROPERTIES LABELS "fast;third_party" TIMEOUT 300)
    unset(_ovt_aom_include)
    unset(_ovt_aom_library)
  endif()
endif()

# WI-0.012: the two FFmpeg flavours (chapter 13 §13.3.3). One source, one executable per flavour: both define the
# av* symbols, so they cannot be linked into one process outside the plugin.
foreach(_ovt_ff_flavour core plugin)
  if(NOT TARGET tp::ffmpeg_${_ovt_ff_flavour})
    continue()
  endif()
  if(_ovt_ff_flavour STREQUAL "core")
    set(_ovt_ff_test ovt_tests_ffmpeg_probe)
    set(_ovt_ff_is_plugin 0)
  else()
    set(_ovt_ff_test ovt_tests_ffmpeg_plugin_probe)
    set(_ovt_ff_is_plugin 1)
  endif()
  add_executable(${_ovt_ff_test} test_ffmpeg_probe.cpp)
  target_link_libraries(${_ovt_ff_test} PRIVATE tp::ffmpeg_${_ovt_ff_flavour} ovt_test_support ovt::flags
                                                ${Catch2_TARGET})
  set(_ovt_ff_defs "OVT_FFMPEG_PLUGIN_FLAVOUR=${_ovt_ff_is_plugin}")
  foreach(_ovt_ff_opt OVT_SYSTEM_FFMPEG OVT_PATENT_CODECS_IN_CORE OVT_ENABLE_HW_DECODE)
    if(${_ovt_ff_opt})
      set(_ovt_ff_on 1)
    else()
      set(_ovt_ff_on 0)
    endif()
    string(REPLACE "OVT_SYSTEM_FFMPEG" "OVT_FFMPEG_SYSTEM" _ovt_ff_name "${_ovt_ff_opt}")
    list(APPEND _ovt_ff_defs "${_ovt_ff_name}=${_ovt_ff_on}")
  endforeach()
  if(TARGET tp::dav1d)
    list(APPEND _ovt_ff_defs OVT_FFMPEG_DAV1D=1)
  else()
    list(APPEND _ovt_ff_defs OVT_FFMPEG_DAV1D=0)
  endif()
  target_compile_definitions(${_ovt_ff_test} PRIVATE ${_ovt_ff_defs})
  ovt_set_license(${_ovt_ff_test} "LGPL-2.1-or-later")
  ovt_catch_discover_tests(${_ovt_ff_test})
endforeach()
unset(_ovt_ff_flavour)
unset(_ovt_ff_test)
unset(_ovt_ff_is_plugin)
unset(_ovt_ff_defs)
unset(_ovt_ff_opt)
unset(_ovt_ff_on)
unset(_ovt_ff_name)

# WI-0.015: tp::vmaf (Meson wrapper) links into a test that loads the built-in vmaf_v0.6.1 model.
if(TARGET tp::vmaf)
  add_executable(ovt_tests_vmaf_probe test_vmaf_probe.cpp)
  target_link_libraries(ovt_tests_vmaf_probe PRIVATE tp::vmaf ovt::flags ${Catch2_TARGET})
  ovt_set_license(ovt_tests_vmaf_probe "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_vmaf_probe)
endif()

# WI-0.017: tp::onnxruntime (prebuilt fallback, OVT_ONNXRUNTIME_PREBUILT=ON) links into a plain C program that
# calls OrtGetApiBase(); it exits 0 when the header is found and the library loads.
if(TARGET tp::onnxruntime)
  add_executable(ovt_tests_ort_probe test_ort_probe.c)
  target_link_libraries(ovt_tests_ort_probe PRIVATE tp::onnxruntime ovt::flags)
  ovt_set_license(ovt_tests_ort_probe "LGPL-2.1-or-later")
  add_test(NAME ort_probe COMMAND ovt_tests_ort_probe)
  set_tests_properties(ort_probe PROPERTIES LABELS "unit;fast;third_party")
endif()

# ---- WI-2.520: ovt/plugins.h (§12.3.11) through libovt_core alone, over the mock plugins and the fake plugin -------
# After the module tests: OVT_MOCK_PLUGIN_ROOT / OVT_FAKE_PLUGIN_DIR and the mock targets come from analysis/ and
# plugins/. The plugin host is a process singleton, so every test case is its own process under ctest.
add_executable(ovt_tests_plugin_registry test_plugin_registry.cpp)
target_link_libraries(ovt_tests_plugin_registry PRIVATE ovt::core ovt::flags ovt_schemas ${flatbuffers_TARGET}
                                                        ${Catch2_TARGET})
target_compile_definitions(ovt_tests_plugin_registry PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
                                                             "OVT_FAKE_PLUGIN_DIR=\"${OVT_FAKE_PLUGIN_DIR}\"")
get_property(_ovt_mock_plugins GLOBAL PROPERTY OVT_MOCK_PLUGIN_TARGETS)
add_dependencies(ovt_tests_plugin_registry ${_ovt_mock_plugins} ovt_plugin_fake)
ovt_set_license(ovt_tests_plugin_registry "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_plugin_registry)
