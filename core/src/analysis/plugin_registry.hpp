// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The plugin host behind ovt/plugins.h (chapter 12 §12.3.11, §12.2.14; WI-2.520): one view over the analysis
// decoder registry (ovt::analysis::PluginRegistry, chapter 7 §7.5.1) and the metric plugin registry
// (ovt::metrics::PluginRegistry, chapter 9 §9.2.2), which share the search path, plus the PluginInfo / PluginList
// FlatBuffers of chapter 06 §6.3 and the SHA-256 of a loaded plugin file. Module-internal header (not installed);
// the C entry points live in core/src/api/plugins_api.cpp (§12.3.1 rule 8).

#ifndef OVT_ANALYSIS_PLUGIN_REGISTRY_HPP
#define OVT_ANALYSIS_PLUGIN_REGISTRY_HPP

#include <flatbuffers/flatbuffers.h>

#include <string>
#include <string_view>
#include <vector>

#include "ovt/abi/metric_v1.h"
#include "ovt/status.h"

namespace ovt::analysis::plugins {

// The text of ovt_plugins_register_*() for a NULL origin, and PluginInfo.path of every static registration.
inline constexpr std::string_view kBuiltInOrigin = "(built-in)";

// ovt_plugins_add_search_path: the directory is added to both registries. OVT_E_INVALID_ARG for an empty string.
ovt_status add_search_path(const std::string& dir);
// ovt_plugins_scan / ovt_analysis_rescan_plugins over both registries. The first failing status is returned.
ovt_status scan();
ovt_status rescan();

// ovt_plugins_register_metric: a metric table the caller keeps alive for the life of the process (chapter 9 §9.2.2
// register_builtin). OVT_E_INVALID_ARG when it fails validation (VQ-PLUG-0001 logged), OVT_E_PLUGIN for an id that is
// already registered.
ovt_status register_metric(const ovt_MetricApi* api, std::string origin);

// The resolved search path of chapter 12 §12.3.11 (the analysis registry's; metric plugins search the same
// directories plus $OVT_METRIC_PATH).
[[nodiscard]] std::vector<std::string> search_paths();

// Why one file was not registered: the chapter 7 §7.9 / chapter 9 §9.11.4 code ("" when the loader gave none,
// e.g. a dlopen() failure) and the logged text.
struct LoadFailure {
  std::string code;
  std::string message;
};

// ovt_plugins_load_file: loads `path` through the registry its file name selects (libovt_plugin_* analysis,
// libovt_metric_* metric; anything else is OVT_E_INVALID_ARG with `failure` describing the name) and returns the
// plugin's PluginInfo (root table, not size-prefixed) in `out`. OVT_E_PLUGIN with `failure` filled when rejected.
ovt_status load_file(const std::string& path, flatbuffers::DetachedBuffer& out, LoadFailure& failure);

// ovt_plugins_list: the PluginList of every registered plugin (analysis decoders in registration order, then
// metrics sorted by id) with the search path, finished with file_identifier "OVTP". Scans first if needed.
[[nodiscard]] flatbuffers::DetachedBuffer build_plugin_list();

}  // namespace ovt::analysis::plugins

#endif  // OVT_ANALYSIS_PLUGIN_REGISTRY_HPP
