// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ContainerTreeModel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460a): the Boxes tab of the Container panel. A tree of the
// file's ContainerTree with the columns fourcc · Offset · Size · Version/Flags · Description · ⚠, expanded lazily:
// opening a box that still carries CNT-0007 calls ovt_container_expand on that box only (a spinner shows while the
// job runs) and then inserts its children. `mdat` is never expanded or read (§11.3.7 Performance).
//
// The core calls run as jobs of the file's session (its JobsModel owner) under the session's ContainerGuard, so
// closing the file waits for them. A click on a box selects its bytes (Selection.setBytes) and shows its fields in the
// Field table (FieldTableModel); bytes or a container field selected elsewhere mark the deepest loaded box holding
// them, and the loaded boxes go to the session as Hex box bands (WI-1.460b). Box paths are fourccs joined by '/', with
// "[k]" (0-based) where siblings share the fourcc ("moov/trak[1]/tkhd"); "trak" == "trak[0]".

#ifndef OVT_APP_MODELS_CONTAINER_TREE_MODEL_H
#define OVT_APP_MODELS_CONTAINER_TREE_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractItemModel>
#include <QHash>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "models/diagnostics_model.h"
#include "models/edit_list_model.h"
#include "models/encryption_model.h"
#include "models/field_table_model.h"
#include "models/fragment_model.h"
#include "models/hdr_metadata_model.h"
#include "models/hex_model.h"
#include "models/jobs_model.h"
#include "models/sample_table_model.h"
#include "models/selection_model.h"
#include "ovt/container.h"
#include "ovt/status.h"
#include "ovt_container_generated.h"

namespace ovt::app {

class StreamSession;
class StreamSessions;

// The two core calls of the Boxes tab. Implementations are thread-safe (the model calls them from job threads).
class ContainerSource {
 public:
  ContainerSource() = default;
  virtual ~ContainerSource() = default;
  ContainerSource(const ContainerSource&) = delete;
  ContainerSource& operator=(const ContainerSource&) = delete;
  ContainerSource(ContainerSource&&) = delete;
  ContainerSource& operator=(ContainerSource&&) = delete;

  // A copy of the current ContainerTree FlatBuffer; empty when there is none.
  [[nodiscard]] virtual std::vector<std::uint8_t> tree() = 0;
  virtual ovt_status expand(std::uint64_t box_offset) = 0;
  // The FragmentTimeline FlatBuffer of one track (ovt_container_fragments); empty when there is none.
  [[nodiscard]] virtual std::vector<std::uint8_t> fragments(int /*track_index*/) { return {}; }
  // The SampleTable FlatBuffer of one track, every sample (ovt_container_sample_table); empty when there is none.
  [[nodiscard]] virtual std::vector<std::uint8_t> samples(int /*track_index*/) { return {}; }
  // The EditList FlatBuffer of one track (ovt_container_edit_list); empty when there is none.
  [[nodiscard]] virtual std::vector<std::uint8_t> edit_list(int /*track_index*/) { return {}; }
  // The EncryptionInfo FlatBuffer of one track, track-level summary only (ovt_container_encryption).
  [[nodiscard]] virtual std::vector<std::uint8_t> encryption(int /*track_index*/) { return {}; }
  // The HdrMetadata FlatBuffer of one track (ovt_container_hdr_metadata).
  [[nodiscard]] virtual std::vector<std::uint8_t> hdr(int /*track_index*/) { return {}; }
  // File bytes (Export box bytes); returns how many were read.
  [[nodiscard]] virtual std::size_t read(std::uint64_t /*offset*/, std::uint8_t* /*dst*/, std::size_t /*len*/) const {
    return 0;
  }
  // Validate (WI-1.460f): the DiagnosticList of ovt_container_validate_ex at Standard in `out`, or its failure status.
  // The core expands every box first, so the list carries every finding the decoders raise (WI-1.224g); `job` (may be
  // null) cancels it and receives its progress (WI-1.224h).
  virtual ovt_status validate(std::vector<std::uint8_t>& /*out*/, ovt_Job* /*job*/) { return OVT_E_UNSUPPORTED; }
  virtual ovt_status expand_all() { return OVT_E_UNSUPPORTED; }
};

// The one guard over a session's ovt_Container (§12.3.1 rule 4; #1268 review). Concurrent calls on one container handle
// are undefined except the byte service among themselves, and the buffer ovt_container_tree returns lives only until an
// expand and the next tree read, so every container call takes the exclusive lock (the byte service shares it). With
// the session's ovt_File, the Hex panel's byte reads go to ovt_file_read instead, which rule 4 allows concurrently on
// that other handle (ovt/io.h: "Thread-safe: may be called concurrently on the same handle"), under a lock of their
// own: a long container call (the first sample table of a long fragmented file, #1480) never stalls the GUI thread.
// invalidate() (the session closing) leaves an object that reads nothing, so a holder (a job, the Hex model) never
// touches a closed container or file.
class ContainerGuard final : public ContainerSource, public ByteSource {
 public:
  // `file` (nullable) is the ovt_File the container was opened on and must outlive the guard's last read.
  explicit ContainerGuard(ovt_Container* container, ovt_File* file = nullptr) : container_(container), file_(file) {}
  [[nodiscard]] std::vector<std::uint8_t> tree() override;
  ovt_status expand(std::uint64_t box_offset) override;
  [[nodiscard]] std::vector<std::uint8_t> fragments(int track_index) override;
  [[nodiscard]] std::vector<std::uint8_t> samples(int track_index) override;
  [[nodiscard]] std::vector<std::uint8_t> edit_list(int track_index) override;
  [[nodiscard]] std::vector<std::uint8_t> encryption(int track_index) override;
  [[nodiscard]] std::vector<std::uint8_t> hdr(int track_index) override;
  ovt_status validate(std::vector<std::uint8_t>& out, ovt_Job* job) override;
  ovt_status expand_all() override;
  [[nodiscard]] std::uint64_t size() const override;
  [[nodiscard]] std::size_t read(std::uint64_t offset, std::uint8_t* dst, std::size_t len) const override;
  // For another caller of ovt_container_tree (File ▸ Export ▸ Container as JSON): hold this while copying the buffer.
  [[nodiscard]] std::unique_lock<std::shared_mutex> exclusive() const { return std::unique_lock(mutex_); }
  // Waits for a call in flight; every later call returns nothing.
  void invalidate();

 private:
  mutable std::shared_mutex mutex_;
  ovt_Container* container_;
  mutable std::shared_mutex file_mutex_;  // byte reads through file_; exclusive only in invalidate()
  ovt_File* file_;
};

// One verified ContainerTree buffer; `tree` points into `bytes`, so it is only ever shared, never copied.
struct ContainerTreeSnapshot {
  std::vector<std::uint8_t> bytes;
  const fb::ContainerTree* tree = nullptr;
};
// nullptr when `bytes` is empty or does not verify as a ContainerTree.
[[nodiscard]] std::shared_ptr<const ContainerTreeSnapshot> verified_tree(std::vector<std::uint8_t> bytes);

// "ftyp", or "uuid:1a2b3c4d" (the first 4 bytes of the extended type) for a uuid box.
[[nodiscard]] QString box_display_name(const fb::BoxNode& box);
// True when the box still carries CNT-0007 (its fields and children are not decoded yet).
[[nodiscard]] bool box_unexpanded(const fb::BoxNode& box);
// The summary column: the key fields of the box and the registry description (§11.3.7 Boxes tab).
[[nodiscard]] QString box_summary(const fb::BoxNode& box);

class ContainerTreeModel : public QAbstractItemModel {
  Q_OBJECT
  QML_ELEMENT
  // The application's sessions: the model follows the active file's container. Tests use setSource() instead.
  Q_PROPERTY(QObject* sessions READ sessions WRITE set_sessions NOTIFY sessionsChanged)
  Q_PROPERTY(SelectionModel* selection READ selection WRITE set_selection NOTIFY selectionChanged)
  Q_PROPERTY(JobsModel* jobs READ jobs WRITE set_jobs NOTIFY jobsChanged)
  // "none" (no file), "loading", "ready", "elementary" (the file has no container boxes), "error".
  Q_PROPERTY(QString state READ state NOTIFY stateChanged)
  Q_PROPERTY(QString format READ format NOTIFY stateChanged)
  Q_PROPERTY(QString errorText READ error_text NOTIFY stateChanged)
  // The box the selection is in (clicked here, or the deepest loaded box holding Selection's bytes); "" for none.
  Q_PROPERTY(QString currentPath READ current_path NOTIFY currentChanged)
  Q_PROPERTY(qulonglong currentOffset READ current_offset NOTIFY currentChanged)
  Q_PROPERTY(qulonglong currentSize READ current_size NOTIFY currentChanged)
  Q_PROPERTY(qulonglong payloadOffset READ payload_offset NOTIFY currentChanged)
  Q_PROPERTY(qulonglong payloadSize READ payload_size NOTIFY currentChanged)
  // The Field table of the current box.
  Q_PROPERTY(ovt::app::FieldTableModel* fields READ fields CONSTANT)
  // The Tracks and Fragments tabs (WI-1.460c).
  Q_PROPERTY(ovt::app::TrackTableModel* tracks READ tracks CONSTANT)
  Q_PROPERTY(ovt::app::FragmentModel* fragments READ fragments CONSTANT)
  Q_PROPERTY(ovt::app::SampleTableModel* samples READ samples CONSTANT)  // WI-1.460e
  Q_PROPERTY(ovt::app::EditListModel* editList READ edit_list CONSTANT)  // WI-1.460g
  // The Encryption and HDR tabs (WI-1.460d). The HDR tab shows the HDR panel's own table for the chosen track.
  Q_PROPERTY(ovt::app::EncryptionModel* encryption READ encryption CONSTANT)
  Q_PROPERTY(ovt::app::HdrMetadataModel* hdr READ hdr CONSTANT)
  Q_PROPERTY(int hdrTrack READ hdr_track NOTIFY hdrLoaded)
  Q_PROPERTY(bool hdrLoading READ hdr_loading NOTIFY hdrLoaded)
  // Validate's findings go to this Diagnostics model (the application's), under the source "<file id>/container".
  Q_PROPERTY(ovt::app::DiagnosticsModel* diagnostics READ diagnostics WRITE set_diagnostics NOTIFY diagnosticsChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)  // an export or a validation is running

 public:
  enum Column : int { ColName = 0, ColOffset, ColSize, ColVersionFlags, ColSummary, ColDiagnostics, ColumnCount };
  Q_ENUM(Column)

  enum Role : int {
    PathRole = Qt::UserRole + 1,
    OffsetRole,      // file_span.offset (qulonglong)
    SizeRole,        // file_span.length
    UnexpandedRole,  // still carries CNT-0007; the first expand fetches the children
    PendingRole,     // the expand job is running (spinner)
    SeverityRole,    // highest diagnostic severity: -1 none, 0 Info … 3 Fatal
    DiagnosticTextRole,
    SpecRefRole,
  };
  Q_ENUM(Role)

  explicit ContainerTreeModel(QObject* parent = nullptr);
  ~ContainerTreeModel() override;
  ContainerTreeModel(const ContainerTreeModel&) = delete;
  ContainerTreeModel& operator=(const ContainerTreeModel&) = delete;
  ContainerTreeModel(ContainerTreeModel&&) = delete;
  ContainerTreeModel& operator=(ContainerTreeModel&&) = delete;

  [[nodiscard]] QObject* sessions() const;
  void set_sessions(QObject* sessions);
  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void set_selection(SelectionModel* selection);
  [[nodiscard]] JobsModel* jobs() const { return jobs_.data(); }
  void set_jobs(JobsModel* jobs);
  // The container to show and the JobsModel owner of its jobs (nullptr clears). Loads the tree (a job when `jobs`
  // is set, else at once).
  void setSource(std::shared_ptr<ContainerSource> source, const QString& owner = QString());

  [[nodiscard]] QString state() const { return state_; }
  [[nodiscard]] QString format() const;
  [[nodiscard]] QString error_text() const { return error_; }
  [[nodiscard]] QString current_path() const;
  [[nodiscard]] qulonglong current_offset() const;
  [[nodiscard]] qulonglong current_size() const;
  [[nodiscard]] qulonglong payload_offset() const;
  [[nodiscard]] qulonglong payload_size() const;
  [[nodiscard]] FieldTableModel* fields() const { return fields_; }
  [[nodiscard]] TrackTableModel* tracks() const { return tracks_; }
  [[nodiscard]] FragmentModel* fragments() const { return fragments_; }
  [[nodiscard]] SampleTableModel* samples() const { return samples_; }
  [[nodiscard]] EditListModel* edit_list() const { return edit_list_; }
  [[nodiscard]] EncryptionModel* encryption() const { return encryption_; }
  [[nodiscard]] HdrMetadataModel* hdr() const { return hdr_; }
  [[nodiscard]] int hdr_track() const { return hdr_track_; }
  [[nodiscard]] bool hdr_loading() const { return hdr_loading_; }
  [[nodiscard]] DiagnosticsModel* diagnostics() const { return diagnostics_.data(); }
  void set_diagnostics(DiagnosticsModel* diagnostics);
  [[nodiscard]] bool busy() const { return busy_ > 0; }

  // QAbstractItemModel
  [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] bool hasChildren(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  // Before the view opens a node: an unexpanded box starts its expand job and returns true (the view opens the node
  // once expanded(index) arrives); a loaded box, `mdat` or a box without children returns false.
  Q_INVOKABLE bool requestExpand(const QModelIndex& index);
  // Click: the box becomes current (its fields fill the Field table) and Selection.setBytes(file_span).
  Q_INVOKABLE void select(const QModelIndex& index, const QString& origin = QStringLiteral("container"));
  // Selects the box with this path (fourcc segments, "[k]" optional for k = 0); false when it is not loaded.
  Q_INVOKABLE bool selectByPath(const QString& path, const QString& origin = QStringLiteral("container"));
  Q_INVOKABLE [[nodiscard]] QModelIndex indexOfPath(const QString& path) const;
  // The "hex" and "payload" buttons: Selection.setBytes over the whole current box / its undecoded payload.
  Q_INVOKABLE void showBoxInHex(const QString& origin = QStringLiteral("container"));
  Q_INVOKABLE void showPayloadInHex(const QString& origin = QStringLiteral("container"));
  // Loads the Fragments tab for track `track_index` (ovt_container_fragments, in a job of the session).
  Q_INVOKABLE void loadFragments(int track_index);
  // Loads the Samples tab for track `track_index` (ovt_container_sample_table, in a job of the session).
  Q_INVOKABLE void loadSamples(int track_index);
  // A Samples row click: the sample of the selection's track becomes the selected sample (Hex, Unit list); a sample
  // of another track selects its bytes.
  Q_INVOKABLE void selectSample(int track_index, int sample_index, const QString& origin = QStringLiteral("container"));
  // Loads the Edit list tab for track `track_index`: ovt_container_edit_list and the skip counts over the track's
  // sample table, in one job of the session (WI-1.460g).
  Q_INVOKABLE void loadEditList(int track_index);
  // An Edit list row click: the segment's first sample is selected as a Samples row click would select it, when the
  // Samples tab holds that track or it is the selection's track; an empty edit (no sample) selects nothing.
  Q_INVOKABLE void selectEditSegment(int track_index, qlonglong first_sample,
                                     const QString& origin = QStringLiteral("container"));
  // Makes the loaded box starting at `offset` current and selects its bytes (a Tracks or Fragments row click).
  Q_INVOKABLE bool selectBoxAt(qulonglong offset, const QString& origin = QStringLiteral("container"));
  // The Encryption and HDR tabs for track `track_index`, each in a job of the session (WI-1.460d).
  Q_INVOKABLE void loadEncryption(int track_index);
  Q_INVOKABLE void loadHdr(int track_index);
  // Box search (§11.3.7): the next loaded box after the current one, in tree order and wrapping, whose fourcc or one of
  // whose field names contains `text` (case-insensitive) becomes current; a field match also selects that field.
  // False, and nothing changes, when no loaded box matches.
  Q_INVOKABLE bool findNext(const QString& text, const QString& origin = QStringLiteral("container"));

  // The context menu (§11.3.7; WI-1.460f). The box as JSON: fourcc, offset, size, version/flags, fields (name, value,
  // bit span) and the box's diagnostics; children are listed by fourcc only (a big tree is File ▸ Export's job).
  [[nodiscard]] Q_INVOKABLE QString boxJson(const QModelIndex& index) const;
  Q_INVOKABLE void copyBoxJson(const QModelIndex& index) const;
  // The box's `BoxNode` table (children included) as JSON: the record of "Copy as JSON" (WI-2.488c).
  [[nodiscard]] Q_INVOKABLE QString boxTableJson(const QModelIndex& index) const;
  [[nodiscard]] Q_INVOKABLE bool fileExists(const QString& path) const;
  // Writes the box's bytes (header included) to `path` in a job: a temporary file, then a rename (QSaveFile), so the
  // target is either the old file or the whole box. False, and nothing is written, when `path` exists and `replace` is
  // false, or when a job is already running; exportFinished reports the result.
  Q_INVOKABLE bool exportBoxBytes(const QModelIndex& index, const QString& path, bool replace = false);
  // Runs the chapter 8 checks in a job and replaces this file's container findings in Diagnostics with the
  // ovt_container_validate DiagnosticList (none for a format without rules).
  Q_INVOKABLE bool validate();

 Q_SIGNALS:
  void sessionsChanged();
  void selectionChanged();
  void jobsChanged();
  void stateChanged();
  void currentChanged();
  // The children of an expanded box are in the model: the view opens `index` now.
  void expanded(const QModelIndex& index);
  void hdrLoaded();
  void diagnosticsChanged();
  void busyChanged();
  void exportFinished(bool ok, const QString& path, const QString& message);
  // `findings`: how many entries Validate put into Diagnostics.
  void validated(int findings);

 private:
  struct Node {
    const fb::BoxNode* box = nullptr;
    int parent = -1;  // node id; -1 = top level
    int row = 0;
    std::vector<int> children;
    QString path;
    bool pending = false;
  };

  void on_active_changed();
  void on_selection_changed(int mask);
  void load_track_totals();
  // The loaded boxes and the current box to the session, for the Hex panel's bands and Box scope.
  void publish_boxes();
  void run(const QString& name, std::function<void()> body, std::function<void()> done);
  // Same, for a body that calls a core function taking an ovt_Job: it gets the job's handle (null without a JobsModel)
  // and its status ends the job (OVT_E_CANCELLED shows the job as cancelled).
  void run_job(const QString& name, std::function<ovt_status(ovt_Job*)> body, std::function<void()> done);
  void load_tree();
  void apply_tree(std::shared_ptr<const ContainerTreeSnapshot> snapshot, int expanded_node);
  // Adds nodes for boxes[first..] under `parent` and (re)names the parent's children.
  void build_children(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes,
                      std::size_t first);
  void name_children(int parent);
  // Points the nodes of `parent`'s subtree at the new buffer and inserts boxes an expand added after the existing
  // children; false when the shapes differ otherwise (the caller resets).
  bool sync_children(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::BoxNode>>* boxes);
  void set_current(int node);
  [[nodiscard]] int node_of(const QModelIndex& index) const;
  [[nodiscard]] QModelIndex index_of_node(int node, int column = 0) const;
  [[nodiscard]] const std::vector<int>& children_of(int node) const;
  [[nodiscard]] int find_path(const QString& path) const;
  [[nodiscard]] int deepest_containing(std::uint64_t offset, std::uint64_t length) const;
  void set_state(const QString& state, const QString& error = QString());

  QPointer<StreamSessions> sessions_;
  QPointer<StreamSession> session_;  // the active session: gets the box bands
  QPointer<SelectionModel> selection_;
  QPointer<JobsModel> jobs_;
  std::shared_ptr<ContainerSource> source_;
  QString owner_;
  quint64 generation_ = 0;  // bumped by setSource: results of jobs for an earlier source are dropped
  QHash<quint64, std::function<void()>> pending_jobs_;
  std::shared_ptr<const ContainerTreeSnapshot> snapshot_;
  std::vector<Node> nodes_;
  std::vector<int> roots_;
  int current_ = -1;
  QString state_ = QStringLiteral("none");
  QString error_;
  FieldTableModel* fields_;        // child
  TrackTableModel* tracks_;        // child
  FragmentModel* fragments_;       // child
  SampleTableModel* samples_;      // child
  EditListModel* edit_list_;       // child
  bool totals_requested_ = false;  // the Tracks tab's fragment totals (#1466) are asked once per source
  EncryptionModel* encryption_;    // child
  HdrMetadataModel* hdr_;          // child
  int hdr_track_ = -1;
  bool hdr_loading_ = false;
  QPointer<DiagnosticsModel> diagnostics_;
  int busy_ = 0;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_CONTAINER_TREE_MODEL_H
