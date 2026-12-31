// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The playback host of ovt/decode.h (chapter 07 §7.6.3, WI-2.171c). See playback_host.hpp.

#include "decode/playback_host.hpp"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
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

#include "analysis/session.hpp"
#include "api/stream_internal.hpp"
#include "color/merge.hpp"
#include "container/container.hpp"
#include "container/isobmff/hdr_summary.h"
#include "decode/unsupported_tools.hpp"
#include "index/rap_map.h"
#include "io/ovt_file.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/decode.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

// libovt-core's copy of the ffmpeg plugin's table (plugins/ovt-plugin-ffmpeg/src/playback.cpp compiled with
// OVT_PLAYBACK_BUILTIN into this module, §7.6.3 "Where the decoders live").
extern "C" const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1_builtin(void);

namespace ovt::decode {

namespace {

constexpr const char* kModule = "decode";
constexpr std::array<uint8_t, 4> kStartCode{0, 0, 0, 1};
constexpr uint8_t kCodecAv1 = static_cast<uint8_t>(ovt::fb::Codec::AV1);

struct HwPathName {
  std::string_view suffix;
  uint32_t mask;
};
constexpr std::array<HwPathName, 3> kHwPaths{{{"_videotoolbox", OVT_PLAYBACK_HW_VIDEOTOOLBOX},
                                              {"_mediacodec", OVT_PLAYBACK_HW_MEDIACODEC},
                                              {"_vaapi", OVT_PLAYBACK_HW_VAAPI}}};

// The <codec> of a decoder id ("ffmpeg:<codec>[_<path>]"), by ovt.fb.Codec; "" for a codec without an index builder.
const char* codec_short_name(uint8_t codec) noexcept {
  using ovt::fb::Codec;
  const auto c = static_cast<Codec>(codec);
  return c == Codec::H264 ? "h264" : c == Codec::H265 ? "hevc" : c == Codec::AV1 ? "av1" : "";
}

// The ovt_Picture box behind `opaque`: the reference count and the frame reference it releases (D4 b, §12.3.9).
struct PictureBox {
  std::atomic<uint32_t> refs{1};
  const ovt_PlaybackDecoderApi* api = nullptr;  // static table, valid for the process
  void* ref = nullptr;                          // the decoder's frame reference (its sample memory)
  std::vector<uint8_t> owned;                   // de-interleaved chroma planes of a semi-planar frame
  ovt_Picture picture{};
};

PictureBox* box_of(ovt_Picture* picture) noexcept {
  return picture != nullptr ? static_cast<PictureBox*>(picture->opaque) : nullptr;
}

void table_log(int level, const char* msg, void* /*user*/) {
  const int clamped = std::clamp(level, 0, 5);
  ovt::log::write(static_cast<ovt::log::Level>(clamped), kModule, "", msg != nullptr ? msg : "");
}

void set_error(HostError* err, std::string code, std::string message) {
  if (err != nullptr) {
    err->code = std::move(code);
    err->message = std::move(message);
  }
}

// Chroma plane size of a chroma_format (0 4:0:0, 1 4:2:0, 2 4:2:2, 3 4:4:4) for a luma size.
void chroma_size(uint8_t chroma_format, uint32_t width, uint32_t height, uint32_t* cw, uint32_t* ch) noexcept {
  *cw = chroma_format == 1 || chroma_format == 2 ? (width + 1) / 2 : width;
  *ch = chroma_format == 1 ? (height + 1) / 2 : height;
}

}  // namespace

bool table_can_skip_film_grain(const ovt_PlaybackDecoderApi& table) noexcept {
  constexpr size_t kCapsEnd = offsetof(ovt_PlaybackDecoderApi, caps) + sizeof(ovt_PlaybackDecoderApi::caps);
  return table.struct_size >= kCapsEnd && (table.caps & OVT_PLAYBACK_CAP_NO_FILM_GRAIN) != 0;
}

bool parse_decoder_id(const char* id, uint8_t codec, HostOptions* out) {
  if (id == nullptr || out == nullptr) {
    return false;
  }
  const std::string_view s(id);
  *out = HostOptions{};
  if (s == "dav1d") {
    out->want_dav1d = true;
    return codec == kCodecAv1;
  }
  if (s == "ffmpeg") {
    return true;
  }
  constexpr std::string_view kPrefix = "ffmpeg:";
  if (!s.starts_with(kPrefix)) {
    return false;
  }
  std::string_view rest = s.substr(kPrefix.size());
  const std::string_view codec_name = codec_short_name(codec);
  if (codec_name.empty() || !rest.starts_with(codec_name)) {
    return false;
  }
  rest.remove_prefix(codec_name.size());
  if (rest.empty()) {
    return true;  // "ffmpeg:<codec>": software
  }
  // "ffmpeg:<codec>_<path>": that hardware path, required.
  const auto* path = std::ranges::find_if(kHwPaths, [&](const HwPathName& p) { return rest == p.suffix; });
  if (path == kHwPaths.end()) {
    return false;
  }
  out->prefer_hw = OVT_PLAYBACK_REQUIRE_HW;
  out->hw_mask = path->mask;
  return true;
}

// ---- PlaybackHost -------------------------------------------------------------------------------------------------

ovt_status PlaybackHost::open(ovt_Stream& stream, const HostOptions& options, std::unique_ptr<PlaybackHost>* out,
                              HostError* err) {
  *out = nullptr;
  if (!stream.built || stream.container == nullptr || stream.container->file == nullptr ||
      stream.container->file->file == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  std::unique_ptr<PlaybackHost> host(new PlaybackHost());
  host->stream_ = &stream;
  host->file_ = stream.container->file->file.get();
  host->codec_name_ = codec_short_name(static_cast<uint8_t>(stream.codec));
  if (host->codec_name_.empty()) {
    set_error(err, "DEC-PLUGIN-0001", "decoder plugin not installed (unknown codec)");
    return OVT_E_UNSUPPORTED;
  }
  // Spec rc126 (#1538): DEC-PLAY-0004, a tool the libavcodec decoders do not decode refuses the whole stream, so
  // that no picture of it is passed off as right (reviewer ruling on #1538).
  if (const std::string_view tool = unsupported_tool(host->index(), *host->file_); !tool.empty()) {
    set_error(err, std::string(kUnsupportedToolCode), unsupported_tool_message(tool));
    return OVT_E_UNSUPPORTED;
  }
  if (const ovt_status st = host->open_table(options, err); st != OVT_OK) {
    return st;
  }
  host->load_stream_color();
  if (host->frame_count() > 0) {
    const int32_t first_rap = stream.raps.rap_before(0) >= 0 ? stream.raps.rap_before(0) : 0;
    if (const ovt_status st = host->restart_at(first_rap, err); st != OVT_OK) {
      return st;
    }
  } else {
    host->ended_ = true;
  }
  *out = std::move(host);
  return OVT_OK;
}

// WI-2.172 (§7.6.3 merge): the container's and the VUI's colour of the stream, from the track's HdrMetadata (WI-1.223:
// colr/mdcv/clli/dvcC/dvvC boxes and the parameter sets of the sample entry). With a `colr` box the summary's triple is
// the container's; without one it is the bitstream's VUI, which then only fills what the decoder leaves unspecified.
// §7.6.3 (#1081, rc92): only Role A (ISOBMFF) tracks have a summary today; elsewhere the decoder's values stand alone.
// Never fails: a summary that cannot be built leaves both sources absent.
void PlaybackHost::load_stream_color() noexcept {
  try {
    if (stream_->framing != ovt::api::Framing::Container || !stream_->source || !stream_->container->reader) {
      return;
    }
    const std::vector<uint8_t> meta =
        stream_->container->reader->hdr_metadata(stream_->source->track_index(), ovt::jobs::Cancel::never());
    if (meta.empty()) {
      return;
    }
    flatbuffers::Verifier verifier(meta.data(), meta.size());
    if (!verifier.VerifyBuffer<ovt::fb::HdrMetadata>(nullptr)) {
      return;
    }
    const auto* m = flatbuffers::GetRoot<ovt::fb::HdrMetadata>(meta.data());
    // A missing or short colour image would read back as zeros, and matrix 0 is a real code (Identity).
    if (m->color() == nullptr || m->color()->size() != sizeof(ovt_ColorDescription)) {
      return;
    }
    const ovt_ColorDescription color =
        ovt::container::isobmff::color_from_image({m->color()->begin(), m->color()->end()});
    bool colr = false;
    if (const auto* signals = m->signals(); signals != nullptr) {
      for (const auto* sig : *signals) {
        colr = colr || (sig->present() && sig->source() != nullptr && sig->source()->string_view() == "colr");
      }
    }
    (colr ? container_color_ : vui_color_) = color;
  } catch (...) {  // the decoder's own values still describe the pictures
    container_color_.reset();
    vui_color_.reset();
  }
}

PlaybackHost::~PlaybackHost() {
  drop_ready();
  if (dec_ != nullptr) {
    api_->close(dec_);
  }
}

const ovt::fb::StreamIndex& PlaybackHost::index() const noexcept {
  return *flatbuffers::GetRoot<ovt::fb::StreamIndex>(stream_->index.data());
}

uint32_t PlaybackHost::frame_count() const noexcept {
  const auto* frames = index().frames();
  return frames != nullptr ? frames->size() : 0U;
}

namespace {

// §7.6.3 "Where the decoders live" (1.0-rc84): builtin first, then the registered plugin's table, else nullptr.
const ovt_PlaybackDecoderApi* resolve_table(uint8_t codec) {
  const ovt_PlaybackDecoderApi* table = ovt_playback_decoder_v1_builtin();
  if (table != nullptr && table->supports(codec) != 0) {
    return table;
  }
  const ovt::analysis::LoadedPlugin* plugin = ovt::analysis::PluginRegistry::instance().find("ffmpeg");
  if (plugin != nullptr && plugin->playback != nullptr && plugin->playback->supports(codec) != 0) {
    return plugin->playback;
  }
  return nullptr;
}

// The id a required hardware path would report ("ffmpeg:av1_vaapi"; "ffmpeg:av1 (hardware)" when the mask names no
// single path), for the DEC-PLAY-0003 message of an AV1 open that must skip grain on hardware (#1207).
std::string hardware_id(const std::string& codec_name, uint32_t hw_mask) {
  const auto* path = std::ranges::find_if(kHwPaths, [&](const HwPathName& p) { return p.mask == hw_mask; });
  return "ffmpeg:" + codec_name + (path != kHwPaths.end() ? std::string(path->suffix) : " (hardware)");
}

// The table the caller handed in (tests), else the one the codec resolves to.
const ovt_PlaybackDecoderApi* pick_table(const HostOptions& options, uint8_t codec) {
  return options.table != nullptr ? options.table : resolve_table(codec);
}

}  // namespace

ovt_status PlaybackHost::open_table(const HostOptions& options, HostError* err) {
  const auto codec = static_cast<uint8_t>(stream_->codec);
  const ovt_PlaybackDecoderApi* table = pick_table(options, codec);
  if (table == nullptr) {
    set_error(err, "DEC-PLUGIN-0001", fmt::format("decoder plugin not installed ({})", codec_name_));
    return OVT_E_UNSUPPORTED;
  }
  // OVT_FILM_GRAIN_SKIP on AV1 (§7.6.3 host rule, WI-1.507d, #1207): hardware AV1 paths apply grain without a switch,
  // so hardware required is refused here and hardware preferred becomes the software path; a table whose caps lack the
  // bit would ignore the flag and apply grain silently, so it is refused after open() names the decoder (no picture
  // is decoded before then).
  const bool skip_grain = options.skip_film_grain && codec == kCodecAv1;
  if (skip_grain && options.prefer_hw == OVT_PLAYBACK_REQUIRE_HW) {
    set_error(err, "DEC-PLAY-0003",
              fmt::format("decoder {} cannot disable film grain", hardware_id(codec_name_, options.hw_mask)));
    return OVT_E_UNSUPPORTED;
  }
  ovt_PlaybackOpen open{};
  open.struct_size = sizeof(open);
  open.codec = codec;
  open.prefer_hw = options.prefer_hw;
  open.hw_mask = options.hw_mask;
  if (skip_grain) {
    if (options.prefer_hw == OVT_PLAYBACK_PREFER_HW) {
      ovt::log::write(ovt::log::Level::Info, kModule, "",
                      "playback: film grain off, so the av1 hardware path is not tried; using the software decoder");
    }
    open.prefer_hw = OVT_PLAYBACK_SOFTWARE;
    if (table_can_skip_film_grain(*table)) {
      open.open_flags |= OVT_PLAYBACK_OPEN_NO_FILM_GRAIN;
    }
  }
  open.timebase_num = 1;  // pts = dts = opaque = decode_index (#1055); the real timing comes from the StreamIndex
  // codec_private stays NULL: an avcC / hvcC record would switch libavcodec to length-prefixed parsing (§7.6.3 note).
  open.timebase_den = 1;
  open.threads = options.threads;
  open.log = table_log;
  if (const auto* frames = index().frames(); frames != nullptr && !frames->empty()) {
    if (const auto* coded = frames->Get(0)->coded_size(); coded != nullptr) {
      open.coded_width = static_cast<uint32_t>(std::max(coded->w(), 0));
      open.coded_height = static_cast<uint32_t>(std::max(coded->h(), 0));
    }
  }
  ovt_PlaybackDecoder* dec = nullptr;
  const ovt_status st = table->open(&open, &dec);
  if (st != OVT_OK || dec == nullptr) {
    set_error(err, "DEC-PLUGIN-0001",
              fmt::format("decoder plugin not installed ({}): open failed, {}", codec_name_, ovt_status_string(st)));
    return st != OVT_OK ? st : OVT_E_PLUGIN;
  }
  api_ = table;
  dec_ = dec;
  // The id in the form ovt_decoder_open_with() takes: the path after " / " of info() ("h264 / videotoolbox").
  const std::string_view info = api_->info(dec_);
  std::string_view path = info;
  if (const size_t sep = info.find(" / "); sep != std::string_view::npos) {
    path = info.substr(sep + 3);
  }
  if (path.starts_with("libdav1d")) {
    id_ = "dav1d";
  } else if (api_->is_hardware(dec_) != 0) {
    id_ = "ffmpeg:" + codec_name_ + "_" + std::string(path.substr(0, path.find(' ')));
    hw_ = true;
  } else {
    id_ = "ffmpeg:" + codec_name_;
  }
  soft_id_ = "ffmpeg:" + codec_name_;
  if (options.want_dav1d && id_ != "dav1d") {
    set_error(err, "DEC-PLUGIN-0001", "decoder plugin not installed (dav1d): this libavcodec has no libdav1d");
    return OVT_E_UNSUPPORTED;
  }
  if (skip_grain && (open.open_flags & OVT_PLAYBACK_OPEN_NO_FILM_GRAIN) == 0) {
    set_error(err, "DEC-PLAY-0003", fmt::format("decoder {} cannot disable film grain", id_));
    return OVT_E_UNSUPPORTED;
  }
  return OVT_OK;
}

// True when frame `d` cannot be decoded from its own random access point `rap`: an H.265 RASL picture (marked by the
// index) or an H.264 open-GOP leading picture (shown before the recovery-point I it follows in decode order). A
// picture shown before an H.264 IDR picture is not one: the IDR empties the DPB (§8.2.5.1), so every picture after it
// in decode order references only it and later pictures, and conformance decoders output it (CVPA1_TOSHIBA_B).
bool PlaybackHost::leads_rap(uint32_t d, int rap) const noexcept {
  if (rap < 0 || stream_->raps.rap_before(d) != rap) {
    return false;
  }
  if (stream_->raps.skip_when_starting_at_rap(d)) {
    return true;
  }
  if (stream_->codec != ovt::fb::Codec::H264 || static_cast<int>(d) == rap) {
    return false;
  }
  const auto* frames = index().frames();
  const auto* rap_frame = frames->Get(static_cast<uint32_t>(rap));
  if (h264_idr(*rap_frame)) {
    return false;
  }
  const int32_t shown_at = frames->Get(d)->id()->display_index();
  return shown_at >= 0 && shown_at < rap_frame->id()->display_index();
}

// True when the H.264 frame `f` is an IDR picture: its slices are NAL units of type 5.
bool PlaybackHost::h264_idr(const ovt::fb::FrameInfo& f) const noexcept {
  constexpr uint8_t kIdrSlice = 5;
  const auto* units = index().units();
  if (f.units() == nullptr || units == nullptr) {
    return false;
  }
  return std::ranges::any_of(*f.units(),
                             [units](uint32_t u) { return u < units->size() && units->Get(u)->type() == kIdrSlice; });
}

// Starts decoding at the random access point `rap`: reset(), the parameter sets before it, the feed cursor on it.
ovt_status PlaybackHost::restart_at(int rap, HostError* err) {
  drop_ready();
  if (const ovt_status st = api_->reset(dec_); st != OVT_OK) {
    set_error(err, "DEC-PLAY-0001", fmt::format("reset failed: {}", ovt_status_string(st)));
    return st;
  }
  current_rap_ = rap;
  next_decode_ = rap;
  last_shown_ = rap - 1;
  flushed_ = false;
  ended_ = false;
  pushed_since_rap_ = 0;
  rejected_since_rap_ = 0;
  emitted_since_rap_ = 0;
  pushed_since_output_ = 0;
  rejected_since_output_ = 0;
  first_since_output_ = -1;
  prefix_units_.clear();
  const auto* frame = index().frames()->Get(static_cast<uint32_t>(rap));
  if (frame->units() == nullptr || frame->units()->empty()) {
    return OVT_OK;
  }
  // The parameter sets before the RAP (§7.5.3 A3) travel in the RAP's own packet, as in a demuxed IDR access unit: a
  // packet of parameter sets alone is "no frame" to libavcodec's H.264 decoder.
  const uint32_t first = *std::min_element(frame->units()->begin(), frame->units()->end());
  prefix_units_ = ovt::analysis::parameter_set_units_before(index(), first, *file_);
  if (stream_->framing != ovt::api::Framing::Container || stream_->source == nullptr ||
      stream_->source->units_at_file_span()) {
    return OVT_OK;
  }
  // Role B, packets not contiguous in the file (#1055): walk the units from the start, keeping the parameter sets
  // the RAP needs, up to the RAP's first unit. A seek backwards walks again (libavformat cannot seek by unit).
  cursor_ = stream_->source->cursor();
  cursor_next_ = 0;
  prefix_bytes_.clear();
  std::vector<uint8_t> bytes;
  while (cursor_next_ < first) {
    if (!cursor_->next(&bytes)) {
      set_error(err, "DEC-PLAY-0001", fmt::format("the container walk ended before unit {}", first));
      return OVT_E_CORRUPT;
    }
    if (std::ranges::find(prefix_units_, cursor_next_) != prefix_units_.end()) {
      prefix_bytes_[cursor_next_] = bytes;
    }
    ++cursor_next_;
  }
  return OVT_OK;
}

// The bytes of unit `unit` (prefix excluded): read at its file_span, or taken from the Role B walk, which hands the
// units out in index order (a unit the walk passed is a parameter set kept in prefix_bytes_).
ovt_status PlaybackHost::unit_bytes(uint32_t unit, std::vector<uint8_t>* out, HostError* err) {
  if (cursor_ == nullptr) {
    const auto* span = index().units()->Get(unit)->file_span();
    out->resize(span != nullptr ? span->length() : 0U);
    if (!out->empty()) {
      out->resize(file_->read(span->offset(), out->size(), out->data()));
    }
    return OVT_OK;
  }
  if (const auto kept = prefix_bytes_.find(unit); kept != prefix_bytes_.end()) {
    *out = std::move(kept->second);
    prefix_bytes_.erase(kept);
    return OVT_OK;
  }
  if (unit < cursor_next_) {
    set_error(err, "DEC-PLAY-0001", fmt::format("unit {} lies behind the container walk (at {})", unit, cursor_next_));
    return OVT_E_CORRUPT;
  }
  do {
    if (!cursor_->next(out)) {
      set_error(err, "DEC-PLAY-0001", fmt::format("the container walk ended before unit {}", unit));
      return OVT_E_CORRUPT;
    }
  } while (cursor_next_++ < unit);
  return OVT_OK;
}

ovt_status PlaybackHost::push_frame(uint32_t decode_index, HostError* err) {
  const auto* frame = index().frames()->Get(decode_index);
  if (frame->units() == nullptr || frame->units()->empty()) {
    return OVT_OK;  // nothing coded for this entry
  }
  std::vector<uint32_t> units;
  if (static_cast<int>(decode_index) == current_rap_) {
    units = std::move(prefix_units_);
    prefix_units_.clear();
  }
  units.insert(units.end(), frame->units()->begin(), frame->units()->end());
  std::ranges::sort(units);  // stream order: parameter sets first, and the Role B walk yields units in index order
  return push_units(units, decode_index, err);
}

// One packet: the units' bytes (unit_bytes), start codes added for H.26x (no extradata: Annex B and length-prefixed
// inputs decode alike), obu_size inserted and obu_has_size_field set for AV1 Annex B units.
ovt_status PlaybackHost::push_units(std::span<const uint32_t> units, uint32_t decode_index, HostError* err) {
  const auto* all = index().units();
  const bool av1 = stream_->codec == ovt::fb::Codec::AV1;
  packet_.clear();
  std::vector<uint8_t> bytes;
  for (const uint32_t u : units) {
    if (all == nullptr || u >= all->size()) {
      set_error(err, "DEC-PLAY-0001", fmt::format("frame {} names unit {} outside the index", decode_index, u));
      return OVT_E_CORRUPT;
    }
    if (const ovt_status st = this->unit_bytes(u, &bytes, err); st != OVT_OK) {
      return st;
    }
    if (bytes.empty()) {
      continue;
    }
    if (av1) {
      bytes = ovt::analysis::av1_obu_with_size_field(bytes);
    } else {
      packet_.insert(packet_.end(), kStartCode.begin(), kStartCode.end());
    }
    packet_.insert(packet_.end(), bytes.begin(), bytes.end());
  }
  if (packet_.empty()) {
    return OVT_OK;
  }
  const auto tag = static_cast<int64_t>(decode_index);
  const uint32_t flags = index().frames()->Get(decode_index)->is_rap() ? OVT_PLAYBACK_PKT_KEY : 0U;
  const ovt_status st = api_->push(dec_, packet_.data(), packet_.size(), tag, tag, tag, flags);
  ++pushed_since_rap_;
  if (pushed_since_output_++ == 0) {
    first_since_output_ = static_cast<int>(decode_index);
  }
  if (st == OVT_OK) {
    return OVT_OK;
  }
  if (st == OVT_E_CORRUPT) {  // DEC-PLAY-0001 (#1055, rc86): decoding goes on
    ++rejected_since_rap_;
    ++rejected_since_output_;
    ovt::log::write(ovt::log::Level::Warn, kModule, "DEC-PLAY-0001",
                    fmt::format("access unit rejected by the playback decoder (decode index {})", decode_index));
    return OVT_OK;
  }
  set_error(err, "DEC-PLAY-0001",
            fmt::format("push failed at decode index {}: {}", decode_index, ovt_status_string(st)));
  return st;
}

// The FrameInfo of an output frame: the decode index its packet was tagged with; an AV1 hidden frame shown later by
// show_existing_frame is matched to that later FrameInfo (#1055, rc86).
int PlaybackHost::resolve_decode_index(const ovt_PlaybackFrame& frame) const noexcept {
  const auto* frames = index().frames();
  const int64_t tag = frame.opaque != std::numeric_limits<int64_t>::min() ? frame.opaque : frame.pts;
  if (tag < 0 || tag >= static_cast<int64_t>(frames->size())) {
    return -1;
  }
  const auto d = static_cast<int>(tag);
  const auto* info = frames->Get(static_cast<uint32_t>(d));
  if (info->id() != nullptr && info->id()->display_index() >= 0 && d > last_shown_) {
    return d;
  }
  // Hidden (or already shown): the first later frame that re-shows it.
  for (auto s = static_cast<uint32_t>(std::max(d, last_shown_) + 1); s < frames->size(); ++s) {
    if (frames->Get(s)->show_existing_of() == d) {
      return static_cast<int>(s);
    }
  }
  return d;
}

bool PlaybackHost::wrap(const ovt_PlaybackFrame& frame, int decode_index, ovt_Picture** out) {
  const auto* info = index().frames()->Get(static_cast<uint32_t>(decode_index));
  if (frame.chroma_format > 3 || frame.width == 0 || frame.height == 0 || frame.data[0] == nullptr) {
    return false;
  }
  auto box = std::make_unique<PictureBox>();
  box->api = api_;
  box->ref = frame.ref;
  ovt_Picture& pic = box->picture;
  pic.struct_size = sizeof(ovt_Picture);
  pic.chroma_format = frame.chroma_format;
  // §7.6.3: frame side data > codec context (the decoder's frame.color) > container > VUI; DEC-HDR-0001 once.
  const ovt::color::MergeResult merged = ovt::color::merge_color(
      frame.color, {container_color_ ? &*container_color_ : nullptr, vui_color_ ? &*vui_color_ : nullptr});
  pic.color = merged.color;
  if (!merged.conflict.empty() && !color_conflict_logged_) {
    color_conflict_logged_ = true;
    ovt::log::write(ovt::log::Level::Warn, kModule, "DEC-HDR-0001", merged.conflict);
  }
  pic.id = ovt_FrameId{decode_index, info->id() != nullptr ? info->id()->display_index() : -1};
  pic.pts = info->pts();
  pic.timebase_num = info->timebase_num();
  pic.timebase_den = info->timebase_den();
  pic.crop_x = static_cast<int32_t>(frame.crop_left);
  pic.crop_y = static_cast<int32_t>(frame.crop_top);
  pic.crop_w = static_cast<int32_t>(frame.width - frame.crop_left - frame.crop_right);
  pic.crop_h = static_cast<int32_t>(frame.height - frame.crop_top - frame.crop_bottom);
  pic.hw_decoded = frame.hw_decoded;
  pic.opaque = box.get();

  const auto plane_view = [&](uint8_t plane, const uint8_t* data, uint32_t width, uint32_t height, uint32_t stride) {
    ovt_PlaneView& v = pic.planes[plane];
    v.struct_size = sizeof(ovt_PlaneView);
    v.data = data;
    v.width = width;
    v.height = height;
    v.stride_bytes = stride;
    v.bit_depth = frame.bit_depth;
    v.sample_bytes = frame.sample_bytes;
    v.is_signed = 0;
    v.plane = plane;
    v.stage = static_cast<uint8_t>(ovt::fb::PlaneStage::Reconstruction);
  };
  plane_view(0, frame.data[0], frame.width, frame.height, frame.stride[0]);
  if (frame.chroma_format == 0) {
    *out = &box.release()->picture;
    return true;
  }
  uint32_t cw = 0;
  uint32_t ch = 0;
  chroma_size(frame.chroma_format, frame.width, frame.height, &cw, &ch);
  if (frame.semi_planar == 0) {
    if (frame.data[1] == nullptr || frame.data[2] == nullptr) {
      return false;
    }
    plane_view(1, frame.data[1], cw, ch, frame.stride[1]);
    plane_view(2, frame.data[2], cw, ch, frame.stride[2]);
  } else {
    // §6.6.1 rule 1: the hardware paths' NV12 / P010 frames are de-interleaved into planes the picture owns.
    if (frame.data[1] == nullptr) {
      return false;
    }
    deinterleave_semi_planar(frame.data[1], frame.stride[1], cw, ch, frame.sample_bytes, &box->owned);
    const uint32_t plane_stride = cw * frame.sample_bytes;
    plane_view(1, box->owned.data(), cw, ch, plane_stride);
    plane_view(2, box->owned.data() + (static_cast<size_t>(plane_stride) * ch), cw, ch,  // NOLINT(*-arithmetic)
               plane_stride);
  }
  *out = &box.release()->picture;
  return true;
}

void deinterleave_semi_planar(const uint8_t* interleaved, size_t stride, uint32_t width, uint32_t rows,
                              uint32_t sample_bytes, std::vector<uint8_t>* out) {
  const size_t plane_stride = static_cast<size_t>(width) * sample_bytes;
  out->resize(plane_stride * rows * 2);
  uint8_t* cb = out->data();
  uint8_t* cr = cb + (plane_stride * rows);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  for (uint32_t y = 0; y < rows; ++y) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const uint8_t* row = interleaved + (static_cast<size_t>(y) * stride);
    for (uint32_t x = 0; x < width; ++x) {
      std::memcpy(cb + (y * plane_stride) + (static_cast<size_t>(x) * sample_bytes),
                  row + (static_cast<size_t>(2 * x) * sample_bytes), sample_bytes);
      std::memcpy(cr + (y * plane_stride) + (static_cast<size_t>(x) * sample_bytes),
                  row + (static_cast<size_t>(2 * x + 1) * sample_bytes), sample_bytes);
    }
    // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
}

// Moves every frame the table has ready into ready_, as pictures.
ovt_status PlaybackHost::pull_ready(HostError* err) {
  for (;;) {
    ovt_PlaybackFrame frame{};
    frame.struct_size = sizeof(frame);
    const ovt_status st = api_->next(dec_, &frame);
    if (st != OVT_OK) {
      set_error(err, "DEC-PLAY-0001", fmt::format("next failed: {}", ovt_status_string(st)));
      return st;
    }
    if (frame.ref == nullptr) {
      return OVT_OK;
    }
    pushed_since_output_ = 0;
    rejected_since_output_ = 0;
    const int d = resolve_decode_index(frame);
    ovt_Picture* pic = nullptr;
    if (d < 0 || !wrap(frame, d, &pic)) {
      api_->frame_release(frame.ref);  // a frame the index does not know, or a layout the API cannot carry
      ovt::log::write(ovt::log::Level::Warn, kModule, "DEC-PLAY-0001",
                      fmt::format("decoded frame dropped: {} (tag {})",
                                  d < 0 ? "no FrameInfo for it" : "unsupported layout", frame.opaque));
      continue;
    }
    last_shown_ = std::max(last_shown_, d);
    ready_.push_back(pic);
  }
}

void PlaybackHost::drop_ready() noexcept {
  for (ovt_Picture* pic : ready_) {
    picture_release(pic);
  }
  ready_.clear();
}

ovt_status PlaybackHost::seek(int display_index, HostError* err) {
  const auto* order = index().display_order();
  if (order == nullptr || display_index < 0 || static_cast<uint32_t>(display_index) >= order->size()) {
    return OVT_E_INVALID_ARG;
  }
  const int32_t target = order->Get(static_cast<uint32_t>(display_index));
  if (target < 0 || static_cast<uint32_t>(target) >= frame_count()) {
    return OVT_E_INVALID_ARG;
  }
  int32_t rap = stream_->raps.rap_before(target);
  if (rap >= 0 && leads_rap(static_cast<uint32_t>(target), rap)) {
    // A leading picture of its own RAP references the GOP before it: start at the RAP before that one.
    rap = rap > 0 ? stream_->raps.rap_before(rap - 1) : -1;
  }
  if (rap < 0) {  // DEC-PLAY-0002 (#1055, rc86)
    set_error(err, "DEC-PLAY-0002", fmt::format("no random access point that frame {} can be decoded from", target));
    return OVT_E_UNSUPPORTED;
  }
  // Already heading there: the target lies ahead of the feed within the current random access period.
  if (rap == current_rap_ && !ended_ && target >= last_shown_ + 1 && target >= current_rap_) {
    bool ahead = true;
    for (ovt_Picture* pic : ready_) {
      if (pic->id.display_index >= display_index) {
        ahead = false;  // a ready picture already passed the target: start over
        break;
      }
    }
    if (ahead) {
      target_display_ = display_index;
      return OVT_OK;
    }
  }
  if (const ovt_status st = restart_at(rap, err); st != OVT_OK) {
    return st;
  }
  target_display_ = display_index;
  return OVT_OK;
}

// Pushes the next frame of the feed (or flush() after the last one). Not pushed: the leading pictures of the random
// access point the decode started at and H.264 enhancement-layer frames (SVC/MVC), as the analysis Session does.
ovt_status PlaybackHost::feed_next(HostError* err) {
  if (static_cast<uint32_t>(next_decode_) >= frame_count()) {
    if (const ovt_status st = api_->flush(dec_); st != OVT_OK) {
      set_error(err, "DEC-PLAY-0001", fmt::format("flush failed: {}", ovt_status_string(st)));
      return st;
    }
    flushed_ = true;
    return OVT_OK;
  }
  const auto d = static_cast<uint32_t>(next_decode_++);
  const bool enhancement = stream_->codec == ovt::fb::Codec::H264 && index().frames()->Get(d)->layer_id() > 0;
  if (leads_rap(d, current_rap_) || enhancement) {
    ovt::log::write(ovt::log::Level::Debug, kModule, "",
                    fmt::format("playback: frame {} not pushed: {} of random access point {}", d,
                                enhancement ? "enhancement layer" : "leading picture", current_rap_));
    return OVT_OK;
  }
  return push_frame(d, err);
}

// The status of next() at the end of the stream: OVT_OK, or OVT_E_CORRUPT when the decode yielded no picture.
ovt_status PlaybackHost::end_of_stream(HostError* err) const {
  // §7.6.3: a table may take an access unit it cannot decode without an error (libavcodec logs a missing PPS and
  // goes on), so access units pushed since the last output frame with no picture from them are corrupt too
  // (#1190), as is a random access period whose every access unit was rejected.
  if (pushed_since_output_ > 0) {
    set_error(err, "DEC-PLAY-0001",
              fmt::format("no picture decoded from the {} access units since frame {} ({} rejected)",
                          pushed_since_output_, first_since_output_, rejected_since_output_));
    return OVT_E_CORRUPT;
  }
  if (emitted_since_rap_ == 0 && rejected_since_rap_ > 0 && rejected_since_rap_ == pushed_since_rap_) {
    set_error(err, "DEC-PLAY-0001", fmt::format("every access unit since frame {} was rejected", current_rap_));
    return OVT_E_CORRUPT;
  }
  return OVT_OK;
}

// A hardware table whose path libavcodec rejects (the hwaccel fails to initialise at the first packet) decodes in
// software from then on and reports it through is_hardware() (#1550). The id follows, once.
void PlaybackHost::note_fallback() noexcept {
  if (!hw_ || fell_back_.load() || api_->is_hardware(dec_) != 0) {
    return;
  }
  fell_back_.store(true);
  try {
    ovt::log::write(ovt::log::Level::Info, kModule, "",
                    fmt::format("playback: {} fell back to software; decoding as {}", id_, soft_id_));
  } catch (...) {  // the log must not stop a decode
  }
}

ovt_status PlaybackHost::next(ovt_Picture** out, HostError* err) {
  *out = nullptr;
  for (;;) {
    note_fallback();
    while (!ready_.empty()) {
      ovt_Picture* pic = ready_.front();
      ready_.pop_front();
      if (target_display_ >= 0 && pic->id.display_index < target_display_) {
        picture_release(pic);  // §7.6.3: pictures before the seek target are dropped
        continue;
      }
      target_display_ = -1;
      ++emitted_since_rap_;
      *out = pic;
      return OVT_OK;
    }
    if (ended_) {
      return end_of_stream(err);
    }
    if (!flushed_) {
      if (const ovt_status st = feed_next(err); st != OVT_OK) {
        return st;
      }
    }
    if (const ovt_status st = pull_ready(err); st != OVT_OK) {
      return st;
    }
    note_fallback();
    if (flushed_ && ready_.empty()) {
      ended_ = true;
    }
  }
}

// ---- ovt_Picture reference count ------------------------------------------------------------------------------------

ovt_Picture* new_owned_picture(std::vector<uint8_t> storage, const uint8_t** base) {
  auto box = std::make_unique<PictureBox>();
  box->owned = std::move(storage);
  box->picture.struct_size = sizeof(ovt_Picture);
  box->picture.opaque = box.get();
  *base = box->owned.data();
  return &box.release()->picture;
}

void picture_ref(ovt_Picture* picture) noexcept {
  if (PictureBox* box = box_of(picture); box != nullptr) {
    box->refs.fetch_add(1, std::memory_order_relaxed);
  }
}

void picture_release(ovt_Picture* picture) noexcept {
  PictureBox* box = box_of(picture);
  if (box == nullptr) {
    return;
  }
  if (box->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    if (box->api != nullptr) {
      box->api->frame_release(box->ref);
    }
    delete box;  // NOLINT(cppcoreguidelines-owning-memory): the box owns itself through the count
  }
}

}  // namespace ovt::decode
