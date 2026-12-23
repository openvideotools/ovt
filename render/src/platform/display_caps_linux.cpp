// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// display_probe() on Linux and every platform without a probe of its own (chapter 10 §10.4.5; WI-1.407, WI-4.450).
// Step 1 (session check: X11 -> "X11 session") and step 3 (the HDR format pairs the target's own VkSurfaceKHR offers,
// §10.4.2) run here; the rules are caps_from_linux() in display_caps_rules.cpp. SPEC-ASSUMPTION(#1129): until the
// Wayland compositor probe (wp_color_manager_v1, step 2 and the luminance fields) arrives with WI-4.451, a Wayland
// session whose surface offers an HDR pair is capable: Mesa's WSI offers the HDR colour spaces only when the compositor
// supports the colour-management protocol (§10.4.2).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#include <vulkan/vulkan.h>

#include "ovt/render/display_caps.h"
#include "platform/display_caps_rules.h"
#include "platform/native_target.h"

namespace ovt::render {

namespace detail {

namespace {

template <typename Fn>
Fn instance_fn(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, const char* name) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
  return reinterpret_cast<Fn>(gipa(instance, name));
}

// §10.4.5 step 3 on the host's surface of a Kind::VulkanSurface target: the formats of the first physical device of
// its instance with a queue family that can present to it.
void probe_surface(const DisplayTarget& where, LinuxScreenInfo& info) {
  info.surface_check = ScreenInfo::SurfaceCheck::Failed;
  const PFN_vkGetInstanceProcAddr gipa = loader_get_instance_proc_addr();
  if (gipa == nullptr) {
    info.surface_error = "no Vulkan loader";
    return;
  }
  auto* const instance = static_cast<VkInstance>(where.native2);
  VkSurfaceKHR surface = surface_handle(where.native);
  const auto enumerate = instance_fn<PFN_vkEnumeratePhysicalDevices>(gipa, instance, "vkEnumeratePhysicalDevices");
  const auto families = instance_fn<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
      gipa, instance, "vkGetPhysicalDeviceQueueFamilyProperties");
  const auto support =
      instance_fn<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(gipa, instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
  const auto formats =
      instance_fn<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(gipa, instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
  if (enumerate == nullptr || families == nullptr || support == nullptr || formats == nullptr) {
    info.surface_error = "the instance lacks VK_KHR_surface";
    return;
  }
  uint32_t n_dev = 0;
  std::vector<VkPhysicalDevice> devices;
  if (enumerate(instance, &n_dev, nullptr) == VK_SUCCESS) {
    devices.resize(n_dev);
    if (enumerate(instance, &n_dev, devices.data()) != VK_SUCCESS) {
      devices.clear();
    }
    devices.resize(std::min<size_t>(devices.size(), n_dev));
  }
  for (VkPhysicalDevice dev : devices) {
    uint32_t n_qf = 0;
    families(dev, &n_qf, nullptr);
    bool can_present = false;
    for (uint32_t qf = 0; qf < n_qf && !can_present; ++qf) {
      VkBool32 ok = VK_FALSE;
      can_present = support(dev, qf, surface, &ok) == VK_SUCCESS && ok == VK_TRUE;
    }
    uint32_t n = 0;
    if (!can_present || formats(dev, surface, &n, nullptr) != VK_SUCCESS) {
      continue;
    }
    info.surface_formats.resize(n);
    if (formats(dev, surface, &n, info.surface_formats.data()) == VK_SUCCESS) {
      info.surface_formats.resize(n);
      info.surface_check = ScreenInfo::SurfaceCheck::Done;
      return;
    }
    info.surface_formats.clear();
  }
  info.surface_error = devices.empty() ? "no Vulkan device" : "no Vulkan device can present to the surface";
}

}  // namespace

std::unique_ptr<DisplayWatcher> watch_display(const DisplayTarget& /*where*/,
                                              const std::function<void()>& /*on_change*/) {
  return nullptr;  // wp_image_description change events: WI-4.451
}

}  // namespace detail

DisplayCaps display_probe(const DisplayTarget& where) {
  detail::LinuxScreenInfo info;
  // NOLINTBEGIN(concurrency-mt-unsafe): the environment is not modified while the app runs
  info.session =
      detail::linux_session(std::getenv("QT_QPA_PLATFORM"), std::getenv("WAYLAND_DISPLAY"), std::getenv("DISPLAY"));
  // NOLINTEND(concurrency-mt-unsafe)
  if (info.session == detail::LinuxSession::Wayland && where.kind == DisplayTarget::Kind::VulkanSurface &&
      where.native != nullptr && where.native2 != nullptr) {
    detail::probe_surface(where, info);
  }
  return detail::caps_from_linux(info);
}

}  // namespace ovt::render
