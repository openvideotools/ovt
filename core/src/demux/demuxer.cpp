// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::demux::Demuxer (chapter 08 §8.7.1–§8.7.3, §8.7.5, §8.7.6; WI-1.230). OVT never inserts a bitstream
// filter here (§8.7.3): packets carry the container's bytes and offsets unchanged.

#include "demux/demuxer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/codec_id.h>
#include <libavcodec/codec_par.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
}

#include "container/diagnostics.h"

namespace ovt::demux {

namespace {

struct FormatAlias {
  std::string_view ovt;
  std::string_view lavf;
};

// §8.7.2 rule 5. "annexb" (H.264 or HEVC, decided by libavformat's probe) and "raw" are handled by the caller.
constexpr std::array kFormatAliases{
    FormatAlias{"isobmff", "mov,mp4,m4a,3gp,3g2,mj2"},
    FormatAlias{"ivf", "ivf"},
    FormatAlias{"obu", "obu"},
    FormatAlias{"y4m", "yuv4mpegpipe"},
    FormatAlias{"ebml", "matroska,webm"},
    FormatAlias{"mpegts", "mpegts"},
    FormatAlias{"mxf", "mxf"},
    // libavformat's own names for the Annex B cases (§8.7.2 rule 5: "h264"/"hevc" by sniffed codec, "av1" for
    // AV1 Annex B).
    FormatAlias{"h264", "h264"},
    FormatAlias{"hevc", "hevc"},
    FormatAlias{"av1", "av1"},
};

constexpr std::string_view kMovNames = "mov,mp4,m4a,3gp,3g2,mj2";

// The demuxers a probe may pick. "annexb" is H.264 or HEVC by sniffed codec (§8.7.2 rule 5), so its probe is limited
// to those two. SPEC-ASSUMPTION(#759): an empty hint probes only the demuxers of §8.7.2 rule 5, not every demuxer
// libavformat was built with; the rest (game and console audio formats, playlists, image sequences) are not inputs
// OVT analyses, and two of them (msf, vpk) hang or divide by zero on fuzzed bytes inside libavformat.
constexpr std::array<std::string_view, 2> kAnnexBProbe{"h264", "hevc"};
constexpr std::array<std::string_view, 10> kOpenProbe{kMovNames,       "ivf",    "obu", "av1",  "yuv4mpegpipe",
                                                      "matroska,webm", "mpegts", "mxf", "h264", "hevc"};
constexpr int64_t kIsobmffProbeSize = int64_t{5} << 20U;  // §8.7.2 rule 4

// |a - b| <= 1 without signed overflow (the rescaled DTS of a hostile table can be INT64_MIN or INT64_MAX).
bool within_one_tick(int64_t a, int64_t b) {
  int64_t diff = 0;
  if (__builtin_sub_overflow(a, b, &diff)) {
    return false;
  }
  return diff >= -1 && diff <= 1;
}

std::string av_error_text(int rc) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  if (av_strerror(rc, buf.data(), buf.size()) < 0) {
    return "libavformat error " + std::to_string(rc);
  }
  return {buf.data()};
}

ovt_status map_av_error(int rc, bool io_failed) {
  if (io_failed || rc == AVERROR(EIO)) {
    return OVT_E_IO;
  }
  if (rc == AVERROR(ENOMEM)) {
    return OVT_E_NOMEM;
  }
  if (rc == AVERROR_DEMUXER_NOT_FOUND || rc == AVERROR_DECODER_NOT_FOUND || rc == AVERROR_PATCHWELCOME ||
      rc == AVERROR(ENOSYS)) {
    return OVT_E_UNSUPPORTED;
  }
  return OVT_E_CORRUPT;  // AVERROR_INVALIDDATA, AVERROR_EOF inside a header, and everything else
}

// The probe avformat_open_input would run, done here so its pick can be checked against kAnnexBProbe / kOpenProbe
// first. The probed bytes stay buffered in the AVIOContext, so a later open reads from the start of the file.
ovt::Result<const AVInputFormat*> probe_format(detail::AvioAdapter& avio, std::string_view hint_format) {
  using R = ovt::Result<const AVInputFormat*>;
  const AVInputFormat* probed = nullptr;
  const int probe_rc = av_probe_input_buffer2(avio.context(), &probed, "", nullptr, 0, 0);
  if (probe_rc < 0 || probed == nullptr) {
    const int err = probe_rc < 0 ? probe_rc : AVERROR_INVALIDDATA;
    return R::error(map_av_error(err, avio.io_failed()), "demux: open failed: " + av_error_text(err));
  }
  const std::string_view name(probed->name);
  const auto allowed = [&](const auto& names) { return std::ranges::find(names, name) != names.end(); };
  if (hint_format == "annexb" ? !allowed(kAnnexBProbe) : !allowed(kOpenProbe)) {
    return R::error(OVT_E_UNSUPPORTED,
                    "demux: libavformat probed '" + std::string(name) + "', which is not an input format OVT opens");
  }
  return R::ok(probed);
}

std::span<AVStream* const> streams_of(const AVFormatContext* fmt) {
  if (fmt->streams == nullptr) {
    return {};
  }
  return {fmt->streams, fmt->nb_streams};
}

std::span<const uint8_t> extradata_of(const AVCodecParameters* par) {
  if (par->extradata == nullptr || par->extradata_size <= 0) {
    return {};
  }
  return {par->extradata, static_cast<size_t>(par->extradata_size)};
}

// §8.7.6: codec_private, its fourcc and the NAL length size from codecpar->extradata.
void fill_codec_private(StreamInfo& info, const AVCodecParameters* par) {
  const std::span<const uint8_t> extra = extradata_of(par);
  switch (par->codec_id) {
    case AV_CODEC_ID_H264:
      // avcC: configurationVersion 1; lengthSizeMinusOne is the low 2 bits of byte 4.
      if (extra.size() >= 5 && extra[0] == 0x01) {
        info.codec_private_fourcc = "avcC";
        info.codec_private.assign(extra.begin(), extra.end());
        info.nal_length_size = static_cast<uint8_t>((extra[4] & 0x03U) + 1U);
        info.length_prefixed = true;
      } else {
        info.codec_private_fourcc = "annexb";
        info.annexb_extradata.assign(extra.begin(), extra.end());
      }
      break;
    case AV_CODEC_ID_HEVC:
      // hvcC: configurationVersion 1, at least the 23-byte fixed part; lengthSizeMinusOne in byte 21.
      if (extra.size() >= 23 && extra[0] == 0x01) {
        info.codec_private_fourcc = "hvcC";
        info.codec_private.assign(extra.begin(), extra.end());
        info.nal_length_size = static_cast<uint8_t>((extra[21] & 0x03U) + 1U);
        info.length_prefixed = true;
      } else {
        info.codec_private_fourcc = "annexb";
        info.annexb_extradata.assign(extra.begin(), extra.end());
      }
      break;
    case AV_CODEC_ID_AV1:
      // av1C: marker 1, version 1 → first byte 0x81.
      if (extra.size() >= 4 && extra[0] == 0x81) {
        info.codec_private_fourcc = "av1C";
        info.codec_private.assign(extra.begin(), extra.end());
      }
      break;
    case AV_CODEC_ID_VP9:
      // libavformat parses vpcC into codecpar fields and leaves extradata empty; the raw payload comes from
      // Role A's TrackInfo.codec_private (WI-1.232). Only ISOBMFF/Matroska carry a vpcC box.
      if (par->codec_tag == MKTAG('v', 'p', '0', '9')) {
        info.codec_private_fourcc = "vpcC";
      }
      break;
    default:
      break;
  }
}

StreamInfo stream_info(const AVStream* st) {
  const AVCodecParameters* par = st->codecpar;
  StreamInfo info;
  info.avstream_index = st->index;
  info.container_track_id = st->id != 0 ? st->id : -1;
  info.codec = codec_from_av(par->codec_id);
  info.media_type = par->codec_type;
  info.time_base = st->time_base;
  info.nb_frames = st->nb_frames > 0 ? st->nb_frames : 0;
  info.duration = st->duration;
  fill_codec_private(info, par);
  return info;
}

}  // namespace

ovt::fb::Codec codec_from_av(AVCodecID id) noexcept {
  switch (id) {
    case AV_CODEC_ID_H264:
      return ovt::fb::Codec::H264;
    case AV_CODEC_ID_HEVC:
      return ovt::fb::Codec::H265;
    case AV_CODEC_ID_AV1:
      return ovt::fb::Codec::AV1;
    case AV_CODEC_ID_VP9:
      return ovt::fb::Codec::VP9;
    case AV_CODEC_ID_VVC:
      return ovt::fb::Codec::H266;
    case AV_CODEC_ID_MPEG2VIDEO:
      return ovt::fb::Codec::MPEG2;
    default:
      return ovt::fb::Codec::Unknown;
  }
}

std::optional<std::string_view> libavformat_name(std::string_view hint_format) noexcept {
  if (hint_format.empty() || hint_format == "annexb") {
    return std::string_view{};
  }
  for (const auto& alias : kFormatAliases) {
    if (alias.ovt == hint_format) {
      return alias.lavf;
    }
  }
  return std::nullopt;
}

Demuxer::Demuxer() = default;

Demuxer::~Demuxer() {
  av_packet_free(&pkt_);
  // §8.7.2 / WI-1.230 pitfall: close the format context before the AVIOContext and its buffer are freed.
  avformat_close_input(&fmt_);
  avio_.reset();
}

ovt::Result<std::unique_ptr<Demuxer>> Demuxer::open(std::shared_ptr<ovt::io::RandomAccessFile> file,
                                                    std::string_view hint_format, const ovt::fb::ContainerTree* tree) {
  using R = ovt::Result<std::unique_ptr<Demuxer>>;
  if (!file) {
    return R::error(OVT_E_INVALID_ARG, "demux: no file");
  }
  if (hint_format == "raw") {
    // rawvideo needs -video_size/-pixel_format/-framerate from a RawVideoFormat (§8.7.2 rule 5), which open()
    // does not take. WI-1.229 and WI-1.228 only deliver the container side; the metrics host reads raw and Y4M
    // pictures through container/raw_frames.h (WI-3.322, SPEC-ASSUMPTION(#1389)), which bypasses this demuxer.
    return R::error(OVT_E_UNSUPPORTED, "demux: raw input needs a RawVideoFormat");
  }
  const std::optional<std::string_view> lavf_name = libavformat_name(hint_format);
  if (!lavf_name) {
    return R::error(OVT_E_INVALID_ARG, "demux: unknown hint_format '" + std::string(hint_format) + "'");
  }
  const AVInputFormat* ifmt = nullptr;
  if (!lavf_name->empty()) {
    ifmt = av_find_input_format(std::string(*lavf_name).c_str());
    if (ifmt == nullptr) {
      return R::error(OVT_E_UNSUPPORTED, "demux: libavformat has no '" + std::string(*lavf_name) + "' demuxer");
    }
  }

  if (file->size() == 0) {
    // Acceptance test 3 of WI-1.230: some demuxers (mpegts) accept an empty input as a file without streams.
    return R::error(OVT_E_CORRUPT, "demux: empty file");
  }

  try {
    // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks): false positive (macOS libc++), every path destroys d
    std::unique_ptr<Demuxer> d(new Demuxer());
    d->file_ = std::move(file);
    d->tree_ = tree;
    d->avio_ = detail::AvioAdapter::create(d->file_);
    d->pkt_ = av_packet_alloc();
    AVFormatContext* fmt = avformat_alloc_context();
    if (!d->avio_ || d->pkt_ == nullptr || fmt == nullptr) {
      avformat_free_context(fmt);
      return R::error(OVT_E_NOMEM, "demux: out of memory");
    }
    fmt->pb = d->avio_->context();
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;

    if (ifmt == nullptr) {
      // Probed before the options below are built, so §8.7.2 rule 4 applies to the probed demuxer too.
      auto probed = probe_format(*d->avio_, hint_format);
      if (!probed) {
        avformat_free_context(fmt);
        return R::error(probed.status(), probed.message());
      }
      ifmt = probed.value();
    }
    // §8.7.2 rule 4. The options only apply to the demuxer that defines them; unknown ones stay in `opts`.
    AVDictionary* opts = nullptr;
    const std::string_view name(ifmt->name);  // set by the hint or by the probe above
    if (name == "mpegts") {
      av_dict_set(&opts, "fflags", "+genpts", 0);
    }
    if (name == kMovNames) {
      av_dict_set(&opts, "advanced_editlist", "0", 0);
      av_dict_set(&opts, "ignore_editlist", "0", 0);
      av_dict_set(&opts, "export_all", "1", 0);
      av_dict_set(&opts, "probesize", std::to_string(kIsobmffProbeSize).c_str(), 0);
    }
    // On failure avformat_open_input frees `fmt` (and sets it to null) but not the custom pb.
    const int rc = avformat_open_input(&fmt, nullptr, ifmt, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
      return R::error(map_av_error(rc, d->avio_->io_failed()), "demux: open failed: " + av_error_text(rc));
    }
    d->fmt_ = fmt;
    const int info_rc = avformat_find_stream_info(d->fmt_, nullptr);
    if (info_rc < 0) {
      return R::error(map_av_error(info_rc, d->avio_->io_failed()),
                      "demux: stream probe failed: " + av_error_text(info_rc));
    }
    if (d->fmt_->nb_streams == 0) {
      return R::error(OVT_E_CORRUPT, "demux: no streams found");
    }
    for (const AVStream* st : streams_of(d->fmt_)) {
      d->streams_.push_back(stream_info(st));
    }
    d->selected_.assign(d->streams_.size(), true);
    return R::ok(std::move(d));
  } catch (const std::bad_alloc&) {
    return R::error(OVT_E_NOMEM, "demux: out of memory");
  } catch (const std::exception& e) {
    return R::error(OVT_E_INTERNAL, std::string("demux: ") + e.what());
  }
}

void Demuxer::select_streams(std::span<const int> avstream_indices) {
  selected_.assign(streams_.size(), false);
  for (const int idx : avstream_indices) {
    if (idx >= 0 && static_cast<size_t>(idx) < selected_.size()) {
      selected_[static_cast<size_t>(idx)] = true;
    }
  }
  const std::span<AVStream* const> sts = streams_of(fmt_);
  for (size_t i = 0; i < sts.size() && i < selected_.size(); ++i) {
    sts[i]->discard = selected_[i] ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
}

ovt::Result<std::optional<Packet>> Demuxer::read_packet() {
  using R = ovt::Result<std::optional<Packet>>;
  av_packet_unref(pkt_);  // the previous Packet::data dies here
  for (;;) {
    const int rc = av_read_frame(fmt_, pkt_);
    if (rc == AVERROR_EOF && !avio_->io_failed()) {
      return R::ok(std::nullopt);
    }
    if (rc < 0) {
      return R::error(map_av_error(rc, avio_->io_failed()), "demux: read failed: " + av_error_text(rc));
    }
    const int idx = pkt_->stream_index;
    // Not every demuxer honours AVDISCARD_ALL, and a stream may appear after open (AVFMTCTX_NOHEADER).
    if (idx < 0 || static_cast<size_t>(idx) >= selected_.size() || !selected_[static_cast<size_t>(idx)]) {
      av_packet_unref(pkt_);
      continue;
    }
    Packet p;
    p.avstream_index = idx;
    p.pts = pkt_->pts;
    p.dts = pkt_->dts;
    p.duration = pkt_->duration;
    p.file_pos = pkt_->pos;
    p.keyframe = (static_cast<unsigned>(pkt_->flags) & static_cast<unsigned>(AV_PKT_FLAG_KEY)) != 0U;
    if (const auto it = maps_.find(idx); it != maps_.end()) {
      p.sample_index = map_sample_index(it->second, streams_[static_cast<size_t>(idx)], *pkt_);
    }
    if (pkt_->data != nullptr && pkt_->size > 0) {
      p.data = std::span<const uint8_t>(pkt_->data, static_cast<size_t>(pkt_->size));
    }
    return R::ok(p);
  }
}

Status Demuxer::seek_to_time(int avstream_index, int64_t ts, bool backward) {
  if (avstream_index < 0 || static_cast<size_t>(avstream_index) >= streams_.size()) {
    return Status::error(OVT_E_INVALID_ARG, "demux: stream index out of range");
  }
  av_packet_unref(pkt_);
  // §8.7.5: backward → last sync point at or before ts; forward → first at or after ts.
  const int64_t min_ts = backward ? std::numeric_limits<int64_t>::min() : ts;
  const int64_t max_ts = backward ? ts : std::numeric_limits<int64_t>::max();
  const int rc = avformat_seek_file(fmt_, avstream_index, min_ts, ts, max_ts, backward ? AVSEEK_FLAG_BACKWARD : 0);
  if (rc < 0) {
    const ovt_status s = avio_->io_failed() ? OVT_E_IO : rc == AVERROR(ENOMEM) ? OVT_E_NOMEM : OVT_E_UNSUPPORTED;
    return Status::error(s, "demux: seek failed: " + av_error_text(rc));
  }
  return Status::ok();
}

SampleMap sample_map_from(const ovt::fb::SampleTableT& table) {
  SampleMap m;
  m.offset = table.offset;
  m.dts = table.dts;
  m.timescale = table.timescale;
  // `count` is authoritative when a table was truncated (CNT-2031); the vectors are never longer.
  const size_t n = std::min<size_t>(table.count, m.offset.size());
  m.offset.resize(n);
  // A timescale above INT32_MAX does not fit AVRational::den; such a table maps by offset only.
  if (m.dts.size() < n || m.timescale == 0 || m.timescale > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
    m.dts.clear();
    m.timescale = 0;
  } else {
    m.dts.resize(n);
  }
  return m;
}

void Demuxer::set_sample_map(int avstream_index, SampleMap map) {
  if (avstream_index < 0 || static_cast<size_t>(avstream_index) >= streams_.size()) {
    return;
  }
  StreamMapState st;
  st.map = std::move(map);
  maps_[avstream_index] = std::move(st);
}

namespace {

// §8.7.3 step 1: the sample whose offset is `pos`; the cursor's successor is tried first. -1 if none.
int64_t find_by_offset(const SampleMap& m, int64_t cursor, int64_t pos) {
  if (pos < 0 || m.offset.empty()) {
    return -1;
  }
  const auto upos = static_cast<uint64_t>(pos);
  const auto next = static_cast<size_t>(cursor + 1);
  if (next < m.offset.size() && m.offset[next] == upos) {
    return static_cast<int64_t>(next);
  }
  const auto it = std::ranges::lower_bound(m.offset, upos);
  return it != m.offset.end() && *it == upos ? it - m.offset.begin() : -1;
}

// §8.7.3 step 2: the sample whose DTS, rescaled to the stream time base, is within one tick of `dts`. av_rescale_q
// saturates to INT64_MIN on overflow, which never matches. -1 if none.
int64_t find_by_dts(const SampleMap& m, AVRational time_base, int64_t dts) {
  if (dts == AV_NOPTS_VALUE || m.dts.empty() || time_base.num <= 0 || time_base.den <= 0) {
    return -1;
  }
  const AVRational track_tb{1, static_cast<int>(m.timescale)};
  const auto scaled = [&](size_t i) { return av_rescale_q(m.dts[i], track_tb, time_base); };
  size_t lo = 0;
  size_t hi = m.dts.size();
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (scaled(mid) < dts) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  for (const size_t cand : {lo, lo == 0 ? lo : lo - 1}) {
    if (cand < m.dts.size() && within_one_tick(scaled(cand), dts)) {
      return static_cast<int64_t>(cand);
    }
  }
  return -1;
}

}  // namespace

// The sample of the block at `pos` that follows `cursor` (SPEC-ASSUMPTION(#1559)): the next sample when it belongs to
// that block, else the block's first sample unless `cursor` is already in it (more packets than frames: -1).
int64_t sample_by_block_pos(const SampleMap& m, int64_t cursor, int64_t pos) {
  if (m.block_pos.size() != m.offset.size() || pos < 0) {
    return -1;
  }
  const auto upos = static_cast<uint64_t>(pos);
  const auto n = static_cast<int64_t>(m.block_pos.size());
  if (cursor + 1 < n && cursor + 1 >= 0 && m.block_pos[static_cast<size_t>(cursor + 1)] == upos) {
    return cursor + 1;
  }
  if (cursor >= 0 && cursor < n && m.block_pos[static_cast<size_t>(cursor)] == upos) {
    return -1;
  }
  const auto it = std::lower_bound(m.block_pos.begin(), m.block_pos.end(), upos);
  return it != m.block_pos.end() && *it == upos ? static_cast<int64_t>(it - m.block_pos.begin()) : -1;
}

int64_t Demuxer::map_sample_index(StreamMapState& st, const StreamInfo& info, const AVPacket& pkt) {
  int64_t found = st.map.block_pos.empty() ? find_by_offset(st.map, st.cursor, pkt.pos)
                                           : sample_by_block_pos(st.map, st.cursor, pkt.pos);
  if (found < 0) {
    found = find_by_dts(st.map, info.time_base, pkt.dts);
  }
  if (found < 0) {
    if (!st.unmapped_reported) {
      st.unmapped_reported = true;
      const auto& d = container::diag(container::DiagCode::CNT_0904);
      ovt::fb::DiagnosticT diag;
      diag.severity = static_cast<ovt::fb::Severity>(d.severity);
      diag.code = std::string(d.code);
      diag.message = "stream " + std::to_string(info.avstream_index) + ": packet at position " +
                     std::to_string(pkt.pos) + " has no container sample (sample_index = -1)";
      diag.spec_ref = std::string(d.spec_ref);
      diagnostics_.push_back(std::move(diag));
    }
    return -1;
  }
  st.cursor = found;
  return found;
}

Status Demuxer::seek_to_sample(int avstream_index, int64_t sample_index) {
  if (avstream_index < 0 || static_cast<size_t>(avstream_index) >= streams_.size()) {
    return Status::error(OVT_E_INVALID_ARG, "demux: stream index out of range");
  }
  const auto it = maps_.find(avstream_index);
  if (it == maps_.end()) {
    return Status::error(OVT_E_UNSUPPORTED, "demux: no sample map for the stream");
  }
  StreamMapState& st = it->second;
  const SampleMap& m = st.map;
  if (sample_index < 0 || static_cast<uint64_t>(sample_index) >= m.offset.size()) {
    return Status::error(OVT_E_INVALID_ARG, "demux: sample index out of range");
  }
  const auto idx = static_cast<size_t>(sample_index);
  st.cursor = -1;
  const AVRational tb = streams_[static_cast<size_t>(avstream_index)].time_base;
  if (!m.dts.empty() && tb.num > 0 && tb.den > 0) {
    // §8.7.5: ts = dts[i] rescaled to the stream time base, backward seek to the sync sample at or before it.
    const int64_t ts = av_rescale_q(m.dts[idx], AVRational{1, static_cast<int>(m.timescale)}, tb);
    if (ts != std::numeric_limits<int64_t>::min()) {  // av_rescale_q saturates to INT64_MIN on overflow
      Status s = seek_to_time(avstream_index, ts, true);
      if (s.has_value() || s.status() != OVT_E_UNSUPPORTED) {
        return s;
      }
    }
  }
  // Elementary streams (or an input libavformat cannot seek by time): jump the AVIOContext to the sample's offset
  // (OVT owns it, §8.7.5) and flush libavformat's parser state. The next packet starts at that sample.
  av_packet_unref(pkt_);
  if (avio_seek(fmt_->pb, static_cast<int64_t>(m.offset[idx]), SEEK_SET) < 0) {
    return Status::error(avio_->io_failed() ? OVT_E_IO : OVT_E_UNSUPPORTED, "demux: seek to the sample offset failed");
  }
  avformat_flush(fmt_);
  st.cursor = sample_index - 1;
  return Status::ok();
}

}  // namespace ovt::demux
