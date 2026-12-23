// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/file_diagnostics.h"

#include <flatbuffers/flatbuffers.h>

#include <QHash>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace ovt::app {

namespace {

constexpr std::string_view kCodeMoofNotExpanded = "CNT-0007";

QString text(const flatbuffers::String* value) {
  return value != nullptr ? QString::fromUtf8(value->data(), static_cast<qsizetype>(value->size())) : QString();
}

DiagSeverity severity_of(fb::Severity severity) {
  switch (severity) {
    case fb::Severity::Info:
      return DiagSeverity::Info;
    case fb::Severity::Warning:
      return DiagSeverity::Warning;
    case fb::Severity::Error:
      return DiagSeverity::Error;
    case fb::Severity::Fatal:
      return DiagSeverity::Fatal;
  }
  return DiagSeverity::Error;
}

DiagnosticEntry entry_of(const fb::Diagnostic& d) {
  DiagnosticEntry entry;
  entry.severity = severity_of(d.severity());
  entry.code = text(d.code());
  entry.message = text(d.message());
  entry.spec_ref = text(d.spec_ref());
  return entry;
}

// A span of the stream or tree level is file-relative: bits from the start of the file.
void locate_in_file(DiagnosticEntry& entry, const fb::BitSpan* span) {
  if (span != nullptr && (span->bit_offset() != 0 || span->bit_length() != 0)) {
    entry.location.kind = DiagnosticLocation::Kind::FileOffset;
    entry.location.file_offset = span->bit_offset() / 8;
  }
}

struct PendingBox {
  const fb::BoxNode* box;
  QString path;
};

// Names the boxes of one sibling list ("trak[1]" when several share a fourcc) and pushes them so that popping gives
// them in file order.
void push_boxes(const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes, const QString& parent_path,
                std::vector<PendingBox>& stack) {
  if (boxes == nullptr) {
    return;
  }
  QHash<QString, qsizetype> total;  // children per fourcc: O(n) however many siblings there are
  for (const fb::BoxNode* box : *boxes) {
    if (box != nullptr) {
      ++total[text(box->fourcc())];
    }
  }
  QHash<QString, qsizetype> seen;
  std::vector<PendingBox> level;
  for (const fb::BoxNode* box : *boxes) {
    if (box == nullptr) {
      continue;
    }
    const QString name = text(box->fourcc());
    const qsizetype ordinal = seen[name]++;
    QString path = parent_path.isEmpty() ? name : parent_path + QLatin1Char('/') + name;
    if (total.value(name) > 1) {
      path += QStringLiteral("[%1]").arg(ordinal);
    }
    level.push_back({box, std::move(path)});
  }
  std::ranges::move(level | std::views::reverse, std::back_inserter(stack));
}

// Depth first, in file order, without recursion (the tree is as deep as the file makes it).
void walk_boxes(const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* roots, std::vector<DiagnosticEntry>& out) {
  std::vector<PendingBox> stack;
  push_boxes(roots, QString(), stack);
  while (!stack.empty()) {
    const PendingBox current = std::move(stack.back());
    stack.pop_back();
    if (current.box->diagnostics() != nullptr) {
      for (const fb::Diagnostic* d : *current.box->diagnostics()) {
        if (d == nullptr || (d->code() != nullptr && d->code()->string_view() == kCodeMoofNotExpanded)) {
          continue;
        }
        DiagnosticEntry entry = entry_of(*d);
        entry.location.kind = DiagnosticLocation::Kind::Box;
        entry.location.box_path = current.path;
        out.push_back(std::move(entry));
      }
    }
    push_boxes(current.box->children(), current.path, stack);
  }
}

}  // namespace

std::vector<DiagnosticEntry> index_diagnostics(const fb::StreamIndex& index, std::size_t limit) {
  std::vector<DiagnosticEntry> out;
  if (index.diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *index.diagnostics()) {
      if (d != nullptr) {
        DiagnosticEntry entry = entry_of(*d);
        locate_in_file(entry, d->span());
        out.push_back(std::move(entry));
      }
    }
  }
  if (index.units() == nullptr) {
    return out;
  }
  for (const fb::Unit* unit : *index.units()) {
    if (unit == nullptr || unit->diagnostics() == nullptr) {
      continue;
    }
    for (const fb::Diagnostic* d : *unit->diagnostics()) {
      if (out.size() >= limit) {
        return out;
      }
      if (d == nullptr) {
        continue;
      }
      DiagnosticEntry entry = entry_of(*d);
      entry.location.kind = DiagnosticLocation::Kind::UnitBits;
      entry.location.unit_index = static_cast<int>(unit->index());
      if (d->span() != nullptr) {
        entry.location.bit_offset = d->span()->bit_offset();
        entry.location.bit_length = d->span()->bit_length();
      }
      out.push_back(std::move(entry));
    }
  }
  return out;
}

std::vector<DiagnosticEntry> container_diagnostics(const std::uint8_t* tree, std::size_t size) {
  std::vector<DiagnosticEntry> out;
  if (tree == nullptr || size == 0) {
    return out;
  }
  flatbuffers::Verifier verifier(tree, size);
  if (!verifier.VerifyBuffer<fb::ContainerTree>(nullptr)) {
    return out;
  }
  const auto* root = flatbuffers::GetRoot<fb::ContainerTree>(tree);
  walk_boxes(root->root(), out);
  if (root->diagnostics() != nullptr) {
    for (const fb::Diagnostic* d : *root->diagnostics()) {
      if (d != nullptr) {
        DiagnosticEntry entry = entry_of(*d);
        locate_in_file(entry, d->span());
        out.push_back(std::move(entry));
      }
    }
  }
  return out;
}

}  // namespace ovt::app
