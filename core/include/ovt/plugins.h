// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/plugins.h
 * @brief Plugin search path, dynamic loading, static registration and listing (chapter 12 §12.3.11).
 *
 * WI-1.511 created the header with the normative rules below; WI-2.520 declares and implements the functions of
 * §12.3.11 over the analysis and metric plugin registries (chapter 07 §7.5.1, chapter 09 §9.2.2), which share
 * the one search path. Plugin entry points themselves are declared by ovt/abi/analysis_decoder_v1.h and
 * ovt/abi/metric_v1.h. Ownership (§12.3.1 rule 3): the PluginInfo / PluginList buffers are caller-owned and
 * released with ovt_buffer_free(); the string of ovt_plugins_default() is library-owned.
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

#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Adds @p dir to the front group of the search path (searched before $OVT_PLUGIN_PATH and the platform defaults),
 * for the next ovt_plugins_scan() / ovt_analysis_rescan_plugins(). Adding a directory twice keeps its first
 * position. OVT_E_INVALID_ARG for NULL or an empty string.
 */
OVT_API ovt_status ovt_plugins_add_search_path(const char* dir) OVT_NOEXCEPT;

/**
 * dlopen()s every `libovt_plugin_*` (analysis decoder) and `libovt_metric_*` (metric) file of the search path,
 * validates its one entry point and registers it. Idempotent until ovt_analysis_rescan_plugins(); thread-safe.
 * Returns OVT_OK even when files were rejected: a rejected file is logged with its ANA-PLG-* / VQ-PLUG-* code and
 * can be retried with ovt_plugins_load_file(), which reports the reason.
 */
OVT_API ovt_status ovt_plugins_scan(void) OVT_NOEXCEPT;

/**
 * Forgets the cached directory listing and scans again (chapter 07 §7.6 spelling). Plugins already registered stay
 * loaded (never unloaded before process exit); files rejected earlier are retried.
 */
OVT_API ovt_status ovt_analysis_rescan_plugins(void) OVT_NOEXCEPT;

/**
 * Loads one plugin file by @p path, whether or not it lies on the search path: `libovt_plugin_<id>` is an analysis
 * decoder, `libovt_metric_<id>` a metric plugin, any other file name is OVT_E_INVALID_ARG. On success *@p out
 * receives the plugin's PluginInfo FlatBuffer (chapter 06 §6.3; caller-owned, ovt_buffer_free()); a file that is
 * already registered succeeds without loading it again. A rejected file is OVT_E_PLUGIN with the reason as the
 * last error (ovt_last_error(): ANA-PLG-0001 for an abi_version other than the host's, ANA-PLG-0002 for an id
 * registered from another file, VQ-PLUG-0001 for a metric table that fails validation, no code for a dlopen()
 * or entry-point failure).
 */
OVT_API ovt_status ovt_plugins_load_file(const char* path, ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * Static registration of an analysis decoder for builds that link plugins directly (Android codec pack, python
 * wheel, tests): @p api is the plugin's function table (owned by the caller, immutable for the life of the
 * process) and @p origin the text shown as its path ("(built-in)" when NULL). Validated like a loaded file:
 * OVT_E_INVALID_ARG for NULL or a table that fails the §12.3.11 checks, OVT_E_PLUGIN (ANA-PLG-0002) for an id
 * that is already registered. Call it before the first scan or use so that the default order sees it.
 */
OVT_API ovt_status ovt_plugins_register_analysis_decoder(const ovt_AnalysisDecoderApi* api,
                                                         const char* origin) OVT_NOEXCEPT;

/** The same for a metric plugin table (chapter 09 §9.2.2; VQ-PLUG-0001 for a table that fails validation). */
OVT_API ovt_status ovt_plugins_register_metric(const ovt_MetricApi* api, const char* origin) OVT_NOEXCEPT;

/**
 * Every registered plugin as a PluginList FlatBuffer (chapter 06 §6.3, file_identifier "OVTP"; caller-owned):
 * analysis decoders in registration order, then metric plugins sorted by id; `search_paths` is the resolved
 * search path in order. Scans first when no scan has run. `sha256` is the hex digest of a loaded file and empty
 * for a static registration.
 */
OVT_API ovt_status ovt_plugins_list(ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * Makes @p analysis_plugin_id the default analysis plugin of @p codec (an ovt.fb.Codec value) for
 * ovt_analysis_open() with a NULL id; NULL or "" clears the setting. The id need not be registered yet: an
 * unregistered or wrong-codec id is skipped in favour of the built-in order (AV1 aom; H265 de265 > hm > ffmpeg;
 * H264 ffmpeg; then the first registered plugin for the codec, never ffmpeg_hevc; chapter 07 §7.5.1).
 * OVT_E_INVALID_ARG for an id that is not `[a-z0-9_]{1,32}`.
 */
OVT_API ovt_status ovt_plugins_set_default(uint8_t codec, const char* analysis_plugin_id) OVT_NOEXCEPT;

/**
 * The id of the plugin ovt_analysis_open() uses for @p codec with a NULL id (the order above), or NULL when no
 * registered plugin decodes it. Owned by the library for the life of the process. Scans first when needed.
 */
OVT_API const char* ovt_plugins_default(uint8_t codec) OVT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* OVT_PLUGINS_H */
