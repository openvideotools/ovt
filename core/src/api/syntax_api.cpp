// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_syntax_parse_unit (chapter 12 §12.3.8; WI-1.513, #1362): stateless parsing of one unit through the same engine
// as ovt_stream_unit_syntax(): the context units are split with the §7.3.3 scanners and replayed, in order, through a
// StreamIndexBuilder in re-parse mode (record_only_unit), then the target unit; its recorded tree is the result.
// SPEC-ASSUMPTION(#1615): `context` is raw units in the codec's own self-delimiting framing (Annex B for H.26x,
// Section 5 OBUs with obu_size for AV1), replayed in stream order so that a later parameter set with the same id
// replaces an earlier one; the normative definition is equivalence with ovt_stream_unit_syntax() over the units
// reparse_unit_syntax() replays. A slice / frame header with no context is OVT_E_INVALID_ARG; a target whose own
// header does not parse (a parameter set the context lacks, a truncated header) is OVT_E_CORRUPT with the parser's
// diagnostic as the last error; an AV1 frame header without a sequence header is OVT_E_CORRUPT with SYN-GEN-0102;
// context units that fail to parse are skipped and their Error diagnostics join the result's root. Limits: 64 MiB per
// buffer and 4 096 context units.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
namespace syn = ovt::syntax;

constexpr size_t kMaxBytes = size_t{64} << 20U;  // 64 MiB per buffer (#1615)
constexpr size_t kMaxContextUnits = 4096;
constexpr std::string_view kSpecRef = "chapter 12 §12.3.8";
constexpr std::string_view kNoParameterSets = "SYN-GEN-0102";  // §7.4.7, raised once per stream by the index

// One unit as the scanner reported it, with its bytes still inside the caller's buffer.
struct RawUnit {
  std::span<const uint8_t> bytes;
  syn::ByteRange prefix;
  uint64_t file_offset = 0;
  bool temporal_unit_start = false;
};

std::string_view framing_name(fb::Codec codec) {
  return codec == fb::Codec::AV1 ? "Section 5" : "Annex B";
}

// Splits `data` (at file offset `base`) with the codec's self-delimiting scanner: Annex B start codes for H.26x,
// Section 5 OBUs (every OBU carries obu_size) for AV1. A length-delimited AV1 span (`has_prefix` = 0: the last OBU
// may omit obu_size) uses ObuSpanKind::LengthDelimited instead.
std::vector<RawUnit> split(fb::Codec codec, std::span<const uint8_t> data, uint64_t base, bool length_delimited) {
  std::vector<RawUnit> units;
  const auto on_unit = [&units](const syn::ScannedUnit& u) {
    units.push_back(RawUnit{u.bytes, u.prefix_span, u.file_offset, u.temporal_unit_start});
  };
  if (codec == fb::Codec::AV1) {
    syn::scan_obu_low_overhead(data, base, syn::kNoContainerSample,
                               length_delimited ? syn::ObuSpanKind::LengthDelimited : syn::ObuSpanKind::Section5Stream,
                               on_unit);
  } else {
    syn::scan_annexb(data, base, syn::kNoContainerSample, on_unit);
  }
  return units;
}

// Whether the unit's parse needs earlier units: a VCL NAL unit (H.264 types 1..5, 20, 21; H.265 types below 32) or
// an AV1 frame header, frame, tile group or redundant frame header OBU.
bool needs_context(fb::Codec codec, std::span<const uint8_t> unit) {
  if (unit.empty()) {
    return false;
  }
  const uint8_t b0 = unit.front();
  switch (codec) {
    case fb::Codec::H264: {
      const unsigned type = b0 & 0x1FU;
      return (type >= 1 && type <= 5) || type == 20 || type == 21;
    }
    case fb::Codec::H265:
      return ((b0 >> 1U) & 0x3FU) < 32;
    case fb::Codec::AV1: {
      const unsigned type = (b0 >> 3U) & 0x0FU;
      return type == 3 || type == 4 || type == 6 ||
             type == 7;  // FRAME_HEADER, TILE_GROUP, FRAME, REDUNDANT_FRAME_HEADER
    }
    default:
      return false;
  }
}

ovt_status invalid(std::string_view message) {
  ovt::api::set_last_error("", message, kSpecRef);
  return OVT_E_INVALID_ARG;
}

void feed(ovt::index::StreamIndexBuilder& builder, const RawUnit& u) {
  ovt::index::UnitInput in;
  in.file_offset = u.file_offset;
  in.bytes = u.bytes;
  in.prefix_span = u.prefix;
  in.sample_index = syn::kNoContainerSample;
  in.temporal_unit_start = u.temporal_unit_start;
  builder.add_unit(in);
}

bool is_error(const fb::Diagnostic& d) {
  return d.severity() == fb::Severity::Error || d.severity() == fb::Severity::Fatal;
}

// A parser finding, as opposed to an index-level one: the bit reader's BR-* codes and the SYN-<qualifier>-00nn
// syntax codes (chapter 7 §7.4.7 gives the index's own findings, reference state and the like, the numbers
// 0101..0199). Only a parser finding means the unit's header did not parse.
bool is_parser_code(std::string_view code) {
  if (code.rfind("BR-", 0) == 0) {
    return true;
  }
  if (code.rfind("SYN-", 0) != 0) {
    return false;
  }
  const size_t dash = code.find('-', 4);
  return dash != std::string_view::npos && code.compare(dash + 1, 2, "00") == 0;
}

void record(const fb::Diagnostic& d) {
  const std::string_view code = d.code() != nullptr ? d.code()->string_view() : std::string_view{};
  const std::string_view message = d.message() != nullptr ? d.message()->string_view() : std::string_view{};
  const std::string_view spec_ref = d.spec_ref() != nullptr ? d.spec_ref()->string_view() : kSpecRef;
  if (d.span() != nullptr) {
    ovt::api::set_last_error(code, message, spec_ref, d.span()->bit_offset(), d.span()->bit_length());
  } else {
    ovt::api::set_last_error(code, message, spec_ref);
  }
}

bool has_stream_diagnostic(const fb::StreamIndex& index, std::string_view code) {
  const auto* diags = index.diagnostics();
  return diags != nullptr && std::any_of(diags->begin(), diags->end(), [code](const fb::Diagnostic* d) {
           return d->code() != nullptr && d->code()->string_view() == code;
         });
}

// The parse failures of the context units, so that a context the caller assembled wrongly shows in the result
// instead of silently changing the target's tree: their Error diagnostics join the root's `diagnostics`, each
// message prefixed with the context unit's position. Index-level findings of the replay (reference state, timing)
// are not failures of the context and stay out, as they do in ovt_stream_unit_syntax().
std::vector<uint8_t> with_context_errors(std::vector<uint8_t> tree, const fb::StreamIndex& index, uint32_t count) {
  std::vector<std::unique_ptr<fb::DiagnosticT>> extra;
  for (uint32_t i = 0; i < count && index.units() != nullptr && i < index.units()->size(); ++i) {
    const auto* diags = index.units()->Get(i)->diagnostics();
    for (uint32_t k = 0; diags != nullptr && k < diags->size(); ++k) {
      const fb::Diagnostic* d = diags->Get(k);
      if (!is_error(*d) || d->code() == nullptr || !is_parser_code(d->code()->string_view())) {
        continue;
      }
      auto copy = std::make_unique<fb::DiagnosticT>();
      d->UnPackTo(copy.get());
      copy->message = "context unit " + std::to_string(i) + ": " + copy->message;
      extra.push_back(std::move(copy));
    }
  }
  if (extra.empty() || tree.empty()) {
    return tree;
  }
  fb::SyntaxNodeT root;
  flatbuffers::GetRoot<fb::SyntaxNode>(tree.data())->UnPackTo(&root);
  for (auto& d : extra) {
    root.diagnostics.push_back(std::move(d));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::SyntaxNode::Pack(fbb, &root));
  const std::span<const uint8_t> packed(fbb.GetBufferPointer(), fbb.GetSize());
  return {packed.begin(), packed.end()};
}

// The target unit: with its start code / obu_size (has_prefix) it must split as exactly one unit; a bare H.26x NAL
// is taken as it is, a bare AV1 OBU must still carry its obu_size (length-delimited).
ovt_status select_target(fb::Codec codec, std::span<const uint8_t> unit_bytes, bool has_prefix, size_t base,
                         RawUnit& target) {
  if (!has_prefix && codec != fb::Codec::AV1) {
    target = RawUnit{unit_bytes, syn::ByteRange{base, 0}, base, false};
    return OVT_OK;
  }
  const std::vector<RawUnit> units = split(codec, unit_bytes, base, /*length_delimited=*/!has_prefix);
  if (units.empty()) {
    return invalid(std::string("unit: not ") + std::string(framing_name(codec)) + " framed");
  }
  if (units.size() != 1) {
    return invalid("unit: more than one unit");
  }
  target = units.front();
  return OVT_OK;
}

// The target's own parse failure, if any: the first Error diagnostic with a parser code (BR-*, SYN-<q>-00nn) on
// unit `n`. A header that did not parse (a parameter set the context lacks, a truncated header) fails with that
// diagnostic; the recorder may have kept the elements read before the failure, so the tree does not decide. Index-
// level findings on a parsed header (reference state, §7.4.7) are a result, as for ovt_stream_unit_syntax().
const fb::Diagnostic* target_parse_error(const fb::StreamIndex& index, uint32_t n) {
  if (index.units() == nullptr || n >= index.units()->size()) {
    return nullptr;
  }
  const auto* diags = index.units()->Get(n)->diagnostics();
  for (uint32_t k = 0; diags != nullptr && k < diags->size(); ++k) {
    const fb::Diagnostic* d = diags->Get(k);
    if (is_error(*d) && d->code() != nullptr && is_parser_code(d->code()->string_view())) {
      return d;
    }
  }
  return nullptr;
}

ovt_status parse_unit(fb::Codec codec, std::span<const uint8_t> unit_bytes, bool has_prefix,
                      std::span<const uint8_t> context, ovt_Buffer* out) {
  // The context: self-delimiting units, replayed before the target.
  std::vector<RawUnit> context_units;
  if (!context.empty()) {
    context_units = split(codec, context, 0, /*length_delimited=*/false);
    if (context_units.empty()) {
      return invalid(std::string("context: not ") + std::string(framing_name(codec)) + " framed");
    }
    if (context_units.size() > kMaxContextUnits) {
      return invalid("context too large");
    }
  }
  // The target: exactly one unit, with its start code / obu_size (has_prefix) or bare.
  RawUnit target;
  if (const ovt_status st = select_target(codec, unit_bytes, has_prefix, context.size(), target); st != OVT_OK) {
    return st;
  }
  if (target.bytes.empty()) {
    return invalid("unit: empty");
  }
  if (context_units.empty() && needs_context(codec, target.bytes)) {
    return invalid("unit: a slice or frame header needs the parameter sets in `context`");
  }

  ovt::index::BuilderOptions options;
  options.codec = codec;  // an unsupported codec throws UnsupportedCodec: OVT_E_UNSUPPORTED (API-0004)
  options.record_only_unit = static_cast<int64_t>(context_units.size());
  options.expected_units = context_units.size() + 1;
  ovt::index::StreamIndexBuilder builder(options);
  for (const RawUnit& u : context_units) {
    feed(builder, u);
  }
  feed(builder, target);
  const auto n = static_cast<uint32_t>(context_units.size());
  std::vector<uint8_t> tree = builder.unit_syntax(n);
  const std::array<uint8_t, 32> hash{};
  const flatbuffers::DetachedBuffer finished = builder.finish(hash);
  const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(finished.data());

  if (const fb::Diagnostic* failure = target_parse_error(index, n); failure != nullptr) {
    record(*failure);
    return OVT_E_CORRUPT;
  }
  // A slice or frame header whose context holds no parameter set at all cannot be parsed: the index says so once per
  // stream (SYN-GEN-0102, §7.4.7) and records at most the OBU or NAL header of the unit.
  const bool no_parameter_sets = index.parameter_sets() == nullptr || index.parameter_sets()->empty();
  if (needs_context(codec, target.bytes) && no_parameter_sets && has_stream_diagnostic(index, kNoParameterSets)) {
    ovt::api::set_last_error(kNoParameterSets, "no parameter sets before first VCL unit", "chapter 7 §7.4.7");
    return OVT_E_CORRUPT;
  }
  if (tree.empty()) {
    return OVT_OK;
  }
  tree = with_context_errors(std::move(tree), index, n);
  return tree.empty() ? OVT_OK : ovt::api::make_buffer(tree.data(), tree.size(), out);
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_syntax_parse_unit(uint8_t codec, const uint8_t* unit, size_t len, int has_prefix,
                                         const uint8_t* context, size_t context_len, ovt_Buffer* out) noexcept {
  return ovt::api::guarded("syntax", [&]() -> ovt_status {
    if (out != nullptr) {
      *out = ovt_Buffer{nullptr, 0};
    }
    if (out == nullptr || unit == nullptr || len == 0 || (context == nullptr && context_len > 0)) {
      return OVT_E_INVALID_ARG;
    }
    if (len > kMaxBytes) {
      return invalid("unit too large");
    }
    if (context_len > kMaxBytes) {
      return invalid("context too large");
    }
    return parse_unit(static_cast<fb::Codec>(codec), std::span<const uint8_t>(unit, len), has_prefix != 0,
                      std::span<const uint8_t>(context_len > 0 ? context : nullptr, context_len), out);
  });
}

}  // extern "C"
