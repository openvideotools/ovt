# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Accessibility scan (chapter 11 §11.6, WI-A.453b): tst_a11y.qml opens every dock panel at 900 dp with the touch layout
# and checks that every control is at least 48 x 48 dip (§11.5.4).
qt_add_executable(ovt_tests_app_a11y MANUAL_FINALIZATION test_a11y.cpp)
set_target_properties(ovt_tests_app_a11y PROPERTIES AUTOMOC ON)
ovt_studio_add_qml_module(ovt_tests_app_a11y)
target_link_libraries(ovt_tests_app_a11y PRIVATE Qt6::QuickTest)
target_compile_definitions(ovt_tests_app_a11y PRIVATE "QUICK_TEST_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_app_a11y "GPL-3.0-or-later")
qt_finalize_executable(ovt_tests_app_a11y)
ovt_studio_silence_generated(ovt_tests_app_a11y)
_ovt_studio_describe_qt(ovt_tests_app_a11y)
add_test(NAME ovt_tests_app_a11y COMMAND ovt_tests_app_a11y)
set_tests_properties(ovt_tests_app_a11y PROPERTIES LABELS "fast;gui" TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
