# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# GUI tests (chapter 11 §11.9, WI-1.450): Catch2 tests of the C++ models (app/tests/models) and the Qt Quick Test
# runner of the QML files (app/tests/qml). Both are in the fast lane and need no display (offscreen).

find_package(Qt6 6.4 REQUIRED COMPONENTS QuickTest Test)
# ovt_find_package targets are directory-scoped (core/tests found Catch2 for itself).
ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)

# ---- Models: Settings, Platform, JobsModel, SelectionModel, LogSink, DiagnosticsModel, Timeline index model, Keymap,
# Go to, Project and RecentFiles, without QML ---------------------------------------------------------------------
add_executable(
  ovt_tests_app_models
  models/test_settings.cpp
  models/test_jobs_model.cpp
  models/test_selection_model.cpp
  models/test_log_sink.cpp
  models/test_diagnostics_model.cpp
  models/test_file_diagnostics.cpp
  models/test_project.cpp
  models/test_series_aggregator.cpp
  models/test_stream_index_model.cpp
  models/test_timeline_viewport.cpp
  models/test_ref_graph_layout.cpp
  models/test_unit_list_model.cpp
  ../src/project.cpp
  models/test_keymap.cpp
  models/test_goto_parser.cpp
  models/test_file_open_relay.cpp
  models/test_spec_ref.cpp
  models/test_about_info.cpp
  ../src/about_info.cpp
  models/test_dock_model.cpp
  models/test_bookmarks_model.cpp
  models/test_frame_analysis_store.cpp
  models/test_stream_session.cpp
  ../src/stream_session.cpp
  ../src/platform/android_content.cpp
  models/test_container_tree_model.cpp
  models/test_container_info_tabs.cpp
  ../src/models/container_tree_model.cpp
  ../src/models/field_table_model.cpp
  ../src/models/fragment_model.cpp
  ../src/models/sample_table_model.cpp
  ../src/models/edit_list_model.cpp
  ../src/models/encryption_model.cpp
  ../src/models/analysis_host.cpp
  models/test_stats_aggregator.cpp
  models/test_stats_csv_identity.cpp
  models/test_fb_reflection.cpp
  models/test_stream_summary.cpp
  ../src/models/stream_summary.cpp
  ../src/models/stream_summary_model.cpp
  models/test_selection_info_model.cpp
  ../src/models/selection_info_model.cpp
  models/test_block_grid_model.cpp
  models/test_block_grid_real.cpp
  ../src/models/block_grid_model.cpp
  models/test_hrd_model.cpp
  ../src/models/hrd_model.cpp
  models/test_copy_as_json.cpp
  ../src/copy_as_json.cpp
  models/test_export_actions.cpp
  ../src/export_actions.cpp
  models/test_extract_and_fa_export.cpp
  ../src/extract_actions.cpp
  ../src/fb_reflection.cpp
  ../../core/src/model/bfbs_resources.cpp
  models/test_sample_streams.cpp
  models/test_picture_controller.cpp
  picture/test_picture_decode_feed.cpp
  picture/test_pinned_probe_prev_decode.cpp
  ../src/picture_decode_feed.cpp
  models/test_compare_feed_b.cpp
  ../src/compare_feed_b.cpp
  models/test_overlay_modes.cpp
  ../src/overlay_modes.cpp
  models/test_render_error.cpp
  ../src/render_error.cpp
  models/test_frame_navigation.cpp
  ../src/frame_navigator.cpp
  ../src/models/frame_navigation.cpp
  models/test_playback.cpp
  ../src/playback_controller.cpp
  ../src/models/playback_schedule.cpp
  models/test_compare_controller.cpp
  models/test_dual_view_controller.cpp
  models/test_panel_state_roundtrip.cpp
  models/test_hdr_metadata_model.cpp
  models/test_color_override.cpp
  ../src/color_override.cpp
  models/test_hdr_monitor_window.cpp
  ../src/models/hdr_monitor_window.cpp
  models/test_histogram_model.cpp
  ../src/models/histogram_model.cpp
  models/test_android_state.cpp
  ../src/platform/android_state.cpp
  models/test_hex_model.cpp
  models/test_syntax_tree_model.cpp
  ../src/models/syntax_glossary.cpp
  ../src/models/syntax_tree_model.cpp
  ../src/models/syntax_filter_proxy.cpp
  ../src/picture_controller.cpp
  ../src/compare_controller.cpp
  ../src/dual_view_controller.cpp
  ../src/models/hdr_metadata_model.cpp
  ../src/models/hex_model.cpp
  ../../core/src/syntax/common/h273_names.cpp
  ../src/settings.cpp
  ../src/keymap.cpp
  ../src/goto_parser.cpp
  ../src/file_open_relay.cpp
  ../src/spec_ref.cpp
  ../src/platform/platform.cpp
  ../src/platform/shell_bridge.cpp
  models/test_shell_bridge.cpp
  ../src/models/jobs_model.cpp
  ../src/models/sample_streams.cpp
  ../src/models/selection_model.cpp
  ../src/models/log_sink.cpp
  ../src/models/diagnostics_model.cpp
  ../src/models/file_diagnostics.cpp
  ../src/models/series_aggregator.cpp
  ../src/models/frame_table.cpp
  ../src/models/stream_index_adapter.cpp
  ../src/models/stream_index_model.cpp
  ../src/models/timeline_viewport.cpp
  ../src/models/timeline_geometry.cpp
  ../src/models/ref_graph_layout.cpp
  ../src/models/unit_list_model.cpp
  ../src/models/bookmarks_model.cpp
  ../src/models/frame_analysis_store.cpp
  ../src/models/stats_aggregator.cpp
  ../../core/src/analysis/stats_csv.cpp
  ../../core/src/model/yuview_csv.cpp
  ../src/dock/dock_model.cpp)
set_target_properties(ovt_tests_app_models PROPERTIES AUTOMOC ON)
qt_add_resources(
  ovt_tests_app_models
  settings_schema
  PREFIX
  /qt/qml/OvtStudio
  BASE
  "${PROJECT_SOURCE_DIR}/docs/spec/schemas"
  FILES
  "${PROJECT_SOURCE_DIR}/docs/spec/schemas/settings.schema.json"
  "${PROJECT_SOURCE_DIR}/docs/spec/schemas/ovtproj.schema.json")
# The Syntax panel's glossary (WI-1.457), at the path the application module gives it.
set_source_files_properties("${PROJECT_SOURCE_DIR}/docs/spec/02-glossary.md" PROPERTIES QT_RESOURCE_ALIAS glossary.md)
qt_add_resources(ovt_tests_app_models glossary PREFIX /qt/qml/OvtStudio FILES
                 "${PROJECT_SOURCE_DIR}/docs/spec/02-glossary.md")
target_include_directories(ovt_tests_app_models PRIVATE ../src ../src/platform models . ../../core/src)
# WI-2.524b acceptance test 1 runs this build's ovt binary over the mock analysis plugin, when both are built.
if(TARGET ovt_cli AND TARGET ovt_plugin_mock)
  add_dependencies(ovt_tests_app_models ovt_cli ovt_plugin_mock)
  target_compile_definitions(
    ovt_tests_app_models
    PRIVATE "OVT_TEST_OVT_EXE=\"$<TARGET_FILE:ovt_cli>\"" "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
            "OVT_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\"")
endif()
target_link_libraries(
  ovt_tests_app_models
  PRIVATE Qt6::Core
          Qt6::Gui
          Qt6::Qml
          Qt6::Quick
          Qt6::Test
          ovt::core
          "$<BUILD_INTERFACE:ovt_schemas>"
          ovt::flags
          ${Catch2_TARGET}
          ovt_test_support)
target_compile_definitions(ovt_tests_app_models PRIVATE QT_NO_KEYWORDS "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
# OverlayModes (WI-2.481): the Legend data is ovt_render_legend of libovt-render, where it is built.
if(TARGET ovt::render)
  target_link_libraries(ovt_tests_app_models PRIVATE ovt::render)
  target_compile_definitions(ovt_tests_app_models PRIVATE OVT_HAVE_RENDER=1)
  # The Histogram panel's code-value reduction (measure/code_histogram.h, WI-1.471).
  target_include_directories(ovt_tests_app_models PRIVATE "${PROJECT_SOURCE_DIR}/render/src")
else()
  target_include_directories(ovt_tests_app_models PRIVATE "${PROJECT_SOURCE_DIR}/render/include")
endif()
# WI-1.471: with the HEVC plugin the histogram ATs fail rather than skip without an H.265 decoder; AT5 compares with
# the built `ovt dump --histogram y`.
if(OVT_BUILD_PLUGIN_DE265)
  target_compile_definitions(ovt_tests_app_models PRIVATE OVT_TEST_EXPECT_H265_DECODER=1)
endif()
if(TARGET ovt_cli)
  add_dependencies(ovt_tests_app_models ovt_cli)
  target_compile_definitions(ovt_tests_app_models PRIVATE "OVT_TEST_CLI_EXE=\"$<TARGET_FILE:ovt_cli>\"")
endif()
# Picture overlay plumbing (WI-2.481b): the feed and apply_overlays() against a recording VideoSurface. render/src for
# the complete OverlaySet the recorded set is read through.
if(OVT_STUDIO_PICTURE_HOST)
  target_sources(ovt_tests_app_models PRIVATE models/test_picture_overlays.cpp ../src/picture_overlays.cpp
                                              ../src/picture_overlay_feed.cpp)
  target_include_directories(ovt_tests_app_models PRIVATE "${PROJECT_SOURCE_DIR}/render/src")
endif()
ovt_set_license(ovt_tests_app_models "GPL-3.0-or-later")
_ovt_studio_describe_qt(ovt_tests_app_models)
# OVT_PLUGIN_PATH: the [needs-corpus] cases of the Statistics panel and the file-open chain analyse real frames with the
# plugins built into this tree (plugins/lib), as the Mini run of WI-2.485 needed. OVT_CACHE_DIR: the analyses these
# tests open use a cache folder of the build tree, not the runner user's cache (#1539: the Mini keeps that one).
# The mock analysis plugin (core/tests/analysis/mock_plugin) is on the path too: the About tests (FR-GEN-010) need a
# known plugin in the list.
get_property(_ovt_mock_plugins GLOBAL PROPERTY OVT_MOCK_PLUGIN_TARGETS)
if(OVT_MOCK_PLUGIN_ROOT AND _ovt_mock_plugins)
  add_dependencies(ovt_tests_app_models ${_ovt_mock_plugins})
  target_compile_definitions(ovt_tests_app_models PRIVATE OVT_HAVE_MOCK_PLUGIN=1)
endif()
# about_info.cpp prints the product name (app/CMakeLists.txt defines it for ovt_studio only).
target_compile_definitions(ovt_tests_app_models PRIVATE "OVT_PRODUCT_NAME_VALUE=\"${OVT_PRODUCT_NAME}\"")
add_dependencies(ovt_tests_app_models ovt_version_header)
set(_ovt_models_env "OVT_PLUGIN_PATH=path_list_append:${PROJECT_BINARY_DIR}/plugins/lib"
                    "OVT_CACHE_DIR=set:${CMAKE_CURRENT_BINARY_DIR}/ovt_test_cache")
if(OVT_MOCK_PLUGIN_ROOT)
  list(APPEND _ovt_models_env "OVT_PLUGIN_PATH=path_list_append:${OVT_MOCK_PLUGIN_ROOT}/mock")
endif()
ovt_catch_discover_tests(ovt_tests_app_models EXTRA_LABELS gui ENVIRONMENT_MODIFICATION ${_ovt_models_env})

# ---- Test IPC (WI-1.465): the command dispatch and the socket server against a small QML scene -----------------
# Only with OVT_ENABLE_TEST_IPC (app/CMakeLists.txt). Its own executable: it needs a QGuiApplication on the offscreen platform, the model tests a QCoreApplication.
if(OVT_ENABLE_TEST_IPC)
  add_executable(ovt_tests_app_testipc testipc/test_test_ipc.cpp ../src/testipc/command_dispatch.cpp
                                       ../src/testipc/test_ipc_server.cpp)
  set_target_properties(ovt_tests_app_testipc PROPERTIES AUTOMOC ON)
  target_include_directories(ovt_tests_app_testipc PRIVATE ../src)
  target_link_libraries(ovt_tests_app_testipc PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Test ovt::flags
                                                      ${Catch2_TARGET})
  target_compile_definitions(ovt_tests_app_testipc PRIVATE QT_NO_KEYWORDS)
  ovt_set_license(ovt_tests_app_testipc "GPL-3.0-or-later")
  _ovt_studio_describe_qt(ovt_tests_app_testipc)
  ovt_catch_discover_tests(ovt_tests_app_testipc EXTRA_LABELS gui ENVIRONMENT_MODIFICATION
                           "QT_QPA_PLATFORM=set:offscreen")
endif()

# ---- QML: tst_main.qml runs against the same module as the application ---------------------------------------
qt_add_executable(ovt_tests_app_qml MANUAL_FINALIZATION qml/tst_main.cpp)
ovt_studio_add_qml_module(ovt_tests_app_qml)
# core/tests: the in-memory MP4 builder of the Container panel test (header only).
target_include_directories(ovt_tests_app_qml PRIVATE . ../../core/tests)
target_link_libraries(ovt_tests_app_qml PRIVATE Qt6::QuickTest)
target_compile_definitions(ovt_tests_app_qml PRIVATE "QUICK_TEST_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/qml\""
                                                     "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
ovt_set_license(ovt_tests_app_qml "GPL-3.0-or-later")
qt_finalize_executable(ovt_tests_app_qml)
ovt_studio_silence_generated(ovt_tests_app_qml)
_ovt_studio_describe_qt(ovt_tests_app_qml)
if(OVT_MOCK_PLUGIN_ROOT AND _ovt_mock_plugins)
  add_dependencies(ovt_tests_app_qml ${_ovt_mock_plugins})
  set(_ovt_qml_plugin_env "OVT_PLUGIN_PATH=${OVT_MOCK_PLUGIN_ROOT}/mock")
endif()
# One CTest entry per tst_*.qml file (#1666), named like the OpenGL lane below: ovt_tests_app_qml:<file>. The files run
# in parallel under `ctest -j`, a hang fails after 60 s and names its file, and `ctest -R ovt_tests_app_qml` still
# selects them all. As one process the suite needed 42 to 54 s in CI and 59 s locally (#1691); the slowest file takes
# about 6 s. A new file joins by itself (the glob is re-checked at build time).
file(GLOB _ovt_qml_suite_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qml/tst_*.qml")
foreach(_ovt_qml_file IN LISTS _ovt_qml_suite_files)
  get_filename_component(_name "${_ovt_qml_file}" NAME_WE)
  # Fail, don't vanish: a file with no test function runs zero cases and still exits 0 (Qt Quick Test prints nothing
  # for a file without a TestCase), so it gets a failing entry of its own instead.
  file(STRINGS "${_ovt_qml_file}" _ovt_qml_cases REGEX "function test_")
  if(NOT _ovt_qml_cases)
    message(WARNING "${_name}.qml has no test_ function: it would run zero cases (#1666)")
    add_test(NAME "ovt_tests_app_qml:${_name}:no_test_function" COMMAND "${CMAKE_COMMAND}" -E false)
    set_tests_properties("ovt_tests_app_qml:${_name}:no_test_function" PROPERTIES LABELS "fast;gui")
  endif()
  add_test(NAME "ovt_tests_app_qml:${_name}" COMMAND ovt_tests_app_qml -input "${_ovt_qml_file}")
  set_tests_properties("ovt_tests_app_qml:${_name}" PROPERTIES LABELS "fast;gui" TIMEOUT 60 ENVIRONMENT
                                                               "QT_QPA_PLATFORM=offscreen;${_ovt_qml_plugin_env}")
endforeach()
unset(_ovt_qml_suite_files)
unset(_ovt_qml_cases)

# ---- The pixel tests again under OpenGL (#1875) -----------------------------------------------------------------
# The suite above runs offscreen, which is Qt's software scene graph. Some drawing works there and not on a GPU: a
# filled QtQuick.Shapes triangle (GeometryRenderer) drew under software and drew nothing under OpenGL or on the Pixel
# Fold (#1863). So every QML test file that checks pixels (it calls grabImage or grabToImage) runs a second time on a
# real RHI: OpenGL under xvfb with Mesa's llvmpipe (xvfb and libgl1-mesa-dri: tools/apt-packages.txt). A new pixel
# test joins this lane by itself. gl_backend_check.qml fails if Qt fell back to another backend. Linux only, and
# only where xvfb-run exists; macOS (Metal) and Android are not covered here.
set(_ovt_qml_gl_not_pixel_tests
    # It checks that the runner is offscreen, which this lane is not; its grab only checks a size.
    tst_Smoke.qml)
if(NOT APPLE AND NOT ANDROID)
  find_program(OVT_XVFB_RUN xvfb-run)
  if(NOT OVT_XVFB_RUN AND DEFINED ENV{CI})
    # Fail, don't vanish: a CI runner without xvfb-run would drop the whole lane silently. Locally the lane is
    # optional; CI (GitHub Actions sets CI=true) installs xvfb from tools/apt-packages.txt.
    message(WARNING "OpenGL QML lane (#1875): xvfb-run not found on a CI runner")
    add_test(NAME "ovt_tests_app_qml_gl:xvfb_run_missing" COMMAND "${CMAKE_COMMAND}" -E false)
    set_tests_properties("ovt_tests_app_qml_gl:xvfb_run_missing" PROPERTIES LABELS "fast;gui;gl")
  endif()
endif()
if(OVT_XVFB_RUN)
  file(GLOB _ovt_qml_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qml/tst_*.qml")
  set(_ovt_qml_gl_files "${CMAKE_CURRENT_SOURCE_DIR}/qml/gl_backend_check.qml")
  foreach(_ovt_qml_file IN LISTS _ovt_qml_files)
    get_filename_component(_name "${_ovt_qml_file}" NAME)
    file(STRINGS "${_ovt_qml_file}" _grabs REGEX "grab(To)?Image\\(")
    if(_grabs AND NOT _name IN_LIST _ovt_qml_gl_not_pixel_tests)
      list(APPEND _ovt_qml_gl_files "${_ovt_qml_file}")
    endif()
  endforeach()
  # Tests that need a renderer that draws, so they skip offscreen and run only here (not named tst_*): WI-1.474b AT1
  # (the cursor read-out's nit value from VideoSurface::pick()). They need the PictureHost item; on CI they join even
  # without it, where their SKIP fails them (below) rather than letting them vanish.
  set(_ovt_qml_gl_renderer_files "${CMAKE_CURRENT_SOURCE_DIR}/qml/gl_status_bar_nits.qml")
  if(OVT_STUDIO_PICTURE_HOST OR DEFINED ENV{CI})
    list(APPEND _ovt_qml_gl_files ${_ovt_qml_gl_renderer_files})
  endif()
  list(LENGTH _ovt_qml_gl_files _ovt_qml_gl_count)
  if(_ovt_qml_gl_count LESS 2)
    # Fail, don't vanish: only gl_backend_check.qml was found, so the grab search above broke (#1875).
    message(WARNING "OpenGL QML lane (#1875): no tst_*.qml file calls grabImage or grabToImage")
    add_test(NAME "ovt_tests_app_qml_gl:no_pixel_tests_found" COMMAND "${CMAKE_COMMAND}" -E false)
    set_tests_properties("ovt_tests_app_qml_gl:no_pixel_tests_found" PROPERTIES LABELS "fast;gui;gl")
  endif()
  list(TRANSFORM _ovt_qml_gl_files REPLACE ".*/" "" OUTPUT_VARIABLE _ovt_qml_gl_names)
  message(STATUS "OpenGL QML lane (#1875): ${_ovt_qml_gl_names}")
  foreach(_ovt_qml_file IN LISTS _ovt_qml_gl_files)
    get_filename_component(_name "${_ovt_qml_file}" NAME_WE)
    add_test(NAME "ovt_tests_app_qml_gl:${_name}" COMMAND "${OVT_XVFB_RUN}" -a -s "-screen 0 1920x1080x24"
                                                          "$<TARGET_FILE:ovt_tests_app_qml>" -input "${_ovt_qml_file}")
    set_tests_properties(
      "ovt_tests_app_qml_gl:${_name}"
      PROPERTIES
        LABELS "fast;gui;gl" TIMEOUT 120 ENVIRONMENT
        "QT_QPA_PLATFORM=xcb;QT_QUICK_BACKEND=rhi;QSG_RHI_BACKEND=opengl;LIBGL_ALWAYS_SOFTWARE=1;${_ovt_qml_plugin_env}"
    )
    if(_ovt_qml_file IN_LIST _ovt_qml_gl_renderer_files)
      # Fail, don't vanish: a skipped acceptance test here (no PictureHost, no decoder) is a failure.
      set_tests_properties("ovt_tests_app_qml_gl:${_name}" PROPERTIES FAIL_REGULAR_EXPRESSION "SKIP +:")
    endif()
  endforeach()
  unset(_ovt_qml_gl_renderer_files)
endif()
unset(_ovt_qml_gl_not_pixel_tests)

# ---- Accessibility scan (chapter 11 §11.6, WI-A.453b): every panel at 900 dp with the touch layout -------------------
# Its own directory, because a QML module needs its own output directory.
add_subdirectory(a11y)

# ---- NativeSurfaceHost (WI-1.463): child window lifecycle, geometry sync and the popup rule, on the offscreen platform
# with a test backend (a QGuiApplication, so not in ovt_tests_app_models) ----------------------------------------
add_executable(ovt_tests_app_native_host models/test_native_surface_host.cpp)
set_target_properties(ovt_tests_app_native_host PROPERTIES AUTOMOC ON)
ovt_studio_add_native_host(ovt_tests_app_native_host)
target_include_directories(ovt_tests_app_native_host PRIVATE ../src)
target_link_libraries(ovt_tests_app_native_host PRIVATE Qt6::Core Qt6::Gui Qt6::Quick Qt6::Test ovt::flags
                                                        ${Catch2_TARGET})
target_compile_definitions(ovt_tests_app_native_host PRIVATE QT_NO_KEYWORDS)
ovt_set_license(ovt_tests_app_native_host "GPL-3.0-or-later")
_ovt_studio_describe_qt(ovt_tests_app_native_host)
ovt_catch_discover_tests(ovt_tests_app_native_host EXTRA_LABELS gui)

# ---- Late display density (WI-A.451): applyLogicalDpi on the offscreen platform, whose screen DPI a test can change
# (its "setConfiguration" native resource); menus, a combo box and a dialog must stay inside the window afterwards --
add_executable(
  ovt_tests_app_display_density
  models/test_display_density.cpp ../src/platform/display_density.cpp ../src/platform/shell_bridge.cpp
  ../src/platform/display_density.h ../src/platform/key_input.cpp ../src/platform/key_input.h)
target_include_directories(ovt_tests_app_display_density PRIVATE ../src)
target_link_libraries(
  ovt_tests_app_display_density
  PRIVATE Qt6::Core
          Qt6::Gui
          Qt6::GuiPrivate
          Qt6::Qml
          Qt6::Quick
          Qt6::QuickControls2
          Qt6::Test
          ovt::flags
          ${Catch2_TARGET})
target_compile_definitions(ovt_tests_app_display_density PRIVATE QT_NO_KEYWORDS)
ovt_set_license(ovt_tests_app_display_density "GPL-3.0-or-later")
_ovt_studio_describe_qt(ovt_tests_app_display_density)
ovt_catch_discover_tests(ovt_tests_app_display_density EXTRA_LABELS gui ENVIRONMENT_MODIFICATION
                         "QT_QPA_PLATFORM=set:offscreen")

# ---- Pointer input log (WI-0.054): the right-click and wheel lines a window logs (Android reads them from logcat) --
add_executable(ovt_tests_app_pointer_log models/test_pointer_log.cpp ../src/platform/pointer_log.cpp
                                         ../src/platform/pointer_log.h)
target_include_directories(ovt_tests_app_pointer_log PRIVATE ../src)
target_link_libraries(ovt_tests_app_pointer_log PRIVATE Qt6::Core Qt6::Gui Qt6::Test ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_app_pointer_log PRIVATE QT_NO_KEYWORDS)
ovt_set_license(ovt_tests_app_pointer_log "GPL-3.0-or-later")
_ovt_studio_describe_qt(ovt_tests_app_pointer_log)
ovt_catch_discover_tests(ovt_tests_app_pointer_log EXTRA_LABELS gui ENVIRONMENT_MODIFICATION
                         "QT_QPA_PLATFORM=set:offscreen")

# The external window handover test (WI-A.454) needs no Qt: app/tests/platform/, added from tests/CMakeLists.txt so
# that the Qt-free lanes (ASan+UBSan, nightly TSan) build and run it too.

# ---- PictureHost (WI-1.405): the item on a real RHI through QQuickRenderControl ---------------------------------
# Vulkan on Linux needs an X display for Qt's Vulkan instance (the offscreen platform has none), so the test runs
# under xvfb-run where it exists and skips (Catch2 exit code 4) without a display; macOS renders Metal on the
# offscreen platform. Built only where the item is (OVT_STUDIO_PICTURE_HOST, app/CMakeLists.txt).
if(OVT_STUDIO_PICTURE_HOST)
  add_executable(
    ovt_tests_app_picture
    picture/test_picture_host.cpp
    picture/test_pinned_probe_delta.cpp
    "${PROJECT_SOURCE_DIR}/cli/src/output/png_writer.cpp"
    ../src/picture_host.cpp
    ../src/picture_host.h
    ../src/picture_overlays.cpp
    ../src/platform/external_window_handover.cpp
    ../src/render_stub.cpp
    ../src/color_override.cpp
    ../src/render_error.cpp
    ../../core/src/syntax/common/h273_names.cpp)
  # WI-1.471: the Histogram panel's model bound to a real PictureHost (picture, zoom, pan, pixel size).
  target_sources(ovt_tests_app_picture PRIVATE ../src/models/histogram_model.cpp)
  target_compile_definitions(ovt_tests_app_picture PRIVATE OVT_HAVE_RENDER=1 OVT_HAVE_PICTURE_HOST=1)
  set_target_properties(ovt_tests_app_picture PROPERTIES AUTOMOC ON)
  ovt_studio_add_native_host(ovt_tests_app_picture) # PictureHost follows a NativeSurfaceHost (WI-1.463)
  ovt_studio_add_picture_shaders(ovt_tests_app_picture)
  target_include_directories(
    ovt_tests_app_picture PRIVATE ../src "${PROJECT_SOURCE_DIR}/render/src" "${PROJECT_SOURCE_DIR}/core/src"
                                  "${PROJECT_SOURCE_DIR}/cli/src")
  # WI-1.472a AT0 compares the app's export with `ovt dump --range full --png`, i.e. the CLI's PngWriter.
  set_source_files_properties("${PROJECT_SOURCE_DIR}/cli/src/output/png_writer.cpp"
                              PROPERTIES COMPILE_DEFINITIONS OVT_CLI_WITH_RENDER_PROBE=1)
  target_link_libraries(ovt_tests_app_picture PRIVATE Qt6::Core Qt6::Gui Qt6::GuiPrivate Qt6::Quick Qt6::Test
                                                      ovt::render ovt::flags ${Catch2_TARGET})
  target_compile_definitions(
    ovt_tests_app_picture PRIVATE QT_NO_KEYWORDS "OVT_PATTERNS_DIR=\"${PROJECT_SOURCE_DIR}/tests/corpora/patterns\""
                                  "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
  # WI-1.472a: with the pool-covered decoders in core the colour override's pixel tests must run, never skip.
  if(OVT_PATENT_CODECS_IN_CORE)
    target_compile_definitions(ovt_tests_app_picture PRIVATE OVT_TEST_H265_PLAYBACK_REQUIRED=1)
  else()
    target_compile_definitions(ovt_tests_app_picture PRIVATE OVT_TEST_H265_PLAYBACK_REQUIRED=0)
  endif()
  ovt_set_license(ovt_tests_app_picture "GPL-3.0-or-later")
  _ovt_studio_describe_qt(ovt_tests_app_picture)
  set(_ovt_picture_cmd "$<TARGET_FILE:ovt_tests_app_picture>")
  if(NOT APPLE)
    find_program(OVT_XVFB_RUN xvfb-run)
    if(OVT_XVFB_RUN)
      set(_ovt_picture_cmd "${OVT_XVFB_RUN}" -a -s "-screen 0 1920x1080x24" "$<TARGET_FILE:ovt_tests_app_picture>")
    endif()
  endif()
  add_test(NAME ovt_tests_app_picture COMMAND ${_ovt_picture_cmd})
  set_tests_properties(ovt_tests_app_picture PROPERTIES LABELS "fast;gui" TIMEOUT 120 SKIP_RETURN_CODE 4)
  unset(_ovt_picture_cmd)
endif()

# Screenshot harness (chapter 14 §14.10.2, WI-0.568): its own directory, because a QML module needs its own output
# directory.
add_subdirectory(screenshots)

# ---- Interaction-script lane (chapter 14 §14.10.3): app/tests/scripts/test_*.py via pytest --------------------
# The IPC client fixtures and the harness tests live here (WI-0.568); WI-1.576 adds the required scripts.
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)

# The translation catalogues are fresh (WI-1.476, FR-GUI-023): tools/i18n.py check runs Qt's lupdate over app/qml and
# app/src and fails on a missing or obsolete entry, an unfinished translation or a pseudo text that is not the generated
# one. Its message names the command that updates them. Needs Qt LinguistTools (lupdate) and Python.
if(TARGET Qt6::lupdate AND Python3_Interpreter_FOUND)
  add_test(NAME ovt_i18n_catalogues_fresh COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/i18n.py"
                                                  check --lupdate "$<TARGET_FILE:Qt6::lupdate>")
  set_tests_properties(ovt_i18n_catalogues_fresh PROPERTIES LABELS "fast" TIMEOUT 120)
endif()
# Fail, don't vanish (as #1875): on a Linux CI runner the screenshot tests of WI-1.576 must register; if xvfb-run or
# the Python test modules are missing there, a failing entry names the cause instead of the tests silently dropping out.
# Locally they stay optional. GitHub Actions sets CI=true.
function(_ovt_screenshots_missing reason)
  if(DEFINED ENV{CI} AND NOT APPLE AND NOT ANDROID)
    message(WARNING "screenshot tests (WI-1.576): ${reason} on a CI runner")
    add_test(NAME "gui_screenshot:not_registered" COMMAND "${CMAKE_COMMAND}" -E false)
    set_tests_properties("gui_screenshot:not_registered" PROPERTIES LABELS "gui;screenshot")
  endif()
endfunction()

if(Python3_Interpreter_FOUND)
  execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest, numpy, skimage" RESULT_VARIABLE _ovt_no_gui_py
                  OUTPUT_QUIET ERROR_QUIET)
  if(_ovt_no_gui_py EQUAL 0)
    add_test(
      NAME gui_scripts_pytest
      COMMAND
        "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider "${CMAKE_CURRENT_SOURCE_DIR}/scripts" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_histogram_panel.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_playback.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_compare_two_files.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_open_click_field_hex.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_timeline_scrub.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_hdr_panel.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_block_click_selection_info.py" --ignore
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_syntax_lazy_units.py" --ovt-studio-screenshots
        "$<TARGET_FILE:ovt_studio_screenshots>" --ovt-studio "$<TARGET_FILE:ovt_studio>"
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(gui_scripts_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 120)
    # WI-1.471 part b: the Histogram panel script on its own, so its CTest line shows it ran. Where ovt_studio has the
    # test IPC (the `gui` job), a skip fails it; other builds (no IPC) skip it like the rest of the lane.
    add_test(
      NAME gui_histogram_panel_pytest
      COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
              "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_histogram_panel.py" --ovt-studio "$<TARGET_FILE:ovt_studio>"
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(gui_histogram_panel_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 120)
    if(OVT_ENABLE_TEST_IPC AND NOT ANDROID)
      set_tests_properties(gui_histogram_panel_pytest PROPERTIES FAIL_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
    endif()
    # Playback at 1x (WI-1.470 part b): its own entry, and a skip is a failure where the test IPC exists, so it cannot pass
    # by skipping (a missing decoder or IPC) as in #1402.
    add_test(
      NAME gui_playback_pytest
      COMMAND
        "${Python3_EXECUTABLE}" -m pytest -q -rs -p no:cacheprovider
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_playback.py" --ovt-studio-screenshots
        "$<TARGET_FILE:ovt_studio_screenshots>" --ovt-studio "$<TARGET_FILE:ovt_studio>"
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(gui_playback_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 120)
    if(OVT_ENABLE_TEST_IPC AND NOT ANDROID)
      set_tests_properties(gui_playback_pytest PROPERTIES FAIL_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
    endif()
    # Compare slot B from a second file (WI-2.486c): its own entry; a skip fails it where the test IPC exists.
    add_test(
      NAME gui_compare_two_files_pytest
      COMMAND
        "${Python3_EXECUTABLE}" -m pytest -q -rs -p no:cacheprovider
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_compare_two_files.py" --ovt-studio-screenshots
        "$<TARGET_FILE:ovt_studio_screenshots>" --ovt-studio "$<TARGET_FILE:ovt_studio>"
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(gui_compare_two_files_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 120)
    if(OVT_ENABLE_TEST_IPC AND NOT ANDROID)
      set_tests_properties(gui_compare_two_files_pytest PROPERTIES FAIL_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
    endif()
    # WI-1.576 part b: scripts 1, 2 and 5 of §14.10.3 (WI-2.584: script 3, which also needs the `ovt` CLI). Each runs on
    # a small in-tree file (the "in-tree" case, in the PR
    # lane, where a skip fails it as above) and on the corpus file the spec names (the "corpus" case). A corpus file
    # that is not fetched shows as a skipped CTest entry of its own, whose output names the file; the Mac Mini run of
    # docs/acceptance/wi/WI-1.576.md records the corpus cases.
    foreach(_ovt_script IN ITEMS open_click_field_hex timeline_scrub hdr_panel block_click_selection_info)
      add_test(
        NAME gui_${_ovt_script}_pytest
        COMMAND "${Python3_EXECUTABLE}" -m pytest -q -rs -s -p no:cacheprovider -k in-tree
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_${_ovt_script}.py" --ovt-studio "$<TARGET_FILE:ovt_studio>"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
      set_tests_properties(gui_${_ovt_script}_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 120)
      add_test(
        NAME gui_${_ovt_script}_corpus_pytest
        COMMAND "${Python3_EXECUTABLE}" -m pytest -q -rs -s -p no:cacheprovider -k corpus
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_${_ovt_script}.py" --ovt-studio "$<TARGET_FILE:ovt_studio>"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
      set_tests_properties(gui_${_ovt_script}_corpus_pytest PROPERTIES LABELS "gui;needs-corpus" TIMEOUT 180
                                                                       SKIP_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
      # Script 3 also needs the `ovt` CLI and the HEVC analysis plugin. A tree that builds both (and has the test IPC) must
      # not skip its in-tree run, so a skip is a failure there; a tree without them skips it, as the CLI-less ones do.
      # The corpus run shows as skipped like the other scripts' when its file is not fetched.
      if(_ovt_script STREQUAL "block_click_selection_info")
        if(OVT_ENABLE_TEST_IPC AND NOT ANDROID AND OVT_BUILD_CLI AND OVT_BUILD_PLUGIN_DE265)
          set_tests_properties(gui_${_ovt_script}_pytest PROPERTIES FAIL_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
        endif()
        # The plugins of this build, and the CLI of this build, not one on PATH.
        set_tests_properties(
          gui_${_ovt_script}_pytest gui_${_ovt_script}_corpus_pytest
          PROPERTIES ENVIRONMENT_MODIFICATION "OVT_PLUGIN_PATH=path_list_append:${PROJECT_BINARY_DIR}/plugins/lib")
        if(TARGET ovt_cli)
          add_dependencies(ovt_tests_app_models ovt_cli)
          set_property(TEST gui_${_ovt_script}_pytest gui_${_ovt_script}_corpus_pytest APPEND
                       PROPERTY ENVIRONMENT "OVT=$<TARGET_FILE:ovt_cli>")
        endif()
      elseif(OVT_ENABLE_TEST_IPC AND NOT ANDROID)
        set_tests_properties(gui_${_ovt_script}_pytest PROPERTIES FAIL_REGULAR_EXPRESSION "[1-9][0-9]* skipped")
      endif()
    endforeach()
    unset(_ovt_script)
    # The Syntax panel on a unit past frame 10 000 (WI-1.457c): its own entry with its own time limit. It needs the `ovt`
    # CLI and syn_h264_lazy_10100 (made with ffmpeg and x264 when it is not in the corpus cache), so where either is
    # missing it skips and CTest reports the entry as skipped (-rs names why); the gui job of ci.yml sets
    # OVT_REQUIRE_GENERATED_CORPORA, which turns that skip into a failure.
    add_test(
      NAME gui_syntax_lazy_units_pytest
      COMMAND "${Python3_EXECUTABLE}" -m pytest -q -rs -p no:cacheprovider
              "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_syntax_lazy_units.py" --ovt-studio "$<TARGET_FILE:ovt_studio>"
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(gui_syntax_lazy_units_pytest PROPERTIES LABELS "fast;gui" TIMEOUT 180 SKIP_REGULAR_EXPRESSION
                                                                 "[1-9][0-9]* skipped")
    # WI-1.576 part c: the screenshot scenes of §14.10.2, rendered by the harness and compared with the Linux
    # references by `imgdiff.py --mode ui`. Qt's software scene graph draws no custom geometry (the Timeline bars), so
    # they render through Qt Quick on OpenGL with Mesa llvmpipe under xvfb (§14.10.2, #1959), as the OpenGL QML lane
    # above. Two Linux CI jobs compare them: gui and build-linux-x64 (its release test preset runs every label). The
    # label is gui and screenshot, not fast, so neither the macOS PR lane nor the Mini runs them.
    # A missing reference fails (compare_scene.py); renders and diffs go to build/<preset>/screenshots for upload.
    # The chrome scenes use the stub renderer. WI-1.576 part e: planes_y_u_v shows a decoded picture, so it runs with
    # the real renderer (libplacebo on OpenGL, dithering off) and only in builds that have one. WI-2.584: the
    # picture_overlay_* scenes are picture scenes too (they also need the analysis plugin of their codec).
    if(OVT_XVFB_RUN)
      set(_ovt_scenes container_tree_selected syntax_tree_hex_selected timeline_1000_frames hdr_metadata_panel)
      if(OVT_BUILD_RENDER)
        list(APPEND _ovt_scenes planes_y_u_v picture_overlay_partitions_h265 picture_overlay_mv_av1)
      endif()
      foreach(_ovt_scene IN LISTS _ovt_scenes)
        set(_ovt_scene_env "QT_QPA_PLATFORM=xcb;QT_QUICK_BACKEND=rhi;QSG_RHI_BACKEND=opengl;LIBGL_ALWAYS_SOFTWARE=1")
        if(NOT _ovt_scene MATCHES "^(planes_y_u_v|picture_overlay_.*)$")
          list(PREPEND _ovt_scene_env "OVT_RENDER_STUB=1")
        endif()
        foreach(_ovt_theme IN ITEMS light dark)
          add_test(
            NAME gui_screenshot_${_ovt_scene}_${_ovt_theme}
            COMMAND
              "${OVT_XVFB_RUN}" -a -s "-screen 0 1920x1080x24" "${Python3_EXECUTABLE}" -I
              "${CMAKE_CURRENT_SOURCE_DIR}/screenshots/compare_scene.py" --harness
              "$<TARGET_FILE:ovt_studio_screenshots>" --scene ${_ovt_scene} --theme ${_ovt_theme} --references
              "${CMAKE_CURRENT_SOURCE_DIR}/screenshots/linux" --out "${PROJECT_BINARY_DIR}/screenshots")
          set_tests_properties(gui_screenshot_${_ovt_scene}_${_ovt_theme}
                               PROPERTIES LABELS "gui;screenshot" TIMEOUT 120 ENVIRONMENT "${_ovt_scene_env}")
          if(_ovt_scene MATCHES "^picture_overlay_")
            # The analysis plugins of this build; a build without them skips (exit 4) unless OVT_REQUIRE_ANALYSIS=1.
            set_tests_properties(
              gui_screenshot_${_ovt_scene}_${_ovt_theme}
              PROPERTIES SKIP_RETURN_CODE 4 ENVIRONMENT_MODIFICATION
                         "OVT_PLUGIN_PATH=path_list_append:${PROJECT_BINARY_DIR}/plugins/lib")
          endif()
        endforeach()
      endforeach()
      unset(_ovt_scenes)
      unset(_ovt_scene)
      unset(_ovt_scene_env)
      unset(_ovt_theme)
    else()
      _ovt_screenshots_missing("xvfb-run not found")
    endif()
  else()
    message(STATUS "pytest, numpy or scikit-image not found for ${Python3_EXECUTABLE}: app/tests/scripts not "
                   "registered (pip install -r tools/requirements-test.txt)")
    _ovt_screenshots_missing("pytest, numpy or scikit-image not found")
  endif()
  unset(_ovt_no_gui_py)
else()
  _ovt_screenshots_missing("no Python 3 interpreter")
endif()
