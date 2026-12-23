// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the sidecar protocol host (chapter 9 §9.7.1–§9.7.4; WI-4.304a): framing, manifests, the environment
// filter, shared-memory frames and the stale-object sweep. The process tests and acceptance tests are WI-4.304b.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "metrics/sidecar/sidecar_host.h"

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
    auto small = sc::ShmObject::create(*owner.value(), "ref", 0, 64);
    REQUIRE(small);
    CHECK(sc::write_frame(*small.value(), planes, 0).status() == OVT_E_INVALID_ARG);
#ifdef __linux__  // macOS refuses ftruncate() on a shm object once it has a size, so there it cannot shrink
    // A child running as the same user can shrink an object; intact() sees it before the host touches the bytes.
    const int fd = ::shm_open(small.value()->name().c_str(), O_RDWR, 0);
    REQUIRE(fd >= 0);
    REQUIRE(::ftruncate(fd, 0) == 0);
    ::close(fd);
    CHECK_FALSE(small.value()->intact());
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

TEST_CASE("sidecar: the stale-object sweep goes by the ledger lock, not by pid", "[metrics][sidecar][fast]") {
  const auto dir = sc::ledger_dir();
  REQUIRE(dir);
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

  CHECK(sc::sweep_stale_shm() >= stale.size());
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
