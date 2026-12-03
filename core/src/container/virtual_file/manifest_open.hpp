// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_open_manifest (chapter 12 §12.3.7, chapter 08 §8.6.7, WI-4.210): fetch and parse a DASH MPD or HLS
// playlist, select one Representation / variant, and open its segments as one VirtualFile behind an ovt_Container.
// SPEC-ASSUMPTION(#629): `variant_selector` is NULL/empty (first video Representation; HLS: the highest-bandwidth
// non-I-frame variant), a Representation id (DASH), or a zero-based decimal index into the Representations
// (DASH, across all periods in document order) or the non-I-frame variants (HLS master).

#ifndef OVT_CONTAINER_VIRTUAL_FILE_MANIFEST_OPEN_HPP
#define OVT_CONTAINER_VIRTUAL_FILE_MANIFEST_OPEN_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "container/virtual_file/fetcher.hpp"
#include "container/virtual_file/segment_cache.hpp"
#include "container/virtual_file/virtual_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"

namespace ovt::container::vfile {

struct OpenOptions {
  std::shared_ptr<Fetcher> fetcher;
  std::shared_ptr<SegmentCache> cache;
};

// The sidx box at the start of `bytes` as a SidxIndex; nullopt when it is absent or malformed.
[[nodiscard]] std::optional<mpd::SidxIndex> parse_sidx(std::span<const uint8_t> bytes);

// `tree` (a ContainerTree FlatBuffer) with " [seg N]" appended to the description of every top-level node, N being the
// segment_index of the segment the node's first byte is in. An empty `tree` is returned as is.
[[nodiscard]] std::vector<uint8_t> annotate_segments(std::span<const uint8_t> tree, const VirtualFile& segments);

// The testable core of the C entry point.
[[nodiscard]] ovt_status open_manifest_with(std::string_view url_or_path, const char* variant_selector,
                                            const OpenOptions& options, ovt_Container** out);

// The default environment of the C entry point: the process fetcher (local files, libcurl, OVT_OFFLINE) and the
// segment cache under `<ovt_cache_dir()>/segments`.
[[nodiscard]] ovt_status open_manifest_default(const char* url_or_path, const char* variant_selector,
                                               ovt_Container** out);

}  // namespace ovt::container::vfile

#endif  // OVT_CONTAINER_VIRTUAL_FILE_MANIFEST_OPEN_HPP
