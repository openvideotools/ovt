# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: MIT
#
# A stand-alone CMake project: the example third-party metric plugin `msad` (WI-3.318). It does NOT use the OVT build
# system; this is what a plugin author's own CMakeLists.txt looks like. It needs one thing from an OVT install or
# source tree: the directory that holds ovt/abi/metric_v1.h (set OVT_INCLUDE_DIR, or put the OVT install prefix on
# CMAKE_PREFIX_PATH). It links nothing: a metric plugin never links libovt-core.
#
#   cmake -S plugins/ovt-metric-example -B build-msad -DOVT_INCLUDE_DIR=<ovt>/core/include
#   cmake --build build-msad
#   cp build-msad/libovt_metric_msad.so <OVT_PLUGIN_DIR>      # .dylib on macOS; see docs/dev/metric_plugins.md
cmake_minimum_required(VERSION 3.25)
project(ovt_metric_example VERSION 1.0.0
        DESCRIPTION "Example third-party metric plugin for Open Video Tools: mean absolute difference" LANGUAGES C)

include(GNUInstallDirs)

option(OVT_EXAMPLE_WERROR "Treat compiler warnings as errors" OFF)
set(OVT_INCLUDE_DIR "" CACHE PATH "Directory containing ovt/abi/metric_v1.h")
set(OVT_PLUGIN_DIR "${CMAKE_INSTALL_LIBDIR}/ovt/plugins"
    CACHE STRING "Install directory of the plugin, relative to the prefix")

if(NOT OVT_INCLUDE_DIR)
  find_path(OVT_INCLUDE_DIR ovt/abi/metric_v1.h DOC "Directory containing ovt/abi/metric_v1.h")
endif()
if(NOT EXISTS "${OVT_INCLUDE_DIR}/ovt/abi/metric_v1.h")
  message(FATAL_ERROR "ovt/abi/metric_v1.h not found: set -DOVT_INCLUDE_DIR=<dir containing ovt/abi/metric_v1.h>")
endif()

# The file name is part of the ABI: libovt_metric_<id> with <id> equal to the id in the descriptor and matching
# [a-z0-9_]{1,32}, and the suffix is the platform's shared-library suffix (.so, .dylib). A CMake MODULE library does not
# get either by default on every platform (macOS would produce .so), so both are set explicitly.
# SPEC-ASSUMPTION(#2063): libovt_metric_msad, not libovt_metric_example (WI-3.318 AT1 wording).
add_library(ovt_metric_msad MODULE src/msad.c)
set_target_properties(
  ovt_metric_msad
  PROPERTIES PREFIX "lib"
             OUTPUT_NAME "ovt_metric_msad"
             SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}" # a MODULE gets .so on macOS; OVT looks for .dylib there
             C_STANDARD 11
             C_STANDARD_REQUIRED ON
             C_EXTENSIONS OFF
             C_VISIBILITY_PRESET hidden) # only ovt_metric_v1 is exported (OVT_PLUGIN_EXPORT in metric_v1.h)
target_include_directories(ovt_metric_msad PRIVATE "${OVT_INCLUDE_DIR}" src)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ovt_metric_msad PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
  if(OVT_EXAMPLE_WERROR)
    target_compile_options(ovt_metric_msad PRIVATE -Werror)
  endif()
endif()

install(TARGETS ovt_metric_msad LIBRARY DESTINATION "${OVT_PLUGIN_DIR}")
