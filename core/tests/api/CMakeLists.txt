# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-1.130: tests of ovt_stream_unit_bytes (ovt/index.h). They link the module objects because ovt_core exports only
# the C API (#62).
add_executable(ovt_tests_api_stream test_api_stream_api.cpp)
target_link_libraries(ovt_tests_api_stream PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_api_stream PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_api_stream
                           PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_api_stream "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_stream)

# WI-1.508: ovt_stream_min_cvs_units and ovt_stream_extract (ovt/index.h, chapter 12 §12.3.8) over the committed
# seeds; links the module objects to read the index without ovt_buffer_free().
add_executable(ovt_tests_api_extract test_api_extract.cpp)
target_link_libraries(ovt_tests_api_extract PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_api_extract PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_api_extract
                           PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_api_extract "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_extract)

# WI-1.511b acceptance test 3: the boundary guard records API-0004 and every guarded entry point clears the thread's
# last error on entry. Links libovt_core alone (the exported C API).
add_executable(ovt_tests_api_last_error last_error_test.cpp)
target_link_libraries(ovt_tests_api_last_error PRIVATE ovt::core ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_api_last_error "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_last_error)

# WI-1.507b step 1: ovt_fb_structural_diff (ovt/syntax.h) through the shared library, on the §6.10 fixture.
add_executable(ovt_tests_api_fb_diff fb_structural_diff_test.cpp)
target_link_libraries(ovt_tests_api_fb_diff PRIVATE ovt::core ovt::flags ovt_schemas ${flatbuffers_TARGET}
                                                    ${Catch2_TARGET})
target_compile_definitions(ovt_tests_api_fb_diff PRIVATE "OVT_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/golden\"")
ovt_set_license(ovt_tests_api_fb_diff "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_fb_diff)

# WI-2.488b: ovt_picture_export_plane (ovt/decode.h, chapter 10 §10.8) on a hand-built picture and, for acceptance
# test 1, on a frame the playback host decodes from an index_builder seed; links the module objects like the decode
# tests (the in-process decoder needs the core FFmpeg flavour they carry).
add_executable(ovt_tests_api_picture_export test_picture_export.cpp)
target_link_libraries(ovt_tests_api_picture_export PRIVATE ovt_core_objects ovt_test_support ovt::flags
                                                           ${Catch2_TARGET})
target_include_directories(ovt_tests_api_picture_export PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_api_picture_export
                           PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_api_picture_export "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_picture_export)

# WI-1.513 (#1362, #1615): ovt_syntax_parse_unit and ovt_file_open_memory; links the module objects for
# ovt::index::replay_units and ovt::io::MemoryFile.
add_executable(ovt_tests_api_syntax_parse_unit test_api_syntax_parse_unit.cpp)
target_link_libraries(ovt_tests_api_syntax_parse_unit PRIVATE ovt_core_objects ovt_test_support ovt::flags
                                                              ${Catch2_TARGET})
target_include_directories(ovt_tests_api_syntax_parse_unit PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                                   "${PROJECT_SOURCE_DIR}/core/tests")
target_compile_definitions(ovt_tests_api_syntax_parse_unit PRIVATE "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_api_syntax_parse_unit "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_api_syntax_parse_unit)
