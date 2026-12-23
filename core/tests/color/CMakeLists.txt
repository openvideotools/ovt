# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-3.532: ovt_hdr_measure (chapter 12 §12.3.12, chapter 10 §10.7) over synthetic PQ, HLG and SDR pictures, checked
# against a float64 reference written in the test (the method of tests/oracles/normalize/nits_reference.py).

add_executable(ovt_tests_color test_hdr_measure.cpp)
target_link_libraries(ovt_tests_color PRIVATE ovt_core_objects ovt_test_support ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_color "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_color)
