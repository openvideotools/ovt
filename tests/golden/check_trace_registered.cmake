# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# CTest golden_syntax_trace_golden_all_registered (WI-1.126 AT3, WI-1.126d AT2): fails when a fast corpus stream with a
# trace_headers golden has no syntax_trace_golden_<id> test. tests/golden/CMakeLists.txt computes the lists at
# configure time from h26x-index.json, av1-index.json and the manifest's fast tags.
#
#   cmake -DUNREGISTERED=<id>,<id>... -DPENDING=<id>,<id>... -P check_trace_registered.cmake
#
# PENDING are the container-carried H.264/HEVC streams WI-1.126c registers; they are listed, not failed.

if(PENDING)
  string(REPLACE "," ";" _pending "${PENDING}")
  list(LENGTH _pending _n)
  message(STATUS "pending WI-1.126c (container-carried H.264/HEVC), ${_n}: ${PENDING}")
endif()
if(UNREGISTERED)
  string(REPLACE "," ";" _missing "${UNREGISTERED}")
  list(LENGTH _missing _n)
  message(
    FATAL_ERROR "${_n} fast stream(s) with a trace_headers golden have no syntax_trace_golden test: ${UNREGISTERED}")
endif()
message(STATUS "every fast stream with a trace_headers golden is registered (or pending WI-1.126c)")
