// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of Settings and Platform (WI-1.450; chapter 11 §11.2.1, §11.2.5). Acceptance test 3: a theme change is
// restored after a "restart" (a second Settings on the same directory), the written settings.json validates against
// settings.schema.json, and a corrupt file gives the defaults and GUI-SET-0001.

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSGRendererInterface>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>

#include <utility>

#include "platform/platform.h"
#include "settings.h"

namespace {

using ovt::app::Platform;
using ovt::app::Settings;

QJsonObject read_json(const QString& path) {
  QFile file(path);
  REQUIRE(file.open(QIODevice::ReadOnly));
  return QJsonDocument::fromJson(file.readAll()).object();
}

void write_file(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  REQUIRE(file.open(QIODevice::WriteOnly));
  file.write(bytes);
}

}  // namespace

TEST_CASE("Settings: an empty directory gives the defaults without a diagnostic", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  const Settings settings(dir.path());
  CHECK(settings.theme() == QStringLiteral("system"));
  CHECK(settings.diagnosticCode().isEmpty());
  CHECK_FALSE(QFile::exists(settings.path()));  // nothing is written until something changes
  QString reason;
  CHECK(Settings::validate(settings.document(), &reason));
}

TEST_CASE("Settings: the theme change survives a restart and the file validates", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  {
    Settings first(dir.path());
    first.setTheme(QStringLiteral("dark"));
  }
  const QJsonObject written = read_json(dir.path() + QStringLiteral("/settings.json"));
  QString reason;
  CHECK(Settings::validate(written, &reason));
  CHECK(reason.isEmpty());
  CHECK(written.value(QStringLiteral("settings_version")).toInt() == 1);

  const Settings second(dir.path());
  CHECK(second.theme() == QStringLiteral("dark"));
  CHECK(second.diagnosticCode().isEmpty());
  // No temp file is left behind by the atomic write.
  CHECK(QDir(dir.path()).entryList(QDir::Files) == QStringList{QStringLiteral("settings.json")});
}

// WI-1.472b AT1 (settings half): the picture background choice is stored and read back.
// WI-A.462: QML passes a JavaScript array (the player's card lists, §11.2.5) as a QVariant holding a QJSValue.
TEST_CASE("Settings: a JavaScript array is stored as a JSON array", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  QJSEngine engine;
  QJSValue list = engine.newArray(2);
  list.setProperty(0, QStringLiteral("frame"));
  list.setProperty(1, QStringLiteral("probe"));
  {
    Settings first(dir.path());
    REQUIRE(first.setValue(QStringLiteral("android"), QStringLiteral("player_cards"), QVariant::fromValue(list)));
    CHECK_FALSE(first.setValue(QStringLiteral("android"), QStringLiteral("player_pins"),
                               QVariant::fromValue(engine.toScriptValue(QStringList{QStringLiteral("nonsense")}))));
  }
  const Settings second(dir.path());
  const QVariantList cards = second.value(QStringLiteral("android"), QStringLiteral("player_cards"), {}).toList();
  REQUIRE(cards.size() == 2);
  CHECK(cards.at(0).toString() == QStringLiteral("frame"));
  CHECK(cards.at(1).toString() == QStringLiteral("probe"));
}

TEST_CASE("Settings: the picture background survives a restart", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  {
    Settings first(dir.path());
    CHECK(first.value(QStringLiteral("picture"), QStringLiteral("background"), QStringLiteral("black")).toString() ==
          QStringLiteral("black"));
    REQUIRE(first.setValue(QStringLiteral("picture"), QStringLiteral("background"), QStringLiteral("checkerboard")));
  }
  QString reason;
  CHECK(Settings::validate(read_json(dir.path() + QStringLiteral("/settings.json")), &reason));
  const Settings second(dir.path());
  CHECK(second.value(QStringLiteral("picture"), QStringLiteral("background"), QStringLiteral("black")).toString() ==
        QStringLiteral("checkerboard"));
}

TEST_CASE("Settings: a corrupt file loads the defaults and raises GUI-SET-0001", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  write_file(dir.path() + QStringLiteral("/settings.json"), "{ not json");
  const Settings settings(dir.path());
  CHECK(settings.theme() == QStringLiteral("system"));
  CHECK(settings.diagnosticCode() == QStringLiteral("GUI-SET-0001"));
  CHECK(settings.diagnosticMessage().contains(QStringLiteral("defaults used")));
}

TEST_CASE("Settings: a file that parses but violates the schema is rejected", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  write_file(dir.path() + QStringLiteral("/settings.json"),
             R"({"settings_version": 1, "general": {"theme": "purple"}})");
  const Settings settings(dir.path());
  CHECK(settings.theme() == QStringLiteral("system"));
  CHECK(settings.diagnosticCode() == QStringLiteral("GUI-SET-0001"));
  CHECK(settings.diagnosticMessage().contains(QStringLiteral("/general/theme")));
}

TEST_CASE("Settings: unknown keys are preserved on save", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  write_file(dir.path() + QStringLiteral("/settings.json"),
             R"({"settings_version": 1, "future": {"x": [1, 2]}, "general": {"theme": "light", "extra": true}})");
  Settings settings(dir.path());
  REQUIRE(settings.theme() == QStringLiteral("light"));
  settings.setTheme(QStringLiteral("dark"));
  const QJsonObject written = read_json(dir.path() + QStringLiteral("/settings.json"));
  CHECK(written.value(QStringLiteral("future")).toObject().value(QStringLiteral("x")).toArray().size() == 2);
  CHECK(written.value(QStringLiteral("general")).toObject().value(QStringLiteral("extra")).toBool());
  CHECK(written.value(QStringLiteral("general")).toObject().value(QStringLiteral("theme")).toString() ==
        QStringLiteral("dark"));
}

TEST_CASE("Settings: an invalid theme is refused", "[fast][gui][settings]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  Settings settings(dir.path());
  settings.setTheme(QStringLiteral("purple"));
  CHECK(settings.theme() == QStringLiteral("system"));
  CHECK_FALSE(QFile::exists(settings.path()));
}

TEST_CASE("Settings::validate: type, range and required keys", "[fast][gui][settings]") {
  QString reason;
  QJsonObject document = Settings::defaults();
  CHECK(Settings::validate(document, &reason));
  QJsonObject general = document.value(QStringLiteral("general")).toObject();
  general.insert(QStringLiteral("recent_files_count"), 1000);
  document.insert(QStringLiteral("general"), general);
  CHECK_FALSE(Settings::validate(document, &reason));
  CHECK(reason == QStringLiteral("/general/recent_files_count: above the maximum"));
  CHECK_FALSE(Settings::validate(QJsonObject(), &reason));
  CHECK(reason == QStringLiteral("/: missing \"settings_version\""));
}

TEST_CASE("Platform: OVT_CONFIG_DIR overrides the configuration directory", "[fast][gui][platform]") {
  const QTemporaryDir dir;
  REQUIRE(dir.isValid());
  qputenv("OVT_CONFIG_DIR", dir.path().toLocal8Bit());
  CHECK(Platform::configDir() == QDir::cleanPath(dir.path()));
  CHECK(Platform::settingsPath() == QDir::cleanPath(dir.path()) + QStringLiteral("/settings.json"));
  CHECK(Platform::layoutsPath().endsWith(QStringLiteral("/layouts.json")));
  CHECK(Platform::keymapPath().endsWith(QStringLiteral("/keymap.json")));
  qunsetenv("OVT_CONFIG_DIR");
  CHECK(Platform::configDir().endsWith(QStringLiteral("/ovt")));
}

TEST_CASE("Platform: RHI backend names", "[fast][gui][platform]") {
  QSGRendererInterface::GraphicsApi api = QSGRendererInterface::Unknown;
  CHECK(Platform::parseGraphicsApi(QStringLiteral("Metal"), &api));
  CHECK(api == QSGRendererInterface::Metal);
  CHECK(Platform::parseGraphicsApi(QStringLiteral("gles"), &api));
  CHECK(api == QSGRendererInterface::OpenGL);
  CHECK_FALSE(Platform::parseGraphicsApi(QStringLiteral("directx12"), &api));
#if defined(Q_OS_MACOS)
  CHECK(Platform::defaultGraphicsApi() == QSGRendererInterface::Metal);
#elif defined(Q_OS_ANDROID)
  CHECK(Platform::defaultGraphicsApi() == QSGRendererInterface::OpenGL);
#else
  CHECK(Platform::defaultGraphicsApi() == QSGRendererInterface::Vulkan);
#endif
}

// WI-4.450b: the renderer imports Qt Quick's Vulkan device with VK_EXT_hdr_metadata wherever the device offers it, so
// OVT Studio asks Qt to enable it on every platform, keeping what was already listed and adding it once.
TEST_CASE("Platform: VK_EXT_hdr_metadata is requested for Qt Quick's Vulkan device", "[fast][gui][platform]") {
  const QByteArray saved = qgetenv("QT_VULKAN_DEVICE_EXTENSIONS");
  const bool was_set = qEnvironmentVariableIsSet("QT_VULKAN_DEVICE_EXTENSIONS");
  qunsetenv("QT_VULKAN_DEVICE_EXTENSIONS");
  Platform::requestVulkanDeviceExtensions();
  CHECK(qgetenv("QT_VULKAN_DEVICE_EXTENSIONS") == QByteArray("VK_EXT_hdr_metadata"));
  qputenv("QT_VULKAN_DEVICE_EXTENSIONS", QByteArray("VK_KHR_foo"));
  Platform::requestVulkanDeviceExtensions();
  Platform::requestVulkanDeviceExtensions();
  CHECK(qgetenv("QT_VULKAN_DEVICE_EXTENSIONS") == QByteArray("VK_KHR_foo;VK_EXT_hdr_metadata"));
  if (was_set) {
    qputenv("QT_VULKAN_DEVICE_EXTENSIONS", saved);
  } else {
    qunsetenv("QT_VULKAN_DEVICE_EXTENSIONS");
  }
}

// WI-A.451: after start-up the window width arrives as Configuration.screenWidthDp pushed through refresh() (from
// MainActivity.onConfigurationChanged via AndroidShell.qml); each pushed width that differs notifies once and selects
// the class of §11.5.2, and a refresh without a width keeps the last one on the desktop.
TEST_CASE("Platform: a pushed width change switches the layout class", "[fast][gui][platform]") {
  Platform platform;
  const QSignalSpy changed(&platform, &Platform::widthDpChanged);
  for (const auto& [width, layout] :
       {std::pair{1300.0, "three"}, {900.0, "two"}, {900.0, "two"}, {700.0, "vertical"}, {1300.0, "three"}}) {
    platform.refresh(width);
    CHECK(platform.widthDp() == width);
    CHECK(Platform::layoutClassForWidth(platform.widthDp()) == QString::fromLatin1(layout));
  }
  CHECK(changed.count() == 4);  // 1280 (the default) -> 1300 -> 900 -> 700 -> 1300; the repeated 900 is silent
  if (!Platform::isAndroid()) {
    platform.refresh(0);
    CHECK(platform.widthDp() == 1300);
    CHECK(changed.count() == 4);
  }
}

// WI-1.474: the status bar's "RSS 1.2 GB" memory item.
TEST_CASE("Platform: rssText formats the resident size and residentBytes reads this process", "[fast][gui][platform]") {
  CHECK(Platform::rssText(0).isEmpty());
  CHECK(Platform::rssText(-1).isEmpty());
  CHECK(Platform::rssText(512LL * 1024 * 1024) == QStringLiteral("RSS 512 MB"));
  CHECK(Platform::rssText(1024LL * 1024 * 1024 - 1) == QStringLiteral("RSS 1024 MB"));
  CHECK(Platform::rssText(1288490189LL) == QStringLiteral("RSS 1.2 GB"));  // 1.2 GiB
#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
  const qint64 rss = Platform::residentBytes();
  CHECK(rss > 1024LL * 1024);  // a test binary with Qt loaded is well over 1 MiB
  CHECK(rss < 64LL * 1024 * 1024 * 1024);
#endif
  Platform::setResidentBytesOverride(1288490189LL);  // the screenshot harness fixes it
  CHECK(Platform::residentBytes() == 1288490189LL);
  Platform::setResidentBytesOverride(-1);
  CHECK(Platform::residentBytes() != 1288490189LL);
}
