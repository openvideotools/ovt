// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// CAMBI heat maps as OVT maps (chapter 9 §9.5.3, §9.9.4; WI-4.307). libvmaf 3.0.0's `cambi` extractor writes its
// per-scale contrast maps to `heatmaps_path` as raw 16-bit files, one per scale (five), frame f at byte offset
// f * w_s * h_s * 2, and closes the files only when its context is closed. The libvmaf host gives a CAMBI instance
// that runs in a job (a MapSink is installed) a private directory for those files (a chunked job runs one instance per
// chunk, and two instances in one directory would overwrite each other), closes the context in finish(), and
// converts the files here to one `.ovtmap` per frame and scale on the MapSink:
//   key `cambi/heat<scale>/<pair_index:06>/<B>`, B = 2^scale, component 0, value_kind 1 (higher = more banding),
//   float32 values dequantised from libvmaf's 16-bit scaling (exact: the maximum is
//   max(contrast weight) * adjusted_window^2 / 4), value_min 0, value_max = that maximum.
// Internal header of the metrics module.
// Spec: §9.5.3 (`cambi` row), §9.9.4 and WI-4.307 (accepted spec-question #2111): in a job `heatmaps_path` is the
// directory below which OVT creates its private directory, and the raw files are deleted after the conversion.

#ifndef OVT_SRC_METRICS_VMAF_CAMBI_MAPS_H
#define OVT_SRC_METRICS_VMAF_CAMBI_MAPS_H

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "metrics/kernels/map_sink.h"

namespace ovt::metrics::vmaf {

inline constexpr uint32_t kCambiScales = 5;

// A private directory for libvmaf's raw heat map files, removed with the object (so also when the instance is
// destroyed by a cancelled or failed job). Directories of killed processes are swept by create() once they are
// older than three days.
class CambiHeatmapDir {
 public:
  // Creates `<parent>/ovt-cambi-<random>` (parent empty: the system temp directory; created when missing). nullptr,
  // with a warning logged, when the directory cannot be made or its name is not safe to hand to libvmaf: the
  // caller then runs without maps (a map fails, never the score).
  [[nodiscard]] static std::unique_ptr<CambiHeatmapDir> create(const std::string& parent);
  ~CambiHeatmapDir();
  CambiHeatmapDir(const CambiHeatmapDir&) = delete;
  CambiHeatmapDir& operator=(const CambiHeatmapDir&) = delete;
  CambiHeatmapDir(CambiHeatmapDir&&) = delete;
  CambiHeatmapDir& operator=(CambiHeatmapDir&&) = delete;
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return dir_; }

 private:
  explicit CambiHeatmapDir(std::filesystem::path dir) : dir_(std::move(dir)) {}
  std::filesystem::path dir_;
};

// What the conversion needs of the instance's options (libvmaf 3.0.0 defaults).
struct CambiMapParams {
  uint32_t enc_width = 0;  // the heat map's scale-0 size (libvmaf's enc_width/enc_height)
  uint32_t enc_height = 0;
  int window_size = 65;
  int max_log_contrast = 2;
};

// libvmaf's file name of one scale's raw map.
[[nodiscard]] std::string cambi_heatmap_file(uint32_t scale, uint32_t scaled_width, uint32_t scaled_height);

// `cambi/heat<scale>/<frame_key:06>/<2^scale>`.
[[nodiscard]] std::string cambi_map_key(uint32_t scale, int64_t frame_key);

// The value libvmaf's 16-bit maps are scaled from (0 for parameters libvmaf would divide by zero with).
[[nodiscard]] int cambi_quantisation_max(const CambiMapParams& p);

// Reads the raw files in `dir` (written for frames 0..frame_keys.size()-1, closed) one frame at a time and puts one
// map per frame and scale on `sink` under `cambi_map_key(scale, frame_keys[f])`. Returns false, with the reason
// logged, when a file is missing or shorter than the frames need (a full disk makes libvmaf write short files without
// an error); the maps already put stay.
[[nodiscard]] bool deliver_cambi_maps(const std::filesystem::path& dir, const CambiMapParams& params,
                                      std::span<const int64_t> frame_keys, MapSink& sink);

}  // namespace ovt::metrics::vmaf

#endif  // OVT_SRC_METRICS_VMAF_CAMBI_MAPS_H
