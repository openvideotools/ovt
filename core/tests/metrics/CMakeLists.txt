# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the metrics module (chapter 9 §9.2; WI-3.300). They link the module objects directly because
# ovt_core exports only the C API (#62 rule 2); the C API test links ovt::core instead, the way a consumer does.

add_subdirectory(example_plugin)

# ---- Module tests: ABI header (C11 + C++20), NormalizationConfig resolver, JobSpec parser, registry, job ----
add_executable(
  ovt_tests_metrics
  abi_header_c.c
  metrics_golden_suite.cpp
  test_alignment_override.cpp
  test_export_vmaf_json.cpp
  test_metrics_domain.cpp
  test_metrics_example_msad.cpp
  test_metrics_export.cpp
  test_metrics_frame_source.cpp
  test_metrics_hdr.cpp
  test_metric_abi.cpp
  test_metrics_align.cpp
  test_metrics_bd.cpp
  test_metrics_hull.cpp
  test_metric_job.cpp
  test_metric_job_run.cpp
  test_metrics_jobspec.cpp
  test_metrics_map_store.cpp
  test_metrics_maps.cpp
  test_metrics_model_rgb.cpp
  test_metrics_normalize.cpp
  test_metrics_plugin_registry.cpp
  test_metrics_pooling.cpp
  test_metrics_psnr.cpp
  test_metrics_scene_cut.cpp
  test_metrics_spatial.cpp
  test_metrics_ssim.cpp
  test_metrics_identity.cpp
  test_metrics_si_ti.cpp
  test_metrics_ssim_x264.cpp
  test_display_defaults.cpp
  test_metrics_cambi_maps.cpp
  test_metrics_vmaf.cpp
  test_metrics_xarch.cpp
  test_metrics_zimg.cpp
  test_normalization_config.cpp
  test_pipeline_domain.cpp)
target_include_directories(ovt_tests_metrics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
# Highway: test_metrics_xarch.cpp runs the kernels under every generated target (hwy::SetSupportedTargetsForTest).
target_link_libraries(
  ovt_tests_metrics
  PRIVATE ovt_core_objects
          ovt_test_support
          ovt::flags
          ${flatbuffers_TARGET}
          ${nlohmann_json_TARGET}
          ${nlohmann_json_schema_validator_TARGET}
          ${Catch2_TARGET}
          ${hwy_TARGET}
          ${zimg_TARGET})
# libvmaf's C API: test_metrics_pooling.cpp compares the pooled harmonic mean with vmaf_score_pooled() (WI-3.311 AT1).
target_link_libraries(ovt_tests_metrics PRIVATE tp::vmaf)
target_compile_definitions(
  ovt_tests_metrics
  PRIVATE "OVT_EXAMPLE_METRIC_ROOT=\"${OVT_EXAMPLE_METRIC_ROOT}\""
          "OVT_METRIC_EXAMPLE_DIR=\"${OVT_METRIC_EXAMPLE_DIR}\""
          "OVT_METRICS_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/golden\""
          "OVT_GOLDEN_METRICS_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/metrics\""
          "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\""
          "OVT_CORPORA_COMPARE_EXPECTED=\"${PROJECT_SOURCE_DIR}/tests/corpora/compare_expected.json\"")
set_source_files_properties(abi_header_c.c PROPERTIES LANGUAGE C)
# The scalar reference of the Y'CbCr bit-for-bit test must not be fused into multiply-adds (clang does by default on
# arm64), as the kernels it is compared with are built (core/src/metrics/CMakeLists.txt, #1737).
set_source_files_properties(test_metrics_domain.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_target_properties(ovt_tests_metrics PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
get_property(_ovt_example_metrics GLOBAL PROPERTY OVT_EXAMPLE_METRIC_TARGETS)
add_dependencies(ovt_tests_metrics ${_ovt_example_metrics} ovt_metric_example_out_of_tree)
ovt_set_license(ovt_tests_metrics "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_metrics)

# WI-3.312 AT1: `python -c "import csv"` parses out_frames.csv with ten columns per row (check_export_csv.py runs the
# Catch2 case with OVT_TEST_FIXED_DIR and reads the file it leaves).
find_package(Python3 3.8 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME metrics_export_csv_python
           COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check_export_csv.py"
                   $<TARGET_FILE:ovt_tests_metrics> "${CMAKE_CURRENT_BINARY_DIR}/export_csv_at1")
  set_tests_properties(metrics_export_csv_python PROPERTIES LABELS "fast;unit;metrics")
endif()

# ---- C API test: ovt/metrics.h through the shared library (acceptance test 3 via ovt_metrics_list_descriptors) --
add_executable(ovt_tests_metrics_c_api test_metrics_c_api.cpp)
target_link_libraries(ovt_tests_metrics_c_api PRIVATE ovt::core ovt::flags ovt_schemas ${flatbuffers_TARGET}
                                                      ${nlohmann_json_TARGET} ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_metrics_c_api PRIVATE "OVT_EXAMPLE_METRIC_ROOT=\"${OVT_EXAMPLE_METRIC_ROOT}\""
                                  "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
add_dependencies(ovt_tests_metrics_c_api ${_ovt_example_metrics})
ovt_set_license(ovt_tests_metrics_c_api "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_metrics_c_api)
unset(_ovt_example_metrics)

# ---- The three type blocks ovt/abi/metric_v1.h repeats from the LGPL headers stay textually identical (#211) --
set(_ovt_inc "${PROJECT_SOURCE_DIR}/core/include/ovt")
set(_ovt_copies "${CMAKE_CURRENT_SOURCE_DIR}/check_header_copies.cmake")
add_test(NAME metrics_abi_status_copies_match
         COMMAND ${CMAKE_COMMAND} -Da=${_ovt_inc}/status.h -Db=${_ovt_inc}/abi/metric_v1.h
                 -Dguard=OVT_STATUS_TYPES_DEFINED -P "${_ovt_copies}")
add_test(NAME metrics_abi_frame_id_copies_match
         COMMAND ${CMAKE_COMMAND} -Da=${_ovt_inc}/decode.h -Db=${_ovt_inc}/abi/metric_v1.h -Dguard=OVT_FRAME_ID_DEFINED
                 -P "${_ovt_copies}")
add_test(NAME metrics_abi_color_copies_match
         COMMAND ${CMAKE_COMMAND} -Da=${_ovt_inc}/color.h -Db=${_ovt_inc}/abi/metric_v1.h
                 -Dguard=OVT_COLOR_DESCRIPTION_DEFINED -P "${_ovt_copies}")
set_tests_properties(metrics_abi_status_copies_match metrics_abi_frame_id_copies_match metrics_abi_color_copies_match
                     PROPERTIES LABELS "fast;unit;metrics")
unset(_ovt_inc)
unset(_ovt_copies)

# ---- core/src/metrics/vmaf/vmaf_models.inc is what tools/gen_vmaf_ids.py makes of the pinned libvmaf tree --------
# (WI-3.309 step 2). Needs the libvmaf sources, so only when third_party/libvmaf.cmake builds them (not with
# OVT_SYSTEM_LIBVMAF=ON).
if(TARGET tp_libvmaf)
  include(ExternalProject)
  externalproject_get_property(tp_libvmaf SOURCE_DIR)
  add_test(NAME metrics_vmaf_models_inc_current
           COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/gen_vmaf_ids.py" --libvmaf-src
                   "${SOURCE_DIR}" --check "${PROJECT_SOURCE_DIR}/core/src/metrics/vmaf/vmaf_models.inc")
  set_tests_properties(metrics_vmaf_models_inc_current PROPERTIES LABELS "fast;unit;metrics")
  unset(SOURCE_DIR)
  # Acceptance test 3 (WI-3.309): the Meson option set of chapter 9 §9.5.1 and, on arm64, vif_neon.c in the
  # introspection of the libvmaf build. The tp_libvmaf build runs the same check and fails without them.
  add_test(
    NAME metrics_vmaf_meson_introspection
    COMMAND
      ${CMAKE_COMMAND} "-DOVT_MESON=${OVT_MESON}" "-DBUILD_DIR=${OVT_LIBVMAF_BUILD_DIR}"
      "-DEXPECT=${OVT_LIBVMAF_EXPECT}" "-DREQUIRE_NEON=${OVT_LIBVMAF_REQUIRE_NEON}" -P
      "${OVT_LIBVMAF_INTROSPECT_SCRIPT}")
  set_tests_properties(metrics_vmaf_meson_introspection PROPERTIES LABELS "fast;unit;metrics")
endif()

# ---- The introspection check itself, on recorded `meson introspect` output (runs without a libvmaf build) ------
set(_ovt_vi "${CMAKE_CURRENT_SOURCE_DIR}/vmaf_introspect")
set(_ovt_vi_expect "buildtype=release|default_library=static|enable_float=true|enable_avx512=true|"
                   "built_in_models=true|enable_cuda=false|enable_nvtx=false|enable_docs=false")
string(JOIN "" _ovt_vi_expect ${_ovt_vi_expect})
foreach(
  _case IN
  ITEMS "arm64;targets_arm64;ON;${_ovt_vi_expect};0" "x86;targets_scalar;OFF;${_ovt_vi_expect};0"
        "no_neon;targets_scalar;ON;${_ovt_vi_expect};1" "option;targets_arm64;OFF;enable_float=false;1"
        "unknown;targets_arm64;OFF;enable_zimg=true;1")
  list(GET _case 0 _name)
  list(GET _case 1 _targets)
  list(GET _case 2 _neon)
  list(GET _case 3 _expect)
  list(GET _case 4 _fails)
  add_test(
    NAME metrics_vmaf_introspect_check_${_name}
    COMMAND ${CMAKE_COMMAND} "-DOPTIONS_JSON=${_ovt_vi}/buildoptions.json" "-DTARGETS_JSON=${_ovt_vi}/${_targets}.json"
            "-DEXPECT=${_expect}" "-DREQUIRE_NEON=${_neon}" -P "${PROJECT_SOURCE_DIR}/cmake/OvtLibvmafIntrospect.cmake")
  set_tests_properties(metrics_vmaf_introspect_check_${_name} PROPERTIES LABELS "fast;unit;metrics" WILL_FAIL ${_fails})
endforeach()
unset(_case)
unset(_name)
unset(_targets)
unset(_neon)
unset(_expect)
unset(_fails)
unset(_ovt_vi_expect)
unset(_ovt_vi)

# ---- WI-4.304: the sidecar protocol host (chapter 9 §9.7), driven against sidecar_fake.py (WI-4.304b) ------------
if(NOT ANDROID)
  find_package(Python3 3.8 COMPONENTS Interpreter QUIET) # _posixshmem: 3.8
  add_executable(ovt_tests_metrics_sidecar test_metrics_sidecar.cpp)
  target_include_directories(ovt_tests_metrics_sidecar PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
  target_link_libraries(
    ovt_tests_metrics_sidecar PRIVATE ovt_core_objects ovt_test_support ovt::flags ${flatbuffers_TARGET}
                                      ${nlohmann_json_TARGET} ${Catch2_TARGET})
  # An empty OVT_SIDECAR_PYTHON (no Python 3.8+ found) makes the process tests skip.
  target_compile_definitions(
    ovt_tests_metrics_sidecar PRIVATE "OVT_SIDECAR_PYTHON=\"${Python3_EXECUTABLE}\""
                                      "OVT_SIDECAR_FAKE=\"${CMAKE_CURRENT_SOURCE_DIR}/sidecar_fake.py\"")
  # WI-4.305: the shipped manifests under python/ovt_sidecar/manifests/ are parsed by the host's own parser.
  target_compile_definitions(ovt_tests_metrics_sidecar PRIVATE "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
  ovt_set_license(ovt_tests_metrics_sidecar "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_metrics_sidecar)
  # WI-4.304c: sidecars as metric ids in the registry, MetricJob and the C API.
  target_sources(ovt_tests_metrics_sidecar PRIVATE test_metrics_sidecar_job.cpp)
  # ovt_buffer_free is defined in ovt_core itself (core/src/status.cpp), as for ovt_fuzz_c_api_model.
  target_link_libraries(ovt_tests_metrics_sidecar PRIVATE ovt::core)
  # The 64-slot test takes every slot of its process (#1586), so it has an executable of its own.
  add_executable(ovt_tests_metrics_sidecar_slots test_metrics_sidecar_slots.cpp)
  target_include_directories(ovt_tests_metrics_sidecar_slots PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
  target_link_libraries(ovt_tests_metrics_sidecar_slots PRIVATE ovt_core_objects ovt::flags ${flatbuffers_TARGET}
                                                                ${nlohmann_json_TARGET} ${Catch2_TARGET})
  ovt_set_license(ovt_tests_metrics_sidecar_slots "LGPL-2.1-or-later")
  ovt_catch_discover_tests(ovt_tests_metrics_sidecar_slots)
endif()
