# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.003: build -> verify -> JSON -> build on a test-only schema, through ovt_add_flatbuffers_schema.

ovt_add_flatbuffers_schema(ovt_schema_smoke "${CMAKE_CURRENT_SOURCE_DIR}/smoke.fbs")

add_executable(ovt_tests_schema_smoke test_schema_smoke.cpp)
target_link_libraries(ovt_tests_schema_smoke PRIVATE ovt_schema_smoke ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_schema_smoke PRIVATE "OVT_SMOKE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\""
                                 "OVT_SMOKE_FBS_PATH=\"${CMAKE_CURRENT_SOURCE_DIR}/smoke.fbs\"")
ovt_set_license(ovt_tests_schema_smoke "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_schema_smoke)

# Acceptance test 1 of WI-0.003: the generated Python package imports (namespace layout, chapter 13 §13.2.3).
# It needs the flatbuffers Python runtime (tools/requirements-test.txt); without it the test is skipped (77).
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  set(_ovt_import_check
      "import importlib.util, sys; sys.exit(77) if importlib.util.find_spec('flatbuffers') is None else None")
  add_test(
    NAME schema_python_import
    COMMAND
      "${Python3_EXECUTABLE}" -c
      "${_ovt_import_check}; import ovt.fb.FrameAnalysis, ovt.fb.ContainerRoot, ovt.fb.MetricsReport, ovt.fb.smoke.Record"
  )
  set_tests_properties(schema_python_import PROPERTIES ENVIRONMENT "PYTHONPATH=${OVT_GENERATED_DIR}/python" LABELS
                                                       "fast;schema" SKIP_RETURN_CODE 77)
endif()

# ---- WI-0.080: test_model_schema is the executable the WI names. It links the
# generated headers through the ovt_schemas INTERFACE target of cmake/OvtFlatBuffers.cmake (WI-0.003), which
# orders it after code generation and adds ${OVT_GENERATED_DIR} as a system include (the generated header
# does not pass -Wuseless-cast as a plain include).

add_executable(test_model_schema test_model_schema.cpp)
target_link_libraries(test_model_schema PRIVATE ovt_schemas ovt::flags ${flatbuffers_TARGET} ${Catch2_TARGET})
ovt_set_license(test_model_schema "LGPL-2.1-or-later")
ovt_catch_discover_tests(test_model_schema)

# WI-0.080 acceptance test 1: the C++, Python and Kotlin outputs of the ovt_schemas target exist at the
# chapter 13 §13.2.3 paths. A CTest test rather than a manual record, so every platform checks its own tree.
add_test(NAME test_model_schema_generated_outputs
         COMMAND "${CMAKE_COMMAND}" -D "OVT_GENERATED_DIR=${OVT_GENERATED_DIR}" -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/check_generated_outputs.cmake")
set_tests_properties(test_model_schema_generated_outputs PROPERTIES LABELS "fast;unit;schema")

# ---- WI-0.081: test_container_schema. Acceptance test 2 compares the §6.4 table list with the compiled
# .bfbs, so this test compiles both schemas to binary schemas with the same flatc that ovt_schemas uses.
# The files stay in this test's build directory: embedding .bfbs in ovt_core is WI-0.083's job
# (cmake/OvtFlatBuffers.cmake), not this test's.

set(_ovt_schema_dir "${PROJECT_SOURCE_DIR}/core/schema")
set(_ovt_test_bfbs "")
foreach(_stem IN ITEMS ovt_model ovt_container)
  add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bfbs/${_stem}.bfbs"
    COMMAND "${OVT_FLATC_EXECUTABLE}" --binary --schema --reflect-names -I "${_ovt_schema_dir}" -o
            "${CMAKE_CURRENT_BINARY_DIR}/bfbs" "${_ovt_schema_dir}/${_stem}.fbs"
    DEPENDS "${_ovt_schema_dir}/ovt_model.fbs" "${_ovt_schema_dir}/ovt_container.fbs"
    COMMENT "flatc: ${_stem}.fbs -> ${_stem}.bfbs (test_container_schema)"
    VERBATIM)
  list(APPEND _ovt_test_bfbs "${CMAKE_CURRENT_BINARY_DIR}/bfbs/${_stem}.bfbs")
endforeach()
add_custom_target(test_container_schema_bfbs DEPENDS ${_ovt_test_bfbs})

add_executable(test_container_schema test_container_schema.cpp)
add_dependencies(test_container_schema test_container_schema_bfbs)
target_link_libraries(test_container_schema PRIVATE ovt_schemas ovt::flags ${flatbuffers_TARGET} ${Catch2_TARGET})
target_compile_definitions(
  test_container_schema PRIVATE "OVT_MODEL_BFBS_PATH=\"${CMAKE_CURRENT_BINARY_DIR}/bfbs/ovt_model.bfbs\""
                                "OVT_CONTAINER_BFBS_PATH=\"${CMAKE_CURRENT_BINARY_DIR}/bfbs/ovt_container.bfbs\"")
ovt_set_license(test_container_schema "LGPL-2.1-or-later")
ovt_catch_discover_tests(test_container_schema)

# ---- WI-0.082: test_metrics_schema. A MetricsReport round trip through the generated C++ code of
# ovt_metrics.fbs (which includes ovt_model.fbs), linked like test_model_schema.

# WI-3.323 (#1394): evolution/ovt_metrics_pre1394.fbs is the frozen pre-#1394 metrics schema in namespace
# ovt.fb.pre1394 (it includes the real ovt_model.fbs). Only its C++ header is generated, into this test's build
# directory, so that test_metrics_schema can read a report written before FrameScore.ref_frame and
# MetricsResult.sequence existed, and read today's buffers with that older schema.
set(_ovt_pre1394_gen "${CMAKE_CURRENT_BINARY_DIR}/evolution")
add_custom_command(
  OUTPUT "${_ovt_pre1394_gen}/ovt_metrics_pre1394_generated.h"
  COMMAND
    "${OVT_FLATC_EXECUTABLE}" --cpp --gen-object-api --gen-compare --reflect-names --gen-name-strings --scoped-enums -I
    "${_ovt_schema_dir}" -o "${_ovt_pre1394_gen}" "${CMAKE_CURRENT_SOURCE_DIR}/evolution/ovt_metrics_pre1394.fbs"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/evolution/ovt_metrics_pre1394.fbs" "${_ovt_schema_dir}/ovt_model.fbs"
  COMMENT "flatc: ovt_metrics_pre1394.fbs -> C++ (test_metrics_schema)"
  VERBATIM)
add_custom_target(test_metrics_schema_pre1394 DEPENDS "${_ovt_pre1394_gen}/ovt_metrics_pre1394_generated.h")

add_executable(test_metrics_schema test_metrics_schema.cpp)
add_dependencies(test_metrics_schema test_metrics_schema_pre1394)
target_link_libraries(test_metrics_schema PRIVATE ovt_schemas ovt::flags ${flatbuffers_TARGET} ${Catch2_TARGET})
# SYSTEM, like ovt_schemas: flatc output is not ours to warn about.
target_include_directories(test_metrics_schema SYSTEM PRIVATE "${_ovt_pre1394_gen}")
ovt_set_license(test_metrics_schema "LGPL-2.1-or-later")
ovt_catch_discover_tests(test_metrics_schema)

# ---- WI-0.094: schema evolution (chapter 06 §6.1 P7). evolution/ovt_model_v1_plus.fbs is the real model schema
# in namespace ovt.fb.evo plus one appended field in FrameAnalysis, Block and CellGrid and one appended PredKind
# value, generated by make_v1_plus.cmake. Only its C++ header is generated, into this test's build
# directory: it is not part of ovt_schemas, the Python/Kotlin packages or the embedded .bfbs.

set(_ovt_evo_dir "${CMAKE_CURRENT_SOURCE_DIR}/evolution")
set(_ovt_evo_gen "${CMAKE_CURRENT_BINARY_DIR}/evolution")
add_custom_command(
  OUTPUT "${_ovt_evo_gen}/ovt_model_v1_plus_generated.h"
  COMMAND "${OVT_FLATC_EXECUTABLE}" --cpp --gen-object-api --gen-compare --reflect-names --gen-name-strings
          --scoped-enums -o "${_ovt_evo_gen}" "${_ovt_evo_dir}/ovt_model_v1_plus.fbs"
  DEPENDS "${_ovt_evo_dir}/ovt_model_v1_plus.fbs"
  COMMENT "flatc: ovt_model_v1_plus.fbs -> C++ (test_evolution)"
  VERBATIM)
add_custom_target(test_evolution_schema DEPENDS "${_ovt_evo_gen}/ovt_model_v1_plus_generated.h")

add_executable(test_evolution test_evolution.cpp)
add_dependencies(test_evolution test_evolution_schema)
# The validator (acceptance test 3) lives in the module objects; ovt_core exports only the C API.
target_link_libraries(test_evolution PRIVATE "$<BUILD_INTERFACE:ovt_core_objects>" ovt_schemas ovt::flags
                                             ${flatbuffers_TARGET} ${Catch2_TARGET})
# SYSTEM, like ovt_schemas: flatc output is not ours to warn about.
target_include_directories(test_evolution SYSTEM PRIVATE "${_ovt_evo_gen}")
target_compile_definitions(test_evolution PRIVATE "OVT_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/golden\"")
ovt_set_license(test_evolution "LGPL-2.1-or-later")
ovt_catch_discover_tests(test_evolution EXTRA_LABELS golden)

# The committed v1_plus copy must follow core/schema/ovt_model.fbs: regenerate it after every schema change.
add_test(NAME schema_evolution_v1_plus_up_to_date
         COMMAND "${CMAKE_COMMAND}" -D "IN=${PROJECT_SOURCE_DIR}/core/schema/ovt_model.fbs" -D
                 "CHECK=${_ovt_evo_dir}/ovt_model_v1_plus.fbs" -P "${CMAKE_CURRENT_SOURCE_DIR}/make_v1_plus.cmake")
set_tests_properties(schema_evolution_v1_plus_up_to_date PROPERTIES LABELS "fast;unit;schema")
