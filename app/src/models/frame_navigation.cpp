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

// What a "next / previous frame that ..." move looks for.
enum class Match : std::uint8_t { Rap, Intra, P, B, SameTemporalId, SameType };

struct FindSpec {
  Match match;
  bool backward;
};

std::optional<FindSpec> find_spec(Move move) {
  switch (move) {
    case Move::NextRap:
      return FindSpec{Match::Rap, false};
    case Move::PreviousRap:
      return FindSpec{Match::Rap, true};
    case Move::NextIntra:
      return FindSpec{Match::Intra, false};
    case Move::PreviousIntra:
      return FindSpec{Match::Intra, true};
    case Move::NextP:
      return FindSpec{Match::P, false};
    case Move::PreviousP:
      return FindSpec{Match::P, true};
    case Move::NextB:
      return FindSpec{Match::B, false};
    case Move::PreviousB:
      return FindSpec{Match::B, true};
    case Move::NextTemporalId:
      return FindSpec{Match::SameTemporalId, false};
    case Move::PreviousTemporalId:
      return FindSpec{Match::SameTemporalId, true};
    case Move::NextSameType:
      return FindSpec{Match::SameType, false};
    case Move::PreviousSameType:
      return FindSpec{Match::SameType, true};
    default:
      return std::nullopt;
  }
}

bool is_backward(Move move) {
  if (const auto spec = find_spec(move)) {
    return spec->backward;
  }
  return move == Move::Previous || move == Move::Back10 || move == Move::PreviousDecode || move == Move::PreviousGop ||
         move == Move::BackSecond;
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

namespace {

// ±1 and ±10 steps, first and last.
std::optional<int> step_target(const Walker& walk, Pos p, Move move) {
  switch (move) {
    case Move::Next:
      return walk.forward(p, 1);
    case Move::Previous:
      return walk.backward(p, 1);
    case Move::Forward10:
      return walk.forward(p, 10);
    case Move::Back10:
      return walk.backward(p, 10);
    case Move::First:
      return walk.decode(0);
    default:
      return walk.decode(walk.size() - 1);  // Last
  }
}

// The next / previous frame that is a RAP, intra, P, B, or has the current frame's temporal id or type.
std::optional<int> find_target(const FrameTable& table, const Walker& walk, Pos p, int current, FindSpec spec) {
  const bool have = current >= 0 && table.position_of(current).has_value();
  if (!have && (spec.match == Match::SameTemporalId || spec.match == Match::SameType)) {
    return std::nullopt;  // nothing to be the same as
  }
  const int tid = have ? table.temporal_id(current) : 0;
  const fb::FrameType type = have ? table.type(current) : fb::FrameType::Unknown;
  const auto pred = [&](int d) {
    switch (spec.match) {
      case Match::Rap:
        return table.is_rap(d);
      case Match::Intra:
        return is_intra(table.type(d));
      case Match::P:
        return is_p(table.type(d));
      case Match::B:
        return table.type(d) == fb::FrameType::B;
      case Match::SameTemporalId:
        return table.temporal_id(d) == tid;
      case Match::SameType:
        return table.type(d) == type;
    }
    return false;
  };
  return spec.backward ? walk.find_backward(p, pred) : walk.find_forward(p, pred);
}

// SPEC-ASSUMPTION(#1368): one GOP back is the start of the previous GOP: the second RAP at or before the current
// frame, else the first frame.
std::optional<int> gop_back_target(const FrameTable& table, const Walker& walk, Pos p, int current, bool have) {
  const auto rap = [&](int d) { return table.is_rap(d); };
  const std::optional<int> start =
      have && table.is_rap(current) ? std::optional<int>(current) : walk.find_backward(p, rap);
  const auto start_position = start ? table.position_of(*start) : std::nullopt;
  const auto target = start_position ? walk.find_backward(static_cast<Pos>(*start_position), rap) : std::nullopt;
  return target ? target : std::optional<int>(walk.decode(0));
}

// SPEC-ASSUMPTION(#1368): ±1 s is by pts: the first frame in the current order, past the current one, whose pts is at
// least (forward) or at most (back) one second away; the end of the stream when none is.
std::optional<int> second_target(const FrameTable& table, const Walker& walk, Pos p, int current, bool have,
                                 bool back) {
  const std::int64_t num = table.timebase_num();
  const std::int64_t den = table.timebase_den();
  if (!have || num <= 0 || den <= 0) {
    return std::nullopt;
  }
  const std::int64_t second = std::max<std::int64_t>(1, (den + num / 2) / num);
  const std::int64_t pts = table.pts(current);
  if (back) {
    const auto found = walk.find_backward(p, [&](int d) { return table.pts(d) <= pts - second; });
    return found ? found : std::optional<int>(walk.decode(0));
  }
  const auto found = walk.find_forward(p, [&](int d) { return table.pts(d) >= pts + second; });
  return found ? found : std::optional<int>(walk.decode(walk.size() - 1));
}

std::optional<int> decode_step_target(const FrameTable& table, int current, bool back) {
  const int step = back ? -1 : 1;
  const int last = static_cast<int>(table.size()) - 1;
  const int d = current >= 0 ? current + step : (back ? last : 0);
  return d >= 0 && d <= last ? std::optional<int>(d) : std::nullopt;
}

}  // namespace

std::optional<int> navigation_target(const FrameTable& table, const int current, const Move move) {
  const Walker walk(table);
  if (walk.empty()) {
    return std::nullopt;
  }
  const bool backward = is_backward(move);
  const auto position = current >= 0 ? table.position_of(current) : std::nullopt;
  const bool have = position.has_value();
  // Nothing selected: forward moves start before the first frame, backward moves after the last.
  const Pos p = have ? static_cast<Pos>(*position) : (backward ? static_cast<Pos>(table.size()) : -1);

  std::optional<int> target;
  if (const auto spec = find_spec(move)) {
    target = find_target(table, walk, p, current, *spec);
  } else if (move == Move::NextGop) {
    target = find_target(table, walk, p, current, FindSpec{Match::Rap, false});
  } else if (move == Move::PreviousGop) {
    target = gop_back_target(table, walk, p, current, have);
  } else if (move == Move::NextDecode || move == Move::PreviousDecode) {
    target = decode_step_target(table, current, move == Move::PreviousDecode);
  } else if (move == Move::ForwardSecond || move == Move::BackSecond) {
    target = second_target(table, walk, p, current, have, move == Move::BackSecond);
  } else {
    target = step_target(walk, p, move);
  }
  if (target && *target == current) {
    return std::nullopt;
  }
  return target;
}

}  // namespace ovt::app
