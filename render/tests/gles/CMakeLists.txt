# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-A.408a and WI-A.408b acceptance tests 1 to 3 (SPEC-ASSUMPTION(#1530)): the render tests tagged [gles] again, on
# libplacebo's GLES backend over Mesa's surfaceless EGL (GLSL ES 3.00, render/tests/gles_context.h), against the same
# lavapipe goldens and the same §10.12 rule. They link ovt_render_gles_test (render/CMakeLists.txt). Their ctest names
# repeat those of ovt_tests_render, in this directory; the label `gles` tells them apart.

add_executable(
  ovt_tests_render_gles
  gles_main.cpp
  ../test_overlay_layer.cpp
  ../test_overlay_misc.cpp
  ../test_grid_lines.cpp
  ../test_view_transform.cpp
  ../test_renderer_caps.cpp
  ../test_overlay_arrows.cpp
  ../test_labels.cpp
  ../test_pick.cpp
  ../test_android_native_gl.cpp
  ../fixtures/make_synthetic.cpp
  ../fixtures/make_grid.cpp
  ../fixtures/make_misc.cpp)
target_include_directories(
  ovt_tests_render_gles PRIVATE "${PROJECT_SOURCE_DIR}/render" "${PROJECT_SOURCE_DIR}/render/src"
                                "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ovt_tests_render_gles PRIVATE ovt_render_gles_test ovt::flags Catch2::Catch2)
target_compile_definitions(
  ovt_tests_render_gles PRIVATE "OVT_RENDER_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/render\""
                                "OVT_RENDER_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../fixtures\"")
ovt_set_license(ovt_tests_render_gles "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_render_gles EXTRA_LABELS gles ENVIRONMENT_MODIFICATION ${lsan_dtls_preload})
