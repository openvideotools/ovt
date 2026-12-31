// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Copy as command" (chapter 12 §12.5 item 1, WI-2.522): a context-menu item of the container, syntax, unit, frames
// and analysis panels puts the equivalent `ovt` command line on the clipboard (POSIX quoting; PowerShell is not
// targeted). `build_command()` is the single builder from panel state to argv; the CommandBuilder singleton reads the
// state from Project, Selection and OverlayModes and copies the line.
//
// Rules (§12.6 WI-2.522, accepted #2100): the input path is always single-quoted; `-t <track>` and `--format json` are always
// written (the §12.1.2 default is `text` in a terminal, and the panels show the structured record); every other option
// is left out when it has its default (display order, no `--fields` when the overlay mode needs no grid vector, no
// `--offset` when no box is selected).

#ifndef OVT_APP_COMMAND_BUILDER_H
#define OVT_APP_COMMAND_BUILDER_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <cstdint>
#include <optional>

#include "ovt/render/overlay_set.h"

namespace ovt::app {

class Project;
class SelectionModel;
class OverlayModes;

enum class CommandKind : std::uint8_t { Probe, Syntax, Frames, Analyze };

struct CommandSpec {
  CommandKind kind = CommandKind::Analyze;
  QString path;
  int track = 0;
  bool decode_order = false;                // Frames, Analyze: `frame` is a decode index (`--order decode`)
  int frame = -1;                           // Frames, Analyze: required
  int unit = -1;                            // Syntax: required
  std::optional<std::uint64_t> box_offset;  // Probe: `--offset`
  QStringList fields;                       // Analyze: `--fields`, in the §12.2.8 order; empty = all
};

// `'text'` with every `'` written as `'\''`.
[[nodiscard]] QString quote_posix(const QString& text);

// The argv words of the command ("ovt" first, the path unquoted), empty when `spec` lacks what its kind needs.
[[nodiscard]] QStringList command_argv(const CommandSpec& spec);

// The command as one shell line (the path quoted, other words as they are: none of them needs quoting).
[[nodiscard]] QString build_command(const CommandSpec& spec);

// The CellGrid vectors (§12.2.8 `--fields`, canonical order) behind an overlay configuration: the heatmap source, the
// label content and the layers that draw a grid vector. Empty when nothing needs one (the command then writes all).
[[nodiscard]] QStringList analysis_fields(std::uint32_t layers, ovt::render::HeatmapSource heatmap,
                                          ovt::render::LabelContent label);

class CommandBuilder : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(QString lastCommand READ last_command NOTIFY copied)
  Q_PROPERTY(QString lastPanel READ last_panel NOTIFY copied)
  // Why the last copy put nothing on the clipboard ("" after a copy that worked).
  Q_PROPERTY(QString lastError READ last_error NOTIFY errorChanged)
  // Whether the active file has an equivalent `ovt` command line at all: false without an open file, for a raw YUV
  // file and for a content:// document (every file on Android), so the menu items are hidden there.
  Q_PROPERTY(bool available READ available NOTIFY availableChanged)

 public:
  explicit CommandBuilder(QObject* parent = nullptr);

  // Main.qml and AndroidShell.qml, next to OverlayModes.bind. Any argument may be null.
  Q_INVOKABLE void bind(QObject* project, QObject* selection, QObject* overlayModes);

  // The command line for `kind` ("probe", "syntax", "frames", "analyze") from the current selection; `extra` may carry
  // "unit" (syntax) or "offset" (probe, the box). Empty (and lastError set) when there is none.
  [[nodiscard]] Q_INVOKABLE QString commandFor(const QString& kind, const QVariantMap& extra = {});
  // commandFor() on the clipboard; false when there is nothing to copy.
  Q_INVOKABLE bool copyCommand(const QString& panel, const QString& kind, const QVariantMap& extra = {});
  Q_INVOKABLE void clearError();

  [[nodiscard]] QString last_command() const { return last_command_; }
  [[nodiscard]] QString last_panel() const { return last_panel_; }
  [[nodiscard]] QString last_error() const { return last_error_; }
  [[nodiscard]] bool available() const;

 Q_SIGNALS:
  void copied(const QString& panel, const QString& command);
  void errorChanged();
  void availableChanged();

 private:
  void fail(const QString& why);
  void note_selection(int mask);
  // The active file, or null with `why` set to the reason there is no command for it.
  [[nodiscard]] const struct ProjectFile* command_file(QString* why) const;
  [[nodiscard]] const struct ProjectFile* active_file() const;

  QPointer<Project> project_;
  QPointer<SelectionModel> selection_;
  QPointer<OverlayModes> overlay_;
  // The file that was active when the frame or unit selection last changed: the selection holds no file of its own in
  // the app yet (issue #2105), so a command for another active file would carry this file's frame.
  QString selected_file_;
  QString last_command_;
  QString last_panel_;
  QString last_error_;
};

}  // namespace ovt::app

#endif  // OVT_APP_COMMAND_BUILDER_H
