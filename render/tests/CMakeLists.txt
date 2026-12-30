# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Tests of libovt-render: the third-party probes of WI-0.015/WI-0.017 and the render tests of chapter 10
# ("render tests" = ctest -R render_, §10.11; every chapter 10 work item adds its tests here).

# #1716: in the clang 16 ASan build, every test that loads lavapipe or Mesa EGL preloads Mesa's libLLVM
# (ovt_lsan_dtls_preload, also used by cli/CMakeLists.txt). Delete with the file once that build uses clang 17 or later.
include("${CMAKE_CURRENT_SOURCE_DIR}/lsan_dtls_preload.cmake")
ovt_lsan_dtls_preload(lsan_dtls_preload)

# WI-0.017: tp::moltenvk (macOS prebuilt) links directly, as ovt_render will (§13.5.6).
if(TARGET tp::moltenvk)
  ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)
  add_executable(ovt_tests_moltenvk_probe test_moltenvk_probe.cpp)
  target_link_libraries(ovt_tests_moltenvk_probe PRIVATE tp::moltenvk ovt::flags ${Catch2_TARGET})
  target_compile_definitions(ovt_tests_moltenvk_probe PRIVATE "OVT_MOLTENVK_DYLIB=\"$<TARGET_FILE:tp::moltenvk>\"")
  ovt_set_license(ovt_tests_moltenvk_probe "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_moltenvk_probe)
endif()

# WI-0.015: tp::placebo (Meson wrapper) links into a test that creates a pl_log.
if(TARGET tp::placebo)
  ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)
  add_executable(ovt_tests_placebo_probe test_placebo_probe.cpp)
  target_link_libraries(ovt_tests_placebo_probe PRIVATE tp::placebo ovt::flags ${Catch2_TARGET})
  ovt_set_license(ovt_tests_placebo_probe "LGPL-2.1-or-later")
  # Under ASan, the slow unwinder records the full allocation stack through the stripped Vulkan ICD, so the narrow
  # tests/asan.supp entry for lavapipe's enumeration leak can match its loader frame (#207). Only this binary pays for it.
  set(placebo_env ENVIRONMENT_MODIFICATION ${lsan_dtls_preload})
  if(OVT_ENABLE_SANITIZERS AND OVT_SANITIZER STREQUAL "asan-ubsan")
    list(APPEND placebo_env "LSAN_OPTIONS=string_append::fast_unwind_on_malloc=0")
  endif()
  ovt_catch_discover_tests(ovt_tests_placebo_probe ${placebo_env})
endif()

# WI-3.303c acceptance test 2: core's BT.2390 EETF (metrics/normalize/eetf.cpp) against libplacebo's CPU
# pl_tone_map_sample(). ovt_core never links libplacebo (ADR-003); this test binary links the core objects and libplacebo.
if(TARGET tp::placebo)
  add_executable(ovt_tests_render_eetf test_eetf_oracle.cpp)
  target_link_libraries(ovt_tests_render_eetf PRIVATE ovt_core_objects tp::placebo ovt::flags ${Catch2_TARGET})
  ovt_set_license(ovt_tests_render_eetf "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_render_eetf)
endif()

# libplacebo's GLES backend on a surfaceless Mesa EGL context, as OVT's shared context on Android has (patch 0003 of
# third_party/patches/libplacebo). Linux builds libplacebo with OpenGL (third_party/libplacebo.cmake); a system
# libplacebo (OVT_SYSTEM_LIBPLACEBO) lacks the patch, so the test is only built against the patched one.
if(TARGET tp::placebo AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID AND NOT OVT_SYSTEM_LIBPLACEBO)
  find_library(OVT_TEST_EGL_LIBRARY NAMES EGL)
  find_path(OVT_TEST_EGL_INCLUDE_DIR EGL/eglext.h)
  if(OVT_TEST_EGL_LIBRARY AND OVT_TEST_EGL_INCLUDE_DIR)
    add_executable(ovt_tests_placebo_gles test_placebo_gles.cpp)
    target_include_directories(ovt_tests_placebo_gles PRIVATE "${OVT_TEST_EGL_INCLUDE_DIR}")
    target_link_libraries(ovt_tests_placebo_gles PRIVATE tp::placebo "${OVT_TEST_EGL_LIBRARY}" ovt::flags
                                                         ${Catch2_TARGET})
    ovt_set_license(ovt_tests_placebo_gles "LGPL-2.1-or-later")
    # libEGL is the distribution's libglvnd dispatcher (MIT-style licence; Mesa behind it is MIT), test-only.
    ovt_set_dependency_license("${OVT_TEST_EGL_LIBRARY}" SOURCE system SPDX "MIT" LINKAGE shared)
    ovt_catch_discover_tests(ovt_tests_placebo_gles ENVIRONMENT_MODIFICATION ${lsan_dtls_preload})
  else()
    message(STATUS "ovt_tests_placebo_gles: EGL not found (libegl-dev), test not built")
  endif()
endif()

# WI-1.400: VideoSurface on an OffscreenTexture target (acceptance tests 1 and 2: lavapipe on Linux, MoltenVK on
# macOS). Links the shared libovt_render; the download helper is an exported internal symbol (src/surface/), so the
# test also sees render/src.
ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)
add_executable(ovt_tests_render test_h273_map.cpp test_init.cpp test_overlay_builder.cpp fixtures/make_synthetic.cpp)
target_link_libraries(ovt_tests_render PRIVATE ovt::render ovt::flags ${Catch2_TARGET})
target_include_directories(ovt_tests_render PRIVATE "${PROJECT_SOURCE_DIR}/render/src" "${CMAKE_CURRENT_SOURCE_DIR}")
# WI-1.402: the H.273 map (src/color/, exported internal symbols) speaks libplacebo's colour types, so the test also
# needs libplacebo's headers; it calls only pl_color_*_guess itself, everything else goes through libovt_render.
target_link_libraries(ovt_tests_render PRIVATE tp::placebo)
ovt_set_license(ovt_tests_render "LGPL-2.1-or-later")
# Each VideoSurface creates a Vulkan instance and meets the same lavapipe enumeration leak as the probe (#207), so the
# same per-binary slow unwinder lets the tests/asan.supp entry match.
set(render_env ENVIRONMENT_MODIFICATION ${lsan_dtls_preload})
if(OVT_ENABLE_SANITIZERS AND OVT_SANITIZER STREQUAL "asan-ubsan")
  list(APPEND render_env "LSAN_OPTIONS=string_append::fast_unwind_on_malloc=0")
endif()
ovt_catch_discover_tests(ovt_tests_render ${render_env})

# WI-1.400b: the library's log lines reach the ovt_set_logger callback through ovt_log_write, never stderr (§10.10). The
# test calls the internal emitter of src/log/ (exported internal symbols) and needs libplacebo's log header.
target_sources(ovt_tests_render PRIVATE test_log_sink.cpp)

# WI-1.401: plane upload and pl_frame construction (§10.3.1), in the same binary as the init test. The siting test
# reads tests/corpora/patterns/siting_checker.expected.json (WI-1.413).
ovt_find_package(nlohmann_json SPDX "MIT" TARGETS nlohmann_json::nlohmann_json HEADER_ONLY)
target_sources(ovt_tests_render PRIVATE test_plane_fill.cpp)
target_link_libraries(ovt_tests_render PRIVATE ${nlohmann_json_TARGET})
target_compile_definitions(ovt_tests_render PRIVATE "OVT_PATTERNS_DIR=\"${PROJECT_SOURCE_DIR}/tests/corpora/patterns\"")

# WI-1.403: ViewState -> pl_render_params, target frames, tone/gamut mapping, dithering (§10.3.2, §10.3.4, §10.3.5). The
# acceptance test synthesises tests/corpora/patterns/pq_patches_1000 from its expected.json.
target_sources(ovt_tests_render PRIVATE test_render_params.cpp)

# WI-1.404: offscreen interop export (§10.2.2). The shared-device test plays the Vulkan host on any desktop with a
# Vulkan 1.2 device; the Metal test (Objective-C++) reads the exported MTLTexture on macOS.
target_sources(ovt_tests_render PRIVATE test_interop_vulkan.cpp)
if(APPLE)
  enable_language(OBJCXX)
  target_sources(ovt_tests_render PRIVATE test_interop_metal.mm)
  set_source_files_properties(test_interop_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(ovt_tests_render PRIVATE "-framework Metal" "-framework Foundation")
endif()

# WI-4.452: measure() — linear measurement texture, reductions, PQ histogram, readback (§10.7.1-§10.7.4, §10.7.9).
target_sources(ovt_tests_render PRIVATE test_measure.cpp)

# WI-4.454a: waveform, vectorscope and CIE xy scope textures (§10.7.6-§10.7.7).
target_sources(ovt_tests_render PRIVATE test_scopes.cpp)

# WI-4.453: false-colour view, gamut-clip overlay, band fractions and gamut counts (§10.7.5, §10.7.8). The image goldens
# live in tests/golden/render/ (§10.9.2 item 6; OVT_UPDATE_GOLDEN=1 rewrites them, never on CI).
target_sources(ovt_tests_render PRIVATE test_false_color.cpp)
target_compile_definitions(ovt_tests_render
                           PRIVATE "OVT_RENDER_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/render\"")

# WI-1.406: NATIVE targets (§10.4.1): encoding choice, CAMetalLayer table, headroom rule, and the swapchain path on a
# headless surface (lavapipe; skipped without VK_EXT_headless_surface). On macOS, test_macos_metal.mm drives a real
# CAMetalLayer through MoltenVK.
target_sources(ovt_tests_render PRIVATE test_native_target.cpp)
# WI-1.411: the swapchain hint carries the content's static HDR metadata (§10.3.6).
target_sources(ovt_tests_render PRIVATE test_hint.cpp)
# WI-4.450: Kind::VulkanSurface targets on the host's instance and shared device (§10.4.2), headless surface.
target_sources(ovt_tests_render PRIVATE test_linux_vulkan_surface.cpp)
if(APPLE)
  target_sources(ovt_tests_render PRIVATE test_macos_metal.mm)
  set_source_files_properties(test_macos_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(ovt_tests_render PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_link_libraries(ovt_tests_render PRIVATE "-framework QuartzCore" "-framework Metal" "-framework CoreGraphics"
                                                 "-framework CoreFoundation")
endif()

# WI-1.407: display_probe() rules with a fake screen provider (§10.4.5); the platform stubs on other systems.
target_sources(ovt_tests_render PRIVATE test_display_caps.cpp)
# WI-4.458: the Android probe's rules, report store and re-probe hook (portable; the [threads] case is for TSan).
target_sources(ovt_tests_render PRIVATE test_display_caps_android.cpp)

# WI-A.401: the Android NATIVE target's EGL rules against a fake EGL (§10.4.3).
target_sources(ovt_tests_render PRIVATE test_android_dataspace.cpp)

# WI-1.406 step 5: the manual EDR tool for acceptance test 1 (needs a display; not registered with ctest).
if(APPLE)
  add_executable(ovt_manual_edr_pattern manual_edr_pattern.cpp manual_edr_window.mm)
  set_source_files_properties(manual_edr_window.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(ovt_manual_edr_pattern PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_link_libraries(ovt_manual_edr_pattern PRIVATE ovt::render ovt::flags ${nlohmann_json_TARGET}
                                                       "-framework AppKit" "-framework QuartzCore")
  target_compile_definitions(ovt_manual_edr_pattern
                             PRIVATE "OVT_PATTERNS_DIR=\"${PROJECT_SOURCE_DIR}/tests/corpora/patterns\"")
  ovt_set_license(ovt_manual_edr_pattern "LGPL-2.1-or-later")
endif()

# WI-2.431: overlay layer, heatmap LUTs and the heatmap/fill/hatch passes (§10.5). The tests read render/luts/ and the
# image golden tests/golden/render/heatmap_qp_viridis.png (OVT_UPDATE_GOLDEN=1 rewrites it, never on CI).
target_sources(ovt_tests_render PRIVATE test_overlay_layer.cpp)
target_include_directories(ovt_tests_render PRIVATE "${PROJECT_SOURCE_DIR}/render")
# WI-1.408: plane modes Y/U/V/gray and raw code values (§10.6.1). The image goldens are tests/golden/render/plane_*.png
# (png_io.h; OVT_UPDATE_GOLDEN=1 rewrites them, never on CI).
target_sources(ovt_tests_render PRIVATE test_plane_views.cpp)
# WI-A.411: the R16F plane fallback (#1736); its upload cases run in gles/.
target_sources(ovt_tests_render PRIVATE test_plane_format.cpp)
target_compile_definitions(ovt_tests_render
                           PRIVATE "OVT_RENDER_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/render\"")

# WI-2.433: SDF atlas, block labels and sample-value text (§10.5.5, R-ZOOM-3), with the image goldens
# labels_qp_zoom8.png, labels_zoom32.png and labels_zoom48_yuv.png.
target_sources(ovt_tests_render PRIVATE test_labels.cpp)
# WI-2.439: colour tables, legend data, contrast/halo rule and colour-blind simulation (§10.5.2). CPU only.
target_sources(ovt_tests_render PRIVATE test_overlay_legend.cpp test_overlay_contrast.cpp)

# WI-1.410: compare modes (§10.2.4, §10.6.4), with the image goldens diff_gain8.png and split_v.png.
target_sources(ovt_tests_render PRIVATE test_compare.cpp)

# WI-2.432: grid line pass with viewport/level culling (§10.5.3), with the image golden synthetic_4k_grid.png. The 4K
# partition-grid fixture is built in C++ (fixtures/make_grid.cpp), the twin of tools/gen_fixture_fb.py --kind grid.
target_sources(ovt_tests_render PRIVATE test_grid_lines.cpp fixtures/make_grid.cpp)

# WI-2.434: MV arrow and intra stroke passes (§10.5.4), golden tests/golden/render/synthetic_4k_mv.png.gz. The input is
# render/tests/fixtures/synthetic_4k_mv.fb when generate.py --fixtures has written it, else its in-memory twin.
target_sources(ovt_tests_render PRIVATE test_overlay_arrows.cpp)
# WI-2.438: R-8K-1 instance texture budget of the culled builder on synthetic_8k_mv (CPU only).
target_sources(ovt_tests_render PRIVATE test_overlay_8k_budget.cpp)

# WI-2.437: overlay cache and set_overlays() lifecycle (§10.5.8). The cache cases need no GPU; one [vulkan] case checks
# the re-upload skip and teardown with live handles.
target_sources(ovt_tests_render PRIVATE test_overlay_cache.cpp)
# WI-2.435: id buffer, readback and pick() (§10.5.7), probe colour math (§10.6.3).
target_sources(ovt_tests_render PRIVATE test_pick.cpp)
# WI-A.407: Pick.code[] through the probe's renderable copy (§10.5.7, #1089; also in gles/).
target_sources(ovt_tests_render PRIVATE test_pick_gles.cpp)
# WI-2.436: deblocking edges, reference-index fill and selection / probe / rectangle passes (§10.5.6 passes 3, 7, 10, 12),
# goldens tests/golden/render/{deblock_edges,refidx_fill,selection}.png; fixture in fixtures/make_misc.cpp.
target_sources(ovt_tests_render PRIVATE test_overlay_misc.cpp fixtures/make_misc.cpp)
# WI-A.408a AT3: VideoSurface::caps() and the unavailable overlay passes (also in gles/).
target_sources(ovt_tests_render PRIVATE test_renderer_caps.cpp)
target_compile_definitions(ovt_tests_render PRIVATE "OVT_RENDER_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")

# WI-1.409: view transform, zoom thresholds, sample grid and sample value (§10.2.3, §10.6.2). The transform tests are CPU
# only; the grid golden is tests/golden/render/grid_zoom8.png (OVT_UPDATE_GOLDEN=1 rewrites it, never on CI).
target_sources(ovt_tests_render PRIVATE test_view_transform.cpp)

# WI-1.471: the code-value histogram of the visible region (FR-PLN-006); CPU only.
target_sources(ovt_tests_render PRIVATE test_code_histogram.cpp)

# WI-1.412: PNG export (§10.8): HdrPng16 / SdrPng8 / ViewPng8 and their cICP, mDCV and cLLi chunks. The test decodes the
# exports with the vendored lodepng (third_party/lodepng), linked statically into the test as well.
target_sources(ovt_tests_render PRIVATE test_export.cpp)
target_link_libraries(ovt_tests_render PRIVATE lodepng::lodepng)

# WI-1.575: libplacebo/mpv render parity (§14.4.15) and measure() parity. Real frames decode through the core playback
# software path; the mpv references, their index render-parity.json and the nits_reference.py output live in
# tests/golden/render/ (tools/goldens/gen_render.py). [needs-corpus] cases take syn_h265_main10_pq_hdr from the corpus
# cache (nightly corpora jobs); the pq_patches_1000 cases read the committed pattern.
target_sources(ovt_tests_render PRIVATE test_render_parity.cpp)
target_link_libraries(ovt_tests_render PRIVATE ovt_test_support)

# WI-A.408a: the [gles] cases again on libplacebo's GLES backend (gles/CMakeLists.txt), where ovt_render_gles_test exists.
if(TARGET ovt_render_gles_test)
  add_subdirectory(gles)
endif()
