# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Fixture of tests/link/test_cxx_runtime.cmake: mimics the targets ovt_find_package makes for a pkg-config port and
# runs the guard of core/CMakeLists.txt on them. CASE picks the link items.
cmake_minimum_required(VERSION 3.25)
project(ovt_cxx_runtime_fixture LANGUAGES NONE)
include("${OVT_SOURCE_DIR}/cmake/OvtCxxRuntime.cmake")

add_library(PkgConfig::fixture INTERFACE IMPORTED)
if(CASE MATCHES "^pkgconfig_")
  set_property(TARGET PkgConfig::fixture PROPERTY INTERFACE_LINK_LIBRARIES "/opt/vcpkg/lib/libzimg.a;-lstdc++;-lm")
elseif(CASE STREQUAL "path_libstdcxx")
  set_property(
    TARGET PkgConfig::fixture PROPERTY INTERFACE_LINK_LIBRARIES
                                       "/opt/rh/gcc-toolset-14/root/usr/lib/gcc/x86_64-redhat-linux/14/libstdc++.so")
elseif(CASE STREQUAL "path_libcxx_tbd")
  set_property(TARGET PkgConfig::fixture PROPERTY INTERFACE_LINK_LIBRARIES "$<LINK_ONLY:/SDK/usr/lib/libc++.tbd>")
elseif(CASE STREQUAL "lookalikes")
  set_property(TARGET PkgConfig::fixture PROPERTY INTERFACE_LINK_LIBRARIES
                                                  "-lstdc++fs-shim;/x/libstdc++_helper.a;c++abi;zimg::zimg;-lm")
else()
  message(FATAL_ERROR "unknown CASE '${CASE}'")
endif()
if(CASE STREQUAL "pkgconfig_stripped")
  ovt_strip_cxx_runtime(PkgConfig::fixture)
  get_target_property(kept PkgConfig::fixture INTERFACE_LINK_LIBRARIES)
  if(NOT kept STREQUAL "/opt/vcpkg/lib/libzimg.a;-lm")
    message(FATAL_ERROR "ovt_strip_cxx_runtime kept '${kept}'")
  endif()
endif()

add_library(zimg::zimg INTERFACE IMPORTED)
target_link_libraries(zimg::zimg INTERFACE PkgConfig::fixture)
ovt_assert_no_cxx_runtime("$<BUILD_INTERFACE:zimg::zimg>")
