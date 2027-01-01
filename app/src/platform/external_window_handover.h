// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ExternalWindowHandover (chapter 11 §11.5.5 item 6, WI-A.454): hands a window that another thread owns (Android: the
// HDR sibling's ANativeWindow, owned by the UI thread's SurfaceHolder callbacks) to the renderer that draws into it
// (Qt's render thread), and takes it back without a deadlock.
//
//   - The owner publishes a window (surfaceCreated/surfaceChanged) and withdraws it (surfaceDestroyed).
//   - The renderer brackets every frame with begin_frame()/end_frame(). begin_frame() returns the published window and
//     takes the renderer's own reference to it the first time it sees it; the renderer then retargets to the window
//     (or away from it, when none is published) inside the frame. end_frame() drops the renderer's reference to a
//     window that it left in that frame.
//   - withdraw() waits, at most `bound`, only while a frame that took the withdrawn window is in flight
//     (§11.5.5 item 6). Otherwise it returns at once: the renderer may not run again for a long time (onStop,
//     a covered window, Qt stopped by the #1652/#1720 rules), and the next frame sees no window, retargets away and
//     destroys its EGLSurface. A timeout stays memory-safe, because the renderer's own reference keeps the window
//     object alive until it has left it; a swap into a dead window only fails (RND-0002 → EMBEDDED).
//
//   - A window published again after a withdraw() is a new window even at the same address: the renderer's next
//     frame leaves it (window == nullptr) and the frame after takes it again, so the renderer never keeps an EGLSurface
//     on an abandoned buffer queue.
//   - One host owns the window at a time (claim() / unclaim(), GUI thread): with two Picture hosts (Dual View, the
//     HDR monitor follow host) the first that wants NATIVE keeps it and the others stay EMBEDDED.
//
// No other lock is held while withdraw() waits, and the renderer takes this one only briefly. Portable (the window is a
// void*, the reference counting is two callbacks), so the host tests run it on Linux with fakes.

#ifndef OVT_APP_PLATFORM_EXTERNAL_WINDOW_HANDOVER_H
#define OVT_APP_PLATFORM_EXTERNAL_WINDOW_HANDOVER_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

namespace ovt::app {

class ExternalWindowHandover {
 public:
  // Reference counting of the window (Android: ANativeWindow_acquire / ANativeWindow_release).
  using RefFn = void (*)(void* window);
  static constexpr std::chrono::milliseconds kDefaultBound{250};

  // What the renderer draws into this frame. window == nullptr: none (EMBEDDED).
  struct Frame {
    void* window = nullptr;
    int width = 0;
    int height = 0;
    std::uint64_t generation = 0;  // bumped by every publish(), withdraw() and forced leave
    std::uint64_t take = 0;        // the renderer's hold on `window`: release_renderer() names it (0: no window)
  };

  ExternalWindowHandover(RefFn acquire, RefFn release, std::chrono::milliseconds bound = kDefaultBound);
  ~ExternalWindowHandover();  // drops the renderer's reference, if it still holds one
  ExternalWindowHandover(const ExternalWindowHandover&) = delete;
  ExternalWindowHandover& operator=(const ExternalWindowHandover&) = delete;
  ExternalWindowHandover(ExternalWindowHandover&&) = delete;
  ExternalWindowHandover& operator=(ExternalWindowHandover&&) = delete;

  // Owner thread. Publishes `window` (or a new size of it). The caller keeps its own reference while it is published.
  void publish(void* window, int width, int height);
  // Owner thread. Withdraws the published window. Returns false only when a frame using it was in flight and did not
  // end within the bound (the caller logs one line); true otherwise.
  bool withdraw();

  // Renderer thread: the start of a frame. Marks the frame in flight. `renderer` names the caller (PictureHost's
  // renderer passes itself): a hold that another renderer continues on the same window gets a new take, so the one that
  // drew there before cannot release it (Reviewer D, #1868 S1).
  [[nodiscard]] Frame begin_frame(const void* renderer = nullptr);
  // Renderer thread: the end of the frame begun last. Releases the renderer's reference to a window it left.
  void end_frame();
  // Renderer thread, outside a frame: the renderer has left the window for a target that does not come from this
  // handover (the host went EMBEDDED), or the renderer itself goes (its window's Activity was destroyed while NATIVE,
  // and no frame comes to leave the window). Drops the reference of the hold `take` (Frame::take of the renderer's
  // last frame with a window); a later begin_frame() takes a new one. Does nothing when another hold was taken since:
  // the handover is process-wide, so a renderer that goes late must not drop the new shell's renderer's hold.
  void release_renderer(std::uint64_t take);

  // GUI thread: the host that may go NATIVE on this window. claim() returns true when `owner` holds the window (it
  // had it, or nobody did); unclaim() returns true when `owner` held it and now nobody does.
  [[nodiscard]] bool claim(const void* owner);
  bool unclaim(const void* owner);
  [[nodiscard]] const void* owner() const;

  // Renderer thread: whether the last NATIVE render into the window presented without an error; false again when the
  // renderer leaves it, and when the hold changes hands (#2129): a new claim, or another renderer continuing on the
  // same window, starts unpresented. Device tests read it (SiblingSurfaceTest M1); the hole follows PictureHost's own
  // count of NATIVE presents, not this flag.
  void set_presented(bool presented);
  [[nodiscard]] bool presented() const;

  // Renderer thread, inside a frame: names what the frame does from now on (a string literal: only the pointer is
  // kept), for the line of a withdraw() that timed out (#2049). begin_frame() starts each frame at "begin".
  void mark_stage(const char* stage);
  // Owner thread, after withdraw() returned false (#2049): how long the frame in flight has run and its last stage,
  // for instance "ran 312 ms, in 'native render (draw + swap)' for 290 ms", or that it has ended since.
  [[nodiscard]] std::string frame_in_flight() const;

  // Tests and diagnostics.
  [[nodiscard]] bool in_frame() const;
  [[nodiscard]] bool renderer_holds() const;  // the renderer has a window (it presents to it, or is about to leave it)
  // The renderer holds no withdrawn window: none at all, or only the one published now, and no reference left to drop
  // (HdrSurfaceTest C2: it let go of the destroyed Activity's window by itself).
  [[nodiscard]] bool renderer_holds_only_published() const;
  [[nodiscard]] std::uint64_t generation() const;

 private:
  RefFn acquire_;
  RefFn release_;
  std::chrono::milliseconds bound_;
  mutable std::mutex mutex_;
  std::condition_variable frame_ended_;
  Frame published_;
  void* renderer_window_ = nullptr;  // the window the renderer holds a reference to
  void* frame_window_ = nullptr;     // the window of the frame in flight
  void* leaving_ = nullptr;          // the reference to drop at end_frame()
  bool in_frame_ = false;
  bool withdrawn_ = false;               // a withdraw() since the renderer last took a window
  std::uint64_t take_ = 0;               // bumped when a window is taken, or a hold continued by another renderer
  const void* take_renderer_ = nullptr;  // the renderer of the hold `take_`
  bool presented_ = false;
  const void* owner_ = nullptr;
  std::chrono::steady_clock::time_point frame_start_;  // #2049: when the frame in flight began
  std::chrono::steady_clock::time_point stage_start_;  // and when it entered stage_
  const char* stage_ = "";
};

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_EXTERNAL_WINDOW_HANDOVER_H
