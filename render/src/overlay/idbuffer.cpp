// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Id buffer, asynchronous readback and probe sample windows (chapter 10 §10.5.7; WI-2.435 steps 1-4 and 6).

#include "overlay/idbuffer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>

namespace ovt::render::detail {
namespace {

// What to download for the rect `rc` of a texture: `tex` over `rc`, whose first texel is texture texel (x0, y0).
struct Staged {
  pl_tex tex = nullptr;
  pl_rect3d rc = {};
  int x0 = 0;
  int y0 = 0;
};

// The pinned libplacebo 7.349 passes a transfer rect's end coordinates as the Vulkan copy extent (upstream later uses
// pl_rect_w/h), so a download whose rect does not start at (0, 0) reads the wrong texels: MoltenVK returned the
// sample 63 codes off, and the copy can run past the buffer (issue #715). A sub-rect is therefore blitted to `scratch`
// at the origin first; a texture that cannot be blitted is downloaded from the origin up to the rect's far corner
// instead.
Staged stage_rect(pl_gpu gpu, pl_tex tex, const pl_rect3d& rc, pl_tex& scratch) {
  if (rc.x0 == 0 && rc.y0 == 0) {
    return {tex, rc, 0, 0};
  }
  const int w = rc.x1 - rc.x0;
  const int h = rc.y1 - rc.y0;
  if (tex->params.blit_src) {
    struct pl_tex_params p = {};
    p.w = w;
    p.h = h;
    p.format = tex->params.format;
    p.blit_dst = true;
    p.host_readable = true;
    if (pl_tex_recreate(gpu, &scratch, &p)) {
      struct pl_tex_blit_params b = {};
      b.src = tex;
      b.dst = scratch;
      b.src_rc = rc;
      b.dst_rc = {0, 0, 0, w, h, 1};
      b.sample_mode = PL_TEX_SAMPLE_NEAREST;
      pl_tex_blit(gpu, &b);
      return {scratch, {0, 0, 0, w, h, 1}, rc.x0, rc.y0};
    }
  }
  return {tex, {0, 0, 0, rc.x1, rc.y1, 1}, 0, 0};
}

}  // namespace

IdBuffer::IdBuffer(pl_gpu gpu) : gpu_(gpu), sync_(!gpu->glsl.vulkan) {}

IdBuffer::~IdBuffer() {
  for (Readback& r : slots_) {
    pl_buf_destroy(gpu_, &r.buf);
  }
  pl_tex_destroy(gpu_, &tex_);
  pl_tex_destroy(gpu_, &scratch_);
}

bool IdBuffer::begin(int w, int h, std::string& err) {
  // R32UI; on GL RGBA8 holding the id's 4 little-endian bytes, the readback GLES always has (PassDialect::id_output,
  // SPEC-ASSUMPTION(#1530)).
  const char* name = gpu_->glsl.vulkan ? "r32u" : "rgba8";
  pl_fmt fmt = pl_find_named_fmt(gpu_, name);
  constexpr auto kNeeded = static_cast<enum pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE);
  if (fmt == nullptr || (fmt->caps & kNeeded) != kNeeded) {
    err = std::string("id buffer format ") + name + " is not renderable and host-readable";
    return false;
  }
  struct pl_tex_params params = {};
  params.w = w;
  params.h = h;
  params.format = fmt;
  params.renderable = true;
  params.host_readable = true;
  params.blit_dst = true;                                     // pl_tex_clear_ex
  params.blit_src = (fmt->caps & PL_FMT_CAP_BLITTABLE) != 0;  // region readback (stage_rect)
  if (!pl_tex_recreate(gpu_, &tex_, &params)) {
    err = "pl_tex_recreate failed for the id buffer";
    return false;
  }
  // SPEC-ASSUMPTION(#712): §10.5.1 clears to 0 (the WI note says 0xFFFFFFFF); 0 is "no id" as fills write block_id + 1.
  // GL: RGBA8 is cleared with glClearColor; libplacebo would clear an integer texture with glClearColorIuiEXT, which
  // GLES lacks. The clear covers the whole texture, so no id survives outside the picture after a pan.
  union pl_clear_color none = {};
  none.u[0] = kIdNone;
  pl_tex_clear_ex(gpu_, tex_, none);
  return true;
}

void IdBuffer::poll() {
  for (size_t i = 0; i < slots_.size(); ++i) {
    Readback& r = slots_.at(i);
    if (r.pending && !pl_buf_poll(gpu_, r.buf, 0)) {
      r.pending = false;
      if (r.seq >= valid_from_ && (latest_ < 0 || r.seq > slots_.at(static_cast<size_t>(latest_)).seq)) {
        latest_ = static_cast<int>(i);
      }
    }
  }
}

void IdBuffer::readback() {
  if (tex_ == nullptr) {
    return;
  }
  if (sync_) {
    sync_ready_ = true;  // lookup() reads the texel it is asked for
    return;
  }
  poll();
  Readback* free = nullptr;
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (static_cast<int>(i) != latest_ && !slots_.at(i).pending) {
      free = &slots_.at(i);
      break;
    }
  }
  if (free == nullptr) {
    return;  // both buffers busy or holding the current result: skip this frame
  }
  const int tw = tex_->params.w;
  const int th = tex_->params.h;
  Readback r = *free;
  pl_rect3d want = {0, 0, 0, tw, th, 1};
  if (region_) {
    r.cx = std::clamp(cursor_x_, 0, tw - 1);
    r.cy = std::clamp(cursor_y_, 0, th - 1);
    want = {r.cx, r.cy, 0, r.cx + 1, r.cy + 1, 1};
  }
  const Staged st = stage_rect(gpu_, tex_, want, scratch_);
  r.x0 = st.x0;
  r.y0 = st.y0;
  r.w = st.rc.x1 - st.rc.x0;
  r.h = st.rc.y1 - st.rc.y0;
  const size_t size = static_cast<size_t>(r.w) * static_cast<size_t>(r.h) * sizeof(uint32_t);
  if (r.buf == nullptr || r.buf->params.size != size) {
    pl_buf_destroy(gpu_, &r.buf);
    struct pl_buf_params bp = {};
    bp.size = size;
    bp.host_readable = true;
    r.buf = pl_buf_create(gpu_, &bp);
    if (r.buf == nullptr) {
      *free = Readback{};
      return;
    }
  }
  struct pl_tex_transfer_params tp = {};
  tp.tex = st.tex;
  tp.rc = st.rc;
  tp.row_pitch = static_cast<size_t>(r.w) * sizeof(uint32_t);
  tp.buf = r.buf;
  if (!pl_tex_download(gpu_, &tp)) {
    *free = r;
    free->pending = false;
    free->seq = 0;
    return;
  }
  r.seq = ++seq_;
  r.pending = true;
  *free = r;
}

void IdBuffer::invalidate() {
  sync_ready_ = false;
  latest_ = -1;
  valid_from_ = seq_ + 1;
}

uint32_t IdBuffer::lookup(int px, int py) {
  if (sync_) {
    // GL: the texel under the cursor, read now with glReadPixels into host memory (the id buffer still holds the last
    // frame's ids). RGBA8 holds the id's little-endian bytes, so the 4 bytes read are the uint32. Render thread only,
    // with the context current (VideoSurface::pick).
    if (!sync_ready_ || tex_ == nullptr || px < 0 || py < 0 || px >= tex_->params.w || py >= tex_->params.h) {
      return kIdNone;
    }
    static_assert(std::endian::native == std::endian::little, "the RGBA8 bytes are read as a little-endian uint32");
    uint32_t id = kIdNone;
    struct pl_tex_transfer_params tp = {};
    tp.tex = tex_;
    tp.rc = {px, py, 0, px + 1, py + 1, 1};
    tp.row_pitch = sizeof(id);
    tp.ptr = &id;
    return pl_tex_download(gpu_, &tp) ? id : kIdNone;
  }
  cursor_x_ = px;
  cursor_y_ = py;
  poll();
  if (latest_ < 0) {
    return kIdNone;
  }
  const Readback& r = slots_.at(static_cast<size_t>(latest_));
  // Region mode: the texel read at the previous cursor (§10.5.7: pick() reflects the previous frame's cursor).
  const int x = (region_ ? r.cx : px) - r.x0;
  const int y = (region_ ? r.cy : py) - r.y0;
  if (x < 0 || y < 0 || x >= r.w || y >= r.h) {
    return kIdNone;
  }
  uint32_t id = kIdNone;
  const size_t offset = ((static_cast<size_t>(y) * static_cast<size_t>(r.w)) + static_cast<size_t>(x)) * sizeof(id);
  if (!pl_buf_read(gpu_, r.buf, offset, &id, sizeof(id))) {
    return kIdNone;
  }
  return id;
}

bool IdBuffer::wait(uint64_t timeout_ns) {
  // pl_buf_poll returns once any command completes, not necessarily the download, so poll until the deadline.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);
  for (;;) {
    bool busy = false;
    for (const Readback& r : slots_) {
      busy = busy || (r.pending && pl_buf_poll(gpu_, r.buf, 1'000'000));
    }
    if (!busy) {
      poll();
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
  }
}

// ---- probe sample windows --------------------------------------------------------------------------------------

bool SampleWindows::fetch(pl_gpu gpu, const FrameSlot& slot, int ix, int iy) {
  have_ = false;
  for (size_t p = 0; p < planes_.size(); ++p) {
    Window& win = planes_.at(p);
    win = Window{};
    pl_tex tex = slot.tex.at(p);
    if (tex == nullptr || !tex->params.host_readable) {  // not readable on GLES (frame_upload.cpp)
      continue;
    }
    // Chroma planes: 4:2:0 halves both axes, 4:2:2 the width; the sample covering (ix, iy) is co-sited per siting.
    const bool chroma = p > 0;
    const int sx = chroma && (slot.chroma_format == 1 || slot.chroma_format == 2) ? 1 : 0;
    const int sy = chroma && slot.chroma_format == 1 ? 1 : 0;
    const int tw = tex->params.w;
    const int th = tex->params.h;
    win.w = std::min(kSize, tw);
    win.h = std::min(kSize, th);
    win.x0 = std::clamp((ix >> sx) - (kSize / 2), 0, tw - win.w);
    win.y0 = std::clamp((iy >> sy) - (kSize / 2), 0, th - win.h);
    const size_t texel = tex->params.format->texel_size;
    pl_tex scratch = nullptr;
    const Staged st = stage_rect(gpu, tex, {win.x0, win.y0, 0, win.x0 + win.w, win.y0 + win.h, 1}, scratch);
    const int dw = st.rc.x1 - st.rc.x0;
    const int dh = st.rc.y1 - st.rc.y0;
    const size_t bytes = static_cast<size_t>(dw) * static_cast<size_t>(dh) * texel;
    // Vulkan: through an explicit host-readable buffer, as the scope readback: libplacebo's pointer download path
    // crashes on MoltenVK with an imported device. GL: straight into host memory, as its GLES backend creates no
    // pl_buf (SPEC-ASSUMPTION(#1530)).
    std::vector<uint8_t> raw(bytes);
    struct pl_tex_transfer_params tp = {};
    tp.tex = st.tex;
    tp.rc = st.rc;
    tp.row_pitch = static_cast<size_t>(dw) * texel;
    pl_buf buf = nullptr;
    bool ok = false;
    if (gpu->glsl.vulkan) {
      struct pl_buf_params bp = {};
      bp.size = bytes;
      bp.host_readable = true;
      buf = pl_buf_create(gpu, &bp);
      tp.buf = buf;
      ok = buf != nullptr && pl_tex_download(gpu, &tp) && pl_buf_read(gpu, buf, 0, raw.data(), bytes);
    } else {
      tp.ptr = raw.data();
      ok = pl_tex_download(gpu, &tp);
    }
    pl_buf_destroy(gpu, &buf);
    pl_tex_destroy(gpu, &scratch);
    if (!ok) {
      return false;
    }
    // Keep the window's own texels; the origin fallback downloaded more.
    const int ox = win.x0 - st.x0;
    const int oy = win.y0 - st.y0;
    win.samples.resize(static_cast<size_t>(win.w) * static_cast<size_t>(win.h));
    for (size_t i = 0; i < win.samples.size(); ++i) {
      // R8, or R16 holding little-endian LSB-aligned codes (§10.3.1).
      const size_t x = (i % static_cast<size_t>(win.w)) + static_cast<size_t>(ox);
      const size_t y = (i / static_cast<size_t>(win.w)) + static_cast<size_t>(oy);
      const size_t at = ((y * static_cast<size_t>(dw)) + x) * texel;
      win.samples[i] = texel == 1 ? raw[at] : static_cast<uint16_t>(raw[at] | (raw[at + 1] << 8U));
    }
  }
  ++downloads_;
  generation_ = slot.generation;
  luma_ = slot.tex[0];
  centre_x_ = ix;
  centre_y_ = iy;
  have_ = true;
  return true;
}

bool SampleWindows::read(pl_gpu gpu, const FrameSlot& slot, int ix, int iy, std::array<int32_t, 3>& code) {
  code = {-1, -1, -1};
  if (!slot.valid || slot.tex[0] == nullptr) {
    return false;
  }
  // §10.5.7 re-downloads past 32 samples; at exactly 32 the cursor would already be on the window's far edge.
  const bool stale = !have_ || generation_ != slot.generation || luma_ != slot.tex[0] ||
                     std::abs(ix - centre_x_) >= kSize / 2 || std::abs(iy - centre_y_) >= kSize / 2;
  if (stale && !fetch(gpu, slot, ix, iy)) {
    return false;
  }
  bool any = false;
  for (size_t p = 0; p < planes_.size(); ++p) {
    const Window& win = planes_.at(p);
    if (win.samples.empty()) {
      continue;
    }
    const bool chroma = p > 0;
    const int sx = chroma && (slot.chroma_format == 1 || slot.chroma_format == 2) ? 1 : 0;
    const int sy = chroma && slot.chroma_format == 1 ? 1 : 0;
    const int x = (ix >> sx) - win.x0;
    const int y = (iy >> sy) - win.y0;
    if (x < 0 || y < 0 || x >= win.w || y >= win.h) {
      continue;  // outside the plane (a picture smaller than the cursor position)
    }
    code.at(p) = win.samples[(static_cast<size_t>(y) * static_cast<size_t>(win.w)) + static_cast<size_t>(x)];
    any = true;
  }
  return any;
}

}  // namespace ovt::render::detail
