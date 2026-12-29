# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Unit tests of the analysis module (chapter 7 §7.5; WI-2.150 plugin registry; WI-2.151 Session; WI-4.106 verify
# mode). They link the module objects directly because ovt_core exports only the C API, and never ovt::core as
# well (#62 rule 2).

add_subdirectory(mock_plugin)

add_executable(
  ovt_tests_analysis
  test_analysis_plugin_registry.cpp test_analysis_session.cpp test_analysis_verify_mode.cpp
  test_analysis_verify_report_json.cpp abi_header_c_first.c abi_header_c_second.c playback_abi_header_c.c)
target_include_directories(ovt_tests_analysis PRIVATE "${PROJECT_SOURCE_DIR}/core/src/analysis"
                                                      "${PROJECT_SOURCE_DIR}/core/src/decode")
target_link_libraries(ovt_tests_analysis PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_analysis PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\"")
get_property(_ovt_mock_plugins GLOBAL PROPERTY OVT_MOCK_PLUGIN_TARGETS)
add_dependencies(ovt_tests_analysis ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis)
# #211: the two copies of ovt_status/ovt_Buffer (ovt/status.h, ovt/abi/analysis_decoder_v1.h) stay identical.
set(_ovt_inc "${PROJECT_SOURCE_DIR}/core/include/ovt")
add_test(NAME analysis_status_copies_match
         COMMAND ${CMAKE_COMMAND} -Dstatus=${_ovt_inc}/status.h -Dabi=${_ovt_inc}/abi/analysis_decoder_v1.h -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/check_status_copies.cmake")
set_tests_properties(analysis_status_copies_match PROPERTIES LABELS "fast;unit;analysis")
# WI-2.171: ovt/abi/playback_decoder_v1.h repeats ovt_status/ovt_Buffer and ovt_ColorDescription the same way.
set(_ovt_copies "${PROJECT_SOURCE_DIR}/core/tests/metrics/check_header_copies.cmake")
add_test(NAME playback_abi_status_copies_match
         COMMAND ${CMAKE_COMMAND} -Da=${_ovt_inc}/status.h -Db=${_ovt_inc}/abi/playback_decoder_v1.h
                 -Dguard=OVT_STATUS_TYPES_DEFINED -P "${_ovt_copies}")
add_test(NAME playback_abi_color_copies_match
         COMMAND ${CMAKE_COMMAND} -Da=${_ovt_inc}/color.h -Db=${_ovt_inc}/abi/playback_decoder_v1.h
                 -Dguard=OVT_COLOR_DESCRIPTION_DEFINED -P "${_ovt_copies}")
set_tests_properties(playback_abi_status_copies_match playback_abi_color_copies_match PROPERTIES LABELS
                                                                                                 "fast;unit;analysis")
unset(_ovt_copies)

# WI-2.151b: ovt/analysis.h over a real stream and the plane-emitting mock found through $OVT_PLUGIN_PATH; its own
# executable because the process plugin registry scans once.
add_executable(ovt_tests_analysis_api test_analysis_api.cpp)
target_include_directories(ovt_tests_analysis_api PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_tests_analysis_api PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_analysis_api
  PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
          "OVT_INDEX_BUILDER_SEEDS=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\""
          "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_api ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_api "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_api)
# WI-2.521d: the ovt_verify_* handle over two plane-emitting mocks (own executable: the registry scans $OVT_PLUGIN_PATH
# once, and this one needs the "planes" and "planes2" directories together).
add_executable(ovt_tests_analysis_verify_api test_analysis_verify_api.cpp)
target_include_directories(ovt_tests_analysis_verify_api PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_tests_analysis_verify_api PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_analysis_verify_api
  PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
          "OVT_INDEX_BUILDER_SEEDS=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\""
          "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_verify_api ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_verify_api "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_verify_api)
# WI-4.215 step 4: the codec_private bytes create() receives for container-backed streams (own executable: the process
# plugin registry scans $OVT_PLUGIN_PATH once, and this one needs the H.264, H.265 and AV1 plane mocks).
add_executable(ovt_tests_analysis_codec_private test_codec_private_create.cpp)
target_include_directories(ovt_tests_analysis_codec_private PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_tests_analysis_codec_private PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(
  ovt_tests_analysis_codec_private
  PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\"" "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\""
          "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_codec_private ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_codec_private "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_codec_private)
# The public header compiles as C11 (chapter 12 §12.3.1 rule 1).
add_library(ovt_tests_analysis_c_api OBJECT c_api_analysis_compile.c)
target_link_libraries(ovt_tests_analysis_c_api PRIVATE ovt::flags)
target_include_directories(ovt_tests_analysis_c_api PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
set_target_properties(ovt_tests_analysis_c_api PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
ovt_set_license(ovt_tests_analysis_c_api "LGPL-2.1-or-later")
add_dependencies(ovt_tests_analysis_api ovt_tests_analysis_c_api)

# WI-2.153: the plugin conformance harness (chapter 7 §7.8), parameterised through the environment (see
# plugin_conformance.cpp). Each registered run is one plugin over its streams in its own process, because the plugin
# registry scans $OVT_PLUGIN_PATH once. A product plugin WI registers its own run with ovt_add_plugin_conformance().
add_executable(ovt_tests_plugin_conformance plugin_conformance.cpp)
target_include_directories(ovt_tests_plugin_conformance PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_tests_plugin_conformance PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
add_dependencies(ovt_tests_plugin_conformance ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_plugin_conformance "LGPL-2.1-or-later")

find_package(Python3 3.11 COMPONENTS Interpreter QUIET)

# ovt_add_plugin_conformance(<name> [STRICT_FRAMEINFO] PLUGIN_DIR <dir> [PLUGIN <id>] STREAMS <entry>... [CORRUPT_COUNT <n>]
#                            [LABELS <label>...])
# <entry> is "path|skip_bytes|format|codec" (plugin_conformance.cpp). With CORRUPT_COUNT the first stream is
# damaged <n> times by tools/corrupt_stream.py in a fixture and every variant is analysed (acceptance test 2).
function(ovt_add_plugin_conformance name)
  cmake_parse_arguments(arg "STRICT_FRAMEINFO" "PLUGIN_DIR;PLUGIN;CORRUPT_COUNT" "STREAMS;LABELS" ${ARGN})
  list(JOIN arg_STREAMS ";" _streams)
  set(_env "OVT_CONFORMANCE_PLUGIN_DIR=${arg_PLUGIN_DIR}" "OVT_CONFORMANCE_PLUGIN=${arg_PLUGIN}"
           "OVT_CONFORMANCE_STREAMS=${_streams}")
  if(arg_STRICT_FRAMEINFO)
    list(APPEND _env "OVT_CONFORMANCE_STRICT_FRAMEINFO=1")
  endif()
  add_test(NAME conformance_${name} COMMAND ovt_tests_plugin_conformance "~[corrupt]")
  set_tests_properties(conformance_${name} PROPERTIES LABELS "fast;analysis;${arg_LABELS}" ENVIRONMENT "${_env}")
  if(arg_CORRUPT_COUNT AND Python3_Interpreter_FOUND)
    list(GET arg_STREAMS 0 _first)
    string(REPLACE "|" ";" _parts "${_first}")
    list(GET _parts 0 _path)
    list(LENGTH _parts _n)
    set(_skip 0)
    set(_format "")
    set(_codec "")
    if(_n GREATER 1)
      list(GET _parts 1 _skip)
    endif()
    if(_n GREATER 2)
      list(GET _parts 2 _format)
    endif()
    if(_n GREATER 3)
      list(GET _parts 3 _codec)
    endif()
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/corrupt_${name}")
    add_test(NAME conformance_${name}_corrupt_gen
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tools/corrupt_stream.py" --count
                     ${arg_CORRUPT_COUNT} --drop-head ${_skip} --keep-head 8 "${_path}" "${_dir}")
    set_tests_properties(conformance_${name}_corrupt_gen PROPERTIES LABELS "fast;analysis;${arg_LABELS}" FIXTURES_SETUP
                                                                    conformance_${name}_variants)
    add_test(NAME conformance_${name}_corrupt COMMAND ovt_tests_plugin_conformance "[corrupt]")
    set_tests_properties(
      conformance_${name}_corrupt
      PROPERTIES
        LABELS
        "fast;analysis;${arg_LABELS}"
        FIXTURES_REQUIRED
        conformance_${name}_variants
        ENVIRONMENT
        "${_env};OVT_CONFORMANCE_CORRUPT_DIRS=${_dir}|0|${_format}|${_codec};OVT_CONFORMANCE_CORRUPT_COUNT=${arg_CORRUPT_COUNT}"
    )
  endif()
endfunction()

set(_ovt_seeds "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
ovt_add_plugin_conformance(
  mock_h264
  PLUGIN_DIR
  "${OVT_MOCK_PLUGIN_ROOT}/planes"
  PLUGIN
  mockplanes
  STREAMS
  "${_ovt_seeds}/seed_s_h264_baseline.bin|1|annexb|h264"
  "${_ovt_seeds}/seed_2_h264_bframes.bin|1|annexb|h264"
  "${_ovt_seeds}/seed_s_h264_high_bpyramid.bin|1|annexb|h264"
  "${_ovt_seeds}/seed_s_h264_cavlc_open_gop.bin|1|annexb|h264"
  "${_ovt_seeds}/seed_s_h264_mbaff.bin|1|annexb|h264"
  CORRUPT_COUNT
  1000)

# #1823: a plugin that emits partitions with unit_index and file_span unset; the host's A6 fill makes V-017 hold on
# the delivered records of a multi-unit (SEI + slice) stream.
ovt_add_plugin_conformance(
  mock_h264_partitions PLUGIN_DIR "${OVT_MOCK_PLUGIN_ROOT}/partitions" PLUGIN mockparts STREAMS
  "${_ovt_seeds}/seed_s_h264_baseline.bin|1|annexb|h264" "${_ovt_seeds}/seed_s_h264_mbaff.bin|1|annexb|h264")

# WI-2.152: the FrameCache adapter (chapter 7 §7.5.5) over a temporary disk cache, and the Session served from it.
add_executable(ovt_tests_analysis_cache test_analysis_cache.cpp)
target_include_directories(ovt_tests_analysis_cache PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                            "${PROJECT_SOURCE_DIR}/core/tests")
target_link_libraries(ovt_tests_analysis_cache PRIVATE ovt_core_objects ovt::flags ${flatbuffers_TARGET}
                                                       ${Catch2_TARGET})
target_compile_definitions(ovt_tests_analysis_cache PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
                                                            "OVT_TEST_BINARY_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\"")
add_dependencies(ovt_tests_analysis_cache ${_ovt_mock_plugins})
ovt_set_license(ovt_tests_analysis_cache "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_tests_analysis_cache)
