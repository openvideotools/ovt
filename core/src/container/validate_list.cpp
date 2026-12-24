// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_validate (chapter 12 §12.3.7, WI-1.224g): the chapter 08 validation rules of the container's format
// at the Standard level, returned as one DiagnosticList (§8.5 finding cap, #1485): the formats with rules are ISOBMFF
// (HEIF included), the raw OBU stream and MPEG-TS; every list holds at most kMaxListFindings entries and ends with
// CNT-0112 when findings were dropped.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "container/container.hpp"
#include "container/diagnostics.h"
#include "container/format.hpp"
#include "container/mpegts/ts_packets.hpp"
#include "container/obu.hpp"
#include "container/split_types.hpp"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::container {

// §8.5 (#1485): the MPEG-TS reader's open-time cap is this list's cap, so its pass-through never exceeds it.
static_assert(mpegts::kMaxDiagnostics == kMaxListFindings);

namespace {

// The findings of one list, in file order (offset, then code), capped at kMaxListFindings entries.
class ListBuilder {
 public:
  void add(fb::DiagnosticT d) {
    ++total_;
    all_.push_back(std::move(d));
  }
  // A finding the caller does not keep past the cap (the OBU walk of a hostile file can raise one per byte).
  [[nodiscard]] bool full() const noexcept { return all_.size() > kMaxListFindings; }
  void count_dropped() noexcept { ++total_; }

  std::vector<fb::DiagnosticT> finish() && {
    std::ranges::stable_sort(all_, [](const fb::DiagnosticT& a, const fb::DiagnosticT& b) {
      const uint64_t ao = a.span ? a.span->bit_offset() : 0;
      const uint64_t bo = b.span ? b.span->bit_offset() : 0;
      return ao != bo ? ao < bo : a.code < b.code;
    });
    if (total_ <= kMaxListFindings) {
      return std::move(all_);
    }
    // §8.5 cap (#1485): kMaxListFindings - 1 findings, then the CNT-0112 marker with the exact counts.
    const size_t kept = kMaxListFindings - 1;
    all_.resize(kept);
    const DiagInfo& info = diag(DiagCode::CNT_0112);
    fb::DiagnosticT marker;
    marker.severity = static_cast<fb::Severity>(info.severity);
    marker.code = std::string(info.code);
    marker.message = "diagnostics list truncated: " + std::to_string(kept) + " shown, " +
                     std::to_string(total_ - kept) + " further findings not listed";
    marker.spec_ref = std::string(info.spec_ref);
    all_.push_back(std::move(marker));
    return std::move(all_);
  }

 private:
  std::vector<fb::DiagnosticT> all_;
  uint64_t total_ = 0;
};

fb::DiagnosticT copy_of(const fb::Diagnostic& d, std::string message) {
  fb::DiagnosticT t;
  t.severity = d.severity();
  t.code = d.code() != nullptr ? d.code()->str() : std::string{};
  t.message = std::move(message);
  if (d.span() != nullptr) {
    t.span = std::make_unique<fb::BitSpan>(*d.span());
  }
  t.spec_ref = d.spec_ref() != nullptr ? d.spec_ref()->str() : std::string{};
  return t;
}

std::string_view text(const flatbuffers::String* s) {
  return s != nullptr ? s->string_view() : std::string_view{};
}

// Every diagnostic of the box tree except CNT-0007 ("not yet expanded"), each naming its box as `ovt probe` did before
// this list existed: "<message> (<fourcc> @<offset>)". A diagnostic without a span takes its box's offset.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth in the reader
void add_node(const fb::BoxNode& n, ListBuilder& out) {
  const uint64_t offset = n.file_span() != nullptr ? n.file_span()->offset() : 0;
  if (n.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *n.diagnostics()) {
      if (d == nullptr || text(d->code()) == "CNT-0007") {
        continue;
      }
      fb::DiagnosticT t = copy_of(*d, std::string(text(d->message())) + " (" + std::string(text(n.fourcc())) + " @" +
                                          std::to_string(offset) + ")");
      if (!t.span) {
        t.span = std::make_unique<fb::BitSpan>(offset * 8U, 0U);
      }
      out.add(std::move(t));
    }
  }
  if (n.children() != nullptr) {
    for (const fb::BoxNode* c : *n.children()) {
      if (c != nullptr) {
        add_node(*c, out);
      }
    }
  }
}

// The open-time diagnostics of the reader: the tree's root-level list and every node's list.
void add_tree(const std::vector<uint8_t>& tree, ListBuilder& out) {
  if (tree.empty()) {
    return;
  }
  const auto* t = flatbuffers::GetRoot<fb::ContainerTree>(tree.data());
  if (t->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *t->diagnostics()) {
      if (d != nullptr) {
        out.add(copy_of(*d, std::string(text(d->message()))));
      }
    }
  }
  if (t->root() != nullptr) {
    for (const fb::BoxNode* n : *t->root()) {
      if (n != nullptr) {
        add_node(*n, out);
      }
    }
  }
}

// The §8.6.4 walk of a raw OBU stream in the framing the detection chose (CNT-OBU-0001 on a later OBU, -0003, -0004).
void add_obu_walk(const io::RandomAccessFile& file, ListBuilder& out) {
  constexpr uint64_t kDetectWindow = uint64_t{64} * 1024;
  const auto head = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), kDetectWindow)));
  const ObuDetectResult detected = obu_detect(head.bytes, file.size());
  if (detected.framing == ObuFraming::NotAv1) {
    return;
  }
  const FindingSink sink = [&out](const Finding& f) {
    if (out.full()) {
      out.count_dropped();
      return;
    }
    const DiagInfo& info = diag(f.code);
    fb::DiagnosticT t;
    t.severity = static_cast<fb::Severity>(info.severity);
    t.code = std::string(info.code);
    t.message = f.message;
    t.span = std::make_unique<fb::BitSpan>(f.file_offset * 8U, 0U);
    t.spec_ref = std::string(info.spec_ref);
    out.add(std::move(t));
  };
  static_cast<void>(obu_walk(file, detected.framing, ObuVisitor{}, sink));
}

}  // namespace

ovt::Result<std::vector<fb::DiagnosticT>> validate_list(ovt_Container& c) {
  using R = ovt::Result<std::vector<fb::DiagnosticT>>;
  if (!c.reader || c.file == nullptr || c.file->file == nullptr) {
    return R::error(OVT_E_UNSUPPORTED, "validate: the container has no reader");
  }
  ListBuilder out;
  switch (c.format) {
    case Format::Isobmff: {
      // The whole tree first (every deferred moof), then the driver at Standard over it (§8.5, WI-1.224).
      jobs::Cancel never;
      if (const ovt_status st = expand_all(c, never, [](const jobs::Progress&) {}); st != OVT_OK) {
        return R::error(st, "validate: expanding the tree failed");
      }
      const std::lock_guard lock(c.bytes.tree_mutex());
      if (c.reader->run_rules()) {
        c.tree_stale = true;
      }
      refresh_tree(c);
      add_tree(c.tree, out);
      break;
    }
    case Format::Obu: {
      const std::lock_guard lock(c.bytes.tree_mutex());
      refresh_tree(c);
      add_tree(c.tree, out);  // the detection's CNT-OBU-0002 (#1484)
      add_obu_walk(*c.file->file, out);
      break;
    }
    case Format::Mpegts: {
      // No rules of its own yet: the reader's open-time list, so the contract is the same for every format with rows.
      const std::lock_guard lock(c.bytes.tree_mutex());
      refresh_tree(c);
      add_tree(c.tree, out);
      break;
    }
    default:
      return R::error(OVT_E_UNSUPPORTED, "validate: format '" + std::string(format_name(c.format)) +
                                             "' has no chapter 08 validation rules");
  }
  return R::ok(std::move(out).finish());
}

}  // namespace ovt::container

extern "C" {

OVT_API ovt_status ovt_container_validate(ovt_Container* container, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  try {
    auto r = ovt::container::validate_list(*container);
    if (!r.has_value()) {
      return r.status();
    }
    const std::vector<uint8_t> bytes = ovt::container::pack_diagnostic_list(r.value());
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

}  // extern "C"
