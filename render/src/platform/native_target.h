// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// NATIVE display targets (chapter 10 §10.4.1, §10.4.2; WI-1.406, WI-4.450): the platform seam that turns a
// DisplayTarget into a VkSurfaceKHR, and the portable rules of the output encoding. Internal to libovt-render.

#ifndef OVT_RENDER_SRC_PLATFORM_NATIVE_TARGET_H
#define OVT_RENDER_SRC_PLATFORM_NATIVE_TARGET_H

#include <memory>
#include <string>
#include <vector>

#include <libplacebo/colorspace.h>
#include <vulkan/vulkan.h>

#include "ovt/render/render_api.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

// The window-system side of one NATIVE target (macOS: the host's CAMetalLayer). Lives on the render thread with the
// VideoSurface; implementations hop to the main thread themselves where the platform requires it.
class NativeOutput {
 public:
  NativeOutput() = default;
  NativeOutput(const NativeOutput&) = delete;
  NativeOutput& operator=(const NativeOutput&) = delete;
  NativeOutput(NativeOutput&&) = delete;
  NativeOutput& operator=(NativeOutput&&) = delete;
  virtual ~NativeOutput() = default;

  // Creates the VkSurfaceKHR on `instance` (returns VK_NULL_HANDLE and sets `error` on failure). Called once.
  virtual VkSurfaceKHR create_surface(VkInstance instance, PFN_vkGetInstanceProcAddr gipa, std::string& error) = 0;
  // Applies the properties of `encoding` that must be in place before the first present of a swapchain (§10.4.1:
  // EDR flag, pixel format, colour space, EDR metadata) and the drawable size in device pixels.
  virtual void configure(DisplayTarget::OutputEncoding encoding, int width, int height) = 0;
  // The static HDR metadata handed to the swapchain with its colour space hint (§10.3.6; swapchain_hint() below:
  // empty unless the encoding is Pq10 or Hlg10). Called after every hint, on init and when the source changes;
  // macOS keeps it for CAEDRMetadata.hdr10 of the "System PQ pass-through" mode (§10.4.1).
  virtual void set_content_metadata(const struct pl_hdr_metadata& hdr) = 0;
  // The display's current EDR headroom from the platform's latest poll (§10.4.1), or 0 when it reports none.
  [[nodiscard]] virtual float polled_headroom() const = 0;
  // Whether the surface create_surface() returned is the surface's to destroy. A Kind::VulkanSurface target hands in
  // a VkSurfaceKHR the host created and destroys itself (QVulkanInstance::surfaceForWindow, §10.4.2).
  [[nodiscard]] virtual bool owns_surface() const { return true; }
  // The size MoltenVK compares the swapchain with (macOS: the layer's bounds x contentsScale, in device pixels), or
  // false when the platform reports none. When it differs from the configured size the next acquire or present is
  // VK_SUBOPTIMAL_KHR and libplacebo recreates the swapchain inside pl_swapchain_start_frame() (#1560).
  [[nodiscard]] virtual bool natural_extent(int& width, int& height) const {
    (void)width;
    (void)height;
    return false;
  }
};

// How libovt-render reaches the platform's native targets. `create` is null on platforms without one (a NATIVE
// target then fails with RND-0002). The instance extensions are requested (optionally) by every VideoSurface, so an
// OffscreenTexture surface can later retarget() to NATIVE on the same VkInstance.
struct NativeProvider {
  std::vector<const char*> instance_extensions;
  std::unique_ptr<NativeOutput> (*create)(const DisplayTarget& target, std::string& error) = nullptr;
};

// This platform's provider (macOS: CAMetalLayer targets of Kind::MetalLayer, macos_metal.mm), or the one a test set.
const NativeProvider& native_provider();

// DisplayTarget{Kind::VulkanSurface, native = VkSurfaceKHR, native2 = VkInstance} (§10.2.2: "Any"; the Linux host of
// §10.4.2, WI-4.450, linux_vulkan_surface.cpp): the host created the surface on its own instance, so the surface's
// Vulkan device must live on that instance (create_surface() refuses any other). It is not the surface's to destroy,
// has no platform layer to configure and polls no headroom. Returns nullptr with `error` when native or native2 is
// null. Every platform has it, independently of native_provider().
OVT_RENDER_API std::unique_ptr<NativeOutput> create_vulkan_surface_output(const DisplayTarget& target,
                                                                          std::string& error);
// The VkInstance a target's surface must be created on, or VK_NULL_HANDLE when the surface's device picks its own
// (every kind but VulkanSurface).
OVT_RENDER_API VkInstance required_instance(const DisplayTarget& target);
// DisplayTarget.native of a Kind::VulkanSurface target as the handle (a pointer or, on 32-bit ABIs, a 64-bit integer).
inline VkSurfaceKHR surface_handle(void* native) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): non-dispatchable handles may be 64-bit integers
  return reinterpret_cast<VkSurfaceKHR>(native);
}
// vkGetInstanceProcAddr of the Vulkan loader already in the process (libplacebo links it), for a host's VkInstance;
// nullptr when none is loaded.
PFN_vkGetInstanceProcAddr loader_get_instance_proc_addr();
// Test seam: replaces the platform provider for VideoSurfaces initialised afterwards (nullptr restores it). Not
// thread-safe; render tests call it before creating a surface.
OVT_RENDER_API void set_native_provider_for_tests(const NativeProvider* provider);
// Test seam (#1560): while set, every wait for pending presents appends its duration in milliseconds to `sink`
// (nullptr stops it). Not thread-safe, like the provider seam.
OVT_RENDER_API void set_present_wait_log_for_tests(std::vector<double>* sink);
std::vector<double>* present_wait_log();

// The output a NATIVE target gets on a surface that offers `formats` (chapter 10 §10.4.1, §10.4.2, RND-0040).
struct NativeChoice {
  DisplayTarget::OutputEncoding encoding = DisplayTarget::OutputEncoding::Srgb8;
  // Handed to pl_swapchain_colorspace_hint() so libplacebo picks the surface format pair of `encoding`.
  struct pl_color_space hint = {};
  // True when an HDR encoding was requested on an HDR-capable display but the surface lacks its format pair:
  // last_error() reports "RND-0040 no HDR surface format; falling back to Srgb8".
  bool no_hdr_format = false;
  // The offered pairs of `encoding`, the only ones libplacebo then sees (set_surface_format_filter()); empty = no
  // filter.
  std::vector<VkSurfaceFormatKHR> pairs;
};

// Rules: Srgb8 requested, or the display is not HDR capable (DisplayTarget.hdr_capable from display_probe(),
// §10.4.5) -> Srgb8. Otherwise the requested encoding when the surface offers a pair libplacebo can drive for it,
// else Srgb8 with no_hdr_format. A Kind::VulkanSurface target (the Linux path of §10.4.2: "HDR is available iff the
// list contains" the PQ pair, preferred, "or" the extended-range linear pair) first tries the other of Pq10 and
// ScRgbLinear16F before it falls back to Srgb8.
//
// SPEC-ASSUMPTION(#470): ScRgbLinear16F uses {R16G16B16A16_SFLOAT, BT2020_LINEAR_EXT}: libplacebo 7.349's swapchain
// refuses EXTENDED_SRGB_LINEAR_EXT; MoltenVK maps BT2020_LINEAR_EXT to kCGColorSpaceExtendedLinearITUR_2020, the same
// extended-range linear EDR encoding (1.0 = SDR white) with BT.2020 primaries.
OVT_RENDER_API NativeChoice choose_native_encoding(const DisplayTarget& target,
                                                   const std::vector<VkSurfaceFormatKHR>& formats);

// The target colour space a NATIVE swapchain renders to: target_color() of §10.3.2 with the primaries of the chosen
// pair (BT.2020 for the ScRgbLinear16F pair above).
OVT_RENDER_API struct pl_color_space native_target_color(const DisplayTarget& target,
                                                         DisplayTarget::OutputEncoding encoding);

// §10.3.6 (WI-1.411): the pl_swapchain_colorspace_hint() of a NATIVE swapchain. `base` is the hint of the chosen
// encoding (NativeChoice::hint: primaries and transfer of its pair). For Pq10 and Hlg10 its hdr block becomes the
// content's static metadata from `content` (the uploaded picture's pl_color_space.hdr: MDCV primaries, white point
// and min/max luminance, MaxCLL, MaxFALL); dynamic HDR10+ fields are not copied (a swapchain carries static metadata
// only). For Srgb8 and ScRgbLinear16F (libplacebo tone-maps to the display itself) the hdr block stays empty.
OVT_RENDER_API struct pl_color_space swapchain_hint(const struct pl_color_space& base,
                                                    DisplayTarget::OutputEncoding encoding,
                                                    const struct pl_hdr_metadata& content);

// The hint is advisory: a description of how the swapchain's colour space after the next pl_swapchain_start_frame()
// differs from `hinted` in primaries or transfer, or "" when it does not. A field the swapchain reports as unknown
// does not differ (an SRGB_NONLINEAR swapchain reports BT.709 with an unknown SDR transfer).
OVT_RENDER_API std::string hint_mismatch(const struct pl_color_space& hinted, const struct pl_color_space& actual);

// The mastering luminance range of CAEDRMetadata.hdr10 (§10.4.1) for the hinted metadata: the MDCV range when the
// content signals one (max_luma > 0), else 0.005 to 1000 nits, the HDR10 mastering range assumed without MDCV.
struct Hdr10Range {
  float min_nits = 0.005F;
  float max_nits = 1000.0F;
};
OVT_RENDER_API Hdr10Range edr_hdr10_range(const struct pl_hdr_metadata& hdr);

// §10.4.1: a polled headroom differing from the current one by more than 5 % triggers retarget().
OVT_RENDER_API bool headroom_changed(float current, float polled);

// §10.4.1 layer properties per encoding, as portable names (macos_metal.mm maps them to Metal / Core Graphics).
struct MetalLayerConfig {
  enum class PixelFormat : uint8_t { BGRA8Unorm, RGBA16Float, BGR10A2Unorm } pixel_format = PixelFormat::BGRA8Unorm;
  enum class ColorSpace : uint8_t { SRGB, ExtendedLinearITUR_2020, ITUR_2100_PQ, ITUR_2100_HLG };
  ColorSpace color_space = ColorSpace::SRGB;
  enum class EdrMetadata : uint8_t { None, HDR10, HLG } edr_metadata = EdrMetadata::None;
  bool wants_edr = false;
};
OVT_RENDER_API MetalLayerConfig metal_layer_config(DisplayTarget::OutputEncoding encoding);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_NATIVE_TARGET_H
