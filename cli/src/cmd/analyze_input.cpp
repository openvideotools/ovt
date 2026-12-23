// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521b: `--validate` and its stored inputs, `--yuview-types` (chapter 12 §12.2.8). See analyze_input.h.
// SPEC-ASSUMPTION(#1401): the stored inputs (ruling 7999777031 points 1 and 7) and the --yuview-types grammar
// (point 6).

#include "cmd/analyze_input.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cmd/record_io.h"  // inflate_if_zstd
#include "output/fb_writer.h"
#include "ovt/io.h"
#include "ovt/validate.h"

namespace ovt::cli::cmd {

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kPrefix = 4;  // the uoffset_t of a size prefix
constexpr std::array<std::uint8_t, 4> kZstdMagic = {0x28, 0xB5, 0x2F, 0xFD};
constexpr std::string_view kRecordId = "OVTA";

struct BufferFree {
  ovt_Buffer b{nullptr, 0};
  BufferFree() = default;
  BufferFree(const BufferFree&) = delete;
  BufferFree& operator=(const BufferFree&) = delete;
  BufferFree(BufferFree&&) = delete;
  BufferFree& operator=(BufferFree&&) = delete;
  ~BufferFree() { ovt_buffer_free(&b); }
};

std::string_view identifier_at(std::span<const std::uint8_t> bytes, std::size_t offset) {
  if (bytes.size() < offset + kPrefix) {
    return {};
  }
  return {reinterpret_cast<const char*>(bytes.subspan(offset).data()), kPrefix};
}

bool starts_with(std::span<const std::uint8_t> bytes, std::span<const std::uint8_t> magic) {
  return bytes.size() >= magic.size() && std::equal(magic.begin(), magic.end(), bytes.begin());
}

DiffLoadError not_recognised() {
  return DiffLoadError{ExitCode::Unsupported, "not a recognised record"};
}

// A size-prefixed FrameAnalysis rebuilt as a plain buffer (object API), so that every stored record reaches the
// writers in one form. Nullopt when the bytes do not verify: the validator then reports V-001 for them.
std::optional<Bytes> plain_record(std::span<const std::uint8_t> prefixed) {
  flatbuffers::Verifier v(prefixed.data(), prefixed.size());
  if (!v.VerifySizePrefixedBuffer<fb::FrameAnalysis>(fb::FrameAnalysisIdentifier())) {
    return std::nullopt;
  }
  const std::unique_ptr<fb::FrameAnalysisT> t(
      flatbuffers::GetSizePrefixedRoot<fb::FrameAnalysis>(prefixed.data())->UnPack());
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, t.get()), fb::FrameAnalysisIdentifier());
  return Bytes(fbb.GetBufferPointer(), std::next(fbb.GetBufferPointer(), static_cast<std::ptrdiff_t>(fbb.GetSize())));
}

// An `fb` stream (§12.1.4): the magic, the CliEnvelope record, then FrameAnalysis records.
std::optional<DiffLoadError> split_stream(std::span<const std::uint8_t> bytes, StoredInput& out) {
  std::size_t pos = kFbStreamMagic.size();
  bool envelope = false;
  while (pos < bytes.size()) {
    if (bytes.size() - pos < kPrefix) {
      return not_recognised();
    }
    std::uint32_t size = 0;
    std::memcpy(&size, bytes.subspan(pos).data(), kPrefix);  // little-endian on every supported platform
    if (bytes.size() - pos - kPrefix < size) {
      return not_recognised();
    }
    const std::span<const std::uint8_t> rec = bytes.subspan(pos, kPrefix + size);
    pos += kPrefix + size;
    if (!envelope) {
      if (identifier_at(rec, 2 * kPrefix) != kEnvelopeIdentifier) {
        return not_recognised();
      }
      envelope = true;
      continue;
    }
    if (identifier_at(rec, 2 * kPrefix) != kRecordId) {
      return not_recognised();
    }
    // A record that does not verify is kept as it is (still size-prefixed): only the validator reads it.
    auto plain = plain_record(rec);
    out.records.push_back(plain ? std::move(*plain) : Bytes(rec.begin(), rec.end()));
  }
  return envelope ? std::nullopt : std::optional<DiffLoadError>(not_recognised());
}

std::optional<DiffLoadError> read_file(const fs::path& path, Bytes& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    return DiffLoadError{ExitCode::Io, std::make_error_code(std::errc::no_such_file_or_directory).message()};
  }
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  if (f.bad()) {
    return DiffLoadError{ExitCode::Io, std::make_error_code(std::errc::io_error).message()};
  }
  return std::nullopt;
}

// One record file: any form `ovt dump --diff` reads, as long as it is a FrameAnalysis.
std::optional<DiffLoadError> load_record_file(const fs::path& path, Bytes& out) {
  DiffRecord rec;
  if (auto err = load_diff_record(path.string(), rec)) {
    return err;
  }
  if (rec.root_type != "ovt.fb.FrameAnalysis") {
    return not_recognised();
  }
  out = std::move(rec.fb);
  return std::nullopt;
}

bool is_record_file(const fs::directory_entry& e) {
  const std::string name = e.path().filename().string();
  const auto ends = [&](std::string_view s) { return name.size() > s.size() && name.ends_with(s); };
  return e.is_regular_file() && (ends(".fa") || ends(".fa.zst"));
}

// 64 lowercase hex digits as 32 bytes (the cache entry's directory name, §6.7.1).
std::optional<std::array<std::uint8_t, 32>> hash_of_hex(std::string_view hex) {
  if (hex.size() != 64) {
    return std::nullopt;
  }
  std::array<std::uint8_t, 32> h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    const std::string_view pair = hex.substr(2 * i, 2);
    if (!std::ranges::all_of(pair, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
      return std::nullopt;
    }
    std::from_chars(pair.data(), std::next(pair.data(), 2), h[i], 16);
  }
  return h;
}

// #1401 point 7: the directory name when it equals meta.json's source_hash, else index.fb's StreamIndex.source_hash.
std::optional<std::array<std::uint8_t, 32>> entry_hash(const fs::path& dir, const Bytes& index) {
  std::error_code ec;
  const std::string name = fs::absolute(dir, ec).lexically_normal().filename().string();
  if (auto h = hash_of_hex(name)) {
    std::ifstream meta(dir / "meta.json");
    const nlohmann::json j = nlohmann::json::parse(meta, nullptr, false);
    if (!j.is_discarded() && j.is_object() && j.contains("source_hash") && j["source_hash"].is_string() &&
        j["source_hash"].get<std::string>() == name) {
      return h;
    }
  }
  if (!index.empty()) {
    flatbuffers::Verifier v(index.data(), index.size());
    if (v.VerifyBuffer<fb::StreamIndex>(nullptr)) {
      const auto* sh = flatbuffers::GetRoot<fb::StreamIndex>(index.data())->source_hash();
      if (sh != nullptr && sh->size() == 32) {
        std::array<std::uint8_t, 32> h{};
        std::copy(sh->begin(), sh->end(), h.begin());
        return h;
      }
    }
  }
  return std::nullopt;
}

std::optional<std::int64_t> decode_index_of(const Bytes& record) {
  flatbuffers::Verifier v(record.data(), record.size());
  if (!v.VerifyBuffer<fb::FrameAnalysis>(fb::FrameAnalysisIdentifier())) {
    return std::nullopt;
  }
  const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(record.data());
  if (fa->frame() == nullptr || fa->frame()->id() == nullptr) {
    return std::nullopt;
  }
  return fa->frame()->id()->decode_index();
}

// Any directory but a cache entry: records by their own decode index (#1401 1d); those without one keep file order
// after the rest. Two records with one decode index are CLI-0009.
std::optional<DiffLoadError> order_by_decode_index(std::vector<Bytes>& records) {
  std::vector<std::pair<std::int64_t, std::size_t>> keys;
  keys.reserve(records.size());
  for (std::size_t i = 0; i < records.size(); ++i) {
    keys.emplace_back(decode_index_of(records[i]).value_or(std::numeric_limits<std::int64_t>::max()), i);
  }
  std::ranges::stable_sort(keys, {}, [](const auto& k) { return k.first; });
  for (std::size_t i = 1; i < keys.size(); ++i) {
    if (keys[i].first == keys[i - 1].first && keys[i].first != std::numeric_limits<std::int64_t>::max()) {
      return DiffLoadError{ExitCode::Unsupported, fmt::format("two records with decode_index {}", keys[i].first)};
    }
  }
  std::vector<Bytes> sorted;
  sorted.reserve(records.size());
  for (const auto& k : keys) {
    sorted.push_back(std::move(records[k.second]));
  }
  records = std::move(sorted);
  return std::nullopt;
}

std::optional<DiffLoadError> load_directory(const fs::path& dir, StoredInput& out) {
  std::error_code ec;
  const bool entry = fs::is_directory(dir / "frames", ec);
  const fs::path frames = entry ? dir / "frames" : dir;
  if (entry && fs::exists(dir / "index.fb", ec)) {
    DiffRecord idx;
    if (!load_diff_record((dir / "index.fb").string(), idx) && idx.root_type == "ovt.fb.StreamIndex") {
      out.index = std::move(idx.fb);
    }
  }
  if (entry) {
    out.source_hash = entry_hash(dir, out.index);
  }
  std::vector<fs::path> files;
  for (const fs::directory_entry& e : fs::directory_iterator(frames, ec)) {
    if (is_record_file(e)) {
      files.push_back(e.path());
    }
  }
  if (ec) {
    return DiffLoadError{ExitCode::Io, ec.message()};
  }
  std::ranges::sort(files);
  for (const fs::path& p : files) {
    Bytes rec;
    if (auto err = load_record_file(p, rec)) {
      out.bad_members.push_back(fmt::format("{}: {}", p.filename().string(), err->why));  // #1401 1b
      continue;
    }
    out.records.push_back(std::move(rec));
  }
  return entry ? std::nullopt : order_by_decode_index(out.records);
}

std::string lower(std::string_view s) {
  std::string l(s);
  std::ranges::transform(l, l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return l;
}

// One --yuview-types item: a numeric id or a §6.8.2 name (core/src/model/yuview_csv.cpp kTypeNames; ids 23.. are
// OVT_BlockGrid_<BlockKind>).
std::optional<std::uint16_t> yuview_type_id(std::string_view item) {
  static constexpr std::array<std::string_view, 23> kNames = {
      "PredMode",   "QP",         "IntraModeY", "IntraModeC",    "MV0",           "MV1",  "Ref0",  "Ref1",
      "TxLog2W",    "TxLog2H",    "TxType",     "Cbf",           "BitsX8",        "Skip", "Level", "PartitionId",
      "DeblockBsV", "DeblockBsH", "FilterIdx",  "PartitionType", "MergeOrDirect", "MVD0", "MVD1"};
  constexpr std::string_view kGrid = "blockgrid_";
  const char* last = std::next(item.data(), static_cast<std::ptrdiff_t>(item.size()));
  std::uint16_t id = 0;
  if (const auto [end, ec] = std::from_chars(item.data(), last, id);
      !item.empty() && ec == std::errc() && end == last) {
    // Ids beyond §6.8.2 (the names, then OVT_BlockGrid_MB .. OVT_BlockGrid_TXB) are unknown types.
    constexpr auto kCount = kNames.size() + static_cast<std::size_t>(fb::BlockKind::TXB) + 1;
    return id < kCount ? std::optional<std::uint16_t>(id) : std::nullopt;
  }
  std::string name = lower(item);
  if (name.starts_with("ovt_")) {
    name.erase(0, 4);
  }
  const auto* const it = std::ranges::find(kNames, name, [](std::string_view n) { return lower(n); });
  if (it != kNames.end()) {
    return static_cast<std::uint16_t>(std::distance(kNames.begin(), it));
  }
  if (!name.starts_with(kGrid)) {
    return std::nullopt;
  }
  const std::string kind = name.substr(kGrid.size());
  for (auto k = static_cast<int>(fb::BlockKind::MIN); k <= static_cast<int>(fb::BlockKind::TXB); ++k) {
    if (lower(fb::EnumNameBlockKind(static_cast<fb::BlockKind>(k))) == kind) {
      return static_cast<std::uint16_t>(kNames.size() + static_cast<std::size_t>(k));
    }
  }
  return std::nullopt;
}

}  // namespace

Validation validate_record(std::span<const std::uint8_t> record, const std::uint8_t* expected_hash) {
  Validation v;
  BufferFree list;
  v.status = ovt_validate_frame_analysis(record.data(), record.size(), expected_hash, -1, &list.b);
  if (v.status != OVT_OK || list.b.data == nullptr) {
    return v;
  }
  flatbuffers::Verifier verifier(list.b.data, list.b.size);
  if (!verifier.VerifyBuffer<fb::DiagnosticList>(nullptr)) {
    v.status = OVT_E_INTERNAL;
    return v;
  }
  const auto* dl = flatbuffers::GetRoot<fb::DiagnosticList>(list.b.data);
  if (dl->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *dl->diagnostics()) {
      v.error = v.error || d->severity() == fb::Severity::Error || d->severity() == fb::Severity::Fatal;
      v.found.emplace_back(d->UnPack());
    }
  }
  return v;
}

bool is_stored_input(const std::string& path) {
  std::error_code ec;
  if (fs::is_directory(path, ec)) {
    return true;
  }
  std::ifstream f(path, std::ios::binary);
  std::array<std::uint8_t, 12> head{};
  f.read(reinterpret_cast<char*>(head.data()), head.size());
  const std::span<const std::uint8_t> got(head.data(), static_cast<std::size_t>(f.gcount()));
  return starts_with(got, kZstdMagic) || starts_with(got, kFbStreamMagic) || identifier_at(got, kPrefix) == kRecordId ||
         identifier_at(got, 2 * kPrefix) == kRecordId;
}

std::optional<DiffLoadError> load_stored_input(const std::string& path, StoredInput& out) {
  std::error_code ec;
  if (fs::is_directory(path, ec)) {
    return load_directory(path, out);
  }
  Bytes bytes;
  if (auto err = read_file(path, bytes)) {
    return err;
  }
  if (!inflate_if_zstd(bytes)) {
    return DiffLoadError{ExitCode::Corrupt, "not a valid zstd frame"};
  }
  if (starts_with(bytes, kFbStreamMagic)) {
    return split_stream(bytes, out);
  }
  Bytes rec;
  if (auto err = load_record_file(path, rec)) {
    return err;
  }
  out.records.push_back(std::move(rec));
  return std::nullopt;
}

RecordCodec record_codec(std::span<const std::uint8_t> record) {
  RecordCodec rc;
  flatbuffers::Verifier v(record.data(), record.size());
  if (!v.VerifyBuffer<fb::FrameAnalysis>(fb::FrameAnalysisIdentifier())) {
    return rc;
  }
  rc.verified = true;
  const auto* fa = flatbuffers::GetRoot<fb::FrameAnalysis>(record.data());
  // The validator's rule (§6.9 implementation note): blocks[1].kind, else the codec tables' type names.
  if (const auto* blocks = fa->blocks(); blocks != nullptr && blocks->size() >= 2) {
    rc.has_blocks = true;
    switch (blocks->Get(1)->kind()) {
      case fb::BlockKind::MB:
        rc.codec = fb::Codec::H264;
        break;
      case fb::BlockKind::CTU:
        rc.codec = fb::Codec::H265;
        break;
      case fb::BlockKind::SB:
        rc.codec = fb::Codec::AV1;
        break;
      default:
        break;
    }
    return rc;
  }
  const auto from_name = [](const flatbuffers::String* s) {
    const std::string_view name = s == nullptr ? std::string_view() : s->string_view();
    if (name.starts_with("Avc")) {
      return fb::Codec::H264;
    }
    if (name.starts_with("Hevc")) {
      return fb::Codec::H265;
    }
    if (name.starts_with("Av1")) {
      return fb::Codec::AV1;
    }
    return fb::Codec::Unknown;
  };
  rc.codec = from_name(fa->filter_params_type());
  if (rc.codec == fb::Codec::Unknown && fa->frame() != nullptr) {
    rc.codec = from_name(fa->frame()->ref_state_type());
  }
  return rc;
}

std::optional<std::string> parse_yuview_types(const std::vector<std::string>& lists, std::vector<std::uint16_t>& out) {
  for (const std::string& list : lists) {
    std::size_t pos = 0;
    while (pos <= list.size()) {
      const std::size_t comma = std::min(list.find(',', pos), list.size());
      const std::string_view item = std::string_view(list).substr(pos, comma - pos);
      pos = comma + 1;
      const auto id = yuview_type_id(item);
      if (!id) {
        return std::string(item);
      }
      out.push_back(*id);
    }
  }
  return std::nullopt;
}

}  // namespace ovt::cli::cmd
