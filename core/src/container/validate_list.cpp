// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_validate and ovt_container_validate_ex (chapter 12 §12.3.7, WI-1.224g, WI-1.224h): the chapter 08
// validation rules of the container's format at a §8.5 level, returned as one DiagnosticList (§8.5 finding cap, #1485):
// the formats with rules are ISOBMFF (HEIF included), the raw OBU stream and MPEG-TS; every list holds at most
// kMaxListFindings entries and ends with CNT-0112 when findings were dropped. Cancellable through an ovt_Job (#1719).

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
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
#include "jobs/job_internal.hpp"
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

// Quick (WI-1.224h): the §8.5 group 0 and 1 codes (CNT-0xxx, CNT-1xxx) only. The reader's open-time findings of the
// other groups (a sample-table or fragment decoder's) belong to the rules that Quick does not run.
bool in_level(std::string_view code, ValidationLevel level) {
  constexpr std::string_view kPrefix = "CNT-";
  if (level != ValidationLevel::Quick) {
    return true;
  }
  return code.size() > kPrefix.size() && code.starts_with(kPrefix) &&
         (code[kPrefix.size()] == '0' || code[kPrefix.size()] == '1');
}

// Every diagnostic of the box tree except CNT-0007 ("not yet expanded"), each naming its box as `ovt probe` did before
// this list existed: "<message> (<fourcc> @<offset>)". A diagnostic without a span takes its box's offset.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth in the reader
void add_node(const fb::BoxNode& n, ValidationLevel level, ListBuilder& out) {
  const uint64_t offset = n.file_span() != nullptr ? n.file_span()->offset() : 0;
  if (n.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *n.diagnostics()) {
      if (d == nullptr || text(d->code()) == "CNT-0007" || !in_level(text(d->code()), level)) {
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
        add_node(*c, level, out);
      }
    }
  }
}

// The open-time diagnostics of the reader (and the rules' findings, for a tree from rules_tree()): the tree's
// root-level list and every node's list, those of `level` only.
void add_tree(const std::vector<uint8_t>& tree, ValidationLevel level, ListBuilder& out) {
  if (tree.empty()) {
    return;
  }
  const auto* t = flatbuffers::GetRoot<fb::ContainerTree>(tree.data());
  if (t->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *t->diagnostics()) {
      if (d != nullptr && in_level(text(d->code()), level)) {
        out.add(copy_of(*d, std::string(text(d->message()))));
      }
    }
  }
  if (t->root() != nullptr) {
    for (const fb::BoxNode* n : *t->root()) {
      if (n != nullptr) {
        add_node(*n, level, out);
      }
    }
  }
}

// The §8.6.4 walk of a raw OBU stream in the framing the detection chose (CNT-OBU-0001 on a later OBU, -0003, -0004).
// Polls `cancel` after each OBU and reports the walked bytes over the file size, at most once per kProgressStep.
void add_obu_walk(const io::RandomAccessFile& file, jobs::Cancel& cancel, const jobs::Pool::ProgressSink& sink,
                  ListBuilder& out) {
  constexpr uint64_t kProgressStep = uint64_t{1} << 20;
  constexpr uint64_t kDetectWindow = uint64_t{64} * 1024;
  const auto head = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), kDetectWindow)));
  const ObuDetectResult detected = obu_detect(head.bytes, file.size());
  if (detected.framing == ObuFraming::NotAv1) {
    return;
  }
  const FindingSink findings = [&out](const Finding& f) {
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
  uint64_t reported = 0;
  sink(jobs::Progress{0, file.size(), "validate"});
  ObuVisitor visitor;
  visitor.on_obu = [&](const ObuNode& n) {
    cancel.throw_if_requested();
    const uint64_t end = n.file_span.end();
    if (end >= reported + kProgressStep) {
      reported = end;
      sink(jobs::Progress{std::min(end, file.size()), file.size(), "validate"});
    }
  };
  static_cast<void>(obu_walk(file, detected.framing, visitor, findings));
  sink(jobs::Progress{file.size(), file.size(), "validate"});
}

}  // namespace

ovt::Result<std::vector<fb::DiagnosticT>> validate_list(ovt_Container& c, ValidationLevel level, jobs::Cancel& cancel,
                                                        const jobs::Pool::ProgressSink& sink) {
  using R = ovt::Result<std::vector<fb::DiagnosticT>>;
  if (!c.reader || c.file == nullptr || c.file->file == nullptr) {
    return R::error(OVT_E_UNSUPPORTED, "validate: the container has no reader");
  }
  ListBuilder out;
  switch (c.format) {
    case Format::Isobmff: {
      // The whole tree first (every deferred moof, one cancel check per box), then the rules at `level` over a copy of
      // it (§8.5, WI-1.224, WI-1.224h): the handle's tree keeps no finding, so every call lists only its own level.
      if (const ovt_status st = expand_all(c, cancel, sink); st != OVT_OK) {
        return R::error(st, "validate: expanding the tree failed");
      }
      const std::lock_guard lock(c.bytes.tree_mutex());
      const std::optional<std::vector<uint8_t>> checked = c.reader->rules_tree(level, cancel, sink);
      if (checked) {
        add_tree(*checked, level, out);
      } else {
        refresh_tree(c);
        add_tree(c.tree, level, out);
      }
      break;
    }
    case Format::Obu: {
      // No level-specific rows: every level lists the Standard findings.
      const std::lock_guard lock(c.bytes.tree_mutex());
      refresh_tree(c);
      add_tree(c.tree, ValidationLevel::Standard, out);  // the detection's CNT-OBU-0002 (#1484)
      add_obu_walk(*c.file->file, cancel, sink, out);
      break;
    }
    case Format::Mpegts: {
      // No rules of its own yet: the reader's open-time list at every level, so the contract is the same for every
      // format with rows.
      const std::lock_guard lock(c.bytes.tree_mutex());
      refresh_tree(c);
      add_tree(c.tree, ValidationLevel::Standard, out);
      break;
    }
    default:
      return R::error(OVT_E_UNSUPPORTED, "validate: format '" + std::string(format_name(c.format)) +
                                             "' has no chapter 08 validation rules");
  }
  return R::ok(std::move(out).finish());
}

}  // namespace ovt::container

namespace {

// The body of both entry points: clears the last error, checks the arguments and runs the list under the job
// boundary (jobs::run converts every exception, §12.3.1 rule 8).
ovt_status validate_guarded(ovt_Container* container, ovt_ValidationLevel level, ovt_Job* job,
                            ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (level != OVT_VALIDATION_QUICK && level != OVT_VALIDATION_STANDARD && level != OVT_VALIDATION_DEEP) {
    return OVT_E_INVALID_ARG;
  }
  const auto lvl = static_cast<ovt::container::ValidationLevel>(level);
  std::vector<uint8_t> bytes;
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED and std::bad_alloc to OVT_E_NOMEM; an I/O error keeps its code.
  const ovt_status st =
      ovt::jobs::run(job, "validate", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink& sink) {
        try {
          auto r = ovt::container::validate_list(*container, lvl, cancel, sink);
          if (!r.has_value()) {
            return r.status();
          }
          bytes = ovt::container::pack_diagnostic_list(r.value());
          return OVT_OK;
        } catch (const ovt::io::IoError& e) {
          return e.code;
        }
      });
  if (st != OVT_OK) {
    return st;  // *out stays {NULL, 0}: a cancelled run hands back nothing
  }
  return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_container_validate_ex(ovt_Container* container, ovt_ValidationLevel level, ovt_Job* job,
                                             ovt_Buffer* out) noexcept {
  return validate_guarded(container, level, job, out);
}

OVT_API ovt_status ovt_container_validate(ovt_Container* container, ovt_Buffer* out) noexcept {
  return validate_guarded(container, OVT_VALIDATION_STANDARD, nullptr, out);
}

}  // extern "C"
