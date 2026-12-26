// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Diagnostics of an opened file as DiagnosticsModel entries (chapter 11 §11.3.16, WI-1.453b): the
// StreamIndex (stream-level and per-unit) and the ContainerTree (per-box and tree-level).
//
// Box paths (§8.1 ContainerTree::find form) are the fourcc of each ancestor joined with "/", with "[n]" (index among
// the parent's children of the same fourcc) only when the parent has more than one; CNT-0007 (a moof not yet expanded)
// is a lazy-load marker and is not published.

#ifndef OVT_APP_MODELS_FILE_DIAGNOSTICS_H
#define OVT_APP_MODELS_FILE_DIAGNOSTICS_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "models/diagnostics_model.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::app {

// Rows of StreamIndex.diagnostics (a file offset when a span is present) and of every Unit.diagnostics (UnitBits),
// at most `limit` of them (the model keeps no more than its capacity).
[[nodiscard]] std::vector<DiagnosticEntry> index_diagnostics(const fb::StreamIndex& index,
                                                             std::size_t limit = DiagnosticsModel::kCapacity);

// Rows of every BoxNode.diagnostics (Box) and of ContainerTree.diagnostics (FileOffset). `tree` is a verified
// ContainerTree buffer; empty or unverifiable bytes give no rows.
[[nodiscard]] std::vector<DiagnosticEntry> container_diagnostics(const std::uint8_t* tree, std::size_t size);

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_FILE_DIAGNOSTICS_H
