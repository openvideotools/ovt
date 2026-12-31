// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// CAMBI heat maps as OVT maps (see cambi_maps.h).

#include "metrics/vmaf/cambi_maps.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <system_error>
#include <utility>
#include <vector>

#include "ovt/cxx/log.hpp"

namespace ovt::metrics::vmaf {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kModule = "metrics";
constexpr std::string_view kDirPrefix = "ovt-cambi-";
constexpr std::string_view kMarker = ".ovt-cambi";
constexpr std::chrono::hours kStaleAfter{72};

// libvmaf 3.0.0 cambi.c g_contrast_weights: the contrast weight of difference d + 1.
constexpr std::array<int, 32> kContrastWeights = {1, 2, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8,
                                                  8, 8, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};

void warn(const std::string& message) {
  OVT_LOG(ovt::log::Level::Warn, kModule, "cambi heat maps: {}", message);
}

void fail(const std::string& message) {
  OVT_LOG(ovt::log::Level::Error, kModule, "cambi heat maps: {}", message);
}

// A path libvmaf can open: on Windows libvmaf passes the bytes to fopen() in the ANSI code page, so only ASCII is
// certain to survive.
bool path_is_safe(const fs::path& p) {
#ifdef _WIN32
  const std::string s = p.string();
  return std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80U; });
#else
  (void)p;
  return true;
#endif
}

// Removes directories of killed processes: `ovt-cambi-*` below `base` that carry the marker file and are older than
// kStaleAfter. Best effort, errors ignored.
void sweep_stale(const fs::path& base) {
  std::error_code ec;
  const auto now = fs::file_time_type::clock::now();
  for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name.rfind(kDirPrefix, 0) != 0 || !it->is_directory(ec)) {
      continue;
    }
    std::error_code e2;
    const fs::path marker = it->path() / std::string(kMarker);
    const auto when = fs::last_write_time(marker, e2);
    if (!e2 && now - when > kStaleAfter) {
      fs::remove_all(it->path(), e2);
    }
  }
}

std::string random_name() {
  std::random_device rd;
  std::array<char, 24> hex{};
  (void)std::snprintf(hex.data(), hex.size(), "%08x%08x", rd(), rd());
  return std::string(kDirPrefix) + hex.data();
}

// The directory below which the private one is made; false (logged) when it cannot be had.
bool resolve_base(const std::string& parent, fs::path& base) {
  std::error_code ec;
  base = parent.empty() ? fs::temp_directory_path(ec) : fs::path(parent);
  if (!ec) {
    fs::create_directories(base, ec);
  }
  if (ec) {
    warn("no usable directory '" + base.string() + "' (" + ec.message() + "); running without maps");
    return false;
  }
  return true;
}

enum class Made : uint8_t { Yes, Exists, Failed };

// Creates `dir` as a private directory (owner only, with the marker file; a read-only or full volume fails at the
// marker, not later in libvmaf).
Made make_private(const fs::path& dir) {
  std::error_code ec;
  const bool created = fs::create_directory(dir, ec);
  if (ec) {
    warn("cannot create '" + dir.string() + "' (" + ec.message() + "); running without maps");
    return Made::Failed;
  }
  if (!created) {
    return Made::Exists;
  }
  fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
  const std::ofstream marker(dir / std::string(kMarker));
  if (!marker) {
    warn("cannot write to '" + dir.string() + "'; running without maps");
    std::error_code rm;
    fs::remove_all(dir, rm);
    return Made::Failed;
  }
  return Made::Yes;
}

}  // namespace

std::unique_ptr<CambiHeatmapDir> CambiHeatmapDir::create(const std::string& parent) {
  fs::path base;
  if (!resolve_base(parent, base)) {
    return nullptr;
  }
  sweep_stale(base);
  for (int attempt = 0; attempt < 8; ++attempt) {
    fs::path dir = base / random_name();
    if (!path_is_safe(dir)) {
      warn("path '" + dir.string() + "' is not safe for libvmaf; running without maps");
      return nullptr;
    }
    switch (make_private(dir)) {
      case Made::Yes:
        return std::unique_ptr<CambiHeatmapDir>(new CambiHeatmapDir(std::move(dir)));
      case Made::Failed:
        return nullptr;
      case Made::Exists:
        break;  // the name exists: try another
    }
  }
  return nullptr;
}

CambiHeatmapDir::~CambiHeatmapDir() {
  std::error_code ec;
  fs::remove_all(dir_, ec);
}

std::string cambi_heatmap_file(uint32_t scale, uint32_t scaled_width, uint32_t scaled_height) {
  return "cambi_heatmap_scale_" + std::to_string(scale) + "_" + std::to_string(scaled_width) + "x" +
         std::to_string(scaled_height) + "_16b.gray";
}

std::string cambi_map_key(uint32_t scale, int64_t frame_key) {
  std::array<char, 24> digits{};
  (void)std::snprintf(digits.data(), digits.size(), "%06lld", static_cast<long long>(std::max<int64_t>(frame_key, 0)));
  return "cambi/heat" + std::to_string(scale) + "/" + digits.data() + "/" + std::to_string(1U << scale);
}

int cambi_quantisation_max(const CambiMapParams& p) noexcept {
  if (p.max_log_contrast < 0 || p.max_log_contrast > 5 || p.window_size < 0) {
    return 0;
  }
  // cambi.c: window = ((window_size * (enc_w + enc_h)) / 375) >> 4 held in a uint16; max = weight * window^2 / 4.
  const auto window = static_cast<uint16_t>(
      static_cast<uint16_t>((static_cast<unsigned>(p.window_size) * (p.enc_width + p.enc_height)) / 375U) >> 4U);
  const int weight = kContrastWeights.at(static_cast<size_t>((1U << static_cast<unsigned>(p.max_log_contrast)) - 1U));
  return weight * window * window / 4;
}

namespace {

struct Scale {
  std::ifstream in;
  uint32_t w = 0;
  uint32_t h = 0;
};

// Opens one raw file and checks it is long enough for `frames` frames (a full disk makes libvmaf write short files
// without an error). False, logged, otherwise.
bool open_scale(const fs::path& file, Scale& sc, size_t frames) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  const uint64_t need = uint64_t{sc.w} * sc.h * 2U * frames;
  if (ec || size < need) {
    fail("'" + file.string() + "' is " + (ec ? std::string("missing") : std::to_string(size)) + " instead of " +
         std::to_string(need) + " bytes (disk full, or a short write); no maps from this instance");
    return false;
  }
  sc.in.open(file, std::ios::binary);
  if (!sc.in) {
    fail("cannot open '" + file.string() + "'");
    return false;
  }
  return true;
}

bool open_scales(const fs::path& dir, const CambiMapParams& params, size_t frames,
                 std::array<Scale, kCambiScales>& scales) {
  uint32_t w = params.enc_width;
  uint32_t h = params.enc_height;
  for (uint32_t s = 0; s < kCambiScales; ++s) {
    Scale& sc = scales.at(s);
    sc.w = w;
    sc.h = h;
    if (!open_scale(dir / cambi_heatmap_file(s, w, h), sc, frames)) {
      return false;
    }
    w = (w + 1U) >> 1U;
    h = (h + 1U) >> 1U;
  }
  return true;
}

// Reads one frame of one scale (the only buffers alive are this frame's raw and float values) and puts its map.
bool put_frame_scale(Scale& sc, uint32_t scale, int64_t frame_key, int max_c, MapSink& sink, std::vector<uint16_t>& raw,
                     std::vector<float>& values) {
  const double scaling = 65535.0 / max_c;
  const size_t n = size_t{sc.w} * sc.h;
  raw.resize(n);
  sc.in.read(reinterpret_cast<char*>(raw.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
             static_cast<std::streamsize>(n * sizeof(uint16_t)));
  if (!sc.in) {
    fail("read failed for key " + std::to_string(frame_key) + " scale " + std::to_string(scale));
    return false;
  }
  values.resize(n);
  std::transform(raw.begin(), raw.end(), values.begin(),
                 [scaling](uint16_t v) { return static_cast<float>(static_cast<double>(v) / scaling); });
  sink.put(cambi_map_key(scale, frame_key), encode_ovtmap(sc.w, sc.h, static_cast<uint16_t>(1U << scale), 0, 1, 0.0F,
                                                          static_cast<float>(max_c), values));
  return true;
}

}  // namespace

bool deliver_cambi_maps(const fs::path& dir, const CambiMapParams& params, std::span<const int64_t> frame_keys,
                        MapSink& sink) {
  const int max_c = cambi_quantisation_max(params);
  if (max_c <= 0 || params.enc_width == 0 || params.enc_height == 0) {
    warn("window " + std::to_string(params.window_size) + " gives an empty quantisation range; no maps");
    return false;
  }
  std::array<Scale, kCambiScales> scales;
  if (!open_scales(dir, params, frame_keys.size(), scales)) {
    return false;
  }
  std::vector<uint16_t> raw;
  std::vector<float> values;
  for (const int64_t key : frame_keys) {
    for (uint32_t s = 0; s < kCambiScales; ++s) {
      if (!put_frame_scale(scales.at(s), s, key, max_c, sink, raw, values)) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace ovt::metrics::vmaf
