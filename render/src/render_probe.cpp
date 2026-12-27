// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_render_probe_json() (chapter 12 §12.2.16, WI-4.544): the Vulkan devices libplacebo sees and the display
// capabilities of §10.4.5, as JSON for `ovt doctor`. Headless: it creates an instance and a device, never a surface.

#include "ovt/render/probe.h"

#include <libplacebo/gpu.h>
#include <libplacebo/log.h>
#include <libplacebo/vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "ovt/render/display_caps.h"
#include "ovt/render/video_surface.h"
#include "pipeline/plane_format.h"

namespace {

using nlohmann::json;

// A NUL-terminated char array of a libplacebo / Vulkan / DisplayCaps struct as text.
template <std::size_t N>
std::string text(const char (&chars)[N]) {  // NOLINT(modernize-avoid-c-arrays)
  return {std::begin(chars), std::find(std::begin(chars), std::end(chars), '\0')};
}

const char* device_type_name(VkPhysicalDeviceType t) {
  switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
      return "software";
    default:
      return "other";
  }
}

// Lists the devices of `inst` through its own entry points.
json list_devices(const pl_vk_inst inst) {
  json devices = json::array();
  const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
      inst->get_proc_addr(inst->instance, "vkEnumeratePhysicalDevices"));
  const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      inst->get_proc_addr(inst->instance, "vkGetPhysicalDeviceProperties"));
  if (enumerate == nullptr || properties == nullptr) {
    return devices;
  }
  uint32_t count = 0;
  if (enumerate(inst->instance, &count, nullptr) != VK_SUCCESS || count == 0) {
    return devices;
  }
  std::vector<VkPhysicalDevice> handles(count);
  if (enumerate(inst->instance, &count, handles.data()) < 0) {
    return devices;
  }
  handles.resize(count);
  for (VkPhysicalDevice h : handles) {
    VkPhysicalDeviceProperties p{};
    properties(h, &p);
    devices.push_back({{"name", text(p.deviceName)},
                       {"type", device_type_name(p.deviceType)},
                       {"api_version", std::to_string(VK_API_VERSION_MAJOR(p.apiVersion)) + "." +
                                           std::to_string(VK_API_VERSION_MINOR(p.apiVersion)) + "." +
                                           std::to_string(VK_API_VERSION_PATCH(p.apiVersion))},
                       {"driver_version", p.driverVersion},
                       {"vendor_id", p.vendorID},
                       {"device_id", p.deviceID}});
  }
  return devices;
}

json probe_gpu() {
  json gpu = {{"available", false}, {"error", ""}, {"devices", json::array()}};
  struct pl_log_params log_params = {};
  log_params.log_level = PL_LOG_NONE;
  pl_log log = pl_log_create(PL_API_VER, &log_params);
  if (log == nullptr) {
    gpu["error"] = "pl_log_create failed";
    return gpu;
  }
  pl_vk_inst inst = pl_vk_inst_create(log, &pl_vk_inst_default_params);
  if (inst == nullptr) {
    gpu["error"] = "no Vulkan instance (Vulkan loader missing or no ICD)";
    pl_log_destroy(&log);
    return gpu;
  }
  gpu["devices"] = list_devices(inst);
  struct pl_vulkan_params vk_params = pl_vulkan_default_params;
  vk_params.instance = inst->instance;
  vk_params.get_proc_addr = inst->get_proc_addr;
  vk_params.allow_software = true;
  pl_vulkan vk = pl_vulkan_create(log, &vk_params);
  if (vk == nullptr) {
    gpu["error"] = "pl_vulkan_create found no usable Vulkan device";
  } else {
    gpu["available"] = true;
    gpu["glsl_version"] = vk->gpu->glsl.version;
    gpu["max_texture_2d"] = vk->gpu->limits.max_tex_2d_dim;
    // WI-A.411 (#1736): false means 9- to 11-bit planes take the R16F fallback and 12- to 16-bit pictures are refused.
    gpu["r16_unorm"] = ovt::render::detail::r16_unorm_available(vk->gpu);
    pl_vulkan_destroy(&vk);
  }
  pl_vk_inst_destroy(&inst);
  pl_log_destroy(&log);
  return gpu;
}

json probe_display() {
  const ovt::render::DisplayCaps c = ovt::render::display_probe(ovt::render::DisplayTarget{});
  return json::array({{{"hdr_capable", c.hdr_capable},
                       {"hdr_active", c.hdr_active},
                       {"headroom", c.headroom},
                       {"potential_headroom", c.potential_headroom},
                       {"sdr_white_nits", c.sdr_white_nits == c.sdr_white_nits ? c.sdr_white_nits : 0.0F},
                       {"max_nits", c.max_nits},
                       {"min_nits", c.min_nits},
                       {"max_fall_nits", c.max_fall_nits},
                       {"supports_pq", c.supports_pq},
                       {"supports_hlg", c.supports_hlg},
                       {"supports_scrgb", c.supports_scrgb},
                       {"wide_gamut", c.wide_gamut},
                       {"primaries", text(c.primaries_name)},
                       {"source", text(c.source)},
                       {"reason", text(c.reason)},
                       {"platform_detail", text(c.platform_detail)}}});
}

constexpr const char* kProbeFailedJson =
    R"({"gpu":{"available":false,"error":"probe failed","devices":[]},"displays":[]})";

}  // namespace

extern "C" OVT_RENDER_API const char* ovt_render_probe_json(void) noexcept {
  thread_local std::string out;
  try {
    json result = {{"gpu", json::object()}, {"displays", json::array()}};
    try {
      result["gpu"] = probe_gpu();
    } catch (const std::exception& e) {
      result["gpu"] = {
          {"available", false}, {"error", std::string("probe failed: ") + e.what()}, {"devices", json::array()}};
    }
    try {
      result["displays"] = probe_display();
    } catch (const std::exception&) {
      result["displays"] = json::array();
    }
    out = result.dump(-1, ' ', false, json::error_handler_t::replace);
  } catch (...) {
    return kProbeFailedJson;  // a literal: nothing here can throw
  }
  return out.c_str();
}
