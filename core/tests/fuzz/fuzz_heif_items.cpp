// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the HEIF/AVIF item index (chapter 08 §8.3.6, WI-4.213). The whole input is the file: it is walked, the
// item index is built (iloc, iinf/infe, iref, iprp/ipco/ipma, pitm, idat), the `grid` and `iovl` payload decoders run
// on the head of the input, and the file is opened through the C API so that ovt_container_items and
// ovt_container_item_bytes run for every item. Invariants, each an abort when violated: no exception escapes; the
// items buffer verifies; every extent starts inside the file or at its end; the item bytes have the length of the
// extents.

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include "container/container.hpp"
#include "container/isobmff/box_walk.h"
#include "container/isobmff/heif_items.h"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt_container_generated.h"

namespace {

namespace iso = ovt::container::isobmff;

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

void check_items(const uint8_t* data, size_t size) {
  const ovt::io::MemoryFile file(std::span<const uint8_t>(data, size));
  const auto walked = iso::walk(file);
  const iso::ItemList items = iso::build_item_index(file, walked.top_level);
  for (const auto& i : items) {
    for (const ovt::fb::ByteSpan& e : i->extents) {
      require(e.offset() <= size);  // an extent outside the file starts at its end
    }
  }
  const std::vector<uint8_t> buf = iso::serialise_items(items);
  flatbuffers::Verifier v(buf.data(), buf.size());
  require(v.VerifyBuffer<ovt::fb::ContainerRoot>(ovt::fb::ContainerRootIdentifier()));
  const std::span<const uint8_t> head(data, size < 64 ? size : 64);
  (void)iso::decode_grid(head);
  (void)iso::decode_overlay(head, size % 5);
}

void check_c_api(const uint8_t* data, size_t size) {
  ovt_File handle{std::make_unique<ovt::io::MemoryFile>(std::span<const uint8_t>(data, size))};
  ovt_Container* container = nullptr;
  if (ovt_container_open(&handle, &container) != OVT_OK) {
    return;
  }
  ovt_Buffer items{nullptr, 0};
  if (ovt_container_items(container, &items) == OVT_OK) {
    const auto* root = flatbuffers::GetRoot<ovt::fb::ContainerRoot>(items.data);
    if (root->items() != nullptr) {
      for (const ovt::fb::ItemInfo* i : *root->items()) {
        ovt_Buffer bytes{nullptr, 0};
        const ovt_status st = ovt_container_item_bytes(container, i->item_id(), &bytes);
        if (st == OVT_OK) {
          uint64_t total = 0;
          for (const ovt::fb::ByteSpan* e : *i->extents()) {
            total += e->length();
          }
          require(bytes.size == total);
        }
        delete[] bytes.data;  // NOLINT(cppcoreguidelines-owning-memory): new[] allocator of caller-owned buffers
      }
    }
  }
  delete[] items.data;  // NOLINT(cppcoreguidelines-owning-memory)
  ovt_container_close(container);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    check_items(data, size);
    check_c_api(data, size);
  } catch (...) {
    std::abort();
  }
  return 0;
}
