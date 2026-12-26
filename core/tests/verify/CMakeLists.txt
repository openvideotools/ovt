# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-4.596 part a: decoded picture hash verification over the corrupt set tests/golden/h265/corrupt/ with the real
# plugins. The test loads a plugin library through $OVT_PLUGIN_PATH, so one run is registered per plugin that is built
# and no run exists for one that is not (a lane without HM has no HM test to skip). The plugin libraries are not linked
# (the licence of this executable stays LGPL-2.1-or-later).

add_executable(ovt_tests_verify_picture_hash test_verify_picture_hash.cpp)
target_include_directories(ovt_tests_verify_picture_hash PRIVATE "${PROJECT_SOURCE_DIR}/core/src"
                                                                 "${PROJECT_SOURCE_DIR}/core/src/analysis")
target_link_libraries(ovt_tests_verify_picture_hash PRIVATE ovt_core_objects ovt::flags ${Catch2_TARGET})
target_compile_definitions(ovt_tests_verify_picture_hash
                           PRIVATE "OVT_VERIFY_CORRUPT_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden/h265/corrupt\"")
ovt_set_license(ovt_tests_verify_picture_hash "LGPL-2.1-or-later")

# ovt_add_verify_hash_test(<plugin id> <plugin target> [<catch2 spec>]): the plugin is built before the test runs.
function(ovt_add_verify_hash_test id target)
  set(_spec "[verify]")
  if(ARGC GREATER 2)
    set(_spec "${ARGV2}")
  endif()
  add_test(NAME verify_picture_hash_${id} COMMAND ovt_tests_verify_picture_hash "${_spec}")
  # A cache folder of the build tree, not the runner user's cache (#1539: the Mini keeps that one between runs).
  set(_env "OVT_VERIFY_PLUGIN_DIR=$<TARGET_FILE_DIR:${target}>" "OVT_VERIFY_PLUGIN=${id}"
           "OVT_CACHE_DIR=${CMAKE_CURRENT_BINARY_DIR}/ovt_test_cache_${id}")
  set_tests_properties(verify_picture_hash_${id} PROPERTIES LABELS "fast;verify;third_party;needs-plugin:${id}"
                                                            ENVIRONMENT "${_env}")
endfunction()

if(OVT_BUILD_PLUGIN_DE265 AND TARGET tp::de265)
  ovt_add_verify_hash_test(de265 ovt_plugin_de265)
  add_dependencies(ovt_tests_verify_picture_hash ovt_plugin_de265)
endif()
if(OVT_BUILD_PLUGIN_HM AND TARGET tp::hm)
  # No HM row for the damaged-slice stream ([de265-only]): HM asserts on malformed slice data (TDecSlice.cpp:255) and
  # aborts the process; untrusted streams belong to de265 (#442, Reviewer D's ruling on PR #1244). Not a SKIP.
  ovt_add_verify_hash_test(hm ovt_plugin_hm "[verify]~[de265-only]")
  add_dependencies(ovt_tests_verify_picture_hash ovt_plugin_hm)
endif()
