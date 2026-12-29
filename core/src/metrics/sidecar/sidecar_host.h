// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::metrics::sidecar: the host side of the out-of-process metric protocol (chapter 9 §9.7.1–§9.7.4; WI-4.304).
// Internal header of the metrics module (not installed). POSIX only: Android has no Python runtime and skips
// sidecars (§9.7), and the desktop targets are Linux and macOS.
//
//  - Discovery: `*.ovt-sidecar.json` manifests in `$OVT_SIDECAR_PATH` (':'-separated) and `<prefix>/share/ovt/
//    sidecars/` (§9.7.1), parsed by parse_manifest().
//  - Launch: posix_spawn() with a restricted environment (§0.7 rule 8, §9.7.1), its own process group, stdin and
//    stdout on one socket pair, stderr on a pipe that feeds the OVT log (Info) and a 20-line tail (VQ-SIDE-0004).
//  - Messages: JSON Lines, at most 1 MiB per line (LineReader, jsonl.cpp); a line that is not a JSON object is
//    VQ-SIDE-0003.
//  - Frames: two slots of POSIX shared memory per plane set (ref, dist, map), each object starting with the 64-byte
//    ovt_ShmFrameHeader (§9.7.3, shm_posix.cpp); at most two frames in flight, a slot is rewritten only after the
//    child answered for it.
//  - Timeouts and kill rules of §9.7.4; every shared-memory object is unlinked by its owner's destructor, and the
//    first host of a process sweeps the objects of dead processes (sweep_stale_shm()).
//
// The metric job's scoring loop (§9.2.3) drives a SidecarHost the way it drives an ovt_MetricApi instance: start()
// ≈ create(), submit() ≈ score() (results may come one frame late, rule 3), finish() ≈ finish(). Registering
// discovered sidecars as metric ids and calling them from MetricJob is the scoring loop's part (MetricJob does not
// score yet). WI-4.304 is split (#1349): part a is discovery, JSON Lines and the shm objects; part b the SidecarHost.

#ifndef OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H
#define OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H

#include <sys/types.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics::sidecar {

inline constexpr size_t kMaxLineBytes = size_t{1} << 20;  // §9.7.1: ≤ 1 MiB per line, the '\n' excluded
inline constexpr size_t kStderrTailLines = 20;            // §9.7.4: VQ-SIDE-0004 carries the last 20 lines
inline constexpr size_t kMaxShmNameBytes = 31;            // macOS PSHMNAMLEN (#1351: checked before spawning)
inline constexpr int kMaxConsecutiveFrameErrors = 3;      // §9.7.4: the third consecutive error fails the metric
inline constexpr size_t kMaxEngineBytes = 1024;           // #1520: the configure reply's "engine", at most 1 KiB

// ---- Manifest and discovery (§9.7.1) ----------------------------------------------------------------------------

struct Manifest {
  std::string id;                                        // [a-z0-9_]{1,32}, the metric id
  std::vector<std::string> exec;                         // argv; exec[0] is looked up on PATH
  std::optional<std::string> cwd;                        // null = the host's working directory
  std::vector<std::pair<std::string, std::string>> env;  // added to the restricted environment
  double handshake_timeout_s = 120.0;                    //
  double frame_timeout_s = 120.0;                        //
  std::string shm = "posix";                             // the only transport this host offers
  std::string path;                                      // the file it came from (empty when parsed from text)
  std::string sha256;  // hex SHA-256 of the file's bytes, the descriptor cache key (#1585); empty from text
};

// Parses one manifest. OVT_E_INVALID_ARG names the offending key; unknown keys are rejected so that a misspelt
// timeout does not silently fall back to 120 s.
[[nodiscard]] Result<Manifest> parse_manifest(std::string_view text, std::string path = {});

// The manifest directories in search order: each entry of `ovt_sidecar_path` (the value of $OVT_SIDECAR_PATH, may
// be null), then `share_dir` (<prefix>/share/ovt/sidecars) when not empty.
[[nodiscard]] std::vector<std::string> manifest_dirs(const char* ovt_sidecar_path, const std::string& share_dir);

struct Discovery {
  std::vector<Manifest> manifests;  // sorted by id; the first directory holding an id wins
  std::vector<Manifest> ordered;    // the same manifests in discovery order: directory, then file name (#1586)
  std::vector<std::pair<std::string, std::string>> rejected;  // (path, reason)
};

// Reads every `*.ovt-sidecar.json` of `dirs` (files sorted by name within a directory). Missing directories are
// skipped silently; an entry that is not a regular file, or is larger than 64 KiB, is rejected unread.
[[nodiscard]] Discovery discover_manifests(const std::vector<std::string>& dirs);

// The child's environment as "NAME=value" strings: of `parent` (an environ-style array, may be null) only PATH,
// HOME, LANG, TMPDIR, XDG_*, PYTHON*, CUDA_VISIBLE_DEVICES and OMP_NUM_THREADS, then the manifest's env (which
// replaces a variable of the same name), then OVT_SIDECAR_PROTOCOL=1. Sorted by name.
[[nodiscard]] std::vector<std::string> restricted_environment(const char* const* parent, const Manifest& manifest);

// ---- JSON Lines (jsonl.cpp) -------------------------------------------------------------------------------------

// Splits a byte stream into '\n'-terminated lines without ever holding more than kMaxLineBytes of one line.
class LineReader {
 public:
  explicit LineReader(size_t max_line = kMaxLineBytes) : max_line_(max_line) {}
  // Appends bytes; complete lines become available through next(). Once a line exceeds the cap, overflowed()
  // stays true and further input is ignored.
  void feed(std::string_view bytes);
  [[nodiscard]] std::optional<std::string> next();
  [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }
  // The bytes of an unterminated last line (what a child left behind when it exited).
  [[nodiscard]] const std::string& partial() const noexcept { return partial_; }

 private:
  size_t max_line_;
  std::string partial_;
  std::deque<std::string> lines_;
  bool overflowed_ = false;
};

// Parses one protocol line: OVT_E_CORRUPT with a short reason unless it is a UTF-8 JSON object.
[[nodiscard]] Result<nlohmann::json> parse_message(std::string_view line);

// Serialises a message as one line, '\n' included (nlohmann's dump escapes control characters, so no line breaks
// can appear inside).
[[nodiscard]] std::string to_line(const nlohmann::json& message);

// ---- POSIX shared memory (shm_posix.cpp) ------------------------------------------------------------------------

// The ovt_ShmFrameHeader of §9.7.3, at offset 0 of every frame object. Little-endian (every desktop target is).
struct ShmFrameHeader {
  std::array<char, 8> magic;  // "OVTSHM01"
  uint32_t width;
  uint32_t height;
  uint32_t planes;
  uint32_t sample_format;  // 0 uint, 1 f32
  uint32_t bit_depth;
  uint32_t domain;
  std::array<uint32_t, 3> plane_offset;  // bytes from the start of the object
  std::array<uint32_t, 3> plane_stride;  // bytes
  uint32_t frame_number;
  uint8_t chroma_format;  // 0 4:0:0, 1 4:2:0, 2 4:2:2, 3 4:4:4 (ovt_ColorDescription codes; #1351), 3 for RGB domains
  std::array<uint8_t, 3> reserved;
};
static_assert(sizeof(ShmFrameHeader) == 64, "ovt_ShmFrameHeader is 64 bytes (§9.7.3)");

// "/ovt-<pid>-<job>-<role>-<slot>" (§9.7.3), role "ref", "dist" or "map". At most 31 characters for every pid and
// job a host can produce (macOS PSHMNAMLEN); see shm_posix.cpp.
[[nodiscard]] std::string shm_name(pid_t pid, uint32_t job, std::string_view role, int slot);

// The private per-user directory of the ledger (#1350): $XDG_RUNTIME_DIR/ovt-shm on Linux when set (else
// <tmp>/ovt-shm-<uid>), confstr(_CS_DARWIN_USER_TEMP_DIR)/ovt-shm on macOS. Created 0700 when missing, and refused
// (OVT_E_IO) unless lstat() shows a real directory owned by this user with no group or other permission bits.
[[nodiscard]] Result<std::string> ledger_dir();
// Tests only: ledger_dir() returns `dir` instead (it is still checked and created like the default); "" restores the
// default. A test that plants stale entries uses its own directory, so that other test processes' sweeps, which run
// at the same time under ctest -j, cannot take them first (#1881).
void set_ledger_dir_for_tests(std::string dir);
// Tests only: `hook` runs inside LedgerEntry::acquire() between its open() and flock(), so a test can sweep in that
// gap the way another process can (#1883). An empty function removes it.
void set_acquire_gap_hook_for_tests(std::function<void()> hook);
// The check ledger_dir() applies to an existing or newly created `path`; exposed for the tests.
[[nodiscard]] Result<void> private_dir(const std::string& path);

// The ledger entry "<pid>-<job>" of one host job: created O_EXCL|O_NOFOLLOW (0600) in ledger_dir() and held with an
// exclusive flock() for as long as the job owns shared-memory objects. The sweep takes an entry's objects only when
// it can take that lock, so a live owner, even one in another pid namespace, never loses its objects. The
// destructor removes the file and releases the lock.
class LedgerEntry {
 public:
  [[nodiscard]] static Result<std::unique_ptr<LedgerEntry>> acquire(pid_t pid, uint32_t job);
  ~LedgerEntry();
  LedgerEntry(const LedgerEntry&) = delete;
  LedgerEntry& operator=(const LedgerEntry&) = delete;
  LedgerEntry(LedgerEntry&&) = delete;
  LedgerEntry& operator=(LedgerEntry&&) = delete;
  [[nodiscard]] pid_t pid() const noexcept { return pid_; }
  [[nodiscard]] uint32_t job() const noexcept { return job_; }
  [[nodiscard]] const std::string& path() const noexcept { return path_; }

 private:
  LedgerEntry(pid_t pid, uint32_t job, std::string path, int fd)
      : pid_(pid), job_(job), path_(std::move(path)), fd_(fd) {}
  pid_t pid_;
  uint32_t job_;
  std::string path_;
  int fd_;
};

// One shared-memory object created, mapped and owned by this process; unlinked and unmapped by the destructor. Its
// name is shm_name(owner.pid(), owner.job(), role, slot): an object cannot exist without its ledger entry, which must
// outlive it.
class ShmObject {
 public:
  [[nodiscard]] static Result<std::unique_ptr<ShmObject>> create(const LedgerEntry& owner, std::string_view role,
                                                                 int slot, size_t size);
  ~ShmObject();
  ShmObject(const ShmObject&) = delete;
  ShmObject& operator=(const ShmObject&) = delete;
  ShmObject(ShmObject&&) = delete;
  ShmObject& operator=(ShmObject&&) = delete;
  [[nodiscard]] const std::string& name() const noexcept { return name_; }
  [[nodiscard]] uint8_t* data() const noexcept { return data_; }
  [[nodiscard]] size_t size() const noexcept { return size_; }
  // Whether the object still has at least size() bytes. A sidecar runs as the same user and could ftruncate() it;
  // touching the mapping past the new end raises SIGBUS, so the host checks before it reads what a child wrote.
  [[nodiscard]] bool intact() const noexcept;
  // Copies the first min(out.size(), size()) bytes into `out` without touching the mapping on Linux (pread), so an
  // object a child shrank is an OVT_E_IO error, not SIGBUS. Returns the bytes copied.
  [[nodiscard]] Result<size_t> read(std::span<uint8_t> out) const;

 private:
  ShmObject(std::string name, uint8_t* data, size_t size, int fd)
      : name_(std::move(name)), data_(data), size_(size), fd_(fd) {}
  std::string name_;
  uint8_t* data_;
  size_t size_;
  int fd_;
};

// Unlinks the objects of hosts that are gone: the six names (ref/dist/map × slot 0/1) of every ledger entry whose
// lock can be taken, then the entry. Objects without an entry are left alone (#1350). Returns the number of objects
// unlinked. SidecarHost::start() runs it once per process.
size_t sweep_stale_shm();

// The size of one frame object for `planes` laid out by write_frame(): header, then each plane with a 64-byte
// aligned offset and its rows packed at a 64-byte aligned stride.
[[nodiscard]] size_t frame_object_size(const ovt_MetricPlanes& planes);
// Copies `planes` into `object` and fills the header; chroma_format follows from the plane sizes (one plane: 4:0:0;
// chroma halved in both directions: 4:2:0; horizontally only: 4:2:2; else 4:4:4). OVT_E_INVALID_ARG when the object
// is too small.
[[nodiscard]] Result<void> write_frame(ShmObject& object, const ovt_MetricPlanes& planes, uint32_t frame_number);

// ---- The host ---------------------------------------------------------------------------------------------------

// A diagnostic of the sidecar (§9.11.4 registry codes VQ-SIDE-0001..0006); severity as ovt.fb.Severity.
struct Diagnostic {
  std::string code;
  uint8_t severity = 2;  // 1 Warning, 2 Error
  std::string message;
};

// What the host sends with "configure" (§9.7.2 step 2).
struct Configure {
  std::string options_json = "{}";  // the metric's options, forwarded unchanged
  nlohmann::json display_model;     // null for code_value
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t planes = 3;
  uint32_t bit_depth = 8;
  uint32_t chroma_format = 1;  // 0 4:0:0, 1 4:2:0, 2 4:2:2, 3 4:4:4 (code_value only)
  uint8_t sample_format = OVT_METRIC_SAMPLE_UINT;
  uint8_t domain = OVT_METRIC_DOMAIN_CODE_VALUE;
  double fps = 0.0;
  ovt_ColorDescription color{};
};

struct FrameResult {
  ovt_FrameId id{};
  std::vector<double> values;     // NaN-filled after a per-frame {"error":…} reply (VQ-SIDE-0005)
  nlohmann::json map;             // the reply's "map" member (null when absent)
  std::vector<float> map_values;  // the map object's floats (one per 16×16 block, row-major), copied by pread()
};

struct HostOptions {
  const char* const* environment = nullptr;    // the parent environment to filter; nullptr = this process's environ
  std::chrono::milliseconds term_grace{5000};  // SIGTERM → SIGKILL wait (§9.7.4: 5 s)
  std::chrono::milliseconds quit_grace{2000};  // "quit" → SIGTERM wait (§9.7.4: 2 s)
  bool chdir_via_shell = false;  // enter the manifest's cwd through /bin/sh even where addchdir_np exists (tests)
};

class SidecarHost {
 public:
  // Sweeps stale objects (once per process), spawns the child and waits for its handshake. Errors: VQ-SIDE-0001
  // (no handshake in time), 0003 (protocol), 0004 (exited); OVT_E_UNSUPPORTED when the child offers no "posix" shm.
  [[nodiscard]] static Result<std::unique_ptr<SidecarHost>> start(const Manifest& manifest, HostOptions options = {});

  // Stops the child (quit when it is healthy, else the kill sequence) and unlinks every object.
  ~SidecarHost();
  SidecarHost(const SidecarHost&) = delete;
  SidecarHost& operator=(const SidecarHost&) = delete;
  SidecarHost(SidecarHost&&) = delete;
  SidecarHost& operator=(SidecarHost&&) = delete;

  // Creates the shared-memory objects for `config` and sends "configure". A {"error":…} reply is OVT_E_PLUGIN.
  [[nodiscard]] Result<void> configure(const Configure& config);

  // Writes the pair into the next free slot and sends "score". `ref` is null for NoReference metrics. Returns the
  // results that arrived while making room (zero or one; at most two frames are in flight).
  [[nodiscard]] Result<std::vector<FrameResult>> submit(const ovt_MetricPlanes* ref, const ovt_MetricPlanes& dist,
                                                        ovt_FrameId id);

  // Waits for the replies of every frame in flight (WI-4.304c: the metric adapter scores one frame at a time).
  [[nodiscard]] Result<std::vector<FrameResult>> drain();

  // Collects the frames still in flight, then sends "finish". `sequence` is the reply's "values" (null allowed).
  struct Finished {
    std::vector<FrameResult> frames;
    std::optional<std::vector<double>> sequence;
  };
  [[nodiscard]] Result<Finished> finish();

  // Ends the child: with `graceful`, "quit" and the 2 s wait first (§9.7.4 "Job cancelled"); then SIGTERM to the
  // process group, 5 s, SIGKILL. Unlinks every object. Idempotent.
  void stop(bool graceful);

  [[nodiscard]] pid_t pid() const noexcept { return pid_; }
  [[nodiscard]] bool running() const noexcept { return pid_ > 0; }
  [[nodiscard]] const std::string& id() const noexcept { return manifest_.id; }
  [[nodiscard]] const nlohmann::json& descriptor() const noexcept { return descriptor_; }
  // MetricsResult.engine (#1520): the configure reply's "engine", else "<id> <descriptor version>".
  [[nodiscard]] const std::string& engine() const noexcept { return engine_; }
  [[nodiscard]] std::vector<std::string> shm_names() const;
  [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept { return diagnostics_; }

 private:
  struct InFlight {
    ovt_FrameId id;
    size_t slot;
  };
  using Clock = std::chrono::steady_clock;

  SidecarHost(Manifest manifest, HostOptions options);
  [[nodiscard]] Result<void> spawn();
  [[nodiscard]] Result<void> handshake();
  // Writes one line without blocking past `deadline`; a child that stops reading is the timeout (`timeout_code`).
  [[nodiscard]] Result<void> send(const nlohmann::json& message, Clock::time_point deadline,
                                  std::string_view timeout_code, const std::string& timeout_text);
  [[nodiscard]] Clock::time_point frame_deadline() const;
  [[nodiscard]] std::string frame_late(std::optional<int32_t> frame) const;
  // The next non-heartbeat message, or the VQ-SIDE error of a timeout (`timeout_code`, `timeout_text`), a protocol
  // error or an exit. Every failure stops the child and records the diagnostic.
  [[nodiscard]] Result<nlohmann::json> receive(Clock::time_point deadline, std::string_view timeout_code,
                                               const std::string& timeout_text);
  // The next buffered message that is not a heartbeat, a protocol failure, or nullopt when no line is complete yet.
  [[nodiscard]] std::optional<Result<nlohmann::json>> buffered_message();
  [[nodiscard]] Result<FrameResult> collect_oldest();
  // Acts on the reply to configure: ok (with its optional "engine"), a refusal, or a protocol error.
  [[nodiscard]] Result<void> configure_reply(const nlohmann::json& reply);
  // One poll() of stdout and stderr for at most `wait`, feeding what arrived; false on a poll() failure.
  [[nodiscard]] bool pump(std::chrono::milliseconds wait);
  [[nodiscard]] Result<nlohmann::json> fail(std::string_view code, std::string message,
                                            ovt_status status = OVT_E_PLUGIN);
  void drain_stderr(int timeout_ms);
  void stderr_bytes(std::string_view bytes);
  void kill_group();
  void release_shm();

  Manifest manifest_;
  HostOptions options_;
  pid_t pid_ = -1;
  int io_fd_ = -1;      // host end of the child's stdin/stdout socket pair
  int stderr_fd_ = -1;  // read end of the child's stderr pipe
  uint32_t job_ = 0;
  LineReader stdout_lines_;
  LineReader stderr_lines_;
  std::deque<std::string> stderr_tail_;
  nlohmann::json descriptor_;
  nlohmann::json capabilities_;
  std::string engine_;
  bool configured_ = false;
  bool full_reference_ = true;
  size_t value_count_ = 1;
  size_t next_slot_ = 0;
  int consecutive_errors_ = 0;
  std::deque<InFlight> in_flight_;
  std::unique_ptr<LedgerEntry> ledger_;  // declared before the objects, so it is destroyed after them
  std::array<std::unique_ptr<ShmObject>, 2> ref_;
  std::array<std::unique_ptr<ShmObject>, 2> dist_;
  std::array<std::unique_ptr<ShmObject>, 2> map_;
  std::vector<Diagnostic> diagnostics_;
};

}  // namespace ovt::metrics::sidecar

#endif  // OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H
