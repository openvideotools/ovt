# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the analysis module (chapter 7 §7.5; WI-2.150 plugin registry). They link the module objects
# directly because ovt_core exports only the C API, and never ovt::core as well (#62 rule 2).

add_subdirectory(mock_plugin)

add_executable(ovt_tests_analysis test_analysis_plugin_registry.cpp test_analysis_session.cpp abi_header_c_first.c
                                  abi_header_c_second.c)
target_include_directories(ovt_tests_analysis PRIVATE "${PROJECT_SOURCE_DIR}/core/src/analysis")
target_link_libraries(ovt_tests_analysis PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_analysis PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\"")
get_property(_ovt_mock_plugins GLOBAL PROPERTY OVT_MOCK_PLUGIN_TARGETS)
add_dependencies(ovt_tests_analysis ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis)
# #211: the two copies of ovt_status/ovt_Buffer (ovt/status.h, ovt/abi/analysis_decoder_v1.h) stay identical.
set(_ovt_inc "${PROJECT_SOURCE_DIR}/core/include/ovt")
add_test(NAME analysis_status_copies_match
         COMMAND ${CMAKE_COMMAND} -Dstatus=${_ovt_inc}/status.h -Dabi=${_ovt_inc}/abi/analysis_decoder_v1.h -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/check_status_copies.cmake")
set_tests_properties(analysis_status_copies_match PROPERTIES LABELS "fast;unit;analysis")

# WI-2.151b: ovt/analysis.h over a real stream and the plane-emitting mock found through $OVT_PLUGIN_PATH; its own
# executable because the process plugin registry scans once.
add_executable(ovt_tests_analysis_api test_analysis_api.cpp)
target_include_directories(ovt_tests_analysis_api PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_tests_analysis_api PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_analysis_api
  PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
          "OVT_INDEX_BUILDER_SEEDS=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\""
          "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_api ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_api "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_api)
# The public header compiles as C11 (chapter 12 §12.3.1 rule 1).
add_library(ovt_tests_analysis_c_api OBJECT c_api_analysis_compile.c)
target_link_libraries(ovt_tests_analysis_c_api PRIVATE ovt::flags)
target_include_directories(ovt_tests_analysis_c_api PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
set_target_properties(ovt_tests_analysis_c_api PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
ovt_set_license(ovt_tests_analysis_c_api "LGPL-2.1-or-later")
add_dependencies(ovt_tests_analysis_api ovt_tests_analysis_c_api)

# WI-2.152: the FrameCache adapter (chapter 7 §7.5.5) over a temporary disk cache, and the Session served from it.
add_executable(ovt_tests_analysis_cache test_analysis_cache.cpp)
target_include_directories(ovt_tests_analysis_cache PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                            "${PROJECT_SOURCE_DIR}/core/tests")
target_link_libraries(ovt_tests_analysis_cache PRIVATE ovt_core_objects ovt::flags ${flatbuffers_TARGET}
                                                       ${Catch2_TARGET})
target_compile_definitions(ovt_tests_analysis_cache PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
                                                            "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_cache ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_cache "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_cache)
