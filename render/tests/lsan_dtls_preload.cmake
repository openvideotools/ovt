# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Workaround for #1716 (https://github.com/openvideotools/ovt/issues/1716): in the clang 16 ASan build, LeakSanitizer can
# crash at exit ("Tracer caught signal 11", "LeakSanitizer has encountered a fatal error") in tests that load Mesa.
#
# Why: lavapipe (the Vulkan ICD) and Mesa's EGL driver link libLLVM, and both are dlopen'd. libLLVM's thread-local
# block is global-dynamic (R_X86_64_DTPMOD64 only), so glibc mallocs it per thread on the ASan heap. compiler-rt 16's
# DTLS_on_tls_get_addr (sanitizer_tls_get_addr.cpp, llvmorg-16.0.6 lines 135-137) takes a block at page offset 16 for a
# glibc 2.19 one and gives LeakSanitizer a bogus range, which its thread scan then faults on. Whether a block lands
# there depends on the test's allocation pattern. Preloading libLLVM loads it at startup, where glibc gives it static
# TLS; LeakSanitizer scans static TLS as part of each thread's TLS, so the leak check stays the same.
# GLIBC_TUNABLES=glibc.rtld.optional_static_tls does not help: glibc moves a dlopen'd module into static TLS only for
# initial-exec or TLSDESC relocations, and libLLVM has neither.
#
# Delete this file and its callers once the sanitizer build uses clang 17 or later: compiler-rt 17 dropped the
# heuristic.
#
# Project mode: ovt_lsan_dtls_preload(<out_var>) sets <out_var> to the CTest ENVIRONMENT_MODIFICATION entry that a test
# loading lavapipe or Mesa EGL needs. It is empty outside a Linux asan-ubsan build with Clang older than 17. In that
# build, the libLLVM that lavapipe links is looked up from the ICD at configure time, and a missing ICD or libLLVM
# stops the configure. The first call also registers the fast test render_lsan_dtls_preload_check (script mode
# below), so the preload cannot lapse later without a failing test. ld.so only warns about a preload it cannot open.
#
# Script mode (ctest): cmake -D OVT_LSAN_PRELOAD=<path> -D OVT_OBJDUMP=<objdump> -P lsan_dtls_preload.cmake checks that
# <path> still exists and is still the libLLVM that the lavapipe ICD in this environment links.

# The DT_NEEDED entries of an ELF library.
function(_ovt_elf_needed objdump lib out_var)
  execute_process(COMMAND "${objdump}" -p "${lib}" RESULT_VARIABLE rc OUTPUT_VARIABLE text ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "#1716: '${objdump} -p ${lib}' failed: ${err}")
  endif()
  string(REGEX MATCHALL "NEEDED[ \t]+[^ \t\r\n]+" lines "${text}")
  set(names "")
  foreach(line IN LISTS lines)
    string(REGEX REPLACE "^NEEDED[ \t]+" "" name "${line}")
    list(APPEND names "${name}")
  endforeach()
  set(${out_var} "${names}" PARENT_SCOPE)
endfunction()

# A shared library by its soname: next to <near> first, then in the system library directories.
function(_ovt_find_soname soname near out_var)
  set(found "")
  foreach(
    dir IN
    ITEMS "${near}"
          /usr/lib/x86_64-linux-gnu
          /lib/x86_64-linux-gnu
          /usr/lib/aarch64-linux-gnu
          /lib/aarch64-linux-gnu
          /usr/lib64
          /lib64
          /usr/lib
          /lib)
    if(EXISTS "${dir}/${soname}")
      set(found "${dir}/${soname}")
      break()
    endif()
  endforeach()
  set(${out_var} "${found}" PARENT_SCOPE)
endfunction()

# The lavapipe library named by the ICD manifest that the Vulkan loader would use: VK_DRIVER_FILES or VK_ICD_FILENAMES
# when set (CI pins VK_ICD_FILENAMES, .github/actions/setup-ovt), else the system lvp_icd manifest.
function(_ovt_find_lavapipe out_var)
  set(manifests "")
  foreach(var IN ITEMS VK_DRIVER_FILES VK_ICD_FILENAMES)
    if(NOT "$ENV{${var}}" STREQUAL "")
      string(REPLACE ":" ";" manifests "$ENV{${var}}")
      break()
    endif()
  endforeach()
  if(manifests STREQUAL "")
    file(GLOB manifests /usr/share/vulkan/icd.d/lvp_icd*.json /etc/vulkan/icd.d/lvp_icd*.json)
  endif()
  foreach(manifest IN LISTS manifests)
    if(NOT manifest MATCHES "lvp_icd[^/]*\\.json$" OR NOT EXISTS "${manifest}")
      continue()
    endif()
    file(READ "${manifest}" json)
    string(JSON lib ERROR_VARIABLE json_err GET "${json}" ICD library_path)
    if(json_err)
      continue()
    endif()
    get_filename_component(manifest_dir "${manifest}" DIRECTORY)
    if(NOT IS_ABSOLUTE "${lib}")
      if(lib MATCHES "/")
        set(lib "${manifest_dir}/${lib}")
      else()
        _ovt_find_soname("${lib}" "${manifest_dir}" lib)
      endif()
    endif()
    if(lib AND EXISTS "${lib}")
      set(${out_var} "${lib}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${out_var} "" PARENT_SCOPE)
endfunction()

# The libLLVM that <lavapipe> links, directly (Mesa 23 and earlier) or through libgallium (Mesa 24 and later).
function(_ovt_lavapipe_llvm objdump lavapipe out_var)
  get_filename_component(dir "${lavapipe}" DIRECTORY)
  _ovt_elf_needed("${objdump}" "${lavapipe}" needed)
  set(llvm "")
  foreach(name IN LISTS needed)
    if(name MATCHES "^libLLVM")
      _ovt_find_soname("${name}" "${dir}" llvm)
      break()
    elseif(name MATCHES "^libgallium")
      _ovt_find_soname("${name}" "${dir}" gallium)
      if(gallium)
        _ovt_elf_needed("${objdump}" "${gallium}" gallium_needed)
        foreach(gname IN LISTS gallium_needed)
          if(gname MATCHES "^libLLVM")
            _ovt_find_soname("${gname}" "${dir}" llvm)
            break()
          endif()
        endforeach()
      endif()
    endif()
  endforeach()
  set(${out_var} "${llvm}" PARENT_SCOPE)
endfunction()

# Resolves the libLLVM to preload, or stops with a message saying what is missing.
function(_ovt_resolve_lsan_preload objdump out_var)
  _ovt_find_lavapipe(lavapipe)
  if(NOT lavapipe)
    message(
      FATAL_ERROR
        "#1716: the clang 16 ASan build preloads the libLLVM that Mesa's lavapipe links, but no lavapipe ICD manifest "
        "(lvp_icd*.json) was found. Install mesa-vulkan-drivers (tools/apt-packages.txt) or point VK_ICD_FILENAMES at it."
    )
  endif()
  _ovt_lavapipe_llvm("${objdump}" "${lavapipe}" llvm)
  if(NOT llvm)
    message(FATAL_ERROR "#1716: ${lavapipe} links no libLLVM (directly or through libgallium) that could be found, so "
                        "the LeakSanitizer workaround for the clang 16 ASan build cannot be set up.")
  endif()
  set(${out_var} "${llvm}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
  foreach(var IN ITEMS OVT_LSAN_PRELOAD OVT_OBJDUMP)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
      message(FATAL_ERROR "lsan_dtls_preload.cmake: ${var} is not set")
    endif()
  endforeach()
  if(NOT EXISTS "${OVT_LSAN_PRELOAD}")
    message(FATAL_ERROR "#1716: the preloaded ${OVT_LSAN_PRELOAD} no longer exists, so ld.so skips it and the "
                        "LeakSanitizer crash can return. Re-run the configure step.")
  endif()
  _ovt_resolve_lsan_preload("${OVT_OBJDUMP}" now)
  if(NOT now STREQUAL OVT_LSAN_PRELOAD)
    message(FATAL_ERROR "#1716: lavapipe now links ${now}, but the tests preload ${OVT_LSAN_PRELOAD}. "
                        "Re-run the configure step.")
  endif()
  message(STATUS "#1716: tests that load Mesa preload ${OVT_LSAN_PRELOAD}, the libLLVM that lavapipe links")
  return()
endif()

function(ovt_lsan_dtls_preload out_var)
  set(${out_var} "" PARENT_SCOPE)
  if(NOT
     (CMAKE_SYSTEM_NAME STREQUAL "Linux"
      AND OVT_ENABLE_SANITIZERS
      AND OVT_SANITIZER STREQUAL "asan-ubsan"
      AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
      AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17))
    return()
  endif()
  get_property(preload GLOBAL PROPERTY OVT_LSAN_DTLS_PRELOAD)
  if(NOT preload)
    set(objdump "${CMAKE_OBJDUMP}")
    if(NOT objdump)
      find_program(OVT_LSAN_OBJDUMP NAMES objdump llvm-objdump REQUIRED)
      set(objdump "${OVT_LSAN_OBJDUMP}")
    endif()
    _ovt_resolve_lsan_preload("${objdump}" preload)
    set_property(GLOBAL PROPERTY OVT_LSAN_DTLS_PRELOAD "${preload}")
    message(STATUS "#1716: tests that load Mesa preload ${preload} (clang ${CMAKE_CXX_COMPILER_VERSION} ASan build)")
    add_test(NAME render_lsan_dtls_preload_check
             COMMAND "${CMAKE_COMMAND}" -D "OVT_LSAN_PRELOAD=${preload}" -D "OVT_OBJDUMP=${objdump}" -P
                     "${CMAKE_CURRENT_FUNCTION_LIST_FILE}")
    set_tests_properties(render_lsan_dtls_preload_check PROPERTIES LABELS "fast")
  endif()
  set(${out_var} "LD_PRELOAD=path_list_prepend:${preload}" PARENT_SCOPE)
endfunction()
