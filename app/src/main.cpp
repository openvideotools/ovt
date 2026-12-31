// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Entry point of OVT Studio (WI-0.019, WI-1.450): the main window of chapter 11 §11.2 (menus, toolbar, status bar),
// `--version`, and `--self-test`, which exits 0 once the first frame has been rendered (CI smoke, chapter 13
// §13.7.1). Start-up order: `--version` (needs no display) → high-DPI policy → QGuiApplication → RHI backend
// (Platform::selectGraphicsApi) → style → QML. Settings load when QML first uses the Settings singleton.

#include <QtQml/qqml.h>
#include <QByteArray>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QIcon>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QSurfaceFormat>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>
#include <QtGlobal>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <span>
#include <string_view>

#include "about_info.h"
#include "file_open_relay.h"
#include "models/log_sink.h"
#include "ovt/ovt.h"
#include "ovt_version_full.h"  // generated: OVT_VERSION_FULL = <VERSION>+<git sha>
#include "platform/file_mode.h"
#include "platform/platform.h"
#if defined(OVT_LINUX_NATIVE_HOST)
#include "platform/linux_child_window.h"
#endif
#include "project.h"
#if defined(Q_OS_ANDROID)
#include "platform/key_input.h"
#include "platform/qt_view_android.h"
#include "platform/shell_bridge_android.h"
#endif
#if defined(Q_OS_ANDROID) && defined(OVT_HAVE_PICTURE_HOST)
#include "picture_host_android.h"
#include "picture_selftest.h"
#endif
#if defined(OVT_ANDROID_NATIVE_HOST)
#include "platform/android_native_host.h"
#endif
#ifdef OVT_ENABLE_TEST_IPC
#include "testipc/test_ipc_server.h"
#endif

namespace {

constexpr int kExitOk = 0;
[[maybe_unused]] constexpr int kExitFailure = 1;  // unused on Android, where QtQuickView owns the window

// The watchdog turns a hang (no frame, no event) into a failure with a message instead of a CTest timeout. The
// budget is measured from the start of main(). WI-0.019 acceptance test 1 asks for < 5 s on Linux CI, so the
// default stays 4 s; app/CMakeLists.txt raises it to 25 s on Apple platforms, where the loaded Mac Mini runners
// (two builds at -j3 plus ctest -j4) made the 4 s budget fire intermittently.
#ifndef OVT_SELF_TEST_WATCHDOG_MS
#define OVT_SELF_TEST_WATCHDOG_MS 4000
#endif
[[maybe_unused]] constexpr int kSelfTestWatchdogMs = OVT_SELF_TEST_WATCHDOG_MS;

// Diagnostics go to stderr with the product name; there is no logger in the GUI yet (WI-1.512 brings ovt::log).
[[maybe_unused]] void report(const QString& message) {
  const QByteArray line = (QStringLiteral(OVT_PRODUCT_NAME_VALUE ": ") + message + QLatin1Char('\n')).toLocal8Bit();
  static_cast<void>(std::fputs(line.constData(), stderr));  // best effort: nothing to do if stderr is closed
}

// `--version` runs before the QGuiApplication exists, so it works without a display.
bool wants_version(std::span<char*> args) {
  return std::ranges::any_of(args.subspan(1), [](const char* arg) {
    return std::string_view(arg) == "--version" || std::string_view(arg) == "-v";
  });
}

int print_version() {
  // The OVT, core, third-party (Qt last) and plugin lists, the same data as Help ▸ About (FR-GEN-010).
  const QByteArray text = ovt::app::AboutInfo::versionText().toUtf8();
  static_cast<void>(std::fwrite(text.constData(), 1, static_cast<std::size_t>(text.size()), stdout));
  return kExitOk;
}

}  // namespace

// Exported: on Android this binary is libovt_studio_<ABI>.so and Qt finds main() with dlsym(), but
// ovt::flags compiles with -fvisibility=hidden (chapter 13 §13.2.5).
Q_DECL_EXPORT int main(int argc, char* argv[]) {
  ovt::app::capture_umask();    // first, while few threads run: exports take the mode of a new file (file_mode.h)
  QElapsedTimer startup_clock;  // covers QGuiApplication construction and engine.load(), where startup is slow
  startup_clock.start();
  if (wants_version(std::span<char*>(argv, static_cast<std::size_t>(argc)))) {
    return print_version();
  }
  // Before the application object (WI-1.450): the scale factor is passed through unrounded, so 125 % stays 125 %.
  // Qt::AA_EnableHighDpiScaling is a no-op in Qt 6 and is not used.
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#ifdef Q_OS_ANDROID
  // No automatic pipeline cache: Qt 6.8.3 (QSGRhiSupport::preparePipelineCache) waits with QLockFile::lock(), without
  // a time limit, on a lock file in the app's cache folder, and a stalled CI cold start had its render thread in that
  // wait (#1386). Dropping the cache removes the file and the wait; the emulator start time did not change.
  QCoreApplication::setAttribute(Qt::AA_DisableShaderDiskCache);
#endif
  QGuiApplication app(argc, argv);
  QGuiApplication::setApplicationName(QStringLiteral(OVT_PRODUCT_NAME_VALUE));
  QGuiApplication::setApplicationDisplayName(QStringLiteral(OVT_PRODUCT_NAME_VALUE));
  QGuiApplication::setApplicationVersion(QStringLiteral(OVT_VERSION_FULL));
  QGuiApplication::setOrganizationDomain(QStringLiteral("ovt.dev"));
  QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/qt/qml/OvtStudio/resources/icons/ovt-studio.svg")));
  // The core's and the renderer's logger from here on (#1938): the Log tab keeps the lines logged before the
  // Diagnostics panel is first built, on Android too, where QtQuickView's engine is created after exec() starts. Every
  // engine's LogSink singleton is this object. A child of `app`, not a local: ~QCoreApplication waits for the
  // QThreadPool::globalInstance() tasks (which may still be logging) before it deletes its children, and Android's
  // QtQuickView engine can outlive main()'s locals; the sink must outlive both (log_sink.cpp).
  static_cast<void>(new ovt::app::LogSink(true, &app));  // NOLINT(cppcoreguidelines-owning-memory): owned by app

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral(OVT_PRODUCT_NAME_VALUE));
  parser.addHelpOption();
  const QCommandLineOption self_test(QStringLiteral("self-test"),
                                     QStringLiteral("Open the main window, exit 0 after the first rendered frame."));
  parser.addOption(self_test);
#ifdef OVT_ENABLE_TEST_IPC
  // Builds with -DOVT_ENABLE_TEST_IPC=ON only (chapter 14 §14.10.3): without this flag no socket exists, and a build
  // without OVT_ENABLE_TEST_IPC does not know the option at all.
  const QCommandLineOption test_ipc(QStringLiteral("test-ipc"),
                                    QStringLiteral("Serve the test IPC (JSON lines) on the Unix socket <path>."),
                                    QStringLiteral("path"));
  parser.addOption(test_ipc);
#endif
  parser.addPositionalArgument(QStringLiteral("file"),
                               QStringLiteral("A video, elementary stream or .ovtproj to open."),
                               QStringLiteral("[file]"));
  parser.process(app);  // exits on --help and unknown options; --version was handled above
  const bool self_testing = parser.isSet(self_test);

  static_cast<void>(ovt::app::Platform::isFirstRun());  // decided before anything can create settings.json
  ovt::app::Platform::selectGraphicsApi();
  ovt::app::Platform::requestVulkanDeviceExtensions();  // matches the renderer's VulkanSharedDevice import (§10.3.6)
#if defined(OVT_LINUX_NATIVE_HOST)
  ovt::app::request_linux_hdr_vulkan_extensions();  // before Qt Quick creates its VkInstance (§10.4.2, WI-4.450b)
#endif
  QQuickStyle::setStyle(QStringLiteral("Fusion"));  // OvtStyle.qml supplies the palette (§11.4.5)
  ovt::app::Platform::applyAppFont();               // popups outside an ApplicationWindow use it (#1524)

#if defined(Q_OS_ANDROID)
  // SPEC-ASSUMPTION(#356), Android (chapter 13 §13.4.3; WI-0.050): MainActivity embeds Qt through QtQuickView, which
  // loads this library, runs main() and then creates its own view of qrc:/qt/qml/OvtStudio/AndroidShell.qml. main()
  // only prepares the application and runs the event loop; a window of its own would compete with QtQuickView for the
  // Activity.
  static_cast<void>(self_testing);
  // WI-0.052 (chapter 13 §13.4.4 item 1): the Qt window is translucent, so that HdrSurfaceView below QtQuickView shows
  // through wherever the QML root draws nothing. Set before QtQuickView creates its window.
  QSurfaceFormat format = QSurfaceFormat::defaultFormat();
  format.setAlphaBufferSize(8);
  QSurfaceFormat::setDefaultFormat(format);
  QQuickWindow::setDefaultAlphaBuffer(true);
  // MainActivity writes the shell root's properties through these, on the Qt thread (#1255; WI-A.452b).
  static_cast<void>(ovt::app::registerShellBridgeNatives());
  // QtView reports its size in pixels; these convert it to dp before QWindow::setGeometry (#1272; WI-A.451).
  static_cast<void>(ovt::app::registerQtViewNatives());
  // Shifted symbols such as "?" reach the Keymap's shortcuts as their own key (#1366; WI-A.453c).
  static_cast<void>(ovt::app::registerKeyNatives());
#if defined(OVT_ANDROID_NATIVE_HOST)
  // The HDR sibling's window for NATIVE mode (WI-A.454): Kotlin hands it here once PictureHost claims it.
  static_cast<void>(ovt::app::registerSiblingWindowNatives());
#endif
#if defined(OVT_HAVE_PICTURE_HOST)
  ovt::app::install_strip_fix_for_windows();    // #1784: before QtQuickView creates its window
  ovt::app::maybe_schedule_picture_selftest();  // WI-A.403: debuggable APK + debug.ovt.picture_selftest=1 only
#endif
  return QGuiApplication::exec();
#else
  // Files the OS hands to the running app (macOS Open With, `open -a`; #1866) wait here until the window is ready.
  ovt::app::FileOpenRelay file_open_relay;
  app.installEventFilter(&file_open_relay);
  QQmlApplicationEngine engine;
  engine.addImageProvider(QStringLiteral("rawpreview"), new ovt::app::RawPreviewProvider);  // owned by the engine
  const QStringList positional = parser.positionalArguments();
  if (!positional.isEmpty()) {
    file_open_relay.setLaunchFile(positional.constFirst());
  }
  engine.setInitialProperties(
      {{QStringLiteral("title"), QStringLiteral(OVT_PRODUCT_NAME_VALUE)},
       {QStringLiteral("initialFile"), positional.isEmpty() ? QString() : positional.constFirst()}});
  engine.load(QUrl(QStringLiteral("qrc:/qt/qml/OvtStudio/Main.qml")));
  if (engine.rootObjects().isEmpty()) {
    report(QStringLiteral("could not load the main window"));
    return kExitFailure;
  }
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
  if (window == nullptr) {
    report(QStringLiteral("the main QML object is not a window"));
    return kExitFailure;
  }
  // The UI language (WI-1.476): the Translator singleton reads general.language, applies it (English installs nothing,
  // so a default start is unchanged) and follows its changes. Created once the module's types are registered.
  QString language = QStringLiteral("en");
  if (const int translator_id = qmlTypeId("OvtStudio", 1, 0, "Translator"); translator_id >= 0) {
    if (const QObject* translator = engine.singletonInstance<QObject*>(translator_id); translator != nullptr) {
      language = translator->property("language").toString();
    }
  } else {
    report(QStringLiteral("the UI language is not available: Translator is not registered"));
  }
  QObject::connect(&file_open_relay, &ovt::app::FileOpenRelay::fileRequested, window, [window](const QString& path) {
    QMetaObject::invokeMethod(window, "openFromSystem", Q_ARG(QVariant, path));
  });
  file_open_relay.setReady();  // Main.qml's start-up (the command line's file, the recovery prompt) is done

#ifdef OVT_ENABLE_TEST_IPC
  ovt::app::testipc::TestIpcServer ipc_server(&engine, window);
  if (parser.isSet(test_ipc) && !ipc_server.listen(parser.value(test_ipc))) {
    report(QStringLiteral("cannot listen on the test IPC socket: %1").arg(ipc_server.errorString()));
    return kExitFailure;
  }
#endif

  QTimer watchdog;
  if (self_testing) {
    // Queued: leave the render loop before quitting. exit() is idempotent if a second frame arrives.
    QObject::connect(
        window, &QQuickWindow::frameSwapped, &app,
        [&startup_clock, &language] {
          report(QStringLiteral("self-test passed (first frame, platform %1, core %2, %3 ms, language %4)")
                     .arg(QGuiApplication::platformName(), QString::fromUtf8(ovt_version_string()))
                     .arg(startup_clock.elapsed())
                     .arg(language));
          QCoreApplication::exit(kExitOk);
        },
        Qt::QueuedConnection);
    QObject::connect(window, &QQuickWindow::sceneGraphError, &app,
                     [](QQuickWindow::SceneGraphError /*error*/, const QString& message) {
                       report(QStringLiteral("self-test failed: scene graph error: %1").arg(message));
                       QCoreApplication::exit(kExitFailure);
                     });
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &app, [] {
      report(QStringLiteral("self-test failed: no frame rendered within %1 ms").arg(kSelfTestWatchdogMs));
      QCoreApplication::exit(kExitFailure);
    });
    watchdog.start(static_cast<int>(std::max<qint64>(1, kSelfTestWatchdogMs - startup_clock.elapsed())));
  }

  return QGuiApplication::exec();
#endif
}
