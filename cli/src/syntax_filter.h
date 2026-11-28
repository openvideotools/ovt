// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The `ovt syntax --filter` expression (chapter 12 §12.2.3, chapter 04 FR-SYN-015; WI-1.504 step 1).
//
// SPEC-ASSUMPTION(#826): chapter 07 has no grammar for the expression, so this file defines it:
//   expr    := and ('||' and)*
//   and     := unary ('&&' unary)*
//   unary   := '!' unary | '(' expr ')' | compare
//   compare := name [op literal]          op ∈ == != < <= > >=
//   name    := identifier ['[' integer ']']
//   literal := integer (decimal or 0x hex, optional '-') | true | false | identifier | "string" | 'string'
// A comparison holds when ANY node of the unit's SyntaxNode tree with that name (and, with [i], that array_index)
// satisfies it. Integers compare with the node's numeric value (UInt, Int, Bool, Enum, Fixed); an identifier or
// string literal compares with ==/!= against enum_name, else svalue. A bare name holds when such a node exists
// and its value is non-zero. A name that is absent makes the comparison false (and its negation true).

#ifndef OVT_CLI_SYNTAX_FILTER_H
#define OVT_CLI_SYNTAX_FILTER_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ovt::fb {
struct SyntaxNode;
}  // namespace ovt::fb

namespace ovt::cli {

class SyntaxFilter {
 public:
  // Parses `expr`; on failure returns nullopt and sets `error` to a one-line reason.
  [[nodiscard]] static std::optional<SyntaxFilter> parse(std::string_view expr, std::string& error);

  // Evaluates the expression on one unit's tree; `root` may be null (a unit without a tree).
  [[nodiscard]] bool matches(const fb::SyntaxNode* root) const;

  enum class Op : std::uint8_t { Eq, Ne, Lt, Le, Gt, Ge, Truthy };
  enum class Kind : std::uint8_t { Or, And, Not, Compare };

  struct Literal {
    bool is_text = false;
    std::int64_t number = 0;
    std::string text;
  };

  struct Node {
    Kind kind = Kind::Compare;
    int lhs = -1;  // Or/And/Not operands: indices into nodes_
    int rhs = -1;
    std::string name;
    int index = -1;  // name[i]; -1 = any element
    Op op = Op::Truthy;
    Literal literal;
  };

 private:
  [[nodiscard]] bool eval(int node, const fb::SyntaxNode* root) const;

  std::vector<Node> nodes_;
  int root_ = -1;

  friend class FilterParser;
};

}  // namespace ovt::cli

#endif  // OVT_CLI_SYNTAX_FILTER_H
