// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// CompareFeedB (chapter 11 §11.3.2 Compare, §11.4.1 SelectionB; FR-PLN-007; WI-2.486c, WI-2.486d): decodes slot B's
// picture from B's own file, so that the compare modes show two files and not one.
//
// The rule that shapes it (the ruling on #1493): slot B never shows a picture that is not B's frame of the current
// pair as if it were a valid comparison. The feed therefore knows which B frame the slot holds.
// - Paused or stepping: the slot holds B's frame `SelectionB` names or nothing. When SelectionB moves the slot is
//   cleared at once and refilled when the exact frame is decoded (a late or superseded picture is dropped); past B's
//   end or after a failed decode it stays empty. CompareController::bPairExact and the "—" in Selection Info B follow
//   it.
// - Playing: B may lag and never makes A wait. The slot keeps B's newest finished frame, `lagging` is true while it is
//   not SelectionB's (the "B not in step (frame N)" marker), and stopping applies the paused rule: B's exact frame is
//   requested once.
// - A B that is A's own file is decoded by the session's second decoder (WI-2.486d), never by A's.
// "Set as B from memory" is not touched: while bSource is not "file" the feed does nothing.
//
// SPEC-ASSUMPTION(#1493): the rules above are the ruling on #1493 (comment 8049512435), not yet in docs/spec/ (§11.3.2
// is amended with the WI-2.486c and WI-2.486d blocks).

#ifndef OVT_APP_COMPARE_FEED_B_H
#define OVT_APP_COMPARE_FEED_B_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>

#include "picture_frame.h"

namespace ovt::app {

class CompareController;
class JobsModel;
class PlaybackController;
class PictureDecodeFeed;

class CompareFeedB : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(QObject* compare READ compare WRITE set_compare NOTIFY bindingChanged)
  Q_PROPERTY(QObject* sessions READ sessions WRITE set_sessions NOTIFY bindingChanged)
  Q_PROPERTY(QObject* jobs READ jobs WRITE set_jobs NOTIFY bindingChanged)
  // The PlaybackController: B is not requested while it plays.
  Q_PROPERTY(QObject* playback READ playback WRITE set_playback NOTIFY bindingChanged)
  // The PictureHost whose slot B this feed fills.
  Q_PROPERTY(QObject* host READ host WRITE set_host NOTIFY bindingChanged)
  // The B display index the slot holds (always SelectionB's, or -1: empty).
  Q_PROPERTY(int heldFrame READ held_frame NOTIFY stateChanged)
  // The B display index being decoded for SelectionB ("B: decoding frame N…"), or -1.
  Q_PROPERTY(int decodingFrame READ decoding_frame NOTIFY stateChanged)
  // Playing and slot B holds a B frame that is not SelectionB's: "B not in step (frame N)", N = heldFrame.
  Q_PROPERTY(bool lagging READ lagging NOTIFY stateChanged)
  // "CODE: message" of B's last failed decode, else empty; the slot is empty meanwhile.
  Q_PROPERTY(QString error READ error NOTIFY stateChanged)

 public:
  using Slot = std::function<void(std::shared_ptr<const PictureFrame>)>;

  explicit CompareFeedB(QObject* parent = nullptr);
  ~CompareFeedB() override;
  CompareFeedB(const CompareFeedB&) = delete;
  CompareFeedB& operator=(const CompareFeedB&) = delete;
  CompareFeedB(CompareFeedB&&) = delete;
  CompareFeedB& operator=(CompareFeedB&&) = delete;

  [[nodiscard]] QObject* compare() const;
  void set_compare(QObject* compare);
  [[nodiscard]] QObject* sessions() const;
  void set_sessions(QObject* sessions);
  [[nodiscard]] QObject* jobs() const;
  void set_jobs(QObject* jobs);
  [[nodiscard]] QObject* playback() const;
  void set_playback(QObject* playback);
  [[nodiscard]] QObject* host() const { return host_; }
  void set_host(QObject* host);

  // Where the slot-B pictures go instead of the host (tests); a null picture empties the slot.
  void setSlot(Slot slot) { slot_ = std::move(slot); }

  [[nodiscard]] int held_frame() const noexcept { return held_; }
  [[nodiscard]] int decoding_frame() const noexcept { return decoding_; }
  [[nodiscard]] bool lagging() const;
  [[nodiscard]] QString error() const { return error_; }

 Q_SIGNALS:
  void bindingChanged();
  void stateChanged();

 private:
  void refresh();
  void release();
  void request_pair(int want);
  void on_picture(const std::shared_ptr<const PictureFrame>& frame);
  void on_feed_state();
  void put(std::shared_ptr<const PictureFrame> frame, int display_index);
  // (display_index: the B frame the slot now holds, -1 = empty.)
  [[nodiscard]] bool serves_file() const;
  [[nodiscard]] bool playing() const;

  QPointer<CompareController> compare_;
  QPointer<QObject> sessions_;
  QPointer<PlaybackController> playback_;
  QPointer<QObject> host_;
  PictureDecodeFeed* feed_;  // child
  Slot slot_;
  QString file_;   // the B file the feed decodes ("" = idle)
  int held_ = -1;  // the B display index in slot B
  int decoding_ = -1;
  int wanted_ = -1;      // the last display index requested
  bool second_ = false;  // the feed uses the session's second decoder (B is A's own file)
  QString error_;
  bool in_refresh_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_COMPARE_FEED_B_H
