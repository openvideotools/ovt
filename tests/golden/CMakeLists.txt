# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Golden tests of the oracle families (chapter 14 §14.4.0, WI-0.556).
#
#   ovt_add_golden_test(NAME <name> AREA <dir> ID <id> ORACLE <tool> FAMILY <family>
#                       [CORPUS <manifest-id>] [CORPUS_TAG <tag> [CORPUS_MANIFEST <file>]] [GOLDEN <file>] [TOLERANCES <file>] [SLOW] [UPDATABLE] [LABELS <label>...]
#                       CMD <program> [args...])
#
#   Registers the CTest test `golden_<name>`. The test runs ovt_golden_run, which runs CMD with stdout redirected to a
#   scratch file that is unique per NAME (so `ctest -L golden -j8` never collides), checks that the output is a
#   canonical document of FAMILY (syntax-elements, header-struct, block-grid, box-tree, sample-table, scores,
#   nal-list) and compares it with the golden file tests/golden/<AREA>/<ID>.<ORACLE>.json (or GOLDEN) by the tolerant
#   semantics of core/tests/test_support/golden_compare.h: the golden is the oracle and a lower bound of what OVT
#   reports.
#   A mismatch prints the differing JSON paths and a unified diff. OVT_UPDATE_GOLDEN=1 rewrites the golden with OVT's
#   own output, but only for a test registered UPDATABLE (an OVT-side golden) and never when CI is set; for any other
#   test the run is refused, because an oracle golden is the lower bound OVT is measured against.
#
#   CORPUS names a manifest entry (tests/corpora/manifest.json): the argument "@CORPUS@" in CMD is replaced by the
#   verified corpus file, and the test is skipped (exit 77) when it has not been fetched, unless OVT_REQUIRE_CORPORA=1.
#   Labels: golden, the speed label fast (SLOW: slow), needs_corpus when CORPUS is given, plus LABELS.
#   CORPUS_TAG names a corpus subset (for example `fast`, WI-0.040): when it is not fully in $OVT_CORPORA_DIR the test
#   is skipped with `corpus subset '<tag>' missing: run tools/fetch_corpora.py --tags <tag>`, or fails under
#   OVT_REQUIRE_CORPORA=1 (cmake/OvtCorpora.cmake). CORPUS_MANIFEST replaces tests/corpora/manifest.json (tests only).
#   TOLERANCES is a JSON object {"frames[].psnr_y": 0.001, "default": 0} (see CompareOptions).

set(OVT_GOLDEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL "Directory of the golden files (tests/golden)")

add_executable(ovt_golden_run golden_run_main.cpp)
target_link_libraries(ovt_golden_run PRIVATE ovt_test_support ovt::flags ${nlohmann_json_TARGET})
ovt_set_license(ovt_golden_run "LGPL-2.1-or-later")

function(ovt_add_golden_test)
  cmake_parse_arguments(PARSE_ARGV 0 arg "SLOW;UPDATABLE"
                        "NAME;AREA;ID;ORACLE;FAMILY;CORPUS;CORPUS_TAG;CORPUS_MANIFEST;GOLDEN;TOLERANCES" "LABELS;CMD")
  foreach(required NAME FAMILY CMD)
    if(NOT arg_${required})
      message(FATAL_ERROR "ovt_add_golden_test: ${required} is required")
    endif()
  endforeach()
  if(NOT arg_GOLDEN)
    if(NOT arg_AREA OR NOT arg_ORACLE)
      message(FATAL_ERROR "ovt_add_golden_test(${arg_NAME}): give GOLDEN, or AREA and ORACLE (and ID or CORPUS)")
    endif()
    if(NOT arg_ID)
      set(arg_ID "${arg_CORPUS}")
    endif()
    if(NOT arg_ID)
      message(FATAL_ERROR "ovt_add_golden_test(${arg_NAME}): ID or CORPUS is required to name the golden file")
    endif()
    set(arg_GOLDEN "${OVT_GOLDEN_DIR}/${arg_AREA}/${arg_ID}.${arg_ORACLE}.json")
  endif()

  set(options --golden "${arg_GOLDEN}" --family "${arg_FAMILY}" --out
              "${CMAKE_CURRENT_BINARY_DIR}/golden_out/${arg_NAME}.json")
  if(arg_UPDATABLE)
    list(APPEND options --updatable)
  endif()
  if(arg_TOLERANCES)
    list(APPEND options --tolerances "${arg_TOLERANCES}")
  endif()
  if(arg_CORPUS)
    list(APPEND options --corpus "${arg_CORPUS}")
  endif()
  if(arg_CORPUS_TAG)
    if(arg_CORPUS_MANIFEST)
      ovt_corpora_index(corpus_index MANIFEST "${arg_CORPUS_MANIFEST}")
    else()
      ovt_corpora_index(corpus_index)
    endif()
    ovt_corpus_gate_command(
      gated
      TAG
      "${arg_CORPUS_TAG}"
      INDEX
      "${corpus_index}"
      COMMAND
      ovt_golden_run
      ${options}
      --
      ${arg_CMD})
    add_test(NAME golden_${arg_NAME} COMMAND ${gated})
    ovt_corpus_skip_properties(golden_${arg_NAME})
  else()
    add_test(NAME golden_${arg_NAME} COMMAND ovt_golden_run ${options} -- ${arg_CMD})
  endif()

  set(labels golden)
  if(arg_SLOW)
    list(APPEND labels slow)
  else()
    list(APPEND labels fast)
  endif()
  if(arg_CORPUS OR arg_CORPUS_TAG)
    list(APPEND labels needs_corpus)
  endif()
  list(APPEND labels ${arg_LABELS})
  set_tests_properties(golden_${arg_NAME} PROPERTIES LABELS "${labels}" SKIP_RETURN_CODE 77)
endfunction()

# ---- First golden test (WI-0.556 step 4): box-tree of a committed 2 KiB MP4 ----------------------------------
# No container parser exists yet; ovt_golden_box_tree walks the boxes itself and goes through the real
# FlatBuffer -> to_canonical() -> compare chain. The golden comes from an independent Python walker
# (isobmff/gen_min_mp4.py). Not part of the unit-test lane's corpus: it needs no download.
add_executable(ovt_golden_box_tree isobmff/box_tree_main.cpp)
target_link_libraries(ovt_golden_box_tree PRIVATE ovt_test_support ovt_schemas ovt::flags ${flatbuffers_TARGET})
ovt_set_license(ovt_golden_box_tree "LGPL-2.1-or-later")

ovt_add_golden_test(
  NAME
  isobmff_min_structural
  AREA
  isobmff
  ID
  ovt_min_structural
  ORACLE
  pybox
  FAMILY
  box-tree
  CMD
  $<TARGET_FILE:ovt_golden_box_tree>
  "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.mp4")

# The committed fixture and its golden are exactly what the generator writes.
if(Python3_Interpreter_FOUND)
  add_test(NAME golden_isobmff_fixture_up_to_date COMMAND "${Python3_EXECUTABLE}" -I
                                                          "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/gen_min_mp4.py" --check)
  set_tests_properties(golden_isobmff_fixture_up_to_date PROPERTIES LABELS "fast;golden;tools")
endif()

# OVT_UPDATE_GOLDEN=1 must not rewrite an oracle golden: the run is refused (before anything is written).
add_test(
  NAME golden_update_refused_for_oracle_golden
  COMMAND
    ovt_golden_run --golden "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.pybox.json" --family box-tree --out
    "${CMAKE_CURRENT_BINARY_DIR}/golden_out/update_refused.json" -- $<TARGET_FILE:ovt_golden_box_tree>
    "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.mp4")
set_tests_properties(
  golden_update_refused_for_oracle_golden
  PROPERTIES ENVIRONMENT "OVT_UPDATE_GOLDEN=1" PASS_REGULAR_EXPRESSION
             "OVT_UPDATE_GOLDEN=1 refused: .* is an oracle golden" LABELS "fast;golden")

# OVT_UPDATE_GOLDEN=1 is also refused under CI for an UPDATABLE golden (the oracle-golden check does not reach this
# path). The test works on a build-tree copy of the golden, so the source file cannot be touched even if the refusal
# regresses.
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.pybox.json"
               "${CMAKE_CURRENT_BINARY_DIR}/golden_out/update_refused_ci.golden.json" COPYONLY)
add_test(
  NAME golden_update_refused_under_ci
  COMMAND
    ovt_golden_run --golden "${CMAKE_CURRENT_BINARY_DIR}/golden_out/update_refused_ci.golden.json" --family box-tree
    --out "${CMAKE_CURRENT_BINARY_DIR}/golden_out/update_refused_ci.json" --updatable --
    $<TARGET_FILE:ovt_golden_box_tree> "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.mp4")
set_tests_properties(
  golden_update_refused_under_ci PROPERTIES ENVIRONMENT "OVT_UPDATE_GOLDEN=1;CI=1" PASS_REGULAR_EXPRESSION
                                            "refused: CI is set" LABELS "fast;golden")

# ---- Corpus gate (WI-0.040): a missing corpus subset skips, OVT_REQUIRE_CORPORA=1 fails -------------------------
# The fixture manifest has two fetchable entries tagged `fast` and entries that are not fetchable; the cache
# directories are made empty at configure time.
set(_gate_dir "${CMAKE_CURRENT_BINARY_DIR}/corpus_gate")
set(_gate_manifest "${CMAKE_CURRENT_SOURCE_DIR}/corpus_gate/manifest.json")
file(REMOVE_RECURSE "${_gate_dir}")
file(MAKE_DIRECTORY "${_gate_dir}/empty" "${_gate_dir}/complete/gate_a" "${_gate_dir}/complete/gate_b"
     "${_gate_dir}/partial/gate_a")
file(WRITE "${_gate_dir}/complete/gate_a/.ok" "")
file(WRITE "${_gate_dir}/complete/gate_b/.ok" "")
file(WRITE "${_gate_dir}/partial/gate_a/.ok" "")
ovt_corpora_index(_gate_index MANIFEST "${_gate_manifest}")

# Acceptance 2: with nothing fetched the registered golden test is skipped.
ovt_add_golden_test(
  NAME
  corpus_gate_skips
  AREA
  isobmff
  ID
  ovt_min_structural
  ORACLE
  pybox
  FAMILY
  box-tree
  CORPUS_TAG
  fast
  CORPUS_MANIFEST
  "${_gate_manifest}"
  CMD
  $<TARGET_FILE:ovt_golden_box_tree>
  "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.mp4")
set_tests_properties(golden_corpus_gate_skips PROPERTIES ENVIRONMENT
                                                         "OVT_CORPORA_DIR=${_gate_dir}/empty;OVT_REQUIRE_CORPORA=0")

# The same, checked by message and exit code (a skipped test cannot assert its own message).
function(_ovt_gate_test name dir require)
  add_test(NAME corpus_gate_${name} COMMAND ${CMAKE_COMMAND} "-DOVT_CORPUS_INDEX=${_gate_index}" -DOVT_CORPUS_TAG=fast
                                            -P "${PROJECT_SOURCE_DIR}/cmake/OvtCorpusGate.cmake" -- ${ARGN})
  set_tests_properties(
    corpus_gate_${name} PROPERTIES ENVIRONMENT "OVT_CORPORA_DIR=${dir};OVT_REQUIRE_CORPORA=${require}" LABELS
                                   "fast;golden;corpus_gate")
endfunction()
_ovt_gate_test(message_when_empty "${_gate_dir}/empty" 0)
_ovt_gate_test(message_when_partial "${_gate_dir}/partial" 0)
set_tests_properties(
  corpus_gate_message_when_empty corpus_gate_message_when_partial
  PROPERTIES PASS_REGULAR_EXPRESSION "corpus subset 'fast' missing: run tools/fetch_corpora.py --tags fast")
_ovt_gate_test(fails_when_required "${_gate_dir}/empty" 1)
set_tests_properties(corpus_gate_fails_when_required PROPERTIES WILL_FAIL TRUE)
_ovt_gate_test(runs_command_when_complete "${_gate_dir}/complete" 1 ${CMAKE_COMMAND} -E echo gate-ran-the-command)
set_tests_properties(corpus_gate_runs_command_when_complete PROPERTIES PASS_REGULAR_EXPRESSION "gate-ran-the-command")
# A failing wrapped command must fail the gate (a gate that never runs its command would pass vacuously).
_ovt_gate_test(propagates_command_failure "${_gate_dir}/complete" 1 ${CMAKE_COMMAND} -E cat "${_gate_dir}/no_such_file")
set_tests_properties(corpus_gate_propagates_command_failure PROPERTIES WILL_FAIL TRUE)

# A gzip-compressed golden (`<id>.<oracle>.json.gz`, the form of the H.264/HEVC goldens of WI-0.567) is decompressed by
# ovt_golden_run; the fixture is the gzip -9n of the golden above.
ovt_add_golden_test(
  NAME
  isobmff_min_structural_gz
  GOLDEN
  "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.pybox.json.gz"
  FAMILY
  box-tree
  CMD
  $<TARGET_FILE:ovt_golden_box_tree>
  "${CMAKE_CURRENT_SOURCE_DIR}/isobmff/ovt_min_structural.mp4")

# ---- `ovt syntax --trace` against the trace_headers goldens (WI-1.126 step 5, #842) -------------------------------
# `ctest -R syntax_trace_golden`: for every H.264/HEVC trace_headers golden of h26x-index.json whose corpus file is a
# plain Annex B stream, `ovt syntax <in> --trace` is normalised by tools/trace_diff.py into the syntax-elements family,
# cut to the pictures the golden covers, aligned to the golden (--golden: base names, cbs_name_map.json, the ignore list,
# byte arrays echoed; see the tool) and compared with it by ovt_golden_run. No oracle binary is needed. Container
# H.264/HEVC corpora (isobmff, matroska, mp4; WI-1.126c) run `ovt syntax <container> --trace`, whose units come from
# the core container mapping (WI-1.131), and trace_diff.py --container matches them to the golden traced from the
# *_mp4toannexb output, a repeated sample-entry parameter set in the golden matching OVT's single copy (#953 item 1).
# A generated stream that ships an elementary file and an .mp4 (syn_*_gop60_1080p, ...) was traced from the .mp4,
# its primary file (h26x-index.json input_sha256 equals the manifest's .mp4 sha256), which @CORPUS@ resolves to.
# AV1 streams follow below (WI-1.126d).
# The goldens are regenerated only in the oracle image (WI-0.554, WI-0.567); there is no regen script here.
if(TARGET ovt_cli AND Python3_Interpreter_FOUND)
  ovt_corpora_index(_tg_corpora_index)
  file(STRINGS "${_tg_corpora_index}" _tg_index_lines)
  file(READ "${PROJECT_SOURCE_DIR}/tests/corpora/manifest.json" _tg_manifest)
  string(JSON _tg_entries GET "${_tg_manifest}" entries)
  string(JSON _tg_count LENGTH "${_tg_entries}")
  set(_tg_annexb "")
  set(_tg_containers "")
  set(_tg_fast "") # manifest ids tagged fast (AV1 speed label and the registration check below)
  set(_tg_registered "")
  set(_iso_fast "")
  set(_iso_unpinned "")
  math(EXPR _tg_last "${_tg_count} - 1")
  foreach(i RANGE ${_tg_last})
    string(JSON _tg_entry GET "${_tg_entries}" ${i})
    string(JSON _tg_tags ERROR_VARIABLE _tg_err GET "${_tg_entry}" tags)
    if(NOT _tg_err AND _tg_tags MATCHES "\"fast\"")
      string(JSON _tg_fast_id GET "${_tg_entry}" id)
      list(APPEND _tg_fast "${_tg_fast_id}")
    endif()
    string(JSON _tg_container_count ERROR_VARIABLE _tg_err LENGTH "${_tg_entry}" containers)
    set(_tg_container "")
    if(NOT _tg_err AND _tg_container_count EQUAL 1)
      string(JSON _tg_container GET "${_tg_entry}" containers 0)
    endif()
    set(_tg_raw "")
    set(_tg_mp4 "")
    if(_tg_container STREQUAL "")
      # generated streams (syn_*) name no container: a lone .264/.265 file is an Annex B elementary stream; with an
      # .mp4 among the files, the .mp4 is the primary file the oracle traced
      string(JSON _tg_files_count ERROR_VARIABLE _tg_err LENGTH "${_tg_entry}" files)
      if(NOT _tg_err AND _tg_files_count GREATER 0)
        math(EXPR _tg_files_last "${_tg_files_count} - 1")
        foreach(k RANGE ${_tg_files_last})
          string(JSON _tg_file_name MEMBER "${_tg_entry}" files ${k})
          if(_tg_file_name MATCHES "\\.mp4$")
            set(_tg_mp4 TRUE)
          elseif(_tg_files_count EQUAL 1 AND _tg_file_name MATCHES "\\.26[45]$")
            set(_tg_raw TRUE)
          endif()
        endforeach()
      endif()
    endif()
    string(JSON _tg_id GET "${_tg_entry}" id)
    if(_tg_container STREQUAL "isobmff" AND _tg_id IN_LIST _tg_fast)
      # WI-1.571: the fast ISOBMFF entries the box-tree suite must cover. An entry whose primary file is made by a
      # fetcher `post` step and pinned by no `sha256_post` (#1332) has no reproducible bytes to commit goldens of.
      string(JSON _tg_post ERROR_VARIABLE _tg_no_post GET "${_tg_entry}" post)
      string(JSON _tg_post_hash ERROR_VARIABLE _tg_no_post_hash GET "${_tg_entry}" sha256_post)
      if(NOT _tg_no_post AND _tg_no_post_hash)
        list(APPEND _iso_unpinned "${_tg_id}")
      else()
        list(APPEND _iso_fast "${_tg_id}")
      endif()
    endif()
    if(_tg_container STREQUAL "annexb" OR _tg_raw)
      list(APPEND _tg_annexb "${_tg_id}")
    elseif(_tg_container MATCHES "^(isobmff|matroska|mp4)$" OR _tg_mp4)
      list(APPEND _tg_containers "${_tg_id}")
    endif()
  endforeach()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/h26x-index.json")

  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/h26x-index.json" _tg_text)
  string(JSON _tg_index_entries GET "${_tg_text}" entries)
  string(JSON _tg_index_count LENGTH "${_tg_index_entries}")
  math(EXPR _tg_index_last "${_tg_index_count} - 1")
  foreach(i RANGE ${_tg_index_last})
    string(JSON _tg_id MEMBER "${_tg_index_entries}" ${i})
    string(
      JSON
      _tg_file
      ERROR_VARIABLE
      _tg_none
      GET
      "${_tg_index_entries}"
      "${_tg_id}"
      goldens
      trace_headers
      file)
    if(_tg_none)
      continue()
    endif()
    set(_tg_mode "")
    if(_tg_id IN_LIST _tg_containers)
      set(_tg_mode --container)
    elseif(NOT _tg_id IN_LIST _tg_annexb)
      continue()
    endif()
    string(JSON _tg_pictures GET "${_tg_index_entries}" "${_tg_id}" goldens trace_headers pictures)
    string(JSON _tg_codec GET "${_tg_index_entries}" "${_tg_id}" codec)
    set(_tg_line ${_tg_index_lines})
    list(FILTER _tg_line INCLUDE REGEX "^${_tg_id}\\|")
    set(_tg_speed "")
    if(_tg_line AND NOT _tg_line MATCHES "[|,]fast(,|$)")
      set(_tg_speed SLOW)
    endif()
    ovt_add_golden_test(
      NAME
      syntax_trace_golden_${_tg_id}
      GOLDEN
      "${CMAKE_CURRENT_SOURCE_DIR}/${_tg_file}"
      FAMILY
      syntax-elements
      CORPUS
      ${_tg_id}
      ${_tg_speed}
      LABELS
      syntax_trace_golden
      CMD
      "${Python3_EXECUTABLE}"
      -I
      "${PROJECT_SOURCE_DIR}/tools/trace_diff.py"
      ovt
      --codec
      ${_tg_codec}
      --pictures
      ${_tg_pictures}
      --golden
      "${CMAKE_CURRENT_SOURCE_DIR}/${_tg_file}"
      ${_tg_mode}
      --
      $<TARGET_FILE:ovt_cli>
      syntax
      @CORPUS@
      --trace)
    list(APPEND _tg_registered "${_tg_id}")
  endforeach()

  # AV1 (WI-1.126d): every trace_headers golden of av1-index.json. gen_av1.py traced the first `temporal_units` IVF
  # frames of the corpus file (Matroska and OBU files copied to IVF by FFmpeg, which adds a temporal delimiter per
  # packet); trace_diff.py cuts `ovt syntax --trace` at the same temporal unit and applies the WI-1.572 driver's AV1
  # spelling rules (see the tool). Streams not tagged fast in the manifest are SLOW.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/av1-index.json")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/av1-index.json" _tg_av1_text)
  string(JSON _tg_av1_entries GET "${_tg_av1_text}" entries)
  string(JSON _tg_av1_count LENGTH "${_tg_av1_entries}")
  math(EXPR _tg_av1_last "${_tg_av1_count} - 1")
  set(_tg_av1_golden_ids "")
  foreach(i RANGE ${_tg_av1_last})
    string(JSON _tg_id MEMBER "${_tg_av1_entries}" ${i})
    string(
      JSON
      _tg_file
      ERROR_VARIABLE
      _tg_none
      GET
      "${_tg_av1_entries}"
      "${_tg_id}"
      goldens
      trace_headers
      file)
    if(_tg_none)
      continue()
    endif()
    list(APPEND _tg_av1_golden_ids "${_tg_id}")
    string(JSON _tg_tus GET "${_tg_av1_entries}" "${_tg_id}" goldens trace_headers temporal_units)
    set(_tg_speed "")
    if(NOT _tg_id IN_LIST _tg_fast)
      set(_tg_speed SLOW)
    endif()
    ovt_add_golden_test(
      NAME
      syntax_trace_golden_${_tg_id}
      GOLDEN
      "${CMAKE_CURRENT_SOURCE_DIR}/${_tg_file}"
      FAMILY
      syntax-elements
      CORPUS
      ${_tg_id}
      ${_tg_speed}
      LABELS
      syntax_trace_golden
      CMD
      "${Python3_EXECUTABLE}"
      -I
      "${PROJECT_SOURCE_DIR}/tools/trace_diff.py"
      ovt
      --codec
      av1
      --pictures
      ${_tg_tus}
      --golden
      "${CMAKE_CURRENT_SOURCE_DIR}/${_tg_file}"
      --
      $<TARGET_FILE:ovt_cli>
      syntax
      @CORPUS@
      --trace)
    list(APPEND _tg_registered "${_tg_id}")
  endforeach()

  # WI-1.126 AT3 / WI-1.126c AT3 / WI-1.126d AT2: no fast stream with a trace_headers golden is left unregistered.
  # Every H.264/HEVC golden is registered since WI-1.126c, so nothing is pending.
  set(_tg_unregistered "")
  foreach(i RANGE ${_tg_index_last})
    string(JSON _tg_id MEMBER "${_tg_index_entries}" ${i})
    string(
      JSON
      _tg_file
      ERROR_VARIABLE
      _tg_none
      GET
      "${_tg_index_entries}"
      "${_tg_id}"
      goldens
      trace_headers
      file)
    if(_tg_none OR NOT _tg_id IN_LIST _tg_fast OR _tg_id IN_LIST _tg_registered)
      continue()
    endif()
    list(APPEND _tg_unregistered "${_tg_id}")
  endforeach()
  foreach(_tg_id IN LISTS _tg_av1_golden_ids)
    if(_tg_id IN_LIST _tg_fast AND NOT _tg_id IN_LIST _tg_registered)
      list(APPEND _tg_unregistered "${_tg_id}")
    endif()
  endforeach()
  string(REPLACE ";" "," _tg_unregistered "${_tg_unregistered}")
  add_test(NAME golden_syntax_trace_golden_all_registered
           COMMAND "${CMAKE_COMMAND}" "-DUNREGISTERED=${_tg_unregistered}" -P
                   "${CMAKE_CURRENT_SOURCE_DIR}/check_trace_registered.cmake")
  set_tests_properties(golden_syntax_trace_golden_all_registered PROPERTIES LABELS "golden;fast;syntax_trace_golden")

  # ---- ISOBMFF reader against the five oracles (WI-1.571, chapter 14 §14.4.6-§14.4.9, chapter 8 §8.9.2) ----------
  # `ctest -L golden -R isobmff`: one test golden_isobmff_<oracle>_<id> per committed golden <id>.<oracle>.json of
  # tests/golden/isobmff (WI-0.564). tools/box_tree_diff.py runs `ovt probe` and prints its box tree (`boxes`) or its
  # sample tables (`samples`) in the oracle's family, aligned to the golden under the §8.9.2 rules and the
  # KNOWN_DIFFS.md rows; ovt_golden_run compares the two. Streams not tagged fast in the manifest are SLOW.
  set(_iso_dir "${CMAKE_CURRENT_SOURCE_DIR}/isobmff")
  set(_iso_with_golden "")
  file(GLOB _iso_goldens RELATIVE "${_iso_dir}" "${_iso_dir}/*.json")
  list(SORT _iso_goldens)
  foreach(_iso_name IN LISTS _iso_goldens)
    if(NOT _iso_name MATCHES
       "^([^.]+)\\.(mp4box-diso|mp4box-dts|mp4box-dnal|mp4ff-info|mediainfo-trace|mp4boxjs)\\.json$")
      continue()
    endif()
    set(_iso_id "${CMAKE_MATCH_1}")
    set(_iso_oracle "${CMAKE_MATCH_2}")
    list(APPEND _iso_with_golden "${_iso_id}")
    set(_iso_speed "")
    if(NOT _iso_id IN_LIST _tg_fast)
      set(_iso_speed SLOW)
    endif()
    if(_iso_oracle STREQUAL "mp4box-dnal")
      # WI-1.571b AT2 (`ctest -L golden -R isobmff_mp4box-dnal`): the NAL units of every H.264/HEVC track, per sample.
      # SPEC-ASSUMPTION(#1456): the nal-list family is not in chapter 14 §14.4.0 yet.
      set(_iso_family nal-list)
      set(_iso_cmd nals --golden "${_iso_dir}/${_iso_name}" -- $<TARGET_FILE:ovt_cli> @CORPUS@)
    elseif(_iso_oracle STREQUAL "mp4box-dts")
      set(_iso_family sample-table)
      set(_iso_cmd
          samples
          --golden
          "${_iso_dir}/${_iso_name}"
          --
          $<TARGET_FILE:ovt_cli>
          probe
          @CORPUS@
          --format
          json
          --samples)
    else()
      set(_iso_family box-tree)
      set(_iso_cmd
          boxes
          --oracle
          ${_iso_oracle}
          --golden
          "${_iso_dir}/${_iso_name}"
          --
          $<TARGET_FILE:ovt_cli>
          probe
          @CORPUS@
          --format
          json
          --expand
          all)
    endif()
    ovt_add_golden_test(
      NAME
      isobmff_${_iso_oracle}_${_iso_id}
      GOLDEN
      "${_iso_dir}/${_iso_name}"
      FAMILY
      ${_iso_family}
      CORPUS
      ${_iso_id}
      ${_iso_speed}
      LABELS
      isobmff
      CMD
      "${Python3_EXECUTABLE}"
      -I
      "${PROJECT_SOURCE_DIR}/tools/box_tree_diff.py"
      ${_iso_cmd})
  endforeach()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_iso_dir}")

  # The tkhd.track_ID regression of the former WI-1.236 test 2 (chapter 16 §16.3.9): a golden whose tkhd.track_ID is
  # one more than the committed 2 KiB fixture's must fail, and the failure must name the box path and the field.
  add_test(
    NAME golden_isobmff_track_id_regression
    COMMAND
      ovt_golden_run --golden "${_iso_dir}/regression/ovt_min_structural.mp4box-diso.json" --family box-tree --out
      "${CMAKE_CURRENT_BINARY_DIR}/golden_out/isobmff_track_id_regression.json" -- "${Python3_EXECUTABLE}" -I
      "${PROJECT_SOURCE_DIR}/tools/box_tree_diff.py" boxes --oracle mp4box-diso --known "${_iso_dir}/KNOWN_DIFFS.md"
      --golden "${_iso_dir}/regression/ovt_min_structural.mp4box-diso.json" -- $<TARGET_FILE:ovt_cli> probe
      "${_iso_dir}/ovt_min_structural.mp4" --format json --expand all)
  set_tests_properties(
    golden_isobmff_track_id_regression
    PROPERTIES LABELS "golden;fast;isobmff" PASS_REGULAR_EXPRESSION
               "moov/trak/tkhd fields\\.track_ID: golden 2, ovt 1.*golden mismatch.*\\$\\[4\\]\\.fields\\.track_ID")

  # WI-1.571 AT1: every fast ISOBMFF manifest entry whose primary file is pinned (sha256, or sha256_post after a post
  # step) has goldens (#1332). The unpinned post-step entries (today hdr_hdr10plus_dv81, an MP4Box Dolby Vision remux
  # with hdr10plus_tool injection) are left out of _iso_fast above; their HDR content is checked by WI-1.217/1.223.
  if(_iso_unpinned)
    message(STATUS "golden_isobmff_all_registered: not required (post step without sha256_post): ${_iso_unpinned}")
  endif()
  set(_iso_unregistered "")
  foreach(_iso_id IN LISTS _iso_fast)
    if(NOT _iso_id IN_LIST _iso_with_golden)
      list(APPEND _iso_unregistered "${_iso_id}")
    endif()
  endforeach()
  string(REPLACE ";" "," _iso_unregistered "${_iso_unregistered}")
  add_test(NAME golden_isobmff_all_registered
           COMMAND "${CMAKE_COMMAND}" "-DUNREGISTERED=${_iso_unregistered}" -DWHAT=isobmff -P
                   "${CMAKE_CURRENT_SOURCE_DIR}/check_trace_registered.cmake")
  set_tests_properties(golden_isobmff_all_registered PROPERTIES LABELS "golden;fast;isobmff")
endif()
