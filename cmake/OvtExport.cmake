# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Export control of libovt_core (chapter 12 §12.3.2, WI-1.511). The C API of core/include/ovt/*.h is the whole
# export set: ovt::flags compiles everything with -fvisibility=hidden and the OVT_API macro re-opens the C entry
# points, but hidden visibility does not cover the statically linked third-party code (FlatBuffers, zstd, …) nor
# the libstdc++ template instantiations that the standard library declares with default visibility. The linker
# therefore gets the explicit list as well:
#   ELF (Linux, Android): the version script core/ovt_core.map (`local: *` hides the rest; the node OVT_<major>.<minor>
#                         gives every symbol a version);
#   Mach-O (macOS):       the exported-symbols list core/ovt_core.exports (the same names with the leading underscore).
# tools/check_c_api.py keeps both lists equal to the headers and to the built library's dynamic symbol table.

# ovt_core_apply_export_list(<target>): applies the platform's list to a shared library target and makes the
# link depend on the list file, so that editing the list relinks.
function(ovt_core_apply_export_list target)
  set(_map "${CMAKE_SOURCE_DIR}/core/ovt_core.map")
  set(_exports "${CMAKE_SOURCE_DIR}/core/ovt_core.exports")
  if(APPLE)
    target_link_options(${target} PRIVATE "LINKER:-exported_symbols_list,${_exports}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_exports}")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Android")
    # --no-undefined-version: a symbol named in the script but defined nowhere is a link error, not a silent gap
    # between the headers and the library (GNU ld, gold and lld all accept it).
    target_link_options(${target} PRIVATE "LINKER:--version-script=${_map}" "LINKER:--no-undefined-version")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_map}")
  else()
    message(WARNING "ovt_core_apply_export_list: no export list for ${CMAKE_SYSTEM_NAME}; "
                    "only -fvisibility=hidden limits the exports of ${target}")
  endif()
endfunction()
