# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the syntax module (chapter 7 §7.3). They link the module objects directly because ovt_core
# exports only the C API (#62).

add_executable(ovt_tests_syntax_user_data test_syntax_user_data.cpp)
target_link_libraries(ovt_tests_syntax_user_data PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax_user_data "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_user_data)

add_executable(ovt_tests_syntax_unit_scan test_syntax_unit_scan.cpp)
target_link_libraries(ovt_tests_syntax_unit_scan PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_syntax_unit_scan PRIVATE "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
ovt_set_license(ovt_tests_syntax_unit_scan "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_unit_scan)

# SyntaxBuilder and SyntaxNodeBuffer (WI-1.106).
add_executable(ovt_tests_syntax test_syntax_builder.cpp)
target_link_libraries(ovt_tests_syntax PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax)

# ovt_syntax_trace (WI-1.504a): the §12.2.3.1 trace text of hand-built trees and of the index_builder seeds.
add_executable(ovt_tests_syntax_trace test_syntax_trace.cpp)
target_link_libraries(ovt_tests_syntax_trace PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_syntax_trace
                           PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_syntax_trace "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_trace)

# WI-1.572 part d, acceptance test 2: a half-truncated SPS / sequence header through the C API.
add_executable(ovt_tests_syntax_corrupt test_syntax_corrupt.cpp)
target_link_libraries(ovt_tests_syntax_corrupt PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_syntax_corrupt
                           PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_syntax_corrupt "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_corrupt)

add_subdirectory(av1)
# H.265 parameter-set parsers (WI-1.112).
add_subdirectory(h265)
# WI-1.572: the header-parser golden suite; before h264, whose svc_mvc test links ovt_syntax_golden (licence manifest).
add_subdirectory(golden)
# H.264 header parsers (WI-1.108 onward).
add_subdirectory(h264)
