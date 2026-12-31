# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# CLI golden-test harness and determinism check (chapter 12 §12.6, WI-1.510, FR-CLI-004 / FR-CLI-104).
# cli/tests/golden_runner.py runs every case of cases.toml twice against the built `ovt` and compares the output with
# cli/tests/golden/cases/. One CTest test per case, `cli_golden.<id>` (`ctest -R cli_golden`), plus
#   cli_golden.cases_check   cases.toml and the golden directory agree; enough cases run without a corpus file
#   cli_golden.version       `ovt -V` is well-formed SemVer (the harness masks it in the goldens, #1290)
#   cli_golden.self_test     the harness itself: a command whose output holds a timestamp fails the determinism loop
# The runner uses only the Python standard library (3.11+, tomllib), so there is no pytest to be missing. When no
# interpreter is found the configure step fails in CI (CI=true) and says so loudly elsewhere; it never registers an
# empty set of tests and calls that a pass.

find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(NOT Python3_Interpreter_FOUND)
  if("$ENV{CI}" STREQUAL "true" OR "$ENV{OVT_REQUIRE_CLI_GOLDEN}" STREQUAL "1")
    message(FATAL_ERROR "cli_golden: Python >= 3.11 not found; the CLI golden tests cannot be registered in CI")
  endif()
  message(WARNING "cli_golden: Python >= 3.11 not found, the CLI golden tests are NOT registered")
  return()
endif()

set(_ovt_golden_runner "${CMAKE_CURRENT_SOURCE_DIR}/golden_runner.py")
set(_ovt_golden_cases "${CMAKE_CURRENT_SOURCE_DIR}/cases.toml")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ovt_golden_cases}")

execute_process(
  COMMAND "${Python3_EXECUTABLE}" -I "${_ovt_golden_runner}" --list
  RESULT_VARIABLE _ovt_golden_rc
  OUTPUT_VARIABLE _ovt_golden_ids
  ERROR_VARIABLE _ovt_golden_err
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _ovt_golden_rc EQUAL 0)
  message(FATAL_ERROR "cli_golden: cannot read cases.toml: ${_ovt_golden_err}")
endif()
string(REGEX REPLACE "\n" ";" _ovt_golden_ids "${_ovt_golden_ids}")
list(LENGTH _ovt_golden_ids _ovt_golden_count)
if(_ovt_golden_count EQUAL 0)
  message(FATAL_ERROR "cli_golden: cases.toml lists no case")
endif()

set(_ovt_golden_env "OVT_CLI=$<TARGET_FILE:ovt_cli>;OVT_CORPORA_DIR_DEFAULT=${OVT_CORPORA_DIR}")
foreach(_id IN LISTS _ovt_golden_ids)
  add_test(NAME cli_golden.${_id} COMMAND "${Python3_EXECUTABLE}" -I "${_ovt_golden_runner}" run ${_id})
  set_tests_properties(cli_golden.${_id} PROPERTIES LABELS "fast;golden;cli" ENVIRONMENT "${_ovt_golden_env}"
                                                    SKIP_RETURN_CODE 77)
endforeach()
add_test(NAME cli_golden.cases_check COMMAND "${Python3_EXECUTABLE}" -I "${_ovt_golden_runner}" --check)
add_test(NAME cli_golden.version COMMAND "${Python3_EXECUTABLE}" -I "${_ovt_golden_runner}" version)
set_tests_properties(cli_golden.version PROPERTIES LABELS "fast;golden;cli" ENVIRONMENT "${_ovt_golden_env}")
add_test(NAME cli_golden.self_test COMMAND "${Python3_EXECUTABLE}" -I "${_ovt_golden_runner}" --self-test)
set_tests_properties(cli_golden.cases_check cli_golden.self_test PROPERTIES LABELS "fast;golden;cli")
message(STATUS "cli_golden: ${_ovt_golden_count} CLI golden cases registered")
unset(_ovt_golden_ids)

# `-` as an input path (WI-1.516, FR-CLI-012 / FR-CLI-106): real files piped through the built `ovt`, compared with the same
# file read by path; spool-file cleanup, privacy, full disk, Ctrl+C. Standard library only, like the golden runner.
add_test(NAME cli_stdin COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/test_stdin.py")
set_tests_properties(cli_stdin PROPERTIES LABELS "fast;cli" ENVIRONMENT "OVT_CLI=$<TARGET_FILE:ovt_cli>" TIMEOUT 300)

# `ovt metrics` (WI-3.530, chapter 12 §12.2.9): acceptance tests 2, 3 and 5 and the #2110 output shapes on synthetic
# Y4M pairs the test writes itself. Standard library only, like the golden runner.
add_test(NAME cli_metrics COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/test_metrics_cli.py")
set_tests_properties(cli_metrics PROPERTIES LABELS "fast;cli" ENVIRONMENT "OVT_CLI=$<TARGET_FILE:ovt_cli>" TIMEOUT 300)
