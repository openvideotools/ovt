// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt dump --diff <A> <B>` (chapter 12 §12.2.6, WI-1.507b). SPEC-ASSUMPTION(#1199): the Fable ruling of #1199 until
// the spec pass folds it: the inputs and their detection (item 3: JSON, zstd, fb stream, bare record by file
// identifier; unreadable file CLI-0009 exit 3, unrecognised or several records CLI-0009 exit 4, two root types exit 8
// with one `root_type` difference), `--format fb` = CLI-0006 (item 2), a/b = the structural_diff() renderings (item 4).

#include "cmd/dump_diff.h"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/record_io.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "ovt/status.h"
#include "ovt/syntax.h"

namespace ovt::cli::cmd {

namespace {

constexpr const char* kCommand = "dump";                        // the envelope's command
constexpr const char* kUsageCommand = "ovt dump";               // as cmd/dump.cpp
constexpr std::size_t kMaxRecordBytes = std::size_t{1} << 30U;  // as `ovt cache import`
constexpr std::size_t kPrefix = 4;                              // the uoffset_t of a size prefix

struct BufferGuard {
  ovt_Buffer b{};
  BufferGuard() = default;
  BufferGuard(const BufferGuard&) = delete;
  BufferGuard& operator=(const BufferGuard&) = delete;
  BufferGuard(BufferGuard&&) = delete;
  BufferGuard& operator=(BufferGuard&&) = delete;
  ~BufferGuard() { ovt_buffer_free(&b); }
};

struct FileClose {
  void operator()(std::FILE* f) const noexcept { static_cast<void>(std::fclose(f)); }
};

std::optional<DiffLoadError> read_all(const std::string& path, std::vector<std::uint8_t>& out) {
  errno = 0;
  const std::unique_ptr<std::FILE, FileClose> f(std::fopen(path.c_str(), "rb"));
  if (!f) {
    return DiffLoadError{ExitCode::Io, std::error_code(errno != 0 ? errno : ENOENT, std::generic_category()).message()};
  }
  std::array<std::uint8_t, 65536> chunk{};
  for (std::size_t n = 0; (n = std::fread(chunk.data(), 1, chunk.size(), f.get())) > 0;) {
    if (out.size() + n > kMaxRecordBytes) {
      return DiffLoadError{ExitCode::Unsupported, "larger than 1 GiB"};
    }
    out.insert(out.end(), chunk.begin(), std::next(chunk.begin(), static_cast<std::ptrdiff_t>(n)));
  }
  if (std::ferror(f.get()) != 0) {
    return DiffLoadError{ExitCode::Io, std::error_code(errno != 0 ? errno : EIO, std::generic_category()).message()};
  }
  return std::nullopt;
}

// The root table a file identifier names; empty for any other identifier.
std::string root_of_identifier(std::string_view id) {
  if (id == "OVTA") {
    return "ovt.fb.FrameAnalysis";
  }
  if (id == "OVTI") {
    return "ovt.fb.StreamIndex";
  }
  if (id == "OVTC") {
    return "ovt.fb.ContainerRoot";
  }
  if (id == "OVTR") {
    return "ovt.fb.MetricsReport";
  }
  return {};
}

std::string_view identifier_at(std::span<const std::uint8_t> bytes, std::size_t offset) {
  if (bytes.size() < offset + 4) {
    return {};
  }
  return {reinterpret_cast<const char*>(bytes.subspan(offset).data()), 4};
}

DiffLoadError not_recognised() {
  return DiffLoadError{ExitCode::Unsupported, "not a recognised record"};
}

DiffLoadError several_records() {
  return DiffLoadError{ExitCode::Unsupported, "holds more than one record"};
}

// The plain form of a size-prefixed record [size][root][id][data...]: [root + 4][id][4 zero bytes][data...]. Dropping
// the prefix alone would move every object 4 bytes and break the 8-byte alignment the verifier checks; this keeps each
// byte after the identifier where it was, so only the root offset (relative to its own position) changes.
std::vector<std::uint8_t> without_size_prefix(std::span<const std::uint8_t> record) {
  std::vector<std::uint8_t> plain(record.begin(), record.end());
  std::uint32_t root = 0;
  std::memcpy(&root, record.subspan(kPrefix).data(), kPrefix);
  root += kPrefix;
  std::memcpy(plain.data(), &root, kPrefix);
  std::copy_n(record.subspan(2 * kPrefix).begin(), kPrefix, std::next(plain.begin(), kPrefix));
  std::fill_n(std::next(plain.begin(), 2 * kPrefix), kPrefix, std::uint8_t{0});
  return plain;
}

// A bare record, size-prefixed or plain; the root type from its file identifier.
std::optional<DiffLoadError> load_binary(std::span<const std::uint8_t> bytes, DiffRecord& out) {
  if (is_size_prefixed_record(bytes)) {
    out.fb = without_size_prefix(bytes);
  } else {
    out.fb.assign(bytes.begin(), bytes.end());
  }
  out.root_type = root_of_identifier(identifier_at(out.fb, kPrefix));
  if (out.root_type.empty()) {
    return not_recognised();
  }
  return std::nullopt;
}

// An `fb` stream (§12.1.4): the magic, the CliEnvelope record, then exactly one result record.
std::optional<DiffLoadError> load_stream(std::span<const std::uint8_t> bytes, DiffRecord& out) {
  std::vector<std::span<const std::uint8_t>> records;
  std::size_t pos = kFbStreamMagic.size();
  while (pos < bytes.size()) {
    if (bytes.size() - pos < kPrefix) {
      return not_recognised();
    }
    std::uint32_t size = 0;
    std::memcpy(&size, bytes.subspan(pos).data(), kPrefix);  // little-endian on every supported platform
    if (bytes.size() - pos - kPrefix < size) {
      return not_recognised();
    }
    records.push_back(bytes.subspan(pos, kPrefix + size));
    pos += kPrefix + size;
  }
  if (records.empty() || identifier_at(records.front(), 2 * kPrefix) != kEnvelopeIdentifier) {
    return not_recognised();
  }
  if (records.size() > 2) {
    return several_records();
  }
  if (records.size() < 2) {
    return not_recognised();
  }
  return load_binary(records[1], out);
}

// A JSON export: one record, an array of one, or a CLI envelope whose result is either.
std::optional<DiffLoadError> load_json(const std::vector<std::uint8_t>& bytes, DiffRecord& out) {
  nlohmann::json j = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
  if (j.is_discarded()) {
    return DiffLoadError{ExitCode::Corrupt, "not valid JSON"};
  }
  if (j.is_object() && j.contains("result") && j.contains("command") && j.contains("schema_version")) {
    j = j["result"];
  }
  if (j.is_array()) {
    if (j.size() != 1) {
      return j.empty() ? not_recognised() : several_records();
    }
    j = j[0];
  }
  const auto kind = json_record_kind(j);
  if (!kind) {
    return not_recognised();
  }
  out.root_type = std::string(root_type_name(*kind));
  BufferGuard fb;
  const ovt_status st = ovt_json_to_fb(j.dump().c_str(), out.root_type.c_str(), &fb.b);
  if (st != OVT_OK) {
    return DiffLoadError{from_status(st),
                         fmt::format("not a valid {} record: {}", out.root_type, ovt_status_string(st))};
  }
  out.fb.assign(fb.b.data, std::next(fb.b.data, static_cast<std::ptrdiff_t>(fb.b.size)));
  return std::nullopt;
}

Diagnostic input_error(const std::string& path, const std::string& why) {
  return Diagnostic{"Error", "CLI-0009", fmt::format("input '{}': {}", path, why), std::nullopt, ""};
}

struct Difference {
  std::string path;
  std::string a;
  std::string b;
};

// The differences of two records of one root type, from the JSON of ovt_fb_structural_diff.
ovt_status diff_records(const DiffRecord& a, const DiffRecord& b, std::vector<Difference>& out) {
  BufferGuard text;
  const ovt_status st =
      ovt_fb_structural_diff(a.fb.data(), a.fb.size(), b.fb.data(), b.fb.size(), a.root_type.c_str(), &text.b);
  if (st != OVT_OK) {
    return st;
  }
  const auto j =
      nlohmann::json::parse(std::string_view(reinterpret_cast<const char*>(text.b.data), text.b.size), nullptr, false);
  if (j.is_discarded() || !j.contains("differences")) {
    return OVT_E_INTERNAL;
  }
  for (const auto& d : j["differences"]) {
    out.push_back(Difference{d.value("path", ""), d.value("a", ""), d.value("b", "")});
  }
  return OVT_OK;
}

bool write_text(std::FILE* out, const std::vector<Difference>& diffs) {
  bool ok = true;
  for (const Difference& d : diffs) {
    const std::string line = d.path + ": " + d.a + " != " + d.b + "\n";
    ok = std::fwrite(line.data(), 1, line.size(), out) == line.size() && ok;
  }
  return std::fflush(out) == 0 && ok;
}

bool write_json(std::FILE* out, const Globals& g, const DiffOutcome& o, const std::string& root_type,
                const std::vector<Difference>& diffs) {
  Envelope env;
  env.command = kCommand;
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  return write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) {
    w.begin_object();
    w.key("root_type");
    w.string(root_type);
    w.key("differences");
    w.begin_array();
    for (const Difference& d : diffs) {
      w.begin_object();
      w.key("path");
      w.string(d.path);
      w.key("a");
      w.string(d.a);
      w.key("b");
      w.string(d.b);
      w.end_object();
    }
    w.end_array();
    w.end_object();
  });
}

}  // namespace

std::optional<DiffLoadError> load_diff_record(const std::string& path, DiffRecord& out) {
  std::vector<std::uint8_t> bytes;
  if (auto err = read_all(path, bytes)) {
    return err;
  }
  if (!inflate_if_zstd(bytes)) {
    return DiffLoadError{ExitCode::Corrupt, "not a valid zstd frame"};
  }
  const auto first = std::find_if(bytes.begin(), bytes.end(), [](std::uint8_t c) { return std::isspace(c) == 0; });
  if (first != bytes.end() && (*first == '{' || *first == '[')) {
    return load_json(bytes, out);
  }
  if (bytes.size() >= kFbStreamMagic.size() &&
      std::equal(kFbStreamMagic.begin(), kFbStreamMagic.end(), bytes.begin())) {
    return load_stream(bytes, out);
  }
  return load_binary(bytes, out);
}

std::optional<UsageIssue> check_diff_usage(const DumpArgs& args, const Globals& g) {
  const auto exclusive = [](const char* other) {
    return UsageIssue{"CLI-0006", fmt::format("options --diff and {} are mutually exclusive", other), kUsageCommand};
  };
  if (g.format == Format::Fb) {
    return exclusive("--format fb");
  }
  if (!args.file.empty()) {
    return exclusive("file");
  }
  if (args.md5) {
    return exclusive("--md5");
  }
  return std::nullopt;
}

DiffOutcome run_dump_diff(const DumpArgs& args, const Globals& g, std::FILE* out) {
  DiffOutcome o;
  std::array<DiffRecord, 2> rec;
  for (std::size_t i = 0; i < rec.size(); ++i) {
    if (const auto err = load_diff_record(args.diff.at(i), rec.at(i))) {
      o.code = err->code;
      o.diagnostics.push_back(input_error(args.diff.at(i), err->why));
      return o;
    }
  }
  std::vector<Difference> diffs;
  if (rec[0].root_type != rec[1].root_type) {
    diffs.push_back(Difference{"root_type", rec[0].root_type, rec[1].root_type});
  } else if (const ovt_status st = diff_records(rec[0], rec[1], diffs); st != OVT_OK) {
    o.code = from_status(st);
    o.diagnostics.push_back(input_error(
        args.diff[0], fmt::format("cannot be compared with '{}': {}", args.diff[1], ovt_status_string(st))));
    return o;
  }
  o.code = diffs.empty() ? ExitCode::Ok : ExitCode::Mismatch;
  const bool ok = g.format == Format::Json ? write_json(out, g, o, rec[0].root_type, diffs) : write_text(out, diffs);
  o.diagnostics_written = g.format == Format::Json;
  o.write_failed = !ok;
  return o;
}

}  // namespace ovt::cli::cmd
