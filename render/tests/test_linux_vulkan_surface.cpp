// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.450a (chapter 10 §10.4.2, §10.11; SPEC-ASSUMPTION(#1129)): DisplayTarget{Kind::VulkanSurface}. The test plays
// the Linux host: it creates a VkInstance with VK_EXT_headless_surface (the stand-in for Qt's QVulkanInstance and
// its wl_surface; lavapipe on CI), a VkSurfaceKHR on it, and for the shared-device case a VkDevice it hands over as
// VulkanDeviceInfo. The encoding rules run everywhere; the swapchain cases skip on hosts without headless WSI.
// AT1 (Pq10 on Plasma 6.4 + Mesa 25.1) is a manual record (WI-4.450b); AT2 is in test_display_caps.cpp.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <dlfcn.h>
#include <vulkan/vulkan.h>

#include "crash_backtrace.h"
#include "ovt/render/video_surface.h"
#include "platform/native_target.h"
#include "render_test_support.h"
#include "surface/output_download.h"

namespace {

using ovt::render::DisplayTarget;
using ovt::render::VideoSurface;
using ovt::render::ViewState;
using ovt::render::VulkanDeviceInfo;
using ovt::render::detail::choose_native_encoding;
using Encoding = DisplayTarget::OutputEncoding;
using Kind = DisplayTarget::Kind;

const VkSurfaceFormatKHR kSdr = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
const VkSurfaceFormatKHR kPq = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT};
const VkSurfaceFormatKHR kScRgb = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_BT2020_LINEAR_EXT};  // #470

DisplayTarget request(Kind kind, Encoding encoding) {
  DisplayTarget t;
  t.kind = kind;
  t.encoding = encoding;
  t.hdr_capable = true;
  return t;
}

}  // namespace

TEST_CASE("render_test_vulkan_surface: Linux prefers PQ and falls back to the linear pair (§10.4.2)",
          "[fast][render]") {
  const std::vector<VkSurfaceFormatKHR> both = {kSdr, kScRgb, kPq};
  const std::vector<VkSurfaceFormatKHR> scrgb_only = {kSdr, kScRgb};
  const std::vector<VkSurfaceFormatKHR> pq_only = {kSdr, kPq};
  const std::vector<VkSurfaceFormatKHR> sdr_only = {kSdr};

  auto c = choose_native_encoding(request(Kind::VulkanSurface, Encoding::Pq10), both);
  CHECK(c.encoding == Encoding::Pq10);
  REQUIRE(c.pairs.size() == 1);
  CHECK(c.pairs[0].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);

  c = choose_native_encoding(request(Kind::VulkanSurface, Encoding::Pq10), scrgb_only);
  CHECK(c.encoding == Encoding::ScRgbLinear16F);
  CHECK_FALSE(c.no_hdr_format);
  REQUIRE(c.pairs.size() == 1);
  CHECK(c.pairs[0].format == VK_FORMAT_R16G16B16A16_SFLOAT);

  c = choose_native_encoding(request(Kind::VulkanSurface, Encoding::ScRgbLinear16F), pq_only);
  CHECK(c.encoding == Encoding::Pq10);

  c = choose_native_encoding(request(Kind::VulkanSurface, Encoding::Pq10), sdr_only);
  CHECK(c.encoding == Encoding::Srgb8);
  CHECK(c.no_hdr_format);  // RND-0040
  REQUIRE(c.pairs.size() == 1);
  CHECK(c.pairs[0].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);

  // macOS keeps WI-1.406's rule: only the requested encoding.
  c = choose_native_encoding(request(Kind::MetalLayer, Encoding::Pq10), scrgb_only);
  CHECK(c.encoding == Encoding::Srgb8);
  CHECK(c.no_hdr_format);
}

TEST_CASE("render_test_vulkan_surface: a VulkanSurface target needs its surface and instance", "[fast][render]") {
  std::string why;
  DisplayTarget t = request(Kind::VulkanSurface, Encoding::Pq10);
  CHECK(ovt::render::detail::create_vulkan_surface_output(t, why) == nullptr);
  CHECK(why.find("native = VkSurfaceKHR and native2 = VkInstance") != std::string::npos);
  CHECK(ovt::render::detail::required_instance(t) == VK_NULL_HANDLE);
  CHECK(ovt::render::detail::required_instance(request(Kind::MetalLayer, Encoding::Pq10)) == VK_NULL_HANDLE);

  auto surface = VideoSurface::create("render-test");
  t.width = 16;
  t.height = 16;
  CHECK_FALSE(surface->init(t));
  CHECK(std::string(surface->last_error()).find("RND-0002 renderer init failed: target:") == 0);
}

// ---- The swapchain cases on a headless surface of the test's own instance ------------------------------------------
namespace {

PFN_vkGetInstanceProcAddr loader_gipa() {
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): dlsym returns void*
  void* sym = dlsym(RTLD_DEFAULT, "vkGetInstanceProcAddr");
  if (sym == nullptr) {
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_GLOBAL);
    sym = lib != nullptr ? dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
  }
  return reinterpret_cast<PFN_vkGetInstanceProcAddr>(sym);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

// The host: instance (+ headless surface), optionally a device with libplacebo's required features and
// VK_KHR_swapchain on queue (family, 0), as Qt RHI creates it.
class SurfaceHost {
 public:
  SurfaceHost() = default;
  SurfaceHost(const SurfaceHost&) = delete;
  SurfaceHost& operator=(const SurfaceHost&) = delete;
  SurfaceHost(SurfaceHost&&) = delete;
  SurfaceHost& operator=(SurfaceHost&&) = delete;
  ~SurfaceHost() {
    if (device_ != VK_NULL_HANDLE) {
      fn<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device_);
      fn<PFN_vkDestroyDevice>("vkDestroyDevice")(device_, nullptr);
    }
    if (surface_ != VK_NULL_HANDLE) {  // the host's to destroy, after the VideoSurface released it
      fn<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR")(instance_, surface_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) {
      fn<PFN_vkDestroyInstance>("vkDestroyInstance")(instance_, nullptr);
    }
  }

  // "" on success, else why the host cannot exist here (the test skips).
  std::string create(bool with_device) {
    gipa_ = loader_gipa();
    if (gipa_ == nullptr) {
      return "no Vulkan loader";
    }
    VkApplicationInfo app = {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "ovt-render-vulkan-surface-test";
    app.apiVersion = VK_API_VERSION_1_2;
    const std::vector<const char*> exts = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_EXT_headless_surface"};
    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    ici.ppEnabledExtensionNames = exts.data();
    const auto create_instance = fn<PFN_vkCreateInstance>("vkCreateInstance");
    if (create_instance == nullptr || create_instance(&ici, nullptr, &instance_) != VK_SUCCESS) {
      return "no Vulkan instance with VK_EXT_headless_surface";
    }
    const auto create_headless = fn<PFN_vkCreateHeadlessSurfaceEXT>("vkCreateHeadlessSurfaceEXT");
    VkHeadlessSurfaceCreateInfoEXT hci = {};
    hci.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
    if (create_headless == nullptr || create_headless(instance_, &hci, nullptr, &surface_) != VK_SUCCESS) {
      return "vkCreateHeadlessSurfaceEXT failed";
    }
    return with_device ? create_device() : "";
  }

  [[nodiscard]] DisplayTarget target(Encoding encoding, bool hdr_capable) const {
    DisplayTarget t;
    t.kind = Kind::VulkanSurface;
    t.native = surface_;
    t.native2 = instance_;
    t.width = 32;
    t.height = 16;
    t.encoding = encoding;
    t.hdr_capable = hdr_capable;
    return t;
  }

  [[nodiscard]] VulkanDeviceInfo info() const {
    VulkanDeviceInfo i{};
    i.instance = instance_;
    i.physical_device = phys_;
    i.device = device_;
    i.queue_family = family_;
    i.queue_index = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): VulkanDeviceInfo keeps the PFN as void*
    i.get_instance_proc_addr = reinterpret_cast<void*>(gipa_);
    return i;
  }

 private:
  template <typename Fn>
  Fn fn(const char* name) const {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Vulkan's generic PFN_vkVoidFunction
    return reinterpret_cast<Fn>(gipa_(instance_, name));
  }

  std::string create_device() {
    uint32_t count = 0;
    fn<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(instance_, &count, nullptr);
    std::vector<VkPhysicalDevice> phys(count);
    fn<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(instance_, &count, phys.data());
    const auto families = fn<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
    const auto support = fn<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR");
    for (VkPhysicalDevice p : phys) {
      VkPhysicalDeviceVulkan12Features f12 = {};
      f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
      VkPhysicalDeviceFeatures2 f2 = {};
      f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
      f2.pNext = &f12;
      fn<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2")(p, &f2);
      if (f12.timelineSemaphore != VK_TRUE || f12.hostQueryReset != VK_TRUE) {
        continue;
      }
      uint32_t n = 0;
      families(p, &n, nullptr);
      std::vector<VkQueueFamilyProperties> props(n);
      families(p, &n, props.data());
      for (uint32_t i = 0; i < n && phys_ == VK_NULL_HANDLE; ++i) {
        VkBool32 present = VK_FALSE;
        if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && support(p, i, surface_, &present) == VK_SUCCESS &&
            present == VK_TRUE) {
          phys_ = p;
          family_ = i;
        }
      }
    }
    if (phys_ == VK_NULL_HANDLE) {
      return "no Vulkan 1.2 device that can present to a headless surface";
    }
    const float priority = 1.0F;
    VkDeviceQueueCreateInfo qci = {};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan12Features f12 = {};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.timelineSemaphore = VK_TRUE;
    f12.hostQueryReset = VK_TRUE;
    // As the Linux app host's Qt RHI device: VK_KHR_swapchain, plus VK_EXT_hdr_metadata where offered (WI-4.450b),
    // the extensions the surface lists when it imports the device (SPEC-ASSUMPTION(#1129)).
    std::vector<const char*> exts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    uint32_t n_ext = 0;
    const auto enumerate = fn<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    enumerate(phys_, nullptr, &n_ext, nullptr);
    std::vector<VkExtensionProperties> offered(n_ext);
    enumerate(phys_, nullptr, &n_ext, offered.data());
    for (const VkExtensionProperties& e : offered) {
      if (std::string_view(static_cast<const char*>(e.extensionName)) == VK_EXT_HDR_METADATA_EXTENSION_NAME) {
        exts.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
      }
    }
    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f12;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    dci.ppEnabledExtensionNames = exts.data();
    if (fn<PFN_vkCreateDevice>("vkCreateDevice")(phys_, &dci, nullptr, &device_) != VK_SUCCESS) {
      return "vkCreateDevice failed";
    }
    return "";
  }

  PFN_vkGetInstanceProcAddr gipa_ = nullptr;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkPhysicalDevice phys_ = VK_NULL_HANDLE;
  uint32_t family_ = 0;
  VkDevice device_ = VK_NULL_HANDLE;
};

#define OVT_HOST_OR_SKIP(host, with_device)              \
  do {                                                   \
    const std::string why_ = (host).create(with_device); \
    if (!why_.empty()) {                                 \
      SKIP("no headless Vulkan host here: " << why_);    \
    }                                                    \
    ovt::render::test::pin_vulkan_icds();                \
  } while (false)

ovt::render::test::OwnedPicture grey_picture(uint32_t w, uint32_t h) {
  ovt::render::test::OwnedPicture op(w, h, 8, 1, 1);
  op.fill_plane(0, 180);
  op.fill_plane(1, 128);
  op.fill_plane(2, 128);
  op.pic.generation = 1;
  return op;
}

ViewState centred(int w, int h) {
  ViewState view;
  view.pan_x = w / 2.0;
  view.pan_y = h / 2.0;
  return view;
}

}  // namespace

TEST_CASE("render_test_vulkan_surface: init() on the host's surface renders on a device of its instance",
          "[fast][render][vulkan]") {
  ovt::render::test::install_crash_backtrace();
  SurfaceHost host;
  OVT_HOST_OR_SKIP(host, false);
  {
    auto surface = VideoSurface::create("render-test");
    const bool ok = surface->init(host.target(Encoding::Pq10, true));
    const std::string err = surface->last_error();
    if (!ok && err.find(": pl_gpu: ") != std::string::npos) {
      SKIP("no Vulkan device for the headless surface: " << err);
    }
    REQUIRE(ok);
    // Mesa's headless WSI offers sRGB pairs only (MoltenVK's offers every pair).
    if (surface->active_encoding() == Encoding::Srgb8) {
      CHECK(err == "RND-0040 no HDR surface format; falling back to Srgb8");
    } else {
      CHECK(surface->active_encoding() == Encoding::Pq10);
    }
    auto op = grey_picture(32, 16);
    surface->set_frame(op.pic);
    surface->render(centred(32, 16));
    CHECK(surface->resize(48, 24));
    surface->render(centred(48, 24));
    CHECK(std::string(surface->last_error()).rfind("RND-0002", 0) == std::string::npos);
  }
  // The VideoSurface is gone and did not destroy the host's VkSurfaceKHR: ~SurfaceHost destroys it exactly once.
}

TEST_CASE("render_test_vulkan_surface: an SDR display gets Srgb8 without RND-0040", "[fast][render][vulkan]") {
  ovt::render::test::install_crash_backtrace();
  SurfaceHost host;
  OVT_HOST_OR_SKIP(host, false);
  auto surface = VideoSurface::create("render-test");
  if (!surface->init(host.target(Encoding::Pq10, false))) {
    SKIP("no Vulkan device for the headless surface: " << surface->last_error());
  }
  CHECK(surface->active_encoding() == Encoding::Srgb8);
  CHECK(std::string(surface->last_error()).empty());
}

TEST_CASE("render_test_vulkan_surface: retarget() refuses a surface of another instance", "[fast][render][vulkan]") {
  SurfaceHost host;
  OVT_HOST_OR_SKIP(host, false);
  auto surface = ovt::render::test::surface_or_skip(32, 16);  // its own instance
  surface->retarget(host.target(Encoding::Pq10, true));
  const std::string err = surface->last_error();
  CHECK(err.rfind("RND-0002 renderer init failed: retarget: ", 0) == 0);
  CHECK(err.find("belongs to another VkInstance") != std::string::npos);
  // Still EMBEDDED and usable.
  surface->render(ViewState{});
  ovt::render::detail::OutputPixels px;
  CHECK(ovt::render::detail::download_output(*surface, px));
}

TEST_CASE("render_test_vulkan_surface: the host's shared device presents and keeps the picture (§10.2.7)",
          "[fast][render][vulkan]") {
  ovt::render::test::install_crash_backtrace();
  SurfaceHost host;
  OVT_HOST_OR_SKIP(host, true);
  constexpr int kW = 32;
  constexpr int kH = 16;
  VulkanDeviceInfo info = host.info();
  DisplayTarget embedded;
  embedded.width = kW;
  embedded.height = kH;
  embedded.interop = DisplayTarget::Interop::VulkanSharedDevice;
  embedded.interop_device = &info;
  auto surface = VideoSurface::create("render-test");
  if (!surface->init(embedded)) {
    SKIP("the test host's device is not importable here: " << surface->last_error());
  }
  auto op = grey_picture(kW, kH);
  surface->set_frame(op.pic);
  surface->render(centred(kW, kH));
  ovt::render::detail::OutputPixels before;
  REQUIRE(ovt::render::detail::download_output(*surface, before));

  surface->retarget(host.target(Encoding::Pq10, true));
  const std::string err = surface->last_error();
  INFO(err);
  CHECK(err.rfind("RND-0002", 0) == std::string::npos);
  CHECK((surface->active_encoding() == Encoding::Pq10 || surface->active_encoding() == Encoding::Srgb8));
  surface->render(centred(kW, kH));
  CHECK(std::string(surface->last_error()).rfind("RND-0002", 0) == std::string::npos);

  surface->retarget(embedded);
  REQUIRE(std::string(surface->last_error()).empty());
  surface->render(centred(kW, kH));
  ovt::render::detail::OutputPixels after;
  REQUIRE(ovt::render::detail::download_output(*surface, after));
  CHECK(after.bytes == before.bytes);  // slot A survived both retargets without a new set_frame()
}
