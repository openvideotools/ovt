# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The dummy metric plugin of WI-3.300 (libovt_metric_example, acceptance test 3) and the broken variants the
# registry tests load: the same source with other knobs (example_plugin.cpp), each in its own directory.
# ovt_add_example_metric(<target> DIR <subdir> ID <file id> [DEFINES <defs>...]) builds
# ${OVT_EXAMPLE_METRIC_ROOT}/<subdir>/libovt_metric_<file id>. WI-3.318 adds the real example plugin under
# plugins/ with its developer guide; this one stays a test fixture.

set(OVT_EXAMPLE_METRIC_ROOT "${CMAKE_CURRENT_BINARY_DIR}" CACHE INTERNAL
                                                                "Root of the example metric plugin directories")

function(ovt_add_example_metric target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "DIR;ID" "DEFINES")
  add_library(${target} MODULE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/example_plugin.cpp")
  # A plugin links no part of libovt-core (chapter 0 §0.6.3): ABI header and generated FlatBuffers headers only.
  target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
  target_link_libraries(${target} PRIVATE ovt_schemas ovt::flags)
  target_compile_definitions(${target} PRIVATE ${arg_DEFINES})
  set_target_properties(
    ${target}
    PROPERTIES PREFIX "lib"
               OUTPUT_NAME "ovt_metric_${arg_ID}"
               SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
               LIBRARY_OUTPUT_DIRECTORY "${OVT_EXAMPLE_METRIC_ROOT}/${arg_DIR}"
               C_VISIBILITY_PRESET hidden
               CXX_VISIBILITY_PRESET hidden
               VISIBILITY_INLINES_HIDDEN ON)
  ovt_set_license(${target} "LGPL-2.1-or-later")
  set_property(GLOBAL APPEND PROPERTY OVT_EXAMPLE_METRIC_TARGETS ${target})
endfunction()

# Acceptance test 3: the working plugin. The rest are the rejection cases of the registry tests.
ovt_add_example_metric(ovt_metric_example DIR example ID example)
ovt_add_example_metric(ovt_metric_example_dup DIR example_dup ID example)
ovt_add_example_metric(ovt_metric_example_abi2 DIR bad_abi ID abi2 DEFINES "OVT_EXAMPLE_ID=\"abi2\""
                       OVT_EXAMPLE_ABI_VERSION=2)
ovt_add_example_metric(ovt_metric_example_wrong_id DIR bad_id ID wrongid DEFINES "OVT_EXAMPLE_ID=\"other\"")
ovt_add_example_metric(ovt_metric_example_small DIR bad_size ID small DEFINES "OVT_EXAMPLE_ID=\"small\""
                       OVT_EXAMPLE_API_SIZE=16)
ovt_add_example_metric(ovt_metric_example_null DIR bad_null ID nullscore DEFINES "OVT_EXAMPLE_ID=\"nullscore\""
                       OVT_EXAMPLE_NULL_SCORE)
ovt_add_example_metric(ovt_metric_example_bad_desc DIR bad_desc ID baddesc DEFINES "OVT_EXAMPLE_ID=\"baddesc\""
                       OVT_EXAMPLE_BAD_DESCRIPTOR)
ovt_add_example_metric(ovt_metric_example_both DIR bad_both ID both DEFINES "OVT_EXAMPLE_ID=\"both\""
                       OVT_EXAMPLE_BOTH_ENTRY_POINTS)
ovt_add_example_metric(ovt_metric_example_bad_utf8 DIR bad_utf8 ID badutf8 DEFINES "OVT_EXAMPLE_ID=\"badutf8\""
                       OVT_EXAMPLE_BAD_UTF8)

# ---- WI-3.318: the real example plugin, plugins/ovt-metric-example, built OUT OF TREE ------------------------------
# The plugin is a stand-alone CMake project (it must build with nothing but metric_v1.h). This custom target
# configures and builds it the way a third-party author would, with the include directory of this tree, into
# ${OVT_METRIC_EXAMPLE_DIR}/libovt_metric_msad.<ext>. The tests that use it depend on the target and load the directory
# exactly like a user plugin directory: ovt_tests_metrics (registry, scores, FFmpeg golden) and ovt_tests_cli_plugins
# (`ovt plugins --metrics`).
set(OVT_METRIC_EXAMPLE_DIR "${CMAKE_CURRENT_BINARY_DIR}/msad" CACHE INTERNAL "Directory holding libovt_metric_msad")
set(_ovt_msad_build "${CMAKE_CURRENT_BINARY_DIR}/msad-build")
set(_ovt_msad_args
    -G "${CMAKE_GENERATOR}" -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE} -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_LIBRARY_OUTPUT_DIRECTORY=${OVT_METRIC_EXAMPLE_DIR} -DOVT_INCLUDE_DIR=${PROJECT_SOURCE_DIR}/core/include
    -DOVT_EXAMPLE_WERROR=ON)
# A multi-config generator (Xcode, Visual Studio) appends the configuration to the output directory unless every
# per-config variable names it.
if(CMAKE_CONFIGURATION_TYPES)
  foreach(_cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    list(APPEND _ovt_msad_args "-DCMAKE_LIBRARY_OUTPUT_DIRECTORY_${_cfg}=${OVT_METRIC_EXAMPLE_DIR}")
  endforeach()
endif()
if(CMAKE_OSX_ARCHITECTURES)
  list(APPEND _ovt_msad_args "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES}")
endif()
if(CMAKE_OSX_DEPLOYMENT_TARGET)
  list(APPEND _ovt_msad_args "-DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()
# Configured once, when this tree is configured (the plugin's sources are not generated); the target only builds.
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${PROJECT_SOURCE_DIR}/plugins/ovt-metric-example" -B "${_ovt_msad_build}"
                        ${_ovt_msad_args} RESULT_VARIABLE _ovt_msad_rc OUTPUT_QUIET)
if(NOT _ovt_msad_rc EQUAL 0)
  message(FATAL_ERROR "configuring plugins/ovt-metric-example out of tree failed (${_ovt_msad_rc})")
endif()
add_custom_target(
  ovt_metric_example_out_of_tree ALL
  COMMAND "${CMAKE_COMMAND}" --build "${_ovt_msad_build}" --config $<CONFIG>
  BYPRODUCTS "${OVT_METRIC_EXAMPLE_DIR}/libovt_metric_msad${CMAKE_SHARED_LIBRARY_SUFFIX}"
  COMMENT "Building plugins/ovt-metric-example out of tree"
  VERBATIM)
unset(_ovt_msad_args)
unset(_ovt_msad_build)
unset(_ovt_msad_rc)
