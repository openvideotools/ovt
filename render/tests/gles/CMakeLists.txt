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
  ../test_pick_gles.cpp
  ../test_android_native_gl.cpp
  ../test_plane_format.cpp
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
# #1736 (Reviewer D's ruling): the [gles_r16] cases (the 10-bit 4:2:0 NATIVE case and WI-A.411's plane format cases)
# once more on Mesa's own GLES 3.2, which has EXT_texture_norm16, so R16 UNORM is proven in CI next to the 3.0 lane's
# R16F fallback. The harness sets the 3.0 override only where none is set (gles_context.h).
add_test(NAME "render [gles_r16] cases on GLES 3.2 with EXT_texture_norm16" COMMAND ovt_tests_render_gles "[gles_r16]")
set_tests_properties(
  "render [gles_r16] cases on GLES 3.2 with EXT_texture_norm16"
  PROPERTIES LABELS "fast;render;gles" ENVIRONMENT "MESA_GLES_VERSION_OVERRIDE=3.2;OVT_REQUIRE_R16=1"
             ENVIRONMENT_MODIFICATION "${lsan_dtls_preload}")
# WI-A.411 step 4: the spec's test-only environment switch, on the 3.2 lane where R16 exists.
add_test(NAME "render OVT_RENDER_FORCE_NO_R16=1 forces R16F on GLES 3.2" COMMAND ovt_tests_render_gles
                                                                                 "[gles_force_env]")
set_tests_properties(
  "render OVT_RENDER_FORCE_NO_R16=1 forces R16F on GLES 3.2"
  PROPERTIES LABELS "fast;render;gles" ENVIRONMENT "MESA_GLES_VERSION_OVERRIDE=3.2;OVT_RENDER_FORCE_NO_R16=1"
             ENVIRONMENT_MODIFICATION "${lsan_dtls_preload}")
