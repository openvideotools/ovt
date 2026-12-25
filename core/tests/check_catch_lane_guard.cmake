# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Checks the speed-tag guard of cmake/OvtCatchAddTests.cmake (chapter 14 §14.2.5). Runs the discovery script on
# TEST_EXECUTABLE (ovt_tests_catch_lane_guard) and checks that
#  * the one test case without a speed tag gets a lane_label_missing test, labelled fast and golden so that every
#    filtered lane runs it, that fails and names the case;
#  * the [fast], [slow] and [golden] cases get none.
#
# cmake -DTEST_EXECUTABLE=<exe> -DSCRIPT=<cmake/OvtCatchAddTests.cmake> -DWORK=<dir> -P check_catch_lane_guard.cmake

cmake_minimum_required(VERSION 3.25)
foreach(var TEST_EXECUTABLE SCRIPT WORK)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "check_catch_lane_guard.cmake: ${var} is not set")
  endif()
endforeach()

set(ctest_file "${WORK}/catch_lane_guard_tests.cmake")
file(REMOVE "${ctest_file}")
execute_process(COMMAND "${CMAKE_COMMAND}" -D "TEST_EXECUTABLE=${TEST_EXECUTABLE}" -D "TEST_WORKING_DIR=${WORK}" -D
                        "TEST_EXTRA_LABELS=extra" -D "CTEST_FILE=${ctest_file}" -P "${SCRIPT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "the discovery script failed: ${rc}")
endif()

# Replay the generated file with add_test/set_tests_properties replaced by recorders.
set(guards 0)
set(cases 0)
function(add_test name)
  if(name MATCHES "^lane_label_missing: ")
    math(EXPR i "${guards} + 1")
    set(guards ${i} PARENT_SCOPE)
    set(guard_name "${name}" PARENT_SCOPE)
    set(guard_command "${ARGN}" PARENT_SCOPE)
  else()
    math(EXPR i "${cases} + 1")
    set(cases ${i} PARENT_SCOPE)
  endif()
endfunction()
function(set_tests_properties name)
  cmake_parse_arguments(PARSE_ARGV 1 p "" "LABELS;WORKING_DIRECTORY;SKIP_RETURN_CODE;FAIL_REGULAR_EXPRESSION" "")
  if(name MATCHES "^lane_label_missing: ")
    set(guard_labels "${p_LABELS}" PARENT_SCOPE)
    set(guard_regex "${p_FAIL_REGULAR_EXPRESSION}" PARENT_SCOPE)
  endif()
endfunction()
include("${ctest_file}")

if(NOT cases EQUAL 4)
  message(SEND_ERROR "${cases} test cases registered, expected 4")
endif()
if(NOT guards EQUAL 1)
  message(FATAL_ERROR "${guards} lane_label_missing tests registered, expected 1 (for the case without a speed tag)")
endif()
if(NOT guard_name STREQUAL "lane_label_missing: lane guard: a case without a speed tag")
  message(SEND_ERROR "the guard names '${guard_name}', expected the case without a speed tag")
endif()
foreach(label fast golden extra)
  if(NOT ";${guard_labels};" MATCHES ";${label};")
    message(SEND_ERROR "the guard's labels '${guard_labels}' lack ${label}")
  endif()
endforeach()
foreach(label needs_display needs_android canary no_sanitizer)
  if(";${guard_labels};" MATCHES ";${label};")
    message(SEND_ERROR "the guard's labels '${guard_labels}' hold ${label}, which a lane excludes")
  endif()
endforeach()
# Run the guard's command as ctest would: its output must match FAIL_REGULAR_EXPRESSION and name the case.
execute_process(COMMAND ${guard_command} OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(guard_regex STREQUAL "" OR NOT out MATCHES "${guard_regex}")
  message(SEND_ERROR "the guard would pass: its output '${out}' does not match '${guard_regex}'")
endif()
if(NOT out MATCHES "lane guard: a case without a speed tag")
  message(SEND_ERROR "the guard's output does not name the case: '${out}'")
endif()
