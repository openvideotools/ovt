// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The screenshot harness of chapter 14 §14.10.2 (WI-0.568): renders one named scene of OVT Studio offscreen at a
// fixed size and theme and writes `<out>/<scene>_<theme>.png`. `tools/imgdiff.py --mode ui` compares the result
// with the reference image under app/tests/screenshots/<platform>/ (see README.md in this directory).
//
//   ovt_studio_screenshots --scene <name> --theme light|dark --out <dir>
//   ovt_studio_screenshots --list-scenes
//
// Exit status: 0 = the PNG was written, 1 = the scene failed to render, 2 = bad arguments.

#include <QtQml/qqml.h>
#include <QByteArray>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QList>
#include <QObject>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtGlobal>
#include <QtTest/QTest>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "models/analysis_host.h"
#include "models/frame_analysis_store.h"
#include "models/selection_model.h"
#include "ovt_model_generated.h"
#include "platform/platform.h"
#include "settings.h"
#include "testipc/command_dispatch.h"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;
constexpr int kExitSkipped = 4;  // the scene needs an analysis plugin this build does not have; CTest SKIP_RETURN_CODE

// §14.10.2: fixed window size in device-independent pixels at 96 DPI and scale factor 1.
constexpr int kWindowWidth = 1600;
constexpr int kWindowHeight = 1000;
constexpr int kRenderTimeoutMs = 20000;
constexpr int kKickIntervalMs = 50;
constexpr int kPictureWaitMs = 10000;  // how long a picture scene waits for its decoded picture
constexpr int kPicturePollMs = 20;
// Distance of the parked pointer from the window's top-right corner: on the menu bar, right of the last menu.
constexpr int kPointerParkInset = 8;
constexpr int kSettleFrames = 3;  // frames to wait for after the scene is shown, so animations and layouts settle

// The bundled UI font. System fonts are never used in tests, so a missing file is reported on stderr.
constexpr std::string_view kBundledFont = "app/resources/fonts/Inter-Variable.ttf";

// A scene is the main window (qrc URL) shown at the fixed size, optionally with a panel layout (a layouts.json of
// chapter 11 §11.2.2 in the harness's config directory, so the panels exist from the start) and a script: test-IPC
// requests of chapter 14 §14.10.3 run in-process through the same CommandDispatch the test IPC uses, so a scene is
// set up exactly as an interaction script would set it up. `%SRC%` in a request stands for the source directory.
// WI-1.576 lists the phase-1 scenes of §14.10.2.
//
// A picture scene shows a decoded picture, so it needs the renderer and fails under OVT_RENDER_STUB=1 or in a build
// without one. Its picture_keys are pressed one by one after the window is grabbed; after each, the picture area alone
// is grabbed again and the crops go side by side in a strip under the window image (planes_y_u_v: Y in the window,
// then U and V), so one reference per theme holds every plane. The image widens when the strip is wider.
// §14.10.2 (#1973): the window keeps the fixed 1600x1000 size, and a picture scene's reference is the larger
// composite, because the plane selector shows one plane at a time.
// What a picture scene's analysed frame must hold, so that a nearly empty overlay cannot pass (WI-2.584, review of
// #2033).
enum class OverlayCheck : std::uint8_t { None, Partitions, MotionVectors };

struct Scene {
  std::string_view name;
  const char* url;
  const char* layout;                    // JSON of layouts.json, or nullptr for the default layout
  std::array<const char*, 16> script{};  // JSON requests, run in order; nullptr ends the list
  bool picture = false;
  std::array<const char*, 2> picture_keys{};  // key sequences, see above; nullptr ends the list
  OverlayCheck overlay = OverlayCheck::None;
};

constexpr const char* kMain = "qrc:/qt/qml/OvtStudio/Main.qml";

// The panel groups each analysis scene docks (chapter 11 §11.2.2). A layout needs a centre group.
constexpr const char* kSyntaxHexLayout =
    R"({"layouts_version":1,"current":{"preset":"Analyze",)"
    R"("leftVisible":true,"rightVisible":true,"bottomVisible":false,)"
    R"("leftSize":0.25,"rightSize":0.35,"bottomSize":0.3,"groups":[)"
    R"({"area":"center","panelIds":["picture"],"currentIndex":0,"sizeFraction":1},)"
    R"({"area":"left","panelIds":["syntax"],"currentIndex":0,"sizeFraction":1},)"
    R"({"area":"right","panelIds":["hex"],"currentIndex":0,"sizeFraction":1}]}})";
constexpr const char* kTimelineLayout =
    R"({"layouts_version":1,"current":{"preset":"Analyze",)"
    R"("leftVisible":false,"rightVisible":false,"bottomVisible":true,)"
    R"("leftSize":0.25,"rightSize":0.35,"bottomSize":0.35,"groups":[)"
    R"({"area":"center","panelIds":["picture"],"currentIndex":0,"sizeFraction":1},)"
    R"({"area":"bottom","panelIds":["timeline"],"currentIndex":0,"sizeFraction":1}]}})";
// container_tree_selected: the Container panel (Boxes tab) beside the Picture panel, wide enough for every column of
// the tree and the Field table. The Hex view is left out: its dense text would push the references past 2 MB.
constexpr const char* kContainerLayout =
    R"({"layouts_version":1,"current":{"preset":"Analyze",)"
    R"("leftVisible":true,"rightVisible":false,"bottomVisible":false,)"
    R"("leftSize":0.6,"rightSize":0.3,"bottomSize":0.3,"groups":[)"
    R"({"area":"center","panelIds":["picture"],"currentIndex":0,"sizeFraction":1},)"
    R"({"area":"left","panelIds":["container"],"currentIndex":0,"sizeFraction":1}]}})";

constexpr const char* kHdrLayout = R"({"layouts_version":1,"current":{"preset":"Analyze",)"
                                   R"("leftVisible":false,"rightVisible":true,"bottomVisible":false,)"
                                   R"("leftSize":0.25,"rightSize":0.35,"bottomSize":0.3,"groups":[)"
                                   R"({"area":"center","panelIds":["picture"],"currentIndex":0,"sizeFraction":1},)"
                                   R"({"area":"right","panelIds":["hdr"],"currentIndex":0,"sizeFraction":1}]}})";

// `welcome` (WI-1.464): a fresh profile (the harness uses an empty config directory), so the window shows the Welcome
// page and the privacy banner.
constexpr std::array<Scene, 9> kScenes{{
    {"main_window", kMain, nullptr, {}},
    {"welcome", kMain, nullptr, {}},
    // The SPS field of script 1 (§14.10.3) selected: its row in the Syntax tree and its bits in the Hex view.
    {"syntax_tree_hex_selected",
     kMain,
     kSyntaxHexLayout,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/container_stream/hevc.265"]})",
      R"({"cmd":"wait-idle","args":[10000]})",
      R"({"cmd":"select-syntax-node","args":["units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples"]})",
      R"({"cmd":"click","args":["syntaxExpandToLevel"]})",
      R"({"cmd":"select-syntax-node","args":["units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples"]})"}},
    // An MP4 in the Container panel: moov opened (→) and mvhd selected, its fields beside the tree.
    // Rows are 24 px (OvtStyle.minHitTarget), so item-local y 84 is row 3 (moov) and 108 row 4 (mvhd); the wait lets
    // the tree lay out moov's children before the second click.
    {"container_tree_selected",
     kMain,
     kContainerLayout,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/container_stream/h264.mp4"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"click","args":["containerBoxTree",60,84]})",
      R"({"cmd":"key","args":["Right"]})", R"({"cmd":"wait-idle","args":[5000]})",
      R"({"cmd":"click","args":["containerBoxTree",60,108]})"}},
    // 1000 frames of a GOP of 50 with B-frames, the whole stream in view
    // (app/tests/data/screenshots/make_screenshot_fixtures.sh).
    {"timeline_1000_frames",
     kMain,
     kTimelineLayout,
     {R"({"cmd":"open","args":["%SRC%/app/tests/data/screenshots/timeline_1000_64x48.264"]})",
      R"({"cmd":"wait-idle","args":[20000]})"}},
    // HDR10 with mdcv/clli boxes and the same SEI (script 5's in-tree file): the Metadata tab side by side.
    {"hdr_metadata_panel",
     kMain,
     kHdrLayout,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/hdr/hdr10_boxes.mp4"]})",
      R"({"cmd":"wait-idle","args":[10000]})"}},
    // The three planes of 8-bit SDR colour bars (§11.3.2 plane selector, keys 2/3/4 = Y/U/V), rendered by libplacebo
    // with dithering off (§14.10.2): the Y plane in the window, the U and V planes in the strip under it.
    {"planes_y_u_v",
     kMain,
     nullptr,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/hdr/sdr_bars.265"]})", R"({"cmd":"wait-idle","args":[10000]})",
      R"({"cmd":"key","args":["2"]})"},
     true,
     {"3", "4"}},
    // WI-2.584, overlay scenes (picture scenes: they need the renderer and the analysis plugin of the codec). F2 is the
    // Prediction mode, whose grids are the CU/PU partitions (§11.4.2); F3 shows the motion vectors. The streams are the
    // in-tree stand-ins of syn_h265_amp_sao_on / the AV1 inter stream; the overlay appears
    // when the frame's analysis arrives, which the second wait-idle covers. The AV1 scene steps to decode frame 52, an
    // inter frame with several long vectors.
    {"picture_overlay_partitions_h265",
     kMain,
     nullptr,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/container_stream/hevc.265"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["F2"]})",
      R"({"cmd":"wait-idle","args":[20000]})"},
     true,
     {},
     OverlayCheck::Partitions},
    {"picture_overlay_mv_av1",
     kMain,
     nullptr,
     {R"({"cmd":"open","args":["%SRC%/core/tests/data/av1/hidden_altref_64x48.ivf"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["Shift+Right"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["Shift+Right"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["Shift+Right"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["Shift+Right"]})",
      R"({"cmd":"wait-idle","args":[10000]})", R"({"cmd":"key","args":["Shift+Right"]})",
      R"({"cmd":"key","args":["Right"]})", R"({"cmd":"key","args":["Right"]})", R"({"cmd":"key","args":["F3"]})",
      R"({"cmd":"wait-idle","args":[20000]})"},
     true,
     {},
     OverlayCheck::MotionVectors},
}};

const Scene* find_scene(const QString& name) {
  for (const Scene& scene : kScenes) {
    if (QString::fromUtf8(scene.name.data(), static_cast<qsizetype>(scene.name.size())) == name) {
      return &scene;
    }
  }
  return nullptr;
}

void report(const QString& message) {
  const QByteArray line = (QStringLiteral("ovt_studio_screenshots: ") + message + QLatin1Char('\n')).toLocal8Bit();
  static_cast<void>(std::fputs(line.constData(), stderr));
}

// The font of §14.10.2 from the source tree (OVT_SOURCE_DIR is set by CMake) or from OVT_TEST_FONT.
void load_bundled_font() {
  QString path = qEnvironmentVariable("OVT_TEST_FONT");
  if (path.isEmpty()) {
    path = QDir(QStringLiteral(OVT_SOURCE_DIR)).filePath(QString::fromUtf8(kBundledFont.data(), kBundledFont.size()));
  }
  const int id = QFile::exists(path) ? QFontDatabase::addApplicationFont(path) : -1;
  const QStringList families = id < 0 ? QStringList() : QFontDatabase::applicationFontFamilies(id);
  if (families.isEmpty()) {
    report(QStringLiteral("warning: bundled font %1 not available; screenshots use the Qt default font and are not "
                          "comparable with the references")
               .arg(path));
    return;
  }
  // The application font, as main.cpp sets it (Platform::applyAppFont), in the bundled family.
  QFont font = QGuiApplication::font();
  font.setFamilies({families.constFirst()});
  QGuiApplication::setFont(font);
}

// Writes the scene's layouts.json into the config directory before the window loads it.
bool write_layout(const QString& config_dir, const char* layout) {
  QFile file(QDir(config_dir).filePath(QStringLiteral("layouts.json")));
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return false;
  }
  return file.write(layout) == static_cast<qint64>(std::char_traits<char>::length(layout));
}

// Runs until `count` more frames are swapped, bounded by kRenderTimeoutMs. Returns false on a timeout or an error.
bool wait_frames(QQuickWindow* window, int count) {
  int frames = 0;
  QEventLoop loop;
  const QMetaObject::Connection swapped = QObject::connect(window, &QQuickWindow::frameSwapped, &loop, [&] {
    if (++frames >= count) {
      loop.quit();
    }
  });
  const QMetaObject::Connection failed = QObject::connect(
      window, &QQuickWindow::sceneGraphError, &loop, [&](QQuickWindow::SceneGraphError, const QString& message) {
        report(QStringLiteral("scene graph error: %1").arg(message));
        loop.exit(kExitFailure);
      });
  QTimer::singleShot(kRenderTimeoutMs, &loop, [&] {
    report(QStringLiteral("no frame rendered within %1 ms").arg(kRenderTimeoutMs));
    loop.exit(kExitFailure);
  });
  // A frame is rendered only when something changed: ask for one until enough frames have been swapped.
  QTimer kick;
  QObject::connect(&kick, &QTimer::timeout, window, [window] { window->update(); });
  kick.start(kKickIntervalMs);
  window->update();
  const int result = loop.exec();
  QObject::disconnect(swapped);
  QObject::disconnect(failed);
  return result == kExitOk;
}

// Runs test-IPC requests through the test IPC's dispatch, in order; any request that fails stops the scene.
template <std::size_t N>
bool run_requests(ovt::app::testipc::CommandDispatch* dispatch, const std::array<const char*, N>& lines) {
  const QString source_dir = QStringLiteral(OVT_SOURCE_DIR);
  int id = 0;
  for (const char* line : lines) {
    if (line == nullptr) {
      break;
    }
    QJsonParseError error{};
    const QString text = QString::fromUtf8(line).replace(QStringLiteral("%SRC%"), source_dir);
    QJsonObject request = QJsonDocument::fromJson(text.toUtf8(), &error).object();
    if (error.error != QJsonParseError::NoError) {
      report(QStringLiteral("bad script line %1: %2").arg(text, error.errorString()));
      return false;
    }
    request.insert(QStringLiteral("id"), ++id);
    bool answered = false;
    QJsonObject response;
    QEventLoop loop;
    dispatch->execute(request, [&](const QJsonObject& reply) {
      response = reply;
      answered = true;
      loop.quit();
    });
    if (!answered) {
      static_cast<void>(loop.exec());
    }
    if (!response.value(QStringLiteral("ok")).toBool()) {
      report(QStringLiteral("%1 failed: %2").arg(text, response.value(QStringLiteral("error")).toString()));
      return false;
    }
  }
  return true;
}

// The first item named `name` in the window's visual tree (panels are Loader contents: visual children only).
QQuickItem* find_item(QQuickWindow* window, const QString& name) {
  QList<QQuickItem*> queue{window->contentItem()};
  while (!queue.isEmpty()) {
    QQuickItem* item = queue.takeFirst();
    if (item->objectName() == name) {
      return item;
    }
    queue.append(item->childItems());
  }
  return nullptr;
}

// The Hex panel follows a selection with a 50 ms timer until the wanted row is in place (`pendingRow` back at -1), so
// wait-idle and a few swapped frames can return while it is still scrolling; a grab then shows the rows of that moment.
// Waits for that state (bounded), never for a fixed time. A scene without a Hex panel passes at once.
bool wait_hex_settled(QQuickWindow* window) {
  QQuickItem* hex = find_item(window, QStringLiteral("hexPanel"));
  if (hex == nullptr || !hex->property("pendingRow").isValid()) {
    return true;
  }
  QElapsedTimer clock;
  clock.start();
  while (hex->property("pendingRow").toInt() >= 0 && clock.elapsed() < kPictureWaitMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, kPicturePollMs);
  }
  if (hex->property("pendingRow").toInt() >= 0) {
    report(QStringLiteral("the Hex panel is still scrolling to its row"));
    return false;
  }
  return true;
}

// The picture item of a picture scene, once it shows a decoded picture; nullptr (and a report) otherwise.
QQuickItem* shown_picture(QQuickWindow* window) {
  QQuickItem* host = find_item(window, QStringLiteral("pictureHost"));
  // The picture is decoded off the GUI thread after the selection settles, so wait-idle can return before it.
  QElapsedTimer clock;
  clock.start();
  while (host != nullptr && !host->property("hasPicture").toBool() && clock.elapsed() < kPictureWaitMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, kPicturePollMs);
  }
  if (host == nullptr || !host->property("hasPicture").toBool()) {
    report(QStringLiteral("the Picture panel shows no decoded picture (is this build without the renderer?)"));
    return nullptr;
  }
  return host;
}

// Decode frame 52 of hidden_altref_64x48.ivf (the Studio steps in decode order here) has 5 vectors of 3 to 4 luma
// samples; frames 1 and 2 have none, which made the first reference a picture without arrows. The motion scene
// therefore requires several vectors of at least 2 samples.
constexpr int kMinMvLen16 = 32;  // 1/16 luma sample units
constexpr std::size_t kMinLongMvs = 3;

std::size_t count_long_mvs(const ovt::fb::FrameAnalysis& fa) {
  std::size_t count = 0;
  if (fa.mvs() != nullptr) {
    for (const auto* mv : *fa.mvs()) {
      const int len = std::max(std::abs(static_cast<int>(mv->mv_x())), std::abs(static_cast<int>(mv->mv_y())));
      count += len >= kMinMvLen16 ? 1U : 0U;
    }
  }
  return count;
}

std::size_t count_partition_blocks(const ovt::fb::FrameAnalysis& fa) {
  std::size_t count = 0;
  if (fa.blocks() != nullptr) {
    for (const auto* block : *fa.blocks()) {
      count += block->kind() == ovt::fb::BlockKind::CU || block->kind() == ovt::fb::BlockKind::PU ? 1U : 0U;
    }
  }
  return count;
}

// Waits for the analysis of the selected frame and fails unless it holds what the scene's overlay draws: more than
// one block and a CU or PU for Partitions (H.265), at least one motion vector for MotionVectors (AV1).
bool check_overlay_content(QQmlApplicationEngine* engine, OverlayCheck check, int* exit_code) {
  if (check == OverlayCheck::None) {
    return true;
  }
  auto* host = engine->singletonInstance<ovt::app::AnalysisHost*>(qmlTypeId("OvtStudio", 1, 0, "AnalysisHost"));
  auto* selection = engine->singletonInstance<ovt::app::SelectionModel*>(qmlTypeId("OvtStudio", 1, 0, "Selection"));
  if (host == nullptr || selection == nullptr) {
    report(QStringLiteral("the AnalysisHost or Selection singleton is not available"));
    return false;
  }
  QElapsedTimer clock;
  clock.start();
  const ovt::fb::FrameAnalysis* fa = nullptr;
  while (clock.elapsed() < kPictureWaitMs) {
    if (host->store() != nullptr) {
      fa = host->store()->get(selection->frame());
    }
    if (fa != nullptr) {
      break;
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, kPicturePollMs);
  }
  if (fa == nullptr) {
    report(QStringLiteral("the shown frame has no analysis (is the analysis plugin of the codec installed?)"));
    // OVT_REQUIRE_ANALYSIS=1 (CI jobs that build the plugins) turns the skip into a failure.
    *exit_code = qEnvironmentVariableIntValue("OVT_REQUIRE_ANALYSIS") != 0 ? kExitFailure : kExitSkipped;
    return false;
  }
  if (check == OverlayCheck::MotionVectors) {
    const std::size_t long_mvs = count_long_mvs(*fa);
    if (long_mvs < kMinLongMvs) {
      report(QStringLiteral("frame decode %1 display %2 has %3 motion vector(s) of 2 samples or more (need %4): the "
                            "overlay would show no arrows")
                 .arg(selection->frame().decode_index)
                 .arg(selection->frame().display_index)
                 .arg(long_mvs)
                 .arg(kMinLongMvs));
      return false;
    }
    return true;
  }
  const std::size_t partitions = count_partition_blocks(*fa);
  if (partitions < 2) {
    report(
        QStringLiteral("the shown frame has %1 CU/PU block(s): the partition overlay would be empty").arg(partitions));
    return false;
  }
  return true;
}

// The content check of an overlay scene plus the wait for the Hex panel; false (with `exit_code` set) fails the scene
// after its picture is saved. Both pass at once for a scene without an overlay.
bool check_overlay_scene(QQmlApplicationEngine* engine, QQuickWindow* window, OverlayCheck check, int* exit_code) {
  bool ok = check_overlay_content(engine, check, exit_code);
  if (check != OverlayCheck::None && !wait_hex_settled(window)) {
    ok = false;
    *exit_code = kExitFailure;
  }
  return ok;
}

// Puts the pointer at a fixed place before the grab, never wherever the display server left it: a hovered control
// or a status-bar read-out would otherwise depend on the machine. A picture scene hovers the centre of the shown
// picture, so the status bar's sample read-out (x, y and the sample values) is a fixed sample on purpose (§14.10.2);
// the pointer then stays there for the strip's grabs. Any other scene parks it on the empty right end of the menu bar,
// where nothing reacts to hover.
bool place_pointer(QQuickWindow* window, bool picture) {
  QPoint at(window->width() - kPointerParkInset, kPointerParkInset);
  if (picture) {
    QQuickItem* host = shown_picture(window);
    if (host == nullptr) {
      return false;
    }
    at = host->mapToScene(QPointF(host->width() / 2.0, host->height() / 2.0)).toPoint();
  }
  QTest::mouseMove(window, at);
  return wait_frames(window, kSettleFrames);
}

// Presses each of the scene's picture keys and grabs the picture area after it; the crops go side by side, left to
// right, in a strip appended under `image`. Returns a null image on failure.
QImage append_picture_strip(ovt::app::testipc::CommandDispatch* dispatch, QQuickWindow* window, const Scene& scene,
                            const QImage& image) {
  QList<QImage> crops;
  for (const char* key : scene.picture_keys) {
    if (key == nullptr) {
      break;
    }
    const std::string request = std::string(R"({"cmd":"key","args":[")") + key + R"("]})";
    QQuickItem* host = shown_picture(window);
    const QVariant view_before = host == nullptr ? QVariant() : host->property("planeMode");
    if (host == nullptr || !run_requests(dispatch, std::array<const char*, 1>{request.c_str()}) ||
        !wait_frames(window, kSettleFrames)) {
      return {};
    }
    if (host->property("planeMode") == view_before) {  // the key reached no plane selector: the crop would repeat
      report(QStringLiteral("key %1 did not change the picture's plane").arg(QString::fromLatin1(key)));
      return {};
    }
    const QRect area = host->mapRectToScene(QRectF(0, 0, host->width(), host->height())).toAlignedRect();
    crops.append(window->grabWindow().copy(area).convertToFormat(QImage::Format_RGB888));
  }
  if (crops.isEmpty()) {
    return image;
  }
  int strip_width = 0;
  int strip_height = 0;
  for (const QImage& crop : crops) {
    strip_width += crop.width();
    strip_height = std::max(strip_height, crop.height());
  }
  QImage out(std::max(image.width(), strip_width), image.height() + strip_height, QImage::Format_RGB888);
  out.fill(Qt::black);
  QPainter painter(&out);
  painter.drawImage(0, 0, image);
  int x = 0;
  for (const QImage& crop : crops) {
    painter.drawImage(x, image.height(), crop);
    x += crop.width();
  }
  painter.end();
  return out;
}

// A picture scene shows a decoded picture (§14.10.2): libplacebo renders it, which is deterministic only with
// dithering off, so the renderer stub is refused and HdrView.dither is cleared.
bool prepare_picture_scene(QQmlApplicationEngine* engine, const QString& name) {
  if (qgetenv("OVT_RENDER_STUB") == QByteArrayLiteral("1")) {
    report(QStringLiteral("scene %1 shows a decoded picture: run it without OVT_RENDER_STUB=1").arg(name));
    return false;
  }
  auto* hdr_view = engine->singletonInstance<QObject*>(qmlTypeId("OvtStudio", 1, 0, "HdrView"));
  if (hdr_view == nullptr || !hdr_view->setProperty("dither", false)) {
    report(QStringLiteral("cannot turn dithering off (HdrView.dither)"));
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  // §14.10.2: 96 DPI, scale factor 1. Set before the application object exists; the offscreen platform is the
  // default so the harness needs no display, but a caller may choose another (macOS nightly).
  qputenv("QT_SCALE_FACTOR", "1");
  qputenv("QT_FONT_DPI", "96");
  if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM")) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
  }
  // The scene reads and writes only the harness's own configuration folder, never the user's settings.json or
  // layouts.json, whatever OVT_CONFIG_DIR the caller has set: write_layout() would otherwise overwrite theirs.
  const QTemporaryDir config_dir;
  if (!config_dir.isValid()) {
    report(QStringLiteral("cannot create a temporary configuration folder: %1").arg(config_dir.errorString()));
    return kExitFailure;
  }
  qputenv("OVT_CONFIG_DIR", config_dir.path().toLocal8Bit());
  // The status bar's RSS (WI-1.474) differs from run to run: a fixed value keeps the shots byte-identical (§0.7.5).
  ovt::app::Platform::setResidentBytesOverride(1288490189);
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
  const QGuiApplication app(argc, argv);

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("Renders one OVT Studio scene to a PNG (chapter 14 §14.10.2)."));
  parser.addHelpOption();
  const QCommandLineOption scene_option(QStringLiteral("scene"), QStringLiteral("Scene name."), QStringLiteral("name"));
  const QCommandLineOption theme_option(QStringLiteral("theme"), QStringLiteral("light or dark."),
                                        QStringLiteral("theme"));
  const QCommandLineOption out_option(QStringLiteral("out"), QStringLiteral("Output directory."),
                                      QStringLiteral("dir"));
  const QCommandLineOption list_option(QStringLiteral("list-scenes"), QStringLiteral("Print the scene names."));
  parser.addOptions({scene_option, theme_option, out_option, list_option});
  parser.process(app);

  if (parser.isSet(list_option)) {
    for (const Scene& scene : kScenes) {
      static_cast<void>(std::printf("%.*s\n", static_cast<int>(scene.name.size()), scene.name.data()));
    }
    return kExitOk;
  }
  const QString theme = parser.value(theme_option);
  if (!parser.isSet(scene_option) || !parser.isSet(out_option) ||
      (theme != QStringLiteral("light") && theme != QStringLiteral("dark"))) {
    report(QStringLiteral("usage: --scene <name> --theme light|dark --out <dir>"));
    return kExitUsage;
  }
  const Scene* scene = find_scene(parser.value(scene_option));
  if (scene == nullptr) {
    report(QStringLiteral("unknown scene \"%1\" (see --list-scenes)").arg(parser.value(scene_option)));
    return kExitUsage;
  }
  const QDir out_dir(parser.value(out_option));
  if (!out_dir.mkpath(QStringLiteral("."))) {
    report(QStringLiteral("cannot create %1").arg(out_dir.path()));
    return kExitFailure;
  }

  if (scene->layout != nullptr && !write_layout(config_dir.path(), scene->layout)) {
    report(QStringLiteral("cannot write layouts.json into %1").arg(config_dir.path()));
    return kExitFailure;
  }

  ovt::app::Platform::selectGraphicsApi();
  QQuickStyle::setStyle(QStringLiteral("Fusion"));
  ovt::app::Platform::applyAppFont();
  load_bundled_font();

  QQmlApplicationEngine engine;
  engine.setInitialProperties({{QStringLiteral("title"), QStringLiteral("OVT Studio")}});
  engine.load(QUrl(QString::fromLatin1(scene->url)));
  auto* window =
      engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
  if (window == nullptr) {
    report(QStringLiteral("scene %1 did not load or is not a window").arg(parser.value(scene_option)));
    return kExitFailure;
  }
  // The module is registered once the scene has imported it, so the singleton is looked up after loading.
  auto* settings = engine.singletonInstance<ovt::app::Settings*>(qmlTypeId("OvtStudio", 1, 0, "Settings"));
  if (settings == nullptr) {
    report(QStringLiteral("the Settings singleton is not available"));
    return kExitFailure;
  }
  settings->setTheme(theme);
  if (scene->picture && !prepare_picture_scene(&engine, parser.value(scene_option))) {
    return kExitFailure;
  }
  window->setMinimumSize({0, 0});
  window->resize(kWindowWidth, kWindowHeight);

  // Wait for a few swapped frames (the scene graph is then up to date), run the script, and wait again.
  window->show();
  ovt::app::testipc::CommandDispatch dispatch(&engine, window);
  int failure = kExitFailure;
  if (!wait_frames(window, kSettleFrames) || !run_requests(&dispatch, scene->script) ||
      !wait_frames(window, kSettleFrames)) {
    return failure;
  }
  // A failed content check still saves the picture (a red run then leaves the render to look at) and fails at the end.
  const bool content_ok = check_overlay_scene(&engine, window, scene->overlay, &failure);
  if (!wait_frames(window, kSettleFrames) || !place_pointer(window, scene->picture)) {
    return kExitFailure;
  }

  QImage image = window->grabWindow();
  if (image.isNull()) {
    report(QStringLiteral("grabWindow() returned no image"));
    return kExitFailure;
  }
  // PNG with an opaque RGB format: no alpha channel and no colour-space chunk, so the bytes are reproducible.
  image = append_picture_strip(&dispatch, window, *scene, image.convertToFormat(QImage::Format_RGB888));
  if (image.isNull()) {
    return kExitFailure;
  }
  const QString path = out_dir.filePath(parser.value(scene_option) + QLatin1Char('_') + theme + QStringLiteral(".png"));
  if (!image.save(path, "PNG")) {
    report(QStringLiteral("cannot write %1").arg(path));
    return kExitFailure;
  }
  static_cast<void>(std::printf("%s %dx%d\n", path.toLocal8Bit().constData(), image.width(), image.height()));
  return content_ok ? kExitOk : failure;
}
