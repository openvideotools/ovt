# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Qt-free host tests of app/src/platform. Added from tests/CMakeLists.txt on non-Android builds, with or without
# OVT_BUILD_GUI, so the sanitizer lanes build them.

ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)

# ---- External window handover (WI-A.454, §11.5.5 item 6): the Android sibling's window between the UI thread and the
# renderer, with fake windows (portable, so it runs on every CI platform; [threads], so also under TSan) -----------
add_executable(ovt_tests_app_window_handover test_external_window_handover.cpp
                                             "${PROJECT_SOURCE_DIR}/app/src/platform/external_window_handover.cpp")
target_include_directories(ovt_tests_app_window_handover PRIVATE "${PROJECT_SOURCE_DIR}/app/src")
target_link_libraries(ovt_tests_app_window_handover PRIVATE ovt::flags ${Catch2_TARGET})
ovt_set_license(ovt_tests_app_window_handover "GPL-3.0-or-later")
ovt_catch_discover_tests(ovt_tests_app_window_handover)
