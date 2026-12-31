// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Portable rules of the Android NATIVE target (chapter 10 §10.4.3, WI-A.401); see android_egl_rules.h.

#include "platform/android_egl_rules.h"
#include "platform/display_caps_rules.h"

#if defined(__ANDROID__)
#include "platform/android_egl.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <ranges>
#include <string_view>
#include <utility>

#include <libplacebo/colorspace.h>

namespace ovt::render::detail {

namespace {

std::atomic<bool> g_hdr_disabled{false};
std::atomic<bool> g_rnd_0050_logged{false};
std::mutex g_reason_mutex;
std::string g_hdr_reason;  // guarded by g_reason_mutex; why g_hdr_disabled is set

bool is_hdr(OutputEncoding encoding) {
  return encoding == OutputEncoding::Pq10 || encoding == OutputEncoding::Hlg10;
}

// value x EGL_METADATA_SCALING_EXT, after clamping to [0, max]: chromaticities to 1, luminances to the 10 000 cd/m²
// PQ peak (a bitstream MaxCLL can be 65 535, and 65 535 x 50 000 does not fit an EGLint).
std::int32_t scaled(float value, double max) {
  const double v = std::clamp(static_cast<double>(value), 0.0, max);
  return static_cast<std::int32_t>(std::lround(v * kEglMetadataScaling));
}
std::int32_t chroma(float value) {
  return scaled(value, 1.0);
}
std::int32_t nits(float value) {
  return scaled(value, kMaxMetadataNits);
}

std::string hex(std::int32_t value) {
  static constexpr std::string_view kDigits = "0123456789ABCDEF";
  std::string out = "0x";
  for (int shift = 12; shift >= 0; shift -= 4) {
    out += kDigits[static_cast<std::size_t>((value >> shift) & 0xF)];
  }
  return out;
}

}  // namespace

OutputEncoding android_encoding(std::span<const std::int32_t> hdr_types, bool hdr_disabled) {
  if (hdr_disabled) {
    return OutputEncoding::Srgb8;
  }
  const auto has = [&](std::int32_t type) { return std::ranges::find(hdr_types, type) != hdr_types.end(); };
  if (has(kHdrTypeHdr10) || has(kHdrTypeHdr10Plus)) {
    return OutputEncoding::Pq10;
  }
  if (has(kHdrTypeHlg)) {
    return OutputEncoding::Hlg10;
  }
  return OutputEncoding::Srgb8;
}

std::int32_t android_dataspace(OutputEncoding encoding) {
  switch (encoding) {
    case OutputEncoding::Pq10:
      return kDataspaceStandardBt2020 | kDataspaceTransferSt2084 | kDataspaceRangeFull;
    case OutputEncoding::Hlg10:
      return kDataspaceStandardBt2020 | kDataspaceTransferHlg | kDataspaceRangeFull;
    case OutputEncoding::Srgb8:
    case OutputEncoding::ScRgbLinear16F:
      break;
  }
  return kDataspaceStandardBt709 | kDataspaceTransferSmpte170m | kDataspaceRangeLimited;
}

const char* android_dataspace_name(OutputEncoding encoding) {
  switch (encoding) {
    case OutputEncoding::Pq10:
      return "BT2020_PQ";
    case OutputEncoding::Hlg10:
      return "BT2020_HLG";
    case OutputEncoding::Srgb8:
    case OutputEncoding::ScRgbLinear16F:
      break;
  }
  return "SRGB";
}

std::vector<EglAttrib> egl_metadata_attribs(const HdrStaticMetadata& m, bool smpte2086, bool cta861_3) {
  std::vector<EglAttrib> out;
  if (smpte2086) {
    const bool primaries = m.red_x > 0 && m.red_y > 0 && m.green_x > 0 && m.green_y > 0 && m.blue_x > 0 &&
                           m.blue_y > 0 && m.white_x > 0 && m.white_y > 0;
    if (primaries) {
      out.push_back({kEglSmpte2086PrimaryRx, chroma(m.red_x)});
      out.push_back({kEglSmpte2086PrimaryRy, chroma(m.red_y)});
      out.push_back({kEglSmpte2086PrimaryGx, chroma(m.green_x)});
      out.push_back({kEglSmpte2086PrimaryGy, chroma(m.green_y)});
      out.push_back({kEglSmpte2086PrimaryBx, chroma(m.blue_x)});
      out.push_back({kEglSmpte2086PrimaryBy, chroma(m.blue_y)});
      out.push_back({kEglSmpte2086WhiteX, chroma(m.white_x)});
      out.push_back({kEglSmpte2086WhiteY, chroma(m.white_y)});
    }
    if (m.max_luma > 0) {
      out.push_back({kEglSmpte2086MaxLuminance, nits(m.max_luma)});
      out.push_back({kEglSmpte2086MinLuminance, nits(m.min_luma)});
    }
  }
  if (cta861_3) {
    if (m.max_cll > 0) {
      out.push_back({kEglCta8613MaxCll, nits(m.max_cll)});
    }
    if (m.max_fall > 0) {
      out.push_back({kEglCta8613MaxFall, nits(m.max_fall)});
    }
  }
  return out;
}

bool android_hdr_disabled() {
  return g_hdr_disabled.load();
}

std::string android_hdr_disabled_reason() {
  const std::lock_guard<std::mutex> lock(g_reason_mutex);
  return g_hdr_reason;
}

void android_reset_hdr_disabled_for_test() {
  const std::lock_guard<std::mutex> lock(g_reason_mutex);
  g_hdr_reason.clear();
  g_hdr_disabled.store(false);
  g_rnd_0050_logged.store(false);
}

void disable_hdr(const char* reason) {
  const std::lock_guard<std::mutex> lock(g_reason_mutex);
  if (g_hdr_reason.empty()) {
    g_hdr_reason = reason;  // the first reason stays
  }
  g_hdr_disabled.store(true);
}

void apply_android_hdr_disabled(DisplayCaps& caps) {
  if (!android_hdr_disabled()) {
    return;
  }
  caps.hdr_capable = false;
  caps.hdr_active = false;
  copy_text(caps.reason, android_hdr_disabled_reason());
}

GlNativeOutput::GlNativeOutput(std::unique_ptr<EglBackend> backend) : backend_(std::move(backend)) {}

GlNativeOutput::~GlNativeOutput() {
  teardown();
  set_window_key(nullptr);
}

bool GlNativeOutput::configure(OutputEncoding encoding, int width, int height, std::string& error) {
  width_ = width;
  height_ = height;
  const OutputEncoding wanted = (is_hdr(encoding) && !android_hdr_disabled()) ? encoding : OutputEncoding::Srgb8;
  if (has_surface_ && wanted == active_) {
    return true;  // the EGL window surface follows the window's size
  }
  teardown();
  if (build(wanted, error)) {
    return true;
  }
  if (wanted == OutputEncoding::Srgb8 || has_surface_) {
    return false;
  }
  // No 10-bit config or no 10-bit window surface (some Mali drivers refuse eglCreateWindowSurface on RGB10A2). PQ or
  // HLG at 8 bits is not allowed (chapter 4 FR-HDR-008), so the output is SDR: one Srgb8 build.
  const std::string hdr_error = error;
  std::string sdr_error;
  if (!build(OutputEncoding::Srgb8, sdr_error)) {
    error = sdr_error;  // SDR failed as well: not an HDR limit, so HDR is not marked unavailable
    return false;
  }
  error.clear();
  // Remembered for the process (a GPU limit), so that later configure() calls keep this SDR surface.
  disable_hdr(kHdrReason10Bit);
  backend_->log(EglBackend::Level::Warn, kLogTag, std::string(kRnd0051Message) + " (" + hdr_error + ")");
  return true;
}

bool GlNativeOutput::set_dataspace(OutputEncoding encoding) {
  const int rc = backend_->set_dataspace(android_dataspace(encoding));
  if (rc != 0 && is_hdr(encoding)) {
    disable_hdr(kHdrReasonDataspace);
    if (!g_rnd_0050_logged.exchange(true)) {
      backend_->log(EglBackend::Level::Warn, kLogTag,
                    "RND-0050 ANativeWindow_setBuffersDataSpace failed (" + std::to_string(rc) +
                        "); HDR output disabled for this session");
    }
    return false;
  }
  if (rc != 0) {
    backend_->log(EglBackend::Level::Warn, kLogTag,
                  "android_egl: ANativeWindow_setBuffersDataSpace(SRGB) failed (" + std::to_string(rc) + ")");
  }
  backend_->log(EglBackend::Level::Info, kHdrLogTag, std::string("dataspace=") + android_dataspace_name(encoding));
  return true;
}

// Steps 3 and 4: context and window surface for `encoding`; `bits` is the config depth that was used.
bool GlNativeOutput::create_egl(OutputEncoding encoding, int& bits, std::string& error) {
  // RGB10A2 for HDR, RGBA8 for SDR. A failed 10-bit context or surface is the caller's SDR fallback.
  bits = is_hdr(encoding) ? 10 : 8;
  if (!backend_->create_context(bits, error)) {
    return false;
  }
  // The BT.2020 colour space on the EGL surface when the driver knows it.
  std::int32_t colorspace = 0;
  if (encoding == OutputEncoding::Pq10 && backend_->has_extension(kExtColorspaceBt2020Pq)) {
    colorspace = kEglColorspaceBt2020Pq;
  } else if (encoding == OutputEncoding::Hlg10 && backend_->has_extension(kExtColorspaceBt2020Hlg)) {
    colorspace = kEglColorspaceBt2020Hlg;
  }
  bool made = backend_->create_surface(colorspace, error);
  if (!made && colorspace != 0) {
    backend_->log(
        EglBackend::Level::Warn, kLogTag,
        "android_egl: eglCreateWindowSurface with the BT.2020 colour space failed (" + error + "); retrying without");
    error.clear();
    made = backend_->create_surface(0, error);
  }
  if (!made) {
    backend_->destroy();
  }
  return made;
}

bool GlNativeOutput::build(OutputEncoding encoding, std::string& error) {
  // Two passes at most: a dataspace refused after the EGL surface exists (step 5) rebuilds it once as Srgb8.
  for (int pass = 0; pass < 2; ++pass) {
    // Step 2: the dataspace before the EGL surface exists. RND-0050 turns this build into an SDR one.
    if (!set_dataspace(encoding)) {
      encoding = OutputEncoding::Srgb8;
      set_dataspace(encoding);  // SRGB never fails the build: a non-zero result is only logged
    }
    if (!backend_->init_display(error)) {
      return false;
    }
    int bits = 0;
    if (!create_egl(encoding, bits, error)) {
      return false;
    }
    has_surface_ = true;
    bits_ = bits;
    active_ = encoding;
    // Step 5: libEGL resets the window dataspace from EGL_GL_COLORSPACE; set it again before the first swap.
    if (!set_dataspace(encoding)) {
      teardown();
      encoding = OutputEncoding::Srgb8;
      continue;
    }
    apply_metadata();
    set_non_blocking_present();
    start_first_frame();
    return true;
  }
  error = "android_egl: no surface after the SRGB rebuild";
  return false;
}

void GlNativeOutput::set_content_metadata(const HdrStaticMetadata& m) {
  metadata_ = m;
  have_metadata_ = true;
  apply_metadata();
}

void GlNativeOutput::apply_metadata() {
  if (!has_surface_ || !have_metadata_ || !is_hdr(active_)) {
    return;
  }
  const std::vector<EglAttrib> attribs =
      egl_metadata_attribs(metadata_, backend_->has_extension(kExtSmpte2086), backend_->has_extension(kExtCta8613));
  // EGL surface attributes persist: an attribute sent for an earlier stream and unknown now goes back to 0, which
  // ST 2086 and CTA-861.3 read as "not specified" (FR-HDR-011: re-sent when the stream changes).
  std::vector<std::int32_t> now;
  now.reserve(attribs.size());
  for (const EglAttrib& a : attribs) {
    now.push_back(a.attrib);
  }
  std::vector<EglAttrib> calls = attribs;
  for (const std::int32_t old : sent_) {
    if (std::ranges::find(now, old) == now.end()) {
      calls.push_back({old, 0});
    }
  }
  for (const EglAttrib& a : calls) {
    if (!backend_->surface_attrib(a.attrib, a.value)) {
      backend_->log(EglBackend::Level::Warn, kLogTag, "android_egl: eglSurfaceAttrib(" + hex(a.attrib) + ") failed");
    }
  }
  sent_ = std::move(now);
}

void GlNativeOutput::set_non_blocking_present() {
  // WI-A.454 (Reviewer D, P1): the present must not wait for vsync inside Qt's frame. A driver that refuses keeps
  // interval 1; that is logged, not fatal (the picture is still right, only Qt's frame rate may drop).
  if (!backend_->make_current()) {
    backend_->log(EglBackend::Level::Warn, kLogTag, "android_egl: eglMakeCurrent for eglSwapInterval(0) failed");
    return;
  }
  if (!backend_->set_swap_interval(0)) {
    backend_->log(EglBackend::Level::Warn, kLogTag, "android_egl: eglSwapInterval(0) failed; the present may block");
  }
  backend_->release_current();
}

void GlNativeOutput::teardown() {
  if (has_surface_) {
    backend_->release_current();
    backend_->destroy();
  }
  has_surface_ = false;
  bits_ = 0;
  active_ = OutputEncoding::Srgb8;
  sent_.clear();  // a new surface starts without metadata
  first_ = FirstFrame::None;
  timestamps_ = false;
  have_first_id_ = false;
  presents_ = 0;
  publish_first_frame();
}

namespace {
std::atomic<std::int64_t> g_first_composition_ns{0};
std::atomic<std::int64_t> g_first_present_ns{0};
}  // namespace

std::int64_t native_first_composition_ns_for_test() {
  return g_first_composition_ns.load();
}

std::int64_t native_first_present_ns_for_test() {
  return g_first_present_ns.load();
}

void GlNativeOutput::start_first_frame() {
  g_first_composition_ns.store(0);
  g_first_present_ns.store(0);
  first_present_done_ = false;
  first_ = FirstFrame::None;
  have_first_id_ = false;
  presents_ = 0;
  timestamps_ = backend_->has_extension("EGL_ANDROID_get_frame_timestamps") && backend_->enable_frame_timestamps();
  publish_first_frame();
}

// #1986 (Reviewer D): frame 1 counts as shown once SurfaceFlinger has composed with its buffer; without frame
// timestamps (or when they never come), once the second present returned. Each later swap asks again, and PictureHost
// renders follow-up frames while it is Pending, so a still picture gets there too.
void GlNativeOutput::follow_first_frame(bool have_id, std::uint64_t id) {
  if (presents_ == 1) {
    have_first_id_ = have_id;
    first_id_ = id;
  }
  if (first_frame_shown(first_)) {
    return;
  }
  first_ = FirstFrame::Pending;
  FirstFrame assumed = FirstFrame::AssumedNoTimestamps;
  if (timestamps_ && have_first_id_) {
    const std::int64_t t = backend_->composition_start(first_id_);
    if (t > 0) {
      first_ = FirstFrame::Shown;
      g_first_composition_ns.store(t);
      backend_->log(EglBackend::Level::Info, kLogTag,
                    "NATIVE first frame shown: composed after " + std::to_string(presents_) + " present(s), at " +
                        std::to_string(t));
      return;
    }
    if (t == EglBackend::kTimestampPending) {
      if (presents_ < kFirstFramePresents) {
        return;
      }
      first_ = FirstFrame::AssumedTimeout;
      backend_->log(EglBackend::Level::Warn, kLogTag,
                    "NATIVE first frame assumed shown: no composition time in " + std::to_string(presents_) +
                        " presents (first=" + first_frame_name(first_) + ")");
      return;
    }
    assumed = FirstFrame::AssumedInvalid;
  } else if (timestamps_) {
    assumed = FirstFrame::AssumedNoFrameId;
  }
  if (presents_ >= kFallbackPresents) {
    first_ = assumed;
    backend_->log(EglBackend::Level::Warn, kLogTag,
                  "NATIVE first frame assumed shown after " + std::to_string(presents_) +
                      " presents (first=" + first_frame_name(first_) + ")");
  }
}

namespace {
// The published first_frame() of every GlNativeOutput with a window key. Two can share a window for a moment (a
// rebuild makes the new one before the old one goes), so an entry belongs to its output and the newest one counts.
struct PublishedFirstFrame {
  const void* key = nullptr;
  const GlNativeOutput* owner = nullptr;
  FirstFrame state = FirstFrame::None;
};
std::mutex& first_frame_mutex() {
  static std::mutex m;
  return m;
}
std::vector<PublishedFirstFrame>& first_frames() {
  static std::vector<PublishedFirstFrame> v;
  return v;
}
}  // namespace

const char* first_frame_name(FirstFrame f) {
  switch (f) {
    case FirstFrame::None:
      return "none";
    case FirstFrame::Pending:
      return "pending";
    case FirstFrame::Shown:
      return "shown";
    case FirstFrame::AssumedNoTimestamps:
      return "assumed-no-timestamps";
    case FirstFrame::AssumedNoFrameId:
      return "assumed-no-frame-id";
    case FirstFrame::AssumedInvalid:
      return "assumed-invalid";
    case FirstFrame::AssumedTimeout:
      return "assumed-timeout";
  }
  return "none";
}

void GlNativeOutput::set_window_key(const void* key) {
  if (key == window_key_) {
    return;
  }
  const std::scoped_lock lock(first_frame_mutex());
  std::vector<PublishedFirstFrame>& v = first_frames();
  v.erase(std::remove_if(v.begin(), v.end(), [this](const PublishedFirstFrame& e) { return e.owner == this; }),
          v.end());
  window_key_ = key;
  if (key != nullptr) {
    v.push_back({key, this, first_});
  }
}

void GlNativeOutput::publish_first_frame() const {
  if (window_key_ == nullptr) {
    return;
  }
  const std::scoped_lock lock(first_frame_mutex());
  for (PublishedFirstFrame& e : first_frames()) {
    if (e.owner == this) {
      e.state = first_;
    }
  }
}

FirstFrame native_first_frame(const void* window) {
  const std::scoped_lock lock(first_frame_mutex());
  const std::vector<PublishedFirstFrame>& v = first_frames();
  for (const PublishedFirstFrame& e : std::ranges::reverse_view(v)) {  // the newest entry for a reused window
    if (e.key == window) {
      return e.state;
    }
  }
  return FirstFrame::None;
}

bool GlNativeOutput::make_current() {
  return has_surface_ && backend_->make_current();
}

void GlNativeOutput::release_current() {
  if (has_surface_) {
    backend_->release_current();
  }
}

bool GlNativeOutput::swap_buffers() {
  if (!has_surface_) {
    return false;
  }
  std::uint64_t id = 0;
  const bool have_id = timestamps_ && presents_ == 0 && backend_->next_frame_id(id);
  if (!backend_->swap_buffers()) {
    return false;
  }
  ++presents_;
  follow_first_frame(have_id, id);
  follow_first_present();
  publish_first_frame();
  return true;
}

// #1968 (debug tests): frame 1's display present time, asked on each present after frame 1 was composed until the
// driver gives it or says it cannot (and within kFirstFramePresents), for the test's order check. Logged once.
void GlNativeOutput::follow_first_present() {
  if (first_present_done_ || first_ != FirstFrame::Shown) {
    return;
  }
  const std::int64_t t = backend_->display_present(first_id_);
  if (t == EglBackend::kTimestampPending && presents_ < kFirstFramePresents) {
    return;
  }
  first_present_done_ = true;
  if (t > 0) {
    g_first_present_ns.store(t);
  }
  backend_->log(EglBackend::Level::Info, kLogTag,
                "NATIVE first frame display present: " + (t > 0 ? "at " + std::to_string(t) : std::string("unknown")));
}

HdrStaticMetadata hdr_static_metadata(const struct pl_hdr_metadata& hdr) {
  HdrStaticMetadata m;
  m.red_x = hdr.prim.red.x;
  m.red_y = hdr.prim.red.y;
  m.green_x = hdr.prim.green.x;
  m.green_y = hdr.prim.green.y;
  m.blue_x = hdr.prim.blue.x;
  m.blue_y = hdr.prim.blue.y;
  m.white_x = hdr.prim.white.x;
  m.white_y = hdr.prim.white.y;
  m.max_luma = hdr.max_luma;
  m.min_luma = hdr.min_luma;
  m.max_cll = hdr.max_cll;
  m.max_fall = hdr.max_fall;
  return m;
}

namespace {
GlNativeFactory& test_factory() {
  static GlNativeFactory factory;
  return factory;
}
}  // namespace

std::unique_ptr<GlNativeOutput> make_gl_native_output(const DisplayTarget& target, std::string& why) {
  if (const GlNativeFactory& factory = test_factory()) {
    std::unique_ptr<GlNativeOutput> out = factory(target);
    if (out != nullptr) {
      out->set_window_key(target.native);
    }
    return out;
  }
#if defined(__ANDROID__)
  std::unique_ptr<GlNativeOutput> out = create_android_gl_output(static_cast<ANativeWindow*>(target.native));
  if (out == nullptr) {
    why = "a Kind::AndroidWindow target needs its ANativeWindow* in DisplayTarget.native";
  } else {
    out->set_window_key(target.native);
  }
  return out;
#else
  why = "no NATIVE GL target on this platform";
  return nullptr;
#endif
}

bool gl_native_available() {
#if defined(__ANDROID__)
  return true;
#else
  return static_cast<bool>(test_factory());
#endif
}

namespace {

std::atomic<bool> g_readback_on{false};
std::mutex g_readback_mutex;
std::vector<ReadbackPoint> g_readback_points;  // under g_readback_mutex
std::string g_readback_line;                   // under g_readback_mutex
std::string g_first_readback_line;             // under g_readback_mutex: the last "frame=1 ..." line

}  // namespace

void native_readback_points_for_test(std::vector<ReadbackPoint> points) {
  const std::lock_guard<std::mutex> lock(g_readback_mutex);
  g_readback_on.store(!points.empty());
  g_readback_points = std::move(points);
  g_readback_line.clear();
  g_first_readback_line.clear();
}

bool native_readback_on() {
  return g_readback_on.load();
}

std::vector<ReadbackPoint> native_readback_points() {
  if (!g_readback_on.load()) {
    return {};
  }
  const std::lock_guard<std::mutex> lock(g_readback_mutex);
  return g_readback_points;
}

void set_native_readback(std::string line) {
  const std::lock_guard<std::mutex> lock(g_readback_mutex);
  if (!g_readback_points.empty()) {  // not after the points were cleared during the frame
    if (line.rfind("frame=1 ", 0) == 0) {
      g_first_readback_line = line;
    }
    g_readback_line = std::move(line);
  }
}

std::string native_readback_for_test() {
  const std::lock_guard<std::mutex> lock(g_readback_mutex);
  return g_readback_line;
}

std::string native_first_readback_for_test() {
  const std::lock_guard<std::mutex> lock(g_readback_mutex);
  return g_first_readback_line;
}

void set_gl_native_factory_for_test(GlNativeFactory factory) {
  test_factory() = std::move(factory);
}

}  // namespace ovt::render::detail
