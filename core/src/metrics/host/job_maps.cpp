// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The map blobs of a metrics job (see job_maps.h).

#include "metrics/host/job_maps.h"

#include <array>
#include <cstdio>
#include <utility>

namespace ovt::metrics {
namespace {

thread_local int64_t t_current_pair = -1;

}  // namespace

std::string pair_map_key(const std::string& local_key, int64_t pair_index) {
  const size_t a = local_key.find('/');
  const size_t b = a == std::string::npos ? a : local_key.find('/', a + 1);
  const size_t c = b == std::string::npos ? b : local_key.find('/', b + 1);
  if (c == std::string::npos || pair_index < 0) {
    return local_key;
  }
  std::array<char, 24> digits{};
  (void)std::snprintf(digits.data(), digits.size(), "%06lld", static_cast<long long>(pair_index));
  return local_key.substr(0, b + 1) + digits.data() + local_key.substr(c);
}

CurrentMapPair::CurrentMapPair(int64_t pair_index) noexcept : previous_(std::exchange(t_current_pair, pair_index)) {}

CurrentMapPair::~CurrentMapPair() {
  t_current_pair = previous_;
}

void JobMaps::put(const std::string& blob_id, std::vector<uint8_t> ovtmap) {
  std::string key = pair_map_key(blob_id, t_current_pair);
  const std::scoped_lock lock(mu_);
  maps_[std::move(key)] = std::move(ovtmap);
}

std::map<std::string, std::vector<uint8_t>> JobMaps::take() {
  const std::scoped_lock lock(mu_);
  return std::exchange(maps_, {});
}

ScopedMapSink::ScopedMapSink(MapSink* sink) noexcept : previous_(map_sink()) {
  set_map_sink(sink);
}

ScopedMapSink::~ScopedMapSink() {
  set_map_sink(previous_);
}

}  // namespace ovt::metrics
