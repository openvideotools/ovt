// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "command_builder.h"

#include <QClipboard>
#include <QGuiApplication>

#include <array>
#include <string_view>

#include "models/selection_model.h"
#include "overlay_modes.h"
#include "project.h"

namespace ovt::app {

namespace {

using ovt::render::HeatmapSource;
using ovt::render::LabelContent;
using ovt::render::OverlayLayer;

// The CellGrid vector names of §12.2.8 in the order the spec lists them; a bit per name.
constexpr std::array<std::string_view, 20> kFieldNames = {
    "block_id", "partition_id", "pred",    "qp",           "intra_mode_y", "intra_mode_c", "mv0_x",
    "mv0_y",    "mv1_x",        "mv1_y",   "ref0",         "ref1",         "tx_log2_w",    "tx_log2_h",
    "tx_type",  "cbf",          "bits_x8", "deblock_bs_v", "deblock_bs_h", "filter_idx"};

constexpr std::uint32_t field(std::string_view name) {
  for (std::size_t i = 0; i < kFieldNames.size(); ++i) {
    if (kFieldNames.at(i) == name) {
      return 1U << i;
    }
  }
  return 0;
}

constexpr std::uint32_t kMv = field("mv0_x") | field("mv0_y") | field("mv1_x") | field("mv1_y");
constexpr std::uint32_t kRef = field("ref0") | field("ref1");
constexpr std::uint32_t kIntra = field("intra_mode_y") | field("intra_mode_c");
constexpr std::uint32_t kTx = field("tx_log2_w") | field("tx_log2_h");

constexpr bool has(std::uint32_t layers, OverlayLayer l) {
  return (layers & static_cast<std::uint32_t>(l)) != 0;
}

std::uint32_t heatmap_fields(HeatmapSource s) {
  switch (s) {
    case HeatmapSource::QP:
      return field("qp");
    case HeatmapSource::BitsX8:
      return field("bits_x8");
    case HeatmapSource::MvMagnitude:
      return kMv;
    case HeatmapSource::TxSize:
      return kTx;
    case HeatmapSource::FilterIdx:
      return field("filter_idx");
    case HeatmapSource::RefIdx:
      return kRef;
    case HeatmapSource::IntraMode:
      return kIntra;
    case HeatmapSource::None:
    case HeatmapSource::MetricMap:
    case HeatmapSource::Custom:
      break;
  }
  return 0;
}

std::uint32_t label_fields(LabelContent c) {
  switch (c) {
    case LabelContent::QP:
      return field("qp");
    case LabelContent::Bits:
      return field("bits_x8");
    case LabelContent::MvValues:
      return kMv;
    case LabelContent::IntraMode:
      return kIntra;
    case LabelContent::TxType:
      return field("tx_type");
    case LabelContent::RefIdx:
      return kRef;
    case LabelContent::PredMode:
      return field("pred");
    case LabelContent::None:
    case LabelContent::BlockSize:
    case LabelContent::BlockId:
      break;
  }
  return 0;
}

}  // namespace

QString quote_posix(const QString& text) {
  QString escaped = text;
  escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
  return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QStringList analysis_fields(std::uint32_t layers, HeatmapSource heatmap, LabelContent label) {
  std::uint32_t bits = 0;
  if (has(layers, OverlayLayer::Heatmap)) {
    bits |= heatmap_fields(heatmap);
  }
  if (has(layers, OverlayLayer::Labels)) {
    bits |= label_fields(label);
  }
  if (has(layers, OverlayLayer::PredFill)) {
    bits |= field("pred");
  }
  if (has(layers, OverlayLayer::GridTU)) {
    bits |= kTx;
  }
  if (has(layers, OverlayLayer::MvL0) || has(layers, OverlayLayer::MvBi)) {
    bits |= field("mv0_x") | field("mv0_y");
  }
  if (has(layers, OverlayLayer::MvL1) || has(layers, OverlayLayer::MvBi)) {
    bits |= field("mv1_x") | field("mv1_y");
  }
  if (has(layers, OverlayLayer::DeblockEdges)) {
    bits |= field("deblock_bs_v") | field("deblock_bs_h");
  }
  if (has(layers, OverlayLayer::IntraDirs)) {
    bits |= kIntra;
  }
  if (has(layers, OverlayLayer::RefIdxFill)) {
    bits |= kRef;
  }
  QStringList out;
  for (std::size_t i = 0; i < kFieldNames.size(); ++i) {
    if ((bits & (1U << i)) != 0) {
      out.push_back(QString::fromLatin1(kFieldNames.at(i).data(), static_cast<qsizetype>(kFieldNames.at(i).size())));
    }
  }
  return out;
}

QStringList command_argv(const CommandSpec& spec) {
  if (spec.path.isEmpty()) {
    return {};
  }
  QStringList argv;
  argv << QStringLiteral("ovt");
  switch (spec.kind) {
    case CommandKind::Probe:
      argv << QStringLiteral("probe") << spec.path << QStringLiteral("-t") << QString::number(spec.track);
      if (spec.box_offset) {
        argv << QStringLiteral("--offset") << QString::number(*spec.box_offset);
      }
      break;
    case CommandKind::Syntax:
      if (spec.unit < 0) {
        return {};
      }
      argv << QStringLiteral("syntax") << spec.path << QStringLiteral("-t") << QString::number(spec.track)
           << QStringLiteral("--unit") << QString::number(spec.unit);
      break;
    case CommandKind::Frames:
    case CommandKind::Analyze:
      if (spec.frame < 0) {
        return {};
      }
      argv << (spec.kind == CommandKind::Frames ? QStringLiteral("frames") : QStringLiteral("analyze")) << spec.path
           << QStringLiteral("-t") << QString::number(spec.track);
      argv << (spec.kind == CommandKind::Frames ? QStringLiteral("--frames") : QStringLiteral("--frame"))
           << QString::number(spec.frame);
      if (spec.decode_order) {
        argv << QStringLiteral("--order") << QStringLiteral("decode");
      }
      if (spec.kind == CommandKind::Analyze && !spec.fields.isEmpty()) {
        argv << QStringLiteral("--fields") << spec.fields.join(QLatin1Char(','));
      }
      break;
  }
  argv << QStringLiteral("--format") << QStringLiteral("json");
  return argv;
}

QString build_command(const CommandSpec& spec) {
  QStringList argv = command_argv(spec);
  if (argv.size() < 3) {
    return {};
  }
  argv[2] = quote_posix(argv.at(2));
  return argv.join(QLatin1Char(' '));
}

CommandBuilder::CommandBuilder(QObject* parent) : QObject(parent) {}

void CommandBuilder::bind(QObject* project, QObject* selection, QObject* overlayModes) {
  project_ = qobject_cast<Project*>(project);
  selection_ = qobject_cast<SelectionModel*>(selection);
  overlay_ = qobject_cast<OverlayModes*>(overlayModes);
  if (project_ != nullptr) {
    connect(project_, &Project::filesChanged, this, &CommandBuilder::availableChanged);
  }
  if (selection_ != nullptr) {
    connect(selection_, &SelectionModel::changed, this, &CommandBuilder::availableChanged);
    connect(selection_, &SelectionModel::changed, this, &CommandBuilder::note_selection);
  }
  Q_EMIT availableChanged();
}

// The selection's file, else the project's active one (the app's file-open chain does not set the selection's source).
const ProjectFile* CommandBuilder::active_file() const {
  if (project_ == nullptr || selection_ == nullptr) {
    return nullptr;
  }
  const QString id = selection_->file_id().isEmpty() ? project_->activeFile() : selection_->file_id();
  return project_->file(id);
}

void CommandBuilder::note_selection(int mask) {
  constexpr int kFrameOrUnit =
      static_cast<int>(SelectionModel::ChangeFrame) | static_cast<int>(SelectionModel::ChangeUnit);
  if ((mask & kFrameOrUnit) != 0) {
    const ProjectFile* file = active_file();
    selected_file_ = file != nullptr ? file->id : QString();
  }
}

const ProjectFile* CommandBuilder::command_file(QString* why) const {
  const ProjectFile* file = active_file();
  if (file == nullptr) {
    *why = tr("There is no open file to build a command for.");
    return nullptr;
  }
  if (file->path.startsWith(QStringLiteral("content://")) || file->raw_format) {
    *why = tr("This file has no equivalent ovt command line (a content:// document or a raw YUV file).");
    return nullptr;
  }
  return file;
}

bool CommandBuilder::available() const {
  QString why;
  return command_file(&why) != nullptr;
}

void CommandBuilder::clearError() {
  if (!last_error_.isEmpty()) {
    last_error_.clear();
    Q_EMIT errorChanged();
  }
}

void CommandBuilder::fail(const QString& why) {
  last_error_ = why;
  Q_EMIT errorChanged();
}

QString CommandBuilder::commandFor(const QString& kind, const QVariantMap& extra) {
  clearError();
  QString why;
  const ProjectFile* file = command_file(&why);
  if (file == nullptr) {
    fail(why);
    return {};
  }
  const bool needs_selection = kind == QLatin1String("frames") || kind == QLatin1String("analyze") ||
                               (kind == QLatin1String("syntax") && !extra.contains(QStringLiteral("unit")));
  if (needs_selection && selected_file_ != file->id) {
    fail(tr("The selected frame or unit belongs to another file; select one in this file first."));
    return {};
  }
  CommandSpec spec;
  spec.path = file->path;
  spec.track = selection_->file_id().isEmpty() ? file->track_index : selection_->track_index();
  if (kind == QLatin1String("probe")) {
    spec.kind = CommandKind::Probe;
    if (extra.contains(QStringLiteral("offset"))) {
      spec.box_offset = extra.value(QStringLiteral("offset")).toULongLong();
    }
  } else if (kind == QLatin1String("syntax")) {
    spec.kind = CommandKind::Syntax;
    spec.unit =
        extra.contains(QStringLiteral("unit")) ? extra.value(QStringLiteral("unit")).toInt() : selection_->unit_index();
  } else if (kind == QLatin1String("frames") || kind == QLatin1String("analyze")) {
    spec.kind = kind == QLatin1String("frames") ? CommandKind::Frames : CommandKind::Analyze;
    spec.decode_order = !selection_->display_order();
    spec.frame = spec.decode_order ? selection_->frame_decode_index() : selection_->frame_display_index();
    if (spec.kind == CommandKind::Analyze && overlay_ != nullptr) {
      const ovt::render::OverlayConfig config = overlay_->config();
      spec.fields = analysis_fields(config.layers, config.heatmap, config.label);
    }
  } else {
    fail(tr("Unknown command kind."));
    return {};
  }
  const QString line = build_command(spec);
  if (line.isEmpty()) {
    fail(tr("Nothing is selected to build a command for."));
  }
  return line;
}

bool CommandBuilder::copyCommand(const QString& panel, const QString& kind, const QVariantMap& extra) {
  const QString line = commandFor(kind, extra);
  QClipboard* clipboard = QGuiApplication::clipboard();
  if (line.isEmpty() || clipboard == nullptr) {
    return false;
  }
  clipboard->setText(line);
  last_command_ = line;
  last_panel_ = panel;
  Q_EMIT copied(panel, line);
  return true;
}

}  // namespace ovt::app
