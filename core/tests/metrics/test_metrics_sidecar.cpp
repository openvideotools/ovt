// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the sidecar protocol host (chapter 9 §9.7.1–§9.7.4; WI-4.304). The child is sidecar_fake.py, run by the
// Python 3 that CMake found (OVT_SIDECAR_PYTHON); without one the process tests skip. Every SidecarHost stops its
// child and unlinks its objects in its destructor, so a failing REQUIRE leaves no process or object behind.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "metrics/kernels/psnr_metric.h"
#include "metrics/sidecar/sidecar_host.h"
#include "ovt_metrics_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fs = std::filesystem;
namespace sc = ovt::metrics::sidecar;
using nlohmann::json;

bool shm_exists(const std::string& name) {
  const int fd = ::shm_open(name.c_str(), O_RDONLY, 0);
  if (fd >= 0) {
    ::close(fd);
    return true;
  }
  return false;
}

bool process_gone(pid_t pid) {
  return ::kill(pid, 0) != 0 && errno == ESRCH;
}

// A process that is not our child (a sidecar's grandchild) is dead once it is gone or a zombie waiting for init.
bool dies_soon(pid_t pid) {
  for (int i = 0; i < 300; ++i) {
    if (process_gone(pid)) {
      return true;
    }
#ifdef __linux__
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string field;
    stat >> field >> field >> field;  // pid, (comm), state; comm has no spaces for python
    if (field == "Z") {
      return true;
    }
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

sc::Manifest fake(const std::string& mode, double frame_timeout_s = 30.0) {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  sc::Manifest m;
  m.id = "fake_mse";
  m.exec = {OVT_SIDECAR_PYTHON, "-I", OVT_SIDECAR_FAKE, mode};
  m.handshake_timeout_s = 30.0;
  m.frame_timeout_s = frame_timeout_s;
  return m;
}

// One 8-bit 4:2:0 picture.
struct Pic {
  uint32_t w, h;
  std::vector<uint8_t> bytes;
  Pic(uint32_t width, uint32_t height, uint8_t fill)
      : w(width), h(height), bytes((size_t{w} * h) + (2 * size_t{(w + 1) / 2} * ((h + 1) / 2)), fill) {}
  [[nodiscard]] ovt_MetricPlanes planes() const {
    ovt_MetricPlanes p{};
    p.struct_size = sizeof p;
    p.planes = 3;
    p.bit_depth = 8;
    p.sample_bytes = 1;
    p.sample_format = OVT_METRIC_SAMPLE_UINT;
    p.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
    const uint32_t cw = (w + 1) / 2;
    const uint32_t ch = (h + 1) / 2;
    p.data[0] = bytes.data();
    p.data[1] = bytes.data() + (size_t{w} * h);
    p.data[2] = p.data[1] + (size_t{cw} * ch);
    p.stride_bytes[0] = static_cast<int32_t>(w);
    p.stride_bytes[1] = p.stride_bytes[2] = static_cast<int32_t>(cw);
    p.width[0] = w;
    p.height[0] = h;
    p.width[1] = p.width[2] = cw;
    p.height[1] = p.height[2] = ch;
    return p;
  }
};

sc::Configure geometry(uint32_t w, uint32_t h) {
  sc::Configure c;
  c.width = w;
  c.height = h;
  c.fps = 24.0;
  return c;
}

// The frames of an 8-bit 4:2:0 Y4M file.
std::vector<Pic> read_y4m(const fs::path& path) {
  std::ifstream f(path, std::ios::binary);
  REQUIRE(f);
  std::string header;
  std::getline(f, header);
  uint32_t w = 0;
  uint32_t h = 0;
  REQUIRE(std::sscanf(header.c_str(), "YUV4MPEG2 W%u H%u", &w, &h) == 2);  // NOLINT(cert-err34-c)
  std::vector<Pic> out;
  std::string line;
  while (std::getline(f, line)) {
    REQUIRE(line.rfind("FRAME", 0) == 0);
    Pic p(w, h, 0);
    f.read(reinterpret_cast<char*>(p.bytes.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
           static_cast<std::streamsize>(p.bytes.size()));
    REQUIRE(f.gcount() == static_cast<std::streamsize>(p.bytes.size()));
    out.push_back(std::move(p));
  }
  return out;
}

bool has_code(const sc::SidecarHost& host, const std::string& code) {
  return std::ranges::any_of(host.diagnostics(), [&code](const sc::Diagnostic& d) { return d.code == code; });
}

// Configures a 64×32 job, submits one frame and finishes.
ovt::Result<sc::SidecarHost::Finished> one_frame(sc::SidecarHost& host) {
  const Pic r(64, 32, 1);
  const auto rp = r.planes();
  if (auto c = host.configure(geometry(64, 32)); !c) {
    return ovt::Result<sc::SidecarHost::Finished>::error(c.status(), c.message());
  }
  if (auto f = host.submit(&rp, rp, {0, 0}); !f) {
    return ovt::Result<sc::SidecarHost::Finished>::error(f.status(), f.message());
  }
  return host.finish();
}

}  // namespace

TEST_CASE("sidecar: JSON Lines framing and the 1 MiB cap", "[metrics][sidecar][fast]") {
  sc::LineReader r(8);
  r.feed("{\"a\":1}\n{\"b\"");
  CHECK(r.next() == "{\"a\":1}");
  CHECK_FALSE(r.next());
  r.feed(":2}\n");
  CHECK(r.next() == "{\"b\":2}");
  r.feed("123456789");  // 9 bytes without a newline: over the cap
  CHECK(r.overflowed());

  CHECK(sc::parse_message("{\"ok\":true}\r"));
  CHECK(sc::parse_message("not json").status() == OVT_E_CORRUPT);
  CHECK(sc::parse_message("[1,2]").status() == OVT_E_CORRUPT);
  CHECK(sc::parse_message("").status() == OVT_E_CORRUPT);
  CHECK(sc::parse_message("{\"s\":\"\xff\"}").status() == OVT_E_CORRUPT);  // not UTF-8
  CHECK(sc::parse_message("{} {}").status() == OVT_E_CORRUPT);
  CHECK(sc::to_line(json{{"s", "a\nb"}}) == "{\"s\":\"a\\nb\"}\n");
  CHECK(sc::kMaxLineBytes == 1048576);
}

TEST_CASE("sidecar: manifests are parsed strictly and discovered in path order", "[metrics][sidecar][fast]") {
  const auto m = sc::parse_manifest(R"({"schema":1,"id":"cvvdp","exec":["python3","-m","x"],"cwd":null,
    "env":{"A":"1"},"handshake_timeout_s":120,"frame_timeout_s":0.5,"shm":"posix"})");
  REQUIRE(m);
  CHECK(m.value().exec.size() == 3);
  CHECK(m.value().frame_timeout_s == 0.5);
  CHECK(m.value().env.size() == 1);
  CHECK_FALSE(m.value().cwd);
  for (const char* bad : {R"({"schema":2,"id":"a","exec":["x"]})", R"({"schema":1,"id":"A","exec":["x"]})",
                          R"({"schema":1,"id":"a","exec":[]})", R"({"schema":1,"id":"a","exec":["x"],"shm":"sysv"})",
                          R"({"schema":1,"id":"a","exec":["x"],"frame_timeout":1})",
                          R"({"schema":1,"id":"a","exec":["x"],"frame_timeout_s":-1})", R"({"id":"a","exec":["x"]})",
                          "[]", R"({"schema":1,"id":"a","exec":["x"],"env":{"1A":"x"}})",
                          R"({"schema":1,"id":"a","exec":["x"],"env":{"A-B":"x"}})",
                          R"({"schema":1,"id":"a","exec":["x"],"env":{"A=B":"x"}})",
                          R"({"schema":1,"id":"a","exec":["x"],"env":{"A\u0000":"x"}})"}) {
    CAPTURE(bad);
    CHECK(sc::parse_manifest(bad).status() == OVT_E_INVALID_ARG);
  }

  CHECK(sc::manifest_dirs("/a::/b", "/share") == std::vector<std::string>{"/a", "/b", "/share"});
  CHECK(sc::manifest_dirs(nullptr, "").empty());

  const fs::path root = fs::temp_directory_path() / ("ovt-sidecar-test-" + std::to_string(::getpid()));
  fs::create_directories(root / "a");
  fs::create_directories(root / "b");
  std::ofstream(root / "a" / "one.ovt-sidecar.json") << R"({"schema":1,"id":"one","exec":["a"]})";
  std::ofstream(root / "a" / "broken.ovt-sidecar.json") << "{";
  std::ofstream(root / "a" / "ignored.json") << R"({"schema":1,"id":"ignored","exec":["a"]})";
  std::ofstream(root / "b" / "one.ovt-sidecar.json") << R"({"schema":1,"id":"one","exec":["b"]})";
  std::ofstream(root / "b" / "two.ovt-sidecar.json") << R"({"schema":1,"id":"two","exec":["b"]})";
  const auto d = sc::discover_manifests({(root / "a").string(), (root / "missing").string(), (root / "b").string()});
  REQUIRE(d.manifests.size() == 2);
  CHECK(d.manifests[0].id == "one");
  CHECK(d.manifests[0].exec[0] == "a");  // the first directory wins
  CHECK(d.manifests[1].id == "two");
  CHECK(d.rejected.size() == 2);  // broken + duplicate

  // Only regular files of at most 64 KiB are read: a FIFO would block discovery, a huge file exhaust memory.
  fs::create_directories(root / "c");
  REQUIRE(::mkfifo((root / "c" / "fifo.ovt-sidecar.json").c_str(), 0600) == 0);
  std::string big = R"({"schema":1,"id":"big","exec":["a"],"cwd":")" + std::string(size_t{64} << 10, 'x') + "\"}";
  std::ofstream(root / "c" / "big.ovt-sidecar.json") << big;
  std::ofstream(root / "c" / "ok.ovt-sidecar.json") << R"({"schema":1,"id":"ok","exec":["a"]})";
  fs::create_symlink(root / "c" / "ok.ovt-sidecar.json", root / "c" / "link.ovt-sidecar.json");  // to a file: fine
  const auto c = sc::discover_manifests({(root / "c").string()});
  REQUIRE(c.manifests.size() == 1);
  CHECK(c.manifests[0].id == "ok");
  REQUIRE(c.rejected.size() == 3);  // big, fifo, and the link's duplicate id
  CHECK(c.rejected[0].second.find("64 KiB") != std::string::npos);
  CHECK(c.rejected[1].second.find("not a regular file") != std::string::npos);
  fs::remove_all(root);
}

TEST_CASE("sidecar: the shipped ColorVideoVDP manifest is discovered (WI-4.305)", "[metrics][sidecar][fast]") {
  const fs::path dir = fs::path(OVT_TEST_SOURCE_DIR) / "python" / "ovt_sidecar" / "manifests";
  const auto d = sc::discover_manifests({dir.string()});
  CHECK(d.rejected.empty());
  REQUIRE(d.manifests.size() == 1);
  const sc::Manifest& m = d.manifests[0];
  CHECK(m.id == "cvvdp");
  CHECK(m.exec == std::vector<std::string>{"python3", "-m", "ovt_sidecar.cvvdp"});
  CHECK(m.env == std::vector<std::pair<std::string, std::string>>{{"PYTORCH_ENABLE_MPS_FALLBACK", "1"}});
  CHECK(m.handshake_timeout_s == 120.0);
}

TEST_CASE("sidecar: the child environment is restricted", "[metrics][sidecar][fast]") {
  sc::Manifest m;
  m.env = {{"PYTORCH_ENABLE_MPS_FALLBACK", "1"}, {"HOME", "/manifest"}};
  const std::array<const char*, 14> parent = {
      "PATH=/bin",      "HOME=/home/u",           "LANG=C.UTF-8",      "TMPDIR=/tmp",  "XDG_CACHE_HOME=/c",
      "PYTHONPATH=/p",  "CUDA_VISIBLE_DEVICES=0", "OMP_NUM_THREADS=2", "AWS_SECRET=x", "LD_PRELOAD=/evil.so",
      "GITHUB_TOKEN=t", "OVT_SIDECAR_PROTOCOL=7", "NOEQUALS",          nullptr};
  const auto env = sc::restricted_environment(parent.data(), m);
  CHECK(env == std::vector<std::string>{"CUDA_VISIBLE_DEVICES=0", "HOME=/manifest", "LANG=C.UTF-8", "OMP_NUM_THREADS=2",
                                        "OVT_SIDECAR_PROTOCOL=1", "PATH=/bin", "PYTHONPATH=/p",
                                        "PYTORCH_ENABLE_MPS_FALLBACK=1", "TMPDIR=/tmp", "XDG_CACHE_HOME=/c"});
}

TEST_CASE("sidecar: shared-memory names and frames", "[metrics][sidecar][fast]") {
  CHECK(sc::shm_name(4194304, UINT32_MAX, "dist", 1).size() <= 31);  // macOS PSHMNAMLEN
  CHECK(sc::shm_name(4242, 7, "ref", 1) == "/ovt-4242-7-ref-1");

  const Pic pic(33, 17, 9);
  const ovt_MetricPlanes planes = pic.planes();
  auto owner = sc::LedgerEntry::acquire(::getpid(), 999999);
  REQUIRE(owner);
  const std::string name = sc::shm_name(::getpid(), 999999, "dist", 0);
  {
    auto o = sc::ShmObject::create(*owner.value(), "dist", 0, sc::frame_object_size(planes));
    REQUIRE(o);
    CHECK(o.value()->name() == name);
    REQUIRE(sc::write_frame(*o.value(), planes, 42));
    sc::ShmFrameHeader h{};
    std::memcpy(&h, o.value()->data(), sizeof h);
    CHECK(std::string(h.magic.data(), 8) == "OVTSHM01");
    CHECK(h.width == 33);
    CHECK(h.height == 17);
    CHECK(h.planes == 3);
    CHECK(h.frame_number == 42);
    CHECK(h.chroma_format == 1);  // 4:2:0 (#1351)
    CHECK(h.plane_offset[0] == 64);
    CHECK(h.plane_stride[0] == 64);
    CHECK(h.plane_stride[1] == 64);
    CHECK(o.value()->data()[h.plane_offset[2] + (8 * h.plane_stride[2]) + 16] == 9);
    CHECK(shm_exists(name));
    CHECK(o.value()->intact());
    {  // frames the child only reads are created 0400, so it cannot open them for writing or truncate them
      const int ro = ::shm_open(name.c_str(), O_RDONLY, 0);
      REQUIRE(ro >= 0);
      struct stat st{};
      REQUIRE(::fstat(ro, &st) == 0);
      CHECK((st.st_mode & 0777) == 0400);
      ::close(ro);
    }
    auto small = sc::ShmObject::create(*owner.value(), "map", 0, 64);
    REQUIRE(small);
    CHECK(sc::write_frame(*small.value(), planes, 0).status() == OVT_E_INVALID_ARG);
#ifdef __linux__  // macOS refuses ftruncate() on a shm object once it has a size, so there it cannot shrink
    // A child running as the same user can shrink an object; intact() sees it before the host touches the bytes.
    const int fd = ::shm_open(small.value()->name().c_str(), O_RDWR, 0);
    REQUIRE(fd >= 0);
    REQUIRE(::ftruncate(fd, 0) == 0);
    ::close(fd);
    CHECK_FALSE(small.value()->intact());
    std::array<uint8_t, 64> back{};
    CHECK(small.value()->read(back).status() == OVT_E_IO);  // a short pread(), not SIGBUS
#endif
  }
  CHECK_FALSE(shm_exists(name));  // the destructor unlinks
  // chroma_format follows from the plane sizes; a 1-pixel 4:2:0 dimension is not taken for 4:4:4.
  struct Case {
    uint32_t w, h, cw, ch;
    uint8_t expected;
  };
  for (const Case& c :
       {Case{1, 1, 1, 1, 1}, Case{1, 7, 1, 4, 1}, Case{9, 1, 5, 1, 1}, Case{8, 4, 4, 4, 2}, Case{8, 4, 8, 4, 3}}) {
    CAPTURE(c.w, c.h, c.cw, c.ch);
    std::vector<uint8_t> px((size_t{c.w} * c.h) + (2 * size_t{c.cw} * c.ch), 0);
    ovt_MetricPlanes p = Pic(1, 1, 0).planes();
    p.data[0] = px.data();
    p.data[1] = px.data() + (size_t{c.w} * c.h);
    p.data[2] = p.data[1] + (size_t{c.cw} * c.ch);
    p.stride_bytes[0] = static_cast<int32_t>(c.w);
    p.stride_bytes[1] = p.stride_bytes[2] = static_cast<int32_t>(c.cw);
    p.width[0] = c.w;
    p.height[0] = c.h;
    p.width[1] = p.width[2] = c.cw;
    p.height[1] = p.height[2] = c.ch;
    auto o = sc::ShmObject::create(*owner.value(), "map", 1, sc::frame_object_size(p));
    REQUIRE(o);
    REQUIRE(sc::write_frame(*o.value(), p, 0));
    sc::ShmFrameHeader h{};
    std::memcpy(&h, o.value()->data(), sizeof h);
    CHECK(h.chroma_format == c.expected);
  }
  auto long_owner = sc::LedgerEntry::acquire(::getpid(), 999997);
  REQUIRE(long_owner);
  CHECK(sc::ShmObject::create(*long_owner.value(), std::string(20, 'r'), 0, 64).status() == OVT_E_INVALID_ARG);
}

TEST_CASE("sidecar: the ledger directory and entries refuse symlinks and foreign permissions",
          "[metrics][sidecar][fast]") {
  const auto dir = sc::ledger_dir();
  REQUIRE(dir);
  CHECK(sc::private_dir(dir.value()));
  const fs::path scratch = fs::path(dir.value()) / ("test-" + std::to_string(::getpid()));
  REQUIRE(sc::private_dir(scratch.string()));
  // A symlink to a directory of ours is still refused (lstat), and so is a directory with group or other bits.
  fs::create_symlink(scratch, scratch.string() + "-link");
  CHECK(sc::private_dir(scratch.string() + "-link").status() == OVT_E_IO);
  fs::create_directory(scratch / "open");
  fs::permissions(scratch / "open", fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
  CHECK(sc::private_dir((scratch / "open").string()).status() == OVT_E_IO);
  // A pre-planted symlink under an entry's name is never followed or truncated (O_EXCL | O_NOFOLLOW).
  const fs::path victim = scratch / "victim";
  std::ofstream(victim) << "keep";
  const fs::path planted = fs::path(dir.value()) / (std::to_string(::getpid()) + "-999996");
  fs::create_symlink(victim, planted);
  CHECK(sc::LedgerEntry::acquire(::getpid(), 999996).status() == OVT_E_IO);
  CHECK(fs::file_size(victim) == 4);
  fs::remove(planted);
  fs::remove(scratch.string() + "-link");
  fs::remove_all(scratch);
}

// #1881: a ledger of this test process alone, removed afterwards. Other test processes sweep the shared per-user
// ledger at the same time under ctest -j; in a private one only this process's own sweep sees what a test plants.
class PrivateLedger {
 public:
  PrivateLedger() {
    const auto shared = sc::ledger_dir();
    REQUIRE(shared);
    path_ = fs::path(shared.value()) / ("private-" + std::to_string(::getpid()));
    sc::set_ledger_dir_for_tests(path_.string());
  }
  ~PrivateLedger() {
    sc::set_ledger_dir_for_tests("");
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  PrivateLedger(const PrivateLedger&) = delete;
  PrivateLedger& operator=(const PrivateLedger&) = delete;
  PrivateLedger(PrivateLedger&&) = delete;
  PrivateLedger& operator=(PrivateLedger&&) = delete;

 private:
  fs::path path_;
};

TEST_CASE("sidecar: the stale-object sweep goes by the ledger lock, not by pid", "[metrics][sidecar][fast]") {
  const PrivateLedger ledger;
  const auto dir = sc::ledger_dir();
  REQUIRE(dir);
  REQUIRE(fs::is_empty(dir.value()));
  // A dead host: its entry exists but nobody holds its lock (fork a child that exits at once for a dead pid).
  const pid_t dead = ::fork();
  REQUIRE(dead >= 0);
  if (dead == 0) {
    ::_exit(0);
  }
  REQUIRE(::waitpid(dead, nullptr, 0) == dead);
  const std::vector<std::string> stale = {sc::shm_name(dead, 3, "ref", 0), sc::shm_name(dead, 3, "dist", 1),
                                          sc::shm_name(dead, 3, "map", 0)};
  for (const std::string& n : stale) {
    const int fd = ::shm_open(n.c_str(), O_RDWR | O_CREAT, 0600);
    REQUIRE(fd >= 0);
    ::close(fd);
  }
  const fs::path dead_entry = fs::path(dir.value()) / (std::to_string(dead) + "-3");
  std::ofstream(dead_entry).put('\n');
  // A live host in another pid namespace looks exactly like a dead pid from here; its lock is what keeps it safe.
  auto foreign = sc::LedgerEntry::acquire(dead, 4);
  REQUIRE(foreign);
  auto foreign_obj = sc::ShmObject::create(*foreign.value(), "dist", 0, 64);
  REQUIRE(foreign_obj);
  // And this process's own job.
  auto mine = sc::LedgerEntry::acquire(::getpid(), 999998);
  REQUIRE(mine);
  auto mine_obj = sc::ShmObject::create(*mine.value(), "ref", 0, 64);
  REQUIRE(mine_obj);

  CHECK(sc::sweep_stale_shm() == stale.size());  // exactly the dead host's 3: the ledger is this test's own
  for (const std::string& n : stale) {
    CHECK_FALSE(shm_exists(n));
  }
  CHECK_FALSE(fs::exists(dead_entry));
  CHECK(shm_exists(foreign_obj.value()->name()));  // locked: kept although its pid is dead
  CHECK(fs::exists(foreign.value()->path()));
  CHECK(shm_exists(mine_obj.value()->name()));
  CHECK(fs::exists(mine.value()->path()));
  const std::string foreign_path = foreign.value()->path();
  foreign_obj.value().reset();
  foreign.value().reset();
  CHECK_FALSE(fs::exists(foreign_path));  // the owner removes its entry when it lets go
}

// #1883: what a sweeper in another process can do inside LedgerEntry::acquire(), between its open() and flock().
// sweep_stale_shm() opens the entry through its own descriptor, so its flock() competes with ours as another
// process's would.
class GapSweeper {
 public:
  explicit GapSweeper(int sweeps) : left_(sweeps) {
    sc::set_acquire_gap_hook_for_tests([this] {
      ++calls_;
      if (left_ > 0) {
        --left_;
        swept_ += sc::sweep_stale_shm() == 0 ? 1 : 0;  // the new entry has no objects yet
        gone_ += fs::exists(entry_) ? 0 : 1;
      }
    });
  }
  ~GapSweeper() { sc::set_acquire_gap_hook_for_tests({}); }
  GapSweeper(const GapSweeper&) = delete;
  GapSweeper& operator=(const GapSweeper&) = delete;
  GapSweeper(GapSweeper&&) = delete;
  GapSweeper& operator=(GapSweeper&&) = delete;
  void watch(fs::path entry) { entry_ = std::move(entry); }
  [[nodiscard]] int calls() const { return calls_; }
  [[nodiscard]] int swept() const { return swept_; }
  [[nodiscard]] int gone() const { return gone_; }

 private:
  int left_;
  int calls_ = 0;
  int swept_ = 0;
  int gone_ = 0;
  fs::path entry_;
};

TEST_CASE("sidecar: a sweep between acquire's open and flock is retried with a fresh entry",
          "[metrics][sidecar][fast]") {
  const PrivateLedger ledger;
  const auto dir = sc::ledger_dir();
  REQUIRE(dir);
  GapSweeper sweeper(1);
  sweeper.watch(fs::path(dir.value()) / (std::to_string(::getpid()) + "-999995"));
  auto entry = sc::LedgerEntry::acquire(::getpid(), 999995);
  REQUIRE(entry);
  CHECK(sweeper.calls() == 2);  // the first entry was taken and removed in the gap, the second one held
  CHECK(sweeper.swept() == 1);
  CHECK(sweeper.gone() == 1);
  CHECK(fs::exists(entry.value()->path()));
  CHECK(sc::sweep_stale_shm() == 0);  // held now: a later sweep keeps it
  CHECK(fs::exists(entry.value()->path()));
  auto obj = sc::ShmObject::create(*entry.value(), "ref", 0, 64);
  CHECK(obj);
}

TEST_CASE("sidecar: acquire gives up after three entries taken in the gap", "[metrics][sidecar][fast]") {
  const PrivateLedger ledger;
  GapSweeper sweeper(1000);
  const auto entry = sc::LedgerEntry::acquire(::getpid(), 999994);
  REQUIRE_FALSE(entry);
  CHECK(entry.status() == OVT_E_IO);
  CHECK(entry.message().find("taken by another process 3 times") != std::string::npos);
  CHECK(sweeper.calls() == 3);
  const auto dir = sc::ledger_dir();
  REQUIRE(dir);
  CHECK(fs::is_empty(dir.value()));  // nothing left behind
}

TEST_CASE("sidecar: the child runs in its own process group with the restricted environment",
          "[metrics][sidecar][fast]") {
  sc::Manifest m = fake("env");
  m.env = {{"FAKE_FLAG", "on"}};
  const std::array<const char*, 3> parent = {"PATH=/usr/bin:/bin", "SECRET_TOKEN=s3cr3t", nullptr};
  sc::HostOptions opt;
  opt.environment = parent.data();
  auto host = sc::SidecarHost::start(m, opt);
  INFO(host.message());  // #1746: the start error, if any
  REQUIRE(host);
  const json& d = host.value()->descriptor();
  CHECK(d.at("pid") == host.value()->pid());
  CHECK(d.at("pgid") == host.value()->pid());
  CHECK(d.at("env").at("FAKE_FLAG") == "on");
  CHECK(d.at("env").at("OVT_SIDECAR_PROTOCOL") == "1");
  CHECK_FALSE(d.at("env").contains("SECRET_TOKEN"));
  const pid_t pid = host.value()->pid();
  const auto t0 = std::chrono::steady_clock::now();
  host.value()->stop(/*graceful=*/true);
  // It answered "quit" inside the 2 s quit grace, so no SIGTERM was needed (§9.7.4).
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(1900));
  CHECK(process_gone(pid));
}

// The manifest's cwd, through posix_spawn_file_actions_addchdir_np() where it exists and through the /bin/sh
// trampoline of glibc < 2.29 (manylinux_2_28); the host process itself never changes directory.
TEST_CASE("sidecar: the child starts in the manifest's cwd on both spawn paths", "[metrics][sidecar][fast]") {
  const fs::path dir = fs::temp_directory_path() / ("ovt-sidecar-cwd " + std::to_string(::getpid()));  // a space
  fs::create_directories(dir);
  const fs::path before = fs::current_path();
  for (const bool via_shell : {false, true}) {
    CAPTURE(via_shell);
    sc::Manifest m = fake("env");
    m.cwd = dir.string();
    sc::HostOptions opt;
    opt.chdir_via_shell = via_shell;
    auto host = sc::SidecarHost::start(m, opt);
    INFO(host.message());  // #1746: the start error, if any
    REQUIRE(host);
    CHECK(fs::equivalent(host.value()->descriptor().at("cwd").get<std::string>(), dir));
    CHECK(host.value()->descriptor().at("pgid") == host.value()->pid());
    host.value()->stop(/*graceful=*/true);
    CHECK(fs::current_path() == before);

    m.cwd = (dir / "missing").string();  // spawn error or child exit 127: VQ-SIDE-0004 either way
    auto bad = sc::SidecarHost::start(m, opt);
    REQUIRE_FALSE(bad);
    CHECK(bad.message().find("VQ-SIDE-0004") != std::string::npos);
    CHECK(bad.message().find("status 127") != std::string::npos);
  }
  // A relative cwd is relative to the host's directory on both paths, also when the manifest's env sets CDPATH: a
  // cd through CDPATH would go elsewhere and print the directory onto the protocol stream.
  const fs::path rel = "ovt-sidecar-cwd-rel-" + std::to_string(::getpid());
  fs::create_directories(before / rel);
  fs::create_directories(dir / rel);
  for (const bool via_shell : {false, true}) {
    CAPTURE(via_shell);
    sc::Manifest m = fake("env");
    m.cwd = rel.string();
    m.env.emplace_back("CDPATH", dir.string());
    sc::HostOptions opt;
    opt.chdir_via_shell = via_shell;
    auto host = sc::SidecarHost::start(m, opt);
    INFO(host.message());  // #1746: the start error, if any
    REQUIRE(host);
    CHECK(fs::equivalent(host.value()->descriptor().at("cwd").get<std::string>(), before / rel));
    host.value()->stop(/*graceful=*/true);
  }
  fs::remove_all(before / rel);
  fs::remove_all(dir);
}

// WI-4.304 acceptance test 1.
TEST_CASE("sidecar: sidecar_fake.py's MSE equals psnr.mse_y on the Netflix pair",
          "[metrics][sidecar][golden][needs-corpus][fast]") {
  const auto ref = read_y4m(ovt::test::corpus_or_skip("netflix_src01_hrc00_576x324"));
  const auto dist = read_y4m(ovt::test::corpus_or_skip("netflix_src01_hrc01_576x324"));
  REQUIRE(ref.size() == dist.size());
  auto started = sc::SidecarHost::start(fake("mse"));
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  REQUIRE(host.configure(geometry(ref[0].w, ref[0].h)));

  const ovt_MetricApi* psnr = ovt::metrics::psnr_metric_api();
  ovt_Metric* inst = nullptr;
  REQUIRE(psnr->create("{}", &inst) == OVT_OK);
  const std::unique_ptr<ovt_Metric, void (*)(ovt_Metric*)> guard(inst, psnr->destroy);
  std::vector<double> expected;
  std::vector<sc::FrameResult> got;
  for (size_t i = 0; i < ref.size(); ++i) {
    const auto r = ref[i].planes();
    const auto d = dist[i].planes();
    const ovt_FrameId id{static_cast<int32_t>(i), static_cast<int32_t>(i)};
    ovt_Buffer out{};
    REQUIRE(psnr->score(inst, &r, &d, id, &out) == OVT_OK);
    expected.push_back(flatbuffers::GetRoot<ovt::fb::FrameScore>(out.data)->values()->Get(5));  // mse_y
    auto done = host.submit(&r, d, id);
    INFO(done.message());
    REQUIRE(done);
    got.insert(got.end(), done.value().begin(), done.value().end());
  }
  auto fin = host.finish();
  REQUIRE(fin);
  got.insert(got.end(), fin.value().frames.begin(), fin.value().frames.end());
  CHECK_FALSE(fin.value().sequence);
  REQUIRE(got.size() == expected.size());
  for (size_t i = 0; i < got.size(); ++i) {
    CAPTURE(i);
    CHECK(got[i].id.decode_index == static_cast<int32_t>(i));
    REQUIRE(got[i].values.size() == 1);
    CHECK(std::fabs(got[i].values[0] - expected[i]) <= 1e-9 * std::max(1.0, expected[i]));
  }
  CHECK(host.diagnostics().empty());
}

// WI-4.304 acceptance test 2.
TEST_CASE("sidecar: a sidecar that never answers fails with VQ-SIDE-0002, is killed and leaves no shm",
          "[metrics][sidecar][fast]") {
  auto started = sc::SidecarHost::start(fake("silent", 0.3));
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  REQUIRE(host.configure(geometry(64, 32)));
  const std::vector<std::string> names = host.shm_names();
  REQUIRE(names.size() == 4);  // ref and dist, two slots each; no map
  for (const std::string& n : names) {
    CHECK(shm_exists(n));
  }
  const pid_t pid = host.pid();
  const Pic r(64, 32, 1);
  const Pic d(64, 32, 2);
  const auto rp = r.planes();
  const auto dp = d.planes();
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(host.submit(&rp, dp, {0, 0}));  // two frames fit in flight without waiting
  REQUIRE(host.submit(&rp, dp, {1, 1}));
  const auto third = host.submit(&rp, dp, {2, 2});  // has to wait for frame 0
  const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  REQUIRE_FALSE(third);
  CHECK(third.status() == OVT_E_PLUGIN);
  CHECK(third.message().rfind("VQ-SIDE-0002 sidecar fake_mse: no response for frame 0 within 0.3 s", 0) == 0);
  CHECK(waited >= 0.3);
  CHECK(has_code(host, "VQ-SIDE-0002"));
  CHECK_FALSE(host.running());
  CHECK(process_gone(pid));
  for (const std::string& n : names) {
    CHECK_FALSE(shm_exists(n));
  }
}

// WI-4.304 acceptance test 3.
TEST_CASE("sidecar: a sidecar printing non-JSON fails with VQ-SIDE-0003", "[metrics][sidecar][fast]") {
  auto started = sc::SidecarHost::start(fake("garbage"));
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  const auto fin = one_frame(host);
  REQUIRE_FALSE(fin);
  CHECK(fin.message().rfind("VQ-SIDE-0003 sidecar fake_mse: protocol error: line is not JSON", 0) == 0);
  CHECK(has_code(host, "VQ-SIDE-0003"));
  CHECK_FALSE(host.running());
}

TEST_CASE("sidecar: an exit or a signal is VQ-SIDE-0004 with the stderr tail; frame errors are 0005, then 0006",
          "[metrics][sidecar][fast]") {
  const Pic r(64, 32, 1);
  const auto rp = r.planes();
  {
    auto started = sc::SidecarHost::start(fake("crash"));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    auto& host = *started.value();
    const auto fin = one_frame(host);
    REQUIRE_FALSE(fin);
    CHECK(fin.message() == "VQ-SIDE-0004 sidecar fake_mse exited with status 3; last stderr: fake: out of cheese");
  }
  {  // death by a signal
    auto started = sc::SidecarHost::start(fake("signal"));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    const auto fin = one_frame(*started.value());
    REQUIRE_FALSE(fin);
    CHECK(fin.message() == "VQ-SIDE-0004 sidecar fake_mse exited with status signal " + std::to_string(SIGKILL) +
                               "; last stderr: fake: about to crash");
  }
  {
    auto started = sc::SidecarHost::start(fake("errors"));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    auto& host = *started.value();
    REQUIRE(host.configure(geometry(64, 32)));
    REQUIRE(host.submit(&rp, rp, {0, 0}));
    REQUIRE(host.submit(&rp, rp, {1, 1}));
    auto third = host.submit(&rp, rp, {2, 2});
    REQUIRE(third);
    REQUIRE(third.value().size() == 1);
    CHECK(std::isnan(third.value()[0].values.at(0)));
    const auto fin = host.finish();  // frames 1 and 2 are the second and third consecutive errors
    REQUIRE_FALSE(fin);
    CHECK(fin.message() ==
          "VQ-SIDE-0006 sidecar fake_mse: 3 consecutive frame errors, metric abandoned (last: no score)");
    size_t warnings = 0;
    size_t errors = 0;
    for (const auto& diag : host.diagnostics()) {
      warnings += diag.code == "VQ-SIDE-0005" && diag.severity == 1 ? 1U : 0U;
      errors += diag.code == "VQ-SIDE-0006" && diag.severity == 2 ? 1U : 0U;
    }
    CHECK(warnings == 3);
    CHECK(errors == 1);
    CHECK_FALSE(host.running());
  }
  {
    sc::Manifest m = fake("mse");
    m.exec = {"/nonexistent/ovt-sidecar-binary"};
    const auto started = sc::SidecarHost::start(m);
    REQUIRE_FALSE(started);
    CHECK(started.message().rfind("VQ-SIDE-0004 ", 0) == 0);
  }
}

TEST_CASE("sidecar: no handshake in time is VQ-SIDE-0001", "[metrics][sidecar][fast]") {
  sc::Manifest m = fake("mse");
  m.exec = {"/bin/sh", "-c", "sleep 30"};
  m.handshake_timeout_s = 0.2;
  const auto started = sc::SidecarHost::start(m);
  REQUIRE_FALSE(started);
  CHECK(started.message() == "VQ-SIDE-0001 sidecar fake_mse: no handshake within 0.2 s");
}

TEST_CASE("sidecar: no configure reply in time is VQ-SIDE-0001", "[metrics][sidecar][fast]") {
  sc::Manifest m = fake("noconfig");
  m.handshake_timeout_s = 0.3;
  auto started = sc::SidecarHost::start(m);
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  const pid_t pid = host.pid();
  const auto r = host.configure(geometry(64, 32));
  REQUIRE_FALSE(r);
  CHECK(r.message() == "VQ-SIDE-0001 sidecar fake_mse: no configure reply within 0.3 s");
  CHECK_FALSE(host.running());
  CHECK(process_gone(pid));
}

TEST_CASE("sidecar: a map reply naming another object is VQ-SIDE-0003", "[metrics][sidecar][fast]") {
  auto started = sc::SidecarHost::start(fake("badmap"));
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  REQUIRE(host.configure(geometry(64, 32)));
  const std::vector<std::string> names = host.shm_names();
  CHECK(names.size() == 6);  // ref, dist and map, two slots each
  const Pic r(64, 32, 1);
  const auto rp = r.planes();
  REQUIRE(host.submit(&rp, rp, {0, 0}));
  const auto fin = host.finish();
  REQUIRE_FALSE(fin);
  CHECK(fin.message() == "VQ-SIDE-0003 sidecar fake_mse: protocol error: frame 0: map object mismatch");
  CHECK_FALSE(host.running());
  for (const std::string& n : names) {
    CHECK_FALSE(shm_exists(n));
  }
}

TEST_CASE("sidecar: a child that ignores SIGTERM is killed with SIGKILL and leaves no shm",
          "[metrics][sidecar][fast]") {
  sc::HostOptions opt;
  opt.quit_grace = std::chrono::milliseconds(200);
  opt.term_grace = std::chrono::milliseconds(200);
  auto started = sc::SidecarHost::start(fake("stubborn"), opt);
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  REQUIRE(host.configure(geometry(64, 32)));
  const std::vector<std::string> names = host.shm_names();
  const pid_t pid = host.pid();
  const auto t0 = std::chrono::steady_clock::now();
  host.stop(/*graceful=*/true);
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(400));  // quit, then TERM, both ignored
  CHECK(process_gone(pid));
  for (const std::string& n : names) {
    CHECK_FALSE(shm_exists(n));
  }
}

TEST_CASE("sidecar: stop() and a failure also kill the sidecar's own children", "[metrics][sidecar][fast]") {
  {
    auto started = sc::SidecarHost::start(fake("grandkid"));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    const auto kid = started.value()->descriptor().at("grandchild").get<pid_t>();
    started.value()->stop(/*graceful=*/true);
    CHECK(dies_soon(kid));
  }
  {
    auto started = sc::SidecarHost::start(fake("grandkid"));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    auto& host = *started.value();
    const auto kid = host.descriptor().at("grandchild").get<pid_t>();
    const auto fin = one_frame(host);
    REQUIRE_FALSE(fin);
    CHECK(fin.message().rfind("VQ-SIDE-0003 ", 0) == 0);
    CHECK(dies_soon(kid));
  }
}

TEST_CASE("sidecar: a child that stops reading its input runs into the configure deadline",
          "[metrics][sidecar][fast]") {
  sc::Manifest m = fake("deaf");
  m.handshake_timeout_s = 0.3;
  auto started = sc::SidecarHost::start(m);
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  sc::Configure c = geometry(64, 32);
  c.options_json = json{{"pad", std::string(size_t{4} << 20, 'x')}}.dump();  // more than any socket buffer
  const auto t0 = std::chrono::steady_clock::now();
  const auto r = host.configure(c);
  REQUIRE_FALSE(r);
  CHECK(r.message() == "VQ-SIDE-0001 sidecar fake_mse: no configure reply within 0.3 s");
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
  CHECK_FALSE(host.running());
}

TEST_CASE("sidecar: a map the child filled is read back", "[metrics][sidecar][fast]") {
  auto started = sc::SidecarHost::start(fake("map"));
  INFO(started.message());  // #1746: the start error, if any
  REQUIRE(started);
  auto& host = *started.value();
  const auto fin = one_frame(host);
  REQUIRE(fin);
  REQUIRE(fin.value().frames.size() == 1);
  const auto& map = fin.value().frames[0].map_values;
  REQUIRE(map.size() == 8);  // (64 / 16) × (32 / 16) blocks
  for (const float v : map) {
    CHECK(v == 1.5F);
  }
}

// #1520: the configure reply's optional "engine" becomes MetricsResult.engine; protocol version 1 is unchanged.
TEST_CASE("sidecar: the configure reply may name the engine", "[metrics][sidecar][fast]") {
  for (const char* mode : {"mse", "engine", "badengine"}) {
    CAPTURE(mode);
    auto started = sc::SidecarHost::start(fake(mode));
    INFO(started.message());  // #1746: the start error, if any
    REQUIRE(started);
    auto& host = *started.value();
    CHECK(host.engine() == "fake_mse");  // the descriptor has no version
    const auto fin = one_frame(host);
    if (std::string_view(mode) == "badengine") {
      REQUIRE_FALSE(fin);
      CHECK(fin.message().find("VQ-SIDE-0003") != std::string::npos);
      CHECK_FALSE(host.running());
      continue;
    }
    REQUIRE(fin);
    CHECK(host.engine() == (std::string_view(mode) == "engine" ? "fake engine 2.0 (display None)" : "fake_mse"));
  }
}
