// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SpaceTap (chapter 11 §11.4.3 `Space`; WI-1.470, #1419): the state machine behind SpaceTapFilter. A tap is a Space
// press followed by its release with no pointer press in between; auto-repeat presses and releases are ignored, and a
// Space pressed while a text input, button, combo box or spin box has the focus is not a tap. No Qt types.

#ifndef OVT_APP_MODELS_SPACE_TAP_H
#define OVT_APP_MODELS_SPACE_TAP_H

namespace ovt::app {

class SpaceTap {
 public:
  // A Space press (no modifiers). `focus_keeps_space`: the focused item uses Space itself.
  void press(bool auto_repeat, bool focus_keeps_space) {
    if (auto_repeat) {
      return;
    }
    down_ = !focus_keeps_space;
    consumed_ = false;
  }
  // The pointer or a touch went down (Space+drag, the pan): the press is no longer a tap.
  void pointer_pressed() { consumed_ = true; }
  // A Space release; true when it completes a tap.
  bool release(bool auto_repeat) {
    if (auto_repeat || !down_) {
      return false;
    }
    down_ = false;
    return !consumed_;
  }
  // The window lost the focus or the filter was switched off: a press seen so far is forgotten.
  void reset() { down_ = false; }

 private:
  bool down_ = false;
  bool consumed_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SPACE_TAP_H
