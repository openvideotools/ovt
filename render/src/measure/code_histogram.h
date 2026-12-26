// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The code-value histogram of the visible region (chapter 4 FR-PLN-006, WI-1.471): per plane, one bin per code value
// of the plane's bit depth (256, 1024, 4096 … bins), counted over the samples of the region the view shows, with the
// limited-range markers 16 << (bd − 8) and 235 << (bd − 8) (luma) or 240 << (bd − 8) (chroma). Pure CPU code over the
// Picture's planes (the stored code values, before any range expansion or tone mapping), no libplacebo in this header,
// so the Histogram panel's model includes it without the renderer's dependencies. Exported internal symbols, as the
// view transform (pipeline/view_transform.h).

#ifndef OVT_RENDER_SRC_MEASURE_CODE_HISTOGRAM_H
#define OVT_RENDER_SRC_MEASURE_CODE_HISTOGRAM_H

#include <cstdint>
#include <vector>

#include "ovt/render/picture.h"
#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

// A half-open rectangle of whole samples [x0, x1) × [y0, y1); empty when x1 <= x0 or y1 <= y0.
struct SampleRect {
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
  [[nodiscard]] bool empty() const noexcept { return x1 <= x0 || y1 <= y0; }
  [[nodiscard]] int64_t area() const noexcept {
    return empty() ? 0 : static_cast<int64_t>(x1 - x0) * static_cast<int64_t>(y1 - y0);
  }
  bool operator==(const SampleRect&) const = default;
};

// The part of the picture a view can show, in luma samples: the crop rectangle when `show_cropped` and the crop is
// not empty, else the coded picture (§10.2.3 ViewState.show_cropped).
OVT_RENDER_API SampleRect picture_area(const Picture& pic, bool show_cropped);

// The host's "fit" placeholder resolved (§10.2.3, PictureHost): a view with zoom <= 0 gets the zoom that fits `area`
// into a viewport of vp_w × vp_h device pixels and the pan at the area's centre. Any other view is returned as is.
OVT_RENDER_API ViewState resolve_fit(const ViewState& view, int vp_w, int vp_h, const SampleRect& area);

// The luma samples of `area` that a viewport of vp_w × vp_h device pixels shows under `view` (zoom > 0; resolve the
// fit placeholder first): every sample whose footprint overlaps the viewport, partly visible edge samples included
// (ix = pan + (px − w/2) / zoom, §10.2.3). Empty for an empty viewport or when the view shows none of the area.
OVT_RENDER_API SampleRect visible_samples(const ViewState& view, int vp_w, int vp_h, const SampleRect& area);

// The range markers of FR-PLN-006 for a plane of bit depth `bit_depth`. Limited range ("video range"): low
// 16 << (bd − 8), high 235 << (bd − 8) for luma (plane 0) and 240 << (bd − 8) for chroma; below 8 bits the codes shift
// right. Full range: 0 and (1 << bd) − 1, the nominal range of full-range video.
// SPEC-ASSUMPTION(#1369): the markers follow the picture's effective range (Picture.color.full_range, which carries the
// user's colour override of WI-1.472 once that is set), and a full-range picture shows the full-range bounds.
struct RangeMarkers {
  uint32_t low = 0;
  uint32_t high = 0;
  bool full_range = false;
};
OVT_RENDER_API RangeMarkers range_markers(int plane, unsigned bit_depth, bool full_range);

struct CodeHistogram {
  int plane = -1;                // 0 Y, 1 U (Cb), 2 V (Cr); -1 when nothing was counted (no plane, empty region)
  unsigned bit_depth = 0;        // of the picture (ovt_ColorDescription.bit_depth)
  SampleRect region;             // the counted samples, in the plane's own sample grid (chroma planes subsampled)
  std::vector<uint32_t> counts;  // 1 << bit_depth bins; bin c counts the samples with code value c
  uint64_t samples = 0;          // the sum of counts: region.area()
  uint32_t peak = 0;             // the largest bin count
  RangeMarkers markers;          // of the picture's effective range (Picture.color.full_range)
};

// Counts the code values of `plane` over the luma-space region `luma` (clipped to the coded picture). A chroma plane
// counts the samples that cover the region: [floor(x0·w_c/w), ceil(x1·w_c/w)) in its own grid, as the probe maps a
// luma position to a chroma sample. Values above the bit depth's maximum (malformed input) count in the last bin.
// Returns plane == -1 for a missing plane (4:0:0 chroma, no data), a bit depth outside 1..16 or an empty region.
OVT_RENDER_API CodeHistogram code_histogram(const Picture& pic, int plane, const SampleRect& luma);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_MEASURE_CODE_HISTOGRAM_H
