// SPDX-FileCopyrightText: 2027 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "platform/gl_uniforms.h"

#include <libplacebo/dispatch.h>

#include <atomic>
#include <cstdlib>
#include <cstring>

#if defined(__ANDROID__)
#include <sys/system_properties.h>

#include <array>
#endif

namespace ovt::render::detail {

namespace {

// -1: no override; 0: push every uniform; 1: keep the skip.
std::atomic<int> g_keep_for_test{-1};

}  // namespace

bool gl_uniform_cache_kept() {
  const int forced = g_keep_for_test.load(std::memory_order_relaxed);
  if (forced >= 0) {
    return forced == 1;
  }
#if defined(__ANDROID__)
  std::array<char, PROP_VALUE_MAX> value{};
  return __system_property_get("debug.ovt.gl_uniform_cache", value.data()) > 0 && std::strcmp(value.data(), "1") == 0;
#else
  const char* value = std::getenv("OVT_RENDER_GL_UNIFORM_CACHE");  // NOLINT(concurrency-mt-unsafe): read per window
  return value != nullptr && std::strcmp(value, "1") == 0;
#endif
}

void apply_gl_uniform_policy() {
  pl_dispatch_ovt_always_update_vars(!gl_uniform_cache_kept());
}

void keep_gl_uniform_cache_for_test(bool keep) {
  g_keep_for_test.store(keep ? 1 : 0, std::memory_order_relaxed);
  apply_gl_uniform_policy();
}

void clear_gl_uniform_cache_for_test() {
  g_keep_for_test.store(-1, std::memory_order_relaxed);
  apply_gl_uniform_policy();
}

}  // namespace ovt::render::detail
