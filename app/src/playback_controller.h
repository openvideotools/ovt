// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// PlaybackController (chapter 11 §11.2.3 Navigate ▸ Play/Pause, §11.2.4 toolbar; FR-DEC-009; WI-1.470): the QML
// singleton `Playback` that plays the active file at 1×. Play moves SelectionModel (origin "playback") along the
// PlaybackSchedule of the file's shown frames in display order, each frame at the time the container's timestamps give
// it, whatever order the Timeline shows. The Picture panel follows Selection, so its PictureDecodeFeed decodes each
// frame in turn: consecutive display indices are the decoder's next pictures (ovt_decoder_next, no seek). The
// controller only moves the selection and never decodes or waits, so the GUI thread is never blocked by playback.
//
// Slower than real time: the schedule does not wait for the decoder. The selection (Timeline cursor, panels) keeps the
// clock; the feed shows the newest requested picture when its decode in flight ends, skipping the frames in between
// (§11.3.2 loading), and the status bar counts them: a frame is dropped when a later frame of the run reached the
// screen and it did not. SPEC-ASSUMPTION(#1368): that reading of "dropping frames only when decoding falls behind"; the
// selection updates at most every 16 ms (above 60 fps frames are skipped in the selection and count as dropped).

// Playback pauses by itself at the last frame, on any change of the selected frame that it did not make (a step, a
// jump, a click in the Timeline) and when the active file changes or closes; play at the last frame starts over. The
// time comes from a PlaybackClock (a fake one in the tests): tick() reads it, and the QTimer only calls tick().

#ifndef OVT_APP_PLAYBACK_CONTROLLER_H
#define OVT_APP_PLAYBACK_CONTROLLER_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <cstdint>
#include <memory>
#include <vector>

#include "models/playback_schedule.h"

namespace ovt::app {

class SelectionModel;
class StreamIndexModel;
class StreamSessions;

class PlaybackClock {
 public:
  PlaybackClock() = default;
  PlaybackClock(const PlaybackClock&) = delete;
  PlaybackClock& operator=(const PlaybackClock&) = delete;
  PlaybackClock(PlaybackClock&&) = delete;
  PlaybackClock& operator=(PlaybackClock&&) = delete;
  virtual ~PlaybackClock() = default;
  // A monotonic time in nanoseconds.
  [[nodiscard]] virtual std::int64_t now_ns() = 0;
};

class PlaybackController : public QObject {
  Q_OBJECT
  QML_NAMED_ELEMENT(Playback)
  QML_SINGLETON
  // True while the active file has an index with frames: Play/Pause is enabled.
  Q_PROPERTY(bool available READ available NOTIFY stateChanged)
  Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
  // Of the current or last run: the frame rate of its schedule, frames that reached the Picture panel (after the one
  // playback started at), frames dropped (see above).
  Q_PROPERTY(double frameRate READ frame_rate NOTIFY statsChanged)
  Q_PROPERTY(int presentedFrames READ presented_frames NOTIFY statsChanged)
  Q_PROPERTY(int droppedFrames READ dropped_frames NOTIFY statsChanged)
  // "Playing 24.0 fps · 0 dropped" while playing, else empty (the status bar); "Playing 25.0 fps (assumed) · …" for
  // a stream without timing, whose rate is the assumed one of chapter 06 §6.2.6 (#1539).
  Q_PROPERTY(QString statusText READ status_text NOTIFY statsChanged)
  // True when the current or last run's rate is assumed; rateAssumedReason is the tooltip (SYN-GEN-0104's text).
  Q_PROPERTY(bool rateAssumed READ rate_assumed NOTIFY statsChanged)
  Q_PROPERTY(QString rateAssumedReason READ rate_assumed_reason CONSTANT)

 public:
  enum class Stop : std::uint8_t { User, End, Navigation, FileChanged };

  PlaybackController();
  ~PlaybackController() override;
  PlaybackController(const PlaybackController&) = delete;
  PlaybackController& operator=(const PlaybackController&) = delete;
  PlaybackController(PlaybackController&&) = delete;
  PlaybackController& operator=(PlaybackController&&) = delete;

  // Connects to the application's singletons (Main.qml, AndroidShell.qml); either may be null.
  Q_INVOKABLE void bind(QObject* sessions, QObject* selection);

  Q_INVOKABLE void play();
  Q_INVOKABLE void pause();
  Q_INVOKABLE void toggle();
  // Carries out the Navigate action; true for "navigate.playPause".
  Q_INVOKABLE bool activate(const QString& action_id);
  // The Picture panel showed the picture of this display index (the QML connects PictureDecodeFeed::shown).
  Q_INVOKABLE void framePresented(int display_index);

  // The time source (tests; nullptr returns to the steady clock). Not owned by the clock's users.
  void setClock(std::shared_ptr<PlaybackClock> clock);
  // Moves the selection to the frame due now and arms the next one; the timer calls this.
  void tick();

  [[nodiscard]] bool available() const;
  [[nodiscard]] bool playing() const { return playing_; }
  [[nodiscard]] double frame_rate() const { return schedule_.frames_per_second(); }
  [[nodiscard]] int presented_frames() const { return presented_count_; }
  [[nodiscard]] int dropped_frames() const;
  [[nodiscard]] QString status_text() const;
  [[nodiscard]] bool rate_assumed() const { return rate_assumed_; }
  [[nodiscard]] static QString rate_assumed_reason();
  // Why the last run stopped.
  [[nodiscard]] Stop lastStop() const { return last_stop_; }
  // Test hook: the interval of the wake-up timer as last armed, in ms.
  [[nodiscard]] int wakeIntervalMs() const { return timer_.interval(); }
  [[nodiscard]] const PlaybackSchedule& schedule() const { return schedule_; }

 Q_SIGNALS:
  void stateChanged();
  void playingChanged();
  void statsChanged();

 private:
  void on_active_changed();
  void on_selection_changed(int mask);
  void stop(Stop reason);
  void arm();
  void select(std::size_t slot);

  QPointer<StreamSessions> sessions_;
  QPointer<SelectionModel> selection_;
  QPointer<StreamIndexModel> index_;
  std::shared_ptr<PlaybackClock> clock_;
  QTimer timer_;
  PlaybackSchedule schedule_;
  bool playing_ = false;
  bool rate_assumed_ = false;  // the schedule runs at the assumed rate (#1539)
  bool selecting_ = false;     // select() is changing the selection: not a navigation
  std::int64_t start_ns_ = 0;
  std::int64_t last_select_ns_ = 0;
  std::size_t current_slot_ = 0;
  std::vector<char> presented_;  // per slot: reached the Picture panel
  int presented_count_ = 0;
  std::size_t max_presented_slot_ = 0;
  Stop last_stop_ = Stop::User;
  std::vector<std::int64_t> selected_at_;  // per slot: when it was selected (the clock)
  int skipped_by_tick_ = 0;                // slots a late tick jumped over without selecting them
  std::int64_t present_ns_ = 0;            // selection -> picture shown, summed, and the longest
  std::int64_t max_present_ns_ = 0;
  int late_pictures_ = 0;  // shown after the next slot was already due
  int selects_ = 0;        // selections this run made, and the real time their handlers took
  std::int64_t select_ns_ = 0;
  std::int64_t max_select_ns_ = 0;
};

}  // namespace ovt::app

#endif  // OVT_APP_PLAYBACK_CONTROLLER_H
