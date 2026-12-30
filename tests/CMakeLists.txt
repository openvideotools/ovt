# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Cross-module tests (chapter 14 §14.2.2, WI-0.550). Module unit tests live next to their module
# (core/tests/, render/tests/, …); this directory holds what spans modules. Fuzz targets live in
# core/tests/fuzz/, not here (chapter 0 §0.4, D14).

# WI-0.004: deliberate heap overflow in ASan builds, label `canary` (run with `ctest -L canary`).
ovt_add_sanitizer_canary()

# pytest for the Python tools (chapter 14 §14.2.1, WI-0.550) is one CTest test with label `fast`, not a CI job,
# so the `pr` lane runs it wherever pytest is installed (tools/requirements-test.txt). Registered only when
# pytest imports.
find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest" RESULT_VARIABLE _ovt_no_pytest OUTPUT_QUIET
                                                                                                    ERROR_QUIET)
  if(_ovt_no_pytest EQUAL 0)
    add_test(NAME tools_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                       "${PROJECT_SOURCE_DIR}/tools/tests" WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(tools_pytest PROPERTIES LABELS "fast;tools")
    if(OVT_FLATC_EXECUTABLE)
      # tools/tests/test_check_schema_compat.py runs the flatc of the build (vcpkg host port), which is not on PATH;
      # without this its three flatc tests skip.
      get_filename_component(_ovt_flatc_dir "${OVT_FLATC_EXECUTABLE}" DIRECTORY)
      set_tests_properties(tools_pytest PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ovt_flatc_dir}")
      unset(_ovt_flatc_dir)
    endif()
  else()
    message(STATUS "pytest not found for ${Python3_EXECUTABLE}: tools/tests not registered "
                   "(pip install -r tools/requirements-test.txt)")
  endif()
  unset(_ovt_no_pytest)
endif()

# WI-0.052: host test of the Android HDR pattern and dataspace rules (android/app/src/main/cpp/hdr_pattern.cpp).
if(NOT ANDROID)
  add_subdirectory("${PROJECT_SOURCE_DIR}/android/app/src/test/cpp" "${CMAKE_CURRENT_BINARY_DIR}/android_hdr")
endif()

# WI-A.454: host test of the Android sibling's window handover (app/src/platform/external_window_handover.cpp). It
# needs no Qt, so it is added here rather than from app/tests, which exists only with OVT_BUILD_GUI: the ASan+UBSan
# lane (OVT_BUILD_GUI=OFF) and the nightly TSan lane (no Qt) run it as well.
if(NOT ANDROID)
  add_subdirectory("${PROJECT_SOURCE_DIR}/app/tests/platform" "${CMAKE_CURRENT_BINARY_DIR}/app_platform")
endif()

# Golden glue (WI-0.556) and the perf harness (WI-0.560) add their directories when they land.
foreach(_dir golden oracles perf downstream)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_dir}/CMakeLists.txt")
    add_subdirectory(${_dir})
  endif()
endforeach()
unset(_dir)

# WI-0.012: the FFmpeg flag lists of third_party/ffmpeg/configure_flags.cmake and the Android toolchain wrapper,
# checked without building FFmpeg.
add_test(NAME ffmpeg_configure_flags
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ffmpeg_configure_flags" -P
                 "${PROJECT_SOURCE_DIR}/third_party/ffmpeg/test_configure_flags.cmake")
set_tests_properties(ffmpeg_configure_flags PROPERTIES LABELS "fast;unit;third_party")

# WI-0.606a: the bundle id derives from OVT_PRODUCT_NAME and OVT_ORG_DOMAIN (cmake/OvtBranding.cmake).
add_test(NAME branding_bundle_id COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" -P
                                         "${CMAKE_CURRENT_SOURCE_DIR}/branding/test_branding_bundle_id.cmake")
set_tests_properties(branding_bundle_id PROPERTIES LABELS "fast;unit")

# No dependency puts the C++ runtime on libovt-core's link line (cmake/OvtCxxRuntime.cmake; the Linux wheel abort of
# 2026-12-23, zimg's -lstdc++).
add_test(
  NAME link_no_cxx_runtime
  COMMAND
    "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/link_no_cxx_runtime" -P
    "${CMAKE_CURRENT_SOURCE_DIR}/link/test_cxx_runtime.cmake")
set_tests_properties(link_no_cxx_runtime PROPERTIES LABELS "fast;unit")
