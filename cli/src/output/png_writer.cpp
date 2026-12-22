// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PNG output of `ovt dump` (chapter 12 §12.2.6, WI-1.507c) through VideoSurface::export_png() of libovt-render.
// SPEC-ASSUMPTION(#1223): `png` = SdrPng8 with the §12.2.18 `ovt render` defaults (tone map BT.2390, perceptual gamut
// mapping, no dither, bilinear scaler, YUV plane mode); `png16` = HdrPng16 (code values); --range replaces the
// picture's full_range before the render; a missing renderer is reported by open() and becomes exit 4.

#include "output/png_writer.h"

#include <cstdint>
#include <memory>
#include <string>

#if defined(OVT_CLI_WITH_RENDER_PROBE)
#include "ovt/render/export.h"
#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"
#endif

namespace ovt::cli {

#if defined(OVT_CLI_WITH_RENDER_PROBE)

struct PngWriter::Impl {
  std::unique_ptr<render::VideoSurface> surface;
  std::uint64_t generation = 0;
};

PngWriter::PngWriter() : impl_(std::make_unique<Impl>()) {}
PngWriter::~PngWriter() = default;

bool PngWriter::open(std::string& why) {
  impl_->surface = render::VideoSurface::create("dump");
  if (!impl_->surface) {
    why = "cannot create a VideoSurface";
    return false;
  }
  render::DisplayTarget target;  // OffscreenTexture; the export renders into a texture of the picture's own size
  target.width = 16;
  target.height = 16;
  if (!impl_->surface->init(target)) {
    why = impl_->surface->last_error();
    impl_->surface.reset();
    return false;
  }
  return true;
}

bool PngWriter::write(const ovt_Picture& pic, PngDepth depth, RangeOverride range, const std::string& path,
                      std::string& why) {
  if (!impl_->surface) {
    why = "renderer not open";
    return false;
  }
  render::Picture p;
  p.id = fb::FrameId(pic.id.decode_index, pic.id.display_index);
  p.coded_width = pic.planes[0].width;
  p.coded_height = pic.planes[0].height;
  p.crop = fb::Rect(pic.crop_x, pic.crop_y, pic.crop_w, pic.crop_h);
  p.num_planes = pic.chroma_format == 0 ? 1 : 3;
  for (std::uint8_t i = 0; i < p.num_planes; ++i) {
    const ovt_PlaneView& v = pic.planes[i];
    p.planes[i].data = v.data;
    p.planes[i].width = v.width;
    p.planes[i].height = v.height;
    p.planes[i].stride_bytes = v.stride_bytes;
    p.planes[i].sample_bytes = v.sample_bytes;
  }
  p.color = pic.color;
  if (range != RangeOverride::Auto) {
    p.color.full_range = range == RangeOverride::Full ? 1 : 0;
  }
  p.generation = ++impl_->generation;
  impl_->surface->set_frame(p);
  // §12.2.18 defaults: --tone-map bt2390 --gamut perceptual --dither off --scale bilinear --plane yuv, crop size.
  render::ViewState view;
  view.tone_map = render::ToneMap::BT2390;
  view.gamut_map = render::GamutMap::Perceptual;
  view.dither = false;
  view.downscale = render::Downscale::Bilinear;
  view.chroma_upscale = render::ChromaUpscale::Bilinear;
  view.plane_mode = 0;
  view.show_cropped = true;
  const render::ExportKind kind = depth == PngDepth::Png16 ? render::ExportKind::HdrPng16 : render::ExportKind::SdrPng8;
  if (!impl_->surface->export_png(path.c_str(), kind, &view)) {
    why = impl_->surface->last_error();
    return false;
  }
  return true;
}

#else

struct PngWriter::Impl {};

PngWriter::PngWriter() = default;
PngWriter::~PngWriter() = default;

bool PngWriter::open(std::string& why) {
  why = "built without libovt-render";
  return false;
}

bool PngWriter::write(const ovt_Picture& /*pic*/, PngDepth /*depth*/, RangeOverride /*range*/,
                      const std::string& /*path*/, std::string& why) {
  why = "built without libovt-render";
  return false;
}

#endif

}  // namespace ovt::cli
