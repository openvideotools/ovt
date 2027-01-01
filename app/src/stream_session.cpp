// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "stream_session.h"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1Char>
#include <QMetaObject>
#include <QScopeGuard>
#include <QVariantMap>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>

#include "flatbuffers/flatbuffers.h"
#include "models/container_tree_model.h"
#include "models/file_diagnostics.h"
#include "ovt_container_generated.h"
#include "platform/android_content.h"

namespace ovt::app {

namespace {

QString key(const char* text) {
  return QString::fromLatin1(text);
}

std::vector<std::uint8_t> take(ovt_Buffer& buffer) {
  std::vector<std::uint8_t> bytes;
  if (buffer.data != nullptr) {
    const std::span<const std::uint8_t> view(buffer.data, buffer.size);
    bytes.assign(view.begin(), view.end());
  }
  ovt_buffer_free(&buffer);
  return bytes;
}

// The library behind the chain.
class CoreApi final : public StreamCoreApi {
 public:
  ovt_status file_open(const QString& path, ovt_File** out) override {
    // Android keeps a Storage Access Framework document as its content:// URI (§11.2.6); the core reads it through a
    // descriptor from the ContentResolver, which it takes over (WI-A.452b): by URI, not through the ovt_jni_open_fd
    // handle of OvtSession (§11.5.6, #1204).
    if (isContentUri(path)) {
      const int fd = openContentFd(path);
      if (fd < 0) {
        *out = nullptr;
        return OVT_E_IO;
      }
      const QByteArray name = uriDisplayName(path).toUtf8();
      return ovt_file_open_fd(fd, 0, 1, name.constData(), out);
    }
    return ovt_file_open(path.toUtf8().constData(), out);
  }
  ovt_status container_open(ovt_File* file, ovt_Container** out) override { return ovt_container_open(file, out); }
  ovt_status container_open_raw(ovt_File* file, const QString& raw_format, ovt_Container** out) override {
    return ovt_container_open_format(file, "raw", raw_format.toUtf8().constData(), nullptr, out);
  }
  int track_count(ovt_Container* container) override { return ovt_container_track_count(container); }
  ovt_status track_info(ovt_Container* container, int track_index, std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_container_track_info(container, track_index, &buffer);
    out = take(buffer);
    return status;
  }
  ovt_status stream_open(ovt_Container* container, int track_index, ovt_Stream** out) override {
    return ovt_stream_open(container, track_index, out);
  }
  std::uint8_t stream_codec(ovt_Stream* stream) override { return ovt_stream_codec(stream); }
  ovt_status build_index(ovt_Stream* stream, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_stream_build_index(stream, job, &buffer);
    out = take(buffer);
    return status;
  }
  ovt_status analysis_open(ovt_Stream* stream, ovt_Analysis** out) override {
    return ovt_analysis_open(stream, nullptr, out);
  }
  std::unique_ptr<FrameAnalyzer> make_analyzer(ovt_Analysis* analysis) override {
    return std::make_unique<CoreFrameAnalyzer>(analysis);
  }
  std::unique_ptr<FrameDecoder> make_decoder(ovt_Stream* stream,
                                             const std::shared_ptr<std::timed_mutex>& stream_lock) override {
    return std::make_unique<CoreFrameDecoder>(stream, stream_lock);
  }
  ovt_status hrd_trace(ovt_Stream* stream, int sched_sel_idx, bool nal_hrd, std::vector<std::uint8_t>& out) override {
    ovt_HrdOptions options{};
    options.struct_size = sizeof(ovt_HrdOptions);
    options.sched_sel_idx = sched_sel_idx;
    options.nal_hrd = nal_hrd ? 1 : 0;
    options.initial_removal_delay_override = -1;
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_index_hrd_trace(stream, &options, &buffer);
    out = take(buffer);
    return status;
  }
  std::vector<DiagnosticEntry> container_diagnostics(ovt_Container* container) override {
    const ovt_Buffer tree = ovt_container_tree(container);  // owned by the handle: not freed here
    return ovt::app::container_diagnostics(tree.data, tree.size);
  }
  ovt_status hdr_metadata(ovt_Container* container, int track_index, ovt_Job* job,
                          std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_container_hdr_metadata(container, track_index, job, &buffer, nullptr);
    out = take(buffer);
    return status;
  }
  ovt_status stream_color(ovt_Stream* stream, ovt_ColorDescription& out) override {
    return ovt_stream_color(stream, &out);
  }
  ovt_status unit_syntax(ovt_Stream* stream, std::uint32_t unit_index, std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_stream_unit_syntax(stream, unit_index, &buffer);
    out = take(buffer);
    return status;
  }
  ovt_status extract(ovt_Stream* stream, const std::vector<std::uint32_t>& units, const char* to_format,
                     std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_stream_extract(stream, units.data(), units.size(), to_format, &buffer);
    out = take(buffer);
    return status;
  }
  ovt_status min_cvs_units(ovt_Stream* stream, int decode_index, bool with_sei,
                           std::vector<std::uint8_t>& out) override {
    ovt_Buffer buffer{nullptr, 0};
    const ovt_status status = ovt_stream_min_cvs_units(stream, decode_index, with_sei ? 1 : 0, &buffer);
    out = take(buffer);
    return status;
  }
  ovt_status container_tree(ovt_Container* container, std::vector<std::uint8_t>& out) override {
    // Owned by the handle (rule 3b): copied, never freed.
    const ovt_Buffer tree = ovt_container_tree(container);
    out.clear();
    if (tree.data == nullptr || tree.size == 0) {
      return OVT_E_UNSUPPORTED;
    }
    const std::span<const std::uint8_t> view(tree.data, tree.size);
    out.assign(view.begin(), view.end());
    return OVT_OK;
  }
  ovt_status container_brief(ovt_Container* container, ContainerBrief& out) override {
    out = ContainerBrief{};
    const char* format = ovt_container_format(container);
    out.format = format != nullptr ? QString::fromUtf8(format) : QString();
    out.track_count = ovt_container_track_count(container);
    const ovt_Buffer tree_buf = ovt_container_tree(container);
    if (tree_buf.data == nullptr || tree_buf.size == 0) {
      out.valid = true;
      return OVT_OK;
    }
    const auto* tree = flatbuffers::GetRoot<fb::ContainerTree>(tree_buf.data);
    if (tree->root() != nullptr) {
      for (const fb::BoxNode* box : *tree->root()) {
        if (box->fourcc() == nullptr || box->fourcc()->string_view() != "ftyp" || box->file_span() == nullptr) {
          continue;
        }
        constexpr std::uint64_t kMaxFtypBytes = 4096;
        const auto len = static_cast<std::uint32_t>(std::min<std::uint64_t>(box->file_span()->length(), kMaxFtypBytes));
        ovt_Buffer b{nullptr, 0};
        if (ovt_container_bytes(container, box->file_span()->offset(), len, &b) == OVT_OK) {
          const std::vector<std::uint8_t> bytes = take(b);
          // size(4) type(4) major(4) minor(4) compatible(4 each)
          const QByteArray raw(reinterpret_cast<const char*>(bytes.data()),  // NOLINT(*-reinterpret-cast)
                               static_cast<qsizetype>(bytes.size()));
          if (raw.size() >= 16) {
            out.brands << QString::fromLatin1(raw.mid(8, 4));
            for (qsizetype at = 16; at + 4 <= raw.size(); at += 4) {
              out.brands << QString::fromLatin1(raw.mid(at, 4));
            }
          }
        }
        break;
      }
    }
    out.valid = true;
    return OVT_OK;
  }
  void analysis_close(ovt_Analysis* analysis) override { ovt_analysis_close(analysis); }
  void stream_close(ovt_Stream* stream) override { ovt_stream_close(stream); }
  void container_close(ovt_Container* container) override { ovt_container_close(container); }
  void file_close(ovt_File* file) override { ovt_file_close(file); }
  QString last_error() override {
    const char* json = ovt_last_error_json();
    const QJsonObject error = QJsonDocument::fromJson(QByteArray(json != nullptr ? json : "null")).object();
    if (error.isEmpty()) {
      return {};
    }
    const QString code = error.value(key("code")).toString();
    const QString message = error.value(key("message")).toString();
    return code.isEmpty() ? message : code + QStringLiteral(": ") + message;
  }
};

std::uint8_t to_codec(fb::Codec codec) {
  return static_cast<std::uint8_t>(codec);
}

// One TrackInfo FlatBuffer as a track list entry; false when the bytes do not verify.
bool parse_track(const std::vector<std::uint8_t>& bytes, int index, TrackEntry& entry) {
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  if (!verifier.VerifyBuffer<fb::TrackInfo>(nullptr)) {
    return false;
  }
  const auto* info = flatbuffers::GetRoot<fb::TrackInfo>(bytes.data());
  entry.index = index;
  entry.video = info->handler() == fb::HandlerType::Video;
  entry.codec = to_codec(info->codec());
  entry.fourcc =
      info->sample_entry_fourcc() != nullptr ? QString::fromStdString(info->sample_entry_fourcc()->str()) : QString();
  entry.width = static_cast<int>(info->coded_width());
  entry.height = static_cast<int>(info->coded_height());
  entry.elementary = info->timescale() == 0;  // the single record of an Annex B or OBU stream (#1554)
  return true;
}

}  // namespace

ovt_status StreamCoreApi::container_open_raw(ovt_File* /*file*/, const QString& /*raw_format*/,
                                             ovt_Container** /*out*/) {
  return OVT_E_UNSUPPORTED;
}

std::unique_ptr<FrameDecoder> StreamCoreApi::make_decoder(ovt_Stream* /*stream*/,
                                                          const std::shared_ptr<std::timed_mutex>& /*stream_lock*/) {
  return nullptr;
}

std::vector<DiagnosticEntry> StreamCoreApi::container_diagnostics(ovt_Container* /*container*/) {
  return {};
}

ovt_status StreamCoreApi::hrd_trace(ovt_Stream* /*stream*/, int /*sched_sel_idx*/, bool /*nal_hrd*/,
                                    std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::hdr_metadata(ovt_Container* /*container*/, int /*track_index*/, ovt_Job* /*job*/,
                                       std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::stream_color(ovt_Stream* /*stream*/, ovt_ColorDescription& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::unit_syntax(ovt_Stream* /*stream*/, std::uint32_t /*unit_index*/,
                                      std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::extract(ovt_Stream* /*stream*/, const std::vector<std::uint32_t>& /*units*/,
                                  const char* /*to_format*/, std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::min_cvs_units(ovt_Stream* /*stream*/, int /*decode_index*/, bool /*with_sei*/,
                                        std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::container_tree(ovt_Container* /*container*/, std::vector<std::uint8_t>& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

ovt_status StreamCoreApi::container_brief(ovt_Container* /*container*/, ContainerBrief& /*out*/) {
  return OVT_E_UNSUPPORTED;
}

std::shared_ptr<StreamCoreApi> coreStreamApi() {
  return std::make_shared<CoreApi>();
}

// ---- Track choice ----------------------------------------------------------------------------------------------

QString codecName(std::uint8_t codec) {
  switch (static_cast<fb::Codec>(codec)) {
    case fb::Codec::H264:
      return QStringLiteral("H.264");
    case fb::Codec::H265:
      return QStringLiteral("H.265");
    case fb::Codec::AV1:
      return QStringLiteral("AV1");
    case fb::Codec::VP9:
      return QStringLiteral("VP9");
    case fb::Codec::H266:
      return QStringLiteral("H.266");
    case fb::Codec::MPEG2:
      return QStringLiteral("MPEG-2");
    default:
      return QStringLiteral("unknown codec");
  }
}

QString codecSlug(std::uint8_t codec) {
  switch (static_cast<fb::Codec>(codec)) {
    case fb::Codec::H264:
      return QStringLiteral("h264");
    case fb::Codec::H265:
      return QStringLiteral("h265");
    case fb::Codec::AV1:
      return QStringLiteral("av1");
    default:
      return QStringLiteral("unknown");
  }
}

bool TrackEntry::eligible() const {
  const auto value = static_cast<fb::Codec>(codec);
  return elementary || (video && (value == fb::Codec::H264 || value == fb::Codec::H265 || value == fb::Codec::AV1));
}

QString TrackEntry::label() const {
  QString text = QStringLiteral("Track %1 · %2").arg(index).arg(video ? codecName(codec) : QStringLiteral("not video"));
  if (!fourcc.isEmpty()) {
    text += QStringLiteral(" (%1)").arg(fourcc);
  }
  if (width > 0 && height > 0) {
    text += QStringLiteral(" · %1×%2").arg(width).arg(height);
  }
  return text;
}

int chooseTrack(const std::vector<TrackEntry>& tracks, int stored) {
  const auto named = std::ranges::find(tracks, stored, &TrackEntry::index);
  if (named != tracks.end() && named->eligible()) {
    return stored;
  }
  const auto first = std::ranges::find_if(tracks, &TrackEntry::eligible);
  return first == tracks.end() ? -1 : first->index;
}

// ---- StreamSession ---------------------------------------------------------------------------------------------

// Serialises the calls that use the session's ovt_Stream outside the index job (chapter 12 §12.3.1 rule 4: one thread
// at a time on a stream handle). The callers: the HRD trace job, the export jobs, the Picture feed's decoder open
// (CoreFrameDecoder, blocking lock off the GUI thread) and the Syntax panel's on-demand unit syntax (GUI thread,
// 200 ms wait). Add any new off-index-job call on the stream here.
// Lock order (D, #1531): a CoreFrameDecoder's decode mutex first, then this one, taken only while it opens. None of the
// holders above calls FrameDecoder::decode() (they call the C API on the stream), so nothing takes the two in the other
// order. The ContainerGuard (tree, expand and byte reads, #1507) is a separate lock that decode() never takes: the
// export jobs take the stream lock and then the container lock, and neither is held while a FrameDecoder runs.
struct StreamGuard {
  std::shared_ptr<std::timed_mutex> mutex = std::make_shared<std::timed_mutex>();
  std::atomic<bool> closed{false};  // set by close() on the GUI thread, before any handle closes
  std::shared_ptr<StreamCoreApi> api;
  ovt_Stream* stream = nullptr;
};

// The handles of one session. Destroying it closes them in the reverse order of opening (step 4); only once no job
// of the session runs.
struct StreamHandles {
  std::shared_ptr<StreamCoreApi> api;
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Analysis* analysis = nullptr;
  std::unique_ptr<FrameAnalyzer> analyzer;  // over `analysis`
  std::unique_ptr<FrameDecoder> decoder;    // over `stream` (WI-1.468); closed first
  std::unique_ptr<FrameDecoder> decoder_b;  // a second, independent one over `stream` for compare slot B (WI-2.486d)
  std::shared_ptr<StreamGuard> guard = std::make_shared<StreamGuard>();
  bool leak = false;  // set when a job may still use the handles and the deferred close could not be set up

  explicit StreamHandles(std::shared_ptr<StreamCoreApi> core) : api(std::move(core)) {}
  StreamHandles(const StreamHandles&) = delete;
  StreamHandles& operator=(const StreamHandles&) = delete;
  StreamHandles(StreamHandles&&) = delete;
  StreamHandles& operator=(StreamHandles&&) = delete;
  ~StreamHandles() {
    if (leak) {  // never close under a running job: leaking at out-of-memory is the lesser harm
      [[maybe_unused]] const FrameAnalyzer* leaked = analyzer.release();
      [[maybe_unused]] const FrameDecoder* leaked_decoder = decoder.release();
      [[maybe_unused]] const FrameDecoder* leaked_decoder_b = decoder_b.release();
      return;
    }
    decoder_b.reset();
    decoder.reset();
    analyzer.reset();
    if (analysis != nullptr) {
      api->analysis_close(analysis);
    }
    if (stream != nullptr) {
      api->stream_close(stream);
    }
    if (container != nullptr) {
      api->container_close(container);
    }
    if (file != nullptr) {
      api->file_close(file);
    }
  }
};

// What the job hands back to the GUI thread. Written by the worker, read after jobFinished (the job's phase is an
// atomic written after the body returns, so the writes happen before the read).
struct StreamSession::Result {
  std::vector<TrackEntry> tracks;
  int track = -1;
  std::vector<std::uint8_t> index;
  std::vector<DiagnosticEntry> container_diagnostics;
  std::vector<std::uint8_t> hdr;  // HdrMetadata; empty when the core has none (hdr_unavailable says why)
  std::optional<ovt_ColorDescription> stream_color;  // ovt_stream_color where there is no HdrMetadata (WI-1.240b)
  QString hdr_unavailable;
  std::vector<std::uint8_t> track_info;  // TrackInfo of the chosen track; empty for an elementary stream
  ContainerBrief brief;
  QString analysis_unavailable;  // "CODE: message" when no analysis session can exist (Spec rc126 (#1623))
  QString error;
  bool raw_video = false;  // a Y4M or raw YUV stream: no index, the decoder id "raw" (WI-1.132b)
};

namespace {

// The HDR panel's table (#1262), after the index. ISOBMFF files give the core's HdrMetadata table. Where the container
// has none (an elementary stream, or a format without the view such as MPEG-TS), the panel shows the stream's own
// colour description from ovt_stream_color instead (WI-1.240b). A failure only empties the panel, with a sentence that
// says why, never a bare status code. Returns OVT_E_CANCELLED when the job was cancelled, else OVT_OK.
ovt_status read_hdr_metadata(JobContext& ctx, StreamCoreApi& api, StreamHandles& handles,
                             StreamSession::Result& result) {
  const auto chosen = std::ranges::find(result.tracks, result.track, &TrackEntry::index);
  const bool elementary = chosen != result.tracks.end() && chosen->elementary;
  ovt_status status = OVT_E_UNSUPPORTED;
  if (!elementary) {
    status = api.hdr_metadata(handles.container, result.track, ctx.handle(), result.hdr);
    if (status == OVT_OK || status == OVT_E_CANCELLED) {
      return status;
    }
    result.hdr.clear();
  }
  if (status == OVT_E_UNSUPPORTED) {
    ovt_ColorDescription color{};
    color.struct_size = sizeof color;
    if (api.stream_color(handles.stream, color) == OVT_OK) {
      result.stream_color = color;
      return OVT_OK;
    }
    result.hdr_unavailable =
        elementary ? StreamSession::tr(
                         "A raw elementary stream has no container metadata, and the core found no colour "
                         "description in its bitstream.")
                   : StreamSession::tr("The core does not read HDR metadata from this container format yet.");
    return OVT_OK;
  }
  const QString detail = api.last_error();
  result.hdr_unavailable = detail.isEmpty() ? StreamSession::tr("The core could not read it.")
                                            : StreamSession::tr("The core could not read it (%1).").arg(detail);
  return OVT_OK;
}

// Spec rc126 (#1623): no plugin for the codec (DEC-PLUGIN-0001) or one that cannot be used (OVT_E_PLUGIN): the
// session can never exist, so the modes read "n/a (plugin)". Other failures keep the ordinary states (empty result).
QString analysis_unavailable(StreamCoreApi& api, ovt_Stream* stream, ovt_status status) {
  if (status != OVT_E_UNSUPPORTED && status != OVT_E_PLUGIN) {
    return {};
  }
  QString reason = api.last_error();
  if (!reason.isEmpty()) {
    return reason;
  }
  const QString codec = codecSlug(api.stream_codec(stream));
  return status == OVT_E_UNSUPPORTED
             ? QStringLiteral("DEC-PLUGIN-0001: decoder plugin not installed (%1)").arg(codec)
             : QStringLiteral("ANA-PLG-0001: analysis plugin could not be used (%1)").arg(codec);
}

bool is_raw_container(const QString& format) {
  return format == QLatin1String("y4m") || format == QLatin1String("raw");
}

// The one track of a Y4M or raw stream: track 0, marked as a clockless elementary video track. Returns its index.
int use_raw_track(std::vector<TrackEntry>& tracks) {
  if (tracks.empty() || tracks.front().index != 0) {
    tracks.insert(tracks.begin(), TrackEntry{});
  }
  tracks.front().video = true;
  tracks.front().elementary = true;
  return 0;
}

// A headerless raw file opens with the dialog's format, any other file by its signature.
ovt_status open_container(StreamCoreApi& api, StreamHandles& handles, const QString& raw_format) {
  return raw_format.isEmpty() ? api.container_open(handles.file, &handles.container)
                              : api.container_open_raw(handles.file, raw_format, &handles.container);
}

// The Picture panel's decoder (opens on its first frame) and slot B's (opens on slot B's first frame).
void make_decoders(StreamCoreApi& api, StreamHandles& handles) {
  handles.decoder = api.make_decoder(handles.stream, handles.guard->mutex);
  handles.decoder_b = api.make_decoder(handles.stream, handles.guard->mutex);
}

// Fills result.tracks from the container's track records; returns the TrackInfo bytes parallel to it.
std::vector<std::vector<std::uint8_t>> list_tracks(StreamCoreApi& api, StreamHandles& handles,
                                                   StreamSession::Result& result) {
  const int count = api.track_count(handles.container);
  std::vector<std::vector<std::uint8_t>> infos;
  for (int i = 0; i < count; ++i) {
    std::vector<std::uint8_t> bytes;
    TrackEntry entry;
    if (api.track_info(handles.container, i, bytes) == OVT_OK && parse_track(bytes, i, entry)) {
      result.tracks.push_back(std::move(entry));
      infos.push_back(std::move(bytes));
    }
  }
  if (result.tracks.empty()) {  // a reader without track records: track 0
    TrackEntry entry;
    entry.video = true;
    entry.elementary = true;
    result.tracks.push_back(entry);
  }
  return infos;
}

// Steps 1, 2 and the open half of step 4, on the job's worker thread.
ovt_status run_open(JobContext& ctx, StreamCoreApi& api, StreamHandles& handles, const QString& path, int stored,
                    const QString& raw_format, StreamSession::Result& result) {
  const auto fail = [&](ovt_status status) {
    result.error = api.last_error();
    return status;
  };
  if (const ovt_status status = api.file_open(path, &handles.file); status != OVT_OK) {
    return fail(status);
  }
  if (const ovt_status status = open_container(api, handles, raw_format); status != OVT_OK) {
    return fail(status);
  }
  result.container_diagnostics = api.container_diagnostics(handles.container);
  (void)api.container_brief(handles.container, result.brief);
  const std::vector<std::vector<std::uint8_t>> infos = list_tracks(api, handles, result);  // TrackInfo bytes
  // §7.6.3 step 0 (WI-1.132, #1774): a Y4M or raw YUV stream has the single track 0, codec Unknown, no unit map and no
  // StreamIndex; the decoder id "raw" reads its pictures by display index.
  result.raw_video = !raw_format.isEmpty() || is_raw_container(result.brief.format);
  result.track = result.raw_video ? use_raw_track(result.tracks) : chooseTrack(result.tracks, stored);
  for (std::size_t k = 0; k < infos.size() && k < result.tracks.size(); ++k) {
    if (result.tracks[k].index == result.track) {
      result.track_info = infos[k];
    }
  }
  if (result.track < 0) {
    result.error = QStringLiteral("no H.264, H.265 or AV1 video track (FR-GEN-005)");
    return OVT_E_UNSUPPORTED;
  }
  if (ctx.cancelled()) {
    return OVT_E_CANCELLED;
  }
  if (const ovt_status status = api.stream_open(handles.container, result.track, &handles.stream); status != OVT_OK) {
    return fail(status);
  }
  for (TrackEntry& entry : result.tracks) {
    if (entry.elementary) {
      entry.codec = api.stream_codec(handles.stream);
    }
  }
  if (result.raw_video) {
    // No index to build (ovt_stream_build_index is OVT_E_UNSUPPORTED here), no HDR table and no analysis plugin: only
    // the Picture panel's decoders, which open on their first frame.
    make_decoders(api, handles);
    return ctx.cancelled() ? OVT_E_CANCELLED : OVT_OK;
  }
  if (const ovt_status status = api.build_index(handles.stream, ctx.handle(), result.index); status != OVT_OK) {
    return fail(status);
  }
  if (ctx.cancelled()) {
    return OVT_E_CANCELLED;
  }
  if (read_hdr_metadata(ctx, api, handles, result) == OVT_E_CANCELLED) {
    return OVT_E_CANCELLED;
  }
  make_decoders(api, handles);
  // Without an analysis plugin for the codec the file still opens; block analysis stays off (AnalysisHost empty).
  if (const ovt_status status = api.analysis_open(handles.stream, &handles.analysis); status == OVT_OK) {
    handles.analyzer = api.make_analyzer(handles.analysis);
  } else {
    handles.analysis = nullptr;
    result.analysis_unavailable = analysis_unavailable(api, handles.stream, status);
  }
  return OVT_OK;
}

int next_serial() {
  static int serial = 0;  // GUI thread only
  return ++serial;
}

}  // namespace

StreamSession::StreamSession(QString file_id, QString path, int stored_track, JobsModel* jobs,
                             std::shared_ptr<StreamCoreApi> api, QObject* parent)
    : QObject(parent),
      file_id_(std::move(file_id)),
      path_(std::move(path)),
      owner_(QStringLiteral("%1#%2").arg(file_id_).arg(next_serial())),
      stored_track_(stored_track),
      jobs_(jobs),
      api_(std::move(api)),
      handles_(std::make_unique<StreamHandles>(api_)),
      result_(std::make_shared<Result>()) {
  if (jobs_ != nullptr) {
    connect(jobs_, &JobsModel::jobFinished, this, &StreamSession::on_job_finished);
  }
}

StreamSession::~StreamSession() {
  try {
    close();
  } catch (...) {  // out of memory while closing: close() leaves the handles open rather than unsafe
  }
}

void StreamSession::open() {
  if (state_ != State::Idle || jobs_ == nullptr) {
    return;
  }
  state_ = State::Indexing;
  StreamHandles* handles = handles_.get();  // outlives the job: close() waits for it (or defers to ownerIdle)
  job_id_ = jobs_->enqueue(
      tr("Indexing"),
      [api = api_, handles, path = path_, stored = stored_track_, raw = raw_format_,
       result = result_](JobContext& ctx) { return run_open(ctx, *api, *handles, path, stored, raw, *result); },
      owner_);
}

quint64 StreamSession::requestHrdTrace(const std::shared_ptr<HrdTraceRequest>& request) {
  if (state_ != State::Ready || jobs_ == nullptr || !handles_ || handles_->stream == nullptr || request == nullptr) {
    return 0;
  }
  StreamHandles* handles = handles_.get();  // outlives the job: close() waits for it (or defers to ownerIdle)
  const quint64 id = jobs_->enqueue(
      tr("HRD trace"),
      [api = api_, handles, request, guard = stream_guard_](JobContext& ctx) {
        if (ctx.cancelled()) {
          return OVT_E_CANCELLED;
        }
        const std::scoped_lock lock(*guard->mutex);
        request->status = api->hrd_trace(handles->stream, request->sched_sel_idx, request->nal_hrd, request->bytes);
        if (request->status != OVT_OK) {
          request->error = api->last_error();
        }
        // A stream without HRD parameters is an answer (the panel's empty state), not a failed job (AT4).
        return request->status == OVT_E_UNSUPPORTED ? OVT_OK : request->status;
      },
      owner_);
  hrd_jobs_.push_back(id);
  return id;
}

quint64 StreamSession::requestExport(const QString& title, const std::shared_ptr<ExportCallRequest>& request) {
  if (state_ != State::Ready || jobs_ == nullptr || !handles_ || handles_->stream == nullptr || request == nullptr ||
      !request->call) {
    return 0;
  }
  StreamHandles* handles = handles_.get();  // outlives the job: close() waits for it (or defers to ownerIdle)
  const quint64 id = jobs_->enqueue(
      title,
      [api = api_, handles, request, stream_guard = stream_guard_,
       container_guard = container_guard_](JobContext& ctx) {
        if (ctx.cancelled()) {
          return OVT_E_CANCELLED;
        }
        // Lock order: the stream first, then the container (only for a tree copy).
        const std::scoped_lock stream_lock(*stream_guard->mutex);
        // An expand of the Container panel would free the tree buffer while it is copied (#1270).
        const auto container_lock = container_guard && request->tree_copy ? container_guard->exclusive()
                                                                          : std::unique_lock<std::shared_mutex>();
        request->status = request->call(*api, handles->stream, handles->container, request->bytes);
        if (request->status != OVT_OK && request->error.isEmpty()) {  // a call may have set its own
          request->error = api->last_error();
        }
        return request->status;
      },
      owner_);
  export_jobs_.push_back(id);
  return id;
}

void StreamSession::on_job_finished(quint64 job_id, int status) {
  if (const auto exp = std::ranges::find(export_jobs_, job_id); exp != export_jobs_.end()) {
    export_jobs_.erase(exp);
    if (state_ == State::Ready) {
      Q_EMIT exportFinished(job_id, status);
    }
    return;
  }
  if (const auto hrd = std::ranges::find(hrd_jobs_, job_id); hrd != hrd_jobs_.end()) {
    hrd_jobs_.erase(hrd);
    if (state_ == State::Ready) {
      Q_EMIT hrdTraceFinished(job_id, status);
    }
    return;
  }
  if (job_id != job_id_ || state_ != State::Indexing) {
    return;  // another job, or a job of a session that is closing
  }
  tracks_ = result_->tracks;
  track_ = result_->track;
  container_diagnostics_ = std::move(result_->container_diagnostics);
  raw_video_ = result_->raw_video;
  if (status == OVT_OK && !raw_video_) {
    index_ = StreamIndexHandle::adopt(std::move(result_->index));
    if (!index_) {
      status = OVT_E_CORRUPT;
      result_->error = QStringLiteral("the StreamIndex does not verify");
    }
  }
  if (status != OVT_OK) {
    state_ = State::Failed;
    error_ = result_->error.isEmpty() ? QString::fromUtf8(ovt_status_string(static_cast<ovt_status>(status)))
                                      : result_->error;
    handles_.reset();  // the job has returned and nothing else uses them
    Q_EMIT failed(file_id_, status);
    return;
  }
  if (!raw_video_) {  // a raw stream has no StreamIndex: no model, so the frame-list panels stay empty
    index_model_ = new StreamIndexModel(this);
    index_model_->setIndex(index_);
  }
  container_guard_ = std::make_shared<ContainerGuard>(handles_->container, handles_->file);
  stream_guard_ = handles_->guard;
  stream_guard_->api = api_;
  stream_guard_->stream = handles_->stream;
  hdr_metadata_ = QByteArray(reinterpret_cast<const char*>(result_->hdr.data()),  // NOLINT(*-reinterpret-cast)
                             static_cast<qsizetype>(result_->hdr.size()));
  hdr_unavailable_ = result_->hdr_unavailable;
  track_info_ = QByteArray(reinterpret_cast<const char*>(result_->track_info.data()),  // NOLINT(*-reinterpret-cast)
                           static_cast<qsizetype>(result_->track_info.size()));
  brief_ = result_->brief;
  analysis_unavailable_ = result_->analysis_unavailable;
  stream_color_ = result_->stream_color;
  state_ = State::Ready;
  Q_EMIT indexReady(file_id_);
}

std::function<std::vector<std::uint8_t>(int)> StreamSession::unitSyntaxSource() const {
  if (!stream_guard_) {
    return {};
  }
  return [guard = stream_guard_](int unit) -> std::vector<std::uint8_t> {
    using namespace std::chrono_literals;
    std::vector<std::uint8_t> bytes;
    if (guard->closed || unit < 0 || !guard->mutex->try_lock_for(200ms)) {
      return bytes;
    }
    const std::scoped_lock lock(std::adopt_lock, *guard->mutex);
    if (guard->closed || guard->api->unit_syntax(guard->stream, static_cast<std::uint32_t>(unit), bytes) != OVT_OK) {
      bytes.clear();
    }
    return bytes;
  };
}

std::shared_ptr<const ByteSource> StreamSession::byteSource() const {
  return container_guard_;
}

std::shared_ptr<ContainerSource> StreamSession::containerSource() const {
  return state_ == State::Ready && handles_ && handles_->container != nullptr ? container_guard_ : nullptr;
}

void StreamSession::setBoxes(std::shared_ptr<const std::vector<HexBand>> bands, ByteSpan current) {
  box_bands_ = std::move(bands);
  box_span_ = current;
  Q_EMIT boxesChanged();
}

FrameDecoder* StreamSession::decoder() const {
  return state_ == State::Ready && handles_ ? handles_->decoder.get() : nullptr;
}

FrameDecoder* StreamSession::second_decoder() const {
  return state_ == State::Ready && handles_ ? handles_->decoder_b.get() : nullptr;
}

QString StreamSession::analysisUnavailableReason() const {
  if (analysis_unavailable_.isEmpty()) {
    return {};
  }
  if (analysis_unavailable_.startsWith(QStringLiteral("DEC-PLUGIN-0001"))) {
    return tr("No analysis plugin for %1 is installed").arg(codecName(codec()));
  }
  if (analysis_unavailable_.startsWith(QStringLiteral("ANA-PLG-"))) {
    return tr("The analysis plugin for %1 could not be used").arg(codecName(codec()));
  }
  const qsizetype colon = analysis_unavailable_.indexOf(QStringLiteral(": "));
  return colon > 0 ? analysis_unavailable_.mid(colon + 2) : analysis_unavailable_;
}

bool StreamSession::hasAnalysis() const {
  return handles_ && handles_->analyzer && analysis_unavailable_.isEmpty();
}

void StreamSession::disableAnalysis(const QString& reason) {
  if (analysis_unavailable_.isEmpty()) {
    analysis_unavailable_ = reason;
  }
}

void StreamSession::attachAnalysis(AnalysisHost* host) {
  if (host == nullptr || state_ != State::Ready || !hasAnalysis() || jobs_ == nullptr) {
    return;
  }
  host->attach(jobs_, handles_->analyzer.get(), owner_);
  attached_host_ = host;
}

void StreamSession::close() {
  if (state_ == State::Closed) {
    return;
  }
  state_ = State::Closed;  // a jobFinished delivered during the wait below is ignored
  if (handles_) {
    // A feed job waiting for a decoder another job is using gives up now, so the wait below ends (CoreFrameDecoder).
    if (handles_->decoder) {
      handles_->decoder->shut();
    }
    if (handles_->decoder_b) {
      handles_->decoder_b->shut();
    }
  }
  if (stream_guard_) {
    stream_guard_->closed = true;
  }
  if (container_guard_) {
    container_guard_->invalidate();  // before any handle closes; holders keep an object that reads nothing
  }
  // Wait until every job of the session has returned; a JobsModel already destroyed has waited for its pool.
  const bool finished = jobs_ == nullptr || jobs_->cancelOwner(owner_, cancel_wait_);
  if (attached_host_ != nullptr) {
    attached_host_->detach();  // drops the FrameAnalysisStore before the analyzer goes
    attached_host_ = nullptr;
  }
  if (finished) {
    handles_.reset();
    Q_EMIT closed(file_id_);
    return;
  }
  // A job did not stop within the wait (GUI-JOB-0001): it still uses the handles, so they close once it returns.
  // The connection goes once it has fired (or with JobsModel, whose pool has then waited for every job).
  // Until the connection holds them, the handles must not close (also not while unwinding from bad_alloc).
  StreamHandles* handles = handles_.get();
  if (handles != nullptr) {
    handles->leak = true;
  }
  try {
    std::shared_ptr<StreamHandles> held(std::move(handles_));
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(jobs_, &JobsModel::ownerIdle, jobs_,
                          [connection, held, owner = owner_, self = QPointer<StreamSession>(this),
                           id = file_id_](const QString& idle) mutable {
                            if (idle != owner) {
                              return;
                            }
                            held.reset();
                            if (self != nullptr) {
                              Q_EMIT self->closed(id);
                            }
                            QObject::disconnect(*connection);
                          });
    if (handles != nullptr) {
      handles->leak = false;  // the connection owns them now and closes them once the job has returned
    }
  } catch (...) {
    handles_.reset();  // leaks them (leak is still set)
    throw;
  }
}

QVariantList StreamSession::trackList() const {
  QVariantList list;
  for (const TrackEntry& track : tracks_) {
    list.push_back(QVariantMap{{key("index"), track.index},
                               {key("label"), track.label()},
                               {key("video"), track.video},
                               {key("eligible"), track.eligible()},
                               {key("chosen"), track.index == track_}});
  }
  return list;
}

std::uint8_t StreamSession::codec() const {
  const auto chosen = std::ranges::find(tracks_, track_, &TrackEntry::index);
  return chosen == tracks_.end() ? std::uint8_t{0} : chosen->codec;
}

QString StreamSession::trackText() const {
  const auto chosen = std::ranges::find(tracks_, track_, &TrackEntry::index);
  return chosen == tracks_.end() ? QString() : chosen->label();
}

// ---- StreamSessions --------------------------------------------------------------------------------------------

StreamSessions::StreamSessions() : StreamSessions(coreStreamApi()) {}

StreamSessions::StreamSessions(std::shared_ptr<StreamCoreApi> api, QObject* parent)
    : QObject(parent), api_(std::move(api)) {}

StreamSessions::~StreamSessions() {
  const QList<StreamSession*> open = sessions_.values();
  sessions_.clear();
  for (StreamSession* session : open) {
    try {
      session->close();
    } catch (...) {  // as ~StreamSession
    }
  }
}

void StreamSessions::bind(QObject* project, QObject* jobs, QObject* host, QObject* selection) {
  if (project_ != nullptr) {
    disconnect(project_, nullptr, this, nullptr);
  }
  project_ = qobject_cast<Project*>(project);
  jobs_ = qobject_cast<JobsModel*>(jobs);
  host_ = qobject_cast<AnalysisHost*>(host);
  selection_ = qobject_cast<SelectionModel*>(selection);
  if (project_ == nullptr || jobs_ == nullptr) {
    return;
  }
  connect(project_, &Project::fileOpened, this, &StreamSessions::on_file_opened);
  connect(project_, &Project::fileClosing, this, &StreamSessions::on_file_closing);
  connect(project_, &Project::filesClosing, this, &StreamSessions::on_files_closing);
  connect(project_, &Project::filesChanged, this, &StreamSessions::update_active);
  connect_project_diagnostics();  // setDiagnostics() may have come first
}

void StreamSessions::setDiagnostics(QObject* diagnostics) {
  diagnostics_ = qobject_cast<DiagnosticsModel*>(diagnostics);
  connect_project_diagnostics();
}

void StreamSessions::connect_project_diagnostics() {
  disconnect(diagnostics_connection_);  // a second call must not double the GUI-PROJ rows
  if (diagnostics_ != nullptr && project_ != nullptr) {
    diagnostics_connection_ =
        connect(project_, &Project::diagnosticRaised, this,
                [this](const QString& code, const QString& severity, const QString& message) {
                  if (diagnostics_ != nullptr) {
                    diagnostics_->addGui(severity == QLatin1String("Warning") ? 1 : 2, code, message);
                  }
                });
  }
}

void StreamSessions::publish_container(const StreamSession* session) {
  if (diagnostics_ != nullptr && session != nullptr) {  // an empty list clears the source too
    diagnostics_->setSource(session->owner() + QStringLiteral("/container"), session->containerDiagnostics());
  }
}

void StreamSessions::on_file_opened(const QString& id) {
  const ProjectFile* file = project_ != nullptr ? project_->file(id) : nullptr;
  // A missing file is already in its error state (GUI-PROJ-0003).
  if (file == nullptr || !file->error_code.isEmpty() || sessions_.contains(id)) {
    return;
  }
  auto* session = new StreamSession(id, file->path, file->track_index, jobs_, api_, this);
  if (file->raw_format.has_value()) {
    // A headerless file gets its session only now that the Raw format dialog has supplied the format (FR-CNT-105).
    const QString format = file->raw_format->coreFormatString();
    if (format.isEmpty()) {
      delete session;
      return;
    }
    session->setRawFormat(format);
  }
  session->setCancelWait(cancel_wait_);
  connect(session, &StreamSession::indexReady, this, &StreamSessions::on_index_ready);
  connect(session, &StreamSession::failed, this, &StreamSessions::on_failed);
  sessions_.insert(id, session);
  session->open();
}

void StreamSessions::on_file_closing(const QString& id) {
  analysis_failures_.remove(id);
  if (diagnostics_ != nullptr) {
    diagnostics_->removeSource(id + QStringLiteral("/analysis"));
  }
  StreamSession* session = sessions_.take(id);
  if (session == nullptr) {
    return;
  }
  if (diagnostics_ != nullptr) {
    diagnostics_->removeSource(session->owner() + QStringLiteral("/container"));
    diagnostics_->removeSource(session->owner() + QStringLiteral("/index"));
  }
  if (session == active_) {
    active_ = nullptr;
    if (selection_ != nullptr) {
      selection_->setIndex(nullptr);
    }
    Q_EMIT activeChanged();  // the panels drop the index model before it goes
    if (selection_ != nullptr && selection_->file_id() == id) {
      // The closed file's selection goes with it, after the listeners of activeChanged (playback stops for the file
      // change, not for a selection change).
      selection_->setSource(QString(), 0, QStringLiteral("session"));
    }
  }
  session->close();
  session->deleteLater();
}

void StreamSessions::on_files_closing(const QStringList& ids) {
  // Close All Files (WI-1.454e): every closing file's jobs are asked to stop before the first close waits, so the GUI
  // waits about one JobsModel::kCancelWait in all rather than one per file.
  if (jobs_ == nullptr) {
    return;
  }
  for (const QString& id : ids) {
    const StreamSession* session = sessions_.value(id);
    if (session != nullptr) {
      jobs_->requestCancelOwner(session->owner());
    }
  }
}

void StreamSessions::on_index_ready(const QString& id) {
  StreamSession* session = sessions_.value(id);
  if (session == nullptr) {
    return;
  }
  if (project_ != nullptr) {
    const auto* hash = session->index() != nullptr ? session->index()->index().source_hash() : nullptr;
    if (hash != nullptr && !hash->empty()) {
      QString hex;
      for (const std::uint8_t byte : *hash) {
        hex += QStringLiteral("%1").arg(byte, 2, 16, QLatin1Char('0'));
      }
      project_->noteSourceHash(id, hex);
    }
    const ProjectFile* file = project_->file(id);
    if (file != nullptr && file->track_index != session->trackIndex()) {
      project_->setTrackIndex(id, session->trackIndex());
    }
  }
  publish_container(session);
  if (diagnostics_ != nullptr && session->index() != nullptr) {
    diagnostics_->setSource(session->owner() + QStringLiteral("/index"), index_diagnostics(session->index()->index()));
  }
  // Spec rc126 (#1623): one Warning per stream whose analysis session cannot exist; the catalog's message
  // ("decoder plugin not installed (h264)"), downgraded from Error because the picture still plays.
  if (const QString& unavailable = session->analysisUnavailable(); diagnostics_ != nullptr && !unavailable.isEmpty()) {
    const qsizetype colon = unavailable.indexOf(QStringLiteral(": "));
    DiagnosticEntry entry;
    entry.severity = DiagSeverity::Warning;
    entry.code = colon > 0 ? unavailable.left(colon) : QStringLiteral("DEC-PLUGIN-0001");
    entry.message = colon > 0 ? unavailable.mid(colon + 2) : unavailable;
    diagnostics_->setSource(id + QStringLiteral("/analysis"), {entry});
  } else if (diagnostics_ != nullptr) {
    diagnostics_->removeSource(id + QStringLiteral("/analysis"));  // a re-ready with analysis leaves no stale row
  }
  analysis_failures_.remove(id);
  Q_EMIT indexReady(id);
  update_active();
}

void StreamSessions::on_failed(const QString& id, int code) {
  StreamSession* session = sessions_.value(id);
  const ProjectFile* file = project_ != nullptr ? project_->file(id) : nullptr;
  if (file != nullptr && session != nullptr && code != OVT_E_CANCELLED) {
    // §11.7: the file chip shows the error with the core diagnostic; the project stays open.
    // Spec rc129 (#1660): one GUI-PROJ-0003 row carries the core's "CODE: message"; no second row of its own.
    project_->setFileError(id, QStringLiteral("GUI-PROJ-0003"),
                           QStringLiteral("cannot open %1: %2").arg(file->path, session->errorMessage()));
  }
  publish_container(session);  // what the container reported before the failing step
  Q_EMIT failed(id, code);
  update_active();
}

void StreamSessions::update_active() {
  StreamSession* wanted = project_ != nullptr ? sessions_.value(project_->activeFile()) : nullptr;
  if (wanted != nullptr && wanted->state() != StreamSession::State::Ready) {
    wanted = nullptr;
  }
  // Every caller is a change of some file's state (opened, closed, failed, ready, the active file switched).
  const QScopeGuard state_changed([this] { Q_EMIT filesStateChanged(); });
  if (wanted == active_) {
    return;
  }
  if (active_ != nullptr) {
    active_->releaseAnalysis();  // the host's store is replaced (or dropped) below
  }
  active_ = wanted;
  if (selection_ != nullptr) {
    selection_->setIndex(
        active_ != nullptr && active_->indexModel() != nullptr ? active_->indexModel()->selectionIndex() : nullptr);
    // The selection names the file and track its frame, unit and block belong to (#2105): a switch to another file
    // clears the old file's selection. A selection that already names this file (Android's AndroidState::restore puts
    // the saved one back before the session is Ready) is kept.
    const QString file_id = active_ != nullptr ? active_->fileId() : QString();
    if (selection_->file_id() != file_id) {
      selection_->setSource(file_id, active_ != nullptr ? std::max(active_->trackIndex(), 0) : 0,
                            QStringLiteral("session"));
    }
  }
  if (host_ != nullptr) {
    if (active_ != nullptr && active_->hasAnalysis()) {
      active_->attachAnalysis(host_);
      // A new store per attach; the old connection is dropped anyway so no stale file id is ever used (D, S1).
      disconnect(analysis_connection_);
      analysis_connection_ = watchAnalysis(host_->store(), active_->fileId());
    } else {
      host_->detach();
    }
  }
  Q_EMIT activeChanged();
}

QMetaObject::Connection StreamSessions::watchAnalysis(FrameAnalysisStore* store, const QString& id) {
  if (store == nullptr) {
    return {};
  }
  return connect(store, &FrameAnalysisStore::failed, this,
                 [this, id](FrameId frame, int status, const QString& code, const QString& message) {
                   on_analysis_failed(id, frame.decode_index, status, code, message);
                 });
}

// Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a failed frame analysis. Per file and status, the first
// kAnalysisFailureRows failed frames are a GUI-ANA-0001 Error row each, and the rest one summary row whose count is
// updated in place; a retry that fails the same way adds nothing. OVT_E_PLUGIN turns block analysis off for the stream
// (the #1623 no-plugin state, "Analysis plugin failed (CODE); playback continues") instead of failing frame after
// frame.
void StreamSessions::on_analysis_failed(const QString& id, int decode_index, int status, const QString& code,
                                        const QString& /*message*/) {
  const QString name = QString::fromLatin1(ovt_status_string(static_cast<ovt_status>(status)));
  const QString shown = code.isEmpty() ? name : code;
  if (diagnostics_ != nullptr) {
    record_analysis_failure(id, decode_index, status, shown);
  }
  if (status == OVT_E_PLUGIN) {
    switch_off_analysis(id, shown);
  }
}

void StreamSessions::record_analysis_failure(const QString& id, int decode_index, int status, const QString& shown) {
  AnalysisFailures& failures = analysis_failures_[id];
  StatusFailures& same = failures.by_status[status];
  if (!same.frames.insert(decode_index).second) {
    return;  // a retry that failed the same way: the row is there already
  }
  if (same.code.isEmpty()) {
    same.code = shown;
  }
  DiagnosticEntry entry;
  entry.severity = DiagSeverity::Error;
  entry.code = QStringLiteral("GUI-ANA-0001");
  entry.spec_ref = QStringLiteral("§11.7");
  const int count = static_cast<int>(same.frames.size());
  if (count <= kAnalysisFailureRows) {
    // The code only: the core's message is in the ovt.analysis log line.
    entry.message = QStringLiteral("analysis of frame %1 failed (%2)").arg(decode_index).arg(shown);
    entry.location.kind = DiagnosticLocation::Kind::FrameProbe;  // the frame itself: a click jumps there
    entry.location.decode_index = decode_index;
    const StreamSession* session = sessions_.value(id);
    entry.location.display_index = session != nullptr && session->indexModel() != nullptr
                                       ? session->indexModel()->displayIndexOf(decode_index)
                                       : -1;
    failures.rows.push_back(entry);
  } else {
    entry.message =
        QStringLiteral("Analysis of %1 more frames failed (%2)").arg(count - kAnalysisFailureRows).arg(same.code);
    if (same.summary_row < 0) {
      same.summary_row = static_cast<int>(failures.rows.size());
      failures.rows.push_back(entry);
    } else {
      failures.rows[static_cast<std::size_t>(same.summary_row)] = entry;
    }
  }
  diagnostics_->setSource(id + QStringLiteral("/analysis"), failures.rows);
}

void StreamSessions::switch_off_analysis(const QString& id, const QString& shown) {
  StreamSession* session = sessions_.value(id);
  if (session == nullptr || !session->hasAnalysis()) {
    return;
  }
  session->disableAnalysis(QStringLiteral("GUI-ANA-0001: ") +
                           tr("Analysis plugin failed (%1); playback continues").arg(shown));
  // The store that emitted this is still on the stack: drop it from the event loop. By name: the functor overload
  // trips clang-analyzer's NewDeleteLeaks inside Qt's header (as in hex_model.cpp).
  QMetaObject::invokeMethod(this, "finish_analysis_switch_off", Qt::QueuedConnection, Q_ARG(QString, id));
}

// Slot B's host follows the signal (DualViewController::attach_b).
void StreamSessions::finish_analysis_switch_off(const QString& id) {
  if (host_ != nullptr && active_ != nullptr && active_->fileId() == id && !active_->hasAnalysis()) {
    host_->detach();
  }
  Q_EMIT analysisAvailabilityChanged();
}

QString StreamSessions::pictureUnavailable(const QString& file_id) const {
  const QString id = file_id.isEmpty() && project_ != nullptr ? project_->activeFile() : file_id;
  if (id.isEmpty()) {
    return {};
  }
  if (const StreamSession* session = sessions_.value(id); session != nullptr) {
    if (session->state() != StreamSession::State::Failed) {
      return {};  // opening (the loading text is right), ready (the decode feed reports its own errors) or closing
    }
    const QString error = session->errorMessage();
    return error.isEmpty() ? tr("No picture: the file could not be opened.") : tr("No picture: %1").arg(error);
  }
  const ProjectFile* file = project_ != nullptr ? project_->file(id) : nullptr;
  if (file == nullptr) {
    return {};
  }
  if (!file->error_code.isEmpty()) {
    return tr("No picture: %1").arg(file->error_message);  // GUI-PROJ-0003: the file is missing
  }
  return {};  // a session is about to open
}

std::function<std::vector<std::uint8_t>(int)> StreamSessions::activeSyntaxSource() const {
  return active_ != nullptr ? active_->unitSyntaxSource() : std::function<std::vector<std::uint8_t>(int)>();
}

std::shared_ptr<const ByteSource> StreamSessions::activeBytes() const {
  return active_ != nullptr ? active_->byteSource() : nullptr;
}

StreamIndexModel* StreamSessions::activeIndex() const {
  return active_ != nullptr ? active_->indexModel() : nullptr;
}

QString StreamSessions::trackText() const {
  return active_ != nullptr ? active_->trackText() : QString();
}

QVariantList StreamSessions::tracks() const {
  return active_ != nullptr ? active_->trackList() : QVariantList();
}

}  // namespace ovt::app
