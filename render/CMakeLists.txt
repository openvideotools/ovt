# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# libovt-render (chapter 13 §13.2.1: ovt_render, libovt_render.so.1, SHARED, LGPL-2.1-or-later; chapter 10 §10.1.3).
# WI-1.400 creates the library: the public headers of §10.2 and the OffscreenTexture skeleton of VideoSurface on
# libplacebo's Vulkan backend. Later chapter 10 work items add their sources to ovt_render.

add_library(ovt_render SHARED src/color/h273_map.cpp src/surface/video_surface_impl.cpp)
# WI-1.400b: every log line of the library goes through ovt_log_write (§10.10, chapter 12 §12.3.4).
target_sources(ovt_render PRIVATE src/log/render_log.cpp)
# WI-2.430: OverlayBuilder, CPU side (§10.5.1, §10.5.5).
target_sources(ovt_render PRIVATE src/overlay/builder.cpp src/overlay/heatmap_source.cpp)
add_library(ovt::render ALIAS ovt_render)
# WI-1.401: Picture -> pl_frame upload (§10.3.1).
target_sources(ovt_render PRIVATE src/pipeline/frame_upload.cpp)
# WI-A.411: the plane texture format, with the R16F fallback for GLES 3.0 without EXT_texture_norm16 (#1736).
target_sources(ovt_render PRIVATE src/pipeline/plane_format.cpp)
# WI-1.403: ViewState -> pl_render_params, target frames, dithering (§10.3.2, §10.3.4, §10.3.5).
target_sources(ovt_render PRIVATE src/pipeline/render_params.cpp)
# WI-1.408: plane modes Y/U/V/gray and raw code values (§10.6.1).
target_sources(ovt_render PRIVATE src/pipeline/plane_views.cpp)
# WI-1.409: view transform, zoom thresholds, sample grid and sample value (§10.2.3, §10.6.2).
target_sources(ovt_render PRIVATE src/pipeline/view_transform.cpp src/pipeline/sample_grid.cpp)
# WI-1.410: compare modes (§10.2.4, §10.6.4); src/shaders/diff.glsl is embedded by the WI-2.431 loop below.
target_sources(ovt_render PRIVATE src/pipeline/compare.cpp src/pipeline/compare_convert.cpp)
# libplacebo without timestamp queries (MoltenVK query-pool use-after-free, see the source).
target_sources(ovt_render PRIVATE src/surface/vk_no_timestamps.cpp)
# WI-1.404: offscreen interop export, one pl_gpu per §10.2.2 interop row (Metal texture, shared Vulkan device, GL).
target_sources(ovt_render PRIVATE src/platform/offscreen.cpp)
# WI-4.452: HDR measurements (§10.7.1-§10.7.4, §10.7.9). The GLSL of render/src/shaders/ is embedded as string
# constants in a generated header (cmake/OvtEmbedShaders.cmake).
# WI-4.453 adds the false-colour and gamut-clip views (§10.7.5, §10.7.8) on the same Q.
target_sources(ovt_render PRIVATE src/measure/linear_pass.cpp src/measure/reduce.cpp src/measure/histogram.cpp
                                  src/measure/measurer.cpp src/measure/false_color.cpp)
# WI-1.471: the code-value histogram of the visible region (FR-PLN-006), CPU only, for the Histogram panel.
target_sources(ovt_render PRIVATE src/measure/code_histogram.cpp)
# WI-4.454: waveform, vectorscope and CIE xy scope textures (§10.7.6-§10.7.7).
target_sources(ovt_render PRIVATE src/measure/scopes.cpp src/measure/gamut_tables.cpp)
# WI-1.412: PNG export of the picture and the view (§10.8) with the vendored lodepng (third_party/lodepng, Zlib), linked
# statically and hidden inside libovt_render.
add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/lodepng" "${CMAKE_BINARY_DIR}/third_party/lodepng")
target_sources(ovt_render PRIVATE src/export/png_export.cpp)
target_link_libraries(ovt_render PRIVATE lodepng::lodepng)
include(OvtEmbedShaders)
ovt_embed_shaders(
  "${CMAKE_CURRENT_BINARY_DIR}/generated/measure_shaders.h"
  kShaderMeasurePrep
  src/shaders/measure_prep.frag
  kShaderReduce8
  src/shaders/reduce8.frag
  kShaderAccumulate
  src/shaders/accumulate.glsl
  kShaderFalseColor
  src/shaders/false_color.frag)
ovt_embed_shaders("${CMAKE_CURRENT_BINARY_DIR}/generated/scope_shaders.h" kShaderScopes src/shaders/scopes.glsl
                  kShaderScopeClear src/shaders/scope_clear.glsl kShaderScopeResolve src/shaders/scope_resolve.frag)
target_include_directories(ovt_render PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

# WI-1.406: NATIVE targets (§10.4.1). The portable rules build everywhere; the macOS CAMetalLayer target is
# Objective-C++ with ARC and links the frameworks it calls (system frameworks, no licence entry).
target_sources(ovt_render PRIVATE src/platform/native_target.cpp)
# WI-4.450: DisplayTarget::Kind::VulkanSurface (the Linux host's child QWindow, §10.4.2); portable, so every platform.
target_sources(ovt_render PRIVATE src/platform/linux_vulkan_surface.cpp)
if(APPLE)
  enable_language(OBJCXX)
  target_sources(ovt_render PRIVATE src/platform/macos_metal.mm)
  set_source_files_properties(src/platform/macos_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_target_properties(ovt_render PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_link_libraries(ovt_render PRIVATE "-framework AppKit" "-framework QuartzCore" "-framework Metal")
endif()

# WI-A.401: the EGL side of the Android NATIVE target (§10.4.3). The rules are portable (host tests with a fake EGL);
# android_egl.cpp is the real EGL + ANativeWindow backend.
target_sources(ovt_render PRIVATE src/platform/android_egl_rules.cpp)
# #1989: OpenGL passes push every uniform (libplacebo patch 0004); portable, so the host GLES tests run it.
target_sources(ovt_render PRIVATE src/platform/gl_uniforms.cpp)
# #1989 (debug tests, log only): the first NATIVE GL draw's diagnostic; portable (libplacebo only). Removed with #1989.
target_sources(ovt_render PRIVATE src/surface/native_diag.cpp)
if(ANDROID)
  target_sources(ovt_render PRIVATE src/platform/android_egl.cpp)
  target_link_libraries(ovt_render PRIVATE android nativewindow log EGL)
endif()

# WI-1.407: display_probe() (§10.4.5). The rules are portable; one platform file queries the screen.
target_sources(ovt_render PRIVATE src/platform/display_caps_rules.cpp)
# WI-4.458: the Android probe's report store, rules and re-probe hook; portable, so the host tests run them.
target_sources(ovt_render PRIVATE src/platform/display_caps_android_rules.cpp)
if(APPLE)
  target_sources(ovt_render PRIVATE src/platform/display_caps_macos.mm)
  set_source_files_properties(src/platform/display_caps_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif(ANDROID)
  target_sources(ovt_render PRIVATE src/platform/display_caps_android.cpp)
else()
  target_sources(ovt_render PRIVATE src/platform/display_caps_linux.cpp)
endif()

# WI-4.544: ovt_render_probe_json() for `ovt doctor` (chapter 12 §12.2.16): Vulkan devices and display capabilities.
ovt_find_package(nlohmann_json SPDX "MIT" TARGETS nlohmann_json::nlohmann_json HEADER_ONLY)
target_sources(ovt_render PRIVATE src/render_probe.cpp)
target_link_libraries(ovt_render PRIVATE ${nlohmann_json_TARGET})

# WI-2.431: overlay layer, heatmap LUTs (render/luts/, tools/gen_luts.py) and the heatmap/fill/hatch passes (§10.5).
# The GLSL bodies in src/shaders/ are embedded as raw strings in generated headers (shaders/<name>_glsl.h).
target_sources(ovt_render PRIVATE src/overlay/overlay_layer.cpp src/overlay/pass_fill.cpp src/overlay/pass_dialect.cpp)
# WI-2.439: overlay colour tables (kOverlayColors, kOverlayColorsCvd), halo rule and legend data (§10.5.2).
target_sources(ovt_render PRIVATE src/overlay/overlay_colors.cpp)
# WI-2.434: MV arrow and intra stroke instances (2.434a) and passes 8-9 by vertex pulling (2.434b, §10.5.4).
target_sources(ovt_render PRIVATE src/overlay/arrow_instances.cpp src/overlay/pass_arrows.cpp)
# WI-2.432: grid line pass with viewport/level culling (§10.5.3).
target_sources(ovt_render PRIVATE src/overlay/pass_lines.cpp)
# WI-2.437: overlay cache (LRU of 8 built OverlaySets per surface, §10.5.8) and the set_overlays() lifecycle.
target_sources(ovt_render PRIVATE src/overlay/overlay_cache.cpp)
# WI-2.435: id buffer, readback and probe windows (§10.5.7) and the probe's CPU colour math (§10.6.3).
target_sources(ovt_render PRIVATE src/overlay/idbuffer.cpp src/color/cpu_convert.cpp)
# WI-A.407: the probe's code values through a renderable copy where the plane texture cannot be read back (GLES).
target_sources(ovt_render PRIVATE src/gl/probe_readback.cpp)
# WI-2.436: deblocking edges (cell pass 7, src/shaders/deblock.glsl) and the selection / probe / rectangle marks (§10.5.6).
target_sources(ovt_render PRIVATE src/overlay/pass_misc.cpp)
# WI-2.433: block label strings (§10.5.5) and overlay pass 11 (block labels, sample-value text of R-ZOOM-3) from the
# SDF atlas render/fonts/dejavu_sans_mono_sdf.h (tools/gen_sdf_atlas.py, Bitstream Vera licence in
# render/fonts/LICENSE.DejaVu).
target_sources(ovt_render PRIVATE src/overlay/label_text.cpp src/overlay/pass_labels.cpp)
foreach(shader IN ITEMS arrows deblock diff fill hatch heatmap lines sdf_text)
  set(shader_src "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/${shader}.glsl")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${shader_src}")
  file(READ "${shader_src}" OVT_SHADER_TEXT)
  string(SUBSTRING "${shader}" 0 1 shader_head)
  string(SUBSTRING "${shader}" 1 -1 shader_tail)
  string(TOUPPER "${shader_head}" shader_head)
  set(OVT_SHADER_SYMBOL "k${shader_head}${shader_tail}")
  file(
    CONFIGURE
    OUTPUT
    "${CMAKE_CURRENT_BINARY_DIR}/shaders/${shader}_glsl.h"
    CONTENT
    "// Generated by render/CMakeLists.txt from render/src/shaders/${shader}.glsl; do not edit.\n#pragma once\nnamespace ovt::render::shaders {\ninline constexpr const char* @OVT_SHADER_SYMBOL@ = R\"glsl(@OVT_SHADER_TEXT@)glsl\";\n}  // namespace ovt::render::shaders\n"
    @ONLY)
endforeach()
target_include_directories(ovt_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")

target_include_directories(
  ovt_render PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
                    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

# The public headers include ovt/color.h (ovt_core) and ovt_model_generated.h (ovt_schemas, build tree only, as for
# the core module objects). libplacebo is a static archive linked privately: its symbols stay hidden inside
# libovt_render (ovt::flags sets -fvisibility=hidden), and tp::placebo carries the Vulkan loader (Linux/Android) or
# MoltenVK (macOS) of WI-0.015/WI-0.017.
target_link_libraries(ovt_render PUBLIC ovt::core "$<BUILD_INTERFACE:ovt_schemas>" PRIVATE tp::placebo ovt::flags)
# WI-1.400 step 1: on macOS ovt_render links the prebuilt MoltenVK of WI-0.017 directly (§13.5.6).
if(TARGET tp::moltenvk)
  target_link_libraries(ovt_render PRIVATE tp::moltenvk)
endif()

# WI-1.404: Interop::GlTexture loads GL through EGL and needs GLES 3.0 for its fence; libplacebo has an OpenGL backend
# on Android (and in system packages, which a local OVT_SYSTEM_LIBPLACEBO build may use). Elsewhere the GL row is
# compiled out.
if(ANDROID OR OVT_SYSTEM_LIBPLACEBO)
  find_library(OVT_GLES_LIBRARY NAMES GLESv3 GLESv2)
  find_library(OVT_EGL_LIBRARY NAMES EGL)
  if(OVT_GLES_LIBRARY AND OVT_EGL_LIBRARY)
    target_link_libraries(ovt_render PRIVATE "${OVT_GLES_LIBRARY}" "${OVT_EGL_LIBRARY}")
    target_compile_definitions(ovt_render PRIVATE OVT_RENDER_HAVE_GLES=1)
  endif()
endif()

# SONAME libovt_render.so.1 (chapter 13 §13.2.1).
set_target_properties(ovt_render PROPERTIES OUTPUT_NAME ovt_render EXPORT_NAME render VERSION "1.0.0" SOVERSION "1")
ovt_set_license(ovt_render "LGPL-2.1-or-later")

# WI-A.408a acceptance tests 1 and 3 (SPEC-ASSUMPTION(#1530)): the overlay passes on libplacebo's GLES backend in
# hosted Linux CI. Linux builds of libovt_render leave the GL row out, so the tests link this static copy of the same
# sources with it compiled in (and with the GL output host-readable, OVT_RENDER_GLES_TEST). Test-only, never installed.
if(OVT_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID AND NOT OVT_SYSTEM_LIBPLACEBO)
  find_library(OVT_TEST_GLES_LIBRARY NAMES GLESv2)
  find_library(OVT_TEST_EGL_LIBRARY NAMES EGL)
  if(OVT_TEST_GLES_LIBRARY AND OVT_TEST_EGL_LIBRARY)
    get_target_property(ovt_render_sources ovt_render SOURCES)
    add_library(ovt_render_gles_test STATIC EXCLUDE_FROM_ALL ${ovt_render_sources})
    target_include_directories(ovt_render_gles_test PUBLIC "$<TARGET_PROPERTY:ovt_render,INCLUDE_DIRECTORIES>")
    target_compile_definitions(ovt_render_gles_test PUBLIC OVT_RENDER_HAVE_GLES=1 OVT_RENDER_GLES_TEST=1)
    target_link_libraries(
      ovt_render_gles_test PUBLIC ovt::core "$<BUILD_INTERFACE:ovt_schemas>" tp::placebo lodepng::lodepng
                                  ${nlohmann_json_TARGET} "${OVT_TEST_GLES_LIBRARY}" "${OVT_TEST_EGL_LIBRARY}"
      PRIVATE ovt::flags)
    ovt_set_license(ovt_render_gles_test "LGPL-2.1-or-later")
    # The distribution's libglvnd dispatchers (MIT-style licence; Mesa behind them is MIT), test-only.
    ovt_set_dependency_license("${OVT_TEST_GLES_LIBRARY}" SOURCE system SPDX "MIT" LINKAGE shared)
    ovt_set_dependency_license("${OVT_TEST_EGL_LIBRARY}" SOURCE system SPDX "MIT" LINKAGE shared)
  elseif(DEFINED ENV{OVT_REQUIRE_VULKAN})
    # The hosted Linux lanes (setup-ovt) install libegl1-mesa-dev and libgles-dev (tools/apt-packages.txt): there the
    # GLES tests are required, not skipped.
    message(FATAL_ERROR "ovt_render_gles_test: libEGL or libGLESv2 not found (libegl1-mesa-dev, libgles-dev)")
  endif()
endif()

if(OVT_BUILD_TESTS)
  add_subdirectory(tests)
endif()
