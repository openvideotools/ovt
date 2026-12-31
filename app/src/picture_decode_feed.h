// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PictureDecodeFeed (chapter 11 §11.3.2, WI-1.468, #1079): the listener of PictureController::frameWanted() that puts
// decoded pictures on the Picture panel. Each request runs the stream's playback decoder (ovt/decode.h §12.3.9,
// hardware first) as a JobsModel job, converts the ovt_Picture into a PictureFrame and hands it to
// PictureHost::set_picture() on the GUI thread. The HDR monitor window (WI-1.463b) follows that host and never decodes.
//
// Scheduling (step 1): at most one decode job is in flight; a request made while one runs waits in a single pending
// slot, and a newer request replaces it, so a scrub of 30 frames decodes the one in flight and the last one. The
// decoder belongs to the stream's session (StreamSession owns it with the stream's other handles and closes it first),
// is opened on the first request and reused: ovt_decoder_seek() runs only when the target is not the next picture in
// display order (CoreFrameDecoder).
//
// The feed's jobs carry the session's JobsModel owner, so closing the file waits for them (§11.7) before the decoder
// and the stream close.

#ifndef OVT_APP_PICTURE_DECODE_FEED_H
#define OVT_APP_PICTURE_DECODE_FEED_H

#include <QtQml/qqmlregistration.h>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include "ovt/decode.h"
#include "ovt/status.h"
#include "picture_frame.h"

namespace ovt::app {

class JobsModel;
class StreamIndexHandle;

// The playback decoder of one stream, as the feed uses it. Called from job threads, one call at a time (the feed has
// at most one job in flight per decoder).
class FrameDecoder {
 public:
  FrameDecoder() = default;
  FrameDecoder(const FrameDecoder&) = delete;
  FrameDecoder& operator=(const FrameDecoder&) = delete;
  FrameDecoder(FrameDecoder&&) = delete;
  FrameDecoder& operator=(FrameDecoder&&) = delete;
  virtual ~FrameDecoder() = default;

  // The picture of `display_index` as a new PictureFrame in `out`. On failure a status and `error` ("CODE: message").
  virtual ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) = 0;

  // The same, from a job: `abandoned()` says the request is no longer wanted (its job was cancelled, or a newer request
  // replaced it). A decoder that makes the caller wait for another decode gives up with OVT_E_CANCELLED once it is
  // true, rather than decoding a picture that is thrown away (#1576). A decode that has begun is not interrupted. The
  // default never waits, so it just decodes.
  virtual ovt_status decode_wanted(int display_index, std::shared_ptr<PictureFrame>& out, QString& error,
                                   const std::function<bool()>& /*abandoned*/) {
    return decode(display_index, out, error);
  }

  // The session is closing: a caller waiting for this decoder gives up (OVT_E_CANCELLED) and later calls fail at once.
  // Called on the GUI thread before the session waits for its jobs. A decoder that never waits ignores it.
  virtual void shut() noexcept {}
};

// The library's decoder over an indexed ovt_Stream (not owned; it must outlive this object). Opened on the first
// decode with ovt_decoder_open(prefer_hw = 1), closed by the destructor.
class CoreFrameDecoder final : public FrameDecoder {
 public:
  // `stream_lock` (may be null) is taken while the decoder opens, the one call that uses the ovt_Stream itself
  // (chapter 12 §12.3.1 rule 4); the StreamSession passes its StreamGuard mutex.
  // `prefer_hw` is ovt_decoder_open()'s: 1 = hardware first (the application), 0 = software (tests that need a
  // reference decode).
  explicit CoreFrameDecoder(ovt_Stream* stream, std::shared_ptr<std::timed_mutex> stream_lock = {}, int prefer_hw = 1)
      : stream_(stream), stream_lock_(std::move(stream_lock)), prefer_hw_(prefer_hw) {}
  ~CoreFrameDecoder() override;
  CoreFrameDecoder(const CoreFrameDecoder&) = delete;
  CoreFrameDecoder& operator=(const CoreFrameDecoder&) = delete;
  CoreFrameDecoder(CoreFrameDecoder&&) = delete;
  CoreFrameDecoder& operator=(CoreFrameDecoder&&) = delete;

  // One decode at a time (FR-API-005, chapter 12 §12.3.1 rule 4; D's ruling on #1531, 8063910398): a call from a second
  // thread waits for the one in progress (50 ms slices; shut() ends the wait), so two feeds that end up on one decoder
  // take turns and each call returns the picture it asked for (#1576 is the speed cost of two feeds seeking back and
  // forth). Lock order: this mutex first, then the session's stream lock, which a decode takes only to open the library
  // decoder. Nothing may call decode() while holding the stream lock (see StreamGuard). Callers are job threads.
  ovt_status decode(int display_index, std::shared_ptr<PictureFrame>& out, QString& error) override;
  ovt_status decode_wanted(int display_index, std::shared_ptr<PictureFrame>& out, QString& error,
                           const std::function<bool()>& abandoned) override;
  void shut() noexcept override { closing_.store(true, std::memory_order_release); }

  // How many decodes had to seek (ovt_decoder_frame) rather than take the next picture (ovt_decoder_next).
  [[nodiscard]] int seeks() const { return seeks_; }
  // The decoder the library opened ("ffmpeg:h264_videotoolbox"); empty before the first decode.
  [[nodiscard]] QString decoder_id() const;
  // Whether the last picture came from a hardware decoder (ovt_Picture::hw_decoded): 1, 0, or -1 before any. The id
  // above is the path chosen at open; a hardware path that libavcodec rejected falls back to software without changing
  // it.
  [[nodiscard]] int last_hw_decoded() const { return last_hw_decoded_; }

 private:
  // The picture of `display_index` stepping over the output pictures before it, or nullptr when a seek is needed.
  ovt_Picture* take_ahead(int display_index);
  void report_stats();

  ovt_Stream* stream_;
  std::shared_ptr<std::timed_mutex> stream_lock_;
  ovt_status decode_unguarded(int display_index, std::shared_ptr<PictureFrame>& out, QString& error);
  std::timed_mutex decode_mutex_;        // held for the length of one decode
  std::atomic<bool> closing_{false};     // shut(): waiting callers give up
  std::atomic<bool> serialised_{false};  // the debug line about sharing was written
  int prefer_hw_ = 1;
  int last_hw_decoded_ = -1;
  ovt_Decoder* decoder_ = nullptr;
  int next_display_ = -1;  // the display index ovt_decoder_next() returns next; -1 = unknown (seek)
  int seeks_ = 0;
  int decodes_ = 0;             // pictures made since the last stats line
  std::int64_t decode_ns_ = 0;  // their time in the library (ovt_decoder_next / ovt_decoder_frame)
  std::int64_t copy_ns_ = 0;    // and in picture_frame_from()
};

// An ovt_Picture as a PictureFrame that owns its samples: planes copied row by row (the stride dropped), colour
// description, frame id and conformance window carried over. nullptr for a picture make_picture_frame() refuses.
[[nodiscard]] std::shared_ptr<PictureFrame> picture_frame_from(const ovt_Picture& picture);

class PictureDecodeFeed : public QObject {
  Q_OBJECT
  QML_ELEMENT
  // The panel's PictureController (frameWanted), StreamSessions (the active file's decoder), JobsModel and the
  // PictureHost the pictures go to. QObject* so that QML can pass the singletons and the host item.
  Q_PROPERTY(QObject* controller READ controller WRITE set_controller NOTIFY bindingChanged)
  Q_PROPERTY(QObject* sessions READ sessions WRITE set_sessions NOTIFY bindingChanged)
  Q_PROPERTY(QObject* jobs READ jobs WRITE set_jobs NOTIFY bindingChanged)
  Q_PROPERTY(QObject* host READ host WRITE set_host NOTIFY bindingChanged)
  // The file whose session to decode (Dual view's slot B, WI-2.489); empty = the active file's, as for the Picture
  // panel.
  Q_PROPERTY(QString fileId READ file_id WRITE set_file_id NOTIFY bindingChanged)
  // Decode with the session's second decoder instead of its first (compare slot B of the active file itself,
  // WI-2.486d), so that the feed of slot A and this one never share an ovt_Decoder.
  Q_PROPERTY(bool secondDecoder READ second_decoder WRITE set_second_decoder NOTIFY bindingChanged)
  // §11.3.2 States "loading": a decode job runs or waits for the picture on screen.
  Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
  // §11.3.2 States "error": the last decode failed ("CODE: message"); cleared by the next picture shown.
  Q_PROPERTY(QString error READ error NOTIFY errorChanged)
  // §11.3.2 States "error" before any decode (#1771): why the file can give no picture at all
  // (StreamSessions::pictureUnavailable: its session failed, the file is missing or is raw YUV); empty while it opens
  // or once it is ready. The panel shows it in place of the loading text.
  Q_PROPERTY(QString unavailable READ unavailable NOTIFY unavailableChanged)

 public:
  using Sink = std::function<void(std::shared_ptr<const PictureFrame>)>;

  explicit PictureDecodeFeed(QObject* parent = nullptr);
  ~PictureDecodeFeed() override;
  PictureDecodeFeed(const PictureDecodeFeed&) = delete;
  PictureDecodeFeed& operator=(const PictureDecodeFeed&) = delete;
  PictureDecodeFeed(PictureDecodeFeed&&) = delete;
  PictureDecodeFeed& operator=(PictureDecodeFeed&&) = delete;

  [[nodiscard]] QObject* controller() const { return controller_; }
  void set_controller(QObject* controller);
  [[nodiscard]] QObject* sessions() const { return sessions_; }
  void set_sessions(QObject* sessions);
  [[nodiscard]] QObject* jobs() const;
  void set_jobs(QObject* jobs);
  [[nodiscard]] QObject* host() const { return host_; }
  void set_host(QObject* host);
  [[nodiscard]] QString file_id() const { return file_id_; }
  void set_file_id(const QString& id);
  [[nodiscard]] bool second_decoder() const { return second_decoder_; }
  void set_second_decoder(bool second);

  // Where the pictures go instead of the host (tests; nullptr returns to the host).
  void setSink(Sink sink) { sink_ = std::move(sink); }
  // The stream to decode (StreamSessions sets it for the active file): its decoder (null = none; not owned, alive
  // until the jobs of `owner` have returned), the session's JobsModel owner and its index (decode -> display order).
  void setSource(FrameDecoder* decoder, const QString& owner, std::shared_ptr<const StreamIndexHandle> index = {});

  // WI-1.475b (FR-PLN-004): while a probe is pinned the feed also decodes frame n−1 (the frame before the shown one in
  // the current order) when the host does not hold it, and hands it to PictureHost::set_previous_picture(). These
  // hooks stand in for the host (tests): `deliver` receives the frame, `present(displayOrder)` says whether it is
  // already held, `pending(on)` reports the decode running.
  struct PreviousHooks {
    std::function<void(std::shared_ptr<const PictureFrame>)> deliver;
    std::function<bool(bool)> present;
    std::function<void(bool)> pending;
  };
  void setPreviousHooks(PreviousHooks hooks) { previous_hooks_ = std::move(hooks); }
  // Decode order needs the index (decode index → display index); tests supply it here (-1 = never shown).
  void setDisplayOfDecode(std::function<int(int)> map) { display_of_decode_ = std::move(map); }
  [[nodiscard]] bool previousRunning() const { return previous_running_ != 0; }
  // Decode jobs started for frame n−1 (acceptance test 2: none while the probe is unpinned).
  [[nodiscard]] int previousJobsStarted() const { return previous_jobs_started_; }

  // frameWanted(decode_index, display_index). A display index < 0 is looked up in the index by decode index.
  Q_INVOKABLE void request(int decode_index, int display_index);

  [[nodiscard]] bool loading() const { return running_ != 0 || pending_ >= 0; }
  [[nodiscard]] QString error() const { return error_; }
  [[nodiscard]] QString unavailable() const { return unavailable_; }

  // Test hooks (acceptance test 2): decode jobs started, the most that ever ran at once, the last picture shown.
  [[nodiscard]] int jobsStarted() const { return jobs_started_; }
  [[nodiscard]] int maxInFlight() const { return stats_->max_in_flight.load(); }
  [[nodiscard]] int shownDisplayIndex() const { return shown_display_; }
  [[nodiscard]] const FrameDecoder* source_decoder() const { return decoder_; }

 Q_SIGNALS:
  void bindingChanged();
  void loadingChanged();
  void errorChanged();
  void unavailableChanged();
  // A decoded picture went to the host (or the sink).
  void shown(int display_index);

 private:
  struct Result;
  struct Stats {
    std::atomic<int> in_flight{0};
    std::atomic<int> max_in_flight{0};
  };

  void start(int display_index);
  // WI-1.475b: start, restart or cancel the decode of frame n−1 for the shown picture and the pinned probe.
  void update_previous();
  void start_previous(int display_index);
  [[nodiscard]] int previous_target(bool display_order) const;
  [[nodiscard]] bool previous_present(bool display_order) const;
  void deliver_previous(std::shared_ptr<const PictureFrame> frame) const;
  void report_previous_pending(bool pending);
  void on_job_finished(quint64 job_id, int status);
  void update_source();
  void deliver(std::shared_ptr<const PictureFrame> frame);
  void set_error(const QString& error);

  QPointer<QObject> controller_;
  QPointer<QObject> sessions_;
  QPointer<JobsModel> jobs_;
  QPointer<QObject> host_;
  QString file_id_;
  bool second_decoder_ = false;
  Sink sink_;
  FrameDecoder* decoder_ = nullptr;
  QString owner_;
  std::shared_ptr<const StreamIndexHandle> index_;
  quint64 running_ = 0;  // the job in flight (0 = none)
  std::shared_ptr<Result> result_;
  int pending_ = -1;  // display index waiting for the job in flight; -1 = none
  int wanted_ = -1;   // the last display index requested
  int shown_display_ = -1;
  int shown_decode_ = -1;
  int jobs_started_ = 0;
  PreviousHooks previous_hooks_;
  std::function<int(int)> display_of_decode_;
  quint64 previous_running_ = 0;  // the frame n−1 job in flight (0 = none)
  std::shared_ptr<Result> previous_result_;
  int previous_failed_ = -1;  // display index whose decode failed for the picture shown; not retried until it changes
  int previous_jobs_started_ = 0;
  bool previous_pending_reported_ = false;
  std::shared_ptr<Stats> previous_stats_ = std::make_shared<Stats>();
  // Drop accounting for the log line of report_flow() (WI-1.470): requests that waited in the one pending slot and
  // were replaced, how long the others waited, and how long a job took from enqueue until the GUI thread handled it.
  void report_flow();
  int flow_requests_ = 0;
  int flow_replaced_ = 0;
  int flow_jobs_ = 0;
  QElapsedTimer pending_clock_;
  QElapsedTimer job_clock_;
  std::int64_t flow_wait_ns_ = 0;
  std::int64_t flow_job_ns_ = 0;
  std::int64_t flow_max_job_ns_ = 0;
  QString error_;
  QString unavailable_;
  std::shared_ptr<Stats> stats_ = std::make_shared<Stats>();
};

}  // namespace ovt::app

#endif  // OVT_APP_PICTURE_DECODE_FEED_H
