// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Frame navigation (chapter 11 §11.2.3 Navigate menu, §11.4.3 keys; FR-DEC-009, FR-GUI-005; WI-1.469): which frame a
// Navigate action moves to, as a pure function of the FrameTable, the current frame and the action. Every move works
// "in the current order": the position order of the table (decode or display). In display order the frames the index
// marks as not shown (AV1 show_frame = 0 and the like) are skipped, so a step never lands on a picture that is
// never presented; in decode order every frame counts. No Qt types.

#ifndef OVT_APP_MODELS_FRAME_NAVIGATION_H
#define OVT_APP_MODELS_FRAME_NAVIGATION_H

#include <cstdint>
#include <optional>
#include <string_view>

#include "models/frame_table.h"

namespace ovt::app {

enum class Move : std::uint8_t {
  Next,
  Previous,
  Forward10,
  Back10,
  First,
  Last,
  NextRap,
  PreviousRap,
  NextIntra,  // type I (H.26x) or Key / IntraOnly (AV1)
  PreviousIntra,
  NextP,  // type P (H.26x) or Inter (AV1)
  PreviousP,
  NextB,
  PreviousB,
  NextTemporalId,  // same temporal id as the current frame
  PreviousTemporalId,
  NextSameType,  // same codec-native frame type as the current frame
  PreviousSameType,
  NextDecode,  // decode index + 1, whatever the current order
  PreviousDecode,
  NextGop,
  PreviousGop,
  ForwardSecond,
  BackSecond,
};

// The Move of an action id (the menu id of §11.2.3 without "action.", e.g. "navigate.nextType.i"); nullopt for any
// other id, play/pause and the error and bookmark moves included.
[[nodiscard]] std::optional<Move> parse_move(std::string_view action_id) noexcept;

// The decode index the move leads to from `current` (a decode index; negative = nothing selected: forward moves
// start at the first frame, backward moves at the last). nullopt when the move has nowhere to go (end of the stream,
// no such frame, no time base) and the selection stays.
[[nodiscard]] std::optional<int> navigation_target(const FrameTable& table, int current, Move move);

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_FRAME_NAVIGATION_H
