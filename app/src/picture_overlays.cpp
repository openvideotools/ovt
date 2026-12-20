// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See picture_overlays.h (WI-2.481b).

#include "picture_overlays.h"

#include <cstdint>

#include "overlay/overlay_set_impl.h"  // the complete OverlaySet: set_overlays() takes ownership of a unique_ptr to it

namespace ovt::app {

ovt::render::OverlayConfig merge_host_fields(const ovt::render::OverlayConfig& modes, QPoint probe, QRect selection) {
  ovt::render::OverlayConfig cfg = modes;
  if (probe.x() >= 0 && probe.y() >= 0) {
    cfg.layers |= static_cast<std::uint32_t>(ovt::render::OverlayLayer::Probe);
    cfg.probe_x = probe.x();
    cfg.probe_y = probe.y();
  }
  if (selection.width() > 0 && selection.height() > 0) {
    cfg.layers |= static_cast<std::uint32_t>(ovt::render::OverlayLayer::SelectionRect);
    cfg.selection_rect = ovt::fb::Rect(selection.x(), selection.y(), selection.width(), selection.height());
  }
  return cfg;
}

void apply_overlays(ovt::render::VideoSurface& surface, const OverlaySnapshot& snapshot, QPoint probe,
                    QRect selection) {
  const ovt::render::OverlayConfig cfg = merge_host_fields(snapshot.config, probe, selection);
  if (cfg.layers == 0) {
    surface.set_overlays(nullptr);
    return;
  }
  ovt::render::OverlayBuilder builder(surface);
  if (snapshot.analysis != nullptr) {
    surface.set_overlays(builder.build(snapshot.analysis->data(), snapshot.analysis->size(), cfg));
  } else {
    surface.set_overlays(builder.build(nullptr, cfg));  // probe / selection only (§10.5.6 pass 12, issue #650)
  }
}

}  // namespace ovt::app
