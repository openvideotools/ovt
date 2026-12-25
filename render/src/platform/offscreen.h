// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The GPU context and output texture of an OffscreenTexture target, one per row of the §10.2.2 interop table
// (chapter 10, WI-1.404):
//
//   Interop::None                the surface's own Vulkan device; read back with pl_tex_download (tests, CLI)
//   Interop::MetalTexture        the surface's own Vulkan device on MoltenVK; the output VkImage is created exportable
//                                and its id<MTLTexture> is handed to the host (macOS)
//   Interop::VulkanSharedDevice  the host's VkDevice through pl_vulkan_import; the VkImage is held for the host in
//                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL between renders (Linux)
//   Interop::GlTexture           the GL context current on the render thread (shared with the host's); the texture
//                                name is handed to the host with a fence (Android)
//
// Besides the output texture, the surface hands the host the scope textures of §10.7.9 (WI-4.454) through the same
// interop: HostTexture is one such texture, and begin_frame()/end_frame() take back and hand out all of them.
//
// Internal to libovt-render; VideoSurfaceImpl owns one OffscreenGpu per init().

#ifndef OVT_RENDER_SRC_PLATFORM_OFFSCREEN_H
#define OVT_RENDER_SRC_PLATFORM_OFFSCREEN_H

#include <cstdint>
#include <string>
#include <vector>

#include <libplacebo/gpu.h>
#include <libplacebo/log.h>
#include <libplacebo/vulkan.h>

#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

// The pl_fmt name of an offscreen format (libplacebo's "rgba16f" is an emulated 32-bit host format, hence "rgba16hf").
const char* offscreen_format_name(DisplayTarget::OffscreenFormat f);

// True for a VulkanSharedDevice driver on which the host must not get the device back while libplacebo's work is
// still running: Mesa's lavapipe (`driver_id` VK_DRIVER_ID_MESA_LLVMPIPE) before 25.0, by the "Mesa X.Y" prefix of
// VkPhysicalDeviceDriverProperties::driverInfo (lavapipe 23.2 and 24.0 report driverVersion 1, so the version is read
// from the text; a lavapipe whose text does not parse counts as affected). Mesa 23.2.1 and 24.0.5 compile llvmpipe's
// texture-sampling functions when the host creates a VkSampler with a new state, and realloc() every texture's
// function table to do it while shaders already submitted on the device's queue read those tables from the
// rasterizer threads (lp_texture_handle.c, llvmpipe_register_sampler): a use-after-free that crashes inside the
// running shader. Qt Quick creates such samplers lazily during the frame in which libplacebo has just submitted its
// render, which crashed ovt_tests_app_picture now and then on CI's Mesa 23.2.1 (Ubuntu 22.04, #1231). Mesa 25.0
// compiles the functions on demand under a lock and keeps the old tables (checked in 25.0.3; 24.1 to 24.3 were not
// checked and count as affected). Exported for the render tests only (render_test_interop).
OVT_RENDER_API bool host_handoff_needs_idle_gpu(uint32_t driver_id, const char* driver_info);

// host_handoff_needs_idle_gpu() for the host's device, from its VkPhysicalDeviceDriverProperties (core in Vulkan 1.2,
// which libplacebo requires of the host's device). False when the query is not available. Exported for the render
// tests only.
OVT_RENDER_API bool vulkan_device_needs_idle_handoff(const VulkanDeviceInfo& info);

// A texture the host samples through the target's interop: the output texture or a scope texture (§10.7.9).
struct HostTexture {
  pl_tex tex = nullptr;
  int width = 0;
  int height = 0;
  DisplayTarget::OffscreenFormat format = DisplayTarget::OffscreenFormat::Rgba8Srgb;
  bool held = false;  // VulkanSharedDevice: the image is held for the host (pl_vulkan_hold_ex)
  // MetalTexture: the exportable VkImage behind the wrapped pl_tex, and its id<MTLTexture>.
  VkImage mtl_image = VK_NULL_HANDLE;
  VkDeviceMemory mtl_memory = VK_NULL_HANDLE;
  void* mtl_texture = nullptr;
};

class OffscreenGpu {
 public:
  OffscreenGpu() = default;
  OffscreenGpu(const OffscreenGpu&) = delete;
  OffscreenGpu& operator=(const OffscreenGpu&) = delete;
  OffscreenGpu(OffscreenGpu&&) = delete;
  OffscreenGpu& operator=(OffscreenGpu&&) = delete;
  ~OffscreenGpu() { destroy(); }

  // Sets up the pl_gpu that serves `target.interop`: `own_vk` (the surface's device, which the caller keeps owning)
  // for None and MetalTexture, the host's VkDevice or current GL context otherwise. On failure returns false with the
  // RND-0002 stage and reason.
  bool create(pl_log log, const DisplayTarget& target, pl_vulkan own_vk, std::string& stage, std::string& reason);
  // Releases the output texture and what create() made. The caller destroys its other pl_gpu objects (renderer,
  // uploaded planes) before, and its own Vulkan device after.
  void destroy();

  [[nodiscard]] pl_gpu gpu() const { return gpu_; }
  [[nodiscard]] DisplayTarget::Interop interop() const { return interop_; }
  // The Vulkan device behind gpu(): the surface's own (None, MetalTexture) or the imported host device
  // (VulkanSharedDevice); nullptr for GlTexture. A NATIVE swapchain presents from it.
  [[nodiscard]] pl_vulkan vulkan() const { return vk_; }

  // (Re)creates the output texture for `target` (size, offscreen_format). The texture is the libplacebo side's until
  // the first end_frame().
  bool create_texture(const DisplayTarget& target, std::string& reason);
  [[nodiscard]] pl_tex texture() const { return out_.tex; }

  // (Re)creates a further texture the host samples through the same interop (renderable, sampleable, blit_dst and,
  // where the format allows, host-readable), cleared to zero. It takes part in begin_frame()/end_frame() until
  // destroy_extra() or destroy(); `t` must stay at the same address until then.
  bool create_extra(HostTexture& t, int width, int height, DisplayTarget::OffscreenFormat format, std::string& reason);
  void destroy_extra(HostTexture& t);

  // Takes the textures back from the host before libplacebo draws into or reads them (Vulkan: release the holds; GL:
  // drop the previous fence). Returns true when the output texture had been handed to the host, so a caller that only
  // reads it (the CPU download) can hand it back with end_frame().
  bool begin_frame();
  // Submits the frame and hands the textures to the host under the platform's sync rule (§10.2.2): pl_gpu_flush for
  // every interop; VulkanSharedDevice holds the image in SHADER_READ_ONLY_OPTIMAL (and waits for the GPU on a driver of
  // host_handoff_needs_idle_gpu()); MetalTexture waits for the GPU (Qt samples on another MTLCommandQueue); GlTexture
  // inserts a fence (or glFinish with OVT_RENDER_GL_FINISH=1).
  void end_frame();

  // The host's view of the output texture (§10.2.2 ExternalTexture).
  [[nodiscard]] ExternalTexture describe(const DisplayTarget& target) const;
  // The host's view of any HostTexture of this OffscreenGpu (an empty one before it is created).
  [[nodiscard]] ExternalTexture describe(const HostTexture& h) const;

 private:
  bool check_metal(std::string& stage, std::string& reason);
  bool import_vulkan(const DisplayTarget& target, std::string& stage, std::string& reason);
  bool create_gl(std::string& stage, std::string& reason);
  bool create_host_texture(HostTexture& t, int width, int height, DisplayTarget::OffscreenFormat format,
                           bool need_readable, std::string& reason);
  bool create_metal_texture(HostTexture& t, pl_fmt fmt, std::string& reason);
  void destroy_host_texture(HostTexture& t);
  void release(HostTexture& t);
  void hold(HostTexture& t);
  void wait_hold_sem();

  DisplayTarget::Interop interop_ = DisplayTarget::Interop::None;
  pl_log log_ = nullptr;
  pl_vulkan vk_ = nullptr;  // the surface's device (not owned) or the imported host device (owned)
  bool imported_ = false;
  pl_gpu gpu_ = nullptr;
  HostTexture out_;                   // the output texture
  std::vector<HostTexture*> extras_;  // create_extra() textures (not owned)
  VkSemaphore hold_sem_ = VK_NULL_HANDLE;
  uint64_t hold_value_ = 0;      // the value the next hold signals is ++hold_value_
  uint64_t hold_signalled_ = 0;  // the value of the last hold that pl_vulkan_hold_ex accepted (0: none)
  // VulkanSharedDevice on a driver of host_handoff_needs_idle_gpu(): end_frame() waits for the GPU before it returns.
  bool idle_handoff_ = false;
  // GlTexture
  void* gl_ = nullptr;       // pl_opengl (kept opaque so this header needs no libplacebo/opengl.h)
  void* gl_sync_ = nullptr;  // GLsync of the last end_frame(), handed to the host as ExternalTexture.handle2
  bool gl_finish_ = false;   // OVT_RENDER_GL_FINISH=1
};

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_OFFSCREEN_H
