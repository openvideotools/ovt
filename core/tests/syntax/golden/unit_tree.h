// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Header-parser golden suite (WI-1.572): the step every codec's walk shares once a unit is parsed.

#pragma once

#include <string_view>

#include "ovt/cxx/syntax/syntax_builder.hpp"
#include "syntax_golden.h"

namespace ovt::test::syntax_golden {

/// Finishes the unit's tree under `root_name` ("nal_unit", "open_bitstream_unit"), stores it as an ovt.fb.SyntaxNode
/// FlatBuffer and collects its diagnostics.
void finish_unit(ovt::syntax::SyntaxBuilder& b, ParsedUnit& unit, std::string_view root_name);

}  // namespace ovt::test::syntax_golden
