// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/index.h entry points (chapter 12 §12.3.8, WI-1.121): ovt_stream_open() / ovt_stream_close(),
// ovt_stream_codec(), ovt_stream_build_index(), ovt_stream_index() and ovt_stream_rap_before(). The stream reads
// its units straight from the container's file: an Annex B byte stream (H.264, H.265), a Section 5 or Annex B OBU
// stream, or IVF frames (AV1); WI-1.131 adds the samples of an ISOBMFF track and the libavformat packets of the
// formats without an own reader (index/unit_source.h). WI-1.125 runs the build under its ovt_Job (§7.4.6: cancellation,
// progress, the partial index of OVT_INDEX_ALLOW_PARTIAL) and adds ovt_stream_unit_syntax() (§7.4.5); WI-1.130 adds
// ovt_stream_unit_bytes(); WI-1.508 adds ovt_stream_extract() and ovt_stream_min_cvs_units() (index/extract.cpp,
// index/min_cvs.cpp). WI-1.240a implements ovt_stream_color() (color/stream_color.cpp, #1356).

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "color/stream_color.hpp"
#include "container/annexb.hpp"
#include "container/byte_service.h"
#include "container/container.hpp"
#include "container/format.hpp"
#include "container/ivf.hpp"
#include "container/obu.hpp"
#include "index/hrd_model.h"
#include "index/index_summary.h"
#include "index/lazy_syntax.h"
#include "index/source_hash.h"
#include "index/unit_source.h"
#include "io/ovt_file.hpp"
#include "jobs/job_internal.hpp"
#include "ovt/cxx/cancel.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt/hrd.h"
#include "ovt/index.h"
#include "ovt_model_generated.h"

namespace {

using ovt::api::Framing;

constexpr uint32_t kFourccAv01 = 0x31305641;        // "AV01", first byte in the low byte
constexpr size_t kSniffWindow = size_t{64} << 10U;  // parameter sets are looked for in the first 64 KiB

constexpr uint32_t kCheckEveryUnits = 256;            // §7.4.6: check_cancel every 256 units ...
constexpr std::chrono::milliseconds kCheckEvery{50};  // ... or 50 ms
constexpr uint32_t kClockEveryUnits = 16;             // how often the 50 ms rule looks at the clock
constexpr uint32_t kKnownIndexFlags = OVT_INDEX_ALLOW_PARTIAL;
constexpr uint64_t kBytesPerUnitGuess = 4096;         // records reserved per file byte before the build
constexpr uint64_t kMaxReserve = uint64_t{4} << 20U;  // ... at most 4 Mi records

namespace fb = ovt::fb;
namespace idx = ovt::index;
namespace syn = ovt::syntax;
using ovt::io::RandomAccessFile;

// Inside a catch handler: the status of the exception in flight, recorded as the thread's last error (§12.3.3).
ovt_status status_of_current_exception() noexcept {
  return ovt::api::record_current_exception("index");
}

// Resolves the stream's codec and framing; OVT_E_UNSUPPORTED for a format without a unit map. The elementary streams
// (annexb, obu, ivf) have one track, 0 (or -1, the FR-GEN-005 default); a container's track is resolved by its unit
// source (WI-1.131): ISOBMFF through the SampleTable, the Role B formats through libavformat packets (§8.1.1 rule 4).
ovt_status resolve(ovt_Container& container, int track_index, ovt_Stream& stream) {
  const RandomAccessFile& file = *container.file->file;
  const bool elementary = container.format == ovt::container::Format::AnnexB ||
                          container.format == ovt::container::Format::Obu ||
                          container.format == ovt::container::Format::Ivf;
  if (elementary && track_index > 0) {
    return OVT_E_INVALID_ARG;
  }
  switch (container.format) {
    case ovt::container::Format::AnnexB:
      stream.framing = Framing::AnnexB;
      stream.codec = ovt::container::annexb_stream_codec(file);
      return stream.codec == fb::Codec::Unknown ? OVT_E_UNSUPPORTED : OVT_OK;
    case ovt::container::Format::Obu: {
      const auto head = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), kSniffWindow)));
      // No FindingSink: this only picks the framing. The container open already put the detection's CNT-OBU-0002 on
      // the tree, and a second report here would repeat it (#1484).
      const auto detected = ovt::container::obu_detect(head.bytes, file.size());
      if (detected.framing == ovt::container::ObuFraming::NotAv1) {
        return OVT_E_UNSUPPORTED;
      }
      stream.framing =
          detected.framing == ovt::container::ObuFraming::AnnexB ? Framing::ObuAnnexB : Framing::ObuSection5;
      stream.codec = fb::Codec::AV1;
      return OVT_OK;
    }
    case ovt::container::Format::Ivf: {
      const auto ivf = ovt::container::ivf::parse(file);
      if (!ivf || ivf->header.fourcc != kFourccAv01) {
        return OVT_E_UNSUPPORTED;  // VP8 / VP9 have no unit parser
      }
      stream.framing = Framing::Ivf;
      stream.codec = fb::Codec::AV1;
      return OVT_OK;
    }
    case ovt::container::Format::Y4m:
    case ovt::container::Format::Raw:
      // §7.6.3 step 0 (WI-1.132, #1930) opens the decoder's raw path on a stream of a y4m or raw
      // container, so the stream opens (one track, codec Unknown, no unit map); the index stays OVT_E_UNSUPPORTED.
      if (track_index > 0) {
        return OVT_E_INVALID_ARG;
      }
      stream.framing = Framing::Raw;
      stream.codec = fb::Codec::Unknown;
      return OVT_OK;
    default: {
      // Spec (#953): only these container-backed streams report CNT-0001; the elementary ones above keep
      // their StreamIndex bytes.
      auto source = idx::open_unit_source(container, track_index);
      if (!source) {
        // The encrypted-track refusal (WI-1.224f) carries its CNT-0040 code in the message; CLI and Studio read it
        // back through ovt_last_error().
        if (source.status() == OVT_E_UNSUPPORTED && source.message().starts_with("CNT-0040")) {
          ovt::api::set_last_error("CNT-0040", source.message(), "chapter 8 §8.1.3");
        }
        return source.status();
      }
      stream.framing = Framing::Container;
      stream.codec = source.value()->codec();
      stream.source = std::move(source).value();
      return OVT_OK;
    }
  }
}

idx::UnitInput input_of(const syn::ScannedUnit& u, const idx::SampleTiming* timing) {
  idx::UnitInput in;
  in.file_offset = u.file_offset;
  in.bytes = u.bytes;
  in.prefix_span = u.prefix_span;
  in.sample_index = u.container_sample_index;
  in.timing = timing;
  in.temporal_unit_start = u.temporal_unit_start;
  return in;
}

// The §7.4.6 loop control around the builder: skips the units an earlier partial build already indexed, checks
// the cancel token every 256 units or 50 ms and reports progress in bytes of the file.
class Driver {
 public:
  Driver(idx::StreamIndexBuilder& builder, uint32_t skip, uint64_t total, ovt::jobs::Cancel& cancel,
         const ovt::jobs::Pool::ProgressSink& sink)
      : builder_(builder), skip_(skip), total_(total), cancel_(cancel), sink_(sink), last_(Clock::now()) {}

  void on_unit(const syn::ScannedUnit& u, const idx::SampleTiming* timing) {
    if (skip_ > 0) {
      --skip_;
      return;
    }
    builder_.add_unit(input_of(u, timing));
    ++count_;
    if (count_ % kCheckEveryUnits == 0 || (count_ % kClockEveryUnits == 0 && Clock::now() - last_ >= kCheckEvery)) {
      check(u.file_offset);
    }
  }
  // A scan diagnostic. The cancelled pass reported every diagnostic up to its last unit (the throw happens inside
  // on_unit, after add_unit), so the resumed pass drops those of the units it skips.
  void on_diag(const syn::ScanDiagnostic& d) {
    if (skip_ == 0) {
      builder_.add_scan_diagnostic(d);
    }
  }
  // A container unit source's diagnostic (CNT-0001, the splitter's CNT-9001..9003, IO-0001), dropped like on_diag.
  void on_source_diag(const idx::SourceDiagnostic& d) {
    if (skip_ == 0) {
      builder_.add_source_diagnostic(d.severity, d.code, d.message);
    }
  }

  // After the scan: the last chance to observe a cancellation before the index is finished.
  void end() {
    scan_complete_ = true;
    cancel_.throw_if_requested();
    sink_(ovt::jobs::Progress{total_, total_, "index"});
  }

  // Whether the scan ran to the end (a cancellation observed in end() leaves nothing to rescan).
  [[nodiscard]] bool scan_complete() const noexcept { return scan_complete_; }

 private:
  using Clock = std::chrono::steady_clock;

  void check(uint64_t done) {
    cancel_.throw_if_requested();
    sink_(ovt::jobs::Progress{done, total_, "index"});
    last_ = Clock::now();
  }

  idx::StreamIndexBuilder& builder_;
  uint32_t skip_;
  uint64_t total_;
  ovt::jobs::Cancel& cancel_;
  const ovt::jobs::Pool::ProgressSink& sink_;
  Clock::time_point last_;
  uint32_t count_ = 0;
  bool scan_complete_ = false;
};

// IVF: one sample per frame, pts = dts = the frame's timestamp in scale / rate seconds (chapter 6 §6.2.6). A
// frame cut off by the end of the file is IO-0001; the OBUs that are complete are still indexed.
void feed_ivf(const RandomAccessFile& file, Driver& driver) {
  const auto ivf = ovt::container::ivf::parse(file);
  if (!ivf) {
    return;
  }
  constexpr auto kMax = static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
  const ovt::container::ivf::Header& h = ivf->header;
  const bool timed = h.timebase_numerator != 0 && h.timebase_denominator != 0 && h.timebase_numerator <= kMax &&
                     h.timebase_denominator <= kMax;
  const auto on_diag = [&driver](const syn::ScanDiagnostic& d) { driver.on_diag(d); };
  for (size_t i = 0; i < ivf->frames.size(); ++i) {
    const ovt::container::ivf::Frame& fr = ivf->frames[i];
    const auto ts = static_cast<int64_t>(std::min<uint64_t>(fr.timestamp, std::numeric_limits<int64_t>::max()));
    const idx::SampleTiming timing{ts, ts, static_cast<int32_t>(h.timebase_numerator),
                                   static_cast<int32_t>(h.timebase_denominator)};
    if (fr.size < fr.declared_size) {
      driver.on_diag({"IO-0001",
                      "unexpected end of file at offset " + std::to_string(file.size()) + " (" +
                          std::to_string(fr.declared_size) + " bytes requested)",
                      fr.header_offset});
    }
    const auto payload = file.view(fr.payload_offset(), fr.size);
    syn::scan_obu_low_overhead(
        payload.bytes, fr.payload_offset(), static_cast<int64_t>(i), syn::ObuSpanKind::LengthDelimited,
        [&driver, &timing, timed](const syn::ScannedUnit& u) { driver.on_unit(u, timed ? &timing : nullptr); },
        on_diag);
  }
}

// §7.4.2 S1–S10 over the stream's units, under `cancel`. A cancellation throws ovt::Cancelled unless
// OVT_INDEX_ALLOW_PARTIAL is set: then the partial index comes back and the builder stays on the stream for the
// next call to resume from (§7.4.6). A build that runs to the end drops any such state.
flatbuffers::DetachedBuffer build(ovt_Stream& stream, ovt::jobs::Cancel& cancel,
                                  const ovt::jobs::Pool::ProgressSink& sink) {
  const RandomAccessFile& file = *stream.container->file->file;
  std::unique_ptr<ovt::api::ResumeState> resume = std::move(stream.resume);
  if (!resume) {
    resume = std::make_unique<ovt::api::ResumeState>();
    idx::BuilderOptions options;
    options.codec = stream.codec;
    options.lazy_after_frames = stream.lazy_after_frames;
    // §7.4.6 memory: records and index memory are reserved once, for one unit per 4 KiB of file (an untouched
    // reservation costs no resident memory; a stream of smaller units just grows them).
    options.expected_units =
        static_cast<size_t>(std::min<uint64_t>(file.size() / kBytesPerUnitGuess, kMaxReserve)) + 64;
    options.av1_annexb = stream.framing == Framing::ObuAnnexB;
    resume->builder = std::make_unique<idx::StreamIndexBuilder>(options);
  }
  idx::StreamIndexBuilder& builder = *resume->builder;
  Driver driver(builder, resume->units_fed, file.size(), cancel, sink);
  const auto on_unit = [&driver](const syn::ScannedUnit& u) { driver.on_unit(u, nullptr); };
  const auto on_diag = [&driver](const syn::ScanDiagnostic& d) { driver.on_diag(d); };
  try {
    if (resume->scan_complete) {
      driver.end();
      return builder.finish(idx::source_hash(file));
    }
    switch (stream.framing) {
      case Framing::AnnexB:
        syn::scan_annexb(file, on_unit, on_diag);
        break;
      case Framing::ObuSection5:
      case Framing::ObuAnnexB: {
        // One view of the whole stream: an OBU stream beyond what RandomAccessFile can view (2 GiB) is an IoError.
        const auto all = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), SIZE_MAX)));
        if (stream.framing == Framing::ObuAnnexB) {
          syn::scan_obu_annexb(all.bytes, 0, syn::kNoContainerSample, on_unit, on_diag);
        } else {
          syn::scan_obu_low_overhead(all.bytes, 0, syn::kNoContainerSample, syn::ObuSpanKind::Section5Stream, on_unit,
                                     on_diag);
        }
        break;
      }
      case Framing::Ivf:
        feed_ivf(file, driver);
        break;
      case Framing::Raw:  // not reached: ovt_stream_build_index() refuses the stream first
        break;
      case Framing::Container:
        stream.source->run([&driver](const syn::ScannedUnit& u, const idx::SampleTiming* t) { driver.on_unit(u, t); },
                           [&driver](const idx::SourceDiagnostic& d) { driver.on_source_diag(d); });
        break;
    }
    driver.end();
  } catch (const ovt::Cancelled&) {
    if ((stream.index_flags & OVT_INDEX_ALLOW_PARTIAL) == 0) {
      throw;
    }
    flatbuffers::DetachedBuffer partial = builder.finish_partial(idx::source_hash(file));
    resume->units_fed = builder.unit_count();
    resume->scan_complete = driver.scan_complete();
    stream.resume = std::move(resume);
    return partial;
  }
  return builder.finish(idx::source_hash(file));
}

// Installs a freshly built index on the stream and hands the caller its copy.
// The inverse of display_order[] (chapter 6 §6.2.5): display index per decode index, -1 for a frame that owns no
// display slot (a hidden AV1 frame, the second field of a pair). Built once per index so that
// ovt_stream_decode_to_display (#1361) is O(1) instead of a scan per call.
std::vector<int32_t> inverse_display_order(const fb::StreamIndex& index) {
  std::vector<int32_t> display_of(index.frames() == nullptr ? 0 : index.frames()->size(), -1);
  if (index.display_order() != nullptr) {
    const auto& order = *index.display_order();
    for (uint32_t d = 0; d < order.size(); ++d) {
      const int32_t decode_index = order.Get(d);
      if (decode_index >= 0 && static_cast<size_t>(decode_index) < display_of.size()) {
        display_of[static_cast<size_t>(decode_index)] = static_cast<int32_t>(d);
      }
    }
  }
  return display_of;
}

ovt_status install(ovt_Stream& stream, flatbuffers::DetachedBuffer index, ovt_Buffer* out_index) {
  if (out_index != nullptr) {  // a NULL out_index asks for no caller copy: the stream's own buffer is the only one
    const ovt_status st = ovt::api::make_buffer(index.data(), index.size(), out_index);
    if (st != OVT_OK) {
      return st;
    }
  }
  const auto& root = *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
  idx::RapMap raps(root);
  stream.index = std::move(index);
  stream.raps = std::move(raps);
  stream.display_of = inverse_display_order(root);
  stream.built = true;
  return OVT_OK;
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_stream_open(ovt_Container* container, int track_index, ovt_Stream** out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = nullptr;
  }
  if (container == nullptr || out == nullptr || container->file == nullptr || container->file->file == nullptr ||
      track_index < -1) {
    return OVT_E_INVALID_ARG;
  }
  try {
    auto stream = std::make_unique<ovt_Stream>();
    stream->container = container;
    const ovt_status st = resolve(*container, track_index, *stream);
    if (st != OVT_OK) {
      return st;
    }
    *out = stream.release();
    return OVT_OK;
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API uint8_t ovt_stream_codec(const ovt_Stream* stream) noexcept {
  return stream == nullptr ? uint8_t{0} : static_cast<uint8_t>(stream->codec);
}

OVT_API ovt_status ovt_stream_set_index_flags(ovt_Stream* stream, uint32_t flags) noexcept {
  ovt::api::clear_last_error();
  if (stream == nullptr || (flags & ~kKnownIndexFlags) != 0) {
    return OVT_E_INVALID_ARG;
  }
  stream->index_flags = flags;
  return OVT_OK;
}

OVT_API ovt_status ovt_stream_build_index(ovt_Stream* stream, ovt_Job* job, ovt_Buffer* out_index) noexcept {
  ovt::api::clear_last_error();
  if (out_index != nullptr) {
    *out_index = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (stream->framing == Framing::Raw) {
    return OVT_E_UNSUPPORTED;  // §7.6.3 step 0: Codec::Unknown has no StreamIndex; the SampleTable is the index
  }
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED, std::bad_alloc to OVT_E_NOMEM and anything else to
  // OVT_E_INTERNAL; the stream's own errors keep their codes.
  return ovt::jobs::run(job, "index", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink& sink) {
    try {
      return install(*stream, build(*stream, cancel, sink), out_index);
    } catch (const ovt::io::IoError& e) {
      return e.code;
    } catch (const idx::UnsupportedCodec&) {
      return OVT_E_UNSUPPORTED;
    }
  });
}

OVT_API ovt_Buffer ovt_stream_index(ovt_Stream* stream) noexcept {
  if (stream == nullptr || !stream->built) {
    return ovt_Buffer{nullptr, 0};
  }
  return ovt_Buffer{stream->index.data(), stream->index.size()};
}

// Spec rc119 (#1361): the §12.3.8 frame-level accessors (WI-1.125c). Before ovt_stream_build_index() the int
// functions return -1 and the two ovt_status functions OVT_E_INVALID_ARG with the last error "build the index first"
// (the #1148 rule of ovt_index_hrd_trace); out of range is OVT_E_INVALID_ARG / -1; a hidden frame has
// decode_to_display -1; the out buffers are canonical (§0.7.5) and deterministic. A partial index
// (OVT_INDEX_ALLOW_PARTIAL) exposes exactly the frames it holds.
namespace {

// The verified StreamIndex of a built stream; nullptr with the "build the index first" last error otherwise.
const fb::StreamIndex* built_index(const ovt_Stream* stream, std::string_view function) noexcept {
  if (stream == nullptr || !stream->built) {
    if (stream != nullptr) {
      ovt::api::set_last_error("", std::string(function) + ": build the index first", "chapter 12 §12.3.8");
    }
    return nullptr;
  }
  return flatbuffers::GetRoot<fb::StreamIndex>(stream->index.data());
}

// frames[decode_index] of a built stream, or nullptr when the stream is not built or the index is out of range.
const fb::FrameInfo* frame_at(const ovt_Stream* stream, int decode_index, std::string_view function) noexcept {
  const fb::StreamIndex* index = built_index(stream, function);
  if (index == nullptr) {
    return nullptr;
  }
  if (decode_index < 0 || index->frames() == nullptr ||
      static_cast<uint32_t>(decode_index) >= index->frames()->size()) {
    ovt::api::set_last_error("", std::string(function) + ": decode_index out of range", "chapter 12 §12.3.8");
    return nullptr;
  }
  return index->frames()->Get(static_cast<uint32_t>(decode_index));
}

}  // namespace

OVT_API ovt_status ovt_stream_index_summary(ovt_Stream* stream, ovt_Buffer* out) noexcept {
  return ovt::api::guarded("index", [&]() -> ovt_status {
    if (out != nullptr) {
      *out = ovt_Buffer{nullptr, 0};
    }
    const fb::StreamIndex* index = built_index(stream, "ovt_stream_index_summary");
    if (index == nullptr || out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> summary = idx::build_index_summary(*index);
    return ovt::api::make_buffer(summary.data(), summary.size(), out);
  });
}

OVT_API ovt_status ovt_stream_unit_bytes(ovt_Stream* stream, uint32_t unit_index, ovt_Buffer* out_raw,
                                         ovt_Buffer* out_rbsp) noexcept {
  ovt::api::clear_last_error();
  if (out_raw != nullptr) {
    *out_raw = ovt_Buffer{nullptr, 0};
  }
  if (out_rbsp != nullptr) {
    *out_rbsp = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr || !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  try {
    const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream->index.data());
    if (index.units() == nullptr || unit_index >= index.units()->size()) {
      return OVT_E_INVALID_ARG;
    }
    const fb::ByteSpan* span = index.units()->Get(unit_index)->file_span();
    if (span == nullptr) {
      return OVT_E_CORRUPT;
    }
    ovt::container::UnitCodec codec = ovt::container::UnitCodec::Other;
    switch (stream->codec) {
      case fb::Codec::H264:
        codec = ovt::container::UnitCodec::H264;
        break;
      case fb::Codec::H265:
        codec = ovt::container::UnitCodec::H265;
        break;
      case fb::Codec::AV1:
        codec = ovt::container::UnitCodec::Av1;
        break;
      default:
        break;
    }
    ovt::container::PageCache& cache = stream->container->bytes.cache(*stream->container->file->file);
    // On failure read_unit_bytes leaves the buffers empty; nothing is retained by the stream (D4).
    return ovt::container::read_unit_bytes(cache, codec, {span->offset(), span->length()}, out_raw, out_rbsp);
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API ovt_status ovt_stream_unit_syntax(ovt_Stream* stream, uint32_t unit_index, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr || out == nullptr || !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  try {
    const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream->index.data());
    if (index.units() == nullptr || unit_index >= index.units()->size()) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> tree = idx::reparse_unit_syntax(index, *stream->container->file->file, unit_index);
    return tree.empty() ? OVT_OK : ovt::api::make_buffer(tree.data(), tree.size(), out);
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API ovt_status ovt_stream_frame_info(ovt_Stream* stream, int decode_index, ovt_Buffer* out) noexcept {
  return ovt::api::guarded("index", [&]() -> ovt_status {
    if (out != nullptr) {
      *out = ovt_Buffer{nullptr, 0};
    }
    const fb::FrameInfo* frame = frame_at(stream, decode_index, "ovt_stream_frame_info");
    if (frame == nullptr || out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> info = idx::frame_info_buffer(*frame);
    return ovt::api::make_buffer(info.data(), info.size(), out);
  });
}

OVT_API int ovt_stream_frame_count(const ovt_Stream* stream) noexcept {
  return ovt::api::guarded_or("index", -1, [&]() -> int {
    const fb::StreamIndex* index = built_index(stream, "ovt_stream_frame_count");
    return index == nullptr ? -1 : index->frames() == nullptr ? 0 : static_cast<int>(index->frames()->size());
  });
}

OVT_API int ovt_stream_display_to_decode(const ovt_Stream* stream, int display_index) noexcept {
  return ovt::api::guarded_or("index", -1, [&]() -> int {
    const fb::StreamIndex* index = built_index(stream, "ovt_stream_display_to_decode");
    if (index == nullptr || display_index < 0 || index->display_order() == nullptr ||
        static_cast<uint32_t>(display_index) >= index->display_order()->size()) {
      return -1;
    }
    return index->display_order()->Get(static_cast<uint32_t>(display_index));
  });
}

OVT_API int ovt_stream_decode_to_display(const ovt_Stream* stream, int decode_index) noexcept {
  return ovt::api::guarded_or("index", -1, [&]() -> int {
    // display_of is the inverse of display_order[], built once per index in install(); a hidden frame maps to -1.
    if (built_index(stream, "ovt_stream_decode_to_display") == nullptr || decode_index < 0 ||
        static_cast<size_t>(decode_index) >= stream->display_of.size()) {
      return -1;
    }
    return stream->display_of[static_cast<size_t>(decode_index)];
  });
}

OVT_API int ovt_stream_rap_before(const ovt_Stream* stream, int decode_index) noexcept {
  return ovt::api::guarded_or(
      "index", -1, [&] { return stream == nullptr || !stream->built ? -1 : stream->raps.rap_before(decode_index); });
}

OVT_API ovt_status ovt_stream_color(ovt_Stream* stream, ovt_ColorDescription* out) noexcept {
  ovt::api::clear_last_error();
  if (stream == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (!stream->built) {
    ovt::api::set_last_error("", "build the index first", "chapter 12 §12.3.8");
    return OVT_E_INVALID_ARG;
  }
  try {
    return ovt::color::stream_color(*stream, *out);  // WI-1.240a
  } catch (...) {
    return status_of_current_exception();
  }
}

// ---- ovt/hrd.h (WI-4.112)
// --------------------------------------------------------------------------------------------

OVT_API ovt_status ovt_index_hrd_trace(ovt_Stream* stream, const ovt_HrdOptions* opts, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr || out == nullptr || !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  idx::HrdOptions options;
  if (opts != nullptr) {
    // D4 d: the first version of the struct is the whole struct; a reader compares struct_size before an appended
    // field. A caller from an older header passes a smaller struct_size, which is refused.
    if (opts->struct_size < sizeof(ovt_HrdOptions) || opts->sched_sel_idx < 0 ||
        opts->initial_removal_delay_override < -1) {
      return OVT_E_INVALID_ARG;
    }
    options.sched_sel_idx = opts->sched_sel_idx;
    options.nal_hrd = opts->nal_hrd != 0;
    options.initial_removal_delay_override = opts->initial_removal_delay_override;
  }
  if (stream->codec == fb::Codec::AV1) {
    return OVT_E_UNSUPPORTED;  // DEC-HRD-0001 (chapter 7 §7.4.8)
  }
  try {
    const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream->index.data());
    const std::vector<uint8_t> trace = idx::build_hrd_trace(index, *stream->container->file->file, options,
                                                            stream->framing == ovt::api::Framing::AnnexB);
    return ovt::api::make_buffer(trace.data(), trace.size(), out);
  } catch (const idx::HrdUnsupported&) {
    return OVT_E_UNSUPPORTED;  // SYN-HRD-0001
  } catch (...) {
    return status_of_current_exception();
  }
}

OVT_API void ovt_stream_close(ovt_Stream* stream) noexcept {
  delete stream;  // NOLINT(cppcoreguidelines-owning-memory): the handle was released to the C caller
}

}  // extern "C"
