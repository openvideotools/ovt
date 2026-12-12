// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/plugins.h entry points (chapter 12 §12.3.11, WI-2.520): thin noexcept wrappers over the plugin host of
// core/src/analysis/plugin_registry.cpp. A rejected plugin file leaves its ANA-PLG-* / VQ-PLUG-* Diagnostic as the
// thread's last error, which is how `ovt plugins --check` (WI-2.520b) reports it.
//
// SPEC-ASSUMPTION(#1043): the WI's Produces line names core/src/analysis/plugin_registry.cpp as the home of these
// functions; §12.3.1 rule 8 wants every exported entry point under core/src/api/. The entry points live here and
// the host logic in core/src/analysis/plugin_registry.cpp.

#include "ovt/plugins.h"

#include <flatbuffers/flatbuffers.h>

#include <string>
#include <string_view>
#include <utility>

#include "analysis/plugin_registry.hpp"
#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/status.h"

namespace {

namespace plugins = ovt::analysis::plugins;

constexpr std::string_view kModule = "analysis";
constexpr std::string_view kSpecRef = "chapter 12 §12.3.11";

template <class Fn>
ovt_status guarded(Fn&& fn) noexcept {
  return ovt::api::guarded(kModule, std::forward<Fn>(fn));
}

void zero(ovt_Buffer* out) noexcept {
  if (out != nullptr) {
    out->data = nullptr;
    out->size = 0;
  }
}

std::string origin_or_builtin(const char* origin) {
  return origin != nullptr && *origin != '\0' ? std::string(origin) : std::string(plugins::kBuiltInOrigin);
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_plugins_add_search_path(const char* dir) noexcept {
  ovt::api::clear_last_error();
  if (dir == nullptr || *dir == '\0') {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] { return plugins::add_search_path(dir); });
}

OVT_API ovt_status ovt_plugins_scan(void) noexcept {
  return guarded([] { return plugins::scan(); });
}

OVT_API ovt_status ovt_analysis_rescan_plugins(void) noexcept {
  return guarded([] { return plugins::rescan(); });
}

OVT_API ovt_status ovt_plugins_load_file(const char* path, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  zero(out);
  if (path == nullptr || *path == '\0' || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    flatbuffers::DetachedBuffer info;
    plugins::LoadFailure failure;
    const ovt_status st = plugins::load_file(path, info, failure);
    if (st != OVT_OK) {
      ovt::api::set_last_error(failure.code, failure.message, kSpecRef);
      return st;
    }
    return ovt::api::make_buffer(info.data(), info.size(), out);
  });
}

OVT_API ovt_status ovt_plugins_register_analysis_decoder(const ovt_AnalysisDecoderApi* api,
                                                         const char* origin) noexcept {
  ovt::api::clear_last_error();
  if (api == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded(
      [&] { return ovt::analysis::PluginRegistry::instance().register_builtin(api, origin_or_builtin(origin)); });
}

OVT_API ovt_status ovt_plugins_register_metric(const ovt_MetricApi* api, const char* origin) noexcept {
  ovt::api::clear_last_error();
  if (api == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] { return plugins::register_metric(api, origin_or_builtin(origin)); });
}

OVT_API ovt_status ovt_plugins_list(ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  zero(out);
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded([&] {
    const flatbuffers::DetachedBuffer list = plugins::build_plugin_list();
    return ovt::api::make_buffer(list.data(), list.size(), out);
  });
}

OVT_API ovt_status ovt_plugins_set_default(uint8_t codec, const char* analysis_plugin_id) noexcept {
  return guarded([&] {
    return ovt::analysis::PluginRegistry::instance().set_default(
        codec, analysis_plugin_id != nullptr ? std::string_view(analysis_plugin_id) : std::string_view());
  });
}

OVT_API const char* ovt_plugins_default(uint8_t codec) noexcept {
  return ovt::api::guarded_or(kModule, static_cast<const char*>(nullptr), [&]() -> const char* {
    const ovt::analysis::LoadedPlugin* p = ovt::analysis::PluginRegistry::instance().default_for(codec);
    return p != nullptr ? p->id.c_str() : nullptr;
  });
}

}  // extern "C"
