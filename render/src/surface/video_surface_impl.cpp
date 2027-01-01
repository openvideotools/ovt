// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The one concrete VideoSurface (chapter 10 §10.1.3, §10.2.7). WI-1.400 is the skeleton: an OffscreenTexture target
// on libplacebo's Vulkan backend (MoltenVK on macOS, the Vulkan loader on Linux), cleared to
// ViewState.background_rgba by render(). WI-1.401 adds picture upload (slot A, §10.3.1) and draws it with a basic
// pl_render_image pass, with the §10.3.3 colour tables of WI-1.402; WI-1.408 adds the plane modes
// (src/pipeline/plane_views.h). The full render parameters, target frames and dithering (WI-1.403), the compare modes
// of slot B (WI-1.410), interop (WI-1.404, render/src/platform/offscreen.cpp), overlays, measurements (WI-4.452,
// render/src/measure/) and export arrive with their own work items; until then those entry points are inert. WI-1.412
// adds the picture and view PNG exports of §10.8 (render/src/export/). WI-1.406
// adds NATIVE targets: a libplacebo swapchain on the surface of a platform NativeOutput (src/platform/native_target.h),
// retarget() EMBEDDED <-> NATIVE and the headroom poll of §10.4.1. WI-1.411 hints the swapchain with the content's
// static HDR metadata on init and on source change (§10.3.6).

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <libplacebo/gpu.h>
#include <libplacebo/log.h>
#include <libplacebo/renderer.h>
#include <libplacebo/vulkan.h>

#include "../overlay/idbuffer.h"
#include "../overlay/overlay_cache.h"
#include "../overlay/overlay_layer.h"
#include "../overlay/overlay_set_impl.h"
#include "color/cpu_convert.h"
#include "export/png_export.h"
#include "log/render_log.h"
#include "measure/measure.h"
#include "output_download.h"
#include "ovt/log.h"
#include "ovt/render/video_surface.h"
#include "pipeline/compare.h"
#include "pipeline/frame_upload.h"
#include "pipeline/plane_format.h"
#include "pipeline/plane_views.h"
#include "pipeline/render_params.h"
#include "pipeline/sample_grid.h"
#include "pipeline/view_transform.h"
#include "platform/android_egl_rules.h"
#include "platform/gl_uniforms.h"
#include "platform/native_target.h"
#include "platform/offscreen.h"
#include "surface/native_diag.h"
#include "vk_no_timestamps.h"

// §10.4.3, #1630: the Android NATIVE target presents through libplacebo's OpenGL swapchain on the EGL window
// surface of a GlNativeOutput (§10.4.3), where libplacebo has its OpenGL backend (Android, the GLES test library).
#if defined(OVT_RENDER_HAVE_GLES) && defined(PL_HAVE_OPENGL) && PL_HAVE_OPENGL
#define OVT_RENDER_GL_NATIVE 1
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <libplacebo/opengl.h>
#else
#define OVT_RENDER_GL_NATIVE 0
#endif

namespace ovt::render {
namespace {

enum pl_log_level placebo_log_level() {
  // §10.11 WI-1.400 notes: PL_LOG_WARN normally, PL_LOG_DEBUG behind OVT_RENDER_DEBUG=1.
  const char* debug = std::getenv("OVT_RENDER_DEBUG");  // NOLINT(concurrency-mt-unsafe): read once per init()
  return (debug != nullptr && std::strcmp(debug, "1") == 0) ? PL_LOG_DEBUG : PL_LOG_WARN;
}

// The {pass} of RND-0080 (SPEC-ASSUMPTION(#1530)).
const char* overlay_pass_name(OverlayPass pass) {
  switch (pass) {
    case OverlayPass::Fill:
      return "fill";
    case OverlayPass::Lines:
      return "lines";
    case OverlayPass::Misc:
      return "misc";
    case OverlayPass::Arrows:
      return "arrows";
    case OverlayPass::Labels:
      return "labels";
    case OverlayPass::IdBuffer:
      return "id buffer";
  }
  return "?";
}

#if OVT_RENDER_GL_NATIVE
// libplacebo's OpenGL callbacks on a GlNativeOutput (priv).
bool gl_native_make_current(void* priv) {
  return static_cast<detail::GlNativeOutput*>(priv)->make_current();
}
void gl_native_release_current(void* priv) {
  static_cast<detail::GlNativeOutput*>(priv)->release_current();
}
void gl_native_swap_buffers(void* priv) {
  static_cast<void>(static_cast<detail::GlNativeOutput*>(priv)->swap_buffers());
}
#endif

class VideoSurfaceImpl final : public VideoSurface {
 public:
  explicit VideoSurfaceImpl(const char* log_prefix) : prefix_(log_prefix != nullptr ? log_prefix : "render") {}
  VideoSurfaceImpl(const VideoSurfaceImpl&) = delete;
  VideoSurfaceImpl& operator=(const VideoSurfaceImpl&) = delete;
  VideoSurfaceImpl(VideoSurfaceImpl&&) = delete;
  VideoSurfaceImpl& operator=(VideoSurfaceImpl&&) = delete;
  ~VideoSurfaceImpl() override { destroy(); }

  bool init(const DisplayTarget& target) override {
    destroy();
    error_.clear();
    const bool native = target.kind != DisplayTarget::Kind::OffscreenTexture;
    if (native && gl_native_kind(target)) {
      // The Android PictureHost starts EMBEDDED and switches with retarget() (§10.4.3, #1630).
      return fail("target",
                  "a Kind::AndroidWindow surface starts on an Interop::GlTexture OffscreenTexture target and "
                  "reaches the window through retarget()");
    }
    if (native && !native_kind_available(target)) {
      return fail("target", "no NATIVE target of this kind on this platform");
    }
    if (target.width <= 0 || target.height <= 0) {
      return fail(native ? "native target" : "offscreen target", "width and height must be positive");
    }
    std::unique_ptr<detail::NativeOutput> output;
    if (native) {
      std::string why;
      output = make_native_output(target, why);
      if (output == nullptr) {
        return fail("target", why);
      }
    }

    struct pl_log_params log_params = {};
    log_params.log_cb = detail::placebo_log_cb;  // through ovt_log_write (§10.10, WI-1.400b)
    log_params.log_priv = &prefix_;
    log_params.log_level = placebo_log_level();
    log_ = pl_log_create(PL_API_VER, &log_params);
    if (log_ == nullptr) {
      return fail("pl_log", "pl_log_create failed");
    }

    // Interop::None and MetalTexture render on the surface's own Vulkan device; VulkanSharedDevice and GlTexture on
    // the host's device or GL share group, which offscreen.cpp wraps (§10.2.2). A NATIVE target presents from the
    // own device; its OffscreenGpu (Interop::None on that device) serves the scope textures of the measurer.
    if (native || target.interop == DisplayTarget::Interop::None ||
        target.interop == DisplayTarget::Interop::MetalTexture) {
      if (!create_vulkan_device(output, detail::required_instance(target))) {
        return false;
      }
    } else if (target.interop == DisplayTarget::Interop::VulkanSharedDevice && target.interop_device != nullptr) {
      // The host's instance: a later Kind::VulkanSurface target's surface lives on it (§10.4.2).
      const auto* info = static_cast<const VulkanDeviceInfo*>(target.interop_device);
      instance_ = static_cast<VkInstance>(info->instance);
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the void* field of VulkanDeviceInfo (R-ARCH-4)
      gipa_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(info->get_instance_proc_addr);
    }
    DisplayTarget gpu_target = target;
    if (native) {
      gpu_target.interop = DisplayTarget::Interop::None;
    }
    std::string stage;
    std::string reason;
    if (!offscreen_.create(log_, gpu_target, vk_, stage, reason)) {
      return fail(stage, reason);
    }
    gpu_ = offscreen_.gpu();
    if (!create_gpu_state(&offscreen_)) {
      return false;
    }

    target_ = target;
    if (native_ != nullptr) {
      return open_native();
    }
    active_ = detail::target_encoding(target_);
    return create_texture(target.width, target.height);
  }

  // `output` (a NATIVE target's platform object) gets its VkSurfaceKHR here and moves to native_. `host_instance` is
  // the instance of a Kind::VulkanSurface target (the host created the surface on it, §10.4.2), VK_NULL_HANDLE when
  // the surface creates its own.
  bool create_vulkan_device(std::unique_ptr<detail::NativeOutput>& output, VkInstance host_instance) {
    if (host_instance != VK_NULL_HANDLE) {
      gipa_ = detail::loader_get_instance_proc_addr();
      if (gipa_ == nullptr) {
        return fail("pl_vk_inst", "no vkGetInstanceProcAddr for the host's VkInstance (Vulkan loader missing)");
      }
      instance_ = host_instance;
    } else {
      // The platform's surface extensions are optional on every surface, so an OffscreenTexture surface can
      // retarget() to NATIVE later on the same instance.
      const detail::NativeProvider& provider = detail::native_provider();
      struct pl_vk_inst_params inst_params = pl_vk_inst_default_params;
      inst_params.opt_extensions = provider.instance_extensions.data();
      inst_params.num_opt_extensions = static_cast<int>(provider.instance_extensions.size());
      inst_ = pl_vk_inst_create(log_, &inst_params);
      if (inst_ == nullptr) {
        return fail("pl_vk_inst", "no Vulkan instance (Vulkan loader or MoltenVK missing)");
      }
      instance_ = inst_->instance;
      gipa_ = inst_->get_proc_addr;
    }

    struct pl_vulkan_params vk_params = pl_vulkan_default_params;
    vk_params.instance = instance_;
    // libplacebo loads its Vulkan functions through this wrapper, which hides timestamp support so libplacebo never
    // writes timer queries (MoltenVK resolves them after libplacebo may have freed the query pool;
    // vk_no_timestamps.cpp).
    vk_params.get_proc_addr = detail::no_timestamps_get_proc_addr(gipa_);
    // Software rasterizers (lavapipe on GPU-less CI hosts) are accepted; libplacebo still prefers a hardware device.
    vk_params.allow_software = true;
    // Interop::MetalTexture needs VK_EXT_metal_objects, which libplacebo enables when the device offers it.
    // The device can present whenever the instance can (an OffscreenTexture surface may retarget() to NATIVE).
    static constexpr std::array<const char*, 1> kSwapchainExt = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    vk_params.opt_extensions = kSwapchainExt.data();
    vk_params.num_opt_extensions = static_cast<int>(kSwapchainExt.size());
    if (output != nullptr) {
      // libplacebo picks a queue family that can present to the surface (pl_vulkan_params.surface).
      std::string why;
      VkSurfaceKHR surf = output->create_surface(instance_, gipa_, why);
      if (surf == VK_NULL_HANDLE) {
        return fail("native target", why);
      }
      // Owned from here on: destroy() releases them if a later step fails.
      native_ = std::move(output);
      surf_ = surf;
      vk_params.surface = surf;
    }
    vk_ = pl_vulkan_create(log_, &vk_params);
    if (vk_ == nullptr) {
      return fail("pl_gpu", "pl_vulkan_create found no usable Vulkan device");
    }
    return true;
  }

  bool resize(int width, int height) override {
    if (gpu_ == nullptr) {
      return fail("resize", "surface is not initialised");
    }
    if (width <= 0 || height <= 0) {
      return fail("resize", "width and height must be positive");
    }
    if ((sw_ != nullptr || offscreen_.texture() != nullptr) && width == target_.width && height == target_.height) {
      return true;
    }
    target_.width = width;
    target_.height = height;
#if OVT_RENDER_GL_NATIVE
    if (gl_out_ != nullptr) {
      return resize_gl();
    }
#endif
    if (sw_ != nullptr) {
      return resize_swapchain();
    }
    return create_texture(width, height);
  }

  // Switches between EMBEDDED (OffscreenTexture) and NATIVE targets, or updates the current one (size, format,
  // encoding, headroom), on the same pl_gpu: uploaded pictures and overlays are kept (§10.2.7). An OffscreenTexture
  // target keeps the interop of init(); a NATIVE target needs the surface's own Vulkan device, except a
  // Kind::AndroidWindow one, which has its own EGL context and so another pl_gpu: the GPU state is rebuilt there and
  // the slots stay empty until the host sends its pictures again (retarget_gl(), #1630). A switch of target or
  // encoding starts with no error, so that last_error() afterwards tells whether it worked (the PictureHost of
  // WI-1.463 goes back to EMBEDDED on RND-0002); a headroom or size update keeps RND-0040.
  void retarget(const DisplayTarget& target) override {
    if (gpu_ == nullptr) {
      fail("retarget", "surface is not initialised");
      return;
    }
    if (target.width <= 0 || target.height <= 0) {
      fail("retarget", "width and height must be positive");
      return;
    }
    if (target.kind == DisplayTarget::Kind::OffscreenTexture) {
      if (target.interop != offscreen_.interop()) {
        fail("retarget", "an OffscreenTexture target keeps the interop of init()");
        return;
      }
      error_.clear();
#if OVT_RENDER_GL_NATIVE
      leave_gl_native();
#endif
      close_native();
      target_ = target;
      active_ = detail::target_encoding(target_);
      create_texture(target.width, target.height);
      return;
    }
    if (gl_native_kind(target)) {
      retarget_gl(target);
      return;
    }
    if (sw_ != nullptr && target.kind == target_.kind && target.native == target_.native &&
        target.native2 == target_.native2) {
      // Same native target: a new encoding re-picks the format pair, a new size resizes, a new headroom only changes
      // the target peak of the next render (libplacebo re-derives the tone curve; no swapchain recreation).
      const bool encoding_changed = target.encoding != target_.encoding || target.hdr_capable != target_.hdr_capable;
      const bool size_changed = target.width != target_.width || target.height != target_.height;
      target_ = target;
      if (encoding_changed) {
        error_.clear();
        open_native();  // a new swapchain: libplacebo reads the surface formats only when it creates one
      } else if (size_changed) {
        resize_swapchain();
      }
      return;
    }
    error_.clear();
    if (!native_kind_available(target)) {
      fail("retarget", "no NATIVE target of this kind on this platform");
      return;
    }
    // SPEC-ASSUMPTION(#702): the swapchain presents from the surface's own Vulkan device: Interop::None (tests, CLI)
    // and MetalTexture (the macOS PictureHost, whose NATIVE mode is WI-1.463) render on it; a GL context does not.
    // SPEC-ASSUMPTION(#1129): a Kind::VulkanSurface target (the Linux PictureHost, WI-4.450) also presents from the
    // host's shared device (VulkanSharedDevice), whose instance is the one the host created the surface on (§10.4.2).
    const DisplayTarget::Interop own = offscreen_.interop();
    const bool own_device =
        vk_ != nullptr && (own == DisplayTarget::Interop::None || own == DisplayTarget::Interop::MetalTexture);
    const bool shared_device = own == DisplayTarget::Interop::VulkanSharedDevice &&
                               target.kind == DisplayTarget::Kind::VulkanSurface && offscreen_.vulkan() != nullptr;
    if (!own_device && !shared_device) {
      fail("retarget",
           "a NATIVE target needs a surface on its own Vulkan device (Interop::None or MetalTexture), or a "
           "Kind::VulkanSurface target on the host's shared device (VulkanSharedDevice)");
      return;
    }
    std::string why;
    std::unique_ptr<detail::NativeOutput> output = make_native_output(target, why);
    if (output == nullptr) {
      fail("retarget", why);
      return;
    }
    VkSurfaceKHR surf = output->create_surface(instance_, gipa_, why);
    if (surf == VK_NULL_HANDLE) {
      fail("retarget", why);
      return;
    }
    if (!can_present(surf)) {
      if (output->owns_surface()) {
        destroy_vk_surface(surf);
      }
      fail("retarget", "the Vulkan device's graphics queue family cannot present to the target's surface");
      return;
    }
    // The offscreen output texture stays allocated until the next OffscreenTexture target re-creates it.
    close_native();
    native_ = std::move(output);
    surf_ = surf;
    target_ = target;
    open_native();
  }

  // SPEC-ASSUMPTION(#209): set_frame() is void (§10.2.7); a rejected picture leaves slot A empty and last_error()
  // reports RND-0001.
  void set_frame(const Picture& a) override {
    if (gpu_ == nullptr) {
      error_ = "RND-0001 picture rejected: surface is not initialised";
      return;
    }
    std::vector<std::string> notices;
    std::string err = detail::upload_picture(gpu_, a, slot_a_, notice_log_, notices);
    log_lines(notices);
    if (!err.empty()) {
      error_ = std::move(err);
      log_lines({error_});
      return;
    }
    error_.clear();
#if OVT_RENDER_GL_NATIVE
    if (gl_out_ != nullptr) {
      send_gl_metadata(false);
      return;
    }
#endif
    // §10.3.6: a source whose static HDR metadata differs from the hinted one re-sends the hint.
    if (sw_ != nullptr) {
      const struct pl_color_space hint = content_hint();
      if (!pl_color_space_equal(&hint, &hinted_)) {
        send_hint();
      }
    }
  }

  // Slot B and the mode (§10.2.4). SPEC-ASSUMPTION(#478): B is converted into A's grid here, so set_frame() comes
  // first when both change. RND-0010 / RND-0011 stay in last_error() while B is in that state.
  void set_compare(const Picture& b, const CompareMode& mode) override {
    if (gpu_ == nullptr) {
      error_ = "RND-0001 picture rejected: surface is not initialised";
      return;
    }
    const bool restart_flicker =
        mode.kind == CompareMode::Kind::Flicker &&
        (mode_.kind != CompareMode::Kind::Flicker || mode.flicker_period_ms != mode_.flicker_period_ms);
    mode_ = mode;
    psnr_pending_ = false;
    psnr_ = {-1.0F, -1.0F, -1.0F};
    if (mode.kind == CompareMode::Kind::Single) {
      detail::destroy_slot(gpu_, slot_b_);
      b_mismatch_ = false;
      b_converted_ = false;
      return;
    }
    if (restart_flicker) {
      flicker_start_ms_ = now_ms();
    }
    detail::PreparedB prep;
    std::string err = detail::prepare_b(b, detail::slot_format(slot_a_), mode.allow_scale_b, prep);
    if (err.empty()) {
      if (prep.converted || b_converted_) {
        slot_b_.valid = false;  // the same generation may now need another conversion
      }
      std::vector<std::string> notices;
      err = detail::upload_picture(gpu_, prep.pic, slot_b_, notice_log_, notices);
      log_lines(notices);
    }
    if (!err.empty()) {
      slot_b_.valid = false;
      error_ = std::move(err);
      log_lines({error_});
      return;
    }
    b_mismatch_ = prep.size_mismatch;
    b_converted_ = prep.converted;
    error_ = prep.message;
    if (!error_.empty()) {
      log_lines({error_});
    }
  }
  // The CPU arrays of the set are uploaded here (§10.2.5: "GPU upload happens inside set_overlays()"). WI-2.437: a set
  // the builder made on a cache miss joins the overlay cache here and is shown through a handle; a handle that shares
  // the arrays already on the GPU (a selection, probe or uniform change) only updates the configuration.
  void set_overlays(std::unique_ptr<OverlaySet> overlays) override {
    // The previous set lives until the upload has compared against it, so a new set cannot reuse its address.
    const std::unique_ptr<OverlaySet> previous = std::move(overlays_);
    overlays_ = detail::adopt_into_cache(overlay_cache_, std::move(overlays));
    if (overlay_gpu_ == nullptr) {
      return;
    }
    overlay_gpu_->upload(overlays_.get());
    report_overlay_passes();
  }

  void render(const ViewState& view) override {
    last_view_ = view;  // export_png(..., nullptr) exports with the view of the last render (§10.8)
    if (is_native()) {
      render_native(view);
      return;
    }
    pl_tex tex = offscreen_.texture();
    if (tex == nullptr) {
      return;
    }
    offscreen_.begin_frame();  // the host hands the texture back (§10.2.2 sync rules)
    clear_background(texture_frame(tex), view);
    measurer_.begin_render();
    if (slot_a_.valid) {
      struct pl_frame target = {};
      target.num_planes = 1;
      target.planes[0].texture = tex;
      target.planes[0].components = 4;
      for (int c = 0; c < 4; ++c) {
        target.planes[0].component_mapping[c] = c;
      }
      target.color = detail::target_color(target_, active_);
      draw_picture(view, target);
    }
    // §10.7.9: the measurement passes follow the display render in the same submission, only while measure() is
    // being called.
    if (measurer_.due()) {
      measurer_.run(slot_a_);
    }
    end_ids(view);
    offscreen_.end_frame();  // submit and hand the texture to the host
  }

  [[nodiscard]] ExternalTexture output_texture() const override {
    return is_native() ? ExternalTexture{} : offscreen_.describe(target_);  // a NATIVE target presents itself
  }

  // §10.5.7 / §10.6.3 (WI-2.435): CPU cell lookup, the id buffer of the last completed readback, and the code values
  // of a 64x64-sample window converted on the CPU. Never waits for the GPU except to download a new window.
  [[nodiscard]] Pick pick(int px, int py) const override {
    Pick p;
    if (!picked_view_ || !slot_a_.valid) {
      return p;
    }
    // Inverse §10.2.3 view transform with the forward transform's whole-pixel rounding (WI-1.409): the sample picked is
    // the one whose drawn device pixels contain (px, py), also at the edge pixels of a sample at zoom >= 1.
    const detail::SampleIndex sample = detail::sample_at_device(last_view_, {target_.width, target_.height}, px, py);
    if (sample.x < 0 || sample.y < 0 || std::cmp_greater_equal(sample.x, slot_a_.coded_width) ||
        std::cmp_greater_equal(sample.y, slot_a_.coded_height)) {
      return p;  // outside the coded picture
    }
    p.hit = true;
    p.image_x = sample.x;
    p.image_y = sample.y;
    p.cell_x = p.image_x / 4;
    p.cell_y = p.image_y / 4;
    // WI-2.437: overlays_ is a cache handle, so the arrays are read through data().
    const OverlaySet* shown = overlays_ != nullptr ? &overlays_->data() : nullptr;
    if (shown != nullptr && std::cmp_less(p.cell_x, shown->cells_w) && std::cmp_less(p.cell_y, shown->cells_h) &&
        !shown->cell_block_id.empty()) {
      p.block_id =
          shown->cell_block_id.at((static_cast<size_t>(p.cell_y) * shown->cells_w) + static_cast<size_t>(p.cell_x));
    }
    if (overlay_gpu_ != nullptr) {
      const uint32_t id = overlay_gpu_->lookup_id(px, py);
      if ((id & detail::kIdArrowBit) != 0) {  // arrows take precedence over blocks
        p.mv_index = static_cast<int32_t>(id & ~detail::kIdArrowBit);
      }
    }
    std::array<int32_t, 3> code{};
    if (windows_a_.read(gpu_, slot_a_, p.image_x, p.image_y, code)) {
      std::copy(code.begin(), code.end(), std::begin(p.code));
      detail::ProbeLight light;
      if (detail::code_to_light(code_color(slot_a_), code, light)) {
        std::copy(light.rgb_linear.begin(), light.rgb_linear.end(), std::begin(p.rgb_linear));
        p.nits_luminance = light.nits_luminance;
        p.nits_maxrgb = light.nits_maxrgb;
        p.pq_code = light.pq_code;
        p.cie_x = light.cie_x;
        p.cie_y = light.cie_y;
      }
    }
    // SPEC-ASSUMPTION(#713): picture B is read at the same image position, whatever the compare layout.
    if (mode_.kind != CompareMode::Kind::Single && slot_b_.valid &&
        windows_b_.read(gpu_, slot_b_, p.image_x, p.image_y, code)) {
      std::copy(code.begin(), code.end(), std::begin(p.code_b));
    }
    return p;
  }

  // Tests: the id readback and the probe windows.
  bool wait_ids(uint64_t timeout_ns) { return overlay_gpu_ != nullptr && overlay_gpu_->ids().wait(timeout_ns); }
  void set_id_region_mode(bool region) {
    if (overlay_gpu_ != nullptr) {
      overlay_gpu_->ids().set_region_mode(region);
    }
  }
  [[nodiscard]] uint64_t window_downloads() const { return windows_a_.downloads(); }
  // WI-A.407: slots A and B read through the renderable copy, as on a GLES device without plane readback.
  void force_probe_copy(bool force) {
    windows_a_.force_copy(force);
    windows_b_.force_copy(force);
  }
  [[nodiscard]] size_t window_plane_bytes() const { return windows_a_.last_plane_bytes(); }
  uint32_t id_at(int px, int py) { return overlay_gpu_ != nullptr ? overlay_gpu_->lookup_id(px, py) : 0; }

  // §10.7.9: never blocks. SPEC-ASSUMPTION(#478): region_psnr (Difference) reduces the visible region of the last
  // render() here rather than in render(), so only a host that asks waits for the readback.
  Measurements measure() override {
    measurer_.request();
    Measurements m = measurer_.poll();
    if (psnr_pending_ && slot_a_.valid && slot_b_.valid) {
      if (!compare_.psnr(slot_a_, slot_b_, psnr_region_, psnr_)) {
        error_ = "RND-0002 renderer init failed: compare: region PSNR pass failed";
      }
      psnr_pending_ = false;
    }
    for (size_t i = 0; i < 3; ++i) {
      m.region_psnr[i] = psnr_.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    }
    return m;
  }

  // §10.8. A null view stands for the ViewState of the last render() (the default ViewState
  // before the first one).
  bool export_png(const char* path, ExportKind kind, const ViewState* view_or_null) override {
    const ViewState& view = view_or_null != nullptr ? *view_or_null : last_view_;
    switch (kind) {
      case ExportKind::ScopeWaveformPng:
        return export_scope(path, detail::ScopeKind::Waveform);
      case ExportKind::ScopeVectorscopePng:
        return export_scope(path, detail::ScopeKind::Vectorscope);
      case ExportKind::ScopeCiePng:
        return export_scope(path, detail::ScopeKind::CieXy);
      case ExportKind::HdrPng16:
      case ExportKind::SdrPng8:
        return export_picture(path, kind, view);
      case ExportKind::ViewPng8:
        return export_view(path, view);
    }
    error_ = "export_png: unknown ExportKind";
    return false;
  }

  void set_scope_config(const detail::ScopeConfig& config) { measurer_.set_scope_config(config); }
  detail::OverlayCache& overlay_cache() { return overlay_cache_; }
  void hold_readbacks(bool hold) { measurer_.hold_readbacks(hold); }

  // The `kind` scope texture of the newest measurement, downloaded (blocking).
  bool download_scope(detail::ScopeKind kind, std::vector<uint16_t>& texels, int& width, int& height) {
    offscreen_.begin_frame();  // textures held by the host come back for the read ...
    const bool ok = read_scope(kind, texels, width, height);
    offscreen_.end_frame();  // ... and go back to it, as after render()
    return ok;
  }

  [[nodiscard]] DisplayTarget::OutputEncoding active_encoding() const override { return active_; }
  [[nodiscard]] const char* last_error() const override { return error_.c_str(); }

  // SPEC-ASSUMPTION(#1530): the pass groups and the measurements this GPU cannot run. Neither is an error.
  [[nodiscard]] RendererCaps caps() const override {
    RendererCaps caps;
    caps.unavailable_overlay_passes = overlay_gpu_ != nullptr ? overlay_gpu_->unavailable() : 0;
    caps.measurements_available = measurer_.available();
    return caps;
  }
  [[nodiscard]] const char* overlay_pass_error(OverlayPass pass) const override {
    return overlay_gpu_ != nullptr ? overlay_gpu_->reason(pass).c_str() : "";
  }
  [[nodiscard]] const char* measurements_error() const override { return measurer_.unavailable_reason().c_str(); }
  // Test hook (WI-A.408a AT3): `pass` fails as if the GPU could not run it.
  void force_overlay_pass_failure(OverlayPass pass, const std::string& reason) {
    if (overlay_gpu_ != nullptr) {
      overlay_gpu_->fail(pass, reason);
      report_overlay_passes();
    }
  }

  bool chroma_shift(float& sx, float& sy) const {
    if (!slot_a_.valid || slot_a_.frame.num_planes < 3) {
      return false;
    }
    sx = slot_a_.frame.planes[1].shift_x;
    sy = slot_a_.frame.planes[1].shift_y;
    return true;
  }

  bool download(detail::OutputPixels& out) const {
    out = detail::OutputPixels{};
    pl_tex tex = offscreen_.texture();
    if (is_native() || tex == nullptr || !tex->params.host_readable) {
      return false;
    }
    // A texture handed to the host comes back for the read and goes out again afterwards.
    const bool handed_out = offscreen_.begin_frame();
    const size_t texel = tex->params.format->texel_size;
    const auto w = static_cast<size_t>(target_.width);
    const auto h = static_cast<size_t>(target_.height);
    std::vector<uint8_t> bytes(w * h * texel);
    struct pl_tex_transfer_params tp = {};
    tp.tex = tex;
    tp.row_pitch = w * texel;
    tp.ptr = bytes.data();
    const bool ok = pl_tex_download(gpu_, &tp);
    pl_gpu_finish(gpu_);
    if (handed_out) {
      offscreen_.end_frame();
    }
    if (!ok) {
      return false;
    }
    out.width = target_.width;
    out.height = target_.height;
    out.texel_bytes = texel;
    out.bytes = std::move(bytes);
    return true;
  }

  void set_clock(std::function<int64_t()> clock) {
    clock_ = std::move(clock);
    flicker_start_ms_ = now_ms();
  }

 private:
  // background_rgba is 0xRRGGBBAA, sRGB relative to SDR white with straight alpha, converted to the active output
  // encoding (§10.2.3, WI-1.472b: on HDR outputs a grey keeps its luminance relative to SDR white).
  [[nodiscard]] union pl_clear_color background(const ViewState& view) const {
    union pl_clear_color color = {};
    const uint32_t bg = view.background_rgba;
    const std::array<uint32_t, 3> shifts{24U, 16U, 8U};
    for (size_t i = 0; i < 3; ++i) {
      const float srgb = static_cast<float>((bg >> shifts.at(i)) & 0xFFU) / 255.0F;
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access,cppcoreguidelines-pro-bounds-constant-array-index)
      color.f[i] = detail::background_in_encoding(srgb, active_, target_.sdr_white_nits);
    }
    color.f[3] = static_cast<float>(bg & 0xFFU) / 255.0F;  // NOLINT(cppcoreguidelines-pro-type-union-access)
    return color;
  }

  // Clears `frame` (one RGBA plane: the offscreen texture, an export texture or a swapchain image) to the
  // background of `view`: background_rgba, or the FR-GUI-025 checkerboard (WI-1.472b).
  void clear_background(const struct pl_frame& frame, const ViewState& view) const {
    if (!view.background_checkerboard) {
      pl_tex_clear_ex(gpu_, frame.planes[0].texture, background(view));
      return;
    }
    const float dark = detail::background_in_encoding(detail::kCheckerDarkSrgb, active_, target_.sdr_white_nits);
    const float light = detail::background_in_encoding(detail::kCheckerLightSrgb, active_, target_.sdr_white_nits);
    const float tiles[2][3] = {{dark, dark, dark}, {light, light, light}};  // NOLINT(modernize-avoid-c-arrays)
    // libplacebo's tile_size is the period of two squares (renderer.c: fract(xy / tile_size) < 0.5), so one square
    // of kCheckerTileDp x DPR device pixels needs twice that.
    const float square = static_cast<float>(detail::kCheckerTileDp) * std::max(1.0F, target_.device_pixel_ratio);
    const int period = std::max(2, 2 * static_cast<int>(std::lround(square)));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay): the C API takes const float[2][3]
    pl_frame_clear_tiles(gpu_, &frame, tiles, period);
  }

  int64_t now_ms() const {
    if (clock_) {
      return clock_();
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  // RND-0080 once per surface and pass group, as each first becomes unavailable.
  void report_overlay_passes() {
    const uint32_t fresh = overlay_gpu_ != nullptr ? overlay_gpu_->take_unreported() : 0;
    for (uint32_t i = 0; i < kOverlayPassCount; ++i) {
      const auto pass = static_cast<OverlayPass>(1U << i);
      if ((fresh & static_cast<uint32_t>(pass)) != 0) {
        log_lines({std::string("RND-0080 overlay pass ") + overlay_pass_name(pass) +
                   " unavailable: " + overlay_gpu_->reason(pass)});
      }
    }
  }

  // Through ovt_log_write(level, "render", code, msg) (§10.10, WI-1.400b); a line's RND code sets its level, a line
  // without one (the NATIVE GL line) is Info.
  void log_lines(const std::vector<std::string>& lines) const {
    for (const std::string& line : lines) {
      detail::write_line(prefix_, line, OVT_LOG_INFO);
    }
  }

  // The colour description the probe converts with: the §10.3.3 mapping the slot's frame already carries.
  static detail::CodeColor code_color(const detail::FrameSlot& slot) {
    detail::CodeColor c;
    c.sys = slot.frame.repr.sys;
    c.levels = slot.frame.repr.levels;
    c.primaries = slot.frame.color.primaries;
    c.transfer = slot.frame.color.transfer;
    c.bit_depth = slot.bit_depth;
    return c;
  }

  // After a render: keeps the view for pick() and reads back the id buffer the frame drew (§10.5.7).
  void end_ids(const ViewState& view) {
    last_view_ = view;
    picked_view_ = true;
    if (overlay_gpu_ != nullptr) {
      overlay_gpu_->end_frame();
    }
  }

  // A frame over the whole of `tex` (the offscreen output or a compare intermediate) in the target's colour space.
  [[nodiscard]] struct pl_frame texture_frame(pl_tex tex) const {
    struct pl_frame frame = {};
    frame.num_planes = 1;
    frame.planes[0].texture = tex;
    frame.planes[0].components = 4;
    for (int c = 0; c < 4; ++c) {
      frame.planes[0].component_mapping[c] = c;
    }
    frame.color = detail::target_color(target_, active_);
    return frame;
  }

  // Draws picture A, or the §10.6.4 compare view of A and B, over the cleared `target` (whose planes and colour space
  // the caller set: the offscreen texture, or a NATIVE swapchain image).
  void draw_view(const ViewState& view, const struct pl_frame& target) {
    if (mode_.kind == CompareMode::Kind::Single || !slot_b_.valid) {
      const detail::IRect full{0, 0, target_.width, target_.height};
      draw_slot(slot_a_, view, full, full, target, false, true);
    } else {
      render_compare(view, target);
    }
  }

  // Draws `slot` into `out` with the §10.2.3 mapping of the viewport rectangle `view_rect`, clipped to `clip` (the
  // scissor of the side-by-side and split views). `linear` renders to an FP16 intermediate in linear light (the
  // target's primaries and peak, 1.0 = 203 nits) for the overlay blend; otherwise to the target's own encoding with
  // the full parameters of §10.3.4/§10.3.5.
  void draw_slot(const detail::FrameSlot& slot, const ViewState& view, const detail::IRect& clip,
                 const detail::IRect& view_rect, struct pl_frame target, bool linear, bool with_overlays = false) {
    pl_rect2df src = detail::source_rect(slot, view.show_cropped);
    const pl_rect2df src_full = src;  // the sample grid's luma-sample rectangle, before any scissor clip
    pl_rect2df dst = detail::map_into(src, view, view_rect);
    const pl_rect2df unclipped = dst;  // the picture rectangle the overlay layer is laid out on
    // A scissor narrower than the target clips both rectangles; the whole target is left to libplacebo's own clipping.
    const bool whole = clip.x0 == 0 && clip.y0 == 0 && clip.x1 == target_.width && clip.y1 == target_.height;
    if (!whole && !detail::clip_rects(src, dst, clip)) {
      return;
    }
    // The view transform works in luma samples; plane modes U/V sample the chroma plane over the same picture area
    // (WI-1.408, §10.6.1). They apply to every slot drawn here, so both sides of a compare view show the same plane.
    struct pl_frame image = {};
    std::string err = plane_views_.build_image(gpu_, slot, view, src, image);
    if (!err.empty()) {
      error_ = std::move(err);
      return;
    }

    if (linear) {
      target.color.transfer = PL_COLOR_TRC_LINEAR;
    }
    target.crop = dst;
    params_.build(view, linear ? DisplayTarget::OutputEncoding::ScRgbLinear16F : active_, image.color, target);
    if (linear) {
      target.repr.bits = pl_bit_encoding{};  // a float texture holds normalised values; no integer depth scaling
    }
    struct pl_render_params params = params_.params();  // still points at params_'s members
    // The overlay blend needs linear light, so raw_code_values (a pass-through of the stored codes) applies only to
    // views drawn in the target's own encoding. SPEC-ASSUMPTION(#623): §10.6.1 does not say how plane modes combine
    // with the §10.6.4 compare views.
    ViewState plane_view = view;
    plane_view.raw_code_values = view.raw_code_values && !linear;
    plane_views_.apply(plane_view, image, params, target);
#if OVT_RENDER_GL_NATIVE
    if (with_overlays && !linear && gl_native()) {
      note_render_inputs(image.color, target.color, params);  // #1968: the readback line names them
    }
    const bool diag = begin_diag(params, with_overlays, linear);  // #1989
#endif
    // WI-2.431: the overlay layer, composited by libplacebo after the picture (§10.5, §10.5.6 step 1). It describes
    // slot A in the full viewport: drawn only where A is (Single, Flicker's A phase; SPEC-ASSUMPTION(#478)).
    // WI-1.409: the 1-px sample grid of R-ZOOM-4 goes first, under the overlay layer.
    // WI-2.433: the slot's planes feed the sample-value text (R-ZOOM-3).
    std::array<struct pl_overlay, 2> overlays = {};
    int num_overlays = 0;
    detail::SamplePlanes planes;
    planes.tex = slot.tex;
    planes.width = static_cast<int>(slot.coded_width);
    planes.height = static_cast<int>(slot.coded_height);
    planes.sub_x = slot.chroma_format == 1 || slot.chroma_format == 2 ? 2 : 1;
    planes.sub_y = slot.chroma_format == 1 ? 2 : 1;
    planes.bit_depth = slot.bit_depth;
    if (slot.chroma_format == 0) {
      planes.tex[1] = planes.tex[2] = nullptr;  // a 4:2:0 picture uploaded earlier may have left its textures
    }
    if (with_overlays && overlay_gpu_ != nullptr) {
      // SPEC-ASSUMPTION(#1530): a pass that fails is reported once and skipped; the picture and the others still draw.
      std::string grid_err;
      if ((overlay_gpu_->unavailable() & static_cast<uint32_t>(OverlayPass::Misc)) == 0) {
        if (sample_grid_.draw(gpu_, view, target_.width, target_.height, src_full, unclipped, overlays.at(0),
                              grid_err)) {
          ++num_overlays;
        } else if (!grid_err.empty()) {
          overlay_gpu_->fail(OverlayPass::Misc, grid_err);
        }
      }
      if (overlay_gpu_->draw(view, target_.width, target_.height, target_.device_pixel_ratio, unclipped, &planes,
                             overlays.at(static_cast<size_t>(num_overlays)))) {
        ++num_overlays;
      }
      report_overlay_passes();
    }
    if (num_overlays > 0) {
      target.overlays = overlays.data();
      target.num_overlays = num_overlays;
    }
    if (!pl_render_image(renderer_, &image, &target, &params)) {
      error_ = "RND-0002 renderer init failed: render: pl_render_image failed";
    }
#if OVT_RENDER_GL_NATIVE
    finish_diag(diag, image, target, params, src);
#endif
    report_contrast_recovery(params, image.color);
  }

#if OVT_RENDER_GL_NATIVE
  // #1989 (debug tests, log only): the first slot-A draw on a window surface AFTER its frame 1 was swapped records its
  // passes (from here on) and, in finish_diag(), its source planes and offscreen twins for the readback line
  // (native_diag.h). Reviewer D: frame 1 is never delayed by the diagnostic, so a race on the first buffer stays
  // visible; the #1989 fault is sticky for the whole start, so a later frame still shows it.
  bool begin_diag(struct pl_render_params& params, bool with_overlays, bool linear) {
    if (!with_overlays || linear || !gl_native() || diag_done_ || readback_frames_ < 1 ||
        !detail::native_readback_on() || !detail::native_diag_switch_on()) {
      return false;
    }
    diag_passes_.attach(params);
    return true;
  }

  void finish_diag(bool diag, const struct pl_frame& image, const struct pl_frame& target,
                   struct pl_render_params& params, const pl_rect2df& src) {
    if (!diag) {
      return;
    }
    diag_done_ = true;
    params.info_callback = nullptr;
    params.info_priv = nullptr;
    detail::NativeDiagDraw draw;
    draw.gpu = gpu_;
    draw.renderer = renderer_;
    draw.image = &image;
    draw.target = &target;
    draw.params = &params;
    draw.src = src;
    draw.width = target_.width;
    draw.height = target_.height;
    const auto started = std::chrono::steady_clock::now();
    const std::string run = detail::native_diag_run(draw, detail::native_readback_points(), diag_twin_);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    // frame= is the readback frame this draw belongs to; ms= is the diagnostic's own time (twins, downloads).
    diag_words_ = "frame=" + std::to_string(readback_frames_ + 1) + " ms=" + std::to_string(ms.count()) +
                  " gl=" + gl_renderer_ + " " + diag_passes_.words() + " " + run;
  }
#endif

  // §10.3.4 (#1985, Reviewer D): one line per surface when ToneMap::Auto tone-maps an HDR picture but its contrast
  // recovery cannot apply on this GPU (GLES without a suitable texture format), so a flatter picture has a reason.
  void report_contrast_recovery(const struct pl_render_params& params, const struct pl_color_space& source) {
    if (contrast_recovery_reported_ || params.color_map_params == nullptr ||
        params.color_map_params->contrast_recovery <= 0.0F || !pl_color_space_is_hdr(&source)) {
      return;
    }
    const bool disabled = (pl_renderer_get_errors(renderer_).errors & PL_RENDER_ERR_CONTRAST_RECOVERY) != 0;
    const std::string why = detail::contrast_recovery_unavailable(gpu_, disabled);
    if (!why.empty()) {
      contrast_recovery_reported_ = true;
      log_lines({"Auto tone mapping draws without contrast recovery: " + why});
    }
  }

  // The device-pixel bounding box of `slot` in the viewport (whole pixels, clipped to the target).
  [[nodiscard]] detail::IRect picture_box(const detail::FrameSlot& slot, const ViewState& view) const {
    const detail::IRect full{0, 0, target_.width, target_.height};
    const pl_rect2df d = detail::map_into(detail::source_rect(slot, view.show_cropped), view, full);
    return detail::intersect(full, detail::IRect{static_cast<int>(std::floor(d.x0)), static_cast<int>(std::floor(d.y0)),
                                                 static_cast<int>(std::ceil(d.x1)), static_cast<int>(std::ceil(d.y1))});
  }

  // §10.6.4 compare views of slots A and B.
  void render_compare(const ViewState& view, const struct pl_frame& out) {
    pl_tex tex = out.planes[0].texture;
    const bool show_b = mode_.kind == CompareMode::Kind::Flicker &&
                        detail::flicker_shows_b(now_ms() - flicker_start_ms_, mode_.flicker_period_ms);
    const detail::CompareLayout layout = detail::compare_layout(mode_, target_.width, target_.height, show_b);
    const detail::IRect full{0, 0, target_.width, target_.height};
    const int enc = detail::shader_encoding(active_);
    bool ok = true;
    switch (mode_.kind) {
      case CompareMode::Kind::Difference: {
        detail::DiffParams p;
        p.gain = mode_.diff_gain;
        p.plane = mode_.diff_plane >= 0 ? static_cast<int>(static_cast<uint8_t>(mode_.diff_plane)) : -1;  // -1: max
        p.signed_view = mode_.diff_signed;
        p.false_color = mode_.diff_false_color;
        p.hatch = b_mismatch_;
        p.encoding = enc;
        const pl_rect2df src = detail::source_rect(slot_a_, view.show_cropped);
        ok = compare_.difference(tex, picture_box(slot_a_, view), slot_a_, slot_b_, src, view, full, p);
        psnr_pending_ = !b_mismatch_;
        psnr_region_ = detail::visible_samples(src, view, full);
        break;
      }
      case CompareMode::Kind::Overlay: {
        pl_tex ia = nullptr;
        pl_tex ib = nullptr;
        ok = compare_.intermediates(target_.width, target_.height, ia, ib);
        if (ok) {
          draw_slot(slot_a_, view, full, full, texture_frame(ia), true);
          draw_slot(slot_b_, view, full, full, texture_frame(ib), true);
          const detail::IRect a = picture_box(slot_a_, view);
          const detail::IRect b = picture_box(slot_b_, view);
          const detail::IRect box{std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1),
                                  std::max(a.y1, b.y1)};
          ok = compare_.blend(tex, box, mode_.overlay_alpha, enc);
        }
        break;
      }
      case CompareMode::Kind::Single:
      case CompareMode::Kind::SideBySide:
      case CompareMode::Kind::Split:
      case CompareMode::Kind::Flicker:
        if (layout.draw_a) {
          draw_slot(slot_a_, view, layout.clip_a, layout.view_a, out, false, mode_.kind == CompareMode::Kind::Flicker);
        }
        if (layout.draw_b) {
          draw_slot(slot_b_, view, layout.clip_b, layout.view_b, out, false);
        }
        if (!layout.divider.empty()) {
          ok = compare_.fill_white(tex, layout.divider, enc);
        }
        break;
    }
    if (!ok) {
      error_ = "RND-0002 renderer init failed: compare: pass failed";
    }
  }

  // Draws picture A (or the §10.6.4 compare view of A and B), or the analysis view that replaces it (§10.7.5 /
  // §10.7.8), over the cleared target. Without the measurement passes (measurer_.error() says why) the picture is
  // drawn as usual. An analysis view replaces the displayed frame (§10.7.5), so it also replaces a compare view.
  void draw_picture(const ViewState& view, struct pl_frame& target) {
    const detail::AnalysisView mode = detail::analysis_view(view);
    pl_tex analysis = mode != detail::AnalysisView::None ? measurer_.analysis_view(slot_a_, mode) : nullptr;
    if (analysis != nullptr) {
      draw_analysis(view, analysis, target);
    } else {
      draw_view(view, target);
    }
  }

  // Draws an analysis view (§10.7.5, §10.7.8): an RGBA8 texture of the conformance window holding sRGB-encoded BT.709,
  // presented as an SDR sRGB frame at the window's place in the viewport, with the ViewState filters but no dithering
  // (the band colours are exact code values). The caller set the target's planes and colour space.
  void draw_analysis(const ViewState& view, pl_tex analysis, struct pl_frame& target) {
    struct pl_frame image = {};
    image.num_planes = 1;
    image.planes[0].texture = analysis;
    image.planes[0].components = 3;
    for (int c = 0; c < 3; ++c) {
      image.planes[0].component_mapping[c] = c;
    }
    image.repr = pl_color_repr_rgb;
    image.color = pl_color_space_srgb;
    image.crop = pl_rect2df{0.0F, 0.0F, static_cast<float>(analysis->params.w), static_cast<float>(analysis->params.h)};

    target.crop = detail::target_rect(detail::source_rect(slot_a_, true), view, target_.width, target_.height);
    params_.build(view, active_, image.color, target);
    struct pl_render_params params = params_.params();
    params.dither_params = nullptr;
    if (!pl_render_image(renderer_, &image, &target, &params)) {
      error_ = "RND-0002 renderer init failed: render: pl_render_image failed";
    }
  }

  // ExportKind::Scope*Png (§10.8, WI-4.454): measures picture A now (blocking, unlike measure()), then writes the scope
  // texture through the GUI-independent LUT of detail::scope_png_rgb().
  bool export_scope(const char* path, detail::ScopeKind kind) {
    if (!slot_a_.valid) {
      error_ = "export_png: no picture in slot A";
      return false;
    }
    offscreen_.begin_frame();  // textures held by the host come back for the passes
    const bool measured = measurer_.measure_now(slot_a_);
    std::vector<uint16_t> texels;
    int width = 0;
    int height = 0;
    const bool ok = measured && read_scope(kind, texels, width, height);
    offscreen_.end_frame();  // and go back to the host, as after render()
    if (!ok) {
      error_ = measured ? "export_png: the scope texture cannot be read back"
                        : "export_png: scope measurement failed: " + measurer_.error();
      return false;
    }
    const std::vector<uint8_t> rgb = detail::scope_png_rgb(texels, width, height);
    if (!detail::write_png_rgb8(path, rgb, width, height)) {
      error_ = std::string("export_png: cannot write ") + (path != nullptr ? path : "(null)");
      return false;
    }
    error_.clear();
    return true;
  }

  // ExportKind::HdrPng16 and SdrPng8 (§10.8, WI-1.412): picture A alone (no overlays, no compare view) at its native
  // resolution with the crop applied, rendered offscreen into a texture of its own (the output texture and the host's
  // view are untouched) and written with lodepng. HdrPng16 of a PQ/HLG source keeps the source's transfer and HDR
  // metadata (no tone mapping, no dither; cICP 9,16|18,0,1 plus mDCV/cLLi from the source); SdrPng8 tone- and
  // gamut-maps with `view` (peak detection off, as for every offscreen render, so the bytes are reproducible).
  bool export_picture(const char* path, ExportKind kind, const ViewState& view) {
    if (!slot_a_.valid) {
      error_ = "export_png: no picture in slot A";
      return false;
    }
    const pl_rect2df src = detail::source_rect(slot_a_, true);
    const auto w = static_cast<int>(std::lround(src.x1 - src.x0));
    const auto h = static_cast<int>(std::lround(src.y1 - src.y0));
    if (w <= 0 || h <= 0) {
      error_ = "export_png: the picture's crop window is empty";
      return false;
    }
    const detail::ExportTarget et = detail::export_target(kind, slot_a_.frame.color);
    pl_tex tex = export_texture(w, h, et.bit_depth == 16 ? "rgba16" : "rgba8");
    if (tex == nullptr) {
      return false;
    }
    union pl_clear_color black = {};
    black.f[3] = 1.0F;
    pl_tex_clear_ex(gpu_, tex, black);

    struct pl_frame image = slot_a_.frame;
    image.crop = src;
    struct pl_frame target = texture_frame(tex);
    target.color = et.color;
    target.crop = pl_rect2df{0.0F, 0.0F, static_cast<float>(w), static_cast<float>(h)};
    ViewState v = view;
    v.zoom = 1.0;  // native resolution: 1:1, so neither the upscaler nor the downscaler runs
    if (kind == ExportKind::HdrPng16) {
      v.dither = false;
      v.target_peak_override = 0.0F;
      if (et.hdr_pass) {
        v.tone_map = ToneMap::None;
      }
    }
    // The encoding only selects the colour depth and the dither rule here; 16-bit exports set their depth below.
    params_.build(v, et.bit_depth == 16 ? DisplayTarget::OutputEncoding::Pq10 : DisplayTarget::OutputEncoding::Srgb8,
                  image.color, target);
    target.repr.bits.color_depth = et.bit_depth;
    if (et.hdr_pass) {
      target.color.hdr = et.color.hdr;  // the source's own metadata: an identity mapping, not a tone curve
    }
    bool ok = pl_render_image(renderer_, &image, &target, &params_.params());
    std::vector<uint8_t> texels;
    ok = ok && download_texture(tex, texels);
    pl_tex_destroy(gpu_, &tex);
    if (!ok) {
      error_ = "export_png: the offscreen render or its readback failed";
      return false;
    }
    detail::PngImage png;
    static_cast<void>(detail::pack_samples(texels, et.bit_depth == 16 ? 8 : 4, w, h, 3, png));
    png.has_cicp = true;
    png.cicp = et.cicp;
    if (et.hdr_pass) {
      png.hdr = detail::hdr_chunks(slot_a_.frame.color.hdr);
    }
    return write_png(path, png);
  }

  // ExportKind::ViewPng8 (§10.8, WI-1.412): the viewport as displayed (zoom, pan, overlays, compare view, analysis
  // views) rendered once more in the EMBEDDED Srgb8 encoding into an RGBA8 texture of the target's size. The PNG keeps
  // the alpha channel when the background (or anything drawn) is not opaque, so an overlay-only export over
  // background_rgba = 0x00000000 is transparent. Colour type 6 only then, otherwise 2 (§10.8).
  bool export_view(const char* path, const ViewState& view) {
    pl_tex tex = export_texture(target_.width, target_.height, "rgba8");
    if (tex == nullptr) {
      return false;
    }
    const DisplayTarget::OutputEncoding displayed = active_;
    active_ = DisplayTarget::OutputEncoding::Srgb8;  // texture_frame() and draw_*() read it
    offscreen_.begin_frame();  // analysis-view and scope textures held by the host come back for the passes
    clear_background(texture_frame(tex), view);
    if (slot_a_.valid) {
      struct pl_frame target = texture_frame(tex);
      draw_picture(view, target);
    }
    std::vector<uint8_t> texels;
    const bool ok = download_texture(tex, texels);
    offscreen_.end_frame();
    active_ = displayed;
    pl_tex_destroy(gpu_, &tex);
    if (!ok) {
      error_ = "export_png: the offscreen render or its readback failed";
      return false;
    }
    detail::PngImage png;
    static_cast<void>(
        detail::pack_samples(texels, 4, target_.width, target_.height, detail::has_transparency(texels) ? 4 : 3, png));
    return write_png(path, png);
  }

  // A renderable, host-readable export texture of w x h (§10.8); nullptr with error_ set when the GPU has no such
  // format.
  pl_tex export_texture(int w, int h, const char* format) {
    pl_fmt fmt = pl_find_named_fmt(gpu_, format);
    const auto needed =
        static_cast<enum pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE | PL_FMT_CAP_BLITTABLE);
    if (fmt == nullptr || (fmt->caps & needed) != needed) {
      error_ = std::string("export_png: no renderable, host-readable ") + format + " texture on this GPU";
      return nullptr;
    }
    struct pl_tex_params tp = {};
    tp.w = w;
    tp.h = h;
    tp.format = fmt;
    tp.renderable = true;
    tp.host_readable = true;
    tp.blit_dst = true;
    pl_tex tex = pl_tex_create(gpu_, &tp);
    if (tex == nullptr) {
      error_ = std::string("export_png: cannot create a ") + std::to_string(w) + "x" + std::to_string(h) + " " +
               format + " texture";
    }
    return tex;
  }

  // Downloads a whole texture (tightly packed rows) through an explicit host-readable buffer, as read_scope() does.
  bool download_texture(pl_tex tex, std::vector<uint8_t>& bytes) {
    const size_t row = static_cast<size_t>(tex->params.w) * tex->params.format->texel_size;
    bytes.assign(row * static_cast<size_t>(tex->params.h), 0);
    struct pl_buf_params bp = {};
    bp.size = bytes.size();
    bp.host_readable = true;
    pl_buf buf = pl_buf_create(gpu_, &bp);
    if (buf == nullptr) {
      return false;
    }
    struct pl_tex_transfer_params tp = {};
    tp.tex = tex;
    tp.row_pitch = row;
    tp.buf = buf;
    const bool ok = pl_tex_download(gpu_, &tp) && pl_buf_read(gpu_, buf, 0, bytes.data(), bp.size);
    pl_buf_destroy(gpu_, &buf);
    return ok;
  }

  bool write_png(const char* path, const detail::PngImage& image) {
    std::vector<uint8_t> bytes;
    std::string why;
    if (!detail::encode_png(image, bytes, why)) {
      error_ = "export_png: PNG encode failed: " + why;
      return false;
    }
    if (!detail::write_file(path, bytes)) {
      error_ = std::string("export_png: cannot write ") + (path != nullptr ? path : "(null)");
      return false;
    }
    error_.clear();
    return true;
  }

  // Between offscreen_.begin_frame() and end_frame().
  bool read_scope(detail::ScopeKind kind, std::vector<uint16_t>& texels, int& width, int& height) {
    pl_tex tex = measurer_.scope_tex(kind);
    if (tex == nullptr || !tex->params.host_readable) {
      return false;
    }
    width = tex->params.w;
    height = tex->params.h;
    texels.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
    // Through an explicit host-readable buffer: libplacebo's own staging path for a pointer download
    // (pl_tex_download_pbo) crashes in vk_malloc_slice on MoltenVK when the device was imported (VulkanSharedDevice).
    struct pl_buf_params bp = {};
    bp.size = texels.size() * sizeof(uint16_t);
    bp.host_readable = true;
    pl_buf buf = pl_buf_create(gpu_, &bp);
    if (buf == nullptr) {
      return false;
    }
    struct pl_tex_transfer_params tp = {};
    tp.tex = tex;
    tp.row_pitch = static_cast<size_t>(width) * 4 * sizeof(uint16_t);
    tp.buf = buf;
    const bool ok = pl_tex_download(gpu_, &tp) && pl_buf_read(gpu_, buf, 0, texels.data(), bp.size);
    pl_buf_destroy(gpu_, &buf);
    return ok;
  }

  // One render of a NATIVE target: polls the headroom, acquires a swapchain image, draws and presents (§10.4.1).
  void render_native(const ViewState& view) {
    // A GL NATIVE target's headroom comes from the host's display probe (§10.4.5), through retarget().
    const float polled = native_ != nullptr ? native_->polled_headroom() : target_.headroom;
    if (active_ != DisplayTarget::OutputEncoding::Srgb8 && detail::headroom_changed(target_.headroom, polled)) {
      DisplayTarget updated = target_;
      updated.headroom = polled;
      retarget(updated);
    }
    if (check_hint_ || extent_drifted()) {
      // pl_swapchain_start_frame() recreates the swapchain after a hint that picks another surface format, and after
      // MoltenVK reported VK_SUBOPTIMAL_KHR because the window's size moved ahead of resize() (a window-edge drag).
      wait_presents();
    }
    struct pl_swapchain_frame frame = {};
    if (sw_ == nullptr || !pl_swapchain_start_frame(sw_, &frame)) {
      return;  // no swapchain, or no image now (window hidden or minimised); not an error
    }
    if (check_hint_) {  // the hint is advisory: compare with what the swapchain now renders to (§10.3.6)
      check_hint_ = false;
      const std::string differs = detail::hint_mismatch(hinted_, frame.color_space);
      if (!differs.empty()) {
        detail::write_line(prefix_, "swapchain colour space differs from the hint: " + differs, OVT_LOG_INFO);
      }
    }
    const bool host_textures = !gl_native();  // a GL NATIVE target hands the host no texture
    if (host_textures) {
      offscreen_.begin_frame();  // scope textures (§10.7.9)
    }
    struct pl_frame target = {};
    pl_frame_from_swapchain(&target, &frame);
    target.color = detail::native_target_color(target_, active_);
    if (frame.fbo->params.blit_dst) {
      clear_background(target, view);
    }
    measurer_.begin_render();
    if (slot_a_.valid) {
      draw_picture(view, target);
    }
    if (measurer_.due()) {  // §10.7.9, as in render()
      measurer_.run(slot_a_);
    }
    end_ids(view);
#if OVT_RENDER_GL_NATIVE
    if (gl_native()) {
      read_back_native();
    }
#endif
    const bool submitted = pl_swapchain_submit_frame(sw_);
    if (host_textures) {
      offscreen_.end_frame();
    }
    if (!submitted) {
      error_ = "RND-0002 renderer init failed: render: pl_swapchain_submit_frame failed";
      return;
    }
    pl_swapchain_swap_buffers(sw_);
    presented_ = true;
  }

  // Before libplacebo retires a swapchain that has presented (#1560). pl_swapchain_resize() and a recreating
  // pl_swapchain_start_frame() hand the old VkSwapchainKHR to vk_dev_callback(), which destroys it once libplacebo's
  // own submissions have completed. On MoltenVK a present is a separate MTLCommandBuffer that libplacebo does not
  // track. Its scheduled handler (presentCAMetalDrawable -> addPresentedHandler) runs later on Metal's notification
  // queue, and MVKPresentableSwapchainImage::beginPresentation dereferences _swapchain unchecked (MoltenVK 1.2.11
  // MVKImage.mm), which destroying the swapchain has set to null: the SIGSEGV in IOGPU's dispatch thread.
  // wait_device_idle() returns only after every earlier buffer's handlers have run (see there). Skipped when nothing
  // was presented since the last wait, so a hidden window or a burst of resizes within one frame waits at most once.
  void wait_presents() {
    if (sw_ != nullptr && presented_) {
      const auto start = std::chrono::steady_clock::now();
      wait_device_idle();
      if (std::vector<double>* log = detail::present_wait_log(); log != nullptr) {
        log->push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
      }
    }
    presented_ = false;
  }

  // Whether the platform's natural extent of the NATIVE target differs from the size last configured (#1560).
  [[nodiscard]] bool extent_drifted() const {
    int w = 0;
    int h = 0;
    return native_ != nullptr && native_->natural_extent(w, h) && (w != target_.width || h != target_.height);
  }

  // (Re)creates the swapchain on surf_ for target_: picks the encoding from the surface's formats, lets libplacebo see
  // only that encoding's pairs, and configures the platform object before the swapchain's first present (§10.4.1).
  bool open_native() {
    if (sw_ != nullptr) {
      wait_device_idle();
      pl_swapchain_destroy(&sw_);
    }
    presented_ = false;
    const detail::NativeChoice choice = detail::choose_native_encoding(target_, surface_formats());
    active_ = choice.encoding;
    if (choice.no_hdr_format) {
      error_ = "RND-0040 no HDR surface format; falling back to Srgb8";
      log_lines({error_});
    }
    detail::set_surface_format_filter(surf_, choice.pairs);
    native_->configure(active_, target_.width, target_.height);
    struct pl_vulkan_swapchain_params sp = {};
    sp.surface = surf_;
    sp.present_mode = VK_PRESENT_MODE_FIFO_KHR;  // §10.4.1
    sp.disable_10bit_sdr = true;                 // Srgb8 is an 8-bit target (§10.3.2)
    sw_ = pl_vulkan_create_swapchain(offscreen_.vulkan(), &sp);
    if (sw_ == nullptr) {
      close_native();
      return fail("swapchain", "pl_vulkan_create_swapchain failed");
    }
    base_hint_ = choice.hint;
    send_hint();
    return resize_swapchain();
  }

  // §10.3.6: the swapchain hint for the active encoding with the static HDR metadata of the picture in slot A.
  [[nodiscard]] struct pl_color_space content_hint() const {
    return detail::swapchain_hint(base_hint_, active_, slot_a_.valid ? slot_a_.frame.color.hdr : pl_hdr_metadata_empty);
  }

  // Hands the hint to libplacebo (which forwards the metadata with vkSetHdrMetadataEXT where the device has
  // VK_EXT_hdr_metadata) and to the platform object, and checks it after the next pl_swapchain_start_frame().
  void send_hint() {
    hinted_ = content_hint();
    pl_swapchain_colorspace_hint(sw_, &hinted_);
    native_->set_content_metadata(hinted_.hdr);
    check_hint_ = true;
  }

  // Not an error when it fails: libplacebo cannot size a swapchain on a 0x0 extent (hidden window, layer not laid out)
  // and creates it at the first pl_swapchain_start_frame() with an extent; render() draws nothing until then.
  bool resize_swapchain() {
    wait_presents();  // a new extent recreates the swapchain at once (#1560)
    native_->configure(active_, target_.width, target_.height);
    int w = target_.width;
    int h = target_.height;
    static_cast<void>(pl_swapchain_resize(sw_, &w, &h));
    return true;
  }

  [[nodiscard]] std::vector<VkSurfaceFormatKHR> surface_formats() const {
    std::vector<VkSurfaceFormatKHR> formats;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const pl_vulkan vk = offscreen_.vulkan();
    if (vk == nullptr || gipa_ == nullptr) {
      return formats;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const auto get_formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(  // unfiltered: the loader's
        gipa_(instance_, "vkGetPhysicalDeviceSurfaceFormatsKHR"));
    uint32_t n = 0;
    if (get_formats == nullptr || get_formats(vk->phys_device, surf_, &n, nullptr) != VK_SUCCESS) {
      return formats;
    }
    formats.resize(n);
    if (get_formats(vk->phys_device, surf_, &n, formats.data()) != VK_SUCCESS) {
      formats.clear();
    }
    formats.resize(n);
    return formats;
  }

  void destroy_vk_surface(VkSurfaceKHR surf) const {
    if (surf == VK_NULL_HANDLE || gipa_ == nullptr) {
      return;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const auto destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(gipa_(instance_, "vkDestroySurfaceKHR"));
    if (destroy_surface != nullptr) {
      destroy_surface(instance_, surf, nullptr);
    }
  }

  // Kind::VulkanSurface on every platform (linux_vulkan_surface.cpp), the other kinds through the platform's provider.
  static bool native_kind_available(const DisplayTarget& target) {
    return target.kind == DisplayTarget::Kind::VulkanSurface || detail::native_provider().create != nullptr;
  }

  static std::unique_ptr<detail::NativeOutput> make_native_output(const DisplayTarget& target, std::string& why) {
    if (target.kind == DisplayTarget::Kind::VulkanSurface) {
      return detail::create_vulkan_surface_output(target, why);
    }
    return detail::native_provider().create(target, why);
  }

  // Whether the presenting device's graphics queue family (libplacebo presents on it) supports `surf`. A device made
  // for a surface (pl_vulkan_params.surface) always does; a device created earlier or the host's may not.
  [[nodiscard]] bool can_present(VkSurfaceKHR surf) const {
    const pl_vulkan vk = offscreen_.vulkan();
    if (vk == nullptr || gipa_ == nullptr) {
      return false;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const auto get_support = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(
        gipa_(instance_, "vkGetPhysicalDeviceSurfaceSupportKHR"));
    VkBool32 supported = VK_FALSE;
    return get_support != nullptr &&
           get_support(vk->phys_device, vk->queue_graphics.index, surf, &supported) == VK_SUCCESS &&
           supported == VK_TRUE;
  }

  // Destroys the swapchain, its surface and the platform object (the device stays).
  void close_native() {
    if (sw_ != nullptr) {
      wait_device_idle();
      pl_swapchain_destroy(&sw_);
    }
    detail::set_surface_format_filter(surf_, {});
    if (native_ != nullptr && native_->owns_surface()) {
      destroy_vk_surface(surf_);
    }
    surf_ = VK_NULL_HANDLE;
    native_.reset();
  }

  // §10.4.3, #1630: a Kind::AndroidWindow target goes to the GL NATIVE path where it exists.
  static bool gl_native_kind(const DisplayTarget& target) {
#if OVT_RENDER_GL_NATIVE
    return target.kind == DisplayTarget::Kind::AndroidWindow && detail::gl_native_available();
#else
    static_cast<void>(target);
    return false;
#endif
  }

  [[nodiscard]] bool gl_native() const { return gl_out_ != nullptr; }

  [[nodiscard]] bool is_native() const { return native_ != nullptr || gl_native(); }

  // retarget() to a Kind::AndroidWindow target (§10.4.3). The window's own EGL context is another pl_gpu than the
  // EMBEDDED one on Qt's share group, so a switch rebuilds the GPU state (§10.4.3, #1630); on the same
  // window a size change only resizes, a headroom change only changes the next render's target peak.
  void retarget_gl(const DisplayTarget& target) {
#if OVT_RENDER_GL_NATIVE
    if (offscreen_.interop() != DisplayTarget::Interop::GlTexture) {
      fail("retarget", "a Kind::AndroidWindow target needs an Interop::GlTexture surface (§10.2.2 Android row)");
      return;
    }
    // native2 is unused on Android, so a change of it alone keeps the window.
    if (gl_out_ != nullptr && target.native == target_.native && target.encoding == target_.encoding &&
        target.hdr_capable == target_.hdr_capable) {
      const bool size_changed = target.width != target_.width || target.height != target_.height;
      target_ = target;
      if (size_changed) {
        resize_gl();
      }
      return;
    }
    error_.clear();
    open_gl_native(target);
#else
    static_cast<void>(target);
    fail("retarget", "no NATIVE GL target in this build");
#endif
  }

#if OVT_RENDER_GL_NATIVE
  // Builds the window's EGL surface for target.encoding (GlNativeOutput: dataspace, 10-bit config, RND-0050), the
  // pl_opengl on its context and the OpenGL swapchain on its default framebuffer, then moves the GPU state there.
  // On failure the surface stays (or goes back) on the EMBEDDED pl_gpu with RND-0002.
  bool open_gl_native(const DisplayTarget& target) {
    std::string why;
    std::unique_ptr<detail::GlNativeOutput> out = detail::make_gl_native_output(target, why);
    if (out == nullptr) {
      return fail("retarget", why);
    }
    DisplayTarget::OutputEncoding wanted = target.encoding;
    if (!target.hdr_capable) {
      wanted = DisplayTarget::OutputEncoding::Srgb8;
    }
    // The old EGL surface goes first: a window takes one at a time (eglCreateWindowSurface: EGL_BAD_ALLOC). After a
    // failure below, target_ still names the window while the surface renders EMBEDDED; the host goes back to an
    // OffscreenTexture target on RND-0002 (§10.4.3).
    release_gpu_state();
    close_gl_objects();
    if (!out->configure(wanted, target.width, target.height, why)) {
      back_to_embedded_gpu();
      return fail("native target", why);
    }
    gl_out_ = std::move(out);
    readback_frames_ = 0;  // #1968: frame=1 is the first frame on this window surface
    diag_done_ = false;    // #1989: recorded again on this window surface
    diag_words_.clear();
    struct pl_opengl_params params = pl_opengl_default_params;
    params.get_proc_addr = eglGetProcAddress;
    params.egl_display = gl_out_->egl_display();
    params.egl_context = gl_out_->egl_context();
    params.allow_software = true;
    params.make_current = gl_native_make_current;
    params.release_current = gl_native_release_current;
    params.priv = gl_out_.get();
    detail::apply_gl_uniform_policy();  // #1989: push every uniform on this GL
    gl_ = pl_opengl_create(log_, &params);
    if (gl_ != nullptr) {
      struct pl_opengl_swapchain_params sp = {};
      sp.swap_buffers = gl_native_swap_buffers;
      sp.framebuffer.id = 0;          // the EGL window surface
      sp.framebuffer.flipped = true;  // GL's default framebuffer has its origin at the bottom left
      sp.max_swapchain_depth = 2;
      sp.priv = gl_out_.get();
      sw_ = pl_opengl_create_swapchain(gl_, &sp);
    }
    if (gl_ == nullptr || sw_ == nullptr) {
      const char* stage =
          gl_ == nullptr ? "pl_opengl_create failed on the window's EGL context" : "pl_opengl_create_swapchain failed";
      back_to_embedded_gpu();
      return fail("native target", stage);
    }
    log_gl_info();
    target_ = target;
    active_ = gl_out_->active_encoding();
    gpu_ = gl_->gpu;
    gl_metadata_ = pl_hdr_metadata{};
    check_hint_ = false;
    if (!create_gpu_state(nullptr)) {
      // As on the other failures: the host finds a working EMBEDDED surface and RND-0002 (create_gpu_state's).
      const std::string error = error_;
      release_gpu_state();
      close_gl_objects();
      back_to_embedded_gpu();
      error_ = error;
      return false;
    }
    send_gl_metadata(true);
    resize_gl();
    return true;
  }

  // Leaves a GL NATIVE target: the GPU state, swapchain, pl_opengl and EGL surface go, and the GPU state is made
  // again on the EMBEDDED pl_gpu (Qt's share group, current on the render thread). No-op on other targets.
  void leave_gl_native() {
    if (gl_out_ == nullptr) {
      return;
    }
    release_gpu_state();
    close_gl_objects();
    back_to_embedded_gpu();
  }

  void back_to_embedded_gpu() {
    gpu_ = offscreen_.gpu();
    if (gpu_ != nullptr) {
      create_gpu_state(&offscreen_);
    }
  }

  void close_gl_objects() {
    if (gl_ != nullptr) {
      pl_gpu_finish(gl_->gpu);
    }
    pl_swapchain_destroy(&sw_);
    pl_opengl_destroy(&gl_);
    gl_out_.reset();
    presented_ = false;
  }

  bool resize_gl() {
    std::string why;
    if (!gl_out_->configure(gl_out_->active_encoding(), target_.width, target_.height, why)) {
      return fail("native target", why);
    }
    int w = target_.width;
    int h = target_.height;
    static_cast<void>(pl_swapchain_resize(sw_, &w, &h));
    return true;
  }

  // FR-HDR-011: the static metadata of the picture in slot A goes to the EGL surface whenever it changes.
  void send_gl_metadata(bool force) {
    const pl_hdr_metadata hdr = slot_a_.valid ? slot_a_.frame.color.hdr : pl_hdr_metadata_empty;
    if (!force && pl_hdr_metadata_equal(&hdr, &gl_metadata_)) {
      return;
    }
    gl_metadata_ = hdr;
    gl_out_->set_content_metadata(detail::hdr_static_metadata(hdr));
  }

  [[nodiscard]] static const char* encoding_word(DisplayTarget::OutputEncoding e) {
    switch (e) {
      case DisplayTarget::OutputEncoding::Srgb8:
        return "Srgb8";
      case DisplayTarget::OutputEncoding::ScRgbLinear16F:
        return "ScRgbLinear16F";
      case DisplayTarget::OutputEncoding::Pq10:
        return "Pq10";
      case DisplayTarget::OutputEncoding::Hlg10:
        return "Hlg10";
    }
    return "?";
  }

  // #1968 (Reviewer D): the tone-mapping inputs of slot A's draw on this frame, for the readback line: the source's
  // colour space and HDR metadata, the target's, the tone-mapping function, contrast recovery and peak detection.
  // Primaries and transfer are libplacebo's enum pl_color_primaries / pl_color_transfer values (no spaces).
  void note_render_inputs(const pl_color_space& src, const pl_color_space& tgt, const pl_render_params& params) {
    if (!detail::native_readback_on()) {
      return;
    }
    const pl_color_map_params* cmap = params.color_map_params;
    const char* tm =
        cmap != nullptr && cmap->tone_mapping_function != nullptr ? cmap->tone_mapping_function->name : "-";
    std::array<char, 512> buf{};
    static_cast<void>(std::snprintf(
        buf.data(), buf.size(),
        "in{src=%d/%d cll=%.6g fall=%.6g mdl=%.6g..%.6g tgt=%d/%d peak=%.6g min=%.6g tm=%s cr=%.3g pd=%d enc=%s}",
        static_cast<int>(src.primaries), static_cast<int>(src.transfer), static_cast<double>(src.hdr.max_cll),
        static_cast<double>(src.hdr.max_fall), static_cast<double>(src.hdr.min_luma),
        static_cast<double>(src.hdr.max_luma), static_cast<int>(tgt.primaries), static_cast<int>(tgt.transfer),
        static_cast<double>(tgt.hdr.max_luma), static_cast<double>(tgt.hdr.min_luma), tm,
        cmap != nullptr ? static_cast<double>(cmap->contrast_recovery) : 0.0,
        params.peak_detect_params != nullptr ? 1 : 0, encoding_word(active_)));
    render_inputs_ = buf.data();
  }

  // #1968: the readback of the frame just drawn, before the swap (detail::native_readback_points_for_test()). Debug
  // tests only: nothing is read while no points are set.
  void read_back_native() {
    const std::vector<detail::ReadbackPoint> points = detail::native_readback_points();
    if (points.empty()) {
      readback_frames_ = 0;
      diag_done_ = false;
      diag_words_.clear();
      return;
    }
    const int w = gl_out_->width();
    const int h = gl_out_->height();
    std::string line = "frame=" + std::to_string(++readback_frames_) + " picture=" + (slot_a_.valid ? "1" : "0") +
                       " size=" + std::to_string(w) + "x" + std::to_string(h) + " " +
                       (render_inputs_.empty() ? std::string("in{}") : std::exchange(render_inputs_, {}));
    if (!gl_out_->make_current()) {
      detail::set_native_readback(line + " no context");
      return;
    }
    GLint read_fbo = 0;
    GLint pack_buffer = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);  // the window (libplacebo's swapchain draws to framebuffer 0)
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    for (const detail::ReadbackPoint& p : points) {
      line += " " + std::to_string(p.x) + "," + std::to_string(p.y) + "=";
      if (p.x < 0 || p.y < 0 || p.x >= w || p.y >= h) {
        line += "out";
        continue;
      }
      std::array<GLubyte, 4> px{};
      glReadPixels(p.x, h - 1 - p.y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px.data());  // GL's origin is bottom left
      line += std::to_string(px[0]) + "," + std::to_string(px[1]) + "," + std::to_string(px[2]);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack_buffer));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_fbo));
    gl_out_->release_current();
    if (!diag_words_.empty()) {
      // #1989: after the points (the test reads six); kept on every later line of this window surface, so the last
      // frame's line that AT1's failure message carries has it too.
      line += " diag{" + diag_words_ + "}";
    }
    gl_out_->log_info("NATIVE readback " + line);
    detail::set_native_readback(line);
  }

  // #1630 point 4: GL_VERSION and compute support are logged, not required.
  void log_gl_info() {
    if (gl_info_logged_) {
      return;
    }
    gl_info_logged_ = true;
    std::string version = "unknown";
    if (gl_out_->make_current()) {
      // GL returns the version as const GLubyte*.
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
      const auto* v = reinterpret_cast<const char*>(glGetString(GL_VERSION));
      if (v != nullptr) {
        version = v;
      }
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
      const auto* r = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
      gl_renderer_ = r != nullptr ? r : "unknown";  // #1989's diag line
      std::replace(gl_renderer_.begin(), gl_renderer_.end(), ' ', '_');
      std::replace(gl_renderer_.begin(), gl_renderer_.end(), ',', '+');
      gl_out_->release_current();
    }
    // r16: 10- to 16-bit planes upload only where libplacebo offers a sampleable R16 (GLES 3.0: EXT_texture_norm16).
    const std::string line = "NATIVE GL: GL_VERSION " + version + ", " + detail::gl_caps_words(gl_->gpu);
    log_lines({line});
    gl_out_->log_info(line);  // the host logger is not logcat: the device records read this line there
  }
#endif

  void close_gl_native() {
#if OVT_RENDER_GL_NATIVE
    if (gl_out_ != nullptr) {
      release_gpu_state();
      close_gl_objects();
      gpu_ = offscreen_.gpu();
    }
#endif
  }

  bool create_texture(int /*width*/, int /*height*/) {
    std::string reason;
    if (!offscreen_.create_texture(target_, reason)) {
      return fail("offscreen target", reason);
    }
    return true;
  }

  bool fail(const std::string& stage, const std::string& reason) {
    error_ = "RND-0002 renderer init failed: " + stage + ": " + reason;  // §10.10
    log_lines({error_});
    return false;
  }

  // Waits until the driver has finished with every submission, including its own completion callbacks, before
  // pl_vulkan_destroy() frees the VkDevice.
  //
  // pl_vulkan_destroy() only waits on libplacebo's timeline semaphores. On MoltenVK those are MTLEvents that the GPU
  // signals from inside the command buffer, before Metal runs the command buffer's completed handlers on its
  // completion thread. MoltenVK registers several such handlers per submission (MVKQueueCommandBufferSubmission::
  // commitActiveMTLCommandBuffer records performance stats through the MVKDevice and then calls finish(); command
  // encoders return temporary MTLBuffer allocations to device-owned pools), and they dereference the MVKDevice
  // without holding a reference to it. A surface destroyed right after a download could free the device under a
  // handler that was still running: the intermittent SIGSEGV in teardown (#304, and again after it).
  //
  // vkDeviceWaitIdle alone does not close that window on MoltenVK 1.2.x: MVKQueue::waitIdle commits an empty command
  // buffer and returns from -waitUntilCompleted, which wakes when the buffer's status becomes completed, not when the
  // completion thread has run the earlier buffers' handlers. A fence does: a fence-only vkQueueSubmit becomes an
  // MVKQueueCommandBufferSubmission whose fence is signalled by finish(), from inside that buffer's own completed
  // handler. Metal runs a queue's completed handlers one after another in commit order, so once that fence is
  // signalled every handler of every earlier submission on the queue has returned. What the signalling handler still
  // does afterwards only releases objects it retained itself (the submission's fence and queue), never the device.
  //
  // On other drivers (lavapipe, desktop GPUs) this is a plain full wait: an empty submission with a fence is
  // signalled once all work previously submitted to the queue has completed (Vulkan 1.0 vkQueueSubmit).
  //
  // Every queue is locked through libplacebo for the whole wait: vkDeviceWaitIdle and vkQueueSubmit need external
  // synchronisation of the queues, and nothing may submit between the fence and the destruction.
  void wait_device_idle() {
    if (vk_ == nullptr || vk_->device == VK_NULL_HANDLE || vk_->get_proc_addr == nullptr) {
      return;
    }
    pl_gpu_finish(vk_->gpu);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const auto get_device_proc =
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(vk_->get_proc_addr(vk_->instance, "vkGetDeviceProcAddr"));
    if (get_device_proc == nullptr) {
      return;
    }
    VkDevice dev = vk_->device;
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    const auto device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(get_device_proc(dev, "vkDeviceWaitIdle"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(get_device_proc(dev, "vkGetDeviceQueue"));
    const auto queue_submit = reinterpret_cast<PFN_vkQueueSubmit>(get_device_proc(dev, "vkQueueSubmit"));
    const auto create_fence = reinterpret_cast<PFN_vkCreateFence>(get_device_proc(dev, "vkCreateFence"));
    const auto wait_fences = reinterpret_cast<PFN_vkWaitForFences>(get_device_proc(dev, "vkWaitForFences"));
    const auto destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(get_device_proc(dev, "vkDestroyFence"));
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    if (device_wait_idle == nullptr || get_queue == nullptr || queue_submit == nullptr || create_fence == nullptr ||
        wait_fences == nullptr || destroy_fence == nullptr) {
      return;
    }
    // Every queue is locked while the device drains, then a fence submitted behind each queue's work is waited for.
    // Nothing here allocates: ~VideoSurfaceImpl reaches this through destroy() and must not throw.
    for_each_queue([this](uint32_t qf, uint32_t qi) { vk_->lock_queue(vk_, qf, qi); });
    static_cast<void>(device_wait_idle(dev));
    for_each_queue([&](uint32_t qf, uint32_t qi) {
      VkQueue queue = VK_NULL_HANDLE;
      get_queue(dev, qf, qi, &queue);
      VkFenceCreateInfo info = {};
      info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      VkFence fence = VK_NULL_HANDLE;
      if (queue == VK_NULL_HANDLE || create_fence(dev, &info, nullptr, &fence) != VK_SUCCESS) {
        return;
      }
      // submitCount 0 with a fence: the fence alone goes into the queue, behind everything submitted before it.
      if (queue_submit(queue, 0, nullptr, fence) == VK_SUCCESS) {
        static_cast<void>(wait_fences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
      }
      destroy_fence(dev, fence, nullptr);
    });
    for_each_queue([this](uint32_t qf, uint32_t qi) { vk_->unlock_queue(vk_, qf, qi); });
  }

  // Calls fn(family, index) once for every queue of the graphics, compute and transfer families, which may coincide.
  template <typename Fn>
  void for_each_queue(const Fn& fn) const {
    const pl_vulkan_queue& graphics = vk_->queue_graphics;
    const pl_vulkan_queue& compute = vk_->queue_compute;
    const pl_vulkan_queue& transfer = vk_->queue_transfer;
    const auto in = [](const pl_vulkan_queue& q, uint32_t family, uint32_t index) {
      return q.index == family && index < q.count;
    };
    for (uint32_t i = 0; i < graphics.count; ++i) {
      fn(graphics.index, i);
    }
    for (uint32_t i = 0; i < compute.count; ++i) {
      if (!in(graphics, compute.index, i)) {
        fn(compute.index, i);
      }
    }
    for (uint32_t i = 0; i < transfer.count; ++i) {
      if (!in(graphics, transfer.index, i) && !in(compute, transfer.index, i)) {
        fn(transfer.index, i);
      }
    }
  }

  // The renderer, overlay, compare and measurement passes on gpu_. `host` makes the scope textures with the
  // target's interop (nullptr on a NATIVE GL target, which hands no texture to the host). The overlay passes found
  // unavailable on an earlier pl_gpu of this surface stay so, without a second RND-0080 (SPEC-ASSUMPTION(#1530)).
  bool create_gpu_state(detail::OffscreenGpu* host) {
    renderer_ = pl_renderer_create(log_, gpu_);
    if (renderer_ == nullptr) {
      return fail("pl_renderer", "pl_renderer_create failed");
    }
    overlay_gpu_ = std::make_unique<detail::OverlayLayerGpu>(gpu_);  // WI-2.431
    for (uint32_t i = 0; i < kOverlayPassCount; ++i) {
      const auto pass = static_cast<OverlayPass>(1U << i);
      if ((unavailable_passes_ & static_cast<uint32_t>(pass)) != 0) {
        overlay_gpu_->fail(pass, pass_reasons_.at(i));
      }
    }
    static_cast<void>(overlay_gpu_->take_unreported());
    if (overlays_ != nullptr) {
      overlay_gpu_->upload(overlays_.get());
      report_overlay_passes();
    }
    compare_.init(log_, gpu_);  // WI-1.410

    // §10.7: measurement passes. A GPU without what they need still renders; measure() then never becomes valid.
    if (!measurer_.init(log_, gpu_, host) && !measure_unavailable_logged_) {
      log_lines({"RND-0080 measurements unavailable: " + measurer_.unavailable_reason()});  // SPEC-ASSUMPTION(#1530)
      measure_unavailable_logged_ = true;
    }
    return true;
  }

  // Frees every object create_gpu_state(), set_frame() and set_compare() made on gpu_; the CPU side (overlays_, the
  // overlay cache, the compare mode) stays. #1630: after a pl_gpu change the slots are empty until
  // the host sends its pictures again.
  void release_gpu_state() {
    if (overlay_gpu_ != nullptr) {
      report_overlay_passes();
      unavailable_passes_ = overlay_gpu_->unavailable();
      for (uint32_t i = 0; i < kOverlayPassCount; ++i) {
        pass_reasons_.at(i) = overlay_gpu_->reason(static_cast<OverlayPass>(1U << i));
      }
    }
    overlay_gpu_.reset();
    measurer_.destroy();
    if (gpu_ != nullptr) {
      detail::destroy_slot(gpu_, slot_a_);
      plane_views_.destroy(gpu_);
      sample_grid_.destroy(gpu_);
      detail::destroy_slot(gpu_, slot_b_);
      windows_a_.release(gpu_);  // the probe copy pass of WI-A.407 belongs to this pl_gpu
      windows_b_.release(gpu_);
    }
    slot_a_ = detail::FrameSlot{};
    slot_b_ = detail::FrameSlot{};
    b_mismatch_ = false;
    b_converted_ = false;
    psnr_pending_ = false;
    psnr_ = {-1.0F, -1.0F, -1.0F};
    windows_a_.reset();  // also without a pl_gpu
    windows_b_.reset();
    compare_.destroy();
#if OVT_RENDER_GL_NATIVE
    if (gpu_ != nullptr) {
      pl_tex_destroy(gpu_, &diag_twin_);  // #1989
    }
    diag_twin_ = nullptr;
#endif
    pl_renderer_destroy(&renderer_);
  }

  void destroy() {
    release_gpu_state();
    overlays_.reset();
    overlay_cache_.clear();  // CPU arrays only; no GPU object outlives overlay_gpu_
    unavailable_passes_ = 0;
    measure_unavailable_logged_ = false;
    close_gl_native();
    close_native();
    offscreen_.destroy();  // the output texture, and the host's device or GL context wrapper
    gpu_ = nullptr;
    wait_device_idle();
    pl_vulkan_destroy(&vk_);
    pl_vk_inst_destroy(&inst_);
    instance_ = VK_NULL_HANDLE;
    gipa_ = nullptr;
    pl_log_destroy(&log_);
  }

  std::string prefix_;
  std::string error_;
  pl_log log_ = nullptr;
  pl_vk_inst inst_ = nullptr;
  pl_vulkan vk_ = nullptr;  // own Vulkan device (Interop::None, MetalTexture)
  // The instance of the device that presents NATIVE targets, and its unfiltered vkGetInstanceProcAddr: inst_'s, the
  // host's of a Kind::VulkanSurface init() target, or the VulkanSharedDevice host's. Not owned (inst_ is).
  VkInstance instance_ = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr gipa_ = nullptr;
  // The output texture and the §10.2.2 interop. mutable: the const CPU download takes a texture held by the host back
  // for the read (begin_frame/end_frame).
  mutable detail::OffscreenGpu offscreen_;
  pl_gpu gpu_ = nullptr;  // offscreen_.gpu()
  pl_renderer renderer_ = nullptr;
  detail::FrameSlot slot_a_;
  detail::FrameSlot slot_b_;  // compare picture, converted into A's grid (WI-1.410)
  CompareMode mode_;
  bool b_mismatch_ = false;   // RND-0010: B keeps its own size
  bool b_converted_ = false;  // slot B holds a converted copy
  detail::ComparePasses compare_;
  std::function<int64_t()> clock_;  // ms; steady_clock unless a test sets one (the host drives redraws, §10.6.4)
  int64_t flicker_start_ms_ = 0;
  bool psnr_pending_ = false;
  detail::IRect psnr_region_;
  std::array<float, 3> psnr_ = {-1.0F, -1.0F, -1.0F};
  detail::RenderParamSet params_;            // rebuilt for every render (§10.3.4)
  bool contrast_recovery_reported_ = false;  // #1985: the line above, once per surface
  detail::PlaneViews plane_views_;           // plane modes 1-4 (§10.6.1)
  detail::H273NoticeLog notice_log_;         // RND-0020/RND-0021 once per colour description (§10.3.3)
  DisplayTarget target_{};
  DisplayTarget::OutputEncoding active_ = DisplayTarget::OutputEncoding::Srgb8;
  std::unique_ptr<OverlaySet> overlays_;
  detail::OverlayCache overlay_cache_;  // WI-2.437; OverlayBuilder reaches it through detail::overlay_cache()
  std::unique_ptr<detail::OverlayLayerGpu> overlay_gpu_;  // GPU side of overlays_ (WI-2.431)
  detail::SampleGridLayer sample_grid_;                   // WI-1.409
  detail::Measurer measurer_;                             // §10.7 (WI-4.452)
  ViewState last_view_;                      // the last render()'s view, for pick() and export_png(..., nullptr)
  bool picked_view_ = false;                 // a render() has run
  mutable detail::SampleWindows windows_a_;  // probe code-value windows of slots A and B (§10.5.7)
  mutable detail::SampleWindows windows_b_;
  // NATIVE targets (WI-1.406): the platform object, its surface and libplacebo's swapchain on it.
  std::unique_ptr<detail::NativeOutput> native_;
  VkSurfaceKHR surf_ = VK_NULL_HANDLE;
  pl_swapchain sw_ = nullptr;
  // WI-1.411 (§10.3.6): the encoding's hint without metadata, the last hint sent, and whether the swapchain's colour
  // space is still to be compared with it.
  struct pl_color_space base_hint_ = {};
  struct pl_color_space hinted_ = {};
  bool check_hint_ = false;
  bool presented_ = false;  // a frame was presented on sw_ since the last wait_presents() (#1560)
  // Kept across a pl_gpu change (create_gpu_state()).
  uint32_t unavailable_passes_ = 0;
  std::array<std::string, kOverlayPassCount> pass_reasons_{};
  bool measure_unavailable_logged_ = false;
  // §10.4.3, #1630: a Kind::AndroidWindow target's EGL window surface (null elsewhere); with it, sw_ is
  // libplacebo's OpenGL swapchain on the surface and gpu_ is gl_'s.
  std::unique_ptr<detail::GlNativeOutput> gl_out_;
#if OVT_RENDER_GL_NATIVE
  pl_opengl gl_ = nullptr;
  pl_hdr_metadata gl_metadata_{};  // the static metadata last handed to gl_out_
  int readback_frames_ = 0;        // #1968: frames read back on gl_out_ (from 1)
  std::string render_inputs_;      // #1968: note_render_inputs() of this frame, "" when slot A was not drawn
  bool gl_info_logged_ = false;
  // #1989 (debug tests): the first draw's diagnostic on this window surface (native_diag.h).
  bool diag_done_ = false;
  std::string diag_words_;
  std::string gl_renderer_ = "unknown";
  detail::NativeDiagPasses diag_passes_;
  pl_tex diag_twin_ = nullptr;
#endif
};

}  // namespace

std::unique_ptr<VideoSurface> VideoSurface::create(const char* log_prefix) {
  return std::make_unique<VideoSurfaceImpl>(log_prefix);
}

namespace detail {

bool download_output(const VideoSurface& surface, OutputPixels& out) {
  const auto* impl = dynamic_cast<const VideoSurfaceImpl*>(&surface);
  if (impl == nullptr) {
    out = OutputPixels{};
    return false;
  }
  return impl->download(out);
}

void set_compare_clock(VideoSurface& surface, std::function<int64_t()> clock_ms) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl != nullptr) {
    impl->set_clock(std::move(clock_ms));
  }
}

OverlayCache* overlay_cache(VideoSurface& surface) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  return impl != nullptr ? &impl->overlay_cache() : nullptr;
}

bool set_scope_config(VideoSurface& surface, const ScopeConfig& config) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl == nullptr) {
    return false;
  }
  impl->set_scope_config(config);
  return true;
}

bool hold_readbacks(VideoSurface& surface, bool hold) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl == nullptr) {
    return false;
  }
  impl->hold_readbacks(hold);
  return true;
}

bool download_scope(VideoSurface& surface, ScopeKind kind, std::vector<uint16_t>& rgba16hf, int& width, int& height) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  return impl != nullptr && impl->download_scope(kind, rgba16hf, width, height);
}

bool force_overlay_pass_failure(VideoSurface& surface, OverlayPass pass, const std::string& reason) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl == nullptr) {
    return false;
  }
  impl->force_overlay_pass_failure(pass, reason);
  return true;
}

bool wait_id_readback(VideoSurface& surface, uint64_t timeout_ns) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  return impl != nullptr && impl->wait_ids(timeout_ns);
}

void set_id_region_mode(VideoSurface& surface, bool region) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl != nullptr) {
    impl->set_id_region_mode(region);
  }
}

uint32_t id_buffer_at(VideoSurface& surface, int px, int py) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  return impl != nullptr ? impl->id_at(px, py) : 0;
}

uint64_t probe_window_downloads(const VideoSurface& surface) {
  const auto* impl = dynamic_cast<const VideoSurfaceImpl*>(&surface);
  return impl != nullptr ? impl->window_downloads() : 0;
}

void force_probe_code_copy(VideoSurface& surface, bool force) {
  auto* impl = dynamic_cast<VideoSurfaceImpl*>(&surface);
  if (impl != nullptr) {
    impl->force_probe_copy(force);
  }
}

size_t probe_window_plane_bytes(const VideoSurface& surface) {
  const auto* impl = dynamic_cast<const VideoSurfaceImpl*>(&surface);
  return impl != nullptr ? impl->window_plane_bytes() : 0;
}

bool slot_a_chroma_shift(const VideoSurface& surface, float& shift_x, float& shift_y) {
  const auto* impl = dynamic_cast<const VideoSurfaceImpl*>(&surface);
  return impl != nullptr && impl->chroma_shift(shift_x, shift_y);
}

}  // namespace detail
}  // namespace ovt::render
