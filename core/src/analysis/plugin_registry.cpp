// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The plugin host behind ovt/plugins.h (chapter 12 §12.3.11, §12.2.14; WI-2.520): the two registries as one
// search path and one PluginList, plus ovt_plugins_load_file() and the SHA-256 of a plugin file. The loading rules
// themselves (dlopen with RTLD_NOW | RTLD_LOCAL, exactly one entry point, abi_version, first path wins) are
// implemented by the registries (decoder_plugin_registry.cpp, metrics/host/plugin_registry.cpp).
//
// FR-GEN-007: load_file() opens the file the caller names and nothing else; nothing derived from an input stream
// reaches it.

#include "analysis/plugin_registry.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "index/source_hash.h"
#include "metrics/host/plugin_registry.h"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt_metrics_generated.h"
#include "ovt_model_generated.h"

namespace ovt::analysis::plugins {

namespace {

constexpr std::string_view kKindAnalysis = "analysis";
constexpr std::string_view kKindMetric = "metric";
constexpr std::string_view kDuplicateCode = "ANA-PLG-0002";
constexpr std::size_t kHashChunk = 1U << 16U;

// PluginInfo.grid_fields names, one per OVT_GRID_* bit in bit order (chapter 06 §6.3 CellGrid vector names; a pair
// of vectors such as mv0_x/mv0_y is one name).
constexpr std::array<std::string_view, 16> kGridFieldNames = {
    "block_id", "partition_id", "pred",    "qp",      "intra_mode_y", "intra_mode_c", "mv0",        "mv1",
    "ref0",     "ref1",         "tx_log2", "tx_type", "cbf",          "bits_x8",      "deblock_bs", "filter_idx"};

ovt::metrics::PluginRegistry& metrics() {
  return ovt::metrics::PluginRegistry::instance();
}
PluginRegistry& analysis() {
  return PluginRegistry::instance();
}

std::string hex(std::span<const uint8_t> bytes) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const uint8_t b : bytes) {
    out.push_back(kDigits[b >> 4U]);
    out.push_back(kDigits[b & 0x0FU]);
  }
  return out;
}

// PluginInfo.grid_fields: the name of each OVT_GRID_* bit that is set.
std::vector<std::string> grid_field_names(uint32_t grid_fields) {
  std::vector<std::string> names;
  for (std::size_t bit = 0; bit < kGridFieldNames.size(); ++bit) {
    if ((grid_fields & (1U << bit)) != 0U) {
      names.emplace_back(kGridFieldNames.at(bit));
    }
  }
  return names;
}

// Lower-case hex SHA-256 of a file, computed once per path and cached for the process (a loaded plugin is never
// unloaded or replaced); "" when the file cannot be read.
std::string file_sha256_hex(const std::string& path) {
  static std::mutex mutex;
  static std::map<std::string, std::string> cache;  // NOLINT(cert-err58-cpp): default construction cannot throw
  {
    const std::lock_guard lock(mutex);
    if (const auto it = cache.find(path); it != cache.end()) {
      return it->second;
    }
  }
  std::string digest;
  std::ifstream in(path, std::ios::binary);
  if (in) {
    ovt::index::Sha256 sha;
    std::vector<uint8_t> buf(kHashChunk);
    while (in) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): istream reads char
      in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
      if (const auto got = static_cast<std::size_t>(in.gcount()); got > 0) {
        sha.update(std::span<const uint8_t>(buf.data(), got));
      }
    }
    if (in.eof()) {
      digest = hex(sha.finish());
    }
  }
  const std::lock_guard lock(mutex);
  cache.emplace(path, digest);
  return digest;
}

std::string str(const char* s) {
  return s != nullptr ? std::string(s) : std::string();
}
std::string str(const flatbuffers::String* s) {
  return s != nullptr ? s->str() : std::string();
}

std::vector<std::string> plane_stage_names(uint32_t mask) {
  std::vector<std::string> names;
  for (uint32_t bit = 0; bit <= static_cast<uint32_t>(ovt::fb::PlaneStage::MAX); ++bit) {
    if ((mask & (1U << bit)) != 0U) {
      names.emplace_back(ovt::fb::EnumNamePlaneStage(static_cast<ovt::fb::PlaneStage>(bit)));
    }
  }
  return names;
}

// The optional `const char* ovt_plugin_describe(void)` of chapter 07 §7.6.3 (issue #261), for a loaded file.
std::string describe_text(void* handle) noexcept {
  if (handle == nullptr) {
    return {};
  }
  void* sym = dlsym(handle, "ovt_plugin_describe");
  if (sym == nullptr) {
    return {};
  }
  using DescribeFn = const char* (*)();
  try {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym returns the function as void*
    return str(reinterpret_cast<DescribeFn>(sym)());
  } catch (...) {
    return {};
  }
}

// The fields of one PluginInfo before packing (the object API keeps the schema order and leaves empty strings and
// vectors absent).
ovt::fb::PluginInfoT info_of(const LoadedPlugin& p) {
  ovt::fb::PluginInfoT t;
  t.id = p.id;
  t.kind = std::string(kKindAnalysis);
  t.codec = static_cast<ovt::fb::Codec>(p.caps->codec);
  t.version = str(p.caps->version);
  t.license = str(p.caps->license);
  t.abi_version = p.api->abi_version;
  t.path = p.path.empty() ? p.origin : p.path;
  t.sha256 = p.path.empty() ? std::string() : file_sha256_hex(p.path);
  t.plane_stages = plane_stage_names(p.caps->plane_stages);
  t.grid_fields = grid_field_names(p.caps->grid_fields);
  t.bit_exact = p.caps->bit_exact != 0;
  t.has_symbol_accounting = p.caps->has_symbol_accounting != 0;
  t.notes = str(p.caps->notes);
  if (const std::string describe = describe_text(p.handle); !describe.empty()) {
    t.notes += (t.notes.empty() ? "" : "\n") + describe;
  }
  return t;
}

ovt::fb::PluginInfoT info_of(const ovt::metrics::MetricPlugin& p) {
  ovt::fb::PluginInfoT t;
  t.id = p.id;
  t.kind = std::string(kKindMetric);
  t.codec = ovt::fb::Codec::Unknown;  // a metric is codec-independent (`-` in the §12.2.14 table)
  if (const ovt::fb::MetricDescriptor* d = p.descriptor(); d != nullptr) {
    t.version = str(d->version());
    t.license = str(d->license());
    t.notes = str(d->display_name());
  }
  t.abi_version = p.api->abi_version;
  t.path = p.path.empty() ? p.origin : p.path;
  t.sha256 = p.path.empty() ? std::string() : file_sha256_hex(p.path);
  return t;
}

flatbuffers::DetachedBuffer pack_info(const ovt::fb::PluginInfoT& t) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::PluginInfo::Pack(fbb, &t));
  return fbb.Release();
}

bool has_prefix(std::string_view name, std::string_view prefix) {
  return name.size() > prefix.size() && name.substr(0, prefix.size()) == prefix;
}

}  // namespace

ovt_status add_search_path(const std::string& dir) {
  const ovt_status a = analysis().add_search_path(dir);
  const ovt_status m = metrics().add_search_path(dir);
  return a != OVT_OK ? a : m;
}

ovt_status scan() {
  const ovt_status a = analysis().scan();
  const ovt_status m = metrics().scan();
  return a != OVT_OK ? a : m;
}

ovt_status rescan() {
  const ovt_status a = analysis().rescan();
  const ovt_status m = metrics().rescan();
  return a != OVT_OK ? a : m;
}

ovt_status register_metric(const ovt_MetricApi* api, std::string origin) {
  return metrics().register_builtin(api, std::move(origin));
}

std::vector<std::string> search_paths() {
  return analysis().search_paths();
}

ovt_status load_file(const std::string& path, flatbuffers::DetachedBuffer& out, LoadFailure& failure) {
  failure = {};
  const std::string name = std::filesystem::path(path).filename().string();
  if (has_prefix(name, "libovt_plugin_")) {
    const LoadedPlugin* plugin = nullptr;
    PluginRejection rejection;
    const ovt_status st = analysis().load_file(path, &plugin, &rejection);
    if (st == OVT_OK && plugin != nullptr) {
      out = pack_info(info_of(*plugin));
      return OVT_OK;
    }
    failure = {rejection.code, rejection.message};
    if (st == OVT_E_INVALID_ARG) {
      failure.message = "plugin " + path + ": file name is not libovt_plugin_<id> with id [a-z0-9_]{1,32}";
    }
    return st == OVT_OK ? OVT_E_INTERNAL : st;
  }
  if (has_prefix(name, "libovt_metric_")) {
    const ovt::metrics::MetricPlugin* plugin = nullptr;
    ovt::metrics::PluginRejection rejection;
    const ovt_status st = metrics().load_file(path, &plugin, &rejection);
    if (st == OVT_OK && plugin != nullptr) {
      out = pack_info(info_of(*plugin));
      return OVT_OK;
    }
    // The metric registry records a duplicate id without a code (chapter 9 has none); §12.3.11 names it.
    failure = {rejection.code.empty() && st == OVT_E_PLUGIN ? std::string(kDuplicateCode) : rejection.code,
               rejection.message};
    if (st == OVT_E_INVALID_ARG) {
      failure.message = "metric plugin " + path + ": file name is not libovt_metric_<id> with id [a-z0-9_]{1,32}";
    }
    return st == OVT_OK ? OVT_E_INTERNAL : st;
  }
  failure.message = "plugin " + path + ": file name is neither libovt_plugin_<id> nor libovt_metric_<id>";
  return OVT_E_INVALID_ARG;
}

flatbuffers::DetachedBuffer build_plugin_list() {
  ovt::fb::PluginListT list;
  for (const LoadedPlugin* p : analysis().plugins()) {
    list.plugins.push_back(std::make_unique<ovt::fb::PluginInfoT>(info_of(*p)));
  }
  for (const ovt::metrics::MetricPlugin* p : metrics().plugins()) {
    list.plugins.push_back(std::make_unique<ovt::fb::PluginInfoT>(info_of(*p)));
  }
  list.search_paths = search_paths();
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::PluginList::Pack(fbb, &list), "OVTP");
  return fbb.Release();
}

}  // namespace ovt::analysis::plugins
