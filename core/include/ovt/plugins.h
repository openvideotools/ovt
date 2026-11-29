// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/plugins.h
 * @brief Plugin search path, dynamic loading, static registration and listing (chapter 12 §12.3.11).
 *
 * WI-1.511 creates the header with the normative rules below; the functions of §12.3.11
 * (ovt_plugins_add_search_path, ovt_plugins_scan, ovt_analysis_rescan_plugins, ovt_plugins_load_file,
 * ovt_plugins_register_analysis_decoder, ovt_plugins_register_metric, ovt_plugins_list, ovt_plugins_set_default,
 * ovt_plugins_default) are declared, and added to core/ovt_core.map, by WI-2.520, which implements them, so that
 * no header declares a symbol the library does not export. Plugin entry points themselves are declared by
 * ovt/abi/analysis_decoder_v1.h and ovt/abi/metric_v1.h.
 *
 * Search paths, in order (chapter 07 §7.5.1, issue #212): (1) directories added through the API, (2)
 * `$OVT_PLUGIN_PATH` (set and not ending in ':' it replaces the platform defaults; a trailing ':' appends them),
 * (3) the platform defaults: macOS `<bundle>/Contents/PlugIns/ovt`, `<bundle>/Contents/PlugIns`,
 * `<exe>/../lib/ovt/plugins`, `~/Library/Application Support/ovt/plugins`, `/usr/local/lib/ovt/plugins`,
 * `/opt/homebrew/lib/ovt/plugins`; Linux `<exe>/../lib/ovt/plugins`, `$XDG_DATA_HOME/ovt/plugins`,
 * `/usr/local/lib/ovt/plugins`, `/usr/lib/ovt/plugins`, `/usr/lib64/ovt/plugins`, `/usr/lib/<multiarch>/ovt/plugins`,
 * `/app/lib/ovt/plugins` (Flatpak), `$APPDIR/usr/lib/ovt/plugins` (AppImage); Android `<nativeLibraryDir>`,
 * `<filesDir>/plugins` (chapter 13 §13.4.6).
 *
 * Loading rules: a file MUST export exactly one of ovt_analysis_decoder_v1 / ovt_metric_v1; an `abi_version`
 * other than the host's rejects the plugin with OVT_E_PLUGIN and Diagnostic ANA-PLG-0001; a second file with the
 * same id loses to the earlier one (first path wins, ANA-PLG-0002); plugins are never unloaded before process exit.
 */
#ifndef OVT_PLUGINS_H
#define OVT_PLUGINS_H

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/status.h"

#endif /* OVT_PLUGINS_H */
