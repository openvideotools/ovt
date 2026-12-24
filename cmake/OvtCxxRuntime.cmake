# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Keeps the C++ runtime off libovt-core's explicit link line. The compiler driver links the runtime itself, and only
# the driver honours -static-libstdc++/-static-libgcc (the Linux wheels, .github/workflows/wheels.yml). An explicit
# -lstdc++ from a dependency's link interface (zimg.pc lists it, and vcpkg_fixup_pkgconfig moves Libs.private into
# Libs for static ports) links the system's shared libstdc++ next to the static one. In the manylinux_2_28 wheel
# that mixed GCC 8's libstdc++.so.6 and libgcc_s with GCC 14's static runtime and unwinder: the first C++ exception
# thrown inside libovt-core aborted the process (main fcb20e1..07cb087, WI-3.302 #1217).

include_guard(GLOBAL)

# The link items that name a C++ runtime library: -lstdc++, -lc++, a bare stdc++/c++, or the path of
# libstdc++/libc++ (shared, static or an Apple .tbd stub), with or without $<LINK_ONLY:...>.
set(OVT_CXX_RUNTIME_ITEM_REGEX
    "^(\\$<LINK_ONLY:)?(-l)?(stdc\\+\\+|c\\+\\+)>?$|(^|/)lib(stdc\\+\\+|c\\+\\+)(\\.so[.0-9]*|\\.a|\\.dylib|\\.tbd)>?$")

# ovt_filter_cxx_runtime(<out_var> [items...]): <items> without the C++ runtime entries.
function(ovt_filter_cxx_runtime out_var)
  set(kept "")
  foreach(item IN LISTS ARGN)
    if(NOT item MATCHES "${OVT_CXX_RUNTIME_ITEM_REGEX}")
      list(APPEND kept "${item}")
    endif()
  endforeach()
  set(${out_var} "${kept}" PARENT_SCOPE)
endfunction()

# ovt_strip_cxx_runtime(<target>): drops the C++ runtime entries from the INTERFACE_LINK_LIBRARIES of <target>
# (an imported target, typically the PkgConfig:: target of a static C++ library).
function(ovt_strip_cxx_runtime target)
  get_target_property(items ${target} INTERFACE_LINK_LIBRARIES)
  if(items)
    ovt_filter_cxx_runtime(kept ${items})
    set_property(TARGET ${target} PROPERTY INTERFACE_LINK_LIBRARIES "${kept}")
  endif()
endfunction()

# ovt_assert_no_cxx_runtime(<item>...): fails the configure when a link item, or the link interface of a target it names,
# followed transitively, is a C++ runtime library. The regression guard for the wheel abort above: it runs
# on every configure, so every CI job catches a new dependency that brings -lstdc++ back.
function(ovt_assert_no_cxx_runtime)
  set(queue ${ARGN})
  set(seen "")
  while(queue)
    list(POP_FRONT queue current)
    if(current MATCHES "^\\$<(BUILD_INTERFACE|LINK_ONLY):(.+)>$")
      set(current "${CMAKE_MATCH_2}")
    endif()
    if(current MATCHES "${OVT_CXX_RUNTIME_ITEM_REGEX}")
      message(
        FATAL_ERROR
          "ovt: libovt-core's link line names the C++ runtime ('${current}'). The compiler driver "
          "links it; call ovt_strip_cxx_runtime() on the target that lists it " "(cmake/OvtCxxRuntime.cmake).")
    endif()
    if(current IN_LIST seen OR NOT TARGET ${current})
      continue()
    endif()
    list(APPEND seen ${current})
    get_target_property(items ${current} INTERFACE_LINK_LIBRARIES)
    if(items)
      list(APPEND queue ${items})
    endif()
  endwhile()
endfunction()
