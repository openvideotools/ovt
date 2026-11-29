// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt syntax --filter` (WI-1.504): a recursive-descent parser over the grammar of syntax_filter.h and the
// evaluator over ovt.fb.SyntaxNode trees.

#include "syntax_filter.h"

#include <fmt/format.h>

#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ovt_model_generated.h"

namespace ovt::cli {

namespace {

constexpr int kMaxNesting = 64;

bool ident_start(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}
bool ident_char(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view{} : std::string_view(s->data(), s->size());
}

// The numeric value of a node, as a signed 128-bit-safe pair; nullopt for kinds without one.
struct Number {
  bool negative = false;
  std::uint64_t magnitude = 0;
};

std::optional<Number> number_of(const fb::SyntaxNode& n) {
  switch (n.kind()) {
    case fb::SyntaxValueKind::UInt:
    case fb::SyntaxValueKind::Enum:
      return Number{false, n.uvalue()};
    case fb::SyntaxValueKind::Bool:
      return Number{false, n.bvalue() ? 1U : 0U};
    case fb::SyntaxValueKind::Int:
    case fb::SyntaxValueKind::Fixed: {
      const std::int64_t v = n.ivalue();
      return v < 0 ? Number{true, 0 - static_cast<std::uint64_t>(v)} : Number{false, static_cast<std::uint64_t>(v)};
    }
    default:
      return std::nullopt;
  }
}

// -1, 0 or 1 for a <=> b.
int compare(Number a, std::int64_t b) {
  const Number nb =
      b < 0 ? Number{true, 0 - static_cast<std::uint64_t>(b)} : Number{false, static_cast<std::uint64_t>(b)};
  if (a.magnitude == 0 && nb.magnitude == 0) {
    return 0;
  }
  if (a.negative != nb.negative) {
    return a.negative ? -1 : 1;
  }
  const int mag = a.magnitude < nb.magnitude ? -1 : (a.magnitude > nb.magnitude ? 1 : 0);
  return a.negative ? -mag : mag;
}

bool apply(SyntaxFilter::Op op, int cmp) {
  switch (op) {
    case SyntaxFilter::Op::Eq:
      return cmp == 0;
    case SyntaxFilter::Op::Ne:
      return cmp != 0;
    case SyntaxFilter::Op::Lt:
      return cmp < 0;
    case SyntaxFilter::Op::Le:
      return cmp <= 0;
    case SyntaxFilter::Op::Gt:
      return cmp > 0;
    case SyntaxFilter::Op::Ge:
      return cmp >= 0;
    case SyntaxFilter::Op::Truthy:
      return cmp != 0;
  }
  return false;
}

bool test_node(const fb::SyntaxNode& n, const SyntaxFilter::Node& c) {
  if (c.op == SyntaxFilter::Op::Truthy) {
    const auto v = number_of(n);
    return v ? v->magnitude != 0 : n.kind() != fb::SyntaxValueKind::None;
  }
  if (c.literal.is_text) {  // the parser allows only == and != here
    const std::string_view value = n.enum_name() != nullptr ? sv(n.enum_name()) : sv(n.svalue());
    return (value == c.literal.text) == (c.op == SyntaxFilter::Op::Eq);
  }
  const auto v = number_of(n);
  return v && apply(c.op, compare(*v, c.literal.number));
}

// Depth-first search for a node that satisfies the comparison.
// NOLINTNEXTLINE(misc-no-recursion): tree depth is bounded by the FlatBuffers verifier of the producer
bool any_node(const fb::SyntaxNode& n, const SyntaxFilter::Node& c) {
  if (sv(n.name()) == c.name && (c.index < 0 || n.array_index() == c.index) && test_node(n, c)) {
    return true;
  }
  if (n.children() != nullptr) {
    for (const fb::SyntaxNode* child : *n.children()) {
      if (any_node(*child, c)) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

class FilterParser {
 public:
  FilterParser(std::string_view text, SyntaxFilter& out) : text_(text), out_(out) {}

  bool run(std::string& error) {
    const int root = expr(0);
    skip_space();
    if (root >= 0 && pos_ != text_.size()) {
      fail(fmt::format("unexpected '{}' at column {}", text_.substr(pos_, 1), pos_ + 1));
    }
    if (!error_.empty()) {
      error = error_;
      return false;
    }
    out_.root_ = root;
    return true;
  }

 private:
  using Node = SyntaxFilter::Node;
  using Kind = SyntaxFilter::Kind;
  using Op = SyntaxFilter::Op;

  void fail(std::string message) {
    if (error_.empty()) {
      error_ = std::move(message);
    }
  }

  void skip_space() {
    while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])) != 0) {
      ++pos_;
    }
  }

  bool accept(std::string_view token) {
    skip_space();
    if (text_.substr(pos_, token.size()) == token) {
      pos_ += token.size();
      return true;
    }
    return false;
  }

  int add(Node n) {
    out_.nodes_.push_back(std::move(n));
    return static_cast<int>(out_.nodes_.size()) - 1;
  }

  // NOLINTNEXTLINE(misc-no-recursion): nesting is limited to kMaxNesting
  int expr(int depth) {
    int lhs = conj(depth);
    while (lhs >= 0 && accept("||")) {
      const int rhs = conj(depth);
      if (rhs < 0) {
        return -1;
      }
      lhs = add(Node{Kind::Or, lhs, rhs, {}, -1, Op::Truthy, {}});
    }
    return lhs;
  }

  // NOLINTNEXTLINE(misc-no-recursion): nesting is limited to kMaxNesting
  int conj(int depth) {
    int lhs = unary(depth);
    while (lhs >= 0 && accept("&&")) {
      const int rhs = unary(depth);
      if (rhs < 0) {
        return -1;
      }
      lhs = add(Node{Kind::And, lhs, rhs, {}, -1, Op::Truthy, {}});
    }
    return lhs;
  }

  // NOLINTNEXTLINE(misc-no-recursion): nesting is limited to kMaxNesting
  int unary(int depth) {
    if (depth > kMaxNesting) {
      fail("expression nested too deeply");
      return -1;
    }
    skip_space();
    if (pos_ < text_.size() && text_[pos_] == '!' && text_.substr(pos_, 2) != "!=") {
      ++pos_;
      const int operand = unary(depth + 1);
      return operand < 0 ? -1 : add(Node{Kind::Not, operand, -1, {}, -1, Op::Truthy, {}});
    }
    if (accept("(")) {
      const int inner = expr(depth + 1);
      if (inner >= 0 && !accept(")")) {
        fail(fmt::format("missing ')' at column {}", pos_ + 1));
        return -1;
      }
      return inner;
    }
    return comparison();
  }

  std::optional<std::string> identifier() {
    skip_space();
    if (pos_ >= text_.size() || !ident_start(text_[pos_])) {
      return std::nullopt;
    }
    const std::size_t start = pos_;
    while (pos_ < text_.size() && ident_char(text_[pos_])) {
      ++pos_;
    }
    return std::string(text_.substr(start, pos_ - start));
  }

  std::optional<std::int64_t> integer() {
    skip_space();
    const std::size_t start = pos_;
    bool negative = false;
    if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) {
      negative = text_[pos_] == '-';
      ++pos_;
    }
    int base = 10;
    if (text_.substr(pos_, 2) == "0x" || text_.substr(pos_, 2) == "0X") {
      base = 16;
      pos_ += 2;
    }
    std::uint64_t magnitude = 0;
    const char* first = text_.data() + pos_;
    const char* last = text_.data() + text_.size();
    const auto [ptr, ec] = std::from_chars(first, last, magnitude, base);
    if (ec != std::errc{} || ptr == first) {
      pos_ = start;
      return std::nullopt;
    }
    pos_ += static_cast<std::size_t>(ptr - first);
    const auto limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (magnitude > limit + (negative ? 1U : 0U)) {
      fail(fmt::format("number out of range at column {}", start + 1));
      return std::nullopt;
    }
    if (negative) {
      return magnitude == limit + 1 ? std::numeric_limits<std::int64_t>::min() : -static_cast<std::int64_t>(magnitude);
    }
    return static_cast<std::int64_t>(magnitude);
  }

  std::optional<Op> op() {
    for (const auto& [token, value] : {std::pair{"==", Op::Eq}, std::pair{"!=", Op::Ne}, std::pair{"<=", Op::Le},
                                       std::pair{">=", Op::Ge}, std::pair{"<", Op::Lt}, std::pair{">", Op::Gt}}) {
      if (accept(token)) {
        return value;
      }
    }
    return std::nullopt;
  }

  std::optional<SyntaxFilter::Literal> literal() {
    skip_space();
    if (pos_ < text_.size() && (text_[pos_] == '"' || text_[pos_] == '\'')) {
      const char quote = text_[pos_];
      const std::size_t end = text_.find(quote, pos_ + 1);
      if (end == std::string_view::npos) {
        fail(fmt::format("unterminated string at column {}", pos_ + 1));
        return std::nullopt;
      }
      SyntaxFilter::Literal l{true, 0, std::string(text_.substr(pos_ + 1, end - pos_ - 1))};
      pos_ = end + 1;
      return l;
    }
    if (const auto n = integer()) {
      return SyntaxFilter::Literal{false, *n, {}};
    }
    if (!error_.empty()) {
      return std::nullopt;
    }
    if (const auto id = identifier()) {
      if (*id == "true" || *id == "false") {
        return SyntaxFilter::Literal{false, *id == "true" ? 1 : 0, {}};
      }
      return SyntaxFilter::Literal{true, 0, *id};
    }
    fail(fmt::format("expected a value at column {}", pos_ + 1));
    return std::nullopt;
  }

  int comparison() {
    const std::size_t at = pos_;
    auto name = identifier();
    if (!name) {
      fail(fmt::format("expected a syntax element name at column {}", (pos_ < text_.size() ? pos_ : at) + 1));
      return -1;
    }
    Node n{Kind::Compare, -1, -1, std::move(*name), -1, Op::Truthy, {}};
    if (accept("[")) {
      const auto idx = integer();
      if (!idx || *idx < 0 || *idx > std::numeric_limits<int>::max() || !accept("]")) {
        fail(fmt::format("bad array index at column {}", pos_ + 1));
        return -1;
      }
      n.index = static_cast<int>(*idx);
    }
    if (const auto o = op()) {
      n.op = *o;
      skip_space();
      const std::size_t lit_at = pos_;
      auto lit = literal();
      if (!lit) {
        return -1;
      }
      // §12.2.3.2: a text literal compares only with == and !=.
      if (lit->is_text && n.op != Op::Eq && n.op != Op::Ne) {
        fail(fmt::format("ordering operator with a text value at column {}", lit_at + 1));
        return -1;
      }
      n.literal = std::move(*lit);
    }
    return add(std::move(n));
  }

  std::string_view text_;
  SyntaxFilter& out_;
  std::size_t pos_ = 0;
  std::string error_;
};

std::optional<SyntaxFilter> SyntaxFilter::parse(std::string_view expr, std::string& error) {
  SyntaxFilter f;
  if (!FilterParser(expr, f).run(error)) {
    return std::nullopt;
  }
  return f;
}

bool SyntaxFilter::matches(const fb::SyntaxNode* root) const {
  return root_ >= 0 && eval(root_, root);
}

// NOLINTNEXTLINE(misc-no-recursion): the parser limits nesting
bool SyntaxFilter::eval(int node, const fb::SyntaxNode* root) const {
  const Node& n = nodes_.at(static_cast<std::size_t>(node));
  switch (n.kind) {
    case Kind::Or:
      return eval(n.lhs, root) || eval(n.rhs, root);
    case Kind::And:
      return eval(n.lhs, root) && eval(n.rhs, root);
    case Kind::Not:
      return !eval(n.lhs, root);
    case Kind::Compare:
      return root != nullptr && any_node(*root, n);
  }
  return false;
}

}  // namespace ovt::cli
