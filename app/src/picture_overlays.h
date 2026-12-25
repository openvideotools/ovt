// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Picture overlay plumbing (chapter 11 §11.3.2, chapter 10 §10.2.5; WI-2.481b): what the Picture host hands to
// VideoSurface::set_overlays. The GUI thread keeps an OverlaySnapshot (the active mode's OverlayConfig and the
// FrameAnalysis bytes of the frame on screen) in a PictureOverlayFeed; the renderer, on the render thread, reads it in
// PictureHost::synchronize() and calls apply_overlays(), which builds the set through OverlayBuilder (WI-2.437 cache)
// and merges the host's own draw-time fields (probe, selection) AFTER the mode's configuration, so they never reach
// the cache key (§10.2.5 gpu_relevant_config()).

#ifndef OVT_APP_PICTURE_OVERLAYS_H
#define OVT_APP_PICTURE_OVERLAYS_H

#include <QPoint>
#include <QRect>

#include <cstdint>
#include <memory>
#include <vector>

#include "ovt/render/overlay_set.h"
#include "ovt/render/video_surface.h"

namespace ovt::app {

struct OverlaySnapshot {
  // OverlayModes::config(); `layers` is 0 while the mode needs block data that is not resident yet.
  ovt::render::OverlayConfig config;
  // The verified FrameAnalysis FlatBuffer of the frame on screen; null when it is not resident.
  std::shared_ptr<const std::vector<std::uint8_t>> analysis;
  // Bumped on every change, so the renderer rebuilds only when something differs.
  std::uint64_t revision = 0;
};

// Anything the Picture host can read a snapshot from (PictureOverlayFeed). Read on the render thread inside
// synchronize(), while the GUI thread is blocked.
class OverlaySnapshotSource {
 public:
  OverlaySnapshotSource() = default;
  OverlaySnapshotSource(const OverlaySnapshotSource&) = delete;
  OverlaySnapshotSource& operator=(const OverlaySnapshotSource&) = delete;
  OverlaySnapshotSource(OverlaySnapshotSource&&) = delete;
  OverlaySnapshotSource& operator=(OverlaySnapshotSource&&) = delete;
  virtual ~OverlaySnapshotSource() = default;

  [[nodiscard]] virtual OverlaySnapshot overlay_snapshot() const = 0;
};

// The OverlayConfig the surface gets: `snapshot.config` with the host's probe crosshair and selection rectangle.
ovt::render::OverlayConfig merge_host_fields(const ovt::render::OverlayConfig& modes, QPoint probe, QRect selection);

// Builds the overlay set for `snapshot` plus the host's probe and selection and hands it to `surface`; with no layer
// at all (picture only, or the analysis still pending and no probe or selection) it clears the overlays.
void apply_overlays(ovt::render::VideoSurface& surface, const OverlaySnapshot& snapshot, QPoint probe, QRect selection);

}  // namespace ovt::app

#endif  // OVT_APP_PICTURE_OVERLAYS_H
