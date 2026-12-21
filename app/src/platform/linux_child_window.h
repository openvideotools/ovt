// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Linux NATIVE host (chapter 10 §10.4.2; WI-4.450b): see linux_child_window.cpp. Built on Linux desktops whose Qt
// has Vulkan (OVT_LINUX_NATIVE_HOST); make_platform_native_backend() (native_surface_host.h) is defined there.

#ifndef OVT_APP_PLATFORM_LINUX_CHILD_WINDOW_H
#define OVT_APP_PLATFORM_LINUX_CHILD_WINDOW_H

#include <QString>

#include <functional>

namespace ovt::app {

// Asks Qt to create Qt Quick's VkInstance with VK_EXT_swapchain_colorspace and VK_KHR_get_surface_capabilities2, where
// offered (§10.4.2). The device extension is Platform::requestVulkanDeviceExtensions()'s. Call before the first
// window exists.
void request_linux_hdr_vulkan_extensions();

// Runs `fn` with a VkSurfaceKHR and its VkInstance of a hidden probe window (both valid only during the call), for
// display_probe() of a Kind::VulkanSurface target (§10.4.5 step 3). Wayland only; false with `error` when no surface
// could be made.
bool with_linux_probe_surface(const std::function<void(void* surface, void* instance)>& fn, QString& error);

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_LINUX_CHILD_WINDOW_H
