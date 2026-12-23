# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# cmake/OvtCxxRuntime.cmake keeps the C++ runtime off libovt-core's link line (the Linux wheel abort of #1217's zimg
# -lstdc++). Configures project/ (no languages, no compiler) once per case. Run as:
#   cmake -DSOURCE_DIR=<repo> -DWORK_DIR=<scratch> -P test_cxx_runtime.cmake

function(configure_case name expect_ok)
  set(build "${WORK_DIR}/${name}")
  file(REMOVE_RECURSE "${build}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/project" -B "${build}" "-DOVT_SOURCE_DIR=${SOURCE_DIR}"
            "-DCASE=${name}" OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  if(expect_ok AND NOT rc EQUAL 0)
    message(FATAL_ERROR "case ${name}: configure failed (rc=${rc}):\n${out}${err}")
  elseif(NOT expect_ok AND rc EQUAL 0)
    message(FATAL_ERROR "case ${name}: configure passed, expected the C++ runtime guard to fail it:\n${out}${err}")
  elseif(NOT expect_ok AND NOT err MATCHES "names the C\\+\\+ runtime")
    message(FATAL_ERROR "case ${name}: configure failed for another reason:\n${out}${err}")
  endif()
endfunction()

# A static .pc's Libs (zimg after vcpkg_fixup_pkgconfig) reaching the link line through a wrapper target.
configure_case(pkgconfig_lstdcxx FALSE)
# The same target after ovt_strip_cxx_runtime(): only the library and libm stay.
configure_case(pkgconfig_stripped TRUE)
# A resolved path of the runtime (find_library of -lstdc++) and libc++ on Apple.
configure_case(path_libstdcxx FALSE)
configure_case(path_libcxx_tbd FALSE)
# Look-alikes are not the runtime.
configure_case(lookalikes TRUE)
