// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See planes_dir.h (WI-2.521c).

#include "output/planes_dir.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <system_error>
#include <utility>

#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::cli {

namespace {

struct StageName {
  std::string_view name;
  std::uint8_t value;
};

// The `--stage` enum of §12.2.6; `presao` and `precdef` both map to PreSaoOrCdef.
constexpr std::array<StageName, 8> kStageNames = {{{"recon", 0},
                                                   {"pred", 1},
                                                   {"residual", 2},
                                                   {"predeblock", 3},
                                                   {"presao", 4},
                                                   {"precdef", 4},
                                                   {"prelr", 5},
                                                   {"coeffs", 6}}};

constexpr std::array<std::string_view, 3> kPlaneNames = {"y", "u", "v"};

std::string plane_name(std::uint8_t plane) {
  return plane < kPlaneNames.size() ? std::string(kPlaneNames[plane]) : fmt::format("p{}", plane);
}

std::string write_error(const std::filesystem::path& path, int err) {
  return fmt::format("cannot write '{}': {}", path.string(), std::system_category().message(err));
}

bool write_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes, std::string& error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (out) {
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.flush();
  }
  if (!out) {
    error = write_error(path, errno != 0 ? errno : EIO);
    return false;
  }
  return true;
}

}  // namespace

std::optional<std::uint8_t> plane_stage_value(std::string_view name) {
  const auto* const it = std::ranges::find(kStageNames, name, &StageName::name);
  return it == kStageNames.end() ? std::nullopt : std::optional<std::uint8_t>(it->value);
}

std::string_view plane_stage_name(std::uint8_t stage) {
  const auto* const it = std::ranges::find(kStageNames, stage, &StageName::value);
  return it == kStageNames.end() ? std::string_view() : it->name;
}

bool add_plane_stage(PlaneStages& stages, std::string_view name) {
  const auto* const it = std::ranges::find(kStageNames, name, &StageName::name);
  if (it == kStageNames.end()) {
    return false;
  }
  if (!stages.has(it->value)) {
    stages.names[it->value] = it->name;
  }
  stages.mask |= 1U << it->value;
  return true;
}

std::string plane_file_stem(std::int32_t decode_index, std::string_view stage, std::uint8_t plane) {
  return fmt::format("{:06}_{}_{}", decode_index, stage, plane_name(plane));
}

std::optional<std::vector<std::uint8_t>> PlanesDir::export_frame(ovt_Analysis* an, std::span<const std::uint8_t> record,
                                                                 std::int32_t decode_index, std::int32_t display_index,
                                                                 std::string& error) {
  if (!created_) {
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    if (ec) {
      error = write_error(dir_, ec.value());
      return std::nullopt;
    }
    created_ = true;
  }
  std::unique_ptr<fb::FrameAnalysisT> t(flatbuffers::GetRoot<fb::FrameAnalysis>(record.data())->UnPack());
  const unsigned chroma = t->frame ? t->frame->chroma_format : 0U;
  std::erase_if(t->planes, [&](const std::unique_ptr<fb::PlaneRefT>& p) {
    return !stages_.has(static_cast<std::uint8_t>(p->stage));
  });
  for (const std::unique_ptr<fb::PlaneRefT>& p : t->planes) {
    const auto stage = static_cast<std::uint8_t>(p->stage);
    const std::string stem = plane_file_stem(decode_index, stages_.names[stage], p->plane);
    struct BufferFree {
      ovt_Buffer b{nullptr, 0};
      ~BufferFree() { ovt_buffer_free(&b); }
    } copy;
    if (const ovt_status st = ovt_analysis_plane_copy(an, p->blob_id.c_str(), &copy.b); st != OVT_OK) {
      read_status_ = st;
      error = fmt::format("plane '{}' of decode index {} cannot be read: {}", p->blob_id, decode_index,
                          ovt_status_string(st));
      return std::nullopt;
    }
    const std::filesystem::path raw = dir_ / (stem + ".raw");
    if (!write_file(raw, std::span<const std::uint8_t>(copy.b.data, copy.b.size), error)) {
      return std::nullopt;
    }
    const std::string json = fmt::format(
        "{{\"decode_index\":{},\"display_index\":{},\"stage\":\"{}\",\"plane\":\"{}\",\"width\":{},\"height\":{},"
        "\"bit_depth\":{},\"sample_bytes\":{},\"signed\":{},\"chroma_format\":{}}}\n",
        decode_index, display_index, stages_.names[stage], plane_name(p->plane), p->width, p->height, p->bit_depth,
        p->sample_bytes, p->is_signed ? "true" : "false", chroma);
    const std::filesystem::path side = dir_ / (stem + ".json");
    if (!write_file(side,
                    std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(json.data()), json.size()),
                    error)) {
      return std::nullopt;
    }
    p->blob_id = stem + ".raw";
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::FrameAnalysis::Pack(fbb, t.get()), fb::FrameAnalysisIdentifier());
  return std::vector<std::uint8_t>(fbb.GetBufferPointer(),
                                   std::next(fbb.GetBufferPointer(), static_cast<std::ptrdiff_t>(fbb.GetSize())));
}

}  // namespace ovt::cli
