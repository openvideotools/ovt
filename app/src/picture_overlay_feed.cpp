// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See picture_overlay_feed.h (WI-2.481b).

#include "picture_overlay_feed.h"

#include <cstddef>
#include <memory>
#include <utility>

#include "ovt/render/overlay_set.h"

namespace ovt::app {

void PictureOverlayFeed::setModes(OverlayModes* modes) {
  if (modes == modes_) {
    return;
  }
  if (modes_ != nullptr) {
    disconnect(modes_, nullptr, this, nullptr);
  }
  modes_ = modes;
  if (modes_ != nullptr) {
    connect(modes_, &OverlayModes::changed, this, [this] { refresh(); });
  }
  Q_EMIT sourcesChanged();
  refresh();
}

void PictureOverlayFeed::setStore(FrameAnalysisStore* store) {
  if (store == store_) {
    return;
  }
  if (store_ != nullptr) {
    disconnect(store_, nullptr, this, nullptr);
  }
  store_ = store;
  requested_index_ = -1;
  if (store_ != nullptr) {
    connect(store_, &FrameAnalysisStore::arrived, this, [this](FrameId frame) {
      if (frame.decode_index == frame_index_) {
        refresh();
      }
    });
  }
  Q_EMIT sourcesChanged();
  refresh();
}

void PictureOverlayFeed::setFrameDecodeIndex(int index) {
  if (index == frame_index_) {
    return;
  }
  frame_index_ = index;
  Q_EMIT sourcesChanged();
  refresh();
}

void PictureOverlayFeed::refresh() {
  OverlaySnapshot next;
  next.revision = snapshot_.revision;
  if (modes_ != nullptr) {
    next.config = modes_->config();
    const bool needs = overlayPresets().at(static_cast<std::size_t>(modes_->mode() - 1)).needs_analysis;
    if (needs && next.config.layers != 0) {
      FrameId frame;
      frame.decode_index = frame_index_;
      if (store_ != nullptr && frame_index_ >= 0) {
        next.analysis = store_->bytes(frame);
        if (next.analysis == nullptr && requested_index_ != frame_index_) {
          requested_index_ = frame_index_;
          store_->requestIfAuto(frame);  // Auto-analyse off: the band says "press A" (§11.4.2)
        }
      }
      if (next.analysis == nullptr) {
        next.config.layers = 0;  // keep the picture, no block overlays until the analysis is there
      }
    }
  }
  const auto same = [](const ovt::render::OverlayConfig& a, const ovt::render::OverlayConfig& b) {
    return a.layers == b.layers && a.heatmap == b.heatmap && a.lut == b.lut && a.heatmap_alpha == b.heatmap_alpha &&
           a.heatmap_min == b.heatmap_min && a.heatmap_max == b.heatmap_max && a.label == b.label &&
           a.label_zoom_threshold == b.label_zoom_threshold && a.mv_scale == b.mv_scale && a.mv_min_px == b.mv_min_px &&
           a.line_px == b.line_px && a.cvd_palette == b.cvd_palette && a.highlight_class == b.highlight_class;
  };
  if (same(next.config, snapshot_.config) && next.analysis == snapshot_.analysis) {
    return;
  }
  next.revision = snapshot_.revision + 1;
  snapshot_ = std::move(next);
  Q_EMIT snapshotChanged();
}

}  // namespace ovt::app
