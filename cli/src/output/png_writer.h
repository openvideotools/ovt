// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PNG output of `ovt dump --png` / `--png16` (chapter 12 §12.2.6, WI-1.507c): one decoded picture rendered by
// libovt-render's offscreen VideoSurface (chapter 10 §10.8 `SdrPng8` / `HdrPng16`) with the §12.2.18 `ovt render`
// defaults as the view. The CLI links libovt-render only with OVT_CLI_WITH_RENDER_PROBE (desktop); without it every
// open() fails with "built without libovt-render" and `ovt dump` exits 4 (CLI-0012).

#ifndef OVT_CLI_OUTPUT_PNG_WRITER_H
#define OVT_CLI_OUTPUT_PNG_WRITER_H

#include <cstdint>
#include <memory>
#include <string>

#include "ovt/decode.h"

namespace ovt::cli {

enum class PngDepth : std::uint8_t { Png8, Png16 };  // --container png (SdrPng8) / png16 (HdrPng16)

// §12.2.6 --range: the signalled video range, or an override for the PNG render.
enum class RangeOverride : std::uint8_t { Auto, Full, Limited };

class PngWriter {
 public:
  PngWriter();
  ~PngWriter();
  PngWriter(const PngWriter&) = delete;
  PngWriter& operator=(const PngWriter&) = delete;
  PngWriter(PngWriter&&) = delete;
  PngWriter& operator=(PngWriter&&) = delete;

  // Creates the offscreen renderer. False with the reason when PNG output is not available on this build or host
  // (no libovt-render, no Vulkan device): the caller exits 4 with CLI-0012.
  [[nodiscard]] bool open(std::string& why);

  // Renders `pic` (crop applied, native resolution) to `path`. False with the renderer's message on failure.
  [[nodiscard]] bool write(const ovt_Picture& pic, PngDepth depth, RangeOverride range, const std::string& path,
                           std::string& why);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_PNG_WRITER_H
