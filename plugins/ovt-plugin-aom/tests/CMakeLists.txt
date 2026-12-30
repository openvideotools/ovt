# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: BSD-2-Clause

# ---- WI-2.155: the plugin, loaded through the host's plugin registry ----------------------------------------------
ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)

add_executable(ovt_plugin_aom_smoke_tests test_aom_plugin_smoke.cpp)
target_link_libraries(ovt_plugin_aom_smoke_tests PRIVATE ovt_core_objects ovt_schemas ovt_test_support ovt::flags
                                                         ${Catch2_TARGET})
target_compile_definitions(ovt_plugin_aom_smoke_tests
                           PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\"")
add_dependencies(ovt_plugin_aom_smoke_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_smoke_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_smoke_tests)

# ---- acceptance test 2: decoder.cpp against a libaom stub without CONFIG_INSPECTION --------------------------------
# Only libaom's headers are used (the include directories of tp::aom_inspection and tp::aom), not libaom.a.
add_executable(ovt_plugin_aom_no_inspection_tests test_aom_no_inspection.cpp ../src/decoder.cpp ../src/planes.cpp
                                                  aom_no_inspection_stub.c)
target_include_directories(
  ovt_plugin_aom_no_inspection_tests SYSTEM
  PRIVATE "$<TARGET_PROPERTY:tp::aom_inspection,INTERFACE_INCLUDE_DIRECTORIES>"
          "$<TARGET_PROPERTY:tp::aom,INTERFACE_INCLUDE_DIRECTORIES>")
target_include_directories(ovt_plugin_aom_no_inspection_tests PRIVATE "${PROJECT_SOURCE_DIR}/core/include"
                                                                      "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(ovt_plugin_aom_no_inspection_tests PRIVATE ovt_schemas ovt::flags ${Catch2_TARGET})
add_dependencies(ovt_plugin_aom_no_inspection_tests tp_libaom) # the headers come from the ExternalProject
ovt_set_license(ovt_plugin_aom_no_inspection_tests "BSD-2-Clause")
ovt_catch_discover_tests(ovt_plugin_aom_no_inspection_tests)

# ---- WI-2.156: insp_mi_data mapping (map_mi.cpp, partition_reconstruct.cpp) --------------------------------------
# The mapping sources are compiled in directly (they need no libaom) for the hand-made frames; the stream tests load
# the plugin through the registry and compare with libaom inspect layers in data/inspect_reference.json.
ovt_find_package(nlohmann_json SPDX "MIT" TARGETS nlohmann_json::nlohmann_json HEADER_ONLY)
add_executable(
  ovt_plugin_aom_map_mi_tests
  test_aom_map_mi.cpp ../src/map_mi.cpp ../src/map_mi_ext.cpp ../src/partition_reconstruct.cpp ../src/fb_builder.cpp
  ../src/planes.cpp ../src/map_accounting.cpp)
target_include_directories(ovt_plugin_aom_map_mi_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
# planes.cpp reads aom_image_t fields: libaom's public headers only, no libaom.a.
target_include_directories(ovt_plugin_aom_map_mi_tests SYSTEM
                           PRIVATE "$<TARGET_PROPERTY:tp::aom,INTERFACE_INCLUDE_DIRECTORIES>")
add_dependencies(ovt_plugin_aom_map_mi_tests tp_libaom)
target_link_libraries(
  ovt_plugin_aom_map_mi_tests PRIVATE ovt_core_objects ovt_schemas ovt_plugin_support ovt_test_support ovt::flags
                                      nlohmann_json::nlohmann_json ${Catch2_TARGET})
target_compile_definitions(
  ovt_plugin_aom_map_mi_tests PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
                                      "OVT_AOM_TEST_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data\"")
add_dependencies(ovt_plugin_aom_map_mi_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_map_mi_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_map_mi_tests)

# ---- WI-2.158: Reconstruction planes (planes.cpp) ------------------------------------------------------------------
# The frame-buffer pool and PlaneRefs are compiled in directly (libaom's public headers only, no libaom.a); the stream
# tests load the plugin through the registry. MD5 comes from the core FFmpeg flavour that ovt_core_objects links.
add_executable(ovt_plugin_aom_planes_tests test_aom_planes.cpp ../src/planes.cpp)
target_include_directories(ovt_plugin_aom_planes_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_include_directories(ovt_plugin_aom_planes_tests SYSTEM
                           PRIVATE "$<TARGET_PROPERTY:tp::aom,INTERFACE_INCLUDE_DIRECTORIES>")
target_link_libraries(ovt_plugin_aom_planes_tests PRIVATE ovt_core_objects ovt_schemas ovt_test_support ovt::flags
                                                          ${Catch2_TARGET})
target_compile_definitions(ovt_plugin_aom_planes_tests
                           PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\"")
add_dependencies(ovt_plugin_aom_planes_tests ovt_plugin_aom tp_libaom)
ovt_set_license(ovt_plugin_aom_planes_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_planes_tests)

# ---- WI-2.157: accounting (map_accounting.cpp) --------------------------------------------------------------------
# map_accounting() is compiled in for the hand-made trees; the stream tests load the plugin through the registry and
# read libaom's accounting records themselves through the inspection API (the oracle decoder links libaom.a), checked
# against inspect -a output in data/accounting_reference.json.
add_executable(ovt_plugin_aom_accounting_tests test_aom_accounting.cpp ../src/map_accounting.cpp)
target_include_directories(ovt_plugin_aom_accounting_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(
  ovt_plugin_aom_accounting_tests PRIVATE tp::aom_inspection ovt_core_objects ovt_schemas ovt_test_support ovt::flags
                                          nlohmann_json::nlohmann_json ${Catch2_TARGET})
target_compile_definitions(
  ovt_plugin_aom_accounting_tests PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
                                          "OVT_AOM_TEST_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data\"")
add_dependencies(ovt_plugin_aom_accounting_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_accounting_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_accounting_tests)

# ---- WI-2.581: the plugin against libaom `inspect -A -a` goldens (tests/golden/av1, WI-0.566) ---------------------------
# golden_av1_inspect: every grid field, symbol and block bit total of the first temporal units of each stream equals the
# oracle's; threads = 1 and threads = 4 give the same bytes. The corpus files come from tools/fetch_corpora.py.
add_executable(ovt_plugin_aom_golden_tests test_aom_golden.cpp)
target_include_directories(ovt_plugin_aom_golden_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(
  ovt_plugin_aom_golden_tests PRIVATE tp::aom_inspection ovt_core_objects ovt_schemas ovt_test_support ovt::flags
                                      nlohmann_json::nlohmann_json ${Catch2_TARGET})
target_compile_definitions(
  ovt_plugin_aom_golden_tests PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
                                      "OVT_AV1_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/av1\"")
add_dependencies(ovt_plugin_aom_golden_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_golden_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_golden_tests)

# ---- WI-2.159: extension patches 0001/0002 (map_mi_ext.cpp, snapshot planes) ------------------------------------
# Like the map_mi tests: hand-made frames through the mapping sources, and the plugin through the registry against
# `inspect` built with patch 0001 (data/inspect_ext_reference.json).
add_executable(ovt_plugin_aom_map_mi_ext_tests test_aom_map_mi_ext.cpp ../src/map_mi.cpp ../src/map_mi_ext.cpp
                                               ../src/partition_reconstruct.cpp ../src/map_accounting.cpp)
target_include_directories(ovt_plugin_aom_map_mi_ext_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(
  ovt_plugin_aom_map_mi_ext_tests PRIVATE ovt_core_objects ovt_schemas ovt_plugin_support ovt_test_support ovt::flags
                                          nlohmann_json::nlohmann_json ${Catch2_TARGET})
target_compile_definitions(
  ovt_plugin_aom_map_mi_ext_tests PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
                                          "OVT_AOM_TEST_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data\"")
add_dependencies(ovt_plugin_aom_map_mi_ext_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_map_mi_ext_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_map_mi_ext_tests)

# #1809: the chapter 14 §14.6.1 conformance harness (WI-2.153) on the real plugin over the small committed index-builder seeds (12+
# frames each, the ones the mock plugin's run uses). It runs the chapter 06 validator on every record the plugin
# writes, so a non-canonical nested buffer (V-032) or a tree rule fails here, not first on the corpus runner.
ovt_add_plugin_conformance(
  aom
  PLUGIN_DIR
  "${PROJECT_BINARY_DIR}/plugins/lib"
  PLUGIN
  aom
  STREAMS
  "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder/seed_s_av1_aom_420.bin|1|obu|av1"
  "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder/seed_s_av1_aom_444_restoration.bin|1|obu|av1"
  "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder/seed_s_av1_aom_film_grain.bin|1|obu|av1"
  "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder/seed_s_av1_aom_lossless.bin|1|obu|av1")

# ---- WI-2.159b: extension patch 0003 (Reconstruction of hidden frames) --------------------------------------------
# The plugin through the registry against libaom itself (aom_recon_oracle.inc, the oracle decoder links libaom.a): a
# hidden frame's Reconstruction equals the reference buffer it was written to, a shown frame's the output image.
add_executable(ovt_plugin_aom_hidden_recon_tests test_aom_hidden_recon.cpp)
target_include_directories(ovt_plugin_aom_hidden_recon_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(ovt_plugin_aom_hidden_recon_tests PRIVATE tp::aom_inspection ovt_core_objects ovt_schemas
                                                                ovt_test_support ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_plugin_aom_hidden_recon_tests PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
                                            "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
add_dependencies(ovt_plugin_aom_hidden_recon_tests ovt_plugin_aom)
ovt_set_license(ovt_plugin_aom_hidden_recon_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_aom_hidden_recon_tests)
