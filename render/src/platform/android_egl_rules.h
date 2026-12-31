// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The EGL side of the Android NATIVE target (chapter 10 §10.4.3, WI-A.401): the encoding rule, the window dataspace,
// the 10-bit EGL config with its 8-bit retry, the BT.2020 surface colour space and the SMPTE 2086 / CTA-861.3 surface
// metadata. The decisions live here, portable, so the host tests run them against a fake EGL; android_egl.cpp is the
// real EGL + ANativeWindow backend and is compiled for Android only. Internal to libovt-render.
//
// §10.4.3, #1630: GL targets get their own seam, GlNativeOutput, next to the Vulkan-only NativeOutput of
// native_target.h; the VideoSurface swapchain on top of it is libplacebo's OpenGL one (video_surface_impl.cpp).

#ifndef OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_RULES_H
#define OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_RULES_H

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "ovt/render/display_caps.h"
#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

struct pl_hdr_metadata;

namespace ovt::render::detail {

using OutputEncoding = DisplayTarget::OutputEncoding;

// android.view.Display.HdrCapabilities HDR_TYPE_* (the values Kotlin's DisplayCaps passes down).
inline constexpr std::int32_t kHdrTypeDolbyVision = 1;
inline constexpr std::int32_t kHdrTypeHdr10 = 2;
inline constexpr std::int32_t kHdrTypeHlg = 3;
inline constexpr std::int32_t kHdrTypeHdr10Plus = 4;

// The ADataSpace fields of <android/data_space.h>, spelled out so that the rules compile on every host.
// android_egl.cpp checks each one against the NDK name; only the unit test keeps the combined literals (§10.4.3).
inline constexpr std::int32_t kDataspaceStandardBt709 = 1 << 16;
inline constexpr std::int32_t kDataspaceStandardBt2020 = 6 << 16;
inline constexpr std::int32_t kDataspaceTransferSmpte170m = 3 << 22;
inline constexpr std::int32_t kDataspaceTransferSt2084 = 7 << 22;
inline constexpr std::int32_t kDataspaceTransferHlg = 8 << 22;
inline constexpr std::int32_t kDataspaceRangeFull = 1 << 27;
inline constexpr std::int32_t kDataspaceRangeLimited = 2 << 27;

// EGL tokens of EGL_KHR_gl_colorspace, EGL_EXT_gl_colorspace_bt2020_pq/_hlg, EGL_EXT_surface_SMPTE2086_metadata and
// EGL_EXT_surface_CTA861_3_metadata (checked against <EGL/eglext.h> in android_egl.cpp).
inline constexpr std::int32_t kEglGlColorspace = 0x309D;
inline constexpr std::int32_t kEglColorspaceBt2020Pq = 0x3340;
inline constexpr std::int32_t kEglColorspaceBt2020Hlg = 0x3540;
inline constexpr std::int32_t kEglSmpte2086PrimaryRx = 0x3341;
inline constexpr std::int32_t kEglSmpte2086PrimaryRy = 0x3342;
inline constexpr std::int32_t kEglSmpte2086PrimaryGx = 0x3343;
inline constexpr std::int32_t kEglSmpte2086PrimaryGy = 0x3344;
inline constexpr std::int32_t kEglSmpte2086PrimaryBx = 0x3345;
inline constexpr std::int32_t kEglSmpte2086PrimaryBy = 0x3346;
inline constexpr std::int32_t kEglSmpte2086WhiteX = 0x3347;
inline constexpr std::int32_t kEglSmpte2086WhiteY = 0x3348;
inline constexpr std::int32_t kEglSmpte2086MaxLuminance = 0x3349;
inline constexpr std::int32_t kEglSmpte2086MinLuminance = 0x334A;
inline constexpr std::int32_t kEglCta8613MaxCll = 0x3360;
inline constexpr std::int32_t kEglCta8613MaxFall = 0x3361;
inline constexpr std::int32_t kEglMetadataScaling = 50000;

inline constexpr const char* kExtColorspaceBt2020Pq = "EGL_EXT_gl_colorspace_bt2020_pq";
inline constexpr const char* kExtColorspaceBt2020Hlg = "EGL_EXT_gl_colorspace_bt2020_hlg";
inline constexpr const char* kExtSmpte2086 = "EGL_EXT_surface_SMPTE2086_metadata";
inline constexpr const char* kExtCta8613 = "EGL_EXT_surface_CTA861_3_metadata";

// Above the PQ peak a luminance is clamped before it is scaled for EGL.
inline constexpr double kMaxMetadataNits = 10000.0;

// The reasons android_hdr_disabled_reason() reports, for the Display panel (DisplayCaps.reason, §10.4.5).
inline constexpr const char* kHdrReasonDataspace = "the window refused the HDR dataspace (RND-0050); SDR output";
inline constexpr const char* kHdrReason10Bit = "10-bit EGL window surface unavailable on this GPU; SDR output";
// §10.8's RND-0051 message (a Warning: libovt-render's log line, the app's Diagnostics row).
inline constexpr const char* kRnd0051Message =
    "RND-0051 10-bit EGL window surface unavailable on this GPU; HDR output disabled for this session";

// Logcat tags: "OVT" for diagnostics, "OVT_HDR" for the normative `dataspace=<name>` line (chapter 13 §13.4.4).
inline constexpr const char* kLogTag = "OVT";
inline constexpr const char* kHdrLogTag = "OVT_HDR";

// The §10.4.3 encoding choice: Pq10 if the display supports HDR10 or HDR10+, else Hlg10 if it supports HLG, else
// Srgb8. Srgb8 also when HDR output was disabled by RND-0050 earlier in this process.
OVT_RENDER_API OutputEncoding android_encoding(std::span<const std::int32_t> hdr_types, bool hdr_disabled);

// The window dataspace of an encoding: BT2020_PQ, BT2020_HLG, or BT709 for every other encoding (SDR, logged as
// SRGB; chapter 4 FR-AND-002). The name is the one of the `OVT_HDR dataspace=<name>` line.
OVT_RENDER_API std::int32_t android_dataspace(OutputEncoding encoding);
OVT_RENDER_API const char* android_dataspace_name(OutputEncoding encoding);

// Static HDR metadata in real units (chromaticity, cd/m²); 0 = unknown. Filled from libplacebo's pl_hdr_metadata.
struct HdrStaticMetadata {
  float red_x = 0.0F, red_y = 0.0F, green_x = 0.0F, green_y = 0.0F, blue_x = 0.0F, blue_y = 0.0F;
  float white_x = 0.0F, white_y = 0.0F;
  float max_luma = 0.0F, min_luma = 0.0F;
  float max_cll = 0.0F, max_fall = 0.0F;
};

// libplacebo's static HDR metadata in these units.
HdrStaticMetadata hdr_static_metadata(const struct pl_hdr_metadata& hdr);

struct EglAttrib {
  std::int32_t attrib = 0;
  std::int32_t value = 0;
  bool operator==(const EglAttrib&) const = default;
};

// The eglSurfaceAttrib calls for `m`: every value × EGL_METADATA_SCALING_EXT, rounded (§10.4.3 step 4), after
// clamping chromaticities to [0, 1] and luminances, MaxCLL and MaxFALL to kMaxMetadataNits. The SMPTE 2086
// primaries and white point go only when all eight are known, the mastering luminances only when the maximum is
// known, MaxCLL and MaxFALL each when known. `smpte2086` / `cta861_3` say which extensions the display has.
OVT_RENDER_API std::vector<EglAttrib> egl_metadata_attribs(const HdrStaticMetadata& m, bool smpte2086, bool cta861_3);

// The calls GlNativeOutput makes, so that the rules can be tested without EGL. android_egl.cpp implements it on one
// ANativeWindow with its own EGLDisplay / EGLContext / EGLSurface.
class EglBackend {
 public:
  enum class Level : std::uint8_t { Info, Warn, Error };

  EglBackend() = default;
  EglBackend(const EglBackend&) = delete;
  EglBackend& operator=(const EglBackend&) = delete;
  EglBackend(EglBackend&&) = delete;
  EglBackend& operator=(EglBackend&&) = delete;
  virtual ~EglBackend() = default;

  // ANativeWindow_setBuffersDataSpace; returns its result (0 = success).
  virtual int set_dataspace(std::int32_t dataspace) = 0;
  // eglGetDisplay + eglInitialize (once; later calls return the first result).
  virtual bool init_display(std::string& error) = 0;
  virtual bool has_extension(const char* name) = 0;
  // An ES3 window config with exactly `bits` per colour channel (alpha 2 for 10, 8 for 8), and an ES3 context on it.
  virtual bool create_context(int bits, std::string& error) = 0;
  // eglCreateWindowSurface on the window, with EGL_GL_COLORSPACE_KHR = `colorspace` when it is not 0.
  virtual bool create_surface(std::int32_t colorspace, std::string& error) = 0;
  virtual bool surface_attrib(std::int32_t attrib, std::int32_t value) = 0;
  // Destroys surface and context (never the display: Qt's GLES context shares it).
  virtual void destroy() = 0;
  virtual bool make_current() = 0;
  virtual void release_current() = 0;
  virtual bool swap_buffers() = 0;
  // eglSwapInterval on the surface, with the context current (make_current() first). WI-A.454: the NATIVE present runs
  // inside Qt's render-thread frame, next to Qt's own swap; 0 keeps it from blocking on vsync, so Qt's frame rate
  // does not halve during playback.
  virtual bool set_swap_interval(int interval) = 0;
  virtual void log(Level level, const char* tag, const std::string& line) = 0;
  // The EGLDisplay and EGLContext for libplacebo's pl_opengl_params (null in the rules tests' fake).
  [[nodiscard]] virtual void* egl_display() const { return nullptr; }
  [[nodiscard]] virtual void* egl_context() const { return nullptr; }
  // #1986, EGL_ANDROID_get_frame_timestamps on the current surface: enable_frame_timestamps() sets
  // EGL_TIMESTAMPS_ANDROID and says whether EGL_FIRST_COMPOSITION_START_TIME_ANDROID can be read; next_frame_id() is
  // eglGetNextFrameIdANDROID (call it before the swap of that frame); composition_start() is that frame's
  // EGL_FIRST_COMPOSITION_START_TIME_ANDROID: > 0 once SurfaceFlinger has composed with its buffer, kTimestampPending
  // before, kTimestampInvalid when it cannot be known. The defaults are a backend without the extension.
  static constexpr std::int64_t kTimestampPending = -2;  // EGL_TIMESTAMP_PENDING_ANDROID
  static constexpr std::int64_t kTimestampInvalid = -1;  // EGL_TIMESTAMP_INVALID_ANDROID
  virtual bool enable_frame_timestamps() { return false; }
  virtual bool next_frame_id(std::uint64_t& id) {
    static_cast<void>(id);
    return false;
  }
  virtual std::int64_t composition_start(std::uint64_t id) {
    static_cast<void>(id);
    return kTimestampInvalid;
  }
  // #1968 (debug tests): that frame's EGL_DISPLAY_PRESENT_TIME_ANDROID, with the same answers as composition_start().
  virtual std::int64_t display_present(std::uint64_t id) {
    static_cast<void>(id);
    return kTimestampInvalid;
  }
};

// #1986: whether the compositor has shown a NATIVE window surface's first frame. The hole over the sibling may be cut
// only after it (PictureHost::native_active()): a returned eglSwapBuffers only queues the buffer, and Qt's frame with
// the hole can reach the display first, over a layer that has no buffer yet (black).
enum class FirstFrame : std::uint8_t {
  None,     // no surface, or nothing presented yet
  Pending,  // presented, not known to be shown yet
  Shown,    // EGL_FIRST_COMPOSITION_START_TIME_ANDROID of frame 1 is known
  // Counted as shown without knowing it (Reviewer D: each is a warning line, and visible in pictureStateForTest):
  AssumedNoTimestamps,  // no EGL_ANDROID_get_frame_timestamps: kFallbackPresents presents returned
  AssumedNoFrameId,     // the extension, but no frame id for frame 1: as without it
  AssumedInvalid,       // the compositor answered EGL_TIMESTAMP_INVALID_ANDROID: as without it
  AssumedTimeout,       // still pending after kFirstFramePresents presents
};
// Without a composition time: as many presents as a BufferQueue has buffers, plus one (Reviewer D): with three
// buffers, the second or third swap can return before frame 1 is latched; the fourth needs frame 1's buffer back.
inline constexpr int kFallbackPresents = 4;
// Presents after which a frame 1 still pending counts as shown (about a second of follow-up frames at 60 Hz).
inline constexpr int kFirstFramePresents = 60;
OVT_RENDER_API const char* first_frame_name(FirstFrame f);
// Shown, or counted as shown: the hole may be cut.
[[nodiscard]] constexpr bool first_frame_shown(FirstFrame f) {
  return f != FirstFrame::None && f != FirstFrame::Pending;
}

// HDR output disabled for the rest of the process (§10.4.3 "for this session"): after an RND-0050, or when no 10-bit
// EGL window surface could be built and the SDR one could (FR-HDR-008 allows no 8-bit PQ / HLG). The reason is one of
// kHdrReason*, empty while HDR is available; the first reason stays. Tests reset both.
OVT_RENDER_API bool android_hdr_disabled();
OVT_RENDER_API std::string android_hdr_disabled_reason();
OVT_RENDER_API void android_reset_hdr_disabled_for_test();
void disable_hdr(const char* reason);

// The Display panel's side of the above (§10.4.5): once HDR output is disabled, the probed caps are not HDR capable and
// carry the disable reason, so the host asks for EMBEDDED Srgb8 next time. Caps are unchanged while HDR is available.
OVT_RENDER_API void apply_android_hdr_disabled(DisplayCaps& caps);

// One Android NATIVE window (§10.4.3, #1630): owns its EGL objects through the backend and mirrors
// NativeOutput's configure() / set_content_metadata(); libplacebo's OpenGL backend uses make_current(),
// release_current() and swap_buffers(). Exported for the render tests.
class OVT_RENDER_API GlNativeOutput {
 public:
  explicit GlNativeOutput(std::unique_ptr<EglBackend> backend);
  GlNativeOutput(const GlNativeOutput&) = delete;
  GlNativeOutput& operator=(const GlNativeOutput&) = delete;
  GlNativeOutput(GlNativeOutput&&) = delete;
  GlNativeOutput& operator=(GlNativeOutput&&) = delete;
  ~GlNativeOutput();

  // Builds the EGL surface for `encoding` (§10.4.3 steps 1–3 and 5) and records `width` x `height` (device pixels;
  // the EGL window surface follows the window, so only an encoding change rebuilds). Steps:
  //  1. the encoding becomes Srgb8 when HDR output is disabled (android_hdr_disabled()) or is not Pq10 / Hlg10;
  //  2. the window dataspace is set BEFORE the EGL surface exists; a non-zero result is RND-0050 (logged once per
  //     process), HDR is disabled and the surface is built as Srgb8; every set is logged as `OVT_HDR dataspace=<name>`;
  //  3. RGB10A2 config and window surface for Pq10 / Hlg10; when either fails, one Srgb8 build instead (FR-HDR-008:
  //     no 8-bit PQ / HLG), and HDR is disabled for the process with kHdrReason10Bit when that SDR build succeeds;
  //  4. EGL_GL_COLORSPACE_BT2020_PQ / _HLG on the surface when the extension is present (else a surface without);
  //  5. the dataspace is set AGAIN after eglCreateWindowSurface (libEGL resets it from EGL_GL_COLORSPACE, #436); a
  //     non-zero result is RND-0050 and the surface is rebuilt as Srgb8;
  //  6. the static metadata of the last set_content_metadata() is applied (HDR only).
  // An HDR request after HDR was disabled builds (or keeps) the Srgb8 surface without trying HDR again.
  // Returns false with `error` when no surface could be built (not even Srgb8); active_encoding() is then Srgb8.
  bool configure(OutputEncoding encoding, int width, int height, std::string& error);
  // Keeps `m` and applies it to an HDR surface through the SMPTE 2086 / CTA-861.3 extensions the display has; an
  // attribute sent before and unknown in `m` is set back to 0 ("not specified").
  void set_content_metadata(const HdrStaticMetadata& m);

  [[nodiscard]] OutputEncoding active_encoding() const { return active_; }
  [[nodiscard]] bool has_surface() const { return has_surface_; }
  [[nodiscard]] int config_bits() const { return bits_; }  // 10 for Pq10 / Hlg10, 8 for Srgb8, 0 without a surface
  [[nodiscard]] int width() const { return width_; }
  [[nodiscard]] int height() const { return height_; }

  // libplacebo's OpenGL callbacks. make_current() keeps the context current before it (Qt's on the render thread)
  // and release_current() makes that one current again.
  bool make_current();
  void release_current();
  // The swap of one frame; it also follows the first frame of the surface (#1986, first_frame()).
  bool swap_buffers();
  // #1986: frame 1 of the current window surface (from configure()'s build; a rebuild starts again at None).
  [[nodiscard]] FirstFrame first_frame() const { return first_; }
  [[nodiscard]] int presents() const { return presents_; }  // successful swaps on the current surface
  // The key under which first_frame() is published for native_first_frame() (the ANativeWindow*), null for none.
  void set_window_key(const void* key);
  [[nodiscard]] void* egl_display() const { return backend_->egl_display(); }
  [[nodiscard]] void* egl_context() const { return backend_->egl_context(); }
  // An info line in the platform log (logcat tag OVT on Android): libovt-render's own lines go to the host's logger
  // (ovt_log_write, §10.10), which is not logcat.
  void log_info(const std::string& line) { backend_->log(EglBackend::Level::Info, kLogTag, line); }

 private:
  bool build(OutputEncoding encoding, std::string& error);
  bool create_egl(OutputEncoding encoding, int& bits, std::string& error);
  bool set_dataspace(OutputEncoding encoding);  // false: RND-0050 (HDR now disabled)
  void apply_metadata();
  void set_non_blocking_present();
  void teardown();
  void start_first_frame();  // a new surface: frame 1 not presented yet
  void follow_first_frame(bool have_id, std::uint64_t id);
  void follow_first_present();
  void publish_first_frame() const;

  std::unique_ptr<EglBackend> backend_;
  OutputEncoding active_ = OutputEncoding::Srgb8;
  bool has_surface_ = false;
  int bits_ = 0;
  int width_ = 0;
  int height_ = 0;
  HdrStaticMetadata metadata_;
  bool have_metadata_ = false;
  std::vector<std::int32_t> sent_;  // the metadata attributes set on the current surface
  // #1986: frame 1 of the current surface.
  FirstFrame first_ = FirstFrame::None;
  bool timestamps_ = false;  // EGL_ANDROID_get_frame_timestamps on this surface
  bool have_first_id_ = false;
  std::uint64_t first_id_ = 0;
  int presents_ = 0;
  bool first_present_done_ = false;  // #1968: frame 1's display present time known, or not to be known
  const void* window_key_ = nullptr;
};

// #1986: first_frame() of the GlNativeOutput on `window` (the DisplayTarget.native of its Kind::AndroidWindow target),
// None when there is none. PictureHost asks it on the render thread, after the frame's render.
OVT_RENDER_API FirstFrame native_first_frame(const void* window);
// #1968 (debug tests): EGL_FIRST_COMPOSITION_START_TIME_ANDROID of the last NATIVE start's frame 1 (CLOCK_MONOTONIC
// ns), 0 until a start's frame 1 is known as shown. Process-wide: the last start of any window.
OVT_RENDER_API std::int64_t native_first_composition_ns_for_test();
// #1968 (debug tests): EGL_DISPLAY_PRESENT_TIME_ANDROID of the same frame 1 (CLOCK_MONOTONIC ns), the step that
// SurfaceFlinger's --latency "actual present" and gfxinfo's DisplayPresentTime record. It is known only a frame or so
// after the composition, so each later present asks once more; 0 until known, also when the driver cannot tell.
OVT_RENDER_API std::int64_t native_first_present_ns_for_test();

// The GlNativeOutput of a Kind::AndroidWindow target (§10.4.3, #1630): create_android_gl_output() on its
// ANativeWindow on Android; elsewhere the factory a GLES render test installed, else nullptr with `why`.
std::unique_ptr<GlNativeOutput> make_gl_native_output(const DisplayTarget& target, std::string& why);
// Whether make_gl_native_output() can make one (Android, or a test factory is installed).
bool gl_native_available();
// The GLES render tests' stand-in for the window (a pbuffer backend); an empty function removes it. Exported for the
// render tests only.
using GlNativeFactory = std::function<std::unique_ptr<GlNativeOutput>(const DisplayTarget&)>;
OVT_RENDER_API void set_gl_native_factory_for_test(GlNativeFactory factory);

// #1968 (Reviewer D): a readback of what each NATIVE GL frame drew, so that a device test can tell a picture drawn
// wrong from one the compositor showed wrong. While points are set, every NATIVE render into a GlNativeOutput reads
// these window pixels (device pixels, origin top left) back before the swap as RGBA8, keeps the frame's line for
// native_readback_for_test() and logs it (logcat tag OVT, "OVT: NATIVE readback ..."). An empty list turns it off and
// clears the line. On Android only the debug-only OvtNativeTest reaches it.
struct ReadbackPoint {
  int x = 0;
  int y = 0;
};
OVT_RENDER_API void native_readback_points_for_test(std::vector<ReadbackPoint> points);
// The points while on (empty when off); cheap when off.
std::vector<ReadbackPoint> native_readback_points();
bool native_readback_on();
void set_native_readback(std::string line);
// "frame=<n> picture=<0|1> size=<w>x<h> <x>,<y>=<r>,<g>,<b> ..." of the last frame read back ("<x>,<y>=out" for a
// point outside the window); "" before the first frame or when off. <n> counts the frames read back on the current
// window surface (a retarget to a window starts again at 1), so frame=1 is the first NATIVE frame there.
OVT_RENDER_API std::string native_readback_for_test();
// The line of the last frame=1, kept beside the last line (Reviewer D: the first NATIVE frame is always judged); ""
// before one or when off.
OVT_RENDER_API std::string native_first_readback_for_test();

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_ANDROID_EGL_RULES_H
