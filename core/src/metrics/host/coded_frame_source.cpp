// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The coded FrameSource (chapter 9 §9.2.3 Probing; WI-3.321). See coded_frame_source.h.

#include "metrics/host/coded_frame_source.h"

#include "metrics/pool/grouping.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::metrics {

namespace {

struct FileClose {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
};
struct ContainerClose {
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
};
struct StreamClose {
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
};
struct DecoderClose {
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
};
struct PictureRelease {
  void operator()(ovt_Picture* p) const noexcept { ovt_picture_release(p); }
};

template <typename T>
Result<T> failed(ovt_status st, const std::string& what, const std::string& path) {
  return Result<T>::error(st, what + " '" + path + "': " + ovt_status_string(st));
}

// One display slot of the StreamIndex.
struct Slot {
  ovt_FrameId id{0, 0};
  double pts_seconds = 0.0;
  bool is_rap = false;
};

class CodedFrameSource final : public FrameSource {
 public:
  CodedFrameSource() = default;
  CodedFrameSource(const CodedFrameSource&) = delete;
  CodedFrameSource& operator=(const CodedFrameSource&) = delete;
  CodedFrameSource(CodedFrameSource&&) = delete;
  CodedFrameSource& operator=(CodedFrameSource&&) = delete;
  ~CodedFrameSource() override {
    // The decoder reads the stream, the stream the container, the container the file: close in that order.
    last_.reset();
    decoder_.reset();
    stream_.reset();
    container_.reset();
    file_.reset();
  }

  Result<void> open(const std::string& path, int track, ovt_Job* cancel) {
    path_ = path;
    ovt_File* f = nullptr;
    if (const ovt_status st = ovt_file_open(path.c_str(), &f); st != OVT_OK) {
      return failed<void>(st, "cannot open", path);
    }
    file_.reset(f);
    ovt_Container* c = nullptr;
    if (const ovt_status st = ovt_container_open(f, &c); st != OVT_OK) {
      return failed<void>(st, "cannot read the container of", path);
    }
    container_.reset(c);
    ovt_Stream* s = nullptr;
    if (const ovt_status st = ovt_stream_open(c, track, &s); st != OVT_OK) {
      return failed<void>(st, "no video track " + std::to_string(track) + " in", path);
    }
    stream_.reset(s);
    ovt_Buffer index{nullptr, 0};
    if (const ovt_status st = ovt_stream_build_index(s, cancel, &index); st != OVT_OK) {
      return failed<void>(st, "cannot index", path);
    }
    // The caller copy is not needed: the handle keeps its own (ovt_stream_index()). ovt_buffer_free() lives in ovt_core
    // only, outside the module objects, so the copy is released the way it does (new[] / delete[],
    // core/src/status.cpp).
    delete[] index.data;  // NOLINT(cppcoreguidelines-owning-memory)
    const ovt_Buffer kept = ovt_stream_index(s);
    flatbuffers::Verifier verifier(kept.data, kept.size);
    if (kept.data == nullptr || !verifier.VerifyBuffer<ovt::fb::StreamIndex>(nullptr)) {
      return Result<void>::error(OVT_E_INTERNAL, "the StreamIndex of '" + path + "' does not verify");
    }
    const auto* index_root = flatbuffers::GetRoot<ovt::fb::StreamIndex>(kept.data);
    read_slots(*index_root);
    tags_ = pool::frame_tags(*index_root);
    ovt_Decoder* d = nullptr;
    if (const ovt_status st = ovt_decoder_open(s, 0, &d); st != OVT_OK) {  // prefer_hw = 0 (§9.2.3)
      return failed<void>(st, "no software decoder for", path);
    }
    decoder_.reset(d);
    return Result<void>::ok();
  }

  [[nodiscard]] const FrameSourceInfo& info() const noexcept override { return info_; }

  [[nodiscard]] Result<StreamTiming> timing() const override {
    StreamTiming t;
    t.pts_seconds.reserve(slots_.size());
    for (const Slot& s : slots_) {
      t.pts_seconds.push_back(s.pts_seconds);
    }
    return Result<StreamTiming>::ok(std::move(t));
  }

  [[nodiscard]] std::vector<pool::FrameTag> frame_tags() const override { return tags_; }

  [[nodiscard]] std::vector<uint32_t> rap_display_indices() const override {
    std::vector<uint32_t> raps;
    for (size_t k = 0; k < slots_.size(); ++k) {
      if (slots_[k].is_rap) {
        raps.push_back(static_cast<uint32_t>(k));
      }
    }
    return raps;
  }

  [[nodiscard]] Result<SourcePicture> picture(uint64_t index) override {
    if (index >= slots_.size()) {
      return Result<SourcePicture>::error(
          OVT_E_INVALID_ARG, "display index " + std::to_string(index) + " is past the end of '" + path_ + "'");
    }
    if (last_ && last_index_ == index) {
      return make(last_, index);
    }
    // Decode forward, unless the target lies behind the decoder or further ahead than a seek is worth.
    constexpr uint64_t kSeekAhead = 256;
    if (index < next_index_ || index > next_index_ + kSeekAhead) {
      if (const ovt_status st = ovt_decoder_seek(decoder_.get(), static_cast<int>(index)); st != OVT_OK) {
        return failed<SourcePicture>(st, "cannot seek to frame " + std::to_string(index) + " of", path_);
      }
      next_index_ = index;
    }
    for (;;) {
      ovt_Picture* raw = nullptr;
      if (const ovt_status st = ovt_decoder_next(decoder_.get(), &raw); st != OVT_OK) {
        return failed<SourcePicture>(st, "cannot decode frame " + std::to_string(index) + " of", path_);
      }
      if (raw == nullptr) {
        return Result<SourcePicture>::error(
            OVT_E_CORRUPT, "'" + path_ + "' ended before frame " + std::to_string(index) + " was decoded");
      }
      const std::shared_ptr<ovt_Picture> pic(raw, PictureRelease{});
      const auto shown = static_cast<uint64_t>(pic->id.display_index < 0 ? 0 : pic->id.display_index);
      next_index_ = shown + 1;
      if (shown < index) {
        continue;
      }
      if (shown > index) {
        return Result<SourcePicture>::error(OVT_E_CORRUPT,
                                            "the decoder of '" + path_ + "' output no frame " + std::to_string(index));
      }
      last_ = pic;
      last_index_ = index;
      return make(pic, index);
    }
  }

 private:
  // The index times a stream without usable stream timing in the 1/1 frame-count base of §6.2.6 and says so with
  // SYN-GEN-0104. That base is a frame count, not a rate (#1537).
  static bool frame_count_base(const ovt::fb::StreamIndex& idx) {
    const auto* diags = idx.diagnostics();
    return diags != nullptr && std::ranges::any_of(*diags, [](const ovt::fb::Diagnostic* d) {
             return d->code() != nullptr && std::string_view(d->code()->c_str(), d->code()->size()) == "SYN-GEN-0104";
           });
  }

  void read_slots(const ovt::fb::StreamIndex& idx) {
    const bool counted = frame_count_base(idx);
    const auto* frames = idx.frames();
    const auto* order = idx.display_order();
    const size_t n = order != nullptr ? order->size() : 0;
    slots_.reserve(n);
    for (size_t k = 0; k < n; ++k) {
      const int32_t decode = order->Get(static_cast<flatbuffers::uoffset_t>(k));
      Slot s;
      s.id = {decode, static_cast<int32_t>(k)};
      // A frame with no timebase, or one in the index's frame-count base (an elementary stream without stream timing,
      // #1537), is timed at 25 fps, the raw reader's default, and the rate is marked assumed (#1394 point 5d: the job
      // then pairs by index).
      s.pts_seconds = static_cast<double>(k) / 25.0;
      if (frames != nullptr && decode >= 0 && static_cast<flatbuffers::uoffset_t>(decode) < frames->size()) {
        const ovt::fb::FrameInfo* fi = frames->Get(static_cast<flatbuffers::uoffset_t>(decode));
        s.is_rap = fi->is_rap();
        const bool counted_frame = counted && fi->timebase_num() == 1 && fi->timebase_den() == 1;
        if (fi->timebase_num() > 0 && fi->timebase_den() > 0 && !counted_frame) {
          s.pts_seconds = static_cast<double>(fi->pts()) * fi->timebase_num() / fi->timebase_den();
        } else {
          info_.rate_assumed = true;
        }
        if (k == 0) {
          const ovt::fb::Rect* crop = fi->crop();
          const ovt::fb::Rect* coded = fi->coded_size();
          const ovt::fb::Rect* size = crop != nullptr && crop->w() > 0 ? crop : coded;
          if (size != nullptr) {
            info_.width = static_cast<uint32_t>(size->w());
            info_.height = static_cast<uint32_t>(size->h());
          }
          info_.chroma_format = fi->chroma_format();
          info_.bit_depth = fi->bit_depth_luma();
        }
      }
      slots_.push_back(s);
    }
    info_.frame_count = slots_.size();
    StreamTiming t;
    for (const Slot& s : slots_) {
      t.pts_seconds.push_back(s.pts_seconds);
    }
    // FrameSourceInfo carries the rate as a fraction; the median rate (§9.3.4) rounded to 1/1000 fps is enough for it.
    if (const double fps = median_frame_rate(t); fps > 0.0) {
      info_.fps_num = static_cast<uint32_t>(std::lround(fps * 1000.0));
      info_.fps_den = 1000;
    }
    info_.colour_known = true;  // the decoder reports the signalled description; "unspecified" codes say the rest
  }

  [[nodiscard]] Result<SourcePicture> make(const std::shared_ptr<ovt_Picture>& pic, uint64_t index) const {
    Result<PictureView> view = picture_view(*pic);
    if (!view) {
      return Result<SourcePicture>::error(view.status(), view.message());
    }
    SourcePicture out;
    out.view = view.value();
    out.owner = pic;
    out.id = slots_.at(index).id;
    out.pts_seconds = slots_.at(index).pts_seconds;
    return Result<SourcePicture>::ok(std::move(out));
  }

  std::string path_;
  std::unique_ptr<ovt_File, FileClose> file_;
  std::unique_ptr<ovt_Container, ContainerClose> container_;
  std::unique_ptr<ovt_Stream, StreamClose> stream_;
  std::unique_ptr<ovt_Decoder, DecoderClose> decoder_;
  std::vector<Slot> slots_;
  FrameSourceInfo info_;
  std::shared_ptr<ovt_Picture> last_;
  uint64_t last_index_ = 0;
  std::vector<pool::FrameTag> tags_;  // §9.8.3 grouping input (WI-3.312)
  uint64_t next_index_ = 0;           // the display index the decoder outputs next
};

}  // namespace

Result<PictureView> picture_view(const ovt_Picture& p) {
  const ovt_PlaneView& y = p.planes[0];
  if (y.data == nullptr || y.width == 0 || y.height == 0 || p.chroma_format > 3 || y.bit_depth < 8 ||
      y.bit_depth > 16 || (y.sample_bytes != 1 && y.sample_bytes != 2) || (y.bit_depth > 8 && y.sample_bytes != 2)) {
    return Result<PictureView>::error(OVT_E_INVALID_ARG, "picture_view: malformed ovt_Picture");
  }
  PictureView v;
  v.width = y.width;
  v.height = y.height;
  v.chroma_format = p.chroma_format;
  v.bit_depth = y.bit_depth;
  v.sample_bytes = y.sample_bytes;
  // The conformance window as distances from each edge.
  if (p.crop_w > 0 && p.crop_h > 0 && p.crop_x >= 0 && p.crop_y >= 0 &&
      static_cast<uint64_t>(p.crop_x) + static_cast<uint64_t>(p.crop_w) <= y.width &&
      static_cast<uint64_t>(p.crop_y) + static_cast<uint64_t>(p.crop_h) <= y.height) {
    v.crop_left = static_cast<uint32_t>(p.crop_x);
    v.crop_top = static_cast<uint32_t>(p.crop_y);
    v.crop_right = y.width - static_cast<uint32_t>(p.crop_x + p.crop_w);
    v.crop_bottom = y.height - static_cast<uint32_t>(p.crop_y + p.crop_h);
  }
  v.color = p.color;
  for (uint8_t i = 0; i < v.planes(); ++i) {
    const ovt_PlaneView& pv = p.planes[i];  // NOLINT(*-constant-array-index): i < 3
    if (pv.data == nullptr || pv.sample_bytes != y.sample_bytes) {
      return Result<PictureView>::error(OVT_E_INVALID_ARG, "picture_view: missing or mismatched chroma plane");
    }
    v.data.at(i) = pv.data;
    v.stride.at(i) = static_cast<ptrdiff_t>(pv.stride_bytes);
    v.plane_w.at(i) = pv.width;
    v.plane_h.at(i) = pv.height;
  }
  return Result<PictureView>::ok(v);
}

Result<std::unique_ptr<FrameSource>> open_coded_frame_source(const std::string& path, int track, ovt_Job* cancel) {
  auto src = std::make_unique<CodedFrameSource>();
  if (const Result<void> r = src->open(path, track, cancel); !r) {
    return Result<std::unique_ptr<FrameSource>>::error(r.status(), r.message());
  }
  return Result<std::unique_ptr<FrameSource>>::ok(std::move(src));
}

Result<std::unique_ptr<FrameSource>> open_frame_source(const std::string& path, int track,
                                                       const std::string& raw_format, ovt_Job* cancel) {
  if (looks_raw(path)) {
    return open_raw_frame_source(path, raw_format);
  }
  return open_coded_frame_source(path, track, cancel);
}

}  // namespace ovt::metrics
