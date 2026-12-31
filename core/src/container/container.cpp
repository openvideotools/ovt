// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_container_* entry points (chapter 12 §12.3.7, chapter 08 §8.8; WI-1.200). open/close/tree/format/size
// work; everything the later work items own returns OVT_E_UNSUPPORTED. No exception leaves these functions
// (chapter 12 §12.3.1 rule 8).

#include "container/container.hpp"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "container/annexb.hpp"
#include "container/diagnostics.h"
#include "container/ebml/matroska_reader.hpp"
#include "container/isobmff/hdr_summary.h"
#include "container/isobmff/lazy.h"
#include "container/ivf.hpp"
#include "container/mpegts/ts_packets.hpp"
#include "container/mxf_placeholder.hpp"
#include "container/obu.hpp"
#include "container/rawyuv.hpp"
#include "container/split_types.hpp"
#include "container/tree_fb.hpp"
#include "container/virtual_file/manifest_open.hpp"
#include "container/virtual_file/virtual_file.hpp"
#include "container/y4m.hpp"
#include "io/ovt_file.hpp"
#include "jobs/job_internal.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace ovt::container {

namespace {
constexpr uint64_t kMaxItemBytes = uint64_t{1} << 30;  // ovt_container_item_bytes: one item at most 1 GiB

constexpr uint64_t kObuDetectWindow = uint64_t{64} * 1024;  // obu_detect() looks at the first 64 KiB (§8.6.4)

// Serialises an empty ContainerTree for the format (no root boxes, no tracks, no diagnostics): the tree of a reader
// that has none of its own.
std::vector<uint8_t> empty_tree(Format f) {
  flatbuffers::FlatBufferBuilder fbb;
  const auto name = fbb.CreateString(std::string(format_name(f)));
  fbb.Finish(ovt::fb::CreateContainerTree(fbb, name, 0, 0, 0));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

// The detection finding of a raw OBU stream (§8.6.4 step 3): CNT-OBU-0002 when both framings parse. It reads only the
// first 64 KiB, so the open stays cheap; the OBU reader is still the elementary-stream stub, so it is the tree's
// root-level diagnostic (#1484). The walk's CNT-OBU-0001/0003/0004 read every OBU header of the file and are not
// raised here.
std::vector<Finding> obu_findings(const io::RandomAccessFile& file) {
  std::vector<Finding> found;
  const FindingSink sink = [&found](const Finding& x) { found.push_back(x); };
  const auto head = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), kObuDetectWindow)));
  static_cast<void>(obu_detect(head.bytes, file.size(), sink));
  return found;
}

// Annex B and OBU elementary streams (§8.6.3, §8.6.4): a ContainerTree without boxes (no walk yet), and the single
// TrackInfo of §8.5 (#1554): index 0, track_id 1, handler Video, the stream's codec, timescale / duration /
// sample_count 0 and no codec_string (there is no sample entry). The tree lists that same track, so
// ovt_container_track_count() and tree.tracks agree as they do for every other reader (fuzz_isobmff_tree checks it;
// the stub that listed the track but not the tree aborted the fuzz-smoke lane). Nothing is decoded and no index is
// built.
// §8.6.3 / §8.6.4 (#1554, rc126): the single record of an elementary stream.
class ElementaryReader final : public Reader {
 public:
  ElementaryReader(Format format, fb::Codec codec, std::vector<Finding> findings)
      : format_(format), codec_(codec), findings_(std::move(findings)) {}
  [[nodiscard]] int track_count() const noexcept override { return 1; }
  [[nodiscard]] std::vector<uint8_t> tree() const override {
    flatbuffers::FlatBufferBuilder fbb;
    const auto name = fbb.CreateString(std::string(format_name(format_)));
    const std::array<flatbuffers::Offset<fb::TrackInfo>, 1> one = {track(fbb)};
    const auto tracks = fbb.CreateVector(one.data(), one.size());
    std::vector<flatbuffers::Offset<fb::Diagnostic>> diagnostics;
    diagnostics.reserve(findings_.size());
    for (const Finding& x : findings_) {
      diagnostics.push_back(treefb::diagnostic(fbb, x.code, x.message, x.file_offset));
    }
    const auto diags = diagnostics.empty() ? 0 : fbb.CreateVector(diagnostics);
    fbb.Finish(fb::CreateContainerTree(fbb, name, 0, tracks, diags));
    const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
    return {bytes.begin(), bytes.end()};
  }
  [[nodiscard]] std::vector<uint8_t> track_info(int track_index) const override {
    if (track_index != 0) {
      return {};
    }
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(track(fbb));
    const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
    return {bytes.begin(), bytes.end()};
  }

 private:
  [[nodiscard]] flatbuffers::Offset<fb::TrackInfo> track(flatbuffers::FlatBufferBuilder& fbb) const {
    const auto handler_fourcc = fbb.CreateString("vide");
    fb::TrackInfoBuilder tb(fbb);
    tb.add_index(0);
    tb.add_track_id(1);
    tb.add_handler(fb::HandlerType::Video);
    tb.add_handler_fourcc(handler_fourcc);
    tb.add_codec(codec_);
    tb.add_duration_seconds(-1.0);  // no container clock: unknown, not zero (#1669; the schema's -1)
    tb.add_enabled(true);
    tb.add_in_movie(true);
    return tb.Finish();
  }

  Format format_;
  fb::Codec codec_;
  std::vector<Finding> findings_;
};
}  // namespace

bool has_reader(Format f) noexcept {
  switch (f) {
    case Format::Isobmff:
    case Format::Ivf:
    case Format::Y4m:
    case Format::AnnexB:
    case Format::Obu:
    case Format::Raw:
    case Format::Mpegts:
    case Format::Mxf:  // libavformat-backed placeholder (WI-4.211)
    // Matroska: the container tree, tracks and sample table come from the EBML reader (WI-4.202e,
    // Spec rc122 (#1358)); the analysis path reads its units through the reader too (WI-4.215b).
    case Format::Ebml:
      return true;
    default:  // phase 4 formats and unknown
      return false;
  }
}

std::unique_ptr<Reader> make_reader(Format f, const io::RandomAccessFile& file, ovt_status* why) {
  if (why != nullptr) {
    *why = has_reader(f) ? OVT_E_CORRUPT : OVT_E_UNSUPPORTED;  // refined by the format readers
  }
  switch (f) {
    case Format::Ivf:
      return ivf::make_reader(file);
    case Format::Mpegts:
      return mpegts::make_reader(file);
    case Format::Y4m:
      return y4m::make_reader(file, why);
    case Format::Mxf:
      return mxf::make_reader(file, why);
    case Format::Isobmff:
      return isobmff::make_reader(file, why);
    case Format::Ebml:
      return ebml::make_reader(file, why);
    case Format::AnnexB:  // a tree without boxes until the format's reader lands; the track is there (#1554)
      return std::make_unique<ElementaryReader>(f, annexb_stream_codec(file), std::vector<Finding>{});
    case Format::Obu:
      return std::make_unique<ElementaryReader>(f, fb::Codec::AV1, obu_findings(file));
    case Format::Raw:
      if (why != nullptr) {
        *why = OVT_E_INVALID_ARG;  // headerless: the reader needs a format description (rawyuv.hpp)
      }
      return nullptr;
    default:
      return nullptr;
  }
}

namespace {

// A file the sniffer did not recognise whose first OBU is valid but for obu_has_size_field == 0 (and that no Annex B
// parse explains): rejected with CNT-OBU-0001 (Error) and OVT_E_UNSUPPORTED (§8.6.4 step 1, FR-CNT-012). The code
// reaches the caller as the last error, as CNT-RAW-0002 does.
void report_obu_without_size_field(const io::RandomAccessFile& file) {
  const auto head = file.view(0, static_cast<size_t>(std::min<uint64_t>(file.size(), kObuDetectWindow)));
  if (obu_detect(head.bytes, file.size()).missing_size_field) {
    const DiagInfo& info = diag(DiagCode::CNT_OBU_0001);
    ovt::api::set_last_error(
        info.code, "OBU at offset 0 has obu_has_size_field == 0 outside Annex B framing (undecodable)", info.spec_ref);
  }
}

ovt_status finish_container(ovt_File* file, Format f, std::unique_ptr<Reader> reader, ovt_Container** out) {
  auto tree = reader->tree();
  if (tree.empty()) {  // a reader without a tree of its own (none today: the elementary readers build theirs)
    tree = empty_tree(f);
  }
  *out = new ovt_Container{file, f, std::move(reader), std::move(tree), {}, false, {}, nullptr};
  return OVT_OK;
}

ovt_status make_container(ovt_File* file, Format f, ovt_Container** out) {
  // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks): false positive, the reader moves into the handle
  ovt_status why = OVT_E_UNSUPPORTED;
  auto reader = make_reader(f, *file->file, &why);
  if (!reader) {
    if (f == Format::Unknown) {
      report_obu_without_size_field(*file->file);
    }
    return why;  // OVT_E_CORRUPT: a reader exists, the bytes are not that format
  }
  return finish_container(file, f, std::move(reader), out);
}

}  // namespace

std::optional<uint64_t> Reader::sample_count(int track_index) const {
  const std::vector<uint8_t> info = track_info(track_index);
  if (info.empty()) {
    return std::nullopt;
  }
  flatbuffers::Verifier v(info.data(), info.size());
  if (!v.VerifyBuffer<fb::TrackInfo>(nullptr)) {
    return std::nullopt;
  }
  return flatbuffers::GetRoot<fb::TrackInfo>(info.data())->sample_count();
}

// SPEC-ASSUMPTION(#2114): the SampleTable's is_sync flags decide; the equivalence test checks them against the Cues.
std::optional<uint64_t> Reader::seek_sample(int track_index, uint64_t sample_index) const {
  const std::vector<uint8_t> bytes = sample_table(track_index, 0, 0);
  if (bytes.empty()) {
    return std::nullopt;
  }
  flatbuffers::Verifier v(bytes.data(), bytes.size());
  if (!v.VerifyBuffer<fb::SampleTable>(nullptr)) {
    return std::nullopt;
  }
  const fb::SampleTable& t = *flatbuffers::GetRoot<fb::SampleTable>(bytes.data());
  const uint64_t n = t.count();
  if (sample_index >= n) {
    return std::nullopt;
  }
  if (t.is_sync() == nullptr || t.is_sync()->size() < n) {
    return sample_index;  // no sync flags: every sample is a random-access point
  }
  for (uint64_t i = sample_index + 1; i-- > 0;) {
    if (t.is_sync()->Get(static_cast<flatbuffers::uoffset_t>(i)) != 0) {
      return i;
    }
  }
  return std::nullopt;
}

// The §12.3.7 slice rule of ovt_container_sample_table and ovt_container_encryption (Spec rc129 (#1671), ruled
// option A): `first` > the track's sample count is OVT_E_INVALID_ARG with the last error naming both numbers;
// `first` == the count is an empty view and OVT_OK; `count` past the end is clamped by the reader. Checked once,
// here, after the reader has answered, so that OVT_E_UNSUPPORTED (the format has no such view) keeps its one meaning
// and comes first.
ovt_status check_slice_start(const Reader& reader, int track_index, uint64_t first) {
  const std::optional<uint64_t> n = reader.sample_count(track_index);
  if (n && first > *n) {
    ovt::api::set_last_error(
        "", "first " + std::to_string(first) + " is past the track's " + std::to_string(*n) + " samples",
        "chapter 12 §12.3.7");
    return OVT_E_INVALID_ARG;
  }
  return OVT_OK;
}

ovt_status status_of_current_exception() noexcept {
  // Also records the exception as the thread's last error (chapter 12 §12.3.3, WI-1.511).
  return ovt::api::record_current_exception("container");
}

}  // namespace ovt::container

extern "C" {

OVT_API ovt_status ovt_container_open(ovt_File* file, ovt_Container** out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = nullptr;
  }
  if (file == nullptr || file->file == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  try {
    const auto format = ovt::container::sniff(*file->file);
    if (format == ovt::container::Format::Raw) {
      return OVT_E_INVALID_ARG;  // headerless: the geometry is required (open_format), §8.6.6
    }
    return ovt::container::make_container(file, format, out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_open_format(ovt_File* file, const char* format, const char* raw_format,
                                             const char* codec_hint, ovt_Container** out) noexcept {
  ovt::api::clear_last_error();
  (void)codec_hint;  // used by the Annex B reader (WI-1.226)
  if (out != nullptr) {
    *out = nullptr;
  }
  if (file == nullptr || file->file == nullptr || out == nullptr || format == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const auto f = ovt::container::format_from_name(format);
  if (!f) {
    return OVT_E_INVALID_ARG;
  }
  try {
    if (*f == ovt::container::Format::Raw && raw_format == nullptr) {
      // §8.6.6 step 2: NULL runs the sidecar, then the heuristics, so a sidecar's `header_bytes` reaches the C API.
      // Other than exactly one candidate is CNT-RAW-0002 and OVT_E_INVALID_ARG; the ranked list is
      // ovt::container::raw::resolve()'s, which the CLI and the GUI call.
      const auto res = ovt::container::raw::resolve(*file->file);
      if (!res.format) {
        // CNT-RAW-0002 with the ranked candidates reaches the caller as the last error (`ovt --raw-candidates`).
        for (const auto& d : res.diagnostics) {
          if (d.code == ovt::container::DiagCode::CNT_RAW_0002) {
            const auto& info = ovt::container::diag(d.code);
            ovt::api::set_last_error(info.code, d.message, info.spec_ref);
            break;
          }
        }
        return res.status == OVT_OK ? OVT_E_INVALID_ARG : res.status;
      }
      return ovt::container::finish_container(file, *f, ovt::container::raw::make_reader(*file->file, *res.format),
                                              out);
    }
    if (*f == ovt::container::Format::Raw) {
      // §8.6.6 step 2: the explicit `WxH:pix_fmt[:fps]` string. The sidecar and the heuristics are
      // ovt::container::raw::resolve(), which the CLI and the GUI run before they call this function.
      const auto fmt = ovt::container::raw::parse_format_string(raw_format);
      if (!fmt) {
        return OVT_E_INVALID_ARG;
      }
      return ovt::container::finish_container(file, *f, ovt::container::raw::make_reader(*file->file, *fmt), out);
    }
    return ovt::container::make_container(file, *f, out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_open_manifest(const char* url_or_path, const char* variant_selector,
                                               ovt_Container** out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = nullptr;
  }
  if (url_or_path == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return ovt::api::guarded(
      "container", [&] { return ovt::container::vfile::open_manifest_default(url_or_path, variant_selector, out); });
}

OVT_API const char* ovt_container_format(const ovt_Container* container) noexcept {
  // format_name returns views of string literals, so data() is NUL-terminated.
  return ovt::api::guarded_or("container", "unknown", [&] {
    return container == nullptr ? "unknown" : ovt::container::format_name(container->format).data();
  });
}

OVT_API ovt_Buffer ovt_container_tree(ovt_Container* container) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr) {
    return ovt_Buffer{nullptr, 0};
  }
  try {
    const std::lock_guard lock(container->bytes.tree_mutex());
    ovt::container::refresh_tree(*container);
    return ovt_Buffer{container->tree.data(), container->tree.size()};
  } catch (...) {
    (void)ovt::container::status_of_current_exception();  // only std::bad_alloc while serialising
    return ovt_Buffer{nullptr, 0};
  }
}

OVT_API ovt_status ovt_container_expand(ovt_Container* container, uint64_t box_offset) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  try {
    return ovt::container::expand_box(*container, box_offset);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_expand_all(ovt_Container* container, ovt_Job* job) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED and std::bad_alloc to OVT_E_NOMEM; the reader's own statuses
  // keep their codes.
  return ovt::jobs::run(job, "expand", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink& sink) {
    return ovt::container::expand_all(*container, cancel, sink);
  });
}

OVT_API int ovt_container_track_count(const ovt_Container* container) noexcept {
  return container == nullptr || !container->reader ? 0 : container->reader->track_count();
}

OVT_API ovt_status ovt_container_track_info(ovt_Container* container, int track_index, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  try {
    if (track_index < 0 || track_index >= container->reader->track_count()) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> info = container->reader->track_info(track_index);
    return info.empty() ? OVT_E_UNSUPPORTED
                        : ovt::api::make_buffer(info.data(), info.size(), out);  // other formats: later
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_sample_table(ovt_Container* container, int track_index, uint32_t first, uint32_t count,
                                              ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  try {
    if (track_index < 0 || track_index >= container->reader->track_count()) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> table = container->reader->sample_table(track_index, first, count);
    if (table.empty()) {
      return OVT_E_UNSUPPORTED;  // the format has no sample table (#1671 rule 2)
    }
    if (const ovt_status st = ovt::container::check_slice_start(*container->reader, track_index, first); st != OVT_OK) {
      return st;
    }
    return ovt::api::make_buffer(table.data(), table.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_fragments(ovt_Container* container, int track_index, ovt_Job* job,
                                           ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  if (track_index < 0 || track_index >= container->reader->track_count()) {
    return OVT_E_INVALID_ARG;
  }
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED and std::bad_alloc to OVT_E_NOMEM; an I/O error keeps its code.
  return ovt::jobs::run(job, "fragments",
                        [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink& /*sink*/) {
                          try {
                            const std::vector<uint8_t> timeline = container->reader->fragments(track_index, cancel);
                            return timeline.empty() ? OVT_E_UNSUPPORTED  // other formats
                                                    : ovt::api::make_buffer(timeline.data(), timeline.size(), out);
                          } catch (const ovt::io::IoError& e) {
                            return e.code;
                          }
                        });
}

OVT_API ovt_status ovt_container_encryption(ovt_Container* container, int track_index, uint64_t first, uint64_t count,
                                            ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  try {
    if (track_index < 0 || track_index >= container->reader->track_count()) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<uint8_t> info =
        container->reader->encryption(track_index, first, count, ovt::jobs::Cancel::never());
    if (info.empty()) {
      return OVT_E_UNSUPPORTED;  // the format has no encryption view (#1671 rule 2)
    }
    if (const ovt_status st = ovt::container::check_slice_start(*container->reader, track_index, first); st != OVT_OK) {
      return st;
    }
    return ovt::api::make_buffer(info.data(), info.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_hdr_metadata(ovt_Container* container, int track_index, ovt_Job* job, ovt_Buffer* out,
                                              ovt_ColorDescription* out_color) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  if (track_index < 0 || track_index >= container->reader->track_count()) {
    return OVT_E_INVALID_ARG;
  }
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED; I/O and allocation failures keep their codes here.
  return ovt::jobs::run(job, "hdr_metadata", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink&) {
    std::vector<uint8_t> meta;
    try {
      meta = container->reader->hdr_metadata(track_index, cancel);
    } catch (const ovt::Cancelled&) {
      throw;
    } catch (...) {
      return ovt::container::status_of_current_exception();
    }
    if (meta.empty()) {
      return OVT_E_UNSUPPORTED;  // other formats: later
    }
    if (out_color != nullptr) {
      const auto* m = flatbuffers::GetRoot<ovt::fb::HdrMetadata>(meta.data());
      const std::vector<uint8_t> image =
          m->color() != nullptr ? std::vector<uint8_t>(m->color()->begin(), m->color()->end()) : std::vector<uint8_t>{};
      *out_color = ovt::container::isobmff::color_from_image(image);
    }
    return ovt::api::make_buffer(meta.data(), meta.size(), out);
  });
}

// §12.3.7 (#1304): signature and error mapping as ruled there (an `ovt_Job*` like ovt_container_fragments).
OVT_API ovt_status ovt_container_edit_list(ovt_Container* container, int track_index, ovt_Job* job,
                                           ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  if (track_index < 0 || track_index >= container->reader->track_count()) {
    return OVT_E_INVALID_ARG;
  }
  // jobs::run maps ovt::Cancelled to OVT_E_CANCELLED and std::bad_alloc to OVT_E_NOMEM; an I/O error keeps its code.
  return ovt::jobs::run(job, "edit_list", [&](ovt::jobs::Cancel& cancel, const ovt::jobs::Pool::ProgressSink&) {
    try {
      const std::vector<uint8_t> list = container->reader->edit_list(track_index, cancel);
      return list.empty() ? OVT_E_UNSUPPORTED  // a format without edit lists
                          : ovt::api::make_buffer(list.data(), list.size(), out);
    } catch (const ovt::io::IoError& e) {
      return e.code;
    }
  });
}

// §12.3.7 (#1304).
OVT_API ovt_status ovt_container_ts_timing(ovt_Container* container, ovt_Job* job, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!container->reader) {
    return OVT_E_UNSUPPORTED;
  }
  return ovt::jobs::run(job, "ts_timing", [&](ovt::jobs::Cancel&, const ovt::jobs::Pool::ProgressSink&) {
    try {
      const std::vector<uint8_t> timing = container->reader->ts_timing();
      return timing.empty() ? OVT_E_UNSUPPORTED  // every format but MPEG-TS
                            : ovt::api::make_buffer(timing.data(), timing.size(), out);
    } catch (const ovt::io::IoError& e) {
      return e.code;
    }
  });
}

namespace {

// The (offset, length) pairs of item `item_id` in the ContainerRoot buffer `items`, copied out with every pointer
// checked. False when the buffer does not list the item.
bool item_extents(const std::vector<uint8_t>& items, uint32_t item_id,
                  std::vector<std::pair<uint64_t, uint64_t>>& extents) {
  const auto* root = flatbuffers::GetRoot<ovt::fb::ContainerRoot>(items.data());
  const auto* list = root != nullptr ? root->items() : nullptr;
  for (flatbuffers::uoffset_t k = 0; list != nullptr && k < list->size(); ++k) {
    const ovt::fb::ItemInfo* i = list->Get(k);
    if (i == nullptr || i->item_id() != item_id) {
      continue;
    }
    const auto* spans = i->extents();
    for (flatbuffers::uoffset_t j = 0; spans != nullptr && j < spans->size(); ++j) {
      extents.emplace_back(spans->Get(j)->offset(), spans->Get(j)->length());
    }
    return true;
  }
  return false;
}

// The argument rules shared by the two item entry points: OVT_E_INVALID_ARG for a NULL handle or output, else *out is
// cleared and OVT_E_UNSUPPORTED means a handle without a reader (or file).
ovt_status begin_items(ovt_Container* container, ovt_Buffer* out) {
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  return !container->reader || container->file == nullptr || container->file->file == nullptr ? OVT_E_UNSUPPORTED
                                                                                              : OVT_OK;
}

}  // namespace

OVT_API ovt_status ovt_container_items(ovt_Container* container, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (const ovt_status st = begin_items(container, out); st != OVT_OK) {
    return st;
  }
  try {
    const std::vector<uint8_t> items = container->reader->items();
    return items.empty() ? OVT_E_UNSUPPORTED  // formats without HEIF items
                         : ovt::api::make_buffer(items.data(), items.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_item_bytes(ovt_Container* container, uint32_t item_id, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (const ovt_status st = begin_items(container, out); st != OVT_OK) {
    return st;
  }
  try {
    const std::vector<uint8_t> items = container->reader->items();
    if (items.empty()) {
      return OVT_E_UNSUPPORTED;
    }
    std::vector<std::pair<uint64_t, uint64_t>> extents;
    if (!item_extents(items, item_id, extents)) {
      return OVT_E_INVALID_ARG;
    }
    if (extents.empty()) {
      return OVT_E_UNSUPPORTED;  // construction method 2 or an external data reference
    }
    const uint64_t file_size = container->file->file->size();
    uint64_t total = 0;
    for (const auto& e : extents) {
      if (e.first > file_size || e.second > file_size - e.first) {
        return OVT_E_CORRUPT;  // the extent leaves the file or the idat (CNT-8003)
      }
      total += e.second;
      if (total > ovt::container::kMaxItemBytes) {
        return OVT_E_UNSUPPORTED;
      }
    }
    ovt::container::PageCache& cache = container->bytes.cache(*container->file->file);
    std::vector<uint8_t> bytes(static_cast<size_t>(total));
    const std::span<uint8_t> all(bytes);
    size_t at = 0;
    for (const auto& e : extents) {
      const size_t length = e.second;  // size_t is 64 bits on every supported target
      if (cache.read(e.first, length, all.subspan(at).data()) != length) {
        return OVT_E_IO;  // a read error inside a valid extent
      }
      at += length;
    }
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_list_diagnostics(ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  try {
    // One DiagnosticRegistry entry per diag_codes.inc row, in file order (WI-1.235 step 2, #763). The message is
    // the template and `span` stays unset: the registry describes codes, not findings. No file identifier (§6.1.1).
    flatbuffers::FlatBufferBuilder fbb;
    std::vector<flatbuffers::Offset<ovt::fb::Diagnostic>> entries;
    const std::span<const ovt::container::DiagInfo> all = ovt::container::all_diagnostics();
    entries.reserve(all.size());
    for (const ovt::container::DiagInfo& d : all) {
      const auto code = fbb.CreateString(d.code.data(), d.code.size());
      const auto message = fbb.CreateString(d.message.data(), d.message.size());
      const auto spec_ref = fbb.CreateString(d.spec_ref.data(), d.spec_ref.size());
      ovt::fb::DiagnosticBuilder b(fbb);
      b.add_severity(static_cast<ovt::fb::Severity>(d.severity));
      b.add_code(code);
      b.add_message(message);
      b.add_spec_ref(spec_ref);
      entries.push_back(b.Finish());
    }
    const auto family = fbb.CreateString("CNT");
    const auto vec = fbb.CreateVector(entries);
    fbb.Finish(ovt::fb::CreateDiagnosticRegistry(fbb, family, vec));
    return ovt::api::make_buffer(fbb.GetBufferPointer(), fbb.GetSize(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

OVT_API ovt_status ovt_container_segment_for_offset(ovt_Container* container, uint64_t offset,
                                                    ovt_Buffer* out_json) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out_json == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out_json = ovt_Buffer{nullptr, 0};
  if (container->virtual_file == nullptr) {
    return OVT_E_UNSUPPORTED;  // not a DASH/HLS virtual file: there are no segments
  }
  return ovt::api::guarded("container", [&] {
    const auto json = container->virtual_file->provenance_json(offset);
    if (!json) {
      return OVT_E_INVALID_ARG;  // at or past the end of the virtual file
    }
    return ovt::api::make_buffer(json->data(), json->size(), out_json);
  });
}

OVT_API uint64_t ovt_container_size(const ovt_Container* container) noexcept {
  if (container == nullptr || container->file == nullptr || container->file->file == nullptr) {
    return 0;
  }
  return container->file->file->size();
}

OVT_API void ovt_container_close(ovt_Container* container) noexcept {
  delete container;
}

}  // extern "C"

namespace ovt::container {

ovt_status expand_box(ovt_Container& c, uint64_t box_offset) {
  if (!c.reader) {
    return OVT_E_UNSUPPORTED;
  }
  // Held across the reader's expand: ovt_container_box_at (thread-safe, §8.8) may serialise the reader's tree.
  const std::lock_guard lock(c.bytes.tree_mutex());
  const std::optional<uint64_t> before = c.reader->tree_revision();
  const ovt_status st = c.reader->expand(box_offset);  // ISOBMFF: WI-1.204
  // The tree is re-serialised on its next read, not here: a run of expands (fuzz_isobmff_tree expands every box)
  // re-serialised the whole tree each time, quadratic in the number of boxes. A no-op expand leaves it as it is.
  if (st == OVT_OK && (!before || c.reader->tree_revision() != before)) {
    c.tree_stale = true;
  }
  return st;
}

namespace {

// True when `n` carries the CNT-0007 "not yet expanded" diagnostic.
bool is_unexpanded(const fb::BoxNode& n) {
  if (n.diagnostics() == nullptr) {
    return false;
  }
  return std::ranges::any_of(*n.diagnostics(), [](const fb::Diagnostic* d) {
    return d->code() != nullptr && d->code()->string_view() == "CNT-0007";
  });
}

// Offsets of every box of the current tree that is still unexpanded (carries CNT-0007), `mdat` excluded: its payload is
// never walked (§8.2.4). Parents come before children; the walk is iterative so a deep tree cannot exhaust the stack.
std::vector<uint64_t> unexpanded_offsets(ovt_Container& c) {
  using Nodes = flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>;
  std::vector<uint64_t> out;
  const std::lock_guard lock(c.bytes.tree_mutex());
  refresh_tree(c);
  if (c.tree.empty()) {
    return out;
  }
  const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(c.tree.data());
  std::vector<const Nodes*> stack;
  if (tree->root() != nullptr) {
    stack.push_back(tree->root());
  }
  while (!stack.empty()) {
    const Nodes* nodes = stack.back();
    stack.pop_back();
    for (const fb::BoxNode* n : *nodes) {
      if (n->fourcc() != nullptr && n->fourcc()->string_view() == "mdat") {
        continue;
      }
      if (n->file_span() != nullptr && is_unexpanded(*n)) {
        out.push_back(n->file_span()->offset());
      }
      if (n->children() != nullptr) {
        stack.push_back(n->children());
      }
    }
  }
  return out;
}

}  // namespace

ovt_status expand_all(ovt_Container& c, jobs::Cancel& cancel, const jobs::Pool::ProgressSink& sink) {
  // Expanding a box can reveal new unexpanded boxes (a lazy IVF/Y4M root materialises its children in batches), so the
  // walk repeats until a pass finds none. A pass that leaves the tree as it was (a reader that cannot expand, or one
  // that keeps the marker) ends the loop instead of spinning.
  uint64_t done = 0;
  std::vector<uint64_t> previous;
  for (;;) {
    const std::vector<uint64_t> todo = unexpanded_offsets(c);
    if (todo.empty() || todo == previous) {
      return OVT_OK;
    }
    const uint64_t total = done + todo.size();  // the boxes known so far; a later pass can raise it
    for (const uint64_t offset : todo) {
      cancel.throw_if_requested();  // one box per check: a single expand is far below 50 ms
      const ovt_status st = expand_box(c, offset);
      if (st != OVT_OK) {
        return st;
      }
      sink(jobs::Progress{++done, total, "expand"});
    }
    previous = todo;
  }
}

void refresh_tree(ovt_Container& c) {
  if (!c.tree_stale) {
    return;
  }
  if (auto tree = c.reader->tree(); !tree.empty()) {
    c.tree = std::move(tree);  // buffers are immutable: a new one after every change
  }
  c.tree_stale = false;
}

}  // namespace ovt::container
