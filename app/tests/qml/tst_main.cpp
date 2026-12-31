// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Qt Quick Test runner of app/tests/qml (WI-1.450). The tests use the same QML module as ovt-studio, with the
// settings directory redirected to a temporary one so they never touch the user's settings.json.

#include <QtQml/qqml.h>
#include <QtQuickTest/quicktest.h>
#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <QtEndian>
#include <QtGlobal>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "demux/mp4_fixture.h"
#include "models/analysis_host.h"
#include "models/container_tree_model.h"
#include "models/diagnostics_model.h"
#include "models/frame_analysis_store.h"
#include "models/hex_model.h"
#include "models/jobs_model.h"
#include "models/selection_model.h"
#include "models/stream_index_model.h"
#include "ovt/container.h"
#include "ovt/io.h"
#include "ovt_model_generated.h"
#include "platform/platform.h"
#include "project.h"
#include "synthetic_index.h"

// A FrameAnalyzer that delivers a minimal FrameAnalysis, held back while `hold` is set (tst_analysis_band.qml).
class FakeAnalyzer final : public ovt::app::FrameAnalyzer {
 public:
  std::atomic<bool> hold{false};
  std::atomic<bool> with_blocks{false};     // add the small block tree of add_blocks() (tst_FrameAnalysisModel.qml)
  std::atomic<int> calls{0};                // analyses started (tst_block_samples.qml)
  std::atomic<std::uint32_t> last_mask{0};  // the plane_stage_mask of the last one

  ovt_status analyse_with_planes(int decode_index, std::uint32_t mask, ovt_Job* job,
                                 std::vector<std::uint8_t>& out) override {
    last_mask = mask;
    return analyse(decode_index, job, out);
  }

  ovt_status analyse(int decode_index, ovt_Job* job, std::vector<std::uint8_t>& out) override {
    ++calls;
    while (hold.load()) {
      if (ovt_job_is_cancelled(job) != 0) {
        return OVT_E_CANCELLED;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // A 16 x 1 cell grid whose first (decode_index % 16 + 1) cells are Intra and the rest Inter, so that the
    // Statistics charts (tst_statistics_charts.qml) change with every frame that arrives.
    ovt::fb::FrameAnalysisT fa;
    fa.schema_version = 1;
    fa.plugin_version = std::to_string(decode_index);
    fa.grid = std::make_unique<ovt::fb::CellGridT>();
    fa.grid->cells_w = 16;
    fa.grid->cells_h = 1;
    for (int i = 0; i < 16; ++i) {
      fa.grid->pred.push_back(i <= decode_index % 16 ? 1 : 2);
    }
    if (with_blocks.load()) {
      add_blocks(fa);
    }
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(ovt::fb::FrameAnalysis::Pack(builder, &fa));
    const std::span<const std::uint8_t> bytes(builder.GetBufferPointer(), builder.GetSize());
    out.assign(bytes.begin(), bytes.end());
    return OVT_OK;
  }

 private:
  static std::unique_ptr<ovt::fb::BlockT> make_block(std::uint32_t id, int parent, ovt::fb::BlockKind kind, int x,
                                                     int y, int w, int h, std::vector<std::uint32_t> children) {
    auto block = std::make_unique<ovt::fb::BlockT>();
    block->id = id;
    block->parent = parent;
    block->kind = kind;
    block->rect = std::make_unique<ovt::fb::Rect>(x, y, w, h);
    block->children = std::move(children);
    return block;
  }

  // CTU 0 (64x64) > CU 1 (32x32 at 0,0; HevcCu ext), CU 2 (32x32 at 32,0; no ext) and CU 3 (64x32 at 0,32).
  static void add_blocks(ovt::fb::FrameAnalysisT& fa) {
    fa.blocks.push_back(make_block(0, -1, ovt::fb::BlockKind::CTU, 0, 0, 64, 64, {1, 2, 3}));
    auto cu = make_block(1, 0, ovt::fb::BlockKind::CU, 0, 0, 32, 32, {});
    cu->pred = ovt::fb::PredKind::Inter;
    cu->qp = 27;
    cu->bits_x8 = 800;
    cu->ext_type = "HevcCu";
    ovt::fb::HevcCuT ext;
    ext.CtDepth = 1;
    ext.log2CbSize = 5;
    ext.part_mode = ovt::fb::HevcPartMode::PART_2Nx2N;
    ext.QpY = 27;
    flatbuffers::FlatBufferBuilder builder;
    builder.Finish(ovt::fb::HevcCu::Pack(builder, &ext));
    const std::span<const std::uint8_t> packed(builder.GetBufferPointer(), builder.GetSize());
    cu->ext.assign(packed.begin(), packed.end());
    fa.blocks.push_back(std::move(cu));
    fa.blocks.push_back(make_block(2, 0, ovt::fb::BlockKind::CU, 32, 0, 32, 32, {}));
    fa.blocks.push_back(make_block(3, 0, ovt::fb::BlockKind::CU, 0, 32, 64, 32, {}));
  }
};

// The low byte of splitmix64(offset): it never repeats with a period a cut-down offset could alias (#1548 review R1),
// so a read that drops the offset's high bits returns different bytes.
namespace {
std::uint8_t generated_byte(std::uint64_t offset) {
  std::uint64_t z = offset + 0x9E3779B97F4A7C15ULL;
  z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
  return static_cast<std::uint8_t>((z ^ (z >> 31U)) & 0xFFU);
}
}  // namespace

class GeneratedByteSource final : public ovt::app::ByteSource {
 public:
  explicit GeneratedByteSource(std::uint64_t size) : size_(size) {}
  [[nodiscard]] std::uint64_t size() const override { return size_; }
  [[nodiscard]] std::size_t read(std::uint64_t offset, std::uint8_t* dst, std::size_t len) const override {
    if (offset >= size_) {
      return 0;
    }
    const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(len, size_ - offset));
    const std::span<std::uint8_t> out(dst, n);
    for (std::size_t i = 0; i < n; ++i) {
      out[i] = generated_byte(offset + i);
    }
    return n;
  }

 private:
  std::uint64_t size_;
};

class Setup : public QObject {
  Q_OBJECT

 public Q_SLOTS:
  void qmlEngineAvailable(QQmlEngine* engine) {
    using namespace ovt::app;
    using namespace ovt::app::testing;
    engine->addImageProvider(QStringLiteral("rawpreview"), new RawPreviewProvider);
    // The Timeline tests (tst_timeline.qml) need an index: 300 frames, 60 fps in a 90 kHz time base, a GOP of 60.
    index_model_.setIndex(StreamIndexHandle::adopt(build_index(gop60(300, 1500), 1, 90000)));
    engine_ = engine;
    engine->rootContext()->setContextProperty(QStringLiteral("testIndex"), &index_model_);
    // The Syntax panel test (tst_syntax.qml): unit 1 of a two-frame index carries an SPS-like header tree.
    syntax_model_.setIndex(StreamIndexHandle::adopt(syntax_index()));
    engine->rootContext()->setContextProperty(QStringLiteral("testSyntaxIndex"), &syntax_model_);
    // The Reference graph's DPB strip (tst_ref_graph.qml, #1617): 40 frames, each with a full 16-frame DPB.
    dpb_model_.setIndex(StreamIndexHandle::adopt(dpb_index()));
    engine->rootContext()->setContextProperty(QStringLiteral("testDpbIndex"), &dpb_model_);
    engine->rootContext()->setContextProperty(QStringLiteral("testSetup"), this);
  }

  // Called by tst_timeline.qml once the module is loaded: the Selection singleton derives unit and sample from the
  // same index.
  void attachSelection() {
    const int type_id = qmlTypeId("OvtStudio", 1, 0, "Selection");
    if (auto* selection = engine_->singletonInstance<ovt::app::SelectionModel*>(type_id)) {
      selection->setIndex(index_model_.selectionIndex());
    }
  }

  // Called by tst_android_shell.qml (#1884): a key press and release sent to `window` (a Window other than the
  // TestCase's, where keyClick() sends). False when `window` is not a window.
  bool keyClickIn(QObject* window, int key) {  // NOLINT(readability-convert-member-functions-to-static)
    auto* target = qobject_cast<QWindow*>(window);
    if (target == nullptr) {
      return false;
    }
    QTest::keyClick(target, static_cast<Qt::Key>(key));
    return true;
  }

  // Called by tst_HexViewModel.qml: gives the panel's HexModel a generated file of `size` bytes (2 GiB and more).
  // A slot QML calls on the testSetup object, so it cannot be static.
  void openGeneratedHex(QObject* hex, qulonglong size) {  // NOLINT(readability-convert-member-functions-to-static)
    if (auto* model = qobject_cast<ovt::app::HexModel*>(hex)) {
      model->setSource(std::make_shared<GeneratedByteSource>(size));
    }
  }

  // The byte that openGeneratedHex's source holds at `offset`.
  int generatedByte(qulonglong offset) const {  // NOLINT(readability-convert-member-functions-to-static)
    return generated_byte(offset);
  }

  // Called by tst_TimelineModel.qml: a 100 000-frame index (GOP 60) whose inter frames are reordered in pairs, so
  // display and decode order differ. Built once and kept for every engine of the run.
  QObject* largeIndex() {
    if (large_index_ == nullptr) {
      using namespace ovt::app::testing;
      std::vector<SyntheticFrame> frames = gop60(100000, 1500);
      for (std::size_t i = 1; i + 1 < frames.size(); i += 2) {
        if (i % 60 != 59) {
          std::swap(frames[i].pts, frames[i + 1].pts);
        }
      }
      large_index_ = std::make_unique<ovt::app::StreamIndexModel>();
      large_index_->setIndex(ovt::app::StreamIndexHandle::adopt(build_index(frames, 1, 90000)));
      QQmlEngine::setObjectOwnership(large_index_.get(), QQmlEngine::CppOwnership);
    }
    return large_index_.get();
  }

  // Called by tst_SpecRefPopup.qml: one Errors-tab row, with or without a spec_ref (DiagnosticsModel::addGui has none).
  void setDiagnostics(const QStringList& spec_refs) {
    const int type_id = qmlTypeId("OvtStudio", 1, 0, "DiagnosticsModel");
    auto* model = engine_->singletonInstance<ovt::app::DiagnosticsModel*>(type_id);
    if (model == nullptr) {
      return;
    }
    std::vector<ovt::app::DiagnosticEntry> entries;
    for (qsizetype i = 0; i < spec_refs.size(); ++i) {
      ovt::app::DiagnosticEntry entry;
      entry.severity = ovt::app::DiagSeverity::Error;
      entry.code = QStringLiteral("SYN-H264-%1").arg(i + 1, 4, 10, QLatin1Char('0'));
      entry.message = QStringLiteral("test row %1").arg(i);
      entry.spec_ref = spec_refs.at(i);
      entries.push_back(entry);
    }
    model->setSource(QStringLiteral("test/specref"), std::move(entries));
  }

  // Called by tst_analysis_band.qml: gives the Picture panel an analysis store over a fake analyzer; `hold` keeps
  // the first job running until releaseAnalysis().
  void attachAnalysis(bool hold) {
    analyzer_.hold = hold;
    analyzer_.calls = 0;
    analyzer_.last_mask = 0;
    const int jobs_id = qmlTypeId("OvtStudio", 1, 0, "JobsModel");
    const int host_id = qmlTypeId("OvtStudio", 1, 0, "AnalysisHost");
    auto* jobs = engine_->singletonInstance<ovt::app::JobsModel*>(jobs_id);
    if (auto* host = engine_->singletonInstance<ovt::app::AnalysisHost*>(host_id)) {
      host->attach(jobs, &analyzer_, QStringLiteral("test/analysis"));
    }
  }
  void releaseAnalysis() { analyzer_.hold = false; }
  // Called by tst_FrameAnalysisModel.qml: attachAnalysis(false) over an analyzer that also delivers a block tree.
  void attachBlockAnalysis() {
    analyzer_.with_blocks = true;
    attachAnalysis(false);
  }
  int analysisCalls() const { return analyzer_.calls; }
  int lastPlaneMask() const { return static_cast<int>(analyzer_.last_mask.load()); }
  // Called by tst_block_samples.qml: the store of the B side (Dual view), over its own fake analyzer.
  QObject* attachBStore() {
    const int jobs_id = qmlTypeId("OvtStudio", 1, 0, "JobsModel");
    auto* jobs = engine_->singletonInstance<ovt::app::JobsModel*>(jobs_id);
    b_store_ = std::make_unique<ovt::app::FrameAnalysisStore>(jobs, &b_analyzer_, QStringLiteral("test/analysis-b"));
    QQmlEngine::setObjectOwnership(b_store_.get(), QQmlEngine::CppOwnership);
    return b_store_.get();
  }
  void detachAnalysis() {
    b_store_.reset();
    analyzer_.hold = false;
    analyzer_.with_blocks = false;
    const int jobs_id = qmlTypeId("OvtStudio", 1, 0, "JobsModel");
    const int host_id = qmlTypeId("OvtStudio", 1, 0, "AnalysisHost");
    if (auto* host = engine_->singletonInstance<ovt::app::AnalysisHost*>(host_id)) {
      host->detach();
    }
    if (auto* jobs = engine_->singletonInstance<ovt::app::JobsModel*>(jobs_id)) {
      jobs->cancelOwner(QStringLiteral("test/analysis"));
    }
  }

  // Called by tst_android_shell.qml (WI-A.452c): a path in the test's scratch directory, and what a file there holds.
  QString scratchPath(const QString& name) const { return config_dir_.filePath(name); }  // NOLINT(*-static)
  QString readTextFile(const QString& path) const {  // NOLINT(readability-convert-member-functions-to-static)
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? QString::fromUtf8(in.readAll()) : QString();
  }

  // Called by tst_more_sheet.qml (WI-A.463): a job that runs until it is cancelled or stopJobWaiting() is called, so
  // the Jobs rows show a running job with a Cancel button. QML has no way to enqueue a job of its own.
  // The job ends at cancel(), at stopJobWaiting() (tst_more_sheet.qml's cleanup() calls it after every test function, a
  // failed one too) or when the engine's destruction deletes the JobsModel, which cancels its jobs and waits a bounded
  // time.
  void startWaitingJob(const QString& name) {
    auto* jobs = jobsModel();
    if (jobs == nullptr) {
      return;
    }
    job_stop_->store(false);
    jobs->enqueue(name, [stop = job_stop_](ovt::app::JobContext& ctx) {
      while (!ctx.cancelled() && !stop->load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return OVT_E_CANCELLED;
    });
  }
  // Ends every waiting job at once, cancelled or not; a test that fails halfway calls it from cleanup().
  void stopJobWaiting() { job_stop_->store(true); }

  // Called by tst_diagnostics_panel.qml (WI-1.453b): the in-tree h264_frag.mp4 cut off in the middle of its last mdat
  // with a stray 4-byte tail or, with `text` set, a text file named .mp4 that the core refuses. Returns its path.
  QString writeMp4(const QString& name, bool text) {
    QFile out(config_dir_.filePath(name));
    if (!out.open(QIODevice::WriteOnly)) {
      return {};
    }
    if (text) {
      out.write("this is not a media file\n");
      return out.fileName();
    }
    QFile in(QStringLiteral(OVT_TEST_SOURCE_DIR "/core/tests/data/container_stream/h264_frag.mp4"));
    if (!in.open(QIODevice::ReadOnly)) {
      return {};
    }
    QByteArray bytes = in.readAll();
    qsizetype cut = -1;
    for (qsizetype pos = 0; pos + 8 <= bytes.size();) {
      const auto size = static_cast<qsizetype>(qFromBigEndian<quint32>(bytes.mid(pos, 4).constData()));
      if (bytes.mid(pos + 4, 4) == "mdat") {
        cut = pos + 8 + (size - 8) / 2;
      }
      pos += size;
    }
    bytes.truncate(cut);
    bytes.append(QByteArray(4, '\0'));
    out.write(bytes);
    return out.fileName();
  }

  // Called by tst_file_menu.qml (WI-1.454c AT2): a relaunch is a fresh shell, a second QQmlApplicationEngine with its
  // own singletons (Project, RecentFiles, Settings, ...) loading Main.qml as main.cpp does, over the same config
  // directory. The test engine never holds the shell's objects: Qt 6.8's garbage collector then crashes once the
  // shell's engine is gone (marking compilation units of the deleted engine), so the shell is driven from here.
  // `initial_file` is the command line's file (Main.initialFile), e.g. a project (WI-1.454d).
  bool launchShell(const QString& initial_file = QString()) {
    shell_engine_ = std::make_unique<QQmlApplicationEngine>();
    shell_engine_->addImageProvider(QStringLiteral("rawpreview"), new ovt::app::RawPreviewProvider);
    if (auto* project = singleton<ovt::app::Project>(shell_engine_.get(), "Project")) {
      project->setAutosaveIntervalMs(kNoAutosaveMs);
    }
    shell_engine_->setInitialProperties(
        {{QStringLiteral("title"), QStringLiteral("OVT Studio")}, {QStringLiteral("initialFile"), initial_file}});
    shell_engine_->load(QUrl(QStringLiteral("qrc:/qt/qml/OvtStudio/Main.qml")));
    return !shell_engine_->rootObjects().isEmpty();
  }
  // The relaunched shell's Bookmarks.bookmarkCount, or -1 without a shell.
  int shellBookmarkCount() const {
    auto* bookmarks = shell_engine_ != nullptr ? singleton<QObject>(shell_engine_.get(), "Bookmarks") : nullptr;
    return bookmarks == nullptr ? -1 : bookmarks->property("bookmarkCount").toInt();
  }
  // Whether the relaunched shell shows its recovery prompt, and the prompt's choice (Recover or Discard).
  bool shellRecoveryShown() const {
    const QObject* prompt = shellRecoveryPrompt();
    return prompt != nullptr && prompt->property("opened").toBool();
  }
  // Presses Escape in the relaunched shell's window (the recovery prompt dismissed without a choice, D2 on WI-1.454e).
  void shellPressEscape() const {
    if (shell_engine_ == nullptr || shell_engine_->rootObjects().isEmpty()) {
      return;
    }
    if (auto* window = qobject_cast<QQuickWindow*>(shell_engine_->rootObjects().constFirst())) {
      // A window shortcut fires only in the focus window: the test's own window has it until the shell's is active.
      window->requestActivate();
      if (!QTest::qWaitForWindowActive(window)) {
        qWarning("the relaunched shell's window did not become active");
      }
      QTest::keyClick(window, Qt::Key_Escape);
    }
  }
  void shellChooseRecovery(bool recover) const {
    if (QObject* prompt = shellRecoveryPrompt()) {
      QMetaObject::invokeMethod(prompt, "choose", Q_ARG(QVariant, QVariant(recover)));
    }
  }
  // The item texts of the relaunched shell's File ▸ Open Recent, as the submenu shows them when it opens.
  QStringList shellRecentTitles() const {
    QStringList titles;
    QObject* recent = shellRecentMenu();
    if (recent == nullptr) {
      return titles;
    }
    QMetaObject::invokeMethod(recent, "aboutToShow");
    const int count = recent->property("count").toInt();
    for (int i = 0; i < count; ++i) {
      QQuickItem* item = nullptr;
      QMetaObject::invokeMethod(recent, "itemAt", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, i));
      titles.push_back(item != nullptr ? item->property("text").toString() : QString());
    }
    return titles;
  }
  // Triggers an action of the relaunched shell (Actions.trigger), e.g. an Open Recent entry.
  void shellTrigger(const QString& id) const {
    if (QObject* actions = shellActions()) {
      QMetaObject::invokeMethod(actions, "trigger", Q_ARG(QVariant, QVariant(id)));
    }
  }
  // #1866: a file the operating system hands to the relaunched shell (what main.cpp's FileOpenRelay does), and whether
  // that shell shows its "Open as" question.
  void shellOpenFromSystem(const QString& path) const {
    if (shell_engine_ != nullptr && !shell_engine_->rootObjects().isEmpty()) {
      QMetaObject::invokeMethod(shell_engine_->rootObjects().constFirst(), "openFromSystem", Q_ARG(QVariant, path));
    }
  }
  bool shellOpenAsVisible() const {
    if (shell_engine_ == nullptr || shell_engine_->rootObjects().isEmpty()) {
      return false;
    }
    const auto* dialog = shell_engine_->rootObjects().constFirst()->property("openAsDialogItem").value<QObject*>();
    return dialog != nullptr && dialog->property("visible").toBool();
  }
  // The relaunched shell's Project.fileCount (its singletons are not the test engine's), or -1 without a shell.
  int shellFileCount() const {
    if (shell_engine_ == nullptr) {
      return -1;
    }
    const int type_id = qmlTypeId("OvtStudio", 1, 0, "Project");
    const auto* project = shell_engine_->singletonInstance<ovt::app::Project*>(type_id);
    return project == nullptr ? -1 : project->fileCount();
  }
  // The relaunched shell's Project.files (plain maps) and activeFile, a property of the recovery prompt, and
  // autosaveNow()
  // (#1388: suspended while the prompt is open).
  [[nodiscard]] QVariantList shellFiles() const {
    const auto* project =
        shell_engine_ != nullptr ? singleton<ovt::app::Project>(shell_engine_.get(), "Project") : nullptr;
    return project == nullptr ? QVariantList() : project->fileList();
  }
  [[nodiscard]] QString shellActiveFile() const {
    const auto* project =
        shell_engine_ != nullptr ? singleton<ovt::app::Project>(shell_engine_.get(), "Project") : nullptr;
    return project == nullptr ? QString() : project->activeFile();
  }
  [[nodiscard]] bool shellAutosaveNow() const {
    auto* project = shell_engine_ != nullptr ? singleton<ovt::app::Project>(shell_engine_.get(), "Project") : nullptr;
    return project != nullptr && project->autosaveNow();
  }
  // SHA-256 of a file's bytes, hex ("" when it cannot be read): the autosave on offer stays as it was (#1388).
  // NOLINTNEXTLINE(readability-convert-member-functions-to-static): a slot (QML calls it through the meta-object)
  [[nodiscard]] QString fileDigest(const QString& path) const {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
      return {};
    }
    return QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
  }
  [[nodiscard]] QVariant shellRecoveryProperty(const QString& name) const {
    const QObject* prompt = shellRecoveryPrompt();
    return prompt != nullptr ? prompt->property(name.toUtf8().constData()) : QVariant();
  }
  // Shuts the relaunched shell down the way the tests leave a file between cases: its files close (their sessions
  // stop) and its jobs finish or cancel before the engine and its singletons go, so that no worker or queued call
  // of the shell's file reaches a deleted object after the test moves on.
  void closeShell() {
    if (shell_engine_ == nullptr) {
      return;
    }
    if (auto* project = shell_engine_->singletonInstance<ovt::app::Project*>(qmlTypeId("OvtStudio", 1, 0, "Project"))) {
      project->closeAll();
    }
    if (auto* jobs =
            shell_engine_->singletonInstance<ovt::app::JobsModel*>(qmlTypeId("OvtStudio", 1, 0, "JobsModel"))) {
      jobs->cancelAll();
      const QDeadlineTimer deadline(10000);
      while (jobs->activeCount() > 0 && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      }
    }
    QCoreApplication::processEvents();
    shell_engine_.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }

  // Called by tst_file_menu.qml (WI-1.454c): the content item of the visible popup window, or null. From Qt 6.8,
  // Qt's Qt Quick file dialog is a Popup.Window and shows in a QQuickPopupWindow of its own rather than in the
  // window's overlay, where QML cannot reach it.
  // A slot (QML calls it through the meta-object), so it cannot be static.
  QQuickItem* popupWindowContent() const {  // NOLINT(readability-convert-member-functions-to-static)
    for (QWindow* window : QGuiApplication::topLevelWindows()) {
      auto* quick = qobject_cast<QQuickWindow*>(window);
      if (quick != nullptr && quick->isVisible() && quick->inherits("QQuickPopupWindow")) {
        return quick->contentItem();
      }
    }
    return nullptr;
  }

  // Called by tst_container.qml: the Container panel's model over the core's tree of a small MP4 (ftyp, mdat, moov
  // with one avc1 track; core/tests/demux/mp4_fixture.h), written once to the test profile directory.
  bool openContainer(QObject* model) {
    auto* tree = qobject_cast<ovt::app::ContainerTreeModel*>(model);
    if (tree == nullptr || !config_dir_.isValid()) {
      return false;
    }
    if (container_ == nullptr) {
      const auto mp4 = ovt::test::demux_fixture::make_mp4();
      QFile out(config_dir_.filePath(QStringLiteral("container.mp4")));
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes as chars
      if (!out.open(QIODevice::WriteOnly) ||
          out.write(reinterpret_cast<const char*>(mp4.bytes.data()), static_cast<qint64>(mp4.bytes.size())) !=
              static_cast<qint64>(mp4.bytes.size())) {
        return false;
      }
      out.close();
      if (ovt_file_open(out.fileName().toUtf8().constData(), &file_) != OVT_OK ||
          ovt_container_open(file_, &container_) != OVT_OK) {
        return false;
      }
      source_ = std::make_shared<ovt::app::ContainerGuard>(container_);
    }
    tree->setSource(source_);
    return true;
  }

  // Called by tst_file_switch.qml (WI-1.454e): the export temporary files ("*.part") left in `dir`, none expected.
  // NOLINTNEXTLINE(readability-convert-member-functions-to-static): a slot (QML calls it through the meta-object)
  [[nodiscard]] QStringList partFiles(const QString& dir) const {
    return QDir(dir).entryList({QStringLiteral("*.part")}, QDir::Files | QDir::Hidden);
  }

  void cleanupTestCase() {
    if (source_ != nullptr) {
      source_->invalidate();
    }
    ovt_container_close(std::exchange(container_, nullptr));
    ovt_file_close(std::exchange(file_, nullptr));
  }

  void applicationAvailable() {
    if (config_dir_.isValid()) {
      qputenv("OVT_CONFIG_DIR", config_dir_.path().toLocal8Bit());
    }
    // tst_file_menu.qml reads recent_files.json from the config directory (WI-1.454c).
    qputenv("QML_XHR_ALLOW_FILE_READ", "1");
    // A fresh profile: decide first-run now, before any test writes settings.json (WI-1.464).
    static_cast<void>(ovt::app::Platform::isFirstRun());
    ovt::app::Platform::selectGraphicsApi();
    // As in main.cpp: the default style on macOS is the native one, whose menus have no content item.
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
    ovt::app::Platform::applyAppFont();
  }

 private:
  // Autosave stays off in a relaunched shell (its timer would write the autosave the next shell then offers); the
  // tests that need one call autosaveNow(). The test engine's own Project keeps the 60 s default, which the QML
  // runner's 60 s ctest timeout never reaches.
  static constexpr int kNoAutosaveMs = 24 * 60 * 60 * 1000;

  template <typename T>
  static T* singleton(QQmlEngine* engine, const char* name) {
    return engine->singletonInstance<T*>(qmlTypeId("OvtStudio", 1, 0, name));
  }
  [[nodiscard]] QObject* shellRecoveryPrompt() const {
    if (shell_engine_ == nullptr || shell_engine_->rootObjects().isEmpty()) {
      return nullptr;
    }
    return shell_engine_->rootObjects().constFirst()->property("recoveryItem").value<QObject*>();
  }
  [[nodiscard]] QObject* shellActions() const {
    if (shell_engine_ == nullptr || shell_engine_->rootObjects().isEmpty()) {
      return nullptr;
    }
    auto* menu_bar = shell_engine_->rootObjects().constFirst()->property("menuBar").value<QObject*>();
    return menu_bar != nullptr ? menu_bar->property("actions").value<QObject*>() : nullptr;
  }
  [[nodiscard]] QObject* shellRecentMenu() const {
    if (shell_engine_ == nullptr || shell_engine_->rootObjects().isEmpty()) {
      return nullptr;
    }
    auto* menu_bar = shell_engine_->rootObjects().constFirst()->property("menuBar").value<QObject*>();
    const QQmlListReference menus(menu_bar, "menus");
    QObject* file = menus.isValid() && menus.count() > 0 ? menus.at(0) : nullptr;
    if (file == nullptr) {
      return nullptr;
    }
    const int count = file->property("count").toInt();
    for (int i = 0; i < count; ++i) {
      QQuickItem* item = nullptr;
      QMetaObject::invokeMethod(file, "itemAt", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, i));
      auto* sub = item != nullptr ? item->property("subMenu").value<QObject*>() : nullptr;
      if (sub != nullptr && sub->property("title").toString() == QStringLiteral("Open Recent")) {
        return sub;
      }
    }
    return nullptr;
  }

  static std::vector<std::uint8_t> dpb_index() {
    using namespace ovt::fb;
    constexpr int kFrames = 40;
    constexpr int kDpb = 16;
    const std::vector<std::uint8_t> bytes =
        ovt::app::testing::build_index(ovt::app::testing::gop60(kFrames, 1500), 1, 90000);
    std::unique_ptr<StreamIndexT> index(flatbuffers::GetRoot<StreamIndex>(bytes.data())->UnPack());
    for (int i = 0; i < kFrames; ++i) {
      auto& dpb = index->frames[static_cast<std::size_t>(i)]->dpb_after;
      for (int f = std::max(0, i - kDpb + 1); f <= i; ++f) {
        dpb.push_back(f);
      }
    }
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(StreamIndex::Pack(fbb, index.get()));
    const auto span = fbb.GetBufferSpan();
    return {span.begin(), span.end()};
  }

  static std::vector<std::uint8_t> syntax_index() {
    using namespace ovt::fb;
    const std::vector<std::uint8_t> bytes = ovt::app::testing::build_index(ovt::app::testing::gop60(2, 1500), 1, 90000);
    std::unique_ptr<StreamIndexT> index(flatbuffers::GetRoot<StreamIndex>(bytes.data())->UnPack());
    auto leaf = [](const char* name, std::uint64_t value, std::uint64_t bit, std::uint32_t len) {
      auto n = std::make_unique<SyntaxNodeT>();
      n->name = name;
      n->kind = SyntaxValueKind::UInt;
      n->uvalue = value;
      n->descriptor = "ue(v)";
      n->spec_ref = "H.264 7.3.2.1.1";
      n->span = std::make_unique<BitSpan>(bit, len);
      return n;
    };
    auto root = std::make_unique<SyntaxNodeT>();
    root->name = "seq_parameter_set_data";
    root->span = std::make_unique<BitSpan>(8, 64);
    root->children.push_back(leaf("seq_parameter_set_id", 0, 32, 1));
    root->children.push_back(leaf("chroma_format_idc", 1, 33, 3));
    root->children.push_back(leaf("log2_max_frame_num_minus4", 0, 36, 1));
    root->children.push_back(leaf("log2_max_pic_order_cnt_lsb_minus4", 2, 37, 5));
    index->units[1]->header = std::move(root);
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(StreamIndex::Pack(fbb, index.get()));
    const auto span = fbb.GetBufferSpan();
    return {span.begin(), span.end()};
  }

  ovt::app::JobsModel* jobsModel() {
    const int jobs_id = qmlTypeId("OvtStudio", 1, 0, "JobsModel");
    return engine_->singletonInstance<ovt::app::JobsModel*>(jobs_id);
  }

  // The stop flag of the waiting jobs; shared with their bodies, which can outlive this object at shutdown.
  std::shared_ptr<std::atomic<bool>> job_stop_ = std::make_shared<std::atomic<bool>>(false);
  FakeAnalyzer analyzer_;
  FakeAnalyzer b_analyzer_;
  std::unique_ptr<ovt::app::FrameAnalysisStore> b_store_;
  QTemporaryDir config_dir_;
  ovt_File* file_ = nullptr;
  ovt_Container* container_ = nullptr;
  std::shared_ptr<ovt::app::ContainerGuard> source_;
  QQmlEngine* engine_ = nullptr;
  std::unique_ptr<QQmlApplicationEngine> shell_engine_;  // the relaunched shell of tst_file_menu.qml
  ovt::app::StreamIndexModel index_model_;
  ovt::app::StreamIndexModel syntax_model_;
  ovt::app::StreamIndexModel dpb_model_;
  std::unique_ptr<ovt::app::StreamIndexModel> large_index_;  // tst_TimelineModel.qml
};

QUICK_TEST_MAIN_WITH_SETUP(tst_main, Setup)

#include "tst_main.moc"
