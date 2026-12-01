// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Probe of the libplacebo third-party build (WI-0.015, chapter 13 §13.3): tp::placebo links and a log context works.

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

#include <libplacebo/config.h>
#include <libplacebo/log.h>
#include <libplacebo/vulkan.h>

TEST_CASE("libplacebo creates and destroys a log context", "[fast][third_party]") {
  struct pl_log_params params = {};
  params.log_level = PL_LOG_NONE;
  pl_log log = pl_log_create(PL_API_VER, &params);
  REQUIRE(log != nullptr);
  pl_log_destroy(&log);
  CHECK(log == nullptr);
  CHECK(PL_API_VER > 0);
}

// WI-0.015 acceptance test 3: pl_vulkan_create finds a device (MoltenVK on macOS, lavapipe on Linux CI) and compiles
// its SPIR-V pipeline with the linked glslang. Hosts without a Vulkan device skip the case.
TEST_CASE("libplacebo creates a Vulkan device", "[fast][third_party][vulkan]") {
  struct pl_log_params params = {};
  params.log_level = PL_LOG_WARN;
  pl_log log = pl_log_create(PL_API_VER, &params);
  REQUIRE(log != nullptr);

  // libplacebo rejects software rasterizers (lavapipe) unless allow_software is set, so the defaults find no device
  // on a GPU-less Linux CI host even though the ICD is registered.
  struct pl_vulkan_params vk_params = pl_vulkan_default_params;
  vk_params.allow_software = true;
  pl_vulkan vk = pl_vulkan_create(log, &vk_params);
  if (vk == nullptr) {
    pl_log_destroy(&log);
    // CI (tools/linux/check_runtime_deps.sh, setup-ovt) installs lavapipe and sets this: no device is then a failure.
    if (std::getenv("OVT_REQUIRE_VULKAN") != nullptr) {  // NOLINT(concurrency-mt-unsafe): test setup
      FAIL("OVT_REQUIRE_VULKAN is set but libplacebo found no Vulkan device");
    }
    SKIP("no Vulkan device available on this host");
  }
  CHECK(vk->gpu != nullptr);
  CHECK(vk->instance != nullptr);
  pl_vulkan_destroy(&vk);
  CHECK(vk == nullptr);
  pl_log_destroy(&log);
}
