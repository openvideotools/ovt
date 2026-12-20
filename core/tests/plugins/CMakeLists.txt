# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-2.520: the fake plugin `libovt_plugin_fake` of the WI's Produces line, built here into
# ${CMAKE_CURRENT_BINARY_DIR} (core/tests/plugins/ of the build tree): the mock plugin source with abi_version 2, so
# that the host rejects it with ANA-PLG-0001 (acceptance test 1 of `ovt plugins --check`). OVT_FAKE_PLUGIN_DIR names
# the directory for the tests that put it on --plugin-dir / $OVT_PLUGIN_PATH.

set(OVT_FAKE_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}" CACHE INTERNAL "Directory holding libovt_plugin_fake")

add_library(ovt_plugin_fake MODULE "${PROJECT_SOURCE_DIR}/core/tests/analysis/mock_plugin/mock_plugin.cpp")
target_include_directories(ovt_plugin_fake PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
target_link_libraries(ovt_plugin_fake PRIVATE ovt_schemas ovt::flags)
target_compile_definitions(ovt_plugin_fake PRIVATE "OVT_MOCK_ID=\"fake\"" OVT_MOCK_ABI_VERSION=2)
set_target_properties(
  ovt_plugin_fake
  PROPERTIES PREFIX "lib"
             OUTPUT_NAME "ovt_plugin_fake"
             SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
             LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
             C_VISIBILITY_PRESET hidden
             CXX_VISIBILITY_PRESET hidden
             VISIBILITY_INLINES_HIDDEN ON)
ovt_set_license(ovt_plugin_fake "LGPL-2.1-or-later")
