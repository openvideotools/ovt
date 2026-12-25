// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The raw YUV / Y4M FrameSource (WI-3.322; SPEC-ASSUMPTION(#1389)). See frame_source.h.

#include "metrics/host/frame_source.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <new>
#include <utility>

#include "container/raw_frames.h"
#include "ovt/cxx/io/random_access_file.hpp"

namespace ovt::metrics {

namespace {

class RawFrameSource final : public FrameSource {
 public:
  RawFrameSource(std::unique_ptr<io::RandomAccessFile> file, std::unique_ptr<container::raw::RawFrames> frames)
      : file_(std::move(file)), frames_(std::move(frames)) {
    const auto& r = frames_->info();
    info_.kind = r.y4m ? InputKind::Y4m : InputKind::Raw;
    info_.width = r.width;
    info_.height = r.height;
    info_.fps_num = r.fps_num;
    info_.fps_den = r.fps_den;
    info_.rate_assumed = r.rate_assumed;
    info_.frame_count = r.frame_count;
    info_.chroma_format = r.chroma_format;
    info_.bit_depth = r.bit_depth;
    info_.colour_known = r.colour_known;
    color_.struct_size = sizeof(ovt_ColorDescription);
    color_.primaries = r.primaries;
    color_.transfer = r.transfer;
    color_.matrix = r.matrix;
    color_.full_range = r.full_range ? 1 : 0;
    color_.chroma_siting = r.chroma_siting;
    color_.chroma_format = r.chroma_format;
    color_.bit_depth = r.bit_depth;
  }

  [[nodiscard]] const FrameSourceInfo& info() const noexcept override { return info_; }

  [[nodiscard]] Result<StreamTiming> timing() const override {
    StreamTiming t;
    try {
      t.pts_seconds.reserve(static_cast<size_t>(info_.frame_count));
      for (uint64_t i = 0; i < info_.frame_count; ++i) {
        t.pts_seconds.push_back(pts_of(i));
      }
    } catch (const std::bad_alloc&) {
      return Result<StreamTiming>::error(OVT_E_NOMEM, "out of memory");
    }
    return Result<StreamTiming>::ok(std::move(t));
  }

  [[nodiscard]] Result<SourcePicture> picture(uint64_t index) override {
    auto raw = frames_->picture(index);
    if (!raw) {
      return Result<SourcePicture>::error(raw.status(), raw.message());
    }
    auto owned = std::make_shared<container::raw::RawPicture>(std::move(raw).value());
    SourcePicture out;
    out.id = {static_cast<int32_t>(std::min<uint64_t>(index, INT32_MAX)),
              static_cast<int32_t>(std::min<uint64_t>(index, INT32_MAX))};
    out.pts_seconds = pts_of(index);
    out.clamped_samples = owned->clamped_samples;
    PictureView& v = out.view;
    for (int p = 0; p < owned->planes(); ++p) {
      const auto i = static_cast<size_t>(p);
      v.data[i] = owned->plane(p);
      v.stride[i] = owned->stride(p);
      v.plane_w[i] = owned->plane_w[i];
      v.plane_h[i] = owned->plane_h[i];
    }
    v.width = owned->width;
    v.height = owned->height;
    v.chroma_format = owned->chroma_format;
    v.bit_depth = owned->bit_depth;
    v.sample_bytes = owned->sample_bytes;
    v.color = color_;
    out.owner = std::move(owned);
    return Result<SourcePicture>::ok(std::move(out));
  }

 private:
  [[nodiscard]] double pts_of(uint64_t index) const noexcept {
    return static_cast<double>(index) * info_.fps_den / info_.fps_num;
  }

  std::unique_ptr<io::RandomAccessFile> file_;
  std::unique_ptr<container::raw::RawFrames> frames_;
  FrameSourceInfo info_;
  ovt_ColorDescription color_{};
};

bool ends_with_ci(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() &&
         std::equal(suffix.begin(), suffix.end(), s.end() - static_cast<std::ptrdiff_t>(suffix.size()),
                    [](char a, char b) { return std::tolower(static_cast<unsigned char>(b)) == a; });
}

}  // namespace

Result<std::unique_ptr<FrameSource>> open_raw_frame_source(std::string_view path, std::string_view raw_format) {
  using R = Result<std::unique_ptr<FrameSource>>;
  std::unique_ptr<io::RandomAccessFile> file;
  try {
    file = io::RandomAccessFile::open(path);
  } catch (const io::IoError& e) {
    return R::error(OVT_E_IO, e.what());
  }
  auto frames = container::raw::RawFrames::open(*file, raw_format);
  if (!frames) {
    return R::error(frames.status(), frames.message());
  }
  return R::ok(std::make_unique<RawFrameSource>(std::move(file), std::move(frames).value()));
}

bool looks_raw(std::string_view path) {
  if (ends_with_ci(path, ".yuv") || ends_with_ci(path, ".raw") || ends_with_ci(path, ".y4m")) {
    return true;
  }
  try {
    const auto file = io::RandomAccessFile::open(path);
    std::array<uint8_t, 9> head{};
    return file->read(0, head.size(), head.data()) == head.size() && std::memcmp(head.data(), "YUV4MPEG2", 9) == 0;
  } catch (const io::IoError&) {
    return false;
  }
}

}  // namespace ovt::metrics
