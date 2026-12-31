// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The app file-open chain (chapter 11 WI-2.490, #941): after Project emits fileOpened(id), a StreamSession opens the
// container, chooses the track (FR-GEN-005), builds the StreamIndex as a cancellable JobsModel job, hands the index to
// the models and opens the ovt_Analysis session that AnalysisHost::attach() takes (WI-2.480). Closing tears it down in
// reverse: JobsModel::cancelOwner and wait until no job of the session runs (no ovt_* call in flight), then detach
// AnalysisHost -> ovt_analysis_close -> ovt_stream_close -> ovt_container_close -> ovt_file_close.
//
// Every ovt_* call of the chain runs inside the session's job, on a worker thread; the close calls run on the GUI
// thread once JobsModel reports the session's jobs finished. A job that ignores cancellation for longer than the §11.7
// wait (2 s) is detached; the session's handles then stay open until JobsModel::ownerIdle() says it has returned, and
// are closed in the same order.

#ifndef OVT_APP_STREAM_SESSION_H
#define OVT_APP_STREAM_SESSION_H

#include <QtQml/qqmlregistration.h>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QtGlobal>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "models/analysis_host.h"
#include "models/diagnostics_model.h"
#include "models/frame_analysis_store.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "models/stream_index_model.h"
#include "models/stream_summary.h"
#include "ovt/analysis.h"
#include "ovt/color.h"
#include "ovt/container.h"
#include "ovt/hrd.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/status.h"
#include "picture_decode_feed.h"
#include "project.h"

namespace ovt::app {

// The ovt_* calls of the chain behind an interface, so that the tests can record their order, hold a call back and
// count open handles (acceptance test 3). coreStreamApi() is the library.
class StreamCoreApi {
 public:
  StreamCoreApi() = default;
  StreamCoreApi(const StreamCoreApi&) = delete;
  StreamCoreApi& operator=(const StreamCoreApi&) = delete;
  StreamCoreApi(StreamCoreApi&&) = delete;
  StreamCoreApi& operator=(StreamCoreApi&&) = delete;
  virtual ~StreamCoreApi() = default;

  virtual ovt_status file_open(const QString& path, ovt_File** out) = 0;
  virtual ovt_status container_open(ovt_File* file, ovt_Container** out) = 0;
  // A headerless raw YUV file opened with the format of the Raw format dialog ("WxH:pix_fmt:fps", FR-CNT-105;
  // ovt_container_open_format "raw"). The default has none.
  virtual ovt_status container_open_raw(ovt_File* file, const QString& raw_format, ovt_Container** out);
  virtual int track_count(ovt_Container* container) = 0;
  // The TrackInfo FlatBuffer of one track; OVT_E_UNSUPPORTED for a format without one (elementary streams).
  virtual ovt_status track_info(ovt_Container* container, int track_index, std::vector<std::uint8_t>& out) = 0;
  virtual ovt_status stream_open(ovt_Container* container, int track_index, ovt_Stream** out) = 0;
  virtual std::uint8_t stream_codec(ovt_Stream* stream) = 0;
  virtual ovt_status build_index(ovt_Stream* stream, ovt_Job* job, std::vector<std::uint8_t>& out) = 0;
  virtual ovt_status analysis_open(ovt_Stream* stream, ovt_Analysis** out) = 0;
  virtual std::unique_ptr<FrameAnalyzer> make_analyzer(ovt_Analysis* analysis) = 0;
  virtual void analysis_close(ovt_Analysis* analysis) = 0;
  // The playback decoder of the Picture panel (WI-1.468) over the indexed `stream`; it opens on its first decode and
  // closes before the stream. The default has none (the panel then shows no picture).
  // `stream_lock` is the session's StreamGuard mutex: a decoder that calls the stream itself takes it for that call.
  virtual std::unique_ptr<FrameDecoder> make_decoder(ovt_Stream* stream,
                                                     const std::shared_ptr<std::timed_mutex>& stream_lock);
  // The HrdTrace FlatBuffer of an indexed stream (ovt_index_hrd_trace, WI-4.470). The default has none.
  virtual ovt_status hrd_trace(ovt_Stream* stream, int sched_sel_idx, bool nal_hrd, std::vector<std::uint8_t>& out);
  // The Diagnostics of the container tree (WI-1.453b): every box's and the tree's. The default has none.
  virtual std::vector<DiagnosticEntry> container_diagnostics(ovt_Container* container);
  // The HdrMetadata FlatBuffer of one track (ovt_container_hdr_metadata, WI-1.223) for the HDR panel (#1262). The
  // default has none (OVT_E_UNSUPPORTED).
  virtual ovt_status hdr_metadata(ovt_Container* container, int track_index, ovt_Job* job,
                                  std::vector<std::uint8_t>& out);
  // The stream's own colour description (ovt_stream_color, WI-1.240a) of an indexed stream, for the HDR panel where
  // the container has no HdrMetadata table (WI-1.240b). The default has none (OVT_E_UNSUPPORTED).
  virtual ovt_status stream_color(ovt_Stream* stream, ovt_ColorDescription& out);
  // The File ▸ Export calls of WI-2.488 (chapter 11 §11.2.3). The defaults have none (OVT_E_UNSUPPORTED).
  // ovt_stream_unit_syntax: the SyntaxNode FlatBuffer of one unit of an indexed stream.
  virtual ovt_status unit_syntax(ovt_Stream* stream, std::uint32_t unit_index, std::vector<std::uint8_t>& out);
  // ovt_stream_extract: the units re-framed as `to_format` ("annexb", "obu", "ivf"), as `ovt extract` writes them.
  virtual ovt_status extract(ovt_Stream* stream, const std::vector<std::uint32_t>& units, const char* to_format,
                             std::vector<std::uint8_t>& out);
  // ovt_stream_min_cvs_units: the UIntList FlatBuffer of the unit indices of the smallest decodable sequence that
  // contains the frame `decode_index` (WI-2.492, the Extract dialog's "minimum CVS").
  virtual ovt_status min_cvs_units(ovt_Stream* stream, int decode_index, bool with_sei, std::vector<std::uint8_t>& out);
  // ovt_container_tree: a copy of the ContainerTree FlatBuffer.
  virtual ovt_status container_tree(ovt_Container* container, std::vector<std::uint8_t>& out);
  // The Stream Info panel's container facts (WI-1.461): format name, ftyp brands, track count. The default has none.
  virtual ovt_status container_brief(ovt_Container* container, ContainerBrief& out);
  virtual void stream_close(ovt_Stream* stream) = 0;
  virtual void container_close(ovt_Container* container) = 0;
  virtual void file_close(ovt_File* file) = 0;
  // The calling thread's last error as "CODE: message" (the core Diagnostic); empty without detail.
  virtual QString last_error() = 0;
};

[[nodiscard]] std::shared_ptr<StreamCoreApi> coreStreamApi();

// One track of the open file, as the track list shows it.
struct TrackEntry {
  int index = 0;
  bool video = false;
  bool elementary = false;  // an elementary stream (Annex B, OBU): one track, no container clock
  std::uint8_t codec = 0;   // ovt.fb.Codec
  QString fourcc;           // sample entry ("avc1", "hvc1", "av01", "mp4a"); empty for an elementary stream
  int width = 0;
  int height = 0;

  // An H.264, H.265 or AV1 video track (FR-GEN-005); an elementary stream is one by construction.
  [[nodiscard]] bool eligible() const;
  [[nodiscard]] QString label() const;  // "Track 1 · H.264 (avc1) · 1280×720"
};

// FR-GEN-005: `stored` when it names an eligible track, else the first eligible track; -1 when there is none.
[[nodiscard]] int chooseTrack(const std::vector<TrackEntry>& tracks, int stored);
// The display name of an ovt.fb.Codec value ("H.264", "H.265", "AV1", ...; "unknown codec" for 0).
[[nodiscard]] QString codecName(std::uint8_t codec);
// The lowercase name core's diagnostics use for an ovt.fb.Codec ("h264", "h265", "av1"; "unknown" otherwise).
[[nodiscard]] QString codecSlug(std::uint8_t codec);

struct StreamHandles;
class ByteSource;  // models/hex_model.h
struct StreamGuard;
class ContainerSource;
class ContainerGuard;
struct HexBand;  // models/hex_model.h

// One HRD trace request of the Buffer panel (WI-4.470): filled by the job, read by the requester once
// StreamSession::hrdTraceFinished() names the job.
struct HrdTraceRequest {
  int sched_sel_idx = 0;
  bool nal_hrd = true;
  ovt_status status = OVT_E_INTERNAL;
  std::vector<std::uint8_t> bytes;  // the HrdTrace FlatBuffer when status == OVT_OK
  QString error;                    // "CODE: message" of a failure
};

// One export call of File ▸ Export (WI-2.488): `call` runs in a job of the session with the session's handles and fills
// `bytes`; the requester reads the result once StreamSession::exportFinished() names the job.
struct ExportCallRequest {
  std::function<ovt_status(StreamCoreApi& api, ovt_Stream* stream, ovt_Container* container,
                           std::vector<std::uint8_t>& out)>
      call;
  ovt_status status = OVT_E_INTERNAL;
  std::vector<std::uint8_t> bytes;
  QString error;  // "CODE: message" of a failure
  // Copies ovt_container_tree, so it runs under the container guard (#1270).
  bool tree_copy = false;
};

class StreamSession : public QObject {
  Q_OBJECT

 public:
  enum class State : std::uint8_t { Idle, Indexing, Ready, Failed, Closed };

  // `owner` is the JobsModel owner of every job of the session (unique per session; file ids repeat across
  // projects). `stored_track` is the project's track_index.
  StreamSession(QString file_id, QString path, int stored_track, JobsModel* jobs, std::shared_ptr<StreamCoreApi> api,
                QObject* parent = nullptr);
  ~StreamSession() override;
  StreamSession(const StreamSession&) = delete;
  StreamSession& operator=(const StreamSession&) = delete;
  StreamSession(StreamSession&&) = delete;
  StreamSession& operator=(StreamSession&&) = delete;

  // The explicit format ("WxH:pix_fmt:fps") of a headerless raw file, set before open(): the container opens as "raw"
  // and no index is built (WI-1.132b). A Y4M file needs none: it opens by its signature and builds no index either.
  void setRawFormat(const QString& format) { raw_format_ = format; }
  // True once the stream is a Y4M or raw YUV one: it has no StreamIndex and index() stays null (§7.6.3 step 0).
  [[nodiscard]] bool isRawVideo() const { return raw_video_; }

  // Steps 1 and 2: queues the open/index job ("Indexing", status-bar progress).
  void open();
  // Step 4 teardown; idempotent. Emits closed() once the handles are closed (at once, or after a detached job).
  void close();
  // Step 4: hands the analysis session to `host` (no-op until Ready or without an analysis plugin). The session
  // detaches it again on close() unless releaseAnalysis() said another session took the host over.
  void attachAnalysis(AnalysisHost* host);
  void releaseAnalysis() { attached_host_ = nullptr; }
  // As above, only when `host` is the one attached: the host's owner is dropping its store itself (Dual view's slot B).
  void releaseAnalysis(const AnalysisHost* host) {
    if (attached_host_ == host) {
      attached_host_ = nullptr;
    }
  }
  [[nodiscard]] bool analysisAttached() const { return attached_host_ != nullptr; }

  [[nodiscard]] const QString& fileId() const { return file_id_; }
  [[nodiscard]] const QString& owner() const { return owner_; }
  [[nodiscard]] const QString& path() const { return path_; }
  [[nodiscard]] State state() const { return state_; }
  [[nodiscard]] int trackIndex() const { return track_; }
  [[nodiscard]] const std::vector<TrackEntry>& tracks() const { return tracks_; }
  // The track list for QML: {index, label, video, eligible, chosen} per track.
  // WI-2.490 AT2: the list the Tracks tab of §11.3.7 reads; no dialog shows it yet.
  [[nodiscard]] QVariantList trackList() const;
  [[nodiscard]] QString trackText() const;
  // The ovt.fb.Codec of the chosen track; 0 (Unknown) before the tracks are listed.
  [[nodiscard]] std::uint8_t codec() const;
  [[nodiscard]] StreamIndexModel* indexModel() const { return index_model_; }
  [[nodiscard]] const std::shared_ptr<const StreamIndexHandle>& index() const { return index_; }
  [[nodiscard]] QString errorMessage() const { return error_; }
  // The container tree's Diagnostics, read when the container opened (also when a later step failed).
  [[nodiscard]] const std::vector<DiagnosticEntry>& containerDiagnostics() const { return container_diagnostics_; }
  [[nodiscard]] bool hasAnalysis() const;
  // Spec rc126 (#1623): "CODE: message" when this stream's analysis session cannot exist (no plugin for the codec,
  // DEC-PLUGIN-0001, or a plugin that does not load); empty otherwise, also while opening. Fixed at open.
  [[nodiscard]] const QString& analysisUnavailable() const { return analysis_unavailable_; }
  // The same as the user reads it: "No analysis plugin for H.264 is installed", or the load failure's message.
  [[nodiscard]] QString analysisUnavailableReason() const;
  // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): the plugin failed a frame with OVT_E_PLUGIN, so block analysis is off
  // for this stream from now on: analysisUnavailable() becomes `reason` ("GUI-ANA-0001: …") and hasAnalysis() false.
  // The handles stay open until close(). No-op when analysis is already unavailable.
  void disableAnalysis(const QString& reason);
  // The playback decoder of the Picture panel (WI-1.468) while Ready, else null. Used by one job of owner() at a
  // time; close() waits for those jobs before it closes the decoder.
  [[nodiscard]] FrameDecoder* decoder() const;
  // A second playback decoder over the same stream, independent of decoder() (an ovt_Decoder is used by one thread at
  // a time): compare slot B when B is the active file itself (WI-2.486d). Same lifetime and rules as decoder().
  [[nodiscard]] FrameDecoder* second_decoder() const;
  // Queues ovt_index_hrd_trace as a job of owner() (WI-4.470); 0 when the session is not Ready. The job fills
  // `request`; hrdTraceFinished(job, status) follows on the GUI thread.
  quint64 requestHrdTrace(const std::shared_ptr<HrdTraceRequest>& request);
  // The bytes of the open file for the Hex panel (WI-1.458; #1260): reads go through the container's byte service, also
  // for an elementary stream. Null until Ready. It stays valid after close() but then reads nothing, so a holder (the
  // Hex model, a running search) can never touch a closed container.
  [[nodiscard]] std::shared_ptr<const ByteSource> byteSource() const;
  // The same guard as the Container panel's tree and expand calls (WI-1.460); null unless Ready with a container.
  [[nodiscard]] std::shared_ptr<ContainerSource> containerSource() const;
  // The Container panel's loaded boxes as Hex bands and its current box (WI-1.460b); boxesChanged() follows.
  void setBoxes(std::shared_ptr<const std::vector<HexBand>> bands, ByteSpan current);
  [[nodiscard]] const std::shared_ptr<const std::vector<HexBand>>& boxBands() const { return box_bands_; }
  [[nodiscard]] ByteSpan boxSpan() const { return box_span_; }

  // The chosen track's HdrMetadata FlatBuffer, read by the open job (WI-1.462 AT1 real-file run, #682, #1262); empty
  // while not Ready or when the core has none for the file (hdrUnavailable() then says why).
  [[nodiscard]] const QByteArray& hdrMetadata() const { return hdr_metadata_; }
  [[nodiscard]] const QString& hdrUnavailable() const { return hdr_unavailable_; }
  // The chosen track's TrackInfo FlatBuffer (empty for an elementary stream) and the container facts, for the Stream
  // Info panel (WI-1.461); valid while Ready.
  [[nodiscard]] const QByteArray& trackInfo() const { return track_info_; }
  [[nodiscard]] const ContainerBrief& containerBrief() const { return brief_; }
  // The bitstream's colour description where the file has no HdrMetadata table but ovt_stream_color answered
  // (elementary streams, MPEG-TS; WI-1.240b); empty otherwise.
  [[nodiscard]] const std::optional<ovt_ColorDescription>& streamColor() const { return stream_color_; }
  // Queues one export call as a job of owner() (WI-2.488); 0 when the session is not Ready. The job fills `request`;
  // exportFinished(job, status) follows on the GUI thread.
  quint64 requestExport(const QString& title, const std::shared_ptr<ExportCallRequest>& request);
  // The on-demand syntax of units the index holds no header tree for (WI-1.457b; ovt_stream_unit_syntax, lazy trees of
  // chapter 07 §7.4.5): the SyntaxNode bytes of a unit, or {}. Call it on the GUI thread only. It waits at most 200 ms
  // for a job that is using the stream (an ovt_Stream is used by one thread at a time) and returns {} after close().
  [[nodiscard]] std::function<std::vector<std::uint8_t>(int)> unitSyntaxSource() const;
  // The §11.7 close wait (tests shorten it).
  void setCancelWait(std::chrono::milliseconds wait) { cancel_wait_ = wait; }

 Q_SIGNALS:
  void indexReady(const QString& id);
  void failed(const QString& id, int code);
  void closed(const QString& id);
  void hrdTraceFinished(quint64 job_id, int status);
  void exportFinished(quint64 job_id, int status);
  void boxesChanged();

 public:
  struct Result;  // what the job hands back to the GUI thread (stream_session.cpp)

 private:
  void on_job_finished(quint64 job_id, int status);

  QString file_id_;
  QString path_;
  QString owner_;
  int stored_track_;
  QPointer<JobsModel> jobs_;
  std::shared_ptr<StreamCoreApi> api_;
  std::unique_ptr<StreamHandles> handles_;
  std::shared_ptr<Result> result_;
  quint64 job_id_ = 0;
  std::vector<quint64> hrd_jobs_;
  std::vector<quint64> export_jobs_;
  State state_ = State::Idle;
  int track_ = -1;
  std::vector<TrackEntry> tracks_;
  std::shared_ptr<const StreamIndexHandle> index_;
  QString raw_format_;
  bool raw_video_ = false;
  std::shared_ptr<StreamGuard> stream_guard_;        // the ovt_Stream calls outside the index job
  std::shared_ptr<ContainerGuard> container_guard_;  // tree, expand and bytes (§12.3.1 rule 4)
  std::shared_ptr<const std::vector<HexBand>> box_bands_;
  ByteSpan box_span_;
  QByteArray hdr_metadata_;
  std::optional<ovt_ColorDescription> stream_color_;
  QString hdr_unavailable_;
  QByteArray track_info_;
  ContainerBrief brief_;
  QString analysis_unavailable_;
  StreamIndexModel* index_model_ = nullptr;  // child of this session
  QPointer<AnalysisHost> attached_host_;
  QString error_;
  std::vector<DiagnosticEntry> container_diagnostics_;
  std::chrono::milliseconds cancel_wait_ = JobsModel::kCancelWait;
};

// The sessions of the open project (QML singleton "StreamSessions"): one per readable file (a Y4M or raw YUV one has no
// StreamIndex, WI-1.132b), created on Project::fileOpened and closed on Project::fileClosing. The active file's session
// feeds SelectionModel, the panels (activeIndex) and AnalysisHost; the status bar shows trackText.
class StreamSessions : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(ovt::app::StreamIndexModel* activeIndex READ activeIndex NOTIFY activeChanged)
  Q_PROPERTY(QString trackText READ trackText NOTIFY activeChanged)
  Q_PROPERTY(QVariantList tracks READ tracks NOTIFY activeChanged)
  // Spec rc126 (#1623): why the active stream can never be analysed ("No analysis plugin for H.264 is installed");
  // empty while it can, or while it opens.
  Q_PROPERTY(QString analysisUnavailableReason READ analysisUnavailableReason NOTIFY activeChanged)

 public:
  StreamSessions();
  explicit StreamSessions(std::shared_ptr<StreamCoreApi> api, QObject* parent = nullptr);
  ~StreamSessions() override;
  StreamSessions(const StreamSessions&) = delete;
  StreamSessions& operator=(const StreamSessions&) = delete;
  StreamSessions(StreamSessions&&) = delete;
  StreamSessions& operator=(StreamSessions&&) = delete;

  // Connects to the application's singletons (Main.qml, before the first file opens). Arguments are QObject* so QML
  // can pass the singletons; `selection` and `host` may be null.
  Q_INVOKABLE void bind(QObject* project, QObject* jobs, QObject* host, QObject* selection);
  // Where the diagnostics of the open files go (WI-1.453b, #1623): the container's and the index's of every file
  // ("<owner>/container", "<owner>/index"), the Project's own GUI-PROJ-* rows, and each stream's "no analysis plugin"
  // Warning ("<file id>/analysis", Spec rc126 (#1623)). Main.qml and AndroidShell.qml call it right after bind();
  // calling it again replaces the model and the Project connection. `diagnostics` may be null.
  Q_INVOKABLE void setDiagnostics(QObject* diagnostics);

  [[nodiscard]] StreamSession* session(const QString& file_id) const { return sessions_.value(file_id); }
  // The number of open sessions, one per file of the project (the tests check that a closed file left none).
  Q_INVOKABLE [[nodiscard]] int sessionCount() const { return static_cast<int>(sessions_.size()); }
  // The active file's session while its index is ready (the Picture panel's decode feed, WI-1.468); else null.
  [[nodiscard]] StreamSession* activeSession() const { return active_; }
  [[nodiscard]] StreamIndexModel* activeIndex() const;
  // The active file's bytes (the Hex panel); null while none is ready.
  [[nodiscard]] std::shared_ptr<const ByteSource> activeBytes() const;
  // The active file's on-demand syntax source (see StreamSession::unitSyntaxSource); empty while none is ready.
  [[nodiscard]] std::function<std::vector<std::uint8_t>(int)> activeSyntaxSource() const;
  [[nodiscard]] QString trackText() const;
  // The ovt.fb.Codec of the active file's chosen track (0 without one): the Overlay Legend's QP range follows it.
  [[nodiscard]] int activeCodec() const { return active_ != nullptr ? active_->codec() : 0; }
  [[nodiscard]] QVariantList tracks() const;
  [[nodiscard]] QString analysisUnavailableReason() const {
    return active_ != nullptr ? active_->analysisUnavailableReason() : QString();
  }
  // The StreamIndex of the active file (null while none is ready): what the Statistics CSV export needs.
  [[nodiscard]] std::shared_ptr<const StreamIndexHandle> activeHandle() const {
    return active_ != nullptr ? active_->index() : nullptr;
  }
  void setCancelWait(std::chrono::milliseconds wait) { cancel_wait_ = wait; }
  // #1771: why the Picture panel of `file_id` (empty = the active file) can show no picture, for §11.3.2's error state
  // in place of the loading text: "No picture: <the session's error>" when its session failed, the file's own error
  // when it has no session (a missing file). Empty while the
  // session opens or is ready, and without a file.
  [[nodiscard]] QString pictureUnavailable(const QString& file_id) const;
  // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): routes the failures of `store`, the analysis of file `id`, to
  // Diagnostics and the no-plugin state. update_active() calls it for the application's host; DualViewController for
  // slot B's.
  QMetaObject::Connection watchAnalysis(FrameAnalysisStore* store, const QString& id);

 Q_SIGNALS:
  void activeChanged();
  void indexReady(const QString& id);
  void failed(const QString& id, int code);
  // A file opened, closed, failed, became ready or active: pictureUnavailable() may have changed (#1771).
  void filesStateChanged();
  // The active stream's block analysis was turned off after it opened (#1876): analysisUnavailableReason() changed.
  void analysisAvailabilityChanged();

 private:
  void on_file_opened(const QString& id);
  void on_file_closing(const QString& id);
  void on_files_closing(const QStringList& ids);
  void on_index_ready(const QString& id);
  void on_failed(const QString& id, int code);
  // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): a frame analysis job of file `id` failed.
  void on_analysis_failed(const QString& id, int decode_index, int status, const QString& code, const QString& message);
  // The GUI-ANA-0001 row (or the summary row's count) for one failed frame of file `id`; shown is the status code text.
  void record_analysis_failure(const QString& id, int decode_index, int status, const QString& shown);
  // OVT_E_PLUGIN: block analysis of file `id` goes off for its stream (no-plugin state, "Analysis plugin failed ...").
  void switch_off_analysis(const QString& id, const QString& shown);
  // Queued by switch_off_analysis, once the store that emitted the failure is off the stack.
  Q_SLOT void finish_analysis_switch_off(const QString& id);
  void update_active();
  void publish_container(const StreamSession* session);
  void connect_project_diagnostics();

  std::shared_ptr<StreamCoreApi> api_;
  QPointer<DiagnosticsModel> diagnostics_;
  QMetaObject::Connection diagnostics_connection_;  // Project::diagnosticRaised -> the model
  QPointer<Project> project_;
  QPointer<JobsModel> jobs_;
  QPointer<AnalysisHost> host_;
  QPointer<SelectionModel> selection_;
  QHash<QString, StreamSession*> sessions_;  // children
  QPointer<StreamSession> active_;
  // GUI-ANA-0001 rows of each file's "<id>/analysis" source (#1876), one per frame and status.
  // Per status: the first kAnalysisFailureRows failed frames are a row each, the rest one summary row (#1876, D).
  static constexpr int kAnalysisFailureRows = 10;
  struct StatusFailures {
    std::set<int> frames;  // decode indices that failed with this status
    int summary_row = -1;  // index in rows of "Analysis of N more frames failed (CODE)", -1 before frame 11
    QString code;          // the code of the first failure, for the summary
  };
  struct AnalysisFailures {
    std::vector<DiagnosticEntry> rows;
    std::map<int, StatusFailures> by_status;
  };
  QHash<QString, AnalysisFailures> analysis_failures_;
  QMetaObject::Connection analysis_connection_;  // the application's host store -> on_analysis_failed
  std::chrono::milliseconds cancel_wait_ = JobsModel::kCancelWait;
};

}  // namespace ovt::app

#endif  // OVT_APP_STREAM_SESSION_H
