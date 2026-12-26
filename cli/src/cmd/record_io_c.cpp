// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The RecordIo of `ovt cache import` on top of the C API: ovt_json_to_fb (ovt/syntax.h) and ovt_validate_*
// (ovt/validate.h), chapter 12 §12.3.8 (WI-1.509b, #673).

#include "cmd/record_io_c.h"

#include <flatbuffers/flatbuffers.h>

#include <memory>

#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt/syntax.h"
#include "ovt/validate.h"
#include "ovt_model_generated.h"

namespace ovt::cli::cmd {

namespace {

struct BufferGuard {
  ovt_Buffer b{};
  BufferGuard() = default;
  BufferGuard(const BufferGuard&) = delete;
  BufferGuard& operator=(const BufferGuard&) = delete;
  ~BufferGuard() { ovt_buffer_free(&b); }
};

std::string severity_name(ovt::fb::Severity s) {
  return ovt::fb::EnumNameSeverity(s);
}

// ovt_json_to_fb writes the identifier only for a schema root; the cache wants "OVTI" on a StreamIndex.
std::vector<std::uint8_t> with_index_identifier(std::span<const std::uint8_t> plain) {
  flatbuffers::Verifier v(plain.data(), plain.size(), ovt::model::verifier_options(plain.size()));
  if (!v.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
    return {};
  }
  const std::unique_ptr<ovt::fb::StreamIndexT> t(flatbuffers::GetRoot<ovt::fb::StreamIndex>(plain.data())->UnPack());
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, t.get()), "OVTI");
  const std::span<const std::uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

ovt_status json_to_fb(std::string_view json, RecordKind kind, std::vector<std::uint8_t>& fb, std::string& error) {
  BufferGuard out;
  const std::string text(json);
  const ovt_status st = ovt_json_to_fb(text.c_str(), std::string(root_type_name(kind)).c_str(), &out.b);
  if (st != OVT_OK) {
    error =
        std::string("the JSON is not a valid ") + (kind == RecordKind::FrameAnalysis ? "FrameAnalysis" : "StreamIndex");
    return st;
  }
  const std::span<const std::uint8_t> bytes(out.b.data, out.b.size);
  if (kind == RecordKind::FrameAnalysis) {
    fb.assign(bytes.begin(), bytes.end());
    return OVT_OK;
  }
  fb = with_index_identifier(bytes);
  if (fb.empty()) {
    error = "the StreamIndex does not verify";
    return OVT_E_CORRUPT;
  }
  return OVT_OK;
}

ovt_status validate(RecordKind kind, std::span<const std::uint8_t> fb, const std::uint8_t* expected_hash,
                    std::vector<Diagnostic>& out) {
  BufferGuard list;
  const ovt_status st = kind == RecordKind::FrameAnalysis
                            ? ovt_validate_frame_analysis(fb.data(), fb.size(), expected_hash, -1, &list.b)
                            : ovt_validate_stream_index(fb.data(), fb.size(), &list.b);
  if (st != OVT_OK) {
    return st;
  }
  const auto* diags = flatbuffers::GetRoot<ovt::fb::DiagnosticList>(list.b.data);
  if (diags->diagnostics() == nullptr) {
    return OVT_OK;
  }
  for (const auto* d : *diags->diagnostics()) {
    Diagnostic c;
    c.severity = severity_name(d->severity());
    c.code = d->code() != nullptr ? d->code()->str() : "";
    c.message = d->message() != nullptr ? d->message()->str() : "";
    if (d->span() != nullptr) {
      c.span = std::pair<std::uint64_t, std::uint32_t>{d->span()->bit_offset(), d->span()->bit_length()};
    }
    c.spec_ref = d->spec_ref() != nullptr ? d->spec_ref()->str() : "";
    out.push_back(std::move(c));
  }
  return OVT_OK;
}

}  // namespace

const RecordIo& c_api_record_io() {
  static const RecordIo io{json_to_fb, validate};
  return io;
}

}  // namespace ovt::cli::cmd
