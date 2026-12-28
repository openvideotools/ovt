# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later

# #1809: finish_canonical() gives the bytes ovt::model::canonicalize() gives, for every nested table the in-tree
# plugins write. Links the host's model code (LGPL-2.1-or-later) only to compare.
ovt_find_package(Catch2 SPDX "BSL-1.0" TARGETS Catch2::Catch2WithMain)

add_executable(ovt_plugin_support_tests test_canonical_nested.cpp)
target_link_libraries(ovt_plugin_support_tests PRIVATE ovt_plugin_support ovt_core_objects ovt_schemas ovt::flags
                                                       ${Catch2_TARGET})
ovt_set_license(ovt_plugin_support_tests "LGPL-2.1-or-later")
ovt_catch_discover_tests(ovt_plugin_support_tests)
