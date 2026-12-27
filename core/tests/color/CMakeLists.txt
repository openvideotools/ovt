# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-3.532: ovt_hdr_measure (chapter 12 §12.3.12, chapter 10 §10.7) over synthetic PQ, HLG and SDR pictures, checked
# against a float64 reference written in the test (the method of tests/oracles/normalize/nits_reference.py).

# WI-1.240a: ovt_stream_color (chapter 12 §12.3.8) over the committed HDR / container-stream fixtures and the corpus
# HDR clips (test_stream_color.cpp, #1356).

# #1678: the bitstream probe on hand-built units (test_bitstream_probe.cpp).
# WI-1.514: ovt_color_to_json / ovt_color_from_json and the H.273 short names (test_color_json.cpp, #1362).
# WI-1.240d: ovt_color_hdr_kind (chapter 08 §8.4.6 step 3) over synthetic descriptions (test_hdr_kind.cpp) and the
# raw-stream fixtures (test_stream_color.cpp, #1577).

add_executable(ovt_tests_color test_bitstream_probe.cpp test_hdr_kind.cpp test_hdr_measure.cpp test_stream_color.cpp
                               test_color_json.cpp)
target_link_libraries(ovt_tests_color PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_color PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_compile_definitions(ovt_tests_color PRIVATE "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_color "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_color)
