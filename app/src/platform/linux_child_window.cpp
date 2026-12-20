// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Linux NATIVE host (chapter 10 §10.4.2, chapter 11 §11.2.1; WI-4.450b). The child QWindow of NativeSurfaceHost
// is a VulkanSurface window on the Picture panel's QVulkanInstance; Qt Wayland makes it a desynchronised
// wl_subsurface, so it follows the panel without protocol work here. Its VkSurfaceKHR
// (QVulkanInstance::surfaceForWindow, owned by Qt) and that instance are the
// DisplayTarget{Kind::VulkanSurface, native = VkSurfaceKHR, native2 = VkInstance} of
// render/src/platform/linux_vulkan_surface.cpp. Because the window shares the instance of Qt Quick's own Vulkan
// device, the PictureHost presents from the device it already shares with libplacebo (VulkanSharedDevice,
// SPEC-ASSUMPTION(#1129)).
//
// Mesa's WSI tags the subsurface with wp_color_management_surface_v1 when the swapchain uses an HDR colour space;
// nothing here creates a colour-management object for it (§10.4.2).

#include "platform/linux_child_window.h"

// Built only on desktop Linux (app/CMakeLists.txt); the guard keeps other platforms' tooling (clang-tidy on the
// macOS compilation database) from reading Qt's Vulkan headers, as platform_android.cpp does for Android.
#if defined(__linux__) && !defined(__ANDROID__)

#include <QByteArray>
#include <QByteArrayList>
#include <QGuiApplication>
#include <QLatin1String>
#include <QList>
#include <QString>
#include <QSurface>
#include <QVulkanInstance>
#include <QWindow>

#include <array>
#include <cstddef>
#include <memory>

#include "native_surface_host.h"

namespace ovt::app {

namespace {

// render::DisplayTarget::Kind::VulkanSurface (chapter 10 §10.2.2); the app module does not include the render headers
// here, and NativeSurfaceHost passes the value through.
constexpr int kKindVulkanSurface = 4;

// The instance extensions §10.4.2 asks for beyond Qt's own (VK_KHR_surface and VK_KHR_wayland_surface), and the
// device extension that carries the static HDR metadata of the swapchain hint (§10.3.6).
constexpr std::array<const char*, 2> kInstanceExtensions = {"VK_EXT_swapchain_colorspace",
                                                            "VK_KHR_get_surface_capabilities2"};
constexpr std::array<const char*, 1> kDeviceExtensions = {"VK_EXT_hdr_metadata"};

// Appends `names` to the ';'-separated list in the environment variable `var`, skipping names already there.
template <std::size_t N>
void append_env_list(const char* var, const std::array<const char*, N>& names) {
  QByteArray value = qgetenv(var);
  QList<QByteArray> have = value.split(';');
  for (const char* name : names) {
    if (!have.contains(QByteArray(name))) {
      if (!value.isEmpty()) {
        value += ';';
      }
      value += name;
      have.append(QByteArray(name));
    }
  }
  qputenv(var, value);
}

class LinuxVulkanBackend final : public NativeWindowBackend {
 public:
  [[nodiscard]] QSurface::SurfaceType surface_type() const override { return QSurface::VulkanSurface; }
  [[nodiscard]] int target_kind() const override { return kKindVulkanSurface; }

  void prepare(QWindow& child, QWindow& parent) override {
    // The surface must live on the instance of the device that presents (Qt Quick's, shared with libplacebo).
    child.setVulkanInstance(parent.vulkanInstance());
  }

  [[nodiscard]] void* native_handle(QWindow& window, QString& error) override {
    const QString platform = QGuiApplication::platformName();
    if (platform != QLatin1String("wayland") && !platform.startsWith(QLatin1String("wayland-"))) {
      // §10.4.2: X11 / Xwayland -> SDR. display_probe() reports the same ("X11 session").
      error = platform == QLatin1String("xcb")
                  ? QStringLiteral("X11 session")
                  : QStringLiteral("HDR output needs a Wayland session (running on \"%1\")").arg(platform);
      return nullptr;
    }
    QVulkanInstance* instance = window.vulkanInstance();
    if (instance == nullptr || !instance->isValid()) {
      error = QStringLiteral("HDR output on Linux needs the Vulkan scene graph backend (OVT_RHI=vulkan)");
      return nullptr;
    }
    VkSurfaceKHR surface = QVulkanInstance::surfaceForWindow(&window);
    if (surface == VK_NULL_HANDLE) {
      error = QStringLiteral("Qt gave no VkSurfaceKHR for the HDR window");
      return nullptr;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): non-dispatchable handles may be 64-bit integers
    return reinterpret_cast<void*>(surface);
  }

  [[nodiscard]] void* native_handle2(QWindow& window) override {
    QVulkanInstance* instance = window.vulkanInstance();
    return instance != nullptr ? static_cast<void*>(instance->vkInstance()) : nullptr;
  }
};

}  // namespace

std::unique_ptr<NativeWindowBackend> make_platform_native_backend() {
  return std::make_unique<LinuxVulkanBackend>();
}

void request_linux_hdr_vulkan_extensions() {
  // Qt creates Qt Quick's QVulkanInstance and VkDevice itself; QVulkanInstance::create() adds the instance extensions
  // of QT_VULKAN_INSTANCE_EXTENSIONS that the implementation offers, and Qt RHI the supported device extensions of
  // QT_VULKAN_DEVICE_EXTENSIONS. SPEC-ASSUMPTION(#1129): this is the "QVulkanInstance created by the app with
  // extensions" of §10.4.2 for Qt 6.8, whose QQuickWindow creates its own instance unless one is set before the
  // window exists.
  append_env_list("QT_VULKAN_INSTANCE_EXTENSIONS", kInstanceExtensions);
  append_env_list("QT_VULKAN_DEVICE_EXTENSIONS", kDeviceExtensions);
}

bool with_linux_probe_surface(const std::function<void(void* surface, void* instance)>& fn, QString& error) {
  // §10.4.5 step 3 before any HDR window exists: a hidden 1x1 VulkanSurface window on a probe instance with the
  // §10.4.2 extensions. Wayland gives the window its wl_surface at create(), so it never has to be shown.
  QVulkanInstance instance;
  QByteArrayList extensions;
  for (const char* name : kInstanceExtensions) {
    extensions.append(QByteArray(name));
  }
  instance.setExtensions(extensions);  // unsupported ones are dropped by create()
  if (!instance.create()) {
    error = QStringLiteral("no Vulkan instance for the display probe");
    return false;
  }
  QWindow window;
  window.setSurfaceType(QSurface::VulkanSurface);
  window.setVulkanInstance(&instance);
  window.resize(1, 1);
  window.create();
  VkSurfaceKHR surface = QVulkanInstance::surfaceForWindow(&window);
  if (surface == VK_NULL_HANDLE) {
    error = QStringLiteral("Qt gave no VkSurfaceKHR for the probe window");
    return false;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): non-dispatchable handles may be 64-bit integers
  fn(reinterpret_cast<void*>(surface), static_cast<void*>(instance.vkInstance()));
  return true;
}

}  // namespace ovt::app

#endif  // defined(__linux__) && !defined(__ANDROID__)
