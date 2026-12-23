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
// WI-4.304 is split (#1349): part a (this file as it stands) is discovery, the environment filter, JSON Lines and
// the shared-memory objects with the stale sweep; part b adds the SidecarHost process class (launch, handshake,
// frame delivery, timeouts and kill rules) and the acceptance tests.

#ifndef OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H
#define OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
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
inline constexpr int kMaxConsecutiveFrameErrors = 3;      // §9.7.4: the third consecutive error fails the metric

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
};

// Parses one manifest. OVT_E_INVALID_ARG names the offending key; unknown keys are rejected so that a misspelt
// timeout does not silently fall back to 120 s.
[[nodiscard]] Result<Manifest> parse_manifest(std::string_view text, std::string path = {});

// The manifest directories in search order: each entry of `ovt_sidecar_path` (the value of $OVT_SIDECAR_PATH, may
// be null), then `share_dir` (<prefix>/share/ovt/sidecars) when not empty.
[[nodiscard]] std::vector<std::string> manifest_dirs(const char* ovt_sidecar_path, const std::string& share_dir);

struct Discovery {
  std::vector<Manifest> manifests;                            // sorted by id; the first directory holding an id wins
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

 private:
  ShmObject(std::string name, uint8_t* data, size_t size, int fd)
      : name_(std::move(name)), data_(data), size_(size), fd_(fd) {}
  std::string name_;
  uint8_t* data_;
  size_t size_;
  int fd_;
};

// Unlinks the objects of hosts that are gone: the six names (ref/dist/map × slot 0/1) of every ledger entry whose
// lock can be taken, then the entry, and on Linux every /dev/shm/ovt-<pid>-<job>-* object whose pid no longer
// exists and which has no ledger entry. Returns the number of objects unlinked. SidecarHost::start() runs it once
// per process.
size_t sweep_stale_shm();

// The size of one frame object for `planes` laid out by write_frame(): header, then each plane with a 64-byte
// aligned offset and its rows packed at a 64-byte aligned stride.
[[nodiscard]] size_t frame_object_size(const ovt_MetricPlanes& planes);
// Copies `planes` into `object` and fills the header; chroma_format follows from the plane sizes (one plane: 4:0:0;
// chroma halved in both directions: 4:2:0; horizontally only: 4:2:2; else 4:4:4). OVT_E_INVALID_ARG when the object
// is too small.
[[nodiscard]] Result<void> write_frame(ShmObject& object, const ovt_MetricPlanes& planes, uint32_t frame_number);

}  // namespace ovt::metrics::sidecar

#endif  // OVT_SRC_METRICS_SIDECAR_SIDECAR_HOST_H
