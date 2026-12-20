// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Vulkan native target of the Linux host (chapter 10 §10.4.2, WI-4.450): DisplayTarget{Kind::VulkanSurface,
// native = VkSurfaceKHR, native2 = VkInstance}. The app's child QWindow(VulkanSurface) is a wl_subsurface of the
// Picture panel's window; Qt creates its VkSurfaceKHR on the app's QVulkanInstance (QVulkanInstance::surfaceForWindow)
// and keeps owning it. Mesa's WSI tags the wl_surface through wp_color_management_surface_v1 when the swapchain uses an
// HDR colour space, so nothing here touches the Wayland protocol (§10.4.2: OVT MUST NOT create its own
// colour-management surface object for that wl_surface). The kind is portable (§10.2.2 "Any"): the file builds on every
// platform, and the render tests drive it with a VK_EXT_headless_surface surface.

#include <memory>
#include <string>

#include <dlfcn.h>

#include <libplacebo/colorspace.h>
#include <vulkan/vulkan.h>

#include "native_target.h"

namespace ovt::render::detail {

namespace {

class VulkanSurfaceOutput final : public NativeOutput {
 public:
  VulkanSurfaceOutput(VkSurfaceKHR surface, VkInstance instance) : surface_(surface), instance_(instance) {}

  VkSurfaceKHR create_surface(VkInstance instance, PFN_vkGetInstanceProcAddr /*gipa*/, std::string& error) override {
    // A VkSurfaceKHR is a child of the instance it was created on; a device of another instance cannot present to it.
    if (instance != instance_) {
      error =
          "the VkSurfaceKHR of a Kind::VulkanSurface target belongs to another VkInstance (DisplayTarget.native2) "
          "than the surface's Vulkan device";
      return VK_NULL_HANDLE;
    }
    return surface_;
  }
  // No layer to configure: the swapchain's format pair and HDR metadata (vkSetHdrMetadataEXT, through
  // pl_swapchain_colorspace_hint) are all the window system sees, and the drawable size is the swapchain extent.
  void configure(DisplayTarget::OutputEncoding /*encoding*/, int /*width*/, int /*height*/) override {}
  void set_content_metadata(const struct pl_hdr_metadata& /*hdr*/) override {}
  // Wayland reports luminance through wp_color_manager_v1 image descriptions (display_probe(), WI-4.451), not as a
  // polled headroom; the host retargets when DisplayCaps change.
  [[nodiscard]] float polled_headroom() const override { return 0.0F; }
  [[nodiscard]] bool owns_surface() const override { return false; }

 private:
  VkSurfaceKHR surface_;
  VkInstance instance_;
};

}  // namespace

std::unique_ptr<NativeOutput> create_vulkan_surface_output(const DisplayTarget& target, std::string& error) {
  if (target.native == nullptr || target.native2 == nullptr) {
    error = "a Kind::VulkanSurface target needs native = VkSurfaceKHR and native2 = VkInstance";
    return nullptr;
  }
  return std::make_unique<VulkanSurfaceOutput>(surface_handle(target.native), required_instance(target));
}

VkInstance required_instance(const DisplayTarget& target) {
  if (target.kind != DisplayTarget::Kind::VulkanSurface) {
    return VK_NULL_HANDLE;
  }
  return static_cast<VkInstance>(target.native2);
}

PFN_vkGetInstanceProcAddr loader_get_instance_proc_addr() {
  // The host (Qt's QVulkanInstance) and libplacebo resolve the same loader, so its symbol is already global.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym returns void*
  return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(RTLD_DEFAULT, "vkGetInstanceProcAddr"));
}

}  // namespace ovt::render::detail
