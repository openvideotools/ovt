// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// What other API translation units need from cache_api.cpp (WI-2.152): the process default cache that
// ovt_cache_set_dir / ovt_cache_set_enabled / ovt_cache_set_max_bytes configure.

#ifndef OVT_SRC_API_CACHE_INTERNAL_HPP
#define OVT_SRC_API_CACHE_INTERNAL_HPP

#include <memory>

#include "ovt/cxx/cache/cache.hpp"

namespace ovt::api {

/// The default cache (ovt_cache_dir(), the cap of ovt_cache_set_max_bytes()), opened like ovt_cache_open(NULL, NULL).
/// nullptr when ovt_cache_set_enabled(0) is in force (`--no-cache`) or the root cannot be opened; the latter is
/// logged at warn level once per distinct failure text. Never throws.
[[nodiscard]] std::shared_ptr<ovt::cache::Cache> open_default_cache() noexcept;

}  // namespace ovt::api

#endif  // OVT_SRC_API_CACHE_INTERNAL_HPP
