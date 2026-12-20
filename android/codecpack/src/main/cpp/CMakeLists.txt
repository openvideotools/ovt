# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# TEST-ONLY stub plugin of the codec pack skeleton (WI-0.053): libovt_plugin_stub.so, a valid analysis plugin
# (chapter 07 §7.5.1) that decodes nothing. Built only with -Povt.codecPackStub=true (codecpack/build.gradle.kts).
# Self-contained like any third-party plugin: it needs only the ABI header (FR-API-009).

cmake_minimum_required(VERSION 3.22)
project(ovt_codecpack_stub LANGUAGES C)

add_library(ovt_plugin_stub SHARED stub_plugin.c)
target_include_directories(ovt_plugin_stub PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../../../core/include")
set_target_properties(ovt_plugin_stub PROPERTIES OUTPUT_NAME "ovt_plugin_stub" C_VISIBILITY_PRESET hidden)
# §13.4.6 item 2: 16 KiB pages.
target_link_options(ovt_plugin_stub PRIVATE "-Wl,-z,max-page-size=16384")
