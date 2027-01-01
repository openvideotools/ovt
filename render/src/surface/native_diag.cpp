// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1989 (debug tests only, log only): see native_diag.h. Remove it once #1989 is fixed.

#include "surface/native_diag.h"

#include <libplacebo/tone_mapping.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace ovt::render::detail {

namespace {

// No commas and no '=' between digits in the words: the device test takes "<x>,<y>=<r>,<g>,<b>" from the readback
// line, and these words come after it.
constexpr std::size_t kDescriptionChars = 40;

std::string hex_bytes(const std::array<std::uint8_t, 32>& bytes, std::size_t n) {
  std::string out;
  std::array<char, 3> b{};
  for (std::size_t i = 0; i < n && i < bytes.size(); ++i) {
    static_cast<void>(std::snprintf(b.data(), b.size(), "%02x", static_cast<unsigned>(bytes.at(i))));
    out += b.data();
  }
  return out;
}

// One texel of `tex` at (x, y), as hex bytes; "nr" when it cannot be read back.
std::string texel_hex(pl_gpu gpu, pl_tex tex, int x, int y) {
  if (tex == nullptr || !tex->params.host_readable || tex->params.format == nullptr) {
    return "nr";
  }
  const std::size_t texel = tex->params.format->texel_size;
  std::array<std::uint8_t, 32> buf{};
  if (texel == 0 || texel > buf.size()) {
    return "nr";
  }
  x = std::clamp(x, 0, std::max(tex->params.w - 1, 0));
  y = std::clamp(y, 0, std::max(tex->params.h - 1, 0));
  struct pl_tex_transfer_params tp = {};
  tp.tex = tex;
  tp.rc = pl_rect3d{x, y, 0, x + 1, y + 1, 1};
  tp.row_pitch = texel;
  tp.ptr = buf.data();
  if (!pl_tex_download(gpu, &tp)) {
    return "fail";
  }
  return hex_bytes(buf, texel);
}

// The source position (luma samples) under window pixel (px, py): the inverse of the crop mapping.
bool source_at(const NativeDiagDraw& draw, int px, int py, float& sx, float& sy) {
  const pl_rect2df& crop = draw.target->crop;
  const float cw = crop.x1 - crop.x0;
  const float ch = crop.y1 - crop.y0;
  if (cw == 0.0F || ch == 0.0F) {
    return false;
  }
  const float fx = (static_cast<float>(px) + 0.5F - crop.x0) / cw;
  const float fy = (static_cast<float>(py) + 0.5F - crop.y0) / ch;
  if (fx < 0.0F || fx >= 1.0F || fy < 0.0F || fy >= 1.0F) {
    return false;
  }
  sx = draw.src.x0 + fx * (draw.src.x1 - draw.src.x0);
  sy = draw.src.y0 + fy * (draw.src.y1 - draw.src.y0);
  return true;
}

std::string planes_words(const NativeDiagDraw& draw, const std::vector<ReadbackPoint>& points) {
  std::string out = "planes[";
  const pl_tex luma = draw.image->num_planes > 0 ? draw.image->planes[0].texture : nullptr;
  for (std::size_t i = 0; i < points.size(); ++i) {
    out += i == 0 ? "" : " ";
    float sx = 0.0F;
    float sy = 0.0F;
    if (luma == nullptr || !source_at(draw, points[i].x, points[i].y, sx, sy)) {
      out += "out";
      continue;
    }
    for (int p = 0; p < draw.image->num_planes; ++p) {
      const pl_tex tex = draw.image->planes[p].texture;
      out += p == 0 ? "" : "/";
      if (tex == nullptr) {
        out += "none";
        continue;
      }
      // Each plane's texels over the luma plane's (4:2:0 chroma is half as wide and high).
      const float kx = static_cast<float>(tex->params.w) / static_cast<float>(std::max(luma->params.w, 1));
      const float ky = static_cast<float>(tex->params.h) / static_cast<float>(std::max(luma->params.h, 1));
      out += texel_hex(draw.gpu, tex, static_cast<int>(std::floor(sx * kx)), static_cast<int>(std::floor(sy * ky)));
    }
  }
  return out + "]";
}

// The render errors `renderer` has cached (features it turned off after a failure), as "<name>:<hex>/<hooks>".
std::string errors_word(pl_renderer renderer, const char* name) {
  const struct pl_render_errors e = pl_renderer_get_errors(renderer);
  std::array<char, 48> b{};
  static_cast<void>(
      std::snprintf(b.data(), b.size(), "%s:%x/%d", name, static_cast<unsigned>(e.errors), e.num_disabled_hooks));
  return b.data();
}

// pl_render_image of the draw into `twin` with `params`, then the points as "r/g/b" (no commas, see above). With
// `signatures`, the passes' shader signatures follow as " s:<sig>.<sig>…" (#1989: tells a different code path from
// different resources behind the same one).
std::string twin_words(const NativeDiagDraw& draw, const std::vector<ReadbackPoint>& points, pl_tex twin,
                       pl_renderer renderer, const struct pl_render_params& params, const char* name,
                       bool signatures = false, std::vector<std::array<int, 3>>* values = nullptr,
                       const struct pl_frame* image = nullptr) {
  std::string out = std::string(name) + "[";
  struct pl_frame t = *draw.target;
  t.num_planes = 1;
  t.planes[0] = pl_plane{};
  t.planes[0].texture = twin;
  t.planes[0].components = 4;
  t.planes[0].component_mapping[0] = 0;
  t.planes[0].component_mapping[1] = 1;
  t.planes[0].component_mapping[2] = 2;
  t.planes[0].component_mapping[3] = 3;
  t.overlays = nullptr;  // the picture alone
  t.num_overlays = 0;
  const std::array<float, 4> clear = {0.0F, 0.0F, 0.0F, 0.0F};  // what no draw leaves
  pl_tex_clear(draw.gpu, twin, clear.data());
  struct pl_render_params rp = params;
  std::vector<std::uint32_t> sigs;
  if (signatures) {
    rp.info_priv = &sigs;
    rp.info_callback = [](void* priv, const struct pl_render_info* info) {
      if (info != nullptr && info->pass != nullptr) {
        static_cast<std::vector<std::uint32_t>*>(priv)->push_back(
            static_cast<std::uint32_t>(info->pass->signature & 0xffffffffU));
      }
    };
  }
  if (!pl_render_image(renderer, image != nullptr ? image : draw.image, &t, &rp)) {
    return out + "fail]";
  }
  for (std::size_t i = 0; i < points.size(); ++i) {
    out += i == 0 ? "" : " ";
    const ReadbackPoint& p = points[i];
    if (p.x < 0 || p.y < 0 || p.x >= twin->params.w || p.y >= twin->params.h) {
      out += "out";
      continue;
    }
    const std::string hex = texel_hex(draw.gpu, twin, p.x, p.y);
    if (hex.size() != 8) {
      out += hex;
      continue;
    }
    const auto byte = [&hex](std::size_t at) {
      return static_cast<int>(std::strtoul(hex.substr(at, 2).c_str(), nullptr, 16));
    };
    const std::array<int, 3> rgb = {byte(0), byte(2), byte(4)};
    if (values != nullptr) {
      values->resize(points.size(), {-1, -1, -1});
      values->at(i) = rgb;
    }
    out += std::to_string(rgb[0]) + "/" + std::to_string(rgb[1]) + "/" + std::to_string(rgb[2]);
  }
  if (signatures) {
    out += " s:";
    std::array<char, 12> b{};
    for (std::size_t i = 0; i < sigs.size(); ++i) {
      static_cast<void>(std::snprintf(b.data(), b.size(), "%s%08x", i == 0 ? "" : ".", static_cast<unsigned>(sigs[i])));
      out += b.data();
    }
  }
  return out + "]";
}

// A channel more than this apart between the live renderer's twin and a fresh renderer's draw is a suspect draw:
// the device test's drawnRight tolerance (REFERENCE_TOLERANCE), well above the ±1 real GPUs show between variants.
constexpr int kSuspectTolerance = 12;

bool suspect_between(const std::vector<std::array<int, 3>>& a, const std::vector<std::array<int, 3>>& b) {
  if (a.size() != b.size()) {
    return true;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    for (std::size_t c = 0; c < 3; ++c) {
      if (std::abs(a[i].at(c) - b[i].at(c)) > kSuspectTolerance) {
        return true;
      }
    }
  }
  return false;
}

std::atomic<bool> g_force_suspect{false};

constexpr int kReuseDraws = 8;

// #1989: a new renderer's first draw of the frame is the reference; it then draws the frame kReuseDraws times more
// ("same": its pool textures reused, so invalidated and drawn again each time, 1+8 draws). Then kReuseDraws draws
// alternate the source crop, narrowed by 2 luma samples at the right edge, and the full one ("alt": the intermediates
// change size, so they are recreated each time). A narrow draw is compared with a first narrow draw made before them
// (the narrow picture is rescaled, so a point near a patch edge may move), a full one with the reference. Counts the
// draws more than kSuspectTolerance off, as "reuse[same:<n>/8 alt:<narrow n>/4+<full n>/4 ms=<time>]". The live
// renderer is untouched; a count above 0 reproduces the fault on demand.
std::string reuse_words(const NativeDiagDraw& draw, const std::vector<ReadbackPoint>& points, pl_tex twin,
                        const struct pl_render_params& params) {
  const auto start = std::chrono::steady_clock::now();
  pl_renderer rr = pl_renderer_create(draw.gpu->log, draw.gpu);
  if (rr == nullptr) {
    return "reuse[none]";
  }
  const auto draw_values = [&](const struct pl_frame* image) {
    std::vector<std::array<int, 3>> v;
    static_cast<void>(twin_words(draw, points, twin, rr, params, "r", false, &v, image));
    return v;
  };
  const std::vector<std::array<int, 3>> first = draw_values(nullptr);
  int same = 0;
  for (int i = 0; i < kReuseDraws; ++i) {
    same += suspect_between(first, draw_values(nullptr)) ? 1 : 0;
  }
  struct pl_frame narrow = *draw.image;
  narrow.crop.x1 -= 2.0F;
  const std::vector<std::array<int, 3>> first_narrow = draw_values(&narrow);
  int alt_narrow = 0;
  int alt_full = 0;
  for (int i = 0; i < kReuseDraws; ++i) {
    if (i % 2 == 0) {
      alt_narrow += suspect_between(first_narrow, draw_values(&narrow)) ? 1 : 0;
    } else {
      alt_full += suspect_between(first, draw_values(nullptr)) ? 1 : 0;
    }
  }
  pl_renderer_destroy(&rr);
  const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  const std::string half = "/" + std::to_string(kReuseDraws / 2);
  return "reuse[same:" + std::to_string(same) + "/" + std::to_string(kReuseDraws) +
         " alt:" + std::to_string(alt_narrow) + half + "+" + std::to_string(alt_full) + half +
         " ms=" + std::to_string(ms) + "]";
}

}  // namespace

void native_diag_force_suspect_for_test(bool on) {
  g_force_suspect.store(on, std::memory_order_relaxed);
}

bool native_diag_switch_on() {
#if defined(__ANDROID__)
  std::array<char, PROP_VALUE_MAX> value{};
  return __system_property_get("debug.ovt.native_diag", value.data()) > 0 && std::strcmp(value.data(), "1") == 0;
#else
  const char* value = std::getenv("OVT_RENDER_NATIVE_DIAG");  // NOLINT(concurrency-mt-unsafe): read once per window
  return value != nullptr && std::strcmp(value, "1") == 0;
#endif
}

void NativeDiagPasses::attach(struct pl_render_params& params) {
  passes_.clear();
  params.info_callback = &NativeDiagPasses::on_pass;
  params.info_priv = this;
}

void NativeDiagPasses::on_pass(void* priv, const struct pl_render_info* info) {
  auto* self = static_cast<NativeDiagPasses*>(priv);
  if (self == nullptr || info == nullptr) {
    return;
  }
  std::string description = "-";
  std::uint64_t signature = 0;
  if (info->pass != nullptr) {
    signature = info->pass->signature;
    if (info->pass->shader != nullptr && info->pass->shader->description != nullptr) {
      description = info->pass->shader->description;
    }
  }
  description = description.substr(0, kDescriptionChars);
  std::replace(description.begin(), description.end(), ',', '+');
  std::replace(description.begin(), description.end(), '=', ':');
  std::array<char, 24> head{};
  static_cast<void>(std::snprintf(head.data(), head.size(),
                                  "%c%d:%08x:", info->stage == PL_RENDER_STAGE_BLEND ? 'B' : 'F', info->index,
                                  static_cast<unsigned>(signature & 0xffffffffU)));
  self->passes_.push_back(std::string(head.data()) + description);
}

std::string NativeDiagPasses::words() const {
  std::string out = "passes=" + std::to_string(passes_.size()) + "[";
  for (std::size_t i = 0; i < passes_.size(); ++i) {
    out += (i == 0 ? "" : ";") + passes_[i];
  }
  return out + "]";
}

std::string native_diag_run(const NativeDiagDraw& draw, const std::vector<ReadbackPoint>& points, pl_tex& twin) {
  if (draw.gpu == nullptr || draw.renderer == nullptr || draw.image == nullptr || draw.target == nullptr ||
      draw.params == nullptr || draw.width <= 0 || draw.height <= 0) {
    return "none";
  }
  std::string out = planes_words(draw, points);
  struct pl_tex_params tp = {};
  tp.w = draw.width;
  tp.h = draw.height;
  tp.format = pl_find_named_fmt(draw.gpu, "rgba8");
  tp.renderable = true;
  tp.host_readable = true;
  if (tp.format == nullptr || !pl_tex_recreate(draw.gpu, &twin, &tp)) {
    return out + " twin[none]";
  }
  struct pl_render_params base = *draw.params;
  base.info_callback = nullptr;
  base.info_priv = nullptr;
  out += " errors[" + errors_word(draw.renderer, "live") + "]";
  std::vector<std::array<int, 3>> twin_values;
  out += " " + twin_words(draw, points, twin, draw.renderer, base, "twin", true, &twin_values);

  struct pl_render_params v = base;
  v.dither_params = nullptr;
  out += " " + twin_words(draw, points, twin, draw.renderer, v, "nodither");
  v = base;
  v.deband_params = nullptr;
  out += " " + twin_words(draw, points, twin, draw.renderer, v, "nodeband");
  v = base;
  v.upscaler = nullptr;
  v.downscaler = nullptr;
  v.plane_upscaler = nullptr;
  v.plane_downscaler = nullptr;
  out += " " + twin_words(draw, points, twin, draw.renderer, v, "noscale");
  v = base;
  struct pl_color_map_params cmap =
      base.color_map_params != nullptr ? *base.color_map_params : pl_color_map_default_params;
  cmap.tone_mapping_function = &pl_tone_map_clip;
  v.color_map_params = &cmap;
  out += " " + twin_words(draw, points, twin, draw.renderer, v, "clip");
  v = base;
  v.lut = nullptr;
  out += " " + twin_words(draw, points, twin, draw.renderer, v, "nolut");
  // #1989: a new renderer, drawn twice. "fresh" right and "fresh2" wrong means reuse inside one renderer goes wrong;
  // both right means the live renderer's state from before is what is wrong.
  pl_renderer fresh = pl_renderer_create(draw.gpu->log, draw.gpu);
  std::vector<std::array<int, 3>> fresh_values;
  if (fresh == nullptr) {
    out += " fresh[none]";
  } else {
    out += " " + twin_words(draw, points, twin, fresh, base, "fresh", true, &fresh_values);
    out += " " + twin_words(draw, points, twin, fresh, base, "fresh2", true);
    out += " errors[" + errors_word(fresh, "fresh") + "]";
    pl_renderer_destroy(&fresh);
  }
  // Only on a suspect draw (the live renderer's twin off a fresh renderer's by more than kSuspectTolerance), and then
  // "suspect" is in the words, which fails the device test (Reviewer D): lowbit changes the live renderer (its pool
  // textures recreated in a low-bit format), so a clean renderer is never touched and a cure can't hide a fault.
  // Right here with twin's signatures unchanged points at the pool; still wrong at the scaler LUTs or the programs.
  out += " " + reuse_words(draw, points, twin, base);
  const bool compared = !fresh_values.empty();  // no fresh renderer: nothing to compare with
  const bool suspect =
      g_force_suspect.load(std::memory_order_relaxed) || (compared && suspect_between(twin_values, fresh_values));
  if (suspect) {
    v = base;
    v.force_low_bit_depth_fbos = true;
    out += " suspect " + twin_words(draw, points, twin, draw.renderer, v, "lowbit", true);
  }
  return out;
}

}  // namespace ovt::render::detail
