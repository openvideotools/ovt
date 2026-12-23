# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# CTest golden_syntax_trace_golden_all_registered (WI-1.126 AT3, WI-1.126c AT3, WI-1.126d AT2): fails when a fast
# corpus stream with a trace_headers golden has no syntax_trace_golden_<id> test. tests/golden/CMakeLists.txt computes
# the list at configure time from h26x-index.json, av1-index.json and the manifest's fast tags.
#
#   cmake -DUNREGISTERED=<id>,<id>... [-DWHAT=isobmff] -P check_trace_registered.cmake
#
# With WHAT=isobmff it is golden_isobmff_all_registered (WI-1.571 AT1): a fast ISOBMFF manifest entry without any
# tests/golden/isobmff/<id>.<oracle>.json golden.
#
# Since WI-1.126c every H.264/HEVC golden (Annex B and container-carried) is registered, so nothing is pending.

if(UNREGISTERED AND WHAT STREQUAL "isobmff")
  message(FATAL_ERROR "fast ISOBMFF corpus entries without a tests/golden/isobmff golden: ${UNREGISTERED}")
elseif(UNREGISTERED)
  string(REPLACE "," ";" _missing "${UNREGISTERED}")
  list(LENGTH _missing _n)
  message(
    FATAL_ERROR "${_n} fast stream(s) with a trace_headers golden have no syntax_trace_golden test: ${UNREGISTERED}")
endif()
if(WHAT STREQUAL "isobmff")
  message(STATUS "every fast ISOBMFF corpus entry has goldens")
else()
  message(STATUS "every fast stream with a trace_headers golden is registered")
endif()
