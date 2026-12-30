# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: BSD-2-Clause
#
# ovt_plugin_aom, the AV1 analysis plugin over libaom's inspection API (chapter 07 §7.6.1, WI-2.155). It links no
# part of libovt-core (chapter 0 §0.6.2), only the static libaom of third_party/libaom.cmake built with
# CONFIG_INSPECTION, whose symbols stay inside: the one exported symbol is ovt_analysis_decoder_v1.
#
# The plugin needs libaom's semi-public av1/decoder/inspection.h from the pinned source tree (tp::aom_inspection),
# which exists only for the bundled libaom. With OVT_SYSTEM_LIBAOM=ON the plugin is not built.

if(NOT TARGET tp::aom_inspection)
  message(STATUS "OVT: ovt_plugin_aom needs the bundled libaom (OVT_SYSTEM_LIBAOM=OFF); not building it")
  return()
endif()

set(OVT_AOM_PLUGIN_SOURCES src/plugin.cpp src/decoder.cpp src/fb_builder.cpp src/map_mi.cpp src/map_mi_ext.cpp
                           src/partition_reconstruct.cpp src/planes.cpp src/map_accounting.cpp)
# One plugin module from the sources above, named libovt_plugin_aom in @p dir.
function(ovt_add_aom_plugin target dir)
  add_library(${target} MODULE ${OVT_AOM_PLUGIN_SOURCES})
  target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
  target_link_libraries(${target} PRIVATE tp::aom_inspection ovt_schemas ovt_plugin_support ovt::flags)
  set_target_properties(
    ${target}
    PROPERTIES PREFIX "lib"
               OUTPUT_NAME "ovt_plugin_aom"
               SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
               LIBRARY_OUTPUT_DIRECTORY "${dir}"
               C_VISIBILITY_PRESET hidden
               CXX_VISIBILITY_PRESET hidden
               VISIBILITY_INLINES_HIDDEN ON)
  # Hidden visibility does not cover libaom.a's public API or the libstdc++ template instantiations, so the linker
  # keeps only the entry point (as cmake/ovt_plugin_exports.map does for the FFmpeg plugin).
  if(APPLE)
    target_link_options(${target} PRIVATE "LINKER:-exported_symbol,_ovt_analysis_decoder_v1")
  elseif(NOT WIN32)
    target_link_options(${target} PRIVATE "LINKER:--exclude-libs,ALL" "LINKER:-Bsymbolic"
                        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
  endif()
  ovt_set_license(${target} "BSD-2-Clause")
endfunction()

ovt_add_aom_plugin(ovt_plugin_aom "${PROJECT_BINARY_DIR}/plugins/lib")

if(OVT_BUILD_TESTS)
  # WI-2.159b acceptance test 2: the same plugin built as if libaom lacked patch 0003 (OVT_AOM_NO_HIDDEN_RECON, so no
  # Reconstruction for hidden frames), in a directory of its own so that a host loading it finds one "aom" plugin.
  # Never installed (cmake/OvtInstall.cmake names ovt_plugin_aom only). SPEC-ASSUMPTION(#1965).
  ovt_add_aom_plugin(ovt_plugin_aom_no0003 "${PROJECT_BINARY_DIR}/plugins/lib-aom-no0003")
  target_compile_definitions(ovt_plugin_aom_no0003 PRIVATE OVT_AOM_NO_HIDDEN_RECON=1)
  add_subdirectory(tests)
endif()
