# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The ovt command-line tool (chapter 12 §12.1, WI-1.500).
#   ovt_cli_shared       the internal GPL-3.0 static library `ovt` and Studio both link (WI-2.492b, #1936): the §12.1.5
#                        selector and the extract unit picking. Built whenever the CLI or the app is built.
#   ovt_cli_lib          the front-end: CLI11 tree, global options, exit codes, output writers
#   ovt_gen_completions  build-time generator: walks the CLI11 tree and writes ovt.{bash,zsh,fish} plus
#                        completions_data.cpp into ${OVT_GENERATED_DIR}/completions (chapter 13 §13.2.3)
#   ovt_cli              the executable (output name ${OVT_CLI_NAME}); embeds the generated scripts

# Headers internal (no install); the includes are `shared/<name>.h` under cli/src, as the CLI's own are. Only the
# generated schema headers and the FlatBuffers runtime of ovt_schemas, so an OVT_BUILD_CLI=OFF build (Android
# included) looks up nothing else of cli/.
add_library(ovt_cli_shared STATIC src/shared/selector.cpp src/shared/extract_pick.cpp)
target_include_directories(ovt_cli_shared PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(ovt_cli_shared PUBLIC "$<BUILD_INTERFACE:ovt_schemas>" PRIVATE ovt::flags)
ovt_set_license(ovt_cli_shared "GPL-3.0-or-later")

if(NOT OVT_BUILD_CLI)
  return() # the app links only ovt_cli_shared
endif()

# Imported targets are directory-scoped, so the core's dependencies are looked up again here.
ovt_find_package(fmt SPDX "MIT" TARGETS fmt::fmt)
ovt_find_package(flatbuffers SPDX "Apache-2.0" TARGETS flatbuffers::flatbuffers NAMES FlatBuffers)
ovt_find_package(CLI11 SPDX "BSD-3-Clause" TARGETS CLI11::CLI11 HEADER_ONLY)
ovt_find_package(nlohmann_json SPDX "MIT" TARGETS nlohmann_json::nlohmann_json HEADER_ONLY)
# `ovt doctor` (WI-4.544) reports the CPU targets Highway detected.
ovt_find_package(hwy SPDX "Apache-2.0" TARGETS hwy::hwy)
# `ovt cache import` reads .fa.zst records (WI-1.509). Same target choice as the core: PIC static with vcpkg.
if(OVT_USE_VCPKG)
  set(_ovt_zstd_targets zstd::libzstd_static zstd::libzstd)
else()
  set(_ovt_zstd_targets zstd::libzstd zstd::libzstd_shared zstd::libzstd_static)
endif()
ovt_find_package(zstd SPDX "BSD-3-Clause OR GPL-2.0-only" TARGETS ${_ovt_zstd_targets})
unset(_ovt_zstd_targets)

# `ovt probe` (WI-1.503) compiles two self-contained core sources: the CNT-* registry of --list-diagnostics (until
# ovt_container_list_diagnostics returns the DiagnosticRegistry table, #772, #829) and the hex layout of --bytes.
# `ovt index` (WI-1.505) compiles the §6.2.8 source-hash recipe to find its cache entry before it indexes; `ovt dump`
# (WI-1.507) the RFC 1321 MD5 of picture_hash.cpp and the Y4M header / plane-bytes builder of y4m_header.cpp that
# ovt_picture_export_plane() uses too (WI-2.488b, #1238); `ovt hdr` (WI-3.532) the H.273 code-point names of
# h273_names.cpp for its text output; `ovt analyze` (WI-2.521b) the chapter 06 YUView CSV and aom-inspect writers
# (#1288, #1289). They read no core state; the shared library keeps its own hidden copies.
add_library(
  ovt_cli_lib STATIC
  src/app.cpp
  src/input_open.cpp
  src/input_spool.cpp
  src/cmd/analyze.cpp
  src/cmd/analyze_input.cpp
  src/cmd/cache.cpp
  src/cmd/doctor.cpp
  src/cmd/dump.cpp
  src/cmd/dump_diff.cpp
  src/cmd/extract.cpp
  src/cmd/frames.cpp
  src/cmd/hdr.cpp
  src/cmd/index.cpp
  src/cmd/info.cpp
  src/cmd/plugins.cpp
  src/cmd/probe.cpp
  src/cmd/record_io_c.cpp
  src/cmd/stats.cpp
  src/cmd/syntax.cpp
  src/syntax_filter.cpp
  src/output/cell_csv.cpp
  src/output/json_writer.cpp
  src/output/fb_json.cpp
  src/output/fb_writer.cpp
  src/output/framemd5.cpp
  src/output/planes_dir.cpp
  src/output/png_writer.cpp
  src/output/csv_writer.cpp
  src/output/text_writer.cpp
  src/output/tree_flatten.cpp
  "${PROJECT_SOURCE_DIR}/core/src/container/diagnostics.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/container/hex_format.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/decode/hw_probe.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/decode/picture_hash.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/index/source_hash.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/io/y4m_header.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/model/aom_inspect_json.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/model/key_rotation.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/model/yuview_csv.cpp"
  "${PROJECT_SOURCE_DIR}/core/src/syntax/common/h273_names.cpp"
  # `ovt stats` (WI-2.524b): the statistics aggregator and CSV writer the Studio Statistics panel also compiles in.
  "${PROJECT_SOURCE_DIR}/core/src/analysis/stats_csv.cpp")
target_include_directories(ovt_cli_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src" "${OVT_GENERATED_DIR}"
                           PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
target_link_libraries(ovt_cli_lib PUBLIC ovt_cli_shared ovt::core ${CLI11_TARGET} ${fmt_TARGET} ${flatbuffers_TARGET}
                      PRIVATE ovt::flags ovt_schemas ${nlohmann_json_TARGET} ${zstd_TARGET} ${hwy_TARGET})
# aom_inspect_json.cpp writes the product version into "configString", as libovt_core's own copy does.
target_compile_definitions(ovt_cli_lib PRIVATE "OVT_VERSION_STRING_VALUE=\"${PROJECT_VERSION}${OVT_VERSION_SUFFIX}\"")

# `ovt doctor` probes the GPU and display through ovt_render_probe_json() of libovt-render (chapter 12 §12.2.16) and
# `ovt dump --png`/`--png16` render through its offscreen VideoSurface (§12.2.6, WI-1.507c, #1223). Default ON on
# desktop when the render library is built, OFF on Android; without it `doctor` reports the probe as unavailable and
# `dump --png` exits 4 (CLI-0012).
if(ANDROID)
  set(_ovt_cli_render_probe_default OFF)
else()
  set(_ovt_cli_render_probe_default ON)
endif()
option(OVT_CLI_WITH_RENDER_PROBE "Link ovt_render into the CLI for the `ovt doctor` GPU probe and `ovt dump --png`"
       ${_ovt_cli_render_probe_default})
if(OVT_CLI_WITH_RENDER_PROBE AND TARGET ovt_render)
  target_link_libraries(ovt_cli_lib PRIVATE ovt::render)
  target_compile_definitions(ovt_cli_lib PRIVATE OVT_CLI_WITH_RENDER_PROBE=1)
elseif(OVT_CLI_WITH_RENDER_PROBE)
  message(
    STATUS
      "OVT_CLI_WITH_RENDER_PROBE: OVT_BUILD_RENDER is off, `ovt doctor` skips the GPU probe and `ovt dump --png` is unavailable"
  )
endif()
target_compile_definitions(ovt_cli_lib PUBLIC "OVT_CLI_NAME_VALUE=\"${OVT_CLI_NAME}\""
                           PRIVATE "OVT_CLI_VERSION_VALUE=\"${PROJECT_VERSION}${OVT_VERSION_SUFFIX}\"")
add_dependencies(ovt_cli_lib ovt_version_header)
ovt_set_license(ovt_cli_lib "GPL-3.0-or-later")

# ---- Completion scripts (§12.2.15) ------------------------------------------------------------------------
set(_ovt_completions_dir "${OVT_GENERATED_DIR}/completions")
set(_ovt_completions_outputs
    "${_ovt_completions_dir}/${OVT_CLI_NAME}.bash" "${_ovt_completions_dir}/${OVT_CLI_NAME}.zsh"
    "${_ovt_completions_dir}/${OVT_CLI_NAME}.fish" "${_ovt_completions_dir}/completions_data.cpp")
set(OVT_HOST_GEN_COMPLETIONS "" CACHE FILEPATH "Host-built ovt_gen_completions for cross builds without an emulator")
if(OVT_HOST_GEN_COMPLETIONS)
  set(_ovt_gen "${OVT_HOST_GEN_COMPLETIONS}")
elseif(CMAKE_CROSSCOMPILING AND NOT CMAKE_CROSSCOMPILING_EMULATOR)
  set(_ovt_gen "")
else()
  add_executable(ovt_gen_completions tools/gen_completions.cpp)
  target_link_libraries(ovt_gen_completions PRIVATE ovt_cli_lib ovt::flags)
  ovt_set_license(ovt_gen_completions "GPL-3.0-or-later")
  set(_ovt_gen ovt_gen_completions) # add_custom_command runs it through CMAKE_CROSSCOMPILING_EMULATOR if set
endif()
if(_ovt_gen)
  add_custom_command(
    OUTPUT ${_ovt_completions_outputs}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ovt_completions_dir}"
    COMMAND ${_ovt_gen} "${_ovt_completions_dir}" "${OVT_CLI_NAME}"
    DEPENDS ${_ovt_gen}
    COMMENT "Generating ${OVT_CLI_NAME} shell completion scripts"
    VERBATIM)
else()
  # Cross build without a way to run the generator: `ovt completion` prints an empty script.
  message(WARNING "Cross build: pass -DOVT_HOST_GEN_COMPLETIONS=<host ovt_gen_completions> to embed completions")
  file(
    WRITE "${_ovt_completions_dir}/completions_data.cpp"
    "#include \"completions.h\"\novt::cli::CompletionScripts ovt::cli::embedded_completions() noexcept { return {}; }\n"
  )
  set(_ovt_completions_outputs "${_ovt_completions_dir}/completions_data.cpp")
endif()
add_library(ovt_cli_completions OBJECT "${_ovt_completions_dir}/completions_data.cpp")
target_link_libraries(ovt_cli_completions PRIVATE ovt_cli_lib ovt::flags)
add_custom_target(ovt_completions DEPENDS ${_ovt_completions_outputs})

# ---- The executable -----------------------------------------------------------------------------------------
add_executable(ovt_cli src/main.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
target_link_libraries(ovt_cli PRIVATE ovt_cli_lib ovt::flags)
set_target_properties(ovt_cli PROPERTIES OUTPUT_NAME "${OVT_CLI_NAME}")
ovt_set_license(ovt_cli "GPL-3.0-or-later")

if(OVT_BUILD_TESTS)
  ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)
  # #1716: ovt_tests_cli renders through libovt-render and `ovt doctor` probes the GPU, so both load lavapipe; in the
  # clang 16 ASan build they preload Mesa's libLLVM (render/tests/lsan_dtls_preload.cmake).
  set(cli_lavapipe_env "")
  if(COMMAND ovt_lsan_dtls_preload)
    ovt_lsan_dtls_preload(cli_lavapipe_env)
  endif()
  add_executable(
    ovt_tests_cli
    tests/test_globals.cpp
    tests/test_input_spool.cpp
    tests/test_raw_input.cpp
    tests/test_writers.cpp
    tests/test_cache_cmd.cpp
    tests/test_info.cpp
    tests/test_probe.cpp
    tests/test_syntax.cpp
    tests/test_index.cpp
    tests/test_dump.cpp
    tests/test_dump_diff.cpp
    tests/test_dump_views.cpp
    tests/test_extract.cpp
    tests/test_frames.cpp
    tests/test_hdr.cpp
    $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli PRIVATE ovt_cli_lib ovt::flags ovt_schemas ovt_test_support
                                              ${nlohmann_json_TARGET} ${zstd_TARGET} ${Catch2_TARGET})
  if(OVT_CLI_WITH_RENDER_PROBE AND TARGET ovt_render)
    # WI-1.507c AT2 renders the reference PNG itself through libovt-render's offscreen surface.
    target_link_libraries(ovt_tests_cli PRIVATE ovt::render)
    target_compile_definitions(ovt_tests_cli PRIVATE OVT_CLI_WITH_RENDER_PROBE=1)
  endif()
  target_include_directories(ovt_tests_cli PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
  target_compile_definitions(
    ovt_tests_cli
    PRIVATE "OVT_CLI_TEST_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/golden\""
            "OVT_CLI_TEST_CORE_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/golden\""
            "OVT_CLI_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\""
            "OVT_CLI_TEST_CORE_DATA_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/data\"")
  ovt_set_license(ovt_tests_cli "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli ENVIRONMENT_MODIFICATION ${cli_lavapipe_env})
  # #1476: WI-1.505 acceptance test 1 times five builds against five cache reads and needs a 5x speed-up. Under the
  # parallel ctest of the macOS CI job the machine's load decided the result (4.2x on 12-24, 3.6x on #1728; the cache
  # hit itself happened both times). RUN_SERIAL times it with nothing else running; the ratio and the input are
  # unchanged. The test is added at ctest time by the discovery include above, so its property goes in a second include
  # file that ctest reads after that one (as in core/tests/decode).
  set(_ovt_cli_serial "${CMAKE_CURRENT_BINARY_DIR}/ovt_tests_cli_serial.cmake")
  file(WRITE "${_ovt_cli_serial}"
       "set_tests_properties(\"index AT1: a second run reads the cache (log line `cache hit`) and is faster\"\n"
       "  PROPERTIES RUN_SERIAL TRUE)\n")
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_ovt_cli_serial}")

  # WI-2.520: `ovt plugins` over the mock plugins of core/tests/analysis/mock_plugin and the fake (abi_version 2)
  # plugin of core/tests/plugins; its own executable because the plugin host is a process singleton that keeps every
  # directory it was given.
  add_executable(ovt_tests_cli_plugins tests/test_plugins_cmd.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_plugins PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                      ${nlohmann_json_TARGET})
  target_compile_definitions(
    ovt_tests_cli_plugins
    PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\"" "OVT_FAKE_PLUGIN_DIR=\"${OVT_FAKE_PLUGIN_DIR}\""
            "OVT_METRIC_EXAMPLE_DIR=\"${OVT_METRIC_EXAMPLE_DIR}\"")
  get_property(_ovt_mock_plugins GLOBAL PROPERTY OVT_MOCK_PLUGIN_TARGETS)
  add_dependencies(ovt_tests_cli_plugins ${_ovt_mock_plugins} ovt_plugin_fake ovt_metric_example_out_of_tree)
  ovt_set_license(ovt_tests_cli_plugins "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_plugins)

  # WI-2.521a/b: `ovt analyze` over the mock analysis plugin (own executable: the plugin host is a process singleton)
  # and `--validate` on the stored WI-0.093 fixtures with the goldens of tests/golden/analyze.
  add_executable(ovt_tests_cli_analyze tests/test_analyze.cpp tests/test_analyze_validate.cpp
                                       $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_analyze PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                      ${nlohmann_json_TARGET})
  target_compile_definitions(
    ovt_tests_cli_analyze
    PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
            "OVT_CLI_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\""
            "OVT_CLI_TEST_GOLDEN_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/golden\""
            "OVT_CLI_TEST_CORE_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/golden\"")
  add_dependencies(ovt_tests_cli_analyze ovt_plugin_mock)
  ovt_set_license(ovt_tests_cli_analyze "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_analyze)
  # WI-2.524b: `ovt stats` in-process over the mock plugins (own executable: the plugin host is a process singleton).
  add_executable(ovt_tests_cli_stats tests/test_stats.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_stats PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                    ${nlohmann_json_TARGET})
  target_include_directories(ovt_tests_cli_stats PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
  target_compile_definitions(
    ovt_tests_cli_stats PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
                                "OVT_CLI_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\"")
  add_dependencies(ovt_tests_cli_stats ovt_plugin_mock ovt_plugin_mock_pred)
  ovt_set_license(ovt_tests_cli_stats "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_stats)

  # WI-2.521b acceptance test 1: aom-inspect with ovt-plugin-aom on the AV1 corpus against the libaom `inspect`
  # goldens of tests/golden/av1 (own executable: the plugin host is a process singleton).
  if(TARGET ovt_plugin_aom)
    add_executable(ovt_tests_cli_analyze_aom tests/test_analyze_aom.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
    target_link_libraries(ovt_tests_cli_analyze_aom PRIVATE ovt_cli_lib ovt::flags ovt_test_support ${Catch2_TARGET}
                                                            ${nlohmann_json_TARGET})
    target_include_directories(ovt_tests_cli_analyze_aom PRIVATE "${PROJECT_SOURCE_DIR}/core/tests")
    target_compile_definitions(
      ovt_tests_cli_analyze_aom
      PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\""
              "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\""
              "OVT_AV1_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/av1\""
              "OVT_AOM_INSPECT_NAMES=\"${PROJECT_SOURCE_DIR}/tests/oracles/normalize/aom_inspect_names.json\"")
    add_dependencies(ovt_tests_cli_analyze_aom ovt_plugin_aom)
    ovt_set_license(ovt_tests_cli_analyze_aom "GPL-3.0-or-later")
    ovt_catch_discover_tests(ovt_tests_cli_analyze_aom)

    # WI-2.159b acceptance tests 1 and 2: `dump --order decode` of every decode index (oracle: libaom itself, so the
    # test links libaom.a and the plugin tests' oracle) and, against the plugin built without patch 0003's
    # hidden-frame branch, the §12.2.6 stop. One executable per plugin directory: the plugin host is a process
    # singleton.
    foreach(_variant IN ITEMS "" "_no0003")
      if(NOT TARGET ovt_plugin_aom${_variant})
        continue()
      endif()
      set(_t ovt_tests_cli_dump_aom_hidden${_variant})
      add_executable(${_t} tests/test_dump_aom_hidden.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
      target_link_libraries(${_t} PRIVATE ovt_cli_lib ovt::flags ${Catch2_TARGET} ${nlohmann_json_TARGET})
      target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/core/tests")
      target_compile_definitions(${_t} PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom${_variant}>\""
                                               "OVT_TEST_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
      if(_variant STREQUAL "")
        target_link_libraries(${_t} PRIVATE tp::aom_inspection)
        target_include_directories(${_t} PRIVATE "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-aom/tests")
      else()
        target_compile_definitions(${_t} PRIVATE OVT_AOM_PLUGIN_NO0003=1)
      endif()
      add_dependencies(${_t} ovt_plugin_aom${_variant})
      ovt_set_license(${_t} "GPL-3.0-or-later")
      ovt_catch_discover_tests(${_t})
    endforeach()
  endif()

  # WI-2.521d: `ovt analyze --verify-with` over the two plane-emitting mocks (own executable, same reason).
  add_executable(ovt_tests_cli_analyze_verify tests/test_analyze_verify.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_analyze_verify PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                             ${nlohmann_json_TARGET})
  target_compile_definitions(
    ovt_tests_cli_analyze_verify
    PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
            "OVT_CLI_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\"")
  add_dependencies(ovt_tests_cli_analyze_verify ovt_plugin_mock_planes ovt_plugin_mock_planes2
                   ovt_plugin_mock_hevc_planes)
  ovt_set_license(ovt_tests_cli_analyze_verify "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_analyze_verify)

  # WI-2.521c: `ovt analyze --planes` and `ovt dump --stage` / `--order decode` over the plane-emitting mock plugin
  # (own executable: the plugin host is a process singleton).
  add_executable(ovt_tests_cli_dump_stages tests/test_dump_stages.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_dump_stages PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                          ${nlohmann_json_TARGET})
  target_compile_definitions(
    ovt_tests_cli_dump_stages
    PRIVATE "OVT_MOCK_PLUGIN_ROOT=\"${OVT_MOCK_PLUGIN_ROOT}\""
            "OVT_CLI_TEST_SEEDS_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder\"")
  add_dependencies(ovt_tests_cli_dump_stages ovt_plugin_mock_planes)
  ovt_set_license(ovt_tests_cli_dump_stages "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_dump_stages)

  # WI-4.544: `ovt doctor` in-process (own executable: the plugin host is a process singleton).
  add_executable(ovt_tests_cli_doctor tests/test_doctor.cpp $<TARGET_OBJECTS:ovt_cli_completions>)
  target_link_libraries(ovt_tests_cli_doctor PRIVATE ovt_cli_lib ovt::flags ovt_schemas ${Catch2_TARGET}
                                                     ${nlohmann_json_TARGET})
  # `ovt doctor` re-executes the ovt binary for its GPU probe; the test binary points it at ovt_cli.
  add_dependencies(ovt_tests_cli_doctor ovt_cli)
  target_compile_definitions(
    ovt_tests_cli_doctor PRIVATE "OVT_CLI_TEST_CORE_DATA_DIR=\"${PROJECT_SOURCE_DIR}/core/tests/data\""
                                 "OVT_CLI_TEST_OVT_EXE=\"$<TARGET_FILE:ovt_cli>\"")
  ovt_set_license(ovt_tests_cli_doctor "GPL-3.0-or-later")
  ovt_catch_discover_tests(ovt_tests_cli_doctor ENVIRONMENT_MODIFICATION ${cli_lavapipe_env})

  # The real binary, for the acceptance lines that are about the process (exit status, stream contents).
  add_test(NAME cli_completion_zsh COMMAND ovt_cli completion zsh)
  set_tests_properties(cli_completion_zsh PROPERTIES PASS_REGULAR_EXPRESSION "^#compdef ${OVT_CLI_NAME}\n" LABELS
                                                     "fast;unit;cli")
  add_test(NAME cli_no_args COMMAND "${CMAKE_COMMAND}" -DOVT_EXE=$<TARGET_FILE:ovt_cli> -P
                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_args.cmake")
  set_tests_properties(cli_no_args PROPERTIES LABELS "fast;unit;cli")
  # WI-1.232b acceptance test 2: `ovt probe --demux-check` on a fragmented corpus MP4 exits 0 without CLI-0012. Skips
  # (77) when the corpus file is not in the cache.
  add_test(NAME cli_probe_demux_check COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/probe_demux_check_test.sh"
                                              $<TARGET_FILE:ovt_cli> "${OVT_CORPORA_DIR}")
  set_tests_properties(cli_probe_demux_check PROPERTIES LABELS "fast;cli;needs-corpus" SKIP_RETURN_CODE 77)
  # WI-1.507 acceptance test 1: `ovt dump --md5` on hevc_main10.mp4 equals `ffmpeg -f framemd5`. Skips (77) without the
  # corpus file or an ffmpeg executable (the in-process seeds test covers the same comparison against committed goldens).
  add_test(NAME cli_dump_md5_vs_ffmpeg COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/dump_md5_vs_ffmpeg.sh"
                                               $<TARGET_FILE:ovt_cli> "${OVT_CORPORA_DIR}")
  set_tests_properties(cli_dump_md5_vs_ffmpeg PROPERTIES LABELS "fast;cli;needs-corpus" SKIP_RETURN_CODE 77)
  # WI-1.132 acceptance test 1 (CLI half): `ovt dump --md5` of a synthetic Y4M through the decoder's raw path equals
  # `ffmpeg -f md5` and `-f framemd5`. Skips (77) without an ffmpeg executable; test_dump.cpp checks the same hashes
  # in process against the generating bytes.
  add_test(NAME cli_dump_md5_y4m_vs_ffmpeg COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/dump_md5_y4m_vs_ffmpeg.sh"
                                                   $<TARGET_FILE:ovt_cli>)
  set_tests_properties(cli_dump_md5_y4m_vs_ffmpeg PROPERTIES LABELS "fast;cli" SKIP_RETURN_CODE 77)
  # WI-1.574b: `ovt dump --md5` (text and json) equals the WI-1.574 reference run `ovt_decode_md5_run --list` for every
  # fast `md5` corpus entry, plus the --bitdepth 16 and --no-film-grain cases. Entries not in the cache are skipped.
  find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND AND TARGET ovt_decode_md5_run)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest" RESULT_VARIABLE _ovt_no_pytest OUTPUT_QUIET
                                                                                                      ERROR_QUIET)
    if(_ovt_no_pytest EQUAL 0)
      add_test(NAME cli_dump_md5 COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                                         "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_dump_md5.py")
      set_tests_properties(
        cli_dump_md5
        PROPERTIES
          LABELS
          "fast;cli;needs-corpus"
          ENVIRONMENT
          "OVT_CLI=$<TARGET_FILE:ovt_cli>;OVT_DECODE_MD5_RUN=$<TARGET_FILE:ovt_decode_md5_run>;OVT_CORPORA_DIR_DEFAULT=${OVT_CORPORA_DIR};OVT_TEST_DIAGNOSTICS_DIR=${CMAKE_BINARY_DIR}/test-diagnostics"
      )
    elseif(DEFINED ENV{CI})
      # CI installs tools/requirements-test.txt (setup-ovt), so a missing pytest there is a setup fault that would
      # otherwise pass silently: register a test that fails and says why.
      message(WARNING "pytest not found for ${Python3_EXECUTABLE} in CI: cli_dump_md5 registered as failing")
      add_test(NAME cli_dump_md5 COMMAND "${CMAKE_COMMAND}" -E echo
                                         "cli_dump_md5: pytest is not installed for ${Python3_EXECUTABLE}")
      set_tests_properties(cli_dump_md5 PROPERTIES LABELS "fast;cli;needs-corpus" FAIL_REGULAR_EXPRESSION
                                                   "pytest is not installed")
    else()
      message(STATUS "pytest not found for ${Python3_EXECUTABLE}: cli_dump_md5 not registered")
    endif()
    unset(_ovt_no_pytest)
  endif()
  # WI-1.508 acceptance test 1: the min-CVS chain of `ovt extract --frames` decoded by ffmpeg ends with the target
  # picture of `ovt dump --md5`. Runs over the committed seeds (no corpus); skips (77) without an ffmpeg executable.
  add_test(NAME cli_extract_min_cvs_vs_ffmpeg
           COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract_min_cvs_vs_ffmpeg.sh" $<TARGET_FILE:ovt_cli>
                   "${PROJECT_SOURCE_DIR}/core/tests/fuzz/corpus/index_builder")
  set_tests_properties(cli_extract_min_cvs_vs_ffmpeg PROPERTIES LABELS "fast;cli" SKIP_RETURN_CODE 77)
  # WI-1.505 step 5: `ovt index` on the one-hour 1080p stream, cold and cached (≤ 3 s, ≥ 5× and ≤ 200 ms). Recorded on
  # the reference machine, not gating (label perf, outside the fast lane); skips (77) without the recipe-27 file.
  add_test(NAME cli_index_1h_1080p COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/perf/index_1h_1080p.sh"
                                           $<TARGET_FILE:ovt_cli> "${OVT_CORPORA_DIR}")
  set_tests_properties(cli_index_1h_1080p PROPERTIES LABELS "perf;cli;needs-corpus" SKIP_RETURN_CODE 77)
  # WI-1.510: the CLI golden-test harness and determinism check (one test per case of tests/cases.toml).
  add_subdirectory(tests)
endif()

# ---- JSON Schemas of the -f json output (chapter 12 §12.6, WI-1.501) -----------------------------------
# docs/spec/schemas/<Table>.schema.json and ovt-cli-1.schema.json are generated from core/schema/*.fbs and
# committed. `ovt_json_schema` rewrites them; `ovt_json_schema_check` (and the fast CTest
# cli_json_schema_up_to_date) fails with a diff when an .fbs changed without regenerating.
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND OVT_FLATC_EXECUTABLE)
  set(_ovt_jsonschema_cmd
      "${Python3_EXECUTABLE}"
      -I
      "${PROJECT_SOURCE_DIR}/tools/fbs_to_jsonschema.py"
      --flatc
      "${OVT_FLATC_EXECUTABLE}"
      --schema-dir
      "${PROJECT_SOURCE_DIR}/core/schema"
      --out
      "${PROJECT_SOURCE_DIR}/docs/spec/schemas")
  add_custom_target(ovt_json_schema COMMAND ${_ovt_jsonschema_cmd}
                    COMMENT "Regenerating docs/spec/schemas/*.schema.json from core/schema/*.fbs" VERBATIM)
  add_custom_target(ovt_json_schema_check COMMAND ${_ovt_jsonschema_cmd} --check
                    COMMENT "Checking docs/spec/schemas/*.schema.json against core/schema/*.fbs" VERBATIM)
  if(OVT_BUILD_TESTS)
    add_test(NAME cli_json_schema_up_to_date COMMAND ${_ovt_jsonschema_cmd} --check)
    set_tests_properties(cli_json_schema_up_to_date PROPERTIES LABELS "fast;cli;tools")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest, jsonschema" RESULT_VARIABLE _ovt_no_pytest
                    OUTPUT_QUIET ERROR_QUIET)
    if(_ovt_no_pytest EQUAL 0)
      add_test(NAME cli_schema_validate COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider -rs
                                                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_schema_validate.py"
               WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
      set_tests_properties(
        cli_schema_validate PROPERTIES LABELS "fast;cli;tools" ENVIRONMENT
                                       "OVT_CLI=$<TARGET_FILE:ovt_cli>;OVT_FLATC=${OVT_FLATC_EXECUTABLE}")
    else()
      message(STATUS "pytest or jsonschema not found for ${Python3_EXECUTABLE}: cli_schema_validate not registered "
                     "(pip install -r tools/requirements.txt -r tools/requirements-test.txt)")
    endif()
    unset(_ovt_no_pytest)
  endif()
endif()
