// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Copy as command" (chapter 12 §12.5 item 1, WI-2.522): the builder from panel state to an `ovt` command line, the
// POSIX quoting, the overlay-mode to `--fields` mapping, and the check that every command it builds parses with the
// CLI11 tree of the CLI front-end (`ovt_cli_lib`, nothing runs). The panels' menu items are
// app/tests/qml/tst_copy_as_command.qml.
//
// §12.6 WI-2.522 (accepted #2100): `-t` and `--format json` are always written, the other options only off their
// defaults.

#include <catch2/catch_test_macros.hpp>

#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QVariantMap>

#include <cstdint>
#include <string>
#include <vector>

#include "command_builder.h"
#include "models/selection_model.h"
#include "overlay_modes.h"
#include "project.h"
#include "qt_test_app.h"

#ifdef OVT_TEST_HAVE_CLI_LIB
#include <CLI/CLI.hpp>

#include "app.h"
#endif

namespace {

using namespace ovt::app;  // NOLINT(google-build-using-namespace): test file
using ovt::render::HeatmapSource;
using ovt::render::LabelContent;
using ovt::render::OverlayLayer;

constexpr std::uint32_t bit(OverlayLayer l) {
  return static_cast<std::uint32_t>(l);
}

CommandSpec analyze_spec() {
  CommandSpec spec;
  spec.kind = CommandKind::Analyze;
  spec.path = QStringLiteral("/data/clip.mp4");
  spec.frame = 10;
  spec.fields = {QStringLiteral("qp")};
  return spec;
}

#ifdef OVT_TEST_HAVE_CLI_LIB
// True when the CLI11 tree accepts `argv` (without "ovt") as the `sub` subcommand with nothing left over.
bool cli_accepts(const QStringList& argv, const char* sub) {
  ovt::cli::Cli cli;
  std::vector<std::string> args;
  for (int i = 1; i < argv.size(); ++i) {
    args.push_back(argv.at(i).toStdString());
  }
  const std::vector<std::string> reversed(args.rbegin(), args.rend());
  std::vector<std::string> copy = reversed;
  try {
    cli.app().parse(copy);
  } catch (const CLI::ParseError&) {
    return false;
  }
  return cli.app().got_subcommand(sub) && cli.app().remaining(true).empty();
}
#endif

}  // namespace

TEST_CASE("Copy as command AT1: QP overlay on frame 10", "[fast][gui][command_builder]") {
  CHECK(build_command(analyze_spec()).toStdString() ==
        "ovt analyze '/data/clip.mp4' -t 0 --frame 10 --fields qp --format json");
}

TEST_CASE("POSIX quoting keeps a path with spaces and quotes one word", "[fast][gui][command_builder]") {
  CHECK(quote_posix(QStringLiteral("/a b/c.mp4")).toStdString() == "'/a b/c.mp4'");
  CHECK(quote_posix(QStringLiteral("it's.mp4")).toStdString() == "'it'\\''s.mp4'");
  CHECK(quote_posix(QStringLiteral("$(rm -rf ~)")).toStdString() == "'$(rm -rf ~)'");
  CommandSpec spec = analyze_spec();
  spec.path = QStringLiteral("/my clips/it's.mp4");
  CHECK(build_command(spec).toStdString().starts_with("ovt analyze '/my clips/it'\\''s.mp4' -t 0 "));
}

TEST_CASE("Options at their defaults are left out", "[fast][gui][command_builder]") {
  CommandSpec spec = analyze_spec();
  spec.fields.clear();
  CHECK(build_command(spec).toStdString() == "ovt analyze '/data/clip.mp4' -t 0 --frame 10 --format json");
  spec.decode_order = true;
  spec.track = 2;
  CHECK(build_command(spec).toStdString() ==
        "ovt analyze '/data/clip.mp4' -t 2 --frame 10 --order decode --format json");
}

TEST_CASE("Each kind writes its own selector", "[fast][gui][command_builder]") {
  CommandSpec spec;
  spec.path = QStringLiteral("/data/clip.mp4");
  spec.kind = CommandKind::Frames;
  spec.frame = 3;
  CHECK(build_command(spec).toStdString() == "ovt frames '/data/clip.mp4' -t 0 --frames 3 --format json");
  spec.kind = CommandKind::Syntax;
  spec.unit = 5;
  CHECK(build_command(spec).toStdString() == "ovt syntax '/data/clip.mp4' -t 0 --unit 5 --format json");
  spec.kind = CommandKind::Probe;
  CHECK(build_command(spec).toStdString() == "ovt probe '/data/clip.mp4' -t 0 --format json");
  spec.box_offset = 1234;
  CHECK(build_command(spec).toStdString() == "ovt probe '/data/clip.mp4' -t 0 --offset 1234 --format json");
}

TEST_CASE("A command without what its kind needs is empty", "[fast][gui][command_builder]") {
  CommandSpec spec = analyze_spec();
  spec.frame = -1;
  CHECK(build_command(spec).isEmpty());
  spec.kind = CommandKind::Frames;
  CHECK(build_command(spec).isEmpty());
  spec.kind = CommandKind::Syntax;
  CHECK(build_command(spec).isEmpty());
  spec = analyze_spec();
  spec.path.clear();
  CHECK(build_command(spec).isEmpty());
}

TEST_CASE("The overlay modes name the grid vectors they draw", "[fast][gui][command_builder]") {
  const auto fields_of = [](int key) {
    const ModePreset& p = overlayPresets().at(static_cast<std::size_t>(key - 1));
    return analysis_fields(p.layers, p.heatmap, p.label).join(QLatin1Char(',')).toStdString();
  };
  CHECK(fields_of(5) == "qp");       // QP map
  CHECK(fields_of(6) == "bits_x8");  // Bits heatmap
  CHECK(fields_of(1).empty());       // coding flow: grids and block sizes, no vector
  CHECK(fields_of(3) == "mv0_x,mv0_y,mv1_x,mv1_y");
  CHECK(analysis_fields(bit(OverlayLayer::DeblockEdges), HeatmapSource::None, LabelContent::None)
            .join(QLatin1Char(',')) == QStringLiteral("deblock_bs_v,deblock_bs_h"));
  // Heatmap source and label count only while their layer is on.
  CHECK(analysis_fields(0, HeatmapSource::QP, LabelContent::QP).isEmpty());
}

TEST_CASE("The singleton builds the command from the selection", "[fast][gui][command_builder]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Project project(dir.filePath(QStringLiteral("cfg")));
  const QString id = project.addFile(QStringLiteral("/data/my clip.mp4"), FileRole::Single);
  SelectionModel selection;
  OverlayModes modes;
  CommandBuilder builder;
  builder.bind(&project, &selection, &modes);
  CHECK(builder.available());  // the project's active file, before anything is selected

  CHECK(builder.commandFor(QStringLiteral("analyze")).isEmpty());  // nothing selected
  CHECK_FALSE(builder.last_error().isEmpty());
  selection.setSource(id, 0, QStringLiteral("test"));
  CHECK(builder.commandFor(QStringLiteral("analyze")).isEmpty());  // a file but no frame

  selection.setSource(id, 0, QStringLiteral("test"));
  selection.setFrame(FrameId{12, 10}, QStringLiteral("test"));
  modes.setMode(5);
  CHECK(builder.commandFor(QStringLiteral("analyze")).toStdString() ==
        "ovt analyze '/data/my clip.mp4' -t 0 --frame 10 --fields qp --format json");
  CHECK(builder.last_error().isEmpty());
  CHECK(builder.commandFor(QStringLiteral("frames")).toStdString() ==
        "ovt frames '/data/my clip.mp4' -t 0 --frames 10 --format json");
  QVariantMap box;
  box.insert(QStringLiteral("offset"), 48);
  CHECK(builder.commandFor(QStringLiteral("probe"), box).toStdString() ==
        "ovt probe '/data/my clip.mp4' -t 0 --offset 48 --format json");
  QVariantMap unit;
  unit.insert(QStringLiteral("unit"), 4);
  CHECK(builder.commandFor(QStringLiteral("syntax"), unit).toStdString() ==
        "ovt syntax '/data/my clip.mp4' -t 0 --unit 4 --format json");
  CHECK(builder.commandFor(QStringLiteral("nonsense")).isEmpty());

  selection.selectDisplayOrder(false, QStringLiteral("test"));
  CHECK(builder.commandFor(QStringLiteral("analyze")).toStdString() ==
        "ovt analyze '/data/my clip.mp4' -t 0 --frame 12 --order decode --fields qp --format json");
}

TEST_CASE("A selection from another file is not copied with this file's path", "[fast][gui][command_builder]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Project project(dir.filePath(QStringLiteral("cfg")));
  const QString a = project.addFile(QStringLiteral("/data/a.mp4"), FileRole::Single);
  const QString b = project.addFile(QStringLiteral("/data/b.mp4"), FileRole::Single);
  SelectionModel selection;
  CommandBuilder builder;
  builder.bind(&project, &selection, nullptr);
  project.setActiveFile(a);
  selection.setSource(a, 0, QStringLiteral("test"));
  selection.setFrame(FrameId{40, 40}, QStringLiteral("test"));
  CHECK(builder.commandFor(QStringLiteral("frames")).toStdString() ==
        "ovt frames '/data/a.mp4' -t 0 --frames 40 --format json");
  // File B becomes active while the selection (and the panels' rows) are still A's.
  project.setActiveFile(b);
  CHECK(builder.available());
  QVariantMap unit;
  unit.insert(QStringLiteral("unit"), 2);
  QVariantMap box;
  box.insert(QStringLiteral("offset"), 48);
  for (const char* kind : {"frames", "analyze", "syntax"}) {
    CHECK(builder.commandFor(QString::fromLatin1(kind)).isEmpty());
    CHECK_FALSE(builder.last_error().isEmpty());
  }
  CHECK(builder.commandFor(QStringLiteral("syntax"), unit).isEmpty());  // a unit of the old file's rows
  CHECK(builder.commandFor(QStringLiteral("probe"), box).isEmpty());    // a box of the old file's tree
  // Once the selection is B's (the session making B active sets the source), B's command is built.
  selection.setSource(b, 1, QStringLiteral("test"));
  selection.setFrame(FrameId{3, 3}, QStringLiteral("test"));
  CHECK(builder.commandFor(QStringLiteral("frames")).toStdString() ==
        "ovt frames '/data/b.mp4' -t 1 --frames 3 --format json");
  CHECK(builder.commandFor(QStringLiteral("syntax"), unit).toStdString() ==
        "ovt syntax '/data/b.mp4' -t 1 --unit 2 --format json");
  CHECK(builder.commandFor(QStringLiteral("probe"), box).toStdString() ==
        "ovt probe '/data/b.mp4' -t 1 --offset 48 --format json");
}

TEST_CASE("Without a file there is no command", "[fast][gui][command_builder]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Project project(dir.filePath(QStringLiteral("cfg")));
  SelectionModel selection;
  CommandBuilder builder;
  builder.bind(&project, &selection, nullptr);
  CHECK_FALSE(builder.available());
  CHECK(builder.commandFor(QStringLiteral("frames")).isEmpty());
  CHECK_FALSE(builder.last_error().isEmpty());
}

TEST_CASE("A document or raw file has no command", "[fast][gui][command_builder]") {
  ovt::app::testing::qt_app();
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Project project(dir.filePath(QStringLiteral("cfg")));
  const QString id = project.addFile(QStringLiteral("content://media/external/video/7"), FileRole::Single);
  SelectionModel selection;
  CommandBuilder builder;
  builder.bind(&project, &selection, nullptr);
  selection.setSource(id, 0, QStringLiteral("test"));
  selection.setFrame(FrameId{0, 0}, QStringLiteral("test"));
  CHECK(builder.commandFor(QStringLiteral("analyze")).isEmpty());
  CHECK_FALSE(builder.last_error().isEmpty());
  CHECK_FALSE(builder.available());
}

#ifdef OVT_TEST_HAVE_CLI_LIB
TEST_CASE("Copy as command step 4: every built command parses with the CLI tree", "[fast][gui][command_builder]") {
  CommandSpec spec = analyze_spec();
  CHECK(cli_accepts(command_argv(spec), "analyze"));
  spec.fields = {QStringLiteral("qp"), QStringLiteral("bits_x8"), QStringLiteral("mv0_x")};
  spec.decode_order = true;
  CHECK(cli_accepts(command_argv(spec), "analyze"));
  spec.path = QStringLiteral("/my clips/it's.mp4");
  CHECK(cli_accepts(command_argv(spec), "analyze"));
  spec.kind = CommandKind::Frames;
  CHECK(cli_accepts(command_argv(spec), "frames"));
  spec.kind = CommandKind::Syntax;
  spec.unit = 7;
  CHECK(cli_accepts(command_argv(spec), "syntax"));
  spec.kind = CommandKind::Probe;
  CHECK(cli_accepts(command_argv(spec), "probe"));
  spec.box_offset = 4096;
  CHECK(cli_accepts(command_argv(spec), "probe"));
  // The checker rejects what the CLI rejects.
  CHECK_FALSE(
      cli_accepts({QStringLiteral("ovt"), QStringLiteral("analyze"), QStringLiteral("--no-such-flag")}, "analyze"));
}
#endif
