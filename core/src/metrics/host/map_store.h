// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MapStore of a metrics job (chapter 9 §9.4.7, §9.9.4; WI-3.316): the in-memory home of every per-block map the
// kernels and sidecars write during Scoring, keyed by the §9.4.7 pair key
// "<metric_id>/<component>/<pair_index:06>/<B>". It is the kernels' MapSink (map_sink.h; the hook of #385 that WI-3.316
// implements on the store), it re-keys each blob from the kernel's local decode-index key to the pair the scoring
// thread is on (job_maps.h), it keeps at most `budget_bytes` of map images resident (LRU, 256 MB by default) and spills
// the rest to
// `<spill_dir>/<metric_id>/<component>/f<pair_index:06>_b<B>.ovtmap`, the on-disk form of §9.9.4, from where get()
// reads a map back. Every header stays resident, so MetricsResult.maps can be described without touching the disk.
// Internal header of the metrics module (not installed).

#ifndef OVT_SRC_METRICS_HOST_MAP_STORE_H
#define OVT_SRC_METRICS_HOST_MAP_STORE_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "metrics/kernels/map_sink.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

// The decoded 32-byte header of an .ovtmap image (§9.4.7; ovt_MapBlobHeader of ovt/metrics.h).
struct OvtMapHeader {
  uint32_t blocks_w = 0;
  uint32_t blocks_h = 0;
  uint16_t block_size = 0;
  uint8_t component = 0;   // 0 Y, 1 U, 2 V, 3 combined
  uint8_t value_kind = 0;  // 0 higher is better, 1 lower is better
  float value_min = 0.0F;  // NaN when unknown
  float value_max = 0.0F;
  // Bytes of the whole image: the header and blocks_w * blocks_h float32 values.
  [[nodiscard]] size_t image_bytes() const noexcept {
    return kOvtMapHeaderSize + (size_t{blocks_w} * blocks_h * sizeof(float));
  }
  friend bool operator==(const OvtMapHeader&, const OvtMapHeader&) = default;
};

// The largest map grid the store accepts: 65 536 × 65 536 luma samples at B = 1 is far beyond any picture, and the
// product bounds the allocation a reader makes before it trusts the length.
inline constexpr uint64_t kMaxMapCells = uint64_t{1} << 26U;  // 64 Mi cells, 256 MiB of float32

// Decodes and checks an .ovtmap image: the "OVTMAP01" magic, a block size of at least 1, a grid of at most
// kMaxMapCells cells and a length equal to the header's. nullopt for anything else.
[[nodiscard]] std::optional<OvtMapHeader> parse_ovtmap(std::span<const uint8_t> image) noexcept;

// The four fields of a §9.4.7 map key.
struct MapKey {
  std::string metric_id;
  std::string component;  // "y", "u", "v", "all"
  int64_t pair_index = 0;
  uint32_t block = 0;
};

// Splits "<metric_id>/<component>/<pair_index>/<B>"; nullopt unless there are exactly four fields, the first two are
// non-empty and made of [A-Za-z0-9_] (so they are safe as path components) and the last two are decimal numbers.
[[nodiscard]] std::optional<MapKey> parse_map_key(std::string_view key);

// The §9.9.4 file of a map below `dir`: <metric_id>/<component>/f<pair_index:06>_b<B>.ovtmap.
[[nodiscard]] std::filesystem::path map_spill_path(const std::filesystem::path& dir, const MapKey& key);

class MapStore final : public MapSink {
 public:
  static constexpr size_t kDefaultBudgetBytes = size_t{256} << 20U;  // §9.4.7: LRU, ≤ 256 MB

  // `spill_dir` empty: nothing is spilled and the budget is not enforced (a job that must not touch the disk keeps
  // every map). The directory is created on the first spill.
  explicit MapStore(std::filesystem::path spill_dir = {}, size_t budget_bytes = kDefaultBudgetBytes);
  ~MapStore() override = default;
  MapStore(const MapStore&) = delete;
  MapStore& operator=(const MapStore&) = delete;
  MapStore(MapStore&&) = delete;
  MapStore& operator=(MapStore&&) = delete;

  // MapSink: stores `ovtmap` under the pair key of `blob_id` (job_maps.h pair_map_key with the calling thread's
  // current pair). An image parse_ovtmap() rejects is dropped and counted in rejected(). Thread-safe.
  void put(const std::string& blob_id, std::vector<uint8_t> ovtmap) override;

  // The image stored under `key`, read back from the spill file when it was evicted (and made resident again, which
  // may evict another). OVT_E_INVALID_ARG for an unknown key, OVT_E_IO when the spill file cannot be read,
  // OVT_E_CORRUPT when it no longer matches the header the store kept. Thread-safe; const because the LRU state is
  // bookkeeping, not content.
  [[nodiscard]] Result<std::shared_ptr<const std::vector<uint8_t>>> get(const std::string& key) const;

  [[nodiscard]] std::optional<OvtMapHeader> header(const std::string& key) const;
  [[nodiscard]] bool contains(const std::string& key) const;
  [[nodiscard]] bool empty() const;
  [[nodiscard]] size_t size() const;
  // Every key, in sorted order.
  [[nodiscard]] std::vector<std::string> keys() const;
  // Every image by key, spilled ones read back (not made resident). Throws nothing; a spill file that cannot be
  // read is left out. For tests and comparisons.
  [[nodiscard]] std::map<std::string, std::vector<uint8_t>> all() const;

  [[nodiscard]] size_t resident_bytes() const;
  [[nodiscard]] size_t spilled() const;     // images currently on disk only
  [[nodiscard]] uint32_t rejected() const;  // malformed images put() dropped
  [[nodiscard]] const std::filesystem::path& spill_dir() const noexcept { return dir_; }

 private:
  struct Entry {
    OvtMapHeader header;
    std::shared_ptr<const std::vector<uint8_t>> bytes;  // null while on disk only
    bool on_disk = false;
    uint64_t last_use = 0;
  };
  // Evicts the least recently used resident images while over budget. Needs mu_ held.
  void trim_locked() const;
  [[nodiscard]] bool spill(const std::string& key, const std::vector<uint8_t>& image) const;
  [[nodiscard]] Result<std::vector<uint8_t>> read_back_locked(const std::string& key, const Entry& e) const;

  std::filesystem::path dir_;
  size_t budget_;
  mutable std::mutex mu_;
  mutable std::map<std::string, Entry> entries_;
  mutable size_t resident_ = 0;
  mutable size_t spilled_ = 0;
  mutable uint64_t clock_ = 0;
  uint32_t rejected_ = 0;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_MAP_STORE_H
