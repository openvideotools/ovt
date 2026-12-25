# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the H.264 header parsers (chapter 7 §7.3.4). They link the module objects directly (#62).

# WI-1.108a: NAL header and SPS (VUI, HRD, scaling lists); WI-1.108b adds the PPS tests to the same executable.
add_executable(ovt_tests_syntax_h264_sps_pps test_syntax_h264_sps_pps.cpp)
target_link_libraries(ovt_tests_syntax_h264_sps_pps PRIVATE ovt_core_objects ovt_test_support ovt::flags
                                                            ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax_h264_sps_pps "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_h264_sps_pps)
# WI-1.109a/b: slice header with ref list modification, pred weight table and dec ref pic marking; AUD, filler data,
# end of sequence / stream and data partitions.
add_executable(ovt_tests_syntax_h264_slice_header test_syntax_h264_slice_header.cpp)
target_link_libraries(ovt_tests_syntax_h264_slice_header PRIVATE ovt_core_objects ovt_test_support ovt::flags
                                                                 ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax_h264_slice_header "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_h264_slice_header)

# WI-1.110: SEI framing and payload parsers.
add_executable(ovt_tests_syntax_h264_sei test_syntax_h264_sei.cpp)
target_link_libraries(ovt_tests_syntax_h264_sei PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax_h264_sei "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_h264_sei)

# WI-4.111a: SVC slice header, MVC slice headers against the subset SPS, SVC / MVC layer indexing.
add_executable(ovt_tests_syntax_h264_svc_mvc test_syntax_h264_svc_mvc.cpp)
target_link_libraries(ovt_tests_syntax_h264_svc_mvc PRIVATE ovt_syntax_golden ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_syntax_h264_svc_mvc
  PRIVATE OVT_GOLDEN_H264_DIR="${PROJECT_SOURCE_DIR}/tests/golden/h264"
          OVT_INDEX_BUILDER_SEEDS="${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_set_license(ovt_tests_syntax_h264_svc_mvc "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_h264_svc_mvc)

# WI-4.111b: 3D-AVC subset SPS extension and NAL 21 slice header, 3D-AVC view components in the index.
add_executable(ovt_tests_syntax_h264_3davc test_syntax_h264_3davc.cpp)
target_link_libraries(ovt_tests_syntax_h264_3davc PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_syntax_h264_3davc "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_syntax_h264_3davc)
