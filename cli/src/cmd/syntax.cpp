// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt syntax` (chapter 12 §12.2.3, WI-1.504). Builds the StreamIndex of one track through ovt/index.h, selects
// units (--unit/--frame/--type/--sei/--parameter-sets/--all-units/--diagnostics-only/--filter) and prints the unit
// list, the SyntaxNode trees (ovt_stream_unit_syntax: the tree of a slice is parsed with the parameter sets active
// at that unit), the raw/RBSP bytes (ovt_stream_unit_bytes) or the trace text of §12.2.3.1 (ovt_syntax_trace), then
// the unit's own diagnostics, as text, json, csv or fb. `ovt units FILE` is `ovt syntax FILE --list`.
//
// SPEC-ASSUMPTION(#823): `--type` matches Unit.type_name case-insensitively, the number, or a short alias:
// H.265 names without `_NUT` (`SPS`, `IDR_W_RADL`) and SEI_PREFIX / SEI_SUFFIX for PREFIX_SEI_NUT /
// SUFFIX_SEI_NUT; H.264 Table 7-1 short names (SLICE, DPA, DPB, DPC, IDR, SEI, SPS, PPS, AUD, EOSEQ, EOSTREAM, FILLER,
// SPS_EXT, PREFIX, SUBSET_SPS, DPS, AUX_SLICE, SLICE_EXT, SLICE_EXT_3D), and SEI_PREFIX for the H.264 SEI.
// SPEC-ASSUMPTION(#824): with --hex, JSON units (and the --unit SyntaxNode result) carry the extra members
// raw_hex, rbsp_hex (base64, as §12.2.3 says) and epb_positions, which the generated schemas do not list yet.
// SPEC-ASSUMPTION(#823): different selector flags intersect, repeats of one flag unite; one --unit and no
// other selector gives the single SyntaxNode result, anything else a StreamIndex. --frame matches
// Unit.frame.display_index (decode_index with --order decode).
// WI-1.504 is split (§16.2.6): part a shipped --trace, part b the list, the trees and the selectors in text and
// json, part c the rest. The trace goldens of step 6 wait on #842.

#include "cmd/syntax.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "output/csv_writer.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt/syntax.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"
#include "syntax_filter.h"

namespace ovt::cli::cmd {

namespace {

using Bytes = std::vector<std::uint8_t>;

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};

Bytes take(ovt_Buffer& b) {
  Bytes v;
  if (b.data != nullptr) {
    v.assign(b.data, std::next(b.data, static_cast<std::ptrdiff_t>(b.size)));
  }
  ovt_buffer_free(&b);
  return v;
}

std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view{} : std::string_view(s->data(), s->size());
}

std::string upper(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  return out;
}

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

// ---- --type matching -----------------------------------------------------------------------------------------

constexpr std::array<std::pair<std::uint8_t, std::string_view>, 19> kH264Short = {{
    {1, "SLICE"},     {2, "DPA"},        {3, "DPB"},        {4, "DPC"},           {5, "IDR"},
    {6, "SEI"},       {7, "SPS"},        {8, "PPS"},        {9, "AUD"},           {10, "EOSEQ"},
    {11, "EOSTREAM"}, {12, "FILLER"},    {13, "SPS_EXT"},   {14, "PREFIX"},       {15, "SUBSET_SPS"},
    {16, "DPS"},      {19, "AUX_SLICE"}, {20, "SLICE_EXT"}, {21, "SLICE_EXT_3D"},
}};

// Every upper-case name a unit answers to.
std::vector<std::string> unit_names(fb::Codec codec, const fb::Unit& u) {
  std::vector<std::string> names{upper(sv(u.type_name())), std::to_string(u.type())};
  if (codec == fb::Codec::H265) {
    std::string n = names.front();
    if (n.size() > 4 && n.ends_with("_NUT")) {
      n.resize(n.size() - 4);
    }
    if (n == "PREFIX_SEI") {
      n = "SEI_PREFIX";
    } else if (n == "SUFFIX_SEI") {
      n = "SEI_SUFFIX";
    }
    names.push_back(n);
  } else if (codec == fb::Codec::H264) {
    for (const auto& [t, name] : kH264Short) {
      if (t == u.type()) {
        names.emplace_back(name);
      }
    }
    if (u.type() == 6) {
      names.emplace_back("SEI_PREFIX");
    }
  }
  return names;
}

bool type_matches(const std::vector<std::string>& wanted, fb::Codec codec, const fb::Unit& u) {
  const std::vector<std::string> names = unit_names(codec, u);
  return std::any_of(wanted.begin(), wanted.end(),
                     [&](const std::string& w) { return std::find(names.begin(), names.end(), w) != names.end(); });
}

// ---- --fields ------------------------------------------------------------------------------------------------

struct Fields {
  bool name = true;
  bool descriptor = true;
  bool value = true;
  bool enum_name = true;
  bool span = true;
  bool spec_ref = true;
  bool children = true;
  bool diagnostics = true;
};

constexpr std::array<std::pair<std::string_view, bool Fields::*>, 8> kFieldNames = {{
    {"name", &Fields::name},
    {"descriptor", &Fields::descriptor},
    {"value", &Fields::value},
    {"enum_name", &Fields::enum_name},
    {"span", &Fields::span},
    {"spec_ref", &Fields::spec_ref},
    {"children", &Fields::children},
    {"diagnostics", &Fields::diagnostics},
}};

// `--fields a,b,…`: only the listed SyntaxNode members (all of them without the option).
std::optional<Fields> parse_fields(const std::string& list, std::string& bad) {
  if (list.empty()) {
    return Fields{};
  }
  Fields f{false, false, false, false, false, false, false, false};
  for (std::size_t start = 0; start <= list.size();) {
    const std::size_t comma = std::min(list.find(',', start), list.size());
    const std::string_view item = std::string_view(list).substr(start, comma - start);
    const auto* it =
        std::find_if(kFieldNames.begin(), kFieldNames.end(), [&](const auto& e) { return e.first == item; });
    if (it == kFieldNames.end()) {
      bad = item;
      return std::nullopt;
    }
    f.*(it->second) = true;
    start = comma + 1;
  }
  return f;
}

// ---- the selected units --------------------------------------------------------------------------------------

struct Selected {
  const fb::Unit* unit = nullptr;
  Bytes header;  // SyntaxNode buffer; empty when the unit records nothing or headers are not printed
  Bytes raw;     // --hex
  Bytes rbsp;
  [[nodiscard]] const fb::SyntaxNode* tree() const {
    return header.empty() ? nullptr : flatbuffers::GetRoot<fb::SyntaxNode>(header.data());
  }
};

struct Plan {
  bool tree = false;    // header trees are printed
  bool single = false;  // exactly one --unit: the result is that unit's SyntaxNode
  Fields fields;
  std::optional<SyntaxFilter> filter;
};

// True when the node or a node below it carries a diagnostic (--diagnostics-only).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the verified tree depth
bool has_diagnostics(const fb::SyntaxNode& n) {
  if (n.diagnostics() != nullptr && !n.diagnostics()->empty()) {
    return true;
  }
  if (n.children() != nullptr) {
    for (const fb::SyntaxNode* c : *n.children()) {
      if (has_diagnostics(*c)) {
        return true;
      }
    }
  }
  return false;
}

// ---- JSON ----------------------------------------------------------------------------------------------------

constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(const Bytes& b) {
  std::string out;
  out.reserve((b.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < b.size(); i += 3) {
    const std::uint32_t n = (std::uint32_t{b[i]} << 16U) | (i + 1 < b.size() ? std::uint32_t{b[i + 1]} << 8U : 0U) |
                            (i + 2 < b.size() ? std::uint32_t{b[i + 2]} : 0U);
    out += kBase64.at((n >> 18U) & 63U);
    out += kBase64.at((n >> 12U) & 63U);
    out += i + 1 < b.size() ? kBase64.at((n >> 6U) & 63U) : '=';
    out += i + 2 < b.size() ? kBase64.at(n & 63U) : '=';
  }
  return out;
}

void write_span(JsonWriter& w, std::uint64_t offset, std::uint64_t length, std::string_view a, std::string_view b) {
  w.begin_object();
  w.key(a);
  w.unsigned_integer(offset);
  w.key(b);
  w.unsigned_integer(length);
  w.end_object();
}

void write_fb_diagnostics(JsonWriter& w, const flatbuffers::Vector<flatbuffers::Offset<fb::Diagnostic>>& ds) {
  w.begin_array();
  for (const fb::Diagnostic* d : ds) {
    Diagnostic out =
        make_diag(fb::EnumNameSeverity(d->severity()), std::string(sv(d->code())), std::string(sv(d->message())));
    if (d->span() != nullptr) {
      out.span = std::pair{d->span()->bit_offset(), d->span()->bit_length()};
    }
    out.spec_ref = std::string(sv(d->spec_ref()));
    write_diagnostic(w, out);
  }
  w.end_array();
}

// The kind and value members of a node.
void write_value(JsonWriter& w, const fb::SyntaxNode& n) {
  if (n.kind() != fb::SyntaxValueKind::None) {
    w.key("kind");
    w.string(fb::EnumNameSyntaxValueKind(n.kind()));
  }
  switch (n.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
      w.key("uvalue");
      w.unsigned_integer(n.uvalue());
      break;
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed:
      w.key("ivalue");
      w.integer(n.ivalue());
      break;
    case fb::SyntaxValueKind::Bool:
      w.key("bvalue");
      w.boolean(n.bvalue());
      break;
    case fb::SyntaxValueKind::Bytes:
      if (n.bytes() != nullptr) {
        w.key("bytes");
        w.string(to_hex(Bytes(n.bytes()->begin(), n.bytes()->end())));
      }
      break;
    case fb::SyntaxValueKind::String:
      w.key("svalue");
      w.string(sv(n.svalue()));
      break;
    case fb::SyntaxValueKind::None:
      break;
  }
}

// Writes the members of one node and its subtree; the caller closes the object (it may add members first).
// NOLINTNEXTLINE(misc-no-recursion): bounded by --depth and the verified tree depth
void write_node(JsonWriter& w, const fb::SyntaxNode& n, const Fields& f, int depth, int max_depth) {
  w.begin_object();
  if (f.name) {
    w.key("name");
    w.string(sv(n.name()));
  }
  if (f.descriptor && n.descriptor() != nullptr) {
    w.key("descriptor");
    w.string(sv(n.descriptor()));
  }
  if (f.value) {
    write_value(w, n);
  }
  if (f.enum_name && n.enum_name() != nullptr) {
    w.key("enum_name");
    w.string(sv(n.enum_name()));
  }
  if (f.value && n.derived() != nullptr) {
    w.key("derived");
    w.string(sv(n.derived()));
  }
  if (f.span && n.span() != nullptr) {
    w.key("span");
    write_span(w, n.span()->bit_offset(), n.span()->bit_length(), "bit_offset", "bit_length");
  }
  if (f.spec_ref && n.spec_ref() != nullptr) {
    w.key("spec_ref");
    w.string(sv(n.spec_ref()));
  }
  if (f.children && n.children() != nullptr && !n.children()->empty() && (max_depth < 0 || depth < max_depth)) {
    w.key("children");
    w.begin_array();
    for (const fb::SyntaxNode* c : *n.children()) {
      write_node(w, *c, f, depth + 1, max_depth);
      w.end_object();
    }
    w.end_array();
  }
  if (f.name && n.array_index() != -1) {
    w.key("array_index");
    w.integer(n.array_index());
  }
  if (f.diagnostics && n.diagnostics() != nullptr && !n.diagnostics()->empty()) {
    w.key("diagnostics");
    write_fb_diagnostics(w, *n.diagnostics());
  }
}

void write_hex_members(JsonWriter& w, const Selected& s) {
  w.key("raw_hex");
  w.string(base64(s.raw));
  w.key("rbsp_hex");
  w.string(base64(s.rbsp));
}

void write_epb(JsonWriter& w, const fb::Unit& u) {
  w.key("epb_positions");
  w.begin_array();
  if (u.epb_positions() != nullptr) {
    for (const std::uint32_t p : *u.epb_positions()) {
      w.unsigned_integer(p);
    }
  }
  w.end_array();
}

void write_unit(JsonWriter& w, const Selected& s, const Plan& plan, const SyntaxArgs& args) {
  const fb::Unit& u = *s.unit;
  w.begin_object();
  w.key("index");
  w.unsigned_integer(u.index());
  if (u.file_span() != nullptr) {
    w.key("file_span");
    write_span(w, u.file_span()->offset(), u.file_span()->length(), "offset", "length");
  }
  if (u.prefix_span() != nullptr) {
    w.key("prefix_span");
    write_span(w, u.prefix_span()->offset(), u.prefix_span()->length(), "offset", "length");
  }
  w.key("type");
  w.unsigned_integer(u.type());
  w.key("type_name");
  w.string(sv(u.type_name()));
  w.key("layer_id");
  w.unsigned_integer(u.layer_id());
  w.key("temporal_id");
  w.unsigned_integer(u.temporal_id());
  if (args.hex || (u.epb_positions() != nullptr && !u.epb_positions()->empty())) {
    write_epb(w, u);
  }
  if (u.frame() != nullptr) {
    w.key("frame");
    w.begin_object();
    w.key("decode_index");
    w.integer(u.frame()->decode_index());
    w.key("display_index");
    w.integer(u.frame()->display_index());
    w.end_object();
  }
  if (plan.tree && s.tree() != nullptr) {
    w.key("header");
    write_node(w, *s.tree(), plan.fields, 0, args.depth);
    w.end_object();
  }
  w.key("sample_index");
  w.integer(u.sample_index());
  if (u.diagnostics() != nullptr && !u.diagnostics()->empty()) {
    w.key("diagnostics");
    write_fb_diagnostics(w, *u.diagnostics());
  }
  if (args.hex) {
    write_hex_members(w, s);
  }
  w.end_object();
}

void write_json_result(JsonWriter& w, const fb::StreamIndex& index, const std::vector<Selected>& sel, const Plan& plan,
                       const SyntaxArgs& args) {
  if (plan.single) {
    const Selected& s = sel.front();
    if (s.tree() != nullptr) {
      write_node(w, *s.tree(), plan.fields, 0, args.depth);
    } else {
      // The unit records no tree (e.g. a reserved type): a bare node named after the unit, with its diagnostics.
      w.begin_object();
      w.key("name");
      w.string(sv(s.unit->type_name()));
      if (s.unit->diagnostics() != nullptr && !s.unit->diagnostics()->empty()) {
        w.key("diagnostics");
        write_fb_diagnostics(w, *s.unit->diagnostics());
      }
    }
    if (args.hex) {
      write_epb(w, *s.unit);
      write_hex_members(w, s);
    }
    w.end_object();
    return;
  }
  w.begin_object();
  w.key("codec");
  w.string(fb::EnumNameCodec(index.codec()));
  w.key("schema_version");
  w.unsigned_integer(index.schema_version());
  if (index.source_hash() != nullptr) {
    w.key("source_hash");
    w.string(to_hex(Bytes(index.source_hash()->begin(), index.source_hash()->end())));
  }
  w.key("units");
  w.begin_array();
  for (const Selected& s : sel) {
    write_unit(w, s, plan, args);
  }
  w.end_array();
  w.key("frames");
  w.begin_array();
  w.end_array();
  if (index.diagnostics() != nullptr && !index.diagnostics()->empty()) {
    w.key("diagnostics");
    write_fb_diagnostics(w, *index.diagnostics());
  }
  w.end_object();
}

// ---- list rows ----

std::vector<std::string> list_cells(const fb::Unit& u) {
  return {std::to_string(u.index()),
          std::to_string(u.type()),
          std::string(sv(u.type_name())),
          std::to_string(u.layer_id()),
          std::to_string(u.temporal_id()),
          std::to_string(u.file_span() == nullptr ? 0 : u.file_span()->offset()),
          std::to_string(u.file_span() == nullptr ? 0 : u.file_span()->length()),
          std::to_string(u.prefix_span() == nullptr ? 0 : u.prefix_span()->length()),
          std::to_string(u.frame() == nullptr ? -1 : u.frame()->decode_index()),
          std::to_string(u.sample_index())};
}

constexpr std::array<std::string_view, 10> kListColumns = {
    "index",  "type",   "type_name",     "layer_id",           "temporal_id",
    "offset", "length", "prefix_length", "frame_decode_index", "sample_index"};

// ---- CSV -----------------------------------------------------------------------------------------------------

std::string csv_value(const fb::SyntaxNode& n) {
  switch (n.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
      return n.enum_name() != nullptr ? std::string(sv(n.enum_name())) : std::to_string(n.uvalue());
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed:
      return std::to_string(n.ivalue());
    case fb::SyntaxValueKind::Bool:
      return n.bvalue() ? "1" : "0";
    case fb::SyntaxValueKind::Bytes:
      return n.bytes() == nullptr ? std::string() : to_hex(Bytes(n.bytes()->begin(), n.bytes()->end()));
    case fb::SyntaxValueKind::String:
      return std::string(sv(n.svalue()));
    case fb::SyntaxValueKind::None:
      break;
  }
  return {};
}

// NOLINTNEXTLINE(misc-no-recursion): bounded by --depth and the tree depth
void csv_rows(CsvWriter& csv, const fb::SyntaxNode& n, const std::string& path, int depth, int max_depth) {
  const std::string_view d = sv(n.descriptor());
  const std::uint64_t off = n.span() == nullptr ? 0 : n.span()->bit_offset();
  const std::uint32_t len = n.span() == nullptr ? 0 : n.span()->bit_length();
  csv.row({std::to_string(depth), path, std::string(sv(n.name())), std::string(d), csv_value(n), std::to_string(off),
           std::to_string(len), std::string(sv(n.spec_ref()))});
  if (n.children() == nullptr || (max_depth >= 0 && depth >= max_depth)) {
    return;
  }
  for (const fb::SyntaxNode* c : *n.children()) {
    std::string child = path + "/" + std::string(sv(c->name()));
    if (c->array_index() >= 0) {
      child += fmt::format("[{}]", c->array_index());
    }
    csv_rows(csv, *c, child, depth + 1, max_depth);
  }
}

bool write_csv(std::FILE* out, const std::vector<Selected>& sel, const Plan& plan, const SyntaxArgs& args) {
  CsvWriter csv(out);
  if (!plan.tree) {
    csv.row(std::vector<std::string>(kListColumns.begin(), kListColumns.end()));
    for (const Selected& s : sel) {
      csv.row(list_cells(*s.unit));
    }
    return csv.finish();
  }
  csv.row({"depth", "path", "name", "descriptor", "value", "bit_offset", "bit_length", "spec_ref"});
  // §12.1.4: each unit is a container row with its file_span in absolute bits; its tree follows one level down,
  // with the RBSP-relative spans the JSON prints. --depth counts from the tree root, as in json and text.
  const int max_depth = args.depth < 0 ? -1 : args.depth + 1;
  for (const Selected& s : sel) {
    const fb::Unit& u = *s.unit;
    const std::uint64_t off = u.file_span() == nullptr ? 0 : u.file_span()->offset();
    const std::uint64_t len = u.file_span() == nullptr ? 0 : u.file_span()->length();
    const std::string path = fmt::format("units[{}]", u.index());
    csv.row({"0", path, std::string(sv(u.type_name())), "unit", std::to_string(len), std::to_string(off * 8),
             std::to_string(len * 8), ""});
    if (s.tree() != nullptr) {
      csv_rows(csv, *s.tree(), path + "/" + std::string(sv(s.tree()->name())), 1, max_depth);
    }
  }
  return csv.finish();
}

// ---- text ----------------------------------------------------------------------------------------------------

std::string unit_line(const fb::Unit& u) {
  const std::uint64_t off = u.file_span() == nullptr ? 0 : u.file_span()->offset();
  const std::uint64_t len = u.file_span() == nullptr ? 0 : u.file_span()->length();
  return fmt::format("Unit {}  type {} ({})  offset 0x{:08X}  length {}  temporal_id {}", u.index(), u.type(),
                     sv(u.type_name()), off, len, u.temporal_id());
}

// 16 bytes per row: offset, two groups of 8, ASCII column; `*` follows a byte whose position is in `marks`.
std::string hex_dump(const Bytes& b, std::uint64_t base, const std::set<std::uint64_t>& marks) {
  std::string out;
  for (std::size_t row = 0; row < b.size(); row += 16) {
    out += fmt::format("{:08x}  ", base + row);
    std::string ascii;
    for (std::size_t i = 0; i < 16; ++i) {
      if (i == 8) {
        out += ' ';
      }
      if (row + i < b.size()) {
        const std::uint8_t c = b[row + i];
        out += fmt::format("{:02x}{}", c, marks.contains(row + i) ? '*' : ' ');
        ascii += c >= 0x20 && c <= 0x7e ? static_cast<char>(c) : '.';
      } else {
        out += "   ";
      }
    }
    out += fmt::format(" |{}|\n", ascii);
  }
  return out;
}

std::string hex_text(const Selected& s) {
  const fb::Unit& u = *s.unit;
  std::set<std::uint64_t> epb;
  std::string positions;
  if (u.epb_positions() != nullptr) {
    for (const std::uint32_t p : *u.epb_positions()) {
      epb.insert(p);
      positions += (positions.empty() ? "" : ",") + std::to_string(p);
    }
  }
  const std::uint64_t base = u.file_span() == nullptr ? 0 : u.file_span()->offset();
  return fmt::format("raw {} bytes, epb_positions [{}]\n", s.raw.size(), positions) + hex_dump(s.raw, base, epb) +
         fmt::format("rbsp {} bytes\n", s.rbsp.size()) + hex_dump(s.rbsp, 0, {});
}

std::string node_value_text(const fb::SyntaxNode& n) {
  switch (n.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
      return std::to_string(n.uvalue());
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed:
      return std::to_string(n.ivalue());
    case fb::SyntaxValueKind::Bool:
      return n.bvalue() ? "1" : "0";
    case fb::SyntaxValueKind::String:
      return json_quote(sv(n.svalue()));
    case fb::SyntaxValueKind::Bytes:
      return csv_value(n);
    case fb::SyntaxValueKind::None:
      break;
  }
  return {};
}

// FR-CLI-005 indented form: `name = value (descriptor) [enum] [derived] @bit_offset+len`.
// NOLINTNEXTLINE(misc-no-recursion): bounded by --depth and the tree depth
void tree_text(std::string& out, const fb::SyntaxNode& n, int depth, int max_depth) {
  const std::string pad(static_cast<std::size_t>(depth) * 2 + 2, ' ');
  std::string name(sv(n.name()));
  if (n.array_index() >= 0) {
    name += fmt::format("[{}]", n.array_index());
  }
  const std::uint64_t off = n.span() == nullptr ? 0 : n.span()->bit_offset();
  const std::uint32_t len = n.span() == nullptr ? 0 : n.span()->bit_length();
  if (n.kind() == fb::SyntaxValueKind::None) {
    if (n.derived() != nullptr) {
      out += fmt::format("{}{} [{}]\n", pad, name, sv(n.derived()));
    } else {
      out += fmt::format("{}{}{}\n", pad, name, n.spec_ref() == nullptr ? "" : fmt::format("  ({})", sv(n.spec_ref())));
    }
  } else {
    out += fmt::format("{}{} = {}", pad, name, node_value_text(n));
    if (n.descriptor() != nullptr) {
      out += fmt::format(" ({})", sv(n.descriptor()));
    }
    if (n.enum_name() != nullptr) {
      out += fmt::format(" [{}]", sv(n.enum_name()));
    }
    if (n.derived() != nullptr) {
      out += fmt::format(" [{}]", sv(n.derived()));
    }
    out += fmt::format(" @{}+{}\n", off, len);
  }
  if (n.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *n.diagnostics()) {
      out += fmt::format("{}!! {} {} {}\n", pad, fb::EnumNameSeverity(d->severity()), sv(d->code()), sv(d->message()));
    }
  }
  if (n.children() != nullptr && (max_depth < 0 || depth < max_depth)) {
    for (const fb::SyntaxNode* c : *n.children()) {
      tree_text(out, *c, depth + 1, max_depth);
    }
  }
}

std::string_view severity_word(fb::Severity s) {
  switch (s) {
    case fb::Severity::Info:
      return "INFO";
    case fb::Severity::Warning:
      return "WARN";
    case fb::Severity::Error:
      return "ERROR";
    case fb::Severity::Fatal:
      return "FATAL";
  }
  return "INFO";
}

bool put(std::FILE* out, const std::string& s) {
  return s.empty() || std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

// --trace: the unit line, then ovt_syntax_trace() of the tree, then the unit diagnostics the tree lacks.
bool write_trace(std::FILE* out, const std::vector<Selected>& sel, const SyntaxArgs& args,
                 std::vector<Diagnostic>& diags) {
  for (const Selected& s : sel) {
    std::string text = "[ovt] " + unit_line(*s.unit) + "\n";
    if (!s.header.empty()) {
      ovt_Buffer b{nullptr, 0};
      if (ovt_syntax_trace(s.header.data(), s.header.size(), &b) == OVT_OK) {
        const Bytes t = take(b);
        text.append(t.begin(), t.end());
      } else {
        ovt_buffer_free(&b);
        diags.push_back(make_diag("Error", "CLI-0009", fmt::format("unit {}: no trace text", s.unit->index())));
      }
    }
    // Unit diagnostics that the tree does not already carry (e.g. a read past the end of the unit).
    if (s.unit->diagnostics() != nullptr) {
      for (const fb::Diagnostic* d : *s.unit->diagnostics()) {
        const std::string line =
            fmt::format("[ovt] !! {} {} {}\n", severity_word(d->severity()), sv(d->code()), sv(d->message()));
        if (text.find(line) == std::string::npos) {
          text += line;
        }
      }
    }
    if (args.hex) {
      const std::string dump = hex_text(s);
      for (std::size_t start = 0; start < dump.size();) {
        const std::size_t nl = dump.find('\n', start);
        text += "[ovt] " + dump.substr(start, nl - start + 1);
        start = nl + 1;
      }
    }
    if (!put(out, text)) {
      return false;
    }
  }
  return true;
}

bool write_text(std::FILE* out, const std::vector<Selected>& sel, const Plan& plan, const SyntaxArgs& args,
                bool color) {
  if (!plan.tree && !args.hex) {
    Table table;
    for (const std::string_view h : kListColumns) {
      const bool left = h == "type_name";
      table.add_column(std::string(h), left ? Align::Left : Align::Right);
    }
    for (const Selected& s : sel) {
      table.add_row(list_cells(*s.unit));
    }
    return table.write(out, color);
  }
  for (const Selected& s : sel) {
    std::string text = unit_line(*s.unit) + "\n";
    if (plan.tree && s.tree() != nullptr) {
      tree_text(text, *s.tree(), 0, args.depth);
    }
    if (s.unit->diagnostics() != nullptr) {
      for (const fb::Diagnostic* d : *s.unit->diagnostics()) {
        text += fmt::format("  !! {} {} {}\n", fb::EnumNameSeverity(d->severity()), sv(d->code()), sv(d->message()));
      }
    }
    if (args.hex) {
      text += hex_text(s);
    }
    if (!put(out, text)) {
      return false;
    }
  }
  return true;
}

// ---- fb ------------------------------------------------------------------------------------------------------

// The single --unit result: the unit's SyntaxNode, or a bare node named after the unit with its diagnostics.
void pack_single(flatbuffers::FlatBufferBuilder& fbb, const Selected& s) {
  fb::SyntaxNodeT node;
  if (const fb::SyntaxNode* t = s.tree()) {
    t->UnPackTo(&node);
  } else {
    node.name = std::string(sv(s.unit->type_name()));
    if (const auto* ds = s.unit->diagnostics(); ds != nullptr) {
      for (const fb::Diagnostic* d : *ds) {
        node.diagnostics.emplace_back(d->UnPack());
      }
    }
  }
  fbb.FinishSizePrefixed(fb::SyntaxNode::Pack(fbb, &node), "OVTS");
}

// The StreamIndex of the selected units, with header trees when they are printed: the same projection as the JSON
// result (units filtered, frames and the other StreamIndex vectors left empty).
void pack_index(flatbuffers::FlatBufferBuilder& fbb, const fb::StreamIndex& index, const std::vector<Selected>& sel,
                const Plan& plan) {
  fb::StreamIndexT root;
  root.codec = index.codec();
  root.schema_version = index.schema_version();
  if (index.source_hash() != nullptr) {
    root.source_hash.assign(index.source_hash()->begin(), index.source_hash()->end());
  }
  if (index.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *index.diagnostics()) {
      root.diagnostics.emplace_back(d->UnPack());
    }
  }
  for (const Selected& s : sel) {
    std::unique_ptr<fb::UnitT> u(s.unit->UnPack());
    u->header.reset();
    if (plan.tree && s.tree() != nullptr) {
      u->header.reset(s.tree()->UnPack());
    }
    root.units.push_back(std::move(u));
  }
  fbb.FinishSizePrefixed(fb::StreamIndex::Pack(fbb, &root), "OVTI");
}

bool write_fb(std::FILE* out, const Envelope& env, const fb::StreamIndex& index, const std::vector<Selected>& sel,
              const Plan& plan) {
  FbStreamWriter w(out);
  const flatbuffers::DetachedBuffer rec = build_envelope_record(env, 1U);
  bool ok = w.write_record(std::span<const std::uint8_t>(rec.data(), rec.size()));
  flatbuffers::FlatBufferBuilder fbb;
  if (plan.single) {
    pack_single(fbb, sel.front());
  } else {
    pack_index(fbb, index, sel, plan);
  }
  ok = w.write_record(std::span<const std::uint8_t>(fbb.GetBufferPointer(), fbb.GetSize())) && ok;
  return w.finish() && ok;
}

// ---- opening -------------------------------------------------------------------------------------------------

ExitCode open_failure(ovt_status st, const std::string& path, std::vector<Diagnostic>& diags) {
  const std::string reason = st == OVT_E_IO            ? "cannot be read"
                             : st == OVT_E_UNSUPPORTED ? "no unit map for this format or codec"
                             : st == OVT_E_CORRUPT     ? "is corrupt"
                                                       : std::string(ovt_status_string(st));
  diags.push_back(make_diag("Error", "CLI-0009", fmt::format("input '{}': {}", path, reason)));
  return from_status(st);
}

int first_video_track(ovt_Container* c) {
  const int count = ovt_container_track_count(c);
  for (int i = 0; i < count; ++i) {
    ovt_Buffer b{nullptr, 0};
    if (ovt_container_track_info(c, i, &b) != OVT_OK) {
      ovt_buffer_free(&b);
      continue;
    }
    const Bytes info = take(b);
    if (flatbuffers::GetRoot<fb::TrackInfo>(info.data())->handler() == fb::HandlerType::Video) {
      return i;
    }
  }
  return 0;
}

std::optional<UsageIssue> check_args(const SyntaxArgs& args, const std::string& cmd, const Globals& g) {
  const auto exclusive = [&](std::string_view a, std::string_view b) {
    return UsageIssue{"CLI-0006", fmt::format("options {} and {} are mutually exclusive", a, b), cmd};
  };
  if (args.list) {
    for (const auto& [on, name] : {std::pair{!args.unit.empty(), "--unit"}, std::pair{!args.frame.empty(), "--frame"},
                                   std::pair{!args.type.empty(), "--type"}, std::pair{args.sei, "--sei"},
                                   std::pair{args.parameter_sets, "--parameter-sets"},
                                   std::pair{args.all_units, "--all-units"}, std::pair{args.trace, "--trace"}}) {
      if (on) {
        return exclusive("--list", name);
      }
    }
  }
  if (args.trace && g.format_from_flag && g.format != Format::Text) {
    return exclusive("--trace", "--format " + std::string(format_name(g.format)));
  }
  if (args.hex && (g.format == Format::Csv || g.format == Format::Fb)) {  // the bytes have no csv or fb form
    return exclusive("--hex", "--format " + std::string(format_name(g.format)));
  }
  if (args.depth < -1) {
    return UsageIssue{"CLI-0001", fmt::format("bad value '{}' for --depth (0 or more; -1 = unlimited)", args.depth),
                      cmd};
  }
  return std::nullopt;
}

// --fields and --filter.
std::optional<UsageIssue> parse_options(const SyntaxArgs& args, const std::string& cmd, Plan& plan) {
  std::string bad_field;
  const auto fields = parse_fields(args.fields, bad_field);
  if (!fields) {
    return UsageIssue{"CLI-0001", fmt::format("unknown field '{}' in --fields", bad_field), cmd};
  }
  plan.fields = *fields;
  if (!args.filter.empty()) {
    std::string error;
    plan.filter = SyntaxFilter::parse(args.filter, error);
    if (!plan.filter) {
      return UsageIssue{"CLI-0001", fmt::format("bad --filter expression: {}", error), cmd};
    }
  }
  return std::nullopt;
}

// The selector flags of one run (SPEC-ASSUMPTION(#823): different flags intersect, repeats of one flag unite).
struct Filter {
  std::set<long long> units;
  std::set<long long> frames;
  bool decode_order = false;
  std::vector<std::string> types;
  bool parameter_sets = false;

  explicit Filter(const SyntaxArgs& args)
      : units(args.unit.begin(), args.unit.end()),
        frames(args.frame.begin(), args.frame.end()),
        decode_order(args.order == "decode"),
        parameter_sets(args.parameter_sets) {
    for (const std::string& t : args.type) {
      types.push_back(upper(t));
    }
    if (args.sei) {
      types.insert(types.end(), {"SEI_PREFIX", "SEI_SUFFIX", "OBU_METADATA"});
    }
  }

  [[nodiscard]] bool frame_matches(const fb::Unit& u) const {
    if (frames.empty()) {
      return true;
    }
    if (u.frame() == nullptr || u.frame()->decode_index() < 0) {
      return false;
    }
    return frames.contains(decode_order ? u.frame()->decode_index() : u.frame()->display_index());
  }

  [[nodiscard]] bool keeps(const fb::StreamIndex& index, const fb::Unit& u) const {
    if (!units.empty() && !units.contains(u.index())) {
      return false;
    }
    if (!frame_matches(u) || (!types.empty() && !type_matches(types, index.codec(), u))) {
      return false;
    }
    return !parameter_sets || index.parameter_sets() == nullptr ||
           std::any_of(index.parameter_sets()->begin(), index.parameter_sets()->end(),
                       [&](const fb::Unit* p) { return p->index() == u.index(); });
  }
};

void make_plan(const SyntaxArgs& args, bool as_units, const Filter& f, Plan& plan) {
  const bool selectors = !args.unit.empty() || !args.frame.empty() || !f.types.empty() || args.parameter_sets;
  plan.tree = !as_units && !args.list && (selectors || args.all_units || args.trace);
  plan.single = plan.tree && args.unit.size() == 1 && args.frame.empty() && f.types.empty() && !args.parameter_sets &&
                !args.diagnostics_only && args.filter.empty() && !args.trace;
}

// --diagnostics-only and --filter, which look at the header tree.
bool keeps_tree(const SyntaxArgs& args, const Plan& plan, const Selected& s) {
  if (args.diagnostics_only) {
    const bool own = s.unit->diagnostics() != nullptr && !s.unit->diagnostics()->empty();
    if (!own && (s.tree() == nullptr || !has_diagnostics(*s.tree()))) {
      return false;
    }
  }
  return !plan.filter || plan.filter->matches(s.tree());
}

// The file, container and stream of one run and the StreamIndex of the track.
struct Opened {
  std::unique_ptr<ovt_File, FileClose> file;
  std::unique_ptr<ovt_Container, ContainerClose> container;
  std::unique_ptr<ovt_Stream, StreamClose> stream;
  Bytes index_buf;
  [[nodiscard]] const fb::StreamIndex& index() const {
    return *flatbuffers::GetRoot<fb::StreamIndex>(index_buf.data());
  }
};

ovt_status open_stream(const SyntaxArgs& args, Opened& o) {
  ovt_File* f = nullptr;
  if (const ovt_status st = ovt_file_open(args.file.c_str(), &f); st != OVT_OK) {
    return st;
  }
  o.file.reset(f);
  ovt_Container* c = nullptr;
  if (const ovt_status st = ovt_container_open(o.file.get(), &c); st != OVT_OK) {
    return st;
  }
  o.container.reset(c);
  ovt_Stream* s = nullptr;
  const int track = args.track >= 0 ? args.track : first_video_track(o.container.get());
  if (const ovt_status st = ovt_stream_open(o.container.get(), track, &s); st != OVT_OK) {
    return st;
  }
  o.stream.reset(s);
  ovt_Buffer ib{nullptr, 0};
  const ovt_status st = ovt_stream_build_index(o.stream.get(), nullptr, &ib);
  o.index_buf = take(ib);
  return st;
}

// --hex: the raw and RBSP bytes of unit `i`. A stream without emulation prevention (AV1) has no separate RBSP
// form; its RBSP is the raw bytes (#824).
void fetch_bytes(const Opened& opened, flatbuffers::uoffset_t i, Selected& s, std::vector<Diagnostic>& diags) {
  ovt_Buffer raw{nullptr, 0};
  ovt_Buffer rbsp{nullptr, 0};
  const ovt_status st = ovt_stream_unit_bytes(opened.stream.get(), i, &raw, &rbsp);
  s.raw = take(raw);
  s.rbsp = take(rbsp);
  if (st != OVT_OK) {
    diags.push_back(
        make_diag("Warning", "CLI-0009", fmt::format("unit {}: bytes not available ({})", i, ovt_status_string(st))));
  } else if (s.rbsp.empty()) {
    s.rbsp = s.raw;
  }
}

// The units the selectors, --diagnostics-only and --filter keep, with their trees and --hex bytes.
std::vector<Selected> select_units(const SyntaxArgs& args, const Plan& plan, const Opened& opened,
                                   std::vector<Diagnostic>& diags) {
  const fb::StreamIndex& index = opened.index();
  const auto unit_count = index.units() == nullptr ? 0U : index.units()->size();
  const Filter filter(args);
  const bool need_header = plan.tree || plan.filter || args.diagnostics_only;
  std::vector<Selected> sel;
  for (flatbuffers::uoffset_t i = 0; i < unit_count; ++i) {
    const fb::Unit& u = *index.units()->Get(i);
    if (!filter.keeps(index, u)) {
      continue;
    }
    Selected s{&u, {}, {}, {}};
    if (need_header) {
      ovt_Buffer hb{nullptr, 0};
      const ovt_status st = ovt_stream_unit_syntax(opened.stream.get(), i, &hb);
      s.header = take(hb);
      if (st != OVT_OK) {
        diags.push_back(make_diag("Warning", "CLI-0009",
                                  fmt::format("unit {}: header not available ({})", i, ovt_status_string(st))));
      }
    }
    if (!keeps_tree(args, plan, s)) {
      continue;
    }
    if (args.hex) {
      fetch_bytes(opened, i, s, diags);
    }
    if (!plan.tree) {
      s.header.clear();
    }
    sel.push_back(std::move(s));
  }
  return sel;
}

}  // namespace

void add_syntax_command(Cli& cli, SyntaxArgs& args) {
  args.app = cli.app().add_subcommand("syntax", "Bitstream syntax: unit list, header trees with bit spans, trace");
  CLI::App& a = *args.app;
  a.add_option("file", args.file, "Input file")->required();
  a.add_option("-t,--track", args.track, "Track index as listed by `ovt info` (default: first video track)");
  cli.add_choice(a, "--order", args.order, "Meaning of --frame indices", {"display", "decode"});
  a.add_option("--unit", args.unit, "Print only the unit with this index (repeatable)")->allow_extra_args(false);
  a.add_option("--frame", args.frame, "Print the units of this frame (repeatable)")->allow_extra_args(false);
  a.add_option("--type", args.type, "Filter by unit type name or number, case-insensitive (repeatable)")
      ->allow_extra_args(false);
  a.add_flag("--list", args.list, "Unit list only (the default without --unit/--frame/--type)");
  a.add_option("--depth", args.depth, "Limit the syntax tree depth");
  a.add_flag("--hex", args.hex, "Attach the raw and RBSP bytes and the emulation-prevention positions");
  a.add_flag("--trace", args.trace, "Print the trace_headers-like text (implies --format text)");
  a.add_flag("--sei", args.sei, "SEI units and metadata OBUs with decoded payloads");
  a.add_flag("--parameter-sets", args.parameter_sets, "All VPS/SPS/PPS and sequence headers");
  a.add_flag("--diagnostics-only", args.diagnostics_only, "Only units that carry diagnostics");
  a.add_option("--filter", args.filter, "Keep units whose header tree satisfies EXPR, e.g. \"slice_qp_delta > 10\"");
  a.add_option("--fields", args.fields,
               "SyntaxNode members to print: name,descriptor,value,enum_name,span,spec_ref,children,diagnostics");
  a.add_flag("--all-units", args.all_units, "Header tree of every unit");

  // SPEC-ASSUMPTION(#845): `ovt units` takes the global --format values like `ovt syntax`; there is no `table`.
  args.units = cli.app().add_subcommand("units", "Unit list (same as `syntax --list`)");
  args.units->add_option("file", args.file, "Input file")->required();
  args.units->add_option("-t,--track", args.track, "Track index as listed by `ovt info`");
}

SyntaxOutcome run_syntax(const SyntaxArgs& args, bool as_units, const Globals& g, std::FILE* out) {
  SyntaxOutcome o;
  const std::string cmd = as_units ? "ovt units" : "ovt syntax";
  Plan plan;
  std::optional<UsageIssue> bad = check_args(args, cmd, g);
  if (!bad) {
    bad = parse_options(args, cmd, plan);
  }
  if (bad) {
    o.usage = std::move(bad);
    return o;
  }
  make_plan(args, as_units, Filter(args), plan);
  Opened opened;
  if (const ovt_status st = open_stream(args, opened); st != OVT_OK) {
    o.code = open_failure(st, args.file, o.diagnostics);
    return o;
  }
  const fb::StreamIndex& index = opened.index();
  const auto unit_count = index.units() == nullptr ? 0U : index.units()->size();
  for (const long long u : args.unit) {
    if (u < 0 || u >= static_cast<long long>(unit_count)) {
      o.usage = UsageIssue{"CLI-0003",
                           fmt::format("bad selector '--unit {}': index {} > last unit {}", u, u,
                                       static_cast<long long>(unit_count) - 1),
                           cmd};
      return o;
    }
  }
  const std::vector<Selected> sel = select_units(args, plan, opened, o.diagnostics);

  Envelope env;
  env.command = "syntax";  // `ovt units` is exactly `ovt syntax --list` (§12.2.3)
  env.input = EnvelopeInput{args.file, ovt_container_size(opened.container.get()), {}};
  if (index.source_hash() != nullptr) {
    env.input->source_hash.assign(index.source_hash()->begin(), index.source_hash()->end());
  }
  env.diagnostics = o.diagnostics;
  env.status = ExitCode::Ok;
  const bool color = g.color == ColorMode::Always;
  switch (g.format) {
    case Format::Json:
      o.write_failed = !write_json_envelope(out, g.pretty, env,
                                            [&](JsonWriter& w) { write_json_result(w, index, sel, plan, args); });
      break;
    case Format::Csv:
      o.write_failed = !write_csv(out, sel, plan, args);
      break;
    case Format::Fb:
      o.write_failed = !write_fb(out, env, index, sel, plan);
      break;
    default:
      o.write_failed =
          !(args.trace ? write_trace(out, sel, args, o.diagnostics) : write_text(out, sel, plan, args, color));
      break;
  }
  return o;
}

}  // namespace ovt::cli::cmd
