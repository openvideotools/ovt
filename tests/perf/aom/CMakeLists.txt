# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# ovt-plugin-aom analysis benchmark (chapter 14 §14.9.3 row bench_analysis_aom_gop60_1080p, issue #1822). It goes
# through the public analysis C API (tests/perf/analysis_gop.hpp) and loads the plugin from this build's directory.
# ovt_add_benchmark() is defined by tests/perf/CMakeLists.txt (WI-0.560b), which adds this directory.

if(TARGET ovt_plugin_aom)
  ovt_add_benchmark(aom bench_analysis_aom_gop60_1080p LIBRARIES ovt_core_objects ovt_schemas)
  target_compile_definitions(bench_analysis_aom_gop60_1080p
                             PRIVATE "OVT_AOM_PLUGIN_DIR=\"$<TARGET_FILE_DIR:ovt_plugin_aom>\"")
  add_dependencies(bench_analysis_aom_gop60_1080p ovt_plugin_aom)
endif()
