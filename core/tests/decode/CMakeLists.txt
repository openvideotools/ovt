# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-2.171c: tests of ovt/decode.h (ovt_decoder_*, ovt_picture_ref / ovt_picture_release) over the playback host;
# WI-2.172: the colour of its pictures (test_decode_color.cpp, the §7.6.3 merge and the HDR fixtures).
# They link the module objects (ovt_core exports only the C API, #62) and reach libavformat / libavcodec of the core
# FFmpeg flavour through them for the in-test framemd5 oracle of acceptance test 1.
add_executable(ovt_tests_decode test_decode_playback.cpp test_decode_color.cpp)
target_link_libraries(ovt_tests_decode PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_decode PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(
  ovt_tests_decode PRIVATE OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder"
                           "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_decode "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_decode)
