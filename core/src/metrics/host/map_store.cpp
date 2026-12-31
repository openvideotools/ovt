// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MapStore of a metrics job (see map_store.h).

#include "metrics/host/map_store.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <exception>
#include <system_error>
#include <utility>

#include "cache/atomic_file.hpp"
#include "metrics/host/job_maps.h"
#include "ovt/cxx/cache/error.hpp"
#include "ovt/cxx/log.hpp"

namespace ovt::metrics {
namespace {

constexpr std::string_view kModule = "metrics";
constexpr std::array<char, 8> kMagic = {'O', 'V', 'T', 'M', 'A', 'P', '0', '1'};

uint32_t le32(std::span<const uint8_t> b, size_t at) noexcept {
  uint32_t v = 0;
  for (size_t i = 0; i < 4; ++i) {
    v |= static_cast<uint32_t>(b[at + i]) << (8U * i);
  }
  return v;
}

float lef32(std::span<const uint8_t> b, size_t at) noexcept {
  const uint32_t bits = le32(b, at);
  float f = 0.0F;
  std::memcpy(&f, &bits, sizeof f);
  return f;
}

bool path_safe(std::string_view field) noexcept {
  if (field.empty()) {
    return false;
  }
  return std::all_of(field.begin(), field.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
  });
}

template <class T>
bool parse_number(std::string_view text, T& out) noexcept {
  if (text.empty() || text.size() > 12) {
    return false;
  }
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  return ec == std::errc{} && ptr == text.data() + text.size();
}

}  // namespace

std::optional<OvtMapHeader> parse_ovtmap(std::span<const uint8_t> image) noexcept {
  if (image.size() < kOvtMapHeaderSize || std::memcmp(image.data(), kMagic.data(), kMagic.size()) != 0) {
    return std::nullopt;
  }
  OvtMapHeader h;
  h.blocks_w = le32(image, 8);
  h.blocks_h = le32(image, 12);
  h.block_size = static_cast<uint16_t>(image[16] | (static_cast<uint32_t>(image[17]) << 8U));
  h.component = image[18];
  h.value_kind = image[19];
  h.value_min = lef32(image, 20);
  h.value_max = lef32(image, 24);
  if (h.block_size == 0 || h.blocks_w == 0 || h.blocks_h == 0 || h.component > 3 || h.value_kind > 1) {
    return std::nullopt;
  }
  if (uint64_t{h.blocks_w} * h.blocks_h > kMaxMapCells || image.size() != h.image_bytes()) {
    return std::nullopt;
  }
  return h;
}

std::optional<MapKey> parse_map_key(std::string_view key) {
  std::array<std::string_view, 4> fields{};
  size_t n = 0;
  size_t start = 0;
  for (size_t i = 0; i <= key.size(); ++i) {
    if (i == key.size() || key[i] == '/') {
      if (n == fields.size()) {
        return std::nullopt;  // a fifth field
      }
      fields.at(n++) = key.substr(start, i - start);
      start = i + 1;
    }
  }
  if (n != fields.size() || !path_safe(fields[0]) || !path_safe(fields[1])) {
    return std::nullopt;
  }
  MapKey k;
  k.metric_id = std::string(fields[0]);
  k.component = std::string(fields[1]);
  if (!parse_number(fields[2], k.pair_index) || k.pair_index < 0 || !parse_number(fields[3], k.block) || k.block == 0) {
    return std::nullopt;
  }
  return k;
}

std::filesystem::path map_spill_path(const std::filesystem::path& dir, const MapKey& key) {
  std::array<char, 48> name{};
  (void)std::snprintf(name.data(), name.size(), "f%06lld_b%u.ovtmap", static_cast<long long>(key.pair_index),
                      static_cast<unsigned>(key.block));
  return dir / key.metric_id / key.component / name.data();
}

MapStore::MapStore(std::filesystem::path spill_dir, size_t budget_bytes)
    : dir_(std::move(spill_dir)), budget_(budget_bytes) {}

void MapStore::put(const std::string& blob_id, std::vector<uint8_t> ovtmap) {
  const std::optional<OvtMapHeader> header = parse_ovtmap(ovtmap);
  std::string key = pair_map_key(blob_id, current_map_pair());
  if (!header || !parse_map_key(key)) {
    const std::scoped_lock lock(mu_);
    ++rejected_;
    OVT_LOG(ovt::log::Level::Warn, kModule, "map store: dropped a malformed map image under key {}", key);
    return;
  }
  auto bytes = std::make_shared<const std::vector<uint8_t>>(std::move(ovtmap));
  const std::scoped_lock lock(mu_);
  Entry& e = entries_[key];
  if (e.bytes) {
    resident_ -= e.bytes->size();
  } else if (e.on_disk) {
    --spilled_;  // a new image under an old key replaces the spilled one
  }
  e.header = *header;
  e.bytes = std::move(bytes);
  e.on_disk = false;  // the file, if any, is stale until the entry is spilled again
  e.last_use = ++clock_;
  resident_ += e.bytes->size();
  trim_locked();
}

// Writes the image of `key` to its §9.9.4 file below dir_; false (and a log line) when the disk refuses.
bool MapStore::spill(const std::string& key, const std::vector<uint8_t>& image) const {
  const std::optional<MapKey> k = parse_map_key(key);
  if (!k) {
    return false;  // unreachable: put() stores nothing it cannot spill
  }
  const std::filesystem::path file = map_spill_path(dir_, *k);
  try {
    std::filesystem::create_directories(file.parent_path());
    cache::write_file_atomic(file, image);
  } catch (const std::exception& ex) {
    OVT_LOG(ovt::log::Level::Warn, kModule, "map store: cannot spill {} to {}: {}; keeping every map resident", key,
            file.string(), ex.what());
    return false;
  }
  return true;
}

void MapStore::trim_locked() const {
  if (dir_.empty()) {
    return;  // nowhere to spill: the budget is not enforced rather than losing maps
  }
  while (resident_ > budget_) {
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->second.bytes && (victim == entries_.end() || it->second.last_use < victim->second.last_use)) {
        victim = it;
      }
    }
    if (victim == entries_.end()) {
      return;
    }
    Entry& e = victim->second;
    if (!e.on_disk && !spill(victim->first, *e.bytes)) {
      return;  // keep the maps rather than lose them; the budget is exceeded until the disk works again
    }
    e.on_disk = true;
    resident_ -= e.bytes->size();
    e.bytes.reset();
    ++spilled_;
  }
}

Result<std::vector<uint8_t>> MapStore::read_back_locked(const std::string& key, const Entry& e) const {
  using R = Result<std::vector<uint8_t>>;
  const std::optional<MapKey> k = parse_map_key(key);
  if (!k) {
    return R::error(OVT_E_INTERNAL, "map store: " + key + " is not a map key");  // unreachable: put() checked it
  }
  const std::filesystem::path file = map_spill_path(dir_, *k);
  std::vector<uint8_t> bytes;
  try {
    bytes = cache::read_file(file, e.header.image_bytes());
  } catch (const cache::CacheError& ex) {
    return R::error(ex.code == OVT_E_CORRUPT ? OVT_E_CORRUPT : OVT_E_IO,
                    "map store: cannot read back " + key + " from " + file.string() + ": " + ex.what());
  }
  const std::optional<OvtMapHeader> header = parse_ovtmap(bytes);
  if (!header || *header != e.header) {
    return R::error(OVT_E_CORRUPT, "map store: the spill file of " + key + " no longer matches its header");
  }
  return R::ok(std::move(bytes));
}

Result<std::shared_ptr<const std::vector<uint8_t>>> MapStore::get(const std::string& key) const {
  using R = Result<std::shared_ptr<const std::vector<uint8_t>>>;
  const std::scoped_lock lock(mu_);
  const auto it = entries_.find(key);
  if (it == entries_.end()) {
    return R::error(OVT_E_INVALID_ARG, "map store: no map stored under " + key);
  }
  Entry& e = it->second;
  e.last_use = ++clock_;
  if (!e.bytes) {
    Result<std::vector<uint8_t>> bytes = read_back_locked(key, e);
    if (!bytes) {
      return R::error(bytes.status(), bytes.message());
    }
    e.bytes = std::make_shared<const std::vector<uint8_t>>(std::move(bytes.value()));
    resident_ += e.bytes->size();
    --spilled_;
    std::shared_ptr<const std::vector<uint8_t>> out = e.bytes;
    trim_locked();  // may spill another entry, never the one just used (it is the most recent)
    return R::ok(std::move(out));
  }
  return R::ok(e.bytes);
}

std::optional<OvtMapHeader> MapStore::header(const std::string& key) const {
  const std::scoped_lock lock(mu_);
  const auto it = entries_.find(key);
  if (it == entries_.end()) {
    return std::nullopt;
  }
  return it->second.header;
}

bool MapStore::contains(const std::string& key) const {
  const std::scoped_lock lock(mu_);
  return entries_.contains(key);
}

bool MapStore::empty() const {
  const std::scoped_lock lock(mu_);
  return entries_.empty();
}

size_t MapStore::size() const {
  const std::scoped_lock lock(mu_);
  return entries_.size();
}

std::vector<std::string> MapStore::keys() const {
  const std::scoped_lock lock(mu_);
  std::vector<std::string> out;
  out.reserve(entries_.size());
  for (const auto& [key, e] : entries_) {
    out.push_back(key);
  }
  return out;
}

std::map<std::string, std::vector<uint8_t>> MapStore::all() const {
  const std::scoped_lock lock(mu_);
  std::map<std::string, std::vector<uint8_t>> out;
  for (const auto& [key, e] : entries_) {
    if (e.bytes) {
      out.emplace(key, *e.bytes);
      continue;
    }
    if (Result<std::vector<uint8_t>> bytes = read_back_locked(key, e); bytes) {
      out.emplace(key, std::move(bytes.value()));
    }
  }
  return out;
}

size_t MapStore::resident_bytes() const {
  const std::scoped_lock lock(mu_);
  return resident_;
}

size_t MapStore::spilled() const {
  const std::scoped_lock lock(mu_);
  return spilled_;
}

uint32_t MapStore::rejected() const {
  const std::scoped_lock lock(mu_);
  return rejected_;
}

}  // namespace ovt::metrics
