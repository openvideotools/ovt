// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/frame_navigation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <vector>

namespace ovt::app {

namespace {

using Pos = std::ptrdiff_t;

constexpr std::array<std::pair<std::string_view, Move>, 24> kMoves{{
    {"navigate.next", Move::Next},
    {"navigate.previous", Move::Previous},
    {"navigate.next10", Move::Forward10},
    {"navigate.previous10", Move::Back10},
    {"navigate.first", Move::First},
    {"navigate.last", Move::Last},
    {"navigate.nextKey", Move::NextRap},
    {"navigate.previousKey", Move::PreviousRap},
    {"navigate.nextType.i", Move::NextIntra},
    {"navigate.previousType.i", Move::PreviousIntra},
    {"navigate.nextType.p", Move::NextP},
    {"navigate.previousType.p", Move::PreviousP},
    {"navigate.nextType.b", Move::NextB},
    {"navigate.previousType.b", Move::PreviousB},
    {"navigate.nextType.temporalId", Move::NextTemporalId},
    {"navigate.previousType.temporalId", Move::PreviousTemporalId},
    {"navigate.nextSameType", Move::NextSameType},
    {"navigate.previousSameType", Move::PreviousSameType},
    {"navigate.nextDecode", Move::NextDecode},
    {"navigate.previousDecode", Move::PreviousDecode},
    {"navigate.nextGop", Move::NextGop},
    {"navigate.previousGop", Move::PreviousGop},
    {"navigate.forwardSecond", Move::ForwardSecond},
    {"navigate.backSecond", Move::BackSecond},
}};

bool is_intra(fb::FrameType type) {
  return type == fb::FrameType::I || type == fb::FrameType::Key || type == fb::FrameType::IntraOnly;
}
bool is_p(fb::FrameType type) {
  return type == fb::FrameType::P || type == fb::FrameType::Inter;
}

// The frames a step can land on, as positions of the current order in ascending order.
class Walker {
 public:
  explicit Walker(const FrameTable& table) : table_(table) {
    const std::size_t n = table.size();
    const bool display = table.order() == FrameOrder::Display;
    for (std::size_t p = 0; p < n; ++p) {
      // SPEC-ASSUMPTION(#1368): display order skips frames the index marks as not shown; decode order has them all.
      if (!display || table.shown(table.decode_index_at(p))) {
        seq_.push_back(static_cast<Pos>(p));
      }
    }
    if (seq_.empty()) {
      for (std::size_t p = 0; p < n; ++p) {
        seq_.push_back(static_cast<Pos>(p));  // nothing shown at all: do not make the stream unnavigable
      }
    }
  }

  [[nodiscard]] bool empty() const { return seq_.empty(); }
  [[nodiscard]] std::size_t size() const { return seq_.size(); }
  [[nodiscard]] int decode(std::size_t i) const { return table_.decode_index_at(static_cast<std::size_t>(seq_[i])); }
  // Index in seq_ of the first entry after / of the entries before position `p`.
  [[nodiscard]] std::size_t after(Pos p) const {
    return static_cast<std::size_t>(std::upper_bound(seq_.begin(), seq_.end(), p) - seq_.begin());
  }
  [[nodiscard]] std::size_t before(Pos p) const {
    return static_cast<std::size_t>(std::lower_bound(seq_.begin(), seq_.end(), p) - seq_.begin());
  }

  [[nodiscard]] std::optional<int> forward(Pos p, std::size_t count) const {
    const std::size_t i = after(p);
    if (i >= seq_.size()) {
      return std::nullopt;
    }
    return decode(std::min(i + count - 1, seq_.size() - 1));
  }
  [[nodiscard]] std::optional<int> backward(Pos p, std::size_t count) const {
    const std::size_t c = before(p);
    if (c == 0) {
      return std::nullopt;
    }
    return decode(c - 1 >= count - 1 ? c - 1 - (count - 1) : 0);
  }
  template <typename Pred>
  [[nodiscard]] std::optional<int> find_forward(Pos p, Pred pred) const {
    for (std::size_t i = after(p); i < seq_.size(); ++i) {
      if (pred(decode(i))) {
        return decode(i);
      }
    }
    return std::nullopt;
  }
  template <typename Pred>
  [[nodiscard]] std::optional<int> find_backward(Pos p, Pred pred) const {
    for (std::size_t i = before(p); i > 0; --i) {
      if (pred(decode(i - 1))) {
        return decode(i - 1);
      }
    }
    return std::nullopt;
  }

 private:
  const FrameTable& table_;
  std::vector<Pos> seq_;
};

}  // namespace

std::optional<Move> parse_move(std::string_view action_id) noexcept {
  for (const auto& [id, move] : kMoves) {
    if (id == action_id) {
      return move;
    }
  }
  return std::nullopt;
}

std::optional<int> navigation_target(const FrameTable& table, const int current, const Move move) {
  const Walker walk(table);
  if (walk.empty()) {
    return std::nullopt;
  }
  const bool backward = move == Move::Previous || move == Move::Back10 || move == Move::PreviousRap ||
                        move == Move::PreviousIntra || move == Move::PreviousP || move == Move::PreviousB ||
                        move == Move::PreviousTemporalId || move == Move::PreviousSameType ||
                        move == Move::PreviousDecode || move == Move::PreviousGop || move == Move::BackSecond;
  const auto position = current >= 0 ? table.position_of(current) : std::nullopt;
  const bool have = position.has_value();
  // Nothing selected: forward moves start before the first frame, backward moves after the last.
  const Pos p = have ? static_cast<Pos>(*position) : (backward ? static_cast<Pos>(table.size()) : -1);

  std::optional<int> target;
  switch (move) {
    case Move::Next:
      target = walk.forward(p, 1);
      break;
    case Move::Previous:
      target = walk.backward(p, 1);
      break;
    case Move::Forward10:
      target = walk.forward(p, 10);
      break;
    case Move::Back10:
      target = walk.backward(p, 10);
      break;
    case Move::First:
      target = walk.decode(0);
      break;
    case Move::Last:
      target = walk.decode(walk.size() - 1);
      break;
    case Move::NextRap:
    case Move::NextGop:
      target = walk.find_forward(p, [&](int d) { return table.is_rap(d); });
      break;
    case Move::PreviousRap:
      target = walk.find_backward(p, [&](int d) { return table.is_rap(d); });
      break;
    case Move::PreviousGop: {
      // SPEC-ASSUMPTION(#1368): one GOP back is the start of the previous GOP: the second RAP at or before the
      // current frame, else the first frame.
      const auto rap = [&](int d) { return table.is_rap(d); };
      std::optional<int> start;
      if (have && table.is_rap(current)) {
        start = current;
      } else {
        start = walk.find_backward(p, rap);
      }
      const auto start_position = start ? table.position_of(*start) : std::nullopt;
      target = start_position ? walk.find_backward(static_cast<Pos>(*start_position), rap) : std::nullopt;
      if (!target) {
        target = walk.decode(0);
      }
      break;
    }
    case Move::NextIntra:
      target = walk.find_forward(p, [&](int d) { return is_intra(table.type(d)); });
      break;
    case Move::PreviousIntra:
      target = walk.find_backward(p, [&](int d) { return is_intra(table.type(d)); });
      break;
    case Move::NextP:
      target = walk.find_forward(p, [&](int d) { return is_p(table.type(d)); });
      break;
    case Move::PreviousP:
      target = walk.find_backward(p, [&](int d) { return is_p(table.type(d)); });
      break;
    case Move::NextB:
      target = walk.find_forward(p, [&](int d) { return table.type(d) == fb::FrameType::B; });
      break;
    case Move::PreviousB:
      target = walk.find_backward(p, [&](int d) { return table.type(d) == fb::FrameType::B; });
      break;
    case Move::NextTemporalId:
    case Move::PreviousTemporalId: {
      if (!have) {
        return std::nullopt;
      }
      const int tid = table.temporal_id(current);
      const auto same = [&](int d) { return table.temporal_id(d) == tid; };
      target = move == Move::NextTemporalId ? walk.find_forward(p, same) : walk.find_backward(p, same);
      break;
    }
    case Move::NextSameType:
    case Move::PreviousSameType: {
      if (!have) {
        return std::nullopt;
      }
      const fb::FrameType type = table.type(current);
      const auto same = [&](int d) { return table.type(d) == type; };
      target = move == Move::NextSameType ? walk.find_forward(p, same) : walk.find_backward(p, same);
      break;
    }
    case Move::NextDecode:
    case Move::PreviousDecode: {
      const int step = move == Move::NextDecode ? 1 : -1;
      const int d = have || current >= 0 ? current + step : (step > 0 ? 0 : static_cast<int>(table.size()) - 1);
      if (d >= 0 && static_cast<std::size_t>(d) < table.size()) {
        target = d;
      }
      break;
    }
    case Move::ForwardSecond:
    case Move::BackSecond: {
      // SPEC-ASSUMPTION(#1368): ±1 s is by pts: the first frame in the current order, past the current one, whose pts
      // is at least (forward) or at most (back) one second away; the end of the stream when none is.
      const std::int64_t num = table.timebase_num();
      const std::int64_t den = table.timebase_den();
      if (!have || num <= 0 || den <= 0) {
        return std::nullopt;
      }
      const std::int64_t second = std::max<std::int64_t>(1, (den + num / 2) / num);
      const std::int64_t pts = table.pts(current);
      if (move == Move::ForwardSecond) {
        target = walk.find_forward(p, [&](int d) { return table.pts(d) >= pts + second; });
        if (!target) {
          target = walk.decode(walk.size() - 1);
        }
      } else {
        target = walk.find_backward(p, [&](int d) { return table.pts(d) <= pts - second; });
        if (!target) {
          target = walk.decode(0);
        }
      }
      break;
    }
  }
  if (target && *target == current) {
    return std::nullopt;
  }
  return target;
}

}  // namespace ovt::app
