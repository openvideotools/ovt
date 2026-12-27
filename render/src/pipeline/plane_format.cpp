// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See plane_format.h.

#include "pipeline/plane_format.h"

#include <array>
#include <atomic>
#include <bit>
#include <span>

namespace ovt::render::detail {

namespace {

std::atomic<bool> g_force_half{false};

bool sampleable(pl_fmt fmt, std::size_t texel_size) {
  return fmt != nullptr && (fmt->caps & PL_FMT_CAP_SAMPLEABLE) != 0 && fmt->texel_size == texel_size;
}

// binary32 -> binary16, round to nearest even; the inputs here are finite and in [0, 1].
std::uint16_t float_to_half(float value) {
  const auto bits = std::bit_cast<std::uint32_t>(value);
  const std::uint32_t sign = (bits >> 16U) & 0x8000U;
  const auto exponent = static_cast<int>((bits >> 23U) & 0xFFU) - 127 + 15;
  std::uint32_t mantissa = bits & 0x7FFFFFU;
  if (exponent >= 31) {
    return static_cast<std::uint16_t>(sign | 0x7C00U);  // overflow: infinity (not reached for [0, 1])
  }
  if (exponent <= 0) {  // a half subnormal (or zero)
    if (exponent < -10) {
      return static_cast<std::uint16_t>(sign);
    }
    mantissa |= 0x800000U;  // the implicit bit
    const auto shift = static_cast<unsigned>(14 - exponent);
    std::uint32_t half = mantissa >> shift;
    const std::uint32_t rest = mantissa & ((1U << shift) - 1U);
    const std::uint32_t halfway = 1U << (shift - 1U);
    if (rest > halfway || (rest == halfway && (half & 1U) != 0)) {
      ++half;
    }
    return static_cast<std::uint16_t>(sign | half);
  }
  std::uint32_t half = (static_cast<std::uint32_t>(exponent) << 10U) | (mantissa >> 13U);
  const std::uint32_t rest = mantissa & 0x1FFFU;
  if (rest > 0x1000U || (rest == 0x1000U && (half & 1U) != 0)) {
    ++half;  // may carry into the exponent, which is the correct rounding
  }
  return static_cast<std::uint16_t>(sign | half);
}

}  // namespace

PlaneFormat plane_format(pl_gpu gpu, int sample_bytes) {
  PlaneFormat out;
  if (sample_bytes == 1) {
    pl_fmt r8 = pl_find_named_fmt(gpu, "r8");
    out.fmt = sampleable(r8, 1) ? r8 : nullptr;
    return out;
  }
  if (!g_force_half.load()) {
    pl_fmt r16 = pl_find_named_fmt(gpu, "r16");
    if (sampleable(r16, 2)) {
      out.fmt = r16;
      return out;
    }
  }
  // libplacebo names the half-float format "r16hf" ("r16f" takes 32-bit floats from the host).
  pl_fmt r16f = pl_find_named_fmt(gpu, "r16hf");
  if (sampleable(r16f, 2)) {
    out.fmt = r16f;
    out.half = true;
  }
  return out;
}

bool r16_unorm_available(pl_gpu gpu) {
  return sampleable(pl_find_named_fmt(gpu, "r16"), 2);
}

std::uint16_t unorm16_to_half(std::uint16_t code) {
  return float_to_half(static_cast<float>(code) / 65535.0F);
}

namespace {

// The codes of pictures up to kHalfFallbackMaxBits, the only ones this path takes, by table.
const std::array<std::uint16_t, 2048>& half_table() {
  static const std::array<std::uint16_t, 2048> table = [] {
    std::array<std::uint16_t, 2048> t{};
    for (std::size_t c = 0; c < t.size(); ++c) {
      t.at(c) = unorm16_to_half(static_cast<std::uint16_t>(c));
    }
    return t;
  }();
  return table;
}

}  // namespace

void convert_unorm16_to_half(const void* data, std::size_t stride_bytes, std::uint32_t width, std::uint32_t height,
                             std::vector<std::uint16_t>& out) {
  out.resize(static_cast<std::size_t>(width) * height);
  if (out.empty()) {
    return;
  }
  const std::array<std::uint16_t, 2048>& table = half_table();
  // The last row needs only its own samples, not the whole stride.
  const std::size_t size =
      (static_cast<std::size_t>(height - 1U) * stride_bytes) + (2U * static_cast<std::size_t>(width));
  const std::span<const unsigned char> bytes(static_cast<const unsigned char*>(data), size);
  std::size_t o = 0;
  for (std::uint32_t y = 0; y < height; ++y) {
    const std::span<const unsigned char> row = bytes.subspan(static_cast<std::size_t>(y) * stride_bytes, 2U * width);
    for (std::uint32_t x = 0; x < width; ++x) {
      // Little-endian samples (§10.2.1), read bytewise: rows need not be 2-byte aligned.
      const auto lo = static_cast<std::uint16_t>(row[2U * x]);
      const auto hi = static_cast<std::uint16_t>(row[(2U * x) + 1U]);
      const auto code = static_cast<std::uint16_t>(lo | (hi << 8U));
      out[o++] = code < table.size() ? table[code] : unorm16_to_half(code);
    }
  }
}

void force_half_planes_for_test(bool force) {
  g_force_half.store(force);
}

}  // namespace ovt::render::detail
