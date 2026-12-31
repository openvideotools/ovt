# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# ovt_studio, the Qt Quick application (chapter 13 §13.2.1; WI-0.019). Desktop builds produce the executable
# `ovt-studio` (Linux) or the bundle `OVT Studio.app` (macOS, §13.5.2); Android builds produce the shared
# library that QtQuickView loads (§13.4). WI-0.019 is only the skeleton: an empty window titled
# OVT_PRODUCT_NAME and `--self-test`. WI-1.450 extends this file, src/main.cpp and qml/Main.qml in place
# (chapter 16 §16.3): the application shell, Platform, Settings and QuickControls2 (Svg, Graphs and ovt_render follow).

# The top-level OvtOptions.cmake already looked for Qt 6 (and turned OVT_BUILD_GUI off without it); Android
# builds come here directly, so find the components again and fail when they are missing.
# The pinned Qt is 6.8.3 (third_party/VERSIONS.md); 6.4 is the oldest the shell needs (Ubuntu 24.04's
# packages), so distro builds work. WI-1.450 adds QuickControls2; Svg, Graphs and ovt_render follow with the
# work items that use them (§13.2.1).
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)
# lrelease turns the catalogues of app/i18n into the .qm files the program embeds (WI-1.476). Without LinguistTools the
# program builds with English only (Translator::setLanguage then returns false) and the i18n tests report a skip.
find_package(Qt6 6.4 QUIET OPTIONAL_COMPONENTS LinguistTools)

# The Picture panel's PictureHost (WI-1.405) is a QQuickRhiItem (Qt 6.7+) drawing libovt-render's offscreen texture
# with a passthrough shader compiled by Qt Shader Tools. On Android it draws through the shared-context GL interop of
# WI-A.403 (picture_host_android.cpp). Distro builds with an older Qt and builds without ovt_render get the panel
# without it: Platform.pictureHostAvailable is false there.
set(OVT_STUDIO_PICTURE_HOST OFF)
if(TARGET ovt::render AND Qt6_VERSION VERSION_GREATER_EQUAL 6.7)
  find_package(Qt6 COMPONENTS ShaderTools QUIET)
  if(TARGET Qt6::ShaderTools OR COMMAND qt_add_shaders)
    set(OVT_STUDIO_PICTURE_HOST ON)
  else()
    message(STATUS "Qt Shader Tools not found: OVT Studio builds without the PictureHost item")
  endif()
else()
  message(STATUS "OVT Studio builds without the PictureHost item (needs Qt >= 6.7 and OVT_BUILD_RENDER)")
endif()

# The Statistics panel's charts (WI-2.485) are Qt Graphs 2D, a GPL module that arrives with Qt 6.8 (the pin); distro Qt
# 6.4 builds and Android without the module get the panel with its table only.
set(OVT_STUDIO_GRAPHS OFF)
if(NOT ANDROID AND Qt6_VERSION VERSION_GREATER_EQUAL 6.8)
  find_package(Qt6 COMPONENTS Graphs)
  if(TARGET Qt6::Graphs)
    set(OVT_STUDIO_GRAPHS ON)
  else()
    message(STATUS "Qt Graphs not found: the Statistics panel shows its table without charts")
  endif()
endif()

# The NATIVE-mode host (WI-1.463, §11.2.1): portable in native_surface_host.cpp; the macOS backend (child
# QWindow(MetalSurface) -> CAMetalLayer) is Objective-C++ with ARC; the Linux backend (child QWindow(VulkanSurface),
# WI-4.450b) needs a Qt built with Vulkan. Also used by app/tests.
if(APPLE)
  enable_language(OBJCXX)
endif()
function(ovt_studio_add_native_host target)
  set(app_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  target_sources(
    ${target}
    PRIVATE "${app_dir}/src/native_surface_host.h" "${app_dir}/src/native_surface_host.cpp"
            "${app_dir}/src/platform/external_window_handover.h" "${app_dir}/src/platform/external_window_handover.cpp")
  if(APPLE)
    set(mm "${app_dir}/src/platform/mac_native_host.mm")
    target_sources(${target} PRIVATE "${mm}")
    set_source_files_properties("${mm}" PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(${target} PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
    target_link_libraries(${target} PRIVATE "-framework AppKit" "-framework QuartzCore")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    get_target_property(qt_gui_features Qt6::Gui QT_ENABLED_PUBLIC_FEATURES)
    if("vulkan" IN_LIST qt_gui_features)
      target_sources(${target} PRIVATE "${app_dir}/src/platform/linux_child_window.h"
                                       "${app_dir}/src/platform/linux_child_window.cpp")
      target_compile_definitions(${target} PRIVATE OVT_LINUX_NATIVE_HOST=1)
    endif()
  endif()
endfunction()

# The passthrough shaders of PictureHost as resources under the module prefix
# (:/qt/qml/OvtStudio/shaders/picture_quad.{vert,frag}.qsb). Also called by app/tests for the PictureHost test.
function(ovt_studio_add_picture_shaders target)
  set(app_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  qt_add_shaders(
    ${target}
    "${target}_picture_shaders"
    PREFIX
    "/qt/qml/OvtStudio"
    BASE
    "${app_dir}"
    FILES
    "${app_dir}/shaders/picture_quad.vert"
    "${app_dir}/shaders/picture_quad.frag"
    "${app_dir}/shaders/alpha_hole.frag")
endfunction()

# The QML module "OvtStudio": the QML files, the C++ types they use (Platform, Settings) and the settings schema.
# A function so that the QML test executable (app/tests/qml) builds the same module under the same URI. The QML
# files sit in app/qml/ (chapter 0 §0.4), but the aliases put them at the module root, so Main.qml is
# qrc:/qt/qml/OvtStudio/Main.qml on every Qt version (RESOURCE_PREFIX is explicit because the /qt/qml default is
# policy QTP0001 of Qt 6.5+, and the pinned Qt is 6.8 while distro builds may be older). OvtStyle.qml is a
# singleton; the schemas (docs/spec/schemas) and the glossary chapter are the spec files the program embeds.
function(ovt_studio_add_qml_module target)
  # Absolute paths: the function is also called from app/tests/qml.
  set(app_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  set(qml_files
      "${app_dir}/qml/Main.qml"
      "${app_dir}/qml/AppShell.qml"
      "${app_dir}/qml/MainToolBar.qml"
      "${app_dir}/qml/StatusBar.qml"
      "${app_dir}/qml/AndroidShell.qml"
      "${app_dir}/qml/player/InfoSheet.qml"
      "${app_dir}/qml/player/PlayerShell.qml"
      "${app_dir}/qml/player/PlayerTopBar.qml"
      "${app_dir}/qml/player/PlayerCards.qml"
      "${app_dir}/qml/player/LayersSheet.qml"
      "${app_dir}/qml/player/MoreSheet.qml"
      "${app_dir}/qml/player/PlayerTransport.qml"
      "${app_dir}/qml/Actions.qml"
      "${app_dir}/qml/OvtMenu.qml"
      "${app_dir}/qml/OvtMenuBar.qml"
      "${app_dir}/qml/controls/OvtStyle.qml"
      "${app_dir}/qml/JobsPopover.qml"
      "${app_dir}/qml/ShortcutLayer.qml"
      "${app_dir}/qml/Dialogs.qml"
      "${app_dir}/qml/dialogs/GotoDialog.qml"
      "${app_dir}/qml/dialogs/ExportDialog.qml"
      "${app_dir}/qml/dialogs/ExtractDialog.qml"
      "${app_dir}/qml/dialogs/SpecRefPopup.qml"
      "${app_dir}/qml/dialogs/PreferencesDialog.qml"
      "${app_dir}/qml/dialogs/KeymapDialog.qml"
      "${app_dir}/qml/dialogs/AboutDialog.qml"
      "${app_dir}/qml/dialogs/OpenAsDialog.qml"
      "${app_dir}/qml/dialogs/FileChooser.qml"
      "${app_dir}/qml/dialogs/RecoveryDialog.qml"
      "${app_dir}/qml/dialogs/RawFormatDialog.qml"
      "${app_dir}/qml/dialogs/SampleStreamsDialog.qml"
      "${app_dir}/qml/WelcomePage.qml"
      "${app_dir}/qml/FirstRunBanner.qml"
      "${app_dir}/qml/controls/EmptyState.qml"
      "${app_dir}/qml/controls/TouchHandlers.qml"
      "${app_dir}/qml/controls/ContextMenuArea.qml"
      "${app_dir}/qml/panels/DiagnosticsPanel.qml"
      "${app_dir}/qml/panels/UnitListPanel.qml"
      "${app_dir}/qml/panels/TimelinePanel.qml"
      "${app_dir}/qml/panels/RefGraphPanel.qml"
      "${app_dir}/qml/panels/BookmarksPanel.qml"
      "${app_dir}/qml/panels/StatisticsPanel.qml"
      "${app_dir}/qml/panels/SelectionInfoPanel.qml"
      "${app_dir}/qml/panels/StreamInfoPanel.qml"
      "${app_dir}/qml/panels/BlockSamplesPanel.qml"
      "${app_dir}/qml/panels/BufferPanel.qml"
      "${app_dir}/qml/panels/PicturePanel.qml"
      "${app_dir}/qml/panels/HdrPanel.qml"
      "${app_dir}/qml/panels/LegendPanel.qml"
      "${app_dir}/qml/panels/DisplayCapsPanel.qml"
      "${app_dir}/qml/panels/HistogramPanel.qml"
      "${app_dir}/qml/panels/HexPanel.qml"
      "${app_dir}/qml/panels/SyntaxPanel.qml"
      "${app_dir}/qml/panels/ContainerPanel.qml"
      "${app_dir}/qml/panels/container/TracksTab.qml"
      "${app_dir}/qml/panels/container/FragmentsTab.qml"
      "${app_dir}/qml/panels/container/SamplesTab.qml"
      "${app_dir}/qml/panels/container/EditListTab.qml"
      "${app_dir}/qml/panels/container/EncryptionTab.qml"
      "${app_dir}/qml/panels/container/HdrTab.qml"
      "${app_dir}/qml/controls/BitRibbon.qml"
      "${app_dir}/qml/controls/AnalysisPendingBand.qml"
      "${app_dir}/qml/controls/ToneMapBadge.qml"
      "${app_dir}/qml/controls/ColorOverrideBadge.qml"
      "${app_dir}/qml/controls/SyncLockRow.qml"
      "${app_dir}/qml/controls/TreeArrow.qml"
      "${app_dir}/qml/controls/OvtSpinBox.qml")
  # PictureView.qml instantiates PictureHost, so it exists only where the type does (PicturePanel loads it by URL).
  set(picture_sources "")
  if(OVT_STUDIO_PICTURE_HOST)
    list(APPEND qml_files "${app_dir}/qml/panels/PictureView.qml" "${app_dir}/qml/panels/DualViewPanel.qml")
    set(picture_sources
        "${app_dir}/src/picture_frame.h"
        "${app_dir}/src/picture_host.h"
        "${app_dir}/src/picture_host.cpp"
        "${app_dir}/src/picture_host_android.h"
        "${app_dir}/src/picture_overlays.h"
        "${app_dir}/src/picture_overlays.cpp"
        "${app_dir}/src/picture_overlay_feed.h"
        "${app_dir}/src/picture_overlay_feed.cpp"
        "${app_dir}/src/platform/external_window_handover.h"
        "${app_dir}/src/platform/external_window_handover.cpp")
    if(ANDROID)
      # The §10.2.2 Android row (WI-A.403): the shared EGL context lives with the JNI glue's native sources.
      # picture_selftest.cpp: WI-A.403's on-device acceptance check (debuggable APKs, behind a system property).
      list(APPEND picture_sources "${app_dir}/src/picture_host_android.cpp" "${app_dir}/src/picture_selftest.h"
           "${app_dir}/src/picture_selftest.cpp" "${PROJECT_SOURCE_DIR}/android/app/src/main/cpp/gl_share.h"
           "${PROJECT_SOURCE_DIR}/android/app/src/main/cpp/gl_share.cpp")
    endif()
  endif()
  # The Statistics panel's charts are Qt Graphs 2D (GraphsView, Qt >= 6.8); StatisticsCharts.qml exists only where the
  # module does (the panel loads it by URL and shows the table alone otherwise).
  if(OVT_STUDIO_GRAPHS)
    list(APPEND qml_files "${app_dir}/qml/panels/StatisticsCharts.qml")
  endif()
  # Android reads its Configuration, input devices and windowing mode in platform_android.cpp (WI-A.451).
  set(platform_sources "")
  if(ANDROID)
    set(platform_sources
        "${app_dir}/src/platform/platform_android.cpp"
        "${app_dir}/src/platform/shell_bridge_android.h"
        "${app_dir}/src/platform/shell_bridge_android.cpp"
        "${app_dir}/src/platform/display_density.h"
        "${app_dir}/src/platform/display_density.cpp"
        "${app_dir}/src/platform/qt_android_pin.h"
        "${app_dir}/src/platform/qt_view_android.h"
        "${app_dir}/src/platform/qt_view_android.cpp"
        "${app_dir}/src/platform/key_input.h"
        "${app_dir}/src/platform/key_input.cpp"
        "${app_dir}/src/platform/pointer_log.h"
        "${app_dir}/src/platform/pointer_log.cpp")
  endif()
  # The dock manager (WI-1.451). Floating windows are compiled out of Android builds, not just hidden (§11.5.2).
  foreach(name IN ITEMS DockWorkspace DockArea DockGroup DockTabBar DockDropIndicator CompactLayout)
    list(APPEND qml_files "${app_dir}/qml/dock/${name}.qml")
  endforeach()
  # The HDR monitor window (WI-1.463b) is a second window: desktop only, like floating panels (§11.2.1).
  if(NOT ANDROID)
    list(APPEND qml_files "${app_dir}/qml/dock/DockFloatingWindow.qml" "${app_dir}/qml/HdrMonitorWindow.qml")
  endif()
  foreach(file IN LISTS qml_files)
    get_filename_component(alias "${file}" NAME)
    set_source_files_properties("${file}" PROPERTIES QT_RESOURCE_ALIAS "${alias}")
  endforeach()
  set_source_files_properties("${app_dir}/qml/controls/OvtStyle.qml" PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
  # Qt 6.8 requires an alias on every absolute path used as a resource; the icon keeps its path under the module.
  set_source_files_properties("${app_dir}/resources/icons/ovt-studio.svg" PROPERTIES QT_RESOURCE_ALIAS
                                                                                     resources/icons/ovt-studio.svg)
  set(schema "${PROJECT_SOURCE_DIR}/docs/spec/schemas/settings.schema.json")
  set_source_files_properties("${schema}" PROPERTIES QT_RESOURCE_ALIAS settings.schema.json)
  set(project_schema "${PROJECT_SOURCE_DIR}/docs/spec/schemas/ovtproj.schema.json")
  set_source_files_properties("${project_schema}" PROPERTIES QT_RESOURCE_ALIAS ovtproj.schema.json)
  # The glossary chapter gives the Syntax panel's tooltips their one-sentence definitions (FR-SYN-017, WI-1.457).
  set(glossary "${PROJECT_SOURCE_DIR}/docs/spec/02-glossary.md")
  set_source_files_properties("${glossary}" PROPERTIES QT_RESOURCE_ALIAS glossary.md)
  # qt_add_qml_module generates the QML type registration from moc's metatypes.
  set_target_properties(${target} PROPERTIES AUTOMOC ON)
  qt_add_qml_module(
    ${target}
    URI
    OvtStudio
    VERSION
    1.0
    RESOURCE_PREFIX
    /qt/qml
    QML_FILES
    ${qml_files}
    SOURCES
    "${app_dir}/src/platform/platform.h"
    "${app_dir}/src/platform/platform.cpp"
    "${app_dir}/src/platform/android_content.h"
    "${app_dir}/src/platform/android_content.cpp"
    "${app_dir}/src/platform/shell_bridge.h"
    "${app_dir}/src/platform/shell_bridge.cpp"
    ${platform_sources}
    "${app_dir}/src/settings.h"
    "${app_dir}/src/settings.cpp"
    "${app_dir}/src/translator.h"
    "${app_dir}/src/translator.cpp"
    "${app_dir}/src/models/diagnostics_model.h"
    "${app_dir}/src/models/diagnostics_model.cpp"
    "${app_dir}/src/models/file_diagnostics.h"
    "${app_dir}/src/models/file_diagnostics.cpp"
    "${app_dir}/src/project.h"
    "${app_dir}/src/project.cpp"
    "${app_dir}/src/keymap.h"
    "${app_dir}/src/keymap.cpp"
    "${app_dir}/src/goto_parser.h"
    "${app_dir}/src/goto_parser.cpp"
    "${app_dir}/src/file_open_relay.h"
    "${app_dir}/src/file_open_relay.cpp"
    "${app_dir}/src/about_info.h"
    "${app_dir}/src/about_info.cpp"
    "${app_dir}/src/spec_ref.h"
    "${app_dir}/src/spec_ref.cpp"
    "${app_dir}/src/models/sample_streams.h"
    "${app_dir}/src/models/sample_streams.cpp"
    "${app_dir}/src/models/jobs_model.h"
    "${app_dir}/src/models/jobs_model.cpp"
    "${app_dir}/src/models/log_sink.h"
    "${app_dir}/src/models/log_sink.cpp"
    "${app_dir}/src/models/selection_model.h"
    "${app_dir}/src/models/selection_model.cpp"
    "${app_dir}/src/models/series_aggregator.h"
    "${app_dir}/src/models/series_aggregator.cpp"
    "${app_dir}/src/models/frame_table.h"
    "${app_dir}/src/models/frame_table.cpp"
    "${app_dir}/src/models/stream_index_adapter.h"
    "${app_dir}/src/models/stream_index_adapter.cpp"
    "${app_dir}/src/models/stream_index_model.h"
    "${app_dir}/src/models/stream_index_model.cpp"
    "${app_dir}/src/models/timeline_viewport.h"
    "${app_dir}/src/models/timeline_viewport.cpp"
    "${app_dir}/src/models/timeline_geometry.h"
    "${app_dir}/src/models/timeline_geometry.cpp"
    "${app_dir}/src/items/timeline_chart.h"
    "${app_dir}/src/items/timeline_chart.cpp"
    "${app_dir}/src/models/ref_graph_layout.h"
    "${app_dir}/src/models/ref_graph_layout.cpp"
    "${app_dir}/src/items/ref_graph.h"
    "${app_dir}/src/items/ref_graph.cpp"
    "${app_dir}/src/models/unit_list_model.h"
    "${app_dir}/src/models/unit_list_model.cpp"
    "${app_dir}/src/models/bookmarks_model.h"
    "${app_dir}/src/models/bookmarks_model.cpp"
    "${app_dir}/src/models/frame_analysis_store.h"
    "${app_dir}/src/models/frame_analysis_store.cpp"
    "${app_dir}/src/models/analysis_host.h"
    "${app_dir}/src/models/analysis_host.cpp"
    "${app_dir}/src/stream_session.h"
    "${app_dir}/src/stream_session.cpp"
    "${app_dir}/src/models/stats_aggregator.h"
    "${app_dir}/src/models/stats_aggregator.cpp"
    "${app_dir}/src/models/selection_info_model.h"
    "${app_dir}/src/models/selection_info_model.cpp"
    "${app_dir}/src/models/stream_summary.h"
    "${app_dir}/src/models/stream_summary.cpp"
    "${app_dir}/src/models/stream_summary_model.h"
    "${app_dir}/src/models/stream_summary_model.cpp"
    "${app_dir}/src/models/block_grid_model.h"
    "${app_dir}/src/models/block_grid_model.cpp"
    "${app_dir}/src/models/hrd_model.h"
    "${app_dir}/src/models/hrd_model.cpp"
    "${app_dir}/src/copy_as_json.h"
    "${app_dir}/src/copy_as_json.cpp"
    "${app_dir}/src/export_actions.h"
    "${app_dir}/src/export_actions.cpp"
    "${app_dir}/src/extract_actions.h"
    "${app_dir}/src/extract_actions.cpp"
    "${app_dir}/src/fb_reflection.h"
    "${app_dir}/src/fb_reflection.cpp"
    "${app_dir}/src/dock/dock_model.h"
    "${app_dir}/src/dock/dock_model.cpp"
    "${app_dir}/src/picture_controller.h"
    "${app_dir}/src/picture_controller.cpp"
    "${app_dir}/src/compare_feed_b.h"
    "${app_dir}/src/compare_feed_b.cpp"
    "${app_dir}/src/picture_decode_feed.h"
    "${app_dir}/src/picture_decode_feed.cpp"
    "${app_dir}/src/overlay_modes.h"
    "${app_dir}/src/overlay_modes.cpp"
    "${app_dir}/src/render_error.h"
    "${app_dir}/src/render_error.cpp"
    "${app_dir}/src/frame_navigator.h"
    "${app_dir}/src/frame_navigator.cpp"
    "${app_dir}/src/models/space_tap.h"
    "${app_dir}/src/space_tap_filter.h"
    "${app_dir}/src/space_tap_filter.cpp"
    "${app_dir}/src/playback_controller.h"
    "${app_dir}/src/playback_controller.cpp"
    "${app_dir}/src/models/playback_schedule.h"
    "${app_dir}/src/models/playback_schedule.cpp"
    "${app_dir}/src/models/frame_navigation.h"
    "${app_dir}/src/models/frame_navigation.cpp"
    "${app_dir}/src/platform/android_state.h"
    "${app_dir}/src/platform/android_state.cpp"
    "${app_dir}/src/compare_controller.h"
    "${app_dir}/src/compare_controller.cpp"
    "${app_dir}/src/dual_view_controller.h"
    "${app_dir}/src/dual_view_controller.cpp"
    "${app_dir}/src/render_stub.h"
    "${app_dir}/src/render_stub.cpp"
    "${app_dir}/src/models/hdr_metadata_model.h"
    "${app_dir}/src/models/hdr_metadata_model.cpp"
    "${app_dir}/src/color_override.h"
    "${app_dir}/src/color_override.cpp"
    "${app_dir}/src/models/hdr_monitor_window.h"
    "${app_dir}/src/models/hdr_monitor_window.cpp"
    "${app_dir}/src/models/histogram_model.h"
    "${app_dir}/src/models/histogram_model.cpp"
    "${app_dir}/src/native_surface_host.h"
    "${app_dir}/src/native_surface_host.cpp"
    "${app_dir}/src/models/hex_model.h"
    "${app_dir}/src/models/hex_model.cpp"
    "${app_dir}/src/models/syntax_glossary.h"
    "${app_dir}/src/models/syntax_glossary.cpp"
    "${app_dir}/src/models/syntax_tree_model.h"
    "${app_dir}/src/models/syntax_tree_model.cpp"
    "${app_dir}/src/models/container_tree_model.h"
    "${app_dir}/src/models/container_tree_model.cpp"
    "${app_dir}/src/models/field_table_model.h"
    "${app_dir}/src/models/field_table_model.cpp"
    "${app_dir}/src/models/fragment_model.h"
    "${app_dir}/src/models/fragment_model.cpp"
    "${app_dir}/src/models/sample_table_model.h"
    "${app_dir}/src/models/sample_table_model.cpp"
    "${app_dir}/src/models/edit_list_model.h"
    "${app_dir}/src/models/edit_list_model.cpp"
    "${app_dir}/src/models/encryption_model.h"
    "${app_dir}/src/models/encryption_model.cpp"
    "${app_dir}/src/models/syntax_filter_proxy.h"
    "${app_dir}/src/models/syntax_filter_proxy.cpp"
    # H.273 code point names for the HDR panel: the core's table (internal to libovt-core, so compiled in here).
    "${PROJECT_SOURCE_DIR}/core/src/syntax/common/h273_names.cpp"
    # The Statistics panel's aggregator and its §12.2.20 CSV writer, shared with `ovt stats` (WI-2.524a), likewise
    # compiled in.
    "${PROJECT_SOURCE_DIR}/core/src/analysis/stats_csv.cpp"
    # The embedded ovt_model.bfbs of the Selection Info panel's reflection decode (WI-0.083), likewise compiled in.
    "${PROJECT_SOURCE_DIR}/core/src/model/bfbs_resources.cpp"
    ${picture_sources}
    RESOURCES
    "${app_dir}/resources/icons/ovt-studio.svg"
    "${schema}"
    "${project_schema}"
    "${glossary}")
  # The catalogues of FR-GUI-023 (WI-1.476): app/i18n/*.ts are the sources (tools/i18n.py writes them), lrelease turns
  # them into .qm files embedded under /qt/qml/OvtStudio/i18n, where Translator looks for them.
  if(COMMAND qt_add_lrelease)
    qt_add_lrelease(${target} TS_FILES "${app_dir}/i18n/ovt-studio_en.ts" "${app_dir}/i18n/ovt-studio_pseudo.ts"
                    QM_FILES_OUTPUT_VARIABLE ovt_qm_files)
    qt_add_resources(${target} "${target}_translations" PREFIX /qt/qml/OvtStudio/i18n BASE
                     "${CMAKE_CURRENT_BINARY_DIR}" FILES ${ovt_qm_files})
  endif()
  # src/platform too: the generated type registration includes the headers by file name.
  target_include_directories(${target} PRIVATE "${app_dir}/src" "${app_dir}/src/platform" "${app_dir}/src/models"
                                               "${app_dir}/src/dock" "${app_dir}/src/items")
  # core/src for syntax/common/h273_names.h only (see the source list).
  target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
  # ovt::core for ovt/jobs.h and ovt/log.h (the models use the exported C API only, see jobs_model.h).
  # ovt_schemas: ovt_model_generated.h and the FlatBuffers runtime for the index adapter (WI-1.455a; build tree only,
  # as for the core module objects).
  target_link_libraries(${target} PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 ovt::core
                                          "$<BUILD_INTERFACE:ovt_schemas>" ovt::flags)
  # No QSettings anywhere in app/ (D8) and no Qt keyword macros (the headers use Q_SIGNALS).
  target_compile_definitions(${target} PRIVATE QT_NO_KEYWORDS)
  # about_info.cpp (Help ▸ About and --version) prints the product name and OVT_VERSION_FULL; the test executables that
  # include the module compile it too.
  target_compile_definitions(${target} PRIVATE "OVT_PRODUCT_NAME_VALUE=\"${OVT_PRODUCT_NAME}\"")
  target_include_directories(${target} PRIVATE "${OVT_GENERATED_DIR}")
  add_dependencies(${target} ovt_version_header)
  if(APPLE OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID))
    ovt_studio_add_native_host(${target}) # the platform backend; the portable part is in SOURCES above
  endif()
  # platform_android.cpp re-reads the display density through Qt's QPA interface (<qpa/qwindowsysteminterface.h>,
  # Qt6::GuiPrivate's include path), because Qt 6.8 embedded in QtQuickView leaves high-DPI scaling off (§11.5.4).
  if(ANDROID)
    target_link_libraries(${target} PRIVATE Qt6::GuiPrivate)
  endif()
  if(OVT_STUDIO_GRAPHS)
    target_link_libraries(${target} PRIVATE Qt6::Graphs)
    target_compile_definitions(${target} PRIVATE OVT_HAVE_QT_GRAPHS=1)
  endif()
  # OverlayModes (WI-2.481) reads ovt_render_legend; where libovt-render is not built (Android, OVT_BUILD_RENDER=OFF) the
  # header-only parts still compile (render/include) and the Legend lists nothing.
  if(TARGET ovt::render)
    target_link_libraries(${target} PRIVATE ovt::render)
    target_compile_definitions(${target} PRIVATE OVT_HAVE_RENDER=1)
    # render/src for the Histogram panel's code-value reduction (measure/code_histogram.h, exported, WI-1.471).
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/render/src")
  else()
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/render/include")
  endif()
  if(OVT_STUDIO_PICTURE_HOST)
    # render/src for the exported download helper of the Interop::None row (surface/output_download.h).
    # QRhi's headers (<rhi/qrhi.h>, semi-public since Qt 6.6) are on Qt6::GuiPrivate's include path.
    target_link_libraries(${target} PRIVATE ovt::render Qt6::GuiPrivate)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/render/src")
    target_compile_definitions(${target} PRIVATE OVT_HAVE_PICTURE_HOST=1)
    ovt_studio_add_picture_shaders(${target})
    if(ANDROID)
      # gl_share.h, and the NDK's EGL and GLES 3.0 for the shared context and its fence (WI-A.403).
      target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/android/app/src/main/cpp")
      target_link_libraries(${target} PRIVATE EGL GLESv3)
      target_link_libraries(${target} PRIVATE log) # gl_share.cpp's warning (#1968)
      # NativeSurfaceHost's external backend: the HDR sibling's ANativeWindow (WI-A.454).
      target_sources(${target} PRIVATE "${app_dir}/src/platform/android_native_host.h"
                                       "${app_dir}/src/platform/android_native_host.cpp")
      # PictureHost::showPatternPictureForTest (WI-A.454 part b, D's P6): the WI-0.052 pattern as a Picture. The
      # same platform-independent sources as libovt_jni's, compiled into this target too, on purpose: both libraries
      # build with -fvisibility=hidden (ovt::flags), so neither exports the ovt::android_shell symbols to the other.
      target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/android/app/src/main/cpp/hdr_pattern.cpp"
                                       "${PROJECT_SOURCE_DIR}/android/app/src/main/cpp/hdr_frame.cpp")
      target_compile_definitions(${target} PRIVATE OVT_ANDROID_NATIVE_HOST=1)
      target_link_libraries(${target} PRIVATE android)
    endif()
  endif()
endfunction()

# Generated code is not ours to fix: Qt's QML cache compiler (AOT) and type registration output trips -Wshadow and
# friends on some Qt versions, which would fail the -Werror builds. Call after qt_finalize_executable().
function(ovt_studio_silence_generated target)
  get_target_property(sources ${target} SOURCES)
  foreach(source IN LISTS sources)
    if(source MATCHES "/\\.rcc/|qmltyperegistrations|/qrc_|_autogen/")
      set_source_files_properties("${source}" PROPERTIES COMPILE_OPTIONS "-w")
    endif()
  endforeach()
endfunction()

qt_add_executable(ovt_studio MANUAL_FINALIZATION src/main.cpp)
ovt_studio_add_qml_module(ovt_studio)

target_link_libraries(ovt_studio PRIVATE ovt::core)
target_include_directories(ovt_studio PRIVATE "${OVT_GENERATED_DIR}")
add_dependencies(ovt_studio ovt_version_header)
# Every user-visible product name derives from OVT_PRODUCT_NAME (chapter 15 §15.7.4).
target_compile_definitions(ovt_studio PRIVATE "OVT_PRODUCT_NAME_VALUE=\"${OVT_PRODUCT_NAME}\"" QT_NO_KEYWORDS)
ovt_set_license(ovt_studio "GPL-3.0-or-later")

# The test IPC (chapter 14 §14.10.3, WI-1.465) is GPL app code for test lanes only: OVT_ENABLE_TEST_IPC is OFF by
# default, so no preset and no packaging build (the macOS bundle, dist archives) contains it, and `--test-ipc` is not a
# known option there. The `gui` CI job and local GUI test runs turn it on with -DOVT_ENABLE_TEST_IPC=ON. Even then
# main.cpp starts the socket server only when the flag is given. Mouse and key events go through QTest, so Qt6::Test is
# linked.
option(OVT_ENABLE_TEST_IPC "Compile the test IPC server into ovt_studio (tests only, never for release)" OFF)
if(OVT_ENABLE_TEST_IPC AND NOT OVT_BUILD_TESTS)
  message(WARNING "OVT_ENABLE_TEST_IPC=ON needs OVT_BUILD_TESTS=ON: the test IPC is not built.")
endif()
if(OVT_ENABLE_TEST_IPC AND OVT_BUILD_TESTS AND NOT ANDROID)
  find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
  target_sources(ovt_studio PRIVATE src/testipc/command_dispatch.h src/testipc/command_dispatch.cpp
                                    src/testipc/test_ipc_server.h src/testipc/test_ipc_server.cpp)
  target_link_libraries(ovt_studio PRIVATE Qt6::Test)
  target_compile_definitions(ovt_studio PRIVATE OVT_ENABLE_TEST_IPC=1)
endif()

# Qt comes from tools/install_qt.py (aqtinstall, pinned in third_party/VERSIONS.md) or, for distro and
# Flatpak builds, from the system; the licence manifest records it either way (chapter 15 §15.4). Walks the
# link closure of the Qt targets above: Qt's own targets (Qt6::*, the versionless Qt::* and Qt's Wrap*
# helper targets) carry Qt's licence; the system OpenGL targets that QtGui pulls in on Linux are libglvnd /
# Mesa (MIT), and XKB::XKB, which Qt6::GuiPrivate adds on Linux (WI-1.405), is libxkbcommon (MIT). Items already described keep their description.
function(_ovt_studio_describe_qt)
  if(OVT_USE_VCPKG)
    set(source third_party)
  else()
    set(source system)
  endif()
  set(queue ${ARGN})
  set(seen "")
  while(queue)
    list(POP_FRONT queue current)
    if(current IN_LIST seen OR NOT TARGET ${current})
      continue()
    endif()
    list(APPEND seen ${current})
    get_target_property(imported ${current} IMPORTED)
    if(current MATCHES "^(Qt6?|Wrap[A-Za-z0-9]*)::")
      set(spdx "LGPL-3.0-only")
      set(version "${Qt6_VERSION}")
    elseif(current MATCHES "^(OpenGL|XKB)::")
      set(spdx "MIT")
      set(version "")
    elseif(imported)
      continue() # another package: described where it is found
    else()
      set(spdx "") # an OVT or Qt-generated target (ovt_studio, its qmlcache objects): walk through it
    endif()
    if(spdx)
      get_property(described GLOBAL PROPERTY "OVT_DEP_SPDX_${current}" SET)
      if(NOT described)
        ovt_set_dependency_license(${current} SOURCE ${source} SPDX "${spdx}" VERSION "${version}")
      endif()
    endif()
    set(link_items "")
    foreach(property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      if(imported AND property STREQUAL "LINK_LIBRARIES")
        continue()
      endif()
      get_target_property(items ${current} ${property})
      if(items)
        list(APPEND link_items ${items})
      endif()
    endforeach()
    foreach(item IN LISTS link_items)
      if(item MATCHES "^\\$<LINK_ONLY:(.+)>$")
        set(item "${CMAKE_MATCH_1}")
      endif()
      if(TARGET ${item})
        list(APPEND queue ${item})
      endif()
    endforeach()
  endwhile()
endfunction()

if(APPLE)
  # OVT Studio.app/Contents/MacOS/OVT Studio (§13.5.2).
  set_target_properties(
    ovt_studio
    PROPERTIES OUTPUT_NAME "${OVT_PRODUCT_NAME}"
               MACOSX_BUNDLE TRUE
               MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/mac/Info.plist.in"
               MACOSX_BUNDLE_BUNDLE_NAME "${OVT_PRODUCT_NAME}"
               MACOSX_BUNDLE_GUI_IDENTIFIER "${OVT_BUNDLE_ID}"
               MACOSX_BUNDLE_BUNDLE_VERSION "${OVT_VERSION}"
               MACOSX_BUNDLE_SHORT_VERSION_STRING "${OVT_VERSION}")
elseif(ANDROID)
  # Qt names the library libovt_studio_<ABI>.so; androiddeployqt looks for exactly that name.
  # SPEC-ASSUMPTION(#71): this is the `libovt_studio.so` of §13.2.1 and WI-0.019 acceptance test 3.
  #
  # The Gradle build (android/app/build.gradle.kts, WI-0.050) runs this project through the Qt Gradle plugin, which
  # takes the target name from the name of an android-<target>-deployment-settings.json at the top of the build tree
  # and reads nothing else from it. Qt 6.8 always writes the real file next to the target (it overrides
  # QT_ANDROID_DEPLOYMENT_SETTINGS_FILE), so a marker with that name goes at the top. androiddeployqt then builds the
  # AAR with Gradle inside android-build-ovt_studio/, which lies below android/ and would otherwise be taken for a
  # subproject of android/settings.gradle.kts: an empty settings.gradle makes it a build of its own (the plugin does
  # the same for the top-level directory). SPEC-ASSUMPTION(#355).
  file(WRITE "${CMAKE_BINARY_DIR}/android-ovt_studio-deployment-settings.json"
       "{\"comment\": \"Qt Gradle plugin target-name marker; Qt's file is in ${CMAKE_CURRENT_BINARY_DIR}\"}\n")
  set(_ovt_aar_settings "${CMAKE_CURRENT_BINARY_DIR}/android-build-ovt_studio/settings.gradle")
  if(NOT EXISTS "${_ovt_aar_settings}")
    file(WRITE "${_ovt_aar_settings}" "")
  endif()
  unset(_ovt_aar_settings)
  # The JNI glue (chapter 13 §13.4.4) and the shared core it links: androiddeployqt packages only Qt's libraries
  # and the ones listed here.
  add_subdirectory("${PROJECT_SOURCE_DIR}/android/app/src/main/cpp" "${CMAKE_CURRENT_BINARY_DIR}/android_jni")
  # The paths are generator expressions; under the OLD behaviour of QTP0002 Qt writes them into the deployment
  # settings unevaluated and the generate step fails ("$<TARGET_FILE;ovt_core>").
  qt_policy(SET QTP0002 NEW)
  set_property(TARGET ovt_studio APPEND PROPERTY QT_ANDROID_EXTRA_LIBS "$<TARGET_FILE:ovt_core>"
                                                 "$<TARGET_FILE:ovt_jni>")
  if(TARGET ovt_render)
    # The renderer of the Picture panel's EMBEDDED mode (WI-A.403).
    set_property(TARGET ovt_studio APPEND PROPERTY QT_ANDROID_EXTRA_LIBS "$<TARGET_FILE:ovt_render>")
  endif()
  # Nothing links ovt_jni (the JVM loads it), so make sure it is built before androiddeployqt packages it.
  add_dependencies(ovt_studio ovt_jni)
else()
  set_target_properties(ovt_studio PROPERTIES OUTPUT_NAME "ovt-studio")
endif()

qt_finalize_executable(ovt_studio)
if(ANDROID)
  # #1398: keep the QML tests' imports out of the APK. androiddeployqt runs qmlimportscanner over every "qml-root-path"
  # of the deployment settings, and Qt (Qt6AndroidQmlMacros.cmake, 6.8 and 6.10 alike) always appends the target's
  # SOURCE_DIR, app/, as a "primitive" root. The scan is recursive, so the `import QtTest` of app/tests/qml/*.qml and
  # app/tests/a11y made every APK (release too) ship libqml_QtTest_quicktestplugin, libQt6QuickTest and libQt6Test,
  # which the app never uses. The other roots Qt adds are the directories of the OvtStudio module's QML files
  # (app/qml/...), which are all the app's QML. The settings file is generated from this property at generate time,
  # so dropping app/ once the target is finalised takes effect. qt_finalize_executable defers itself to the end of
  # this directory while the QML module's deferred calls are queued, so the fix-up is deferred too, and re-defers
  # until Qt has finalised the target. A private Qt property: re-check on a Qt pin move (WI-0.059); configure fails
  # if Qt stops adding app/, and the android-build job's APK check forbids those three libraries.
  function(_ovt_studio_drop_app_qml_root target app_dir attempt)
    get_target_property(finalized ${target} _qt_is_finalized)
    if(NOT finalized)
      if(attempt GREATER_EQUAL 50)
        message(FATAL_ERROR "app/CMakeLists.txt: ${target} was never finalised by Qt; see #1398.")
      endif()
      math(EXPR attempt "${attempt} + 1")
      cmake_language(EVAL CODE
                     "cmake_language(DEFER CALL _ovt_studio_drop_app_qml_root [[${target}]] [[${app_dir}]] ${attempt})")
      return()
    endif()
    get_target_property(roots ${target} _qt_android_native_qml_root_paths)
    if(NOT roots OR NOT app_dir IN_LIST roots)
      message(FATAL_ERROR "app/CMakeLists.txt: ${target}'s _qt_android_native_qml_root_paths does not hold "
                          "${app_dir} (got '${roots}'); Qt's Android QML deployment changed, see #1398.")
    endif()
    list(REMOVE_ITEM roots "${app_dir}")
    set_property(TARGET ${target} PROPERTY _qt_android_native_qml_root_paths "${roots}")
  endfunction()
  file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" _ovt_app_dir)
  cmake_language(EVAL CODE "cmake_language(DEFER CALL _ovt_studio_drop_app_qml_root ovt_studio [[${_ovt_app_dir}]] 0)")
  unset(_ovt_app_dir)
endif()
ovt_studio_silence_generated(ovt_studio)
_ovt_studio_describe_qt(ovt_studio) # after finalisation: it adds the QML plugin and cache links

# WI-0.019 acceptance test 1: `ovt-studio --self-test` with QT_QPA_PLATFORM=offscreen exits 0 in < 5 s on Linux.
# It needs no display, so it is in the fast lane (no needs_display label). The 5 s budget stays on non-Apple
# platforms; on Apple platforms the loaded Mac Mini runners made it flaky, so there the in-app watchdog is 25 s and
# the CTest TIMEOUT 30 s. RUN_SERIAL keeps it from competing with other tests everywhere.
if(APPLE)
  set(_ovt_self_test_timeout 30)
  target_compile_definitions(ovt_studio PRIVATE OVT_SELF_TEST_WATCHDOG_MS=25000)
else()
  set(_ovt_self_test_timeout 5)
endif()
if(OVT_BUILD_TESTS AND NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
  add_test(NAME ovt_studio_self_test COMMAND ovt_studio --self-test)
  # OVT_CONFIG_DIR keeps the test away from the user's own settings.json (§11.2.5).
  set_tests_properties(
    ovt_studio_self_test
    PROPERTIES LABELS "fast;gui" TIMEOUT ${_ovt_self_test_timeout} RUN_SERIAL TRUE ENVIRONMENT
               "QT_QPA_PLATFORM=offscreen;OVT_CONFIG_DIR=${CMAKE_CURRENT_BINARY_DIR}/self_test_config")
  # Fail, don't vanish (as #1875): on a CI runner Qt must bring LinguistTools, or the catalogues would not be built and
  # the language tests and the freshness check would silently not exist. Locally they stay optional.
  if(NOT COMMAND qt_add_lrelease AND DEFINED ENV{CI})
    message(WARNING "Qt LinguistTools not found on a CI runner: the UI catalogues (WI-1.476) are not built")
    add_test(NAME "i18n:linguist_tools_missing" COMMAND "${CMAKE_COMMAND}" -E false)
    set_tests_properties("i18n:linguist_tools_missing" PROPERTIES LABELS "fast;gui")
  endif()
  # WI-1.476: with general.language "pseudo" in settings.json the start-up applies the pseudo-locale catalogue, and the
  # self-test says so (needs the catalogues, so Qt LinguistTools).
  if(COMMAND qt_add_lrelease)
    set(_ovt_pseudo_config "${CMAKE_CURRENT_BINARY_DIR}/self_test_config_pseudo")
    file(MAKE_DIRECTORY "${_ovt_pseudo_config}")
    file(WRITE "${_ovt_pseudo_config}/settings.json"
         "{\"settings_version\": 1, \"general\": {\"language\": \"pseudo\"}}\n")
    add_test(NAME ovt_studio_self_test_pseudo COMMAND ovt_studio --self-test)
    set_tests_properties(
      ovt_studio_self_test_pseudo
      PROPERTIES LABELS
                 "fast;gui"
                 TIMEOUT
                 ${_ovt_self_test_timeout}
                 RUN_SERIAL
                 TRUE
                 PASS_REGULAR_EXPRESSION
                 "self-test passed[^\n]*language pseudo"
                 ENVIRONMENT
                 "QT_QPA_PLATFORM=offscreen;OVT_CONFIG_DIR=${_ovt_pseudo_config}")
  endif()
  # WI-1.450 acceptance test 1: --version prints the versions and exits 0, without a display (no QT_QPA_PLATFORM). The
  # acceptance test sets no time limit; the CTest TIMEOUT only catches a hang. It was 5 s until a loaded Mac Mini runner
  # timed it out in the parallel pr-macos lane while the release lane passed in 1.3 s (#1476), so it is 30 s, as for the
  # self-test on Apple platforms.
  add_test(NAME ovt_studio_version COMMAND ovt_studio --version)
  set_tests_properties(ovt_studio_version PROPERTIES LABELS "fast;gui" TIMEOUT 30 PASS_REGULAR_EXPRESSION
                                                     "core [0-9][^\n]*\nQt [0-9]")
  add_subdirectory(tests)
endif()

# Linux desktop install (chapter 13 §13.6.1, WI-0.071): the executable, desktop entry, AppStream metainfo and icon, as the
# Flatpak, the AppImage and distro packages expect them. The icon is named after the application id (Flatpak rule).
# macOS bundles are assembled by tools/mac/bundle.sh and Android by Gradle.
if(NOT APPLE AND NOT ANDROID)
  include(GNUInstallDirs)
  set_target_properties(ovt_studio PROPERTIES INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
  install(TARGETS ovt_studio RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT gui)
  install(FILES resources/org.openvideotools.Studio.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
          COMPONENT gui)
  install(FILES resources/org.openvideotools.Studio.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo
          COMPONENT gui)
  install(FILES resources/icons/ovt-studio.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
          RENAME org.openvideotools.Studio.svg COMPONENT gui)
endif()
