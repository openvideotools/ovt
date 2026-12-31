// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The project model of chapter 11 §11.2.6 (WI-1.454): the files of a session with their roles, the `.ovtproj`
// JSON document (schema docs/spec/schemas/ovtproj.schema.json), relative paths, autosave and recovery, the recent
// files list (FR-GUI-027) and the raw-YUV format model behind the Raw format dialog (§11.8).
//
// Project records the files and emits fileOpened(id) / fileClosing(id); StreamSessions (stream_session.h, WI-2.490)
// owns the container -> track choice -> index job -> analysis session chain of each file on those signals.

#ifndef OVT_APP_PROJECT_H
#define OVT_APP_PROJECT_H

#include <QtQml/qqmlregistration.h>
#include <QDateTime>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QQuickImageProvider>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace ovt::app {

class DualViewController;
class OverlayModes;

enum class FileRole : std::uint8_t { Single, Reference, Distorted };

[[nodiscard]] QString roleName(FileRole role);
[[nodiscard]] std::optional<FileRole> roleFromName(const QString& name);

// The "raw_format" object of a file entry (only for raw YUV).
struct RawFormat {
  int width = 0;
  int height = 0;
  QString chroma_format = QStringLiteral("420");  // "400", "420", "422" or "444"
  int bit_depth = 8;
  double fps = 25.0;
  QJsonObject color;  // H.273 codes, passed through

  // Bytes of one frame, 0 when the format is unusable.
  [[nodiscard]] std::uint64_t frameSize() const;
  // The core's explicit raw format, "WxH:pix_fmt:fps" (chapter 08 §8.6.6), for ovt_container_open_format; empty when
  // the format is unusable.
  [[nodiscard]] QString coreFormatString() const;
  [[nodiscard]] QJsonObject toJson() const;
  static RawFormat fromJson(const QJsonObject& object);
  friend bool operator==(const RawFormat&, const RawFormat&) = default;
};

// The name shown for a `content://` document (WI-A.452b): the provider's display name once
// the Android shell has reported it (setUriDisplayName), else the URI's last path segment, percent-decoded. For any
// other path, the file name.
void setUriDisplayName(const QString& uri, const QString& name);
[[nodiscard]] QString uriDisplayName(const QString& path);

struct ProjectFile {
  QString id;    // "f<number>"
  QString path;  // absolute file path or content:// URI in memory; relative on disk when possible
  FileRole role = FileRole::Single;
  int track_index = 0;
  QString source_hash;
  std::optional<RawFormat> raw_format;
  QString error_code;  // "GUI-PROJ-0003" when the file is missing, else empty
  QString error_message;
  friend bool operator==(const ProjectFile&, const ProjectFile&) = default;
};

struct ProjectDiagnostic {
  QString code;
  QString severity;  // "Warning" or "Error"
  QString message;
};

// What the "Open as" dialog of §11.8 decided for the second file.
enum class OpenAs : std::uint8_t { Replace, Reference, Distorted };

class Project : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(QString path READ path NOTIFY pathChanged)
  Q_PROPERTY(QString name READ name NOTIFY pathChanged)
  Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
  Q_PROPERTY(int fileCount READ fileCount NOTIFY filesChanged)
  Q_PROPERTY(QString activeFile READ activeFile WRITE setActiveFile NOTIFY filesChanged)
  Q_PROPERTY(QVariantList files READ fileList NOTIFY filesChanged)
  Q_PROPERTY(QString diagnosticCode READ diagnosticCode NOTIFY diagnosticsChanged)
  Q_PROPERTY(QString diagnosticMessage READ diagnosticMessage NOTIFY diagnosticsChanged)

 public:
  enum Choice : std::uint8_t { Replace, Reference, Distorted };
  Q_ENUM(Choice)

  // For QML: the directory of Platform::configDir() (autosave of an unsaved project lives there).
  Project();
  explicit Project(QString config_dir, QObject* parent = nullptr);

  [[nodiscard]] QString path() const { return path_; }
  [[nodiscard]] QString name() const;
  [[nodiscard]] bool dirty() const { return dirty_; }
  [[nodiscard]] int fileCount() const { return static_cast<int>(files_.size()); }
  [[nodiscard]] QString activeFile() const { return active_file_; }
  void setActiveFile(const QString& id);
  [[nodiscard]] QVariantList fileList() const;
  [[nodiscard]] const QVector<ProjectFile>& files() const { return files_; }
  [[nodiscard]] const ProjectFile* file(const QString& id) const;
  [[nodiscard]] const QVector<ProjectDiagnostic>& diagnostics() const { return diagnostics_; }
  [[nodiscard]] QString diagnosticCode() const;
  [[nodiscard]] QString diagnosticMessage() const;

  // Adds a file and returns its id (the first becomes active). `path` is a file path or a content:// URI.
  QString addFile(const QString& path, FileRole role, int track_index = 0, std::optional<RawFormat> raw = {});
  Q_INVOKABLE bool removeFile(const QString& id);
  Q_INVOKABLE bool setRole(const QString& id, const QString& role);
  Q_INVOKABLE bool setTrackIndex(const QString& id, int track_index);
  // Records the StreamIndex.source_hash of a file; a stored hash that differs raises GUI-PROJ-0001.
  Q_INVOKABLE void noteSourceHash(const QString& id, const QString& hex);
  // Puts a file in the error state of §11.7 (the file chip shows `code`; the project stays open) and raises it.
  void setFileError(const QString& id, const QString& code, const QString& message);

  // The entry points of the open flow. openFile opens the first file; with a file already open it emits
  // secondFileRequested (the Open-as dialog) instead. openAs applies the dialog's choice (New window is not a
  // project operation: the caller starts another process). openReference is Ctrl+Shift+O (compare slot B).
  Q_INVOKABLE void openFile(const QString& path_or_url);
  // Whether the file (a path or a file URL) is already one of the project's files (#1866: an open request for it).
  Q_INVOKABLE [[nodiscard]] bool isOpen(const QString& path_or_url) const;
  // Android (WI-A.452b): opens a document the Storage Access Framework handed over, by URI, under its display name.
  Q_INVOKABLE void openDocument(const QString& uri, const QString& display_name);
  Q_INVOKABLE void openReference(const QString& path_or_url);
  Q_INVOKABLE void openAs(const QString& path_or_url, int choice);
  // Adds a raw YUV file with the format chosen in the Raw format dialog (first file: single; else distorted).
  Q_INVOKABLE void addRaw(const QString& path, int width, int height, const QString& chroma, int bit_depth, double fps);
  // "New window": starts another instance of this program on `path`, or on no file when `path` is empty (File ▸ New
  // Window, WI-1.454d). Desktop only; false elsewhere.
  Q_INVOKABLE static bool launchNewWindow(const QString& path_or_url);
  // How launchNewWindow starts the process: QProcess::startDetached unless a test installs its own (an empty function
  // restores the default).
  using WindowLauncher = std::function<bool(const QString& program, const QStringList& arguments)>;
  static void setWindowLauncher(WindowLauncher launcher);
  Q_INVOKABLE void closeAll();

  // The sections the panels own: "layout", "panel_state", "view" (objects), "bookmarks", "comments",
  // "metrics_jobs" (arrays). Any other name is kept as an unknown key.
  [[nodiscard]] QJsonValue section(const QString& name) const;
  void setSection(const QString& name, const QJsonValue& value);

  // The `panel_state` registry (§11.2.6, WI-2.491): a panel registers the name of its section and how it writes and
  // reads it. document() writes every registered section into "panel_state" (sections nobody registered are kept
  // unchanged); a load hands each registered panel its section, or an empty object (its defaults) when the file has
  // none, and a panel that registers later gets what the project already holds. Registering again replaces.
  using PanelStateWriter = std::function<QJsonObject()>;
  using PanelStateReader = std::function<void(const QJsonObject&)>;
  // `owner` is the panel behind the section; unregisterPanelState with an owner removes the entry only while that
  // panel still owns the name (a newer panel that registered the same name stays).
  void registerPanelState(const QString& name, PanelStateWriter write, PanelStateReader read,
                          const QObject* owner = nullptr);
  void unregisterPanelState(const QString& name, const QObject* owner = nullptr);
  // The "panel_state" object as document() writes it (for the QML tests).
  Q_INVOKABLE [[nodiscard]] QVariantMap panelState() const;
  // A panel's state changed: the project becomes dirty when its section now differs from the stored one.
  void notePanelStateChanged(const QString& name);
  // The sections of §11.3.2 and §11.4.2: `panel_state.overlay_modes` and `panel_state.dual`. The panels outlive the
  // project's use of them (QML singletons / the Picture panel), which unregister again when destroyed.
  Q_INVOKABLE void attachOverlayModes(ovt::app::OverlayModes* modes);
  Q_INVOKABLE void attachDualView(ovt::app::DualViewController* dual);

  // The document as it will be written. `base_dir` is the directory paths are made relative to.
  [[nodiscard]] QJsonObject document(const QString& base_dir) const;
  Q_INVOKABLE bool save();
  Q_INVOKABLE bool saveAs(const QString& path);
  // Loads a project: schema failure -> GUI-PROJ-0002 and false; missing files open in error state (GUI-PROJ-0003).
  Q_INVOKABLE bool load(const QString& path);
  // True when the document passes ovtproj.schema.json; `reason` names the JSON pointer.
  static bool validate(const QJsonObject& document, QString* reason);

  // Autosave (§11.2.6): every `autosaveIntervalMs` when dirty, to <project>.ovtproj.autosave (or
  // <config>/untitled.ovtproj.autosave for an unsaved project), removed on a successful save.
  [[nodiscard]] QString autosavePath() const;
  Q_INVOKABLE bool autosaveNow();
  // The autosave the recovery prompt offers: autosavePath() when it exists, else the one set aside by
  // deferRecovery() (deferredAutosavePath()), "" when there is neither.
  [[nodiscard]] QString recoveryPath() const;
  [[nodiscard]] QString deferredAutosavePath() const { return autosavePath() + QStringLiteral(".prev"); }
  Q_INVOKABLE [[nodiscard]] bool hasRecovery() const;
  Q_INVOKABLE bool recover();
  // The recovery prompt's Discard: deletes the autosave and the one set aside, so neither is offered again.
  Q_INVOKABLE void discardRecovery() const;
  // Closing an unsaved project: deletes this session's autosave only; one set aside by deferRecovery() stays offered.
  Q_INVOKABLE void discardAutosave() const;
  // The recovery prompt dismissed with Escape (D2 on WI-1.454e): the offered autosave moves to deferredAutosavePath(),
  // where the next start offers it again, so autosaving can resume without overwriting it. It goes once recover() has
  // read it and the result is saved or autosaved; a save without recovering it leaves it offered.
  Q_INVOKABLE [[nodiscard]] bool deferRecovery() const;
  // While the recovery prompt is open, nothing autosaves (neither the timer nor autosaveNow()), so the autosave on
  // offer is not overwritten before the user chooses (#1388).
  Q_INVOKABLE void setAutosaveSuspended(bool suspended) { autosave_suspended_ = suspended; }
  [[nodiscard]] bool autosaveSuspended() const { return autosave_suspended_; }
  // Recover with the file the app was launched with (#1388): restores the autosave, then adds `path_or_url` as the
  // Distorted file (openAs, no Open-as dialog), or as the single file when the restored project is empty. When the
  // restored project already holds two or more files (a Reference and a Distorted), no role changes: the launch file is
  // added as one more Distorted file (Q1 on WI-1.454e). A file with the same normalised path is not added again. The
  // launch file becomes the active one; the project stays dirty.
  Q_INVOKABLE bool recoverWithLaunchFile(const QString& path_or_url);
  void setAutosaveIntervalMs(int ms);

  static constexpr int kDefaultAutosaveMs = 60'000;

 Q_SIGNALS:
  void pathChanged();
  void dirtyChanged();
  void filesChanged();
  void diagnosticsChanged();
  // Every raise(): the Diagnostics panel's GUI-PROJ-* rows (WI-1.453b). `severity` is "Error" or "Warning".
  void diagnosticRaised(const QString& code, const QString& severity, const QString& message);
  // A file entered the project (also every readable file of a loaded project); its stream session opens on it.
  void fileOpened(const QString& id);
  // A file is about to leave the project (removed, replaced, closed or a project loaded over it): its stream
  // session is torn down before the entry goes.
  void fileClosing(const QString& id);
  // Several files are about to leave at once (Close All Files, closeAll(), a project loaded over this one), before
  // their fileClosing(): StreamSessions asks all their jobs to stop first (WI-1.454e).
  void filesClosing(const QStringList& ids);
  void secondFileRequested(const QString& path);

 private:
  void setDirty(bool dirty);
  void closingAll();
  void openedAll();
  void raise(const QString& code, const QString& severity, const QString& message);
  bool readDocument(const QString& path, const QString& base_dir, bool mark_clean);
  [[nodiscard]] bool write(const QString& path, const QString& base_dir) const;
  static QString normalise(const QString& path_or_url);

  struct PanelStateEntry {
    QString name;
    PanelStateWriter write;
    PanelStateReader read;
    const QObject* owner = nullptr;
  };
  [[nodiscard]] QJsonObject panelStateObject() const;
  void applyPanelState(const PanelStateEntry& entry);
  bool applying_panel_state_ = false;

  std::vector<PanelStateEntry> panel_states_;
  QString config_dir_;
  QString path_;
  QString active_file_;
  QVector<ProjectFile> files_;
  QJsonObject sections_;  // everything except files/active_file/ovtproj_version
  QDateTime created_;
  QVector<ProjectDiagnostic> diagnostics_;
  int next_id_ = 1;
  bool dirty_ = false;
  QTimer autosave_timer_;
  bool autosave_suspended_ = false;
  bool recovered_deferred_ = false;  // recover() read deferredAutosavePath(); the next autosave or save removes it
};

// The 20-entry recent files list of FR-GUI-027, kept in <config>/recent_files.json (pinned entries first).
class RecentFiles : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  Q_PROPERTY(QVariantList entries READ entries NOTIFY entriesChanged)

 public:
  static constexpr int kCapacity = 20;
  RecentFiles();
  explicit RecentFiles(const QString& config_dir, QObject* parent = nullptr);

  [[nodiscard]] QVariantList entries() const;
  Q_INVOKABLE void add(const QString& path, const QString& codec = {});
  Q_INVOKABLE void remove(const QString& path);
  Q_INVOKABLE void setPinned(const QString& path, bool pinned);
  Q_INVOKABLE void clear();
  // Feeds the list: every file that enters `project` (Project::fileOpened, which also covers the files of a loaded
  // .ovtproj and a file given on the command line) is added, except one that is in the error state. A null or
  // non-Project object does nothing; binding again replaces the previous project. On Android it only unbinds: the
  // recents there are RecentFiles.kt (WI-A.452b), and recent_files.json is neither read nor written (#1273).
  Q_INVOKABLE void bind(QObject* project);
  // Whether bind() treats the platform as Android; Platform::isAndroid() by default, set by the tests.
  void setAndroid(bool android) { android_ = android; }

 Q_SIGNALS:
  void entriesChanged();

 private:
  struct Entry {
    QString path;
    QString codec;
    QDateTime last_opened;
    bool pinned = false;
  };
  void load();
  void save() const;
  void trim();

  QString file_;
  QVector<Entry> entries_;
  QPointer<Project> project_;
  bool android_ = false;
};

// Model of the Raw format dialog (§11.8, WI-1.454 acceptance test 3): width, height, chroma format, bit depth and
// frame rate of a raw .yuv file. Every change re-checks the file size (GUI-RAW-0001) and re-renders the luma of
// frame 0 into `preview` synchronously (well inside the 200 ms budget for pictures up to 4K).
class RawFormatModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(QString path READ path WRITE setPath NOTIFY changed)
  Q_PROPERTY(int width READ width WRITE setWidth NOTIFY changed)
  Q_PROPERTY(int height READ height WRITE setHeight NOTIFY changed)
  Q_PROPERTY(QString chromaFormat READ chromaFormat WRITE setChromaFormat NOTIFY changed)
  Q_PROPERTY(int bitDepth READ bitDepth WRITE setBitDepth NOTIFY changed)
  Q_PROPERTY(double fps READ fps WRITE setFps NOTIFY changed)
  Q_PROPERTY(QString diagnosticCode READ diagnosticCode NOTIFY changed)
  Q_PROPERTY(QString diagnosticMessage READ diagnosticMessage NOTIFY changed)
  Q_PROPERTY(int frameCount READ frameCount NOTIFY changed)
  Q_PROPERTY(QString previewSource READ previewSource NOTIFY changed)

 public:
  explicit RawFormatModel(QObject* parent = nullptr);

  [[nodiscard]] QString path() const { return path_; }
  void setPath(const QString& path);
  [[nodiscard]] int width() const { return format_.width; }
  void setWidth(int width);
  [[nodiscard]] int height() const { return format_.height; }
  void setHeight(int height);
  [[nodiscard]] QString chromaFormat() const { return format_.chroma_format; }
  void setChromaFormat(const QString& chroma);
  [[nodiscard]] int bitDepth() const { return format_.bit_depth; }
  void setBitDepth(int bit_depth);
  [[nodiscard]] double fps() const { return format_.fps; }
  void setFps(double fps);
  [[nodiscard]] const RawFormat& format() const { return format_; }
  [[nodiscard]] QString diagnosticCode() const { return diagnostic_code_; }
  [[nodiscard]] QString diagnosticMessage() const { return diagnostic_message_; }
  [[nodiscard]] int frameCount() const { return frame_count_; }
  [[nodiscard]] const QImage& preview() const { return preview_; }
  // "image://rawpreview/<serial>": changes with every re-render so QML reloads the image.
  [[nodiscard]] QString previewSource() const;

  // The whole-frame size check without a model (used by the tests and the open flow).
  static QString checkSize(const RawFormat& format, std::uint64_t file_size, std::uint64_t* expected);
  // Luma of frame 0 as an 8-bit gray image; null when the file or the format is unusable.
  static QImage renderPreview(const QString& path, const RawFormat& format);

 Q_SIGNALS:
  void changed();

 private:
  void update();

  QString path_;
  RawFormat format_;
  QString diagnostic_code_;
  QString diagnostic_message_;
  int frame_count_ = 0;
  QImage preview_;
  int serial_ = 0;
};

// Serves the latest Raw-format preview as image://rawpreview/<serial> (register with
// QQmlEngine::addImageProvider("rawpreview", new RawPreviewProvider)).
class RawPreviewProvider : public QQuickImageProvider {
 public:
  RawPreviewProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
  QImage requestImage(const QString& id, QSize* size, const QSize& requested_size) override;
  static void publish(const QImage& image);
};

}  // namespace ovt::app

#endif  // OVT_APP_PROJECT_H
