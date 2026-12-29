// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FrameAnalysisStore (chapter 11 §11.3.2 "analysis pending", chapter 0 §0.7.3; WI-2.480): the GUI-side LRU of
// FrameAnalysis FlatBuffers of ONE stream (Dual view has one store per side, WI-2.489), the GOP-local analysis jobs
// that fill it, and the state behind the "analysis pending" band of the Picture panel.
//
// Requests are coalesced: every request() restarts a kCoalesceMs timer and keeps only the last kMaxStarted distinct
// frames, so a scrub of 30 frames starts at most two jobs (the last two). Jobs run on the JobsModel (cancellation,
// progress, ETA) and are serialised by the analyzer, because an ovt_Analysis is used by one thread at a time
// (FR-API-005). The LRU counts grids (one FrameAnalysis each), not frames or bytes.
//
// Chapter 11 WI-2.480 Interface: the store is bound to its stream through its FrameAnalyzer at construction, so
// request() takes the frame only (#932).

#ifndef OVT_APP_MODELS_FRAME_ANALYSIS_STORE_H
#define OVT_APP_MODELS_FRAME_ANALYSIS_STORE_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtGlobal>

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "ovt/analysis.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::app {

// Produces the FrameAnalysis bytes of one frame of one stream. Called from job threads, one call at a time per
// store (the store serialises them); must observe `job` for cancellation.
class FrameAnalyzer {
 public:
  FrameAnalyzer() = default;
  FrameAnalyzer(const FrameAnalyzer&) = delete;
  FrameAnalyzer& operator=(const FrameAnalyzer&) = delete;
  FrameAnalyzer(FrameAnalyzer&&) = delete;
  FrameAnalyzer& operator=(FrameAnalyzer&&) = delete;
  virtual ~FrameAnalyzer() = default;

  virtual ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) = 0;
  // As analyse(), requesting the planes of the ovt.fb.PlaneStage bits in `plane_stage_mask` (WI-2.483b, §11.3.10
  // "Plane requests"); the store passes its mask captured when the job was queued. The default ignores the mask.
  virtual ovt_status analyse_with_planes(int decode_index, std::uint32_t plane_stage_mask, ovt_Job* job,
                                         std::vector<std::uint8_t>& out);
  // The plane blob `blob_id` of a FrameAnalysis this analyzer delivered, tightly packed (stride = width * sample
  // bytes, little-endian samples; WI-2.483). False when the analyzer has no such plane. Called on the GUI thread
  // with the store's analyzer lock held; the default has no planes.
  virtual bool read_plane(const std::string& blob_id, std::vector<std::uint8_t>& out);
  // The code and message of the last failed analyse() on the calling thread (the core's thread-local last error,
  // #1876); both empty when there is no detail. Called by the job body right after a failing analyse(); the default
  // has none.
  struct Error {
    std::string code;  // "ANA-0005"
    std::string message;
  };
  virtual Error last_error();
};

// The production analyzer: ovt_analysis_frame() on an open session (not owned; must outlive the analyzer).
class CoreFrameAnalyzer final : public FrameAnalyzer {
 public:
  explicit CoreFrameAnalyzer(ovt_Analysis* analysis, std::uint32_t plane_stage_mask = 0)
      : analysis_(analysis), plane_stage_mask_(plane_stage_mask) {}

  ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) override;
  ovt_status analyse_with_planes(int decode_index, std::uint32_t plane_stage_mask, ovt_Job* job,
                                 std::vector<std::uint8_t>& out) override;
  bool read_plane(const std::string& blob_id, std::vector<std::uint8_t>& out) override;
  Error last_error() override;

 private:
  ovt_Analysis* analysis_;
  std::uint32_t plane_stage_mask_;
};

class FrameAnalysisStore : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created by the application for each open stream")
  // The Picture panel's band: shown while the current frame has no FrameAnalysis (§11.3.2 States).
  Q_PROPERTY(bool pending READ pending NOTIFY pendingChanged)
  // 0..1 of the running job, -1 when indeterminate; ETA in seconds, -1 when unknown.
  Q_PROPERTY(double progress READ progress NOTIFY pendingChanged)
  Q_PROPERTY(int etaSeconds READ etaSeconds NOTIFY pendingChanged)
  Q_PROPERTY(QString text READ text NOTIFY pendingChanged)
  // Spec §11.3.2 / §11.7 (GUI-ANA-0001, rc139): the analysis of the frame on screen failed. "Analysis of frame 12
  // failed (ANA-0005)" for the error badge that replaces the band; empty otherwise. `A` (request(frame, true)) clears
  // it and retries.
  Q_PROPERTY(QString failedText READ failedText NOTIFY pendingChanged)
  // Preferences ▸ Decoding ▸ "Auto-analyse on overlay mode" (§11.4.2): requestIfAuto() does nothing when off.
  // The decode index of the frame on screen (-1: none); the band reports on it.
  Q_PROPERTY(int currentDecodeIndex READ currentDecodeIndex WRITE setCurrentDecodeIndex NOTIFY pendingChanged)
  // An overlay mode needing block data is on (§11.4.2): the band shows "press A" before any job exists.
  Q_PROPERTY(bool overlaysRequested READ overlaysRequested WRITE setOverlaysRequested NOTIFY pendingChanged)
  Q_PROPERTY(bool autoAnalyse READ autoAnalyse WRITE setAutoAnalyse NOTIFY autoAnalyseChanged)
  // The ovt.fb.PlaneStage bits the next analysis requests carry (§11.3.10 "Plane requests", WI-2.483b): all seven
  // while the Block Samples panel is open, 0 otherwise (the default).
  Q_PROPERTY(quint32 planeStageMask READ planeStageMask WRITE setPlaneStageMask NOTIFY planeStageMaskChanged)

 public:
  static constexpr int kCoalesceMs = 200;  // scrub requests settle for this long before a job starts
  static constexpr int kMaxStarted = 2;    // jobs started for one burst of requests: the last two frames
  static constexpr std::size_t kMaxGrids = 64;

  // `jobs` and `analyzer` must outlive the store. `owner` is the JobsModel owner string of the open file.
  FrameAnalysisStore(JobsModel* jobs, FrameAnalyzer* analyzer, QString owner = QString(), QObject* parent = nullptr);
  ~FrameAnalysisStore() override;
  FrameAnalysisStore(const FrameAnalysisStore&) = delete;
  FrameAnalysisStore& operator=(const FrameAnalysisStore&) = delete;
  FrameAnalysisStore(FrameAnalysisStore&&) = delete;
  FrameAnalysisStore& operator=(FrameAnalysisStore&&) = delete;

  // Asks for the analysis of `frame` (by decode index). Does nothing for a resident frame (it becomes the most
  // recently used). With `immediate` (the `A` key) the coalescing wait is skipped.
  void request(FrameId frame, bool immediate = false);
  // As request(), when Auto-analyse is on and the frame's last analysis did not fail (#1876: an automatic request
  // never retries a failed frame; `A` and the other explicit requests do).
  void requestIfAuto(FrameId frame);
  // The resident FrameAnalysis of `frame`, or nullptr. The pointer is valid until the next request(), arrival or
  // cancelAll() (an arrival may evict it); copy what must outlive that.
  [[nodiscard]] const fb::FrameAnalysis* get(FrameId frame);
  // The verified FlatBuffer bytes behind get(), shared so the render thread can build overlays from them after the
  // store evicts the grid (WI-2.481b); nullptr when `frame` is not resident. Also makes it the most recently used.
  [[nodiscard]] std::shared_ptr<const std::vector<std::uint8_t>> bytes(FrameId frame);
  [[nodiscard]] bool contains(FrameId frame) const;
  Q_INVOKABLE [[nodiscard]] bool hasAnalysis(int decode_index) const { return grids_.contains(decode_index); }
  [[nodiscard]] std::uint32_t planeStageMask() const { return plane_stage_mask_; }
  // Applies to the requests queued from now on. A frame whose record was analysed without some of these bits is
  // analysed again by the next request() and the new record replaces it; a mask of 0 never re-analyses.
  void setPlaneStageMask(std::uint32_t mask);
  // Marks the record of `frame` stale (its planes are gone, e.g. evicted from the core plane LRU) and requests it
  // again; the new record replaces the old one. Does nothing for an unknown frame.
  void reanalyse(FrameId frame, bool immediate = true);
  // Outcome of readPlane().
  enum class PlaneRead : std::uint8_t { Ok, Busy, Missing };
  // Copies the plane blob `blob_id` (a FrameAnalysis.planes[].blob_id) into `out`, tightly packed. Busy while an
  // analysis job holds the analyzer (the GUI thread never waits for it; retry on arrived/pendingChanged).
  [[nodiscard]] PlaneRead readPlane(const std::string& blob_id, std::vector<std::uint8_t>& out);
  // Cancels running jobs and drops every queued request. Resident grids are kept.
  void cancelAll();
  // Drops everything (the stream was closed or re-indexed).
  void clear();

  // The frame the band reports on (the one on screen); pending is true while it has no grid and a request is
  // queued or running for it.
  void setCurrentFrame(FrameId frame);
  [[nodiscard]] int currentDecodeIndex() const { return current_.decode_index; }
  void setCurrentDecodeIndex(int decode_index);

  [[nodiscard]] bool pending() const;
  [[nodiscard]] double progress() const { return progress_; }
  [[nodiscard]] int etaSeconds() const { return eta_seconds_; }
  [[nodiscard]] QString text() const { return text_; }
  [[nodiscard]] QString failedText() const;
  // The frame's last analysis failed and no request has retried it yet.
  [[nodiscard]] bool hasFailed(FrameId frame) const { return failures_.contains(frame.decode_index); }
  [[nodiscard]] bool autoAnalyse() const { return auto_analyse_; }
  void setAutoAnalyse(bool on);
  [[nodiscard]] bool overlaysRequested() const { return overlays_requested_; }
  void setOverlaysRequested(bool on);
  [[nodiscard]] std::size_t size() const { return grids_.size(); }
  // Jobs started since construction (the acceptance test of the coalescing).
  [[nodiscard]] int jobsStarted() const { return jobs_started_; }

 Q_SIGNALS:
  void arrived(ovt::app::FrameId frame);
  // A job ended with an error (not a cancellation). `code` and `message` are the core's last error, empty when it
  // gave none (#1876).
  void failed(ovt::app::FrameId frame, int status, const QString& code, const QString& message);
  void pendingChanged();
  void autoAnalyseChanged();
  void planeStageMaskChanged();

 private:
  struct Result;
  struct Grid {
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;  // shared with the renderer's overlay build (WI-2.481b)
    std::uint32_t mask = 0;                                  // the plane_stage_mask of the request that produced it
    bool stale = false;                                      // planes gone: the next request analyses again
    std::list<int>::iterator lru;
  };
  struct Failure {
    int status = 0;
    QString code;  // the core's diagnostic code, or empty
    QString message;
  };

  void flush();
  void start_job(int decode_index);
  void on_job_finished(quint64 job_id, int status);
  void refresh_progress();
  void insert(int decode_index, std::vector<std::uint8_t> bytes, std::uint32_t mask);
  // No record, a stale one, or one analysed without a bit of the current mask.
  [[nodiscard]] bool needs_analysis(int decode_index) const;
  void touch(Grid& grid);

  JobsModel* jobs_;
  FrameAnalyzer* analyzer_;
  QString owner_;
  QTimer coalesce_;
  std::shared_ptr<std::mutex> analyzer_mutex_;          // one analyser call at a time; shared with the job bodies
  std::vector<int> queued_;                             // distinct decode indices, oldest first, at most kMaxStarted
  std::map<quint64, std::shared_ptr<Result>> running_;  // job id → its result slot
  std::map<int, quint64> running_frame_;                // decode index → job id
  std::map<int, Grid> grids_;
  std::map<int, Failure> failures_;  // decode index → its last failed analysis, until a request retries it
  std::list<int> lru_;               // most recently used first
  FrameId current_;
  int jobs_started_ = 0;
  std::uint32_t plane_stage_mask_ = 0;
  bool auto_analyse_ = true;
  bool overlays_requested_ = false;
  double progress_ = -1.0;
  int eta_seconds_ = -1;
  QString text_;
  QString failed_text_;  // failedText() as last reported
  bool last_pending_ = false;
};

}  // namespace ovt::app

Q_DECLARE_METATYPE(ovt::app::FrameId)

#endif  // OVT_APP_MODELS_FRAME_ANALYSIS_STORE_H
