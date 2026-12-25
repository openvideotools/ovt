// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.107 (chapter 07 §7.8): the optional ffmpeg_hevc plugin, which maps the motion vectors and per-CU QP that patch
// 0002 makes libavcodec's hevc decoder export. Acceptance test 1 compares its CellGrid (pred, qp, mv0, mv1) cell by
// cell with the patched libde265, through the oracle ovt_plugin_de265_grid_dump (plugins/ovt-plugin-de265/tests): the
// same internals the de265 plugin maps (WI-2.164), read directly because that plugin does not fill its grid yet.
// SPEC-ASSUMPTION(#371): the oracle is libde265's internals API, not the de265 plugin's report.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/mman.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#include <unistd.h>

#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

constexpr uint8_t kCodecH265 = 2;  // ovt.fb.Codec.H265
#ifdef OVT_DE265_GRID_DUMP
constexpr const char* kDe265GridDump = OVT_DE265_GRID_DUMP;
#else
constexpr const char* kDe265GridDump = nullptr;  // no patched libde265 in this build (OVT_SYSTEM_DE265)
#endif

ovt::analysis::PluginRegistry& registry() {
  static ovt::analysis::PluginRegistry r(
      ovt::analysis::PluginRegistry::Options{std::string(OVT_FFMPEG_PLUGIN_DIR), std::vector<std::string>{}});
  return r;
}

const ovt_AnalysisDecoderApi& api() {
  const ovt::analysis::LoadedPlugin* p = registry().find("ffmpeg_hevc");
  REQUIRE(p != nullptr);
  return *p->api;
}

struct Instance {
  explicit Instance(int threads, const uint8_t* cp = nullptr, size_t len = 0) {
    status = api().create(cp, len, threads, &dec);
  }
  ~Instance() {
    if (dec != nullptr) {
      api().destroy(dec);
    }
  }
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;
  Instance(Instance&&) = delete;
  Instance& operator=(Instance&&) = delete;
  ovt_AnalysisDecoder* dec = nullptr;
  ovt_status status = OVT_E_INTERNAL;
};

/// One cell as the oracle prints it: pred (0 none, 1 intra, 2 inter), QP_Y, then per list the flag and the vector in
/// quarter samples (0 when the list is unused).
struct Cell {
  int pred = 0;
  int qp = 0;
  std::array<int, 2> pf{};
  std::array<int, 2> mv_x{};
  std::array<int, 2> mv_y{};
  bool operator==(const Cell&) const = default;
};

/// A cell's CellGrid values as stored (pred, qp, mv0_x, mv0_y, ref0, mv1_x, mv1_y, ref1; vectors in 1/16 samples).
using RawCell = std::array<int, 8>;

struct Grid {
  int cells_w = 0;
  int cells_h = 0;
  std::vector<Cell> cells;
  std::vector<RawCell> raw;  // plugin grids only (#1427 reports)
  int64_t poc = 0;
  int type = -1;  // ovt.fb.FrameType
  int decode_index = -1;
};

std::string describe(const Cell& c) {
  std::ostringstream s;
  s << "pred " << c.pred << " qp " << c.qp;
  for (int l = 0; l < 2; ++l) {
    s << " L" << l << (c.pf.at(static_cast<size_t>(l)) != 0 ? " (" : " none (") << c.mv_x.at(static_cast<size_t>(l))
      << "," << c.mv_y.at(static_cast<size_t>(l)) << ")";
  }
  return s.str();
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// A quarter-sample vector component as the CellGrid can hold it: int16 in 1/16 samples, clamped to +-32767
/// (map_hevc_sidedata.cpp, MDL-GEN-0003), read back in quarter samples. MVCLIP_A has vectors past that range.
int in_cell_grid_range(int quarter) {
  constexpr int kMax = 32767;
  return std::clamp(quarter * 4, -kMax, kMax) / 4;
}

/// The oracle's dump, read one picture at a time in output order, with the vectors in the CellGrid's range. The test
/// holds only the pictures it is comparing, not every grid of the stream (#1427: a 1080p stream's grids, all held at
/// once, took over a gigabyte on a runner that was already swapping).
class De265Pictures {
 public:
  explicit De265Pictures(const std::filesystem::path& stream) {
    const std::string cmd = std::string("\"") + kDe265GridDump + "\" \"" + stream.string() + "\"";
    pipe_ = popen(cmd.c_str(), "r");  // NOLINT(cert-env33-c): the oracle executable of this build
    REQUIRE(pipe_ != nullptr);
  }
  ~De265Pictures() {
    if (pipe_ != nullptr) {
      (void)pclose(pipe_);  // a test that already failed: the oracle's status adds nothing
    }
  }
  De265Pictures(const De265Pictures&) = delete;
  De265Pictures& operator=(const De265Pictures&) = delete;
  De265Pictures(De265Pictures&&) = delete;
  De265Pictures& operator=(De265Pictures&&) = delete;

  /// The next picture into `g`, or false at the end of the dump, where the oracle must have exited 0.
  bool next(Grid& g) {
    if (!skip_space()) {
      const int status = pclose(pipe_);
      pipe_ = nullptr;
      REQUIRE(status == 0);
      return false;
    }
    std::string word;
    while (peek() > ' ') {
      word.push_back(static_cast<char>(get()));
    }
    REQUIRE(word == "picture");
    (void)number();  // index
    (void)number();  // poc
    g = Grid{};
    g.cells_w = number();
    g.cells_h = number();
    g.cells.resize(static_cast<size_t>(g.cells_w) * static_cast<size_t>(g.cells_h));
    for (Cell& c : g.cells) {
      c.pred = number();
      c.qp = number();
      for (size_t l = 0; l < 2; ++l) {
        c.pf.at(l) = number();
        c.mv_x.at(l) = in_cell_grid_range(number());
        c.mv_y.at(l) = in_cell_grid_range(number());
      }
    }
    return true;
  }

 private:
  int peek() {
    if (at_ == len_) {
      len_ = std::fread(buf_.data(), 1, buf_.size(), pipe_);
      at_ = 0;
      if (len_ == 0) {
        return EOF;
      }
    }
    return static_cast<unsigned char>(buf_[at_]);
  }
  int get() {
    const int c = peek();
    if (c != EOF) {
      ++at_;
    }
    return c;
  }
  bool skip_space() {
    int c = peek();
    while (c != EOF && c <= ' ') {
      ++at_;
      c = peek();
    }
    return c != EOF;
  }
  int number() {
    REQUIRE(skip_space());
    const bool negative = peek() == '-';
    if (negative) {
      ++at_;
    }
    REQUIRE((peek() >= '0' && peek() <= '9'));
    long v = 0;
    while (peek() >= '0' && peek() <= '9') {
      v = v * 10 + (get() - '0');
      REQUIRE(v <= 1'000'000'000L);
    }
    return static_cast<int>(negative ? -v : v);
  }

  FILE* pipe_ = nullptr;
  std::array<char, 65536> buf_{};
  size_t len_ = 0;
  size_t at_ = 0;
};

/// The plugin's CellGrid in the oracle's form: vectors from 1/16 to quarter samples.
Grid plugin_grid(const ovt::fb::FrameAnalysis* fa) {
  const ovt::fb::CellGrid* g = fa->grid();
  REQUIRE(g != nullptr);
  Grid out;
  out.cells_w = static_cast<int>(g->cells_w());
  out.cells_h = static_cast<int>(g->cells_h());
  const size_t cells = static_cast<size_t>(out.cells_w) * static_cast<size_t>(out.cells_h);
  REQUIRE(g->pred() != nullptr);
  REQUIRE(g->pred()->size() == cells);
  REQUIRE(g->qp()->size() == cells);
  out.cells.resize(cells);
  out.raw.resize(cells);
  if (const ovt::fb::FrameInfo* info = fa->frame(); info != nullptr) {
    out.poc = info->poc();
    out.type = static_cast<int>(info->type());
    out.decode_index = info->id() != nullptr ? info->id()->decode_index() : -1;
  }
  for (size_t i = 0; i < cells; ++i) {
    const auto ix = static_cast<flatbuffers::uoffset_t>(i);
    out.raw[i] = {g->pred()->Get(ix), g->qp()->Get(ix),    g->mv0_x()->Get(ix), g->mv0_y()->Get(ix),
                  g->ref0()->Get(ix), g->mv1_x()->Get(ix), g->mv1_y()->Get(ix), g->ref1()->Get(ix)};
    Cell& c = out.cells[i];
    c.pred = g->pred()->Get(static_cast<flatbuffers::uoffset_t>(i));
    c.qp = g->qp()->Get(static_cast<flatbuffers::uoffset_t>(i));
    const std::array<const flatbuffers::Vector<int16_t>*, 2> mx = {g->mv0_x(), g->mv1_x()};
    const std::array<const flatbuffers::Vector<int16_t>*, 2> my = {g->mv0_y(), g->mv1_y()};
    const std::array<const flatbuffers::Vector<int8_t>*, 2> ref = {g->ref0(), g->ref1()};
    for (size_t l = 0; l < 2; ++l) {
      const auto at = static_cast<flatbuffers::uoffset_t>(i);
      c.pf.at(l) = ref.at(l)->Get(at) >= 0 ? 1 : 0;
      c.mv_x.at(l) = c.pf.at(l) != 0 ? mx.at(l)->Get(at) / 4 : 0;
      c.mv_y.at(l) = c.pf.at(l) != 0 ? my.at(l)->Get(at) / 4 : 0;
    }
  }
  return out;
}

bool vcl(int type) {
  return type < 32;
}

/// The NAL units of an Annex B stream as (offset, size): start code to start code, trailing zero bytes dropped.
std::vector<std::pair<size_t, size_t>> split_nals(const std::vector<uint8_t>& bytes) {
  std::vector<std::pair<size_t, size_t>> nals;
  size_t start = SIZE_MAX;
  const auto close = [&](size_t end) {
    while (end > start && bytes[end - 1] == 0) {
      --end;
    }
    if (end > start) {
      nals.emplace_back(start, end - start);
    }
  };
  for (size_t i = 0; i + 3 <= bytes.size();) {
    if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) {
      if (start != SIZE_MAX) {
        close(i);
      }
      i += 3;
      start = i;
    } else {
      ++i;
    }
  }
  if (start != SIZE_MAX) {
    close(bytes.size());
  }
  return nals;
}

/// Pushes an Annex B H.265 stream NAL by NAL (decode_index_hint = access unit index) and hands out the grids of the
/// frames in pull() order, one at a time (#1427).
class PluginPictures {
 public:
  PluginPictures(const std::vector<uint8_t>& bytes, int threads)
      : bytes_(bytes), nals_(split_nals(bytes)), in_(threads) {
    REQUIRE(in_.status == OVT_OK);
  }

  /// The next frame's grid into `g`, or false once the decoder is flushed and empty.
  bool next(Grid& g) {
    while (ready_.empty()) {
      if (nal_ < nals_.size()) {
        push(nals_[nal_++]);
      } else if (!flushed_) {
        REQUIRE(api().flush(in_.dec) == OVT_OK);
        flushed_ = true;
        drain();
      } else {
        return false;
      }
    }
    g = std::move(ready_.front());
    ready_.pop_front();
    return true;
  }

 private:
  void drain() {
    for (;;) {
      ovt_Buffer fb{};
      REQUIRE(api().pull(in_.dec, 0, &fb) == OVT_OK);
      if (fb.data == nullptr) {
        return;
      }
      flatbuffers::Verifier verifier(fb.data, fb.size);
      REQUIRE(ovt::fb::VerifyFrameAnalysisBuffer(verifier));
      ready_.push_back(plugin_grid(ovt::fb::GetFrameAnalysis(fb.data)));
      api().release(in_.dec, fb);
    }
  }
  void push(std::pair<size_t, size_t> unit) {
    const auto [pos, len] = unit;
    if (len < 3) {
      return;
    }
    const uint8_t* nal = &bytes_[pos];
    const int type = (nal[0] >> 1) & 0x3F;
    // H.265 7.4.2.4.4: an access unit starts at the first VCL unit with first_slice_segment_in_pic_flag, or at an
    // AUD, VPS, SPS, PPS, prefix SEI or reserved 41..44 / 48..55 unit after a VCL unit.
    const bool starts_au = type == 35 || type == 32 || type == 33 || type == 34 || type == 39 ||
                           (type >= 41 && type <= 44) || (type >= 48 && type <= 55);
    if (seen_vcl_ && ((vcl(type) && (nal[2] & 0x80) != 0) || starts_au)) {
      ++au_;
      seen_vcl_ = false;
    }
    seen_vcl_ = seen_vcl_ || vcl(type);
    (void)api().push(in_.dec, nal, len, au_, 1000 + au_);
    drain();
  }

  const std::vector<uint8_t>& bytes_;
  std::vector<std::pair<size_t, size_t>> nals_;
  Instance in_;
  std::deque<Grid> ready_;
  size_t nal_ = 0;
  int au_ = 0;
  bool seen_vcl_ = false;
  bool flushed_ = false;
};

bool same_grid(const Grid& a, const Grid& b) {
  return a.cells_w == b.cells_w && a.cells_h == b.cells_h && a.cells == b.cells;
}

std::string raw_text(const Grid& g, size_t i) {
  if (i >= g.raw.size()) {
    return "-";
  }
  std::ostringstream s;
  const RawCell& r = g.raw[i];
  s << "pred " << r[0] << " qp " << r[1] << " mv0 (" << r[2] << "," << r[3] << ") ref0 " << r[4] << " mv1 (" << r[5]
    << "," << r[6] << ") ref1 " << r[7] << " [hex";
  for (const int v : r) {
    s << ' ' << std::hex << (static_cast<unsigned>(v) & 0xFFFFU) << std::dec;
  }
  s << ']';
  return s.str();
}

/// #1427: the machine's memory state when a grid mismatch is seen: on macOS the memory pressure level
/// (kern.memorystatus_vm_pressure_level: 1 normal, 2 warn, 4 critical) and swap use (vm.swapusage); elsewhere the
/// MemAvailable, SwapTotal and SwapFree lines of /proc/meminfo.
std::string memory_state() {
  std::ostringstream s;
#if defined(__APPLE__)
  int level = 0;
  size_t len = sizeof(level);
  if (::sysctlbyname("kern.memorystatus_vm_pressure_level", &level, &len, nullptr, 0) == 0) {
    s << "memory pressure level " << level;
  } else {
    s << "memory pressure level unknown";
  }
  xsw_usage swap{};
  len = sizeof(swap);
  if (::sysctlbyname("vm.swapusage", &swap, &len, nullptr, 0) == 0) {
    constexpr double kMiB = 1048576.0;
    s << "; swap used " << static_cast<double>(swap.xsu_used) / kMiB << " of "
      << static_cast<double>(swap.xsu_total) / kMiB << " MiB";
  }
#else
  std::ifstream meminfo("/proc/meminfo");
  std::string line;
  const char* sep = "";
  while (std::getline(meminfo, line)) {
    if (line.starts_with("MemAvailable:") || line.starts_with("SwapTotal:") || line.starts_with("SwapFree:")) {
      s << sep << line;
      sep = "; ";
    }
  }
#endif
  return s.str();
}

/// The cell that a stored CellGrid entry gives (plugin_grid's conversion).
Cell cell_of(const RawCell& r) {
  Cell c;
  c.pred = r[0];
  c.qp = r[1];
  const std::array<size_t, 2> ref = {4, 7};
  const std::array<size_t, 2> mx = {2, 5};
  for (size_t l = 0; l < 2; ++l) {
    c.pf.at(l) = r.at(ref.at(l)) >= 0 ? 1 : 0;
    c.mv_x.at(l) = c.pf.at(l) != 0 ? r.at(mx.at(l)) / 4 : 0;
    c.mv_y.at(l) = c.pf.at(l) != 0 ? r.at(mx.at(l) + 1) / 4 : 0;
  }
  return c;
}

/// #1427: where a grid's cell vector sits in memory and whether it still agrees with the raw copy written in the same
/// loop: the address, the page size, the cells that disagree, every page of the vector that holds only zero bytes with
/// its residency (mincore), all read at the same moment, and then the disagreeing cells again 200 ms later.
std::string memory_report(const Grid& g, const std::string& name) {
  std::ostringstream s;
  const auto page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
  const auto base = reinterpret_cast<uintptr_t>(g.cells.data());  // NOLINT(*-reinterpret-cast)
  const size_t bytes = g.cells.size() * sizeof(Cell);
  s << name << " cells at 0x" << std::hex << base << std::dec << " (" << bytes << " bytes, " << sizeof(Cell)
    << " per cell, offset " << base % page << " in a " << page << "-byte page)";
  const bool has_raw = g.raw.size() == g.cells.size();
  const auto disagree = [&g] {
    size_t n = 0;
    size_t first = SIZE_MAX;
    for (size_t i = 0; i < g.cells.size(); ++i) {
      if (!(g.cells[i] == cell_of(g.raw[i]))) {
        first = std::min(first, i);
        ++n;
      }
    }
    return std::make_pair(n, first);
  };
  if (has_raw) {
    const auto now = disagree();
    s << "; cells that disagree with the raw copy: " << now.first;
    if (now.first != 0) {
      s << " (first at cell " << now.second << ", byte offset " << now.second * sizeof(Cell) << ")";
    }
  }
  const auto* p = reinterpret_cast<const unsigned char*>(g.cells.data());  // NOLINT(*-reinterpret-cast)
  const uintptr_t first_page = base - (base % page);
  size_t zero_pages = 0;
  for (uintptr_t pg = first_page; pg < base + bytes; pg += page) {
    const uintptr_t lo = std::max(pg, base);
    const uintptr_t hi = std::min(pg + page, base + bytes);
    if (hi - lo < page) {
      continue;  // a partial page at either end
    }
    bool zero = true;
    for (uintptr_t a = lo; a < hi && zero; ++a) {
      zero = p[a - base] == 0;  // NOLINT(*-pointer-arithmetic)
    }
    if (!zero) {
      continue;
    }
    ++zero_pages;
#if defined(__APPLE__)
    char vec = 0;
#else
    unsigned char vec = 0;
#endif
    // NOLINTNEXTLINE(*-reinterpret-cast,performance-no-int-to-ptr)
    const int rc = ::mincore(reinterpret_cast<void*>(pg), page, &vec);
    if (zero_pages <= 16) {
      s << "\n  zero page at vector byte " << lo - base << " (cells " << (lo - base) / sizeof(Cell) << "-"
        << (hi - base) / sizeof(Cell) - 1 << "), mincore "
        << (rc == 0 ? std::to_string(static_cast<int>(vec)) : "failed");
    }
  }
  s << "\n  " << zero_pages << " whole pages of " << name << " cells are all zero bytes";
  if (has_raw) {  // after the scan, so the count above and the zero pages describe the same moment
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    s << "\n  200 ms later, cells that disagree with the raw copy: " << disagree().first;
  }
  return s.str();
}

/// Whether a stored field of `r` is all 0xAA or all 0x55 bytes at its stored width: pred is ubyte, qp and the vectors
/// short, ref0/ref1 byte (RawCell order: pred, qp, mv0_x, mv0_y, ref0, mv1_x, mv1_y, ref1).
bool scribbled(const RawCell& r) {
  // Per pattern: the value as ubyte, as byte and as short (0xAA as int8 is -0x56, 0xAAAA as int16 is -0x5556).
  constexpr std::array<std::array<int, 3>, 2> kPatterns{{{0xAA, -0x56, -0x5556}, {0x55, 0x55, 0x5555}}};
  for (const auto& [u8, s8, s16] : kPatterns) {
    if (r[0] == u8 || r[4] == s8 || r[7] == s8) {
      return true;
    }
    for (const size_t f : std::array<size_t, 5>{1, 2, 3, 5, 6}) {
      if (r.at(f) == s16) {
        return true;
      }
    }
  }
  return false;
}

/// #1427: every cell where two grids of one picture differ (up to 64 listed), with both values as compared and as
/// stored, the bounding box of the differences, and whether a stored value carries a malloc scribble byte pattern
/// (0xAA: memory never written, 0x55: memory already freed, with macOS MallocPreScribble / MallocScribble).
std::string grid_differences(const Grid& a, const std::string& a_name, const Grid& b, const std::string& b_name) {
  std::ostringstream s;
  const auto w = static_cast<size_t>(a.cells_w);
  s << a_name << " picture: poc " << a.poc << " type " << a.type << " decode index " << a.decode_index;
  if (!b.raw.empty()) {
    s << "; " << b_name << ": poc " << b.poc << " type " << b.type << " decode index " << b.decode_index;
  }
  s << "; " << a.cells_w << "x" << a.cells_h << " cells of 4x4\n";
  size_t count = 0;
  size_t x0 = SIZE_MAX;
  size_t y0 = SIZE_MAX;
  size_t x1 = 0;
  size_t y1 = 0;
  bool scribble = false;
  for (size_t i = 0; i < a.cells.size() && i < b.cells.size(); ++i) {
    if (a.cells[i] == b.cells[i]) {
      continue;
    }
    const size_t x = i % w;
    const size_t y = i / w;
    x0 = std::min(x0, x);
    y0 = std::min(y0, y);
    x1 = std::max(x1, x);
    y1 = std::max(y1, y);
    for (const Grid* g : {&a, &b}) {
      scribble = scribble || (i < g->raw.size() && scribbled(g->raw[i]));
    }
    if (++count <= 64) {
      s << "cell (" << x * 4 << "," << y * 4 << "): " << a_name << " " << describe(a.cells[i]) << " {" << raw_text(a, i)
        << "}, " << b_name << " " << describe(b.cells[i]) << " {" << raw_text(b, i) << "}\n";
    }
  }
  if (count > 64) {
    s << "... " << count - 64 << " more\n";
  }
  s << count << " of " << a.cells.size() << " cells differ";
  if (count != 0) {
    s << ", luma box (" << x0 * 4 << "," << y0 * 4 << ")-(" << x1 * 4 + 3 << "," << y1 * 4 + 3 << ")";
  }
  s << (scribble ? "; possible malloc scribble: a stored field is all 0xAA or all 0x55 bytes at its width" : "");
  if (count != 0) {
    s << "\n" << memory_report(a, a_name) << "\n" << memory_report(b, b_name) << "\n" << memory_state();
  }
  return s.str();
}

/// ffmpeg_hevc's output pictures, decoded with 1 thread and, by a second decoder, with 4, read ahead only as far as the
/// match with libde265 needs (#1427).
class PluginOutput {
 public:
  explicit PluginOutput(const std::vector<uint8_t>& bytes) : single_(bytes, 1), threaded_(bytes, 4) {}

  /// The output index of the first picture not yet retired.
  [[nodiscard]] size_t index() const { return index_; }
  /// The picture at `k` after the first one not yet retired, or nullptr after the last picture.
  const Grid* at(size_t k) {
    while (ahead_.size() <= k) {
      Pair p;
      const bool more = single_.next(p.one);
      INFO("ffmpeg_hevc picture " << index_ + ahead_.size() << " (output order): 4 threads against 1 thread");
      REQUIRE(threaded_.next(p.four) == more);
      if (!more) {
        return nullptr;
      }
      ahead_.push_back(std::move(p));
    }
    return &ahead_[k].one;
  }
  /// Checks the first picture not yet retired against its 4-thread decode, then drops both. The plugin's grid does not
  /// depend on libavcodec slice threads.
  void retire() {
    const Pair& p = ahead_.front();
    INFO("picture " << index_ << " (output order): 4 threads against 1 thread");
    REQUIRE(p.four.cells_w == p.one.cells_w);
    REQUIRE(p.four.cells_h == p.one.cells_h);
    if (p.four.cells != p.one.cells) {
      FAIL(grid_differences(p.four, "4 threads", p.one, "1 thread"));
    }
    ahead_.pop_front();
    ++index_;
  }

 private:
  struct Pair {
    Grid one;
    Grid four;
  };
  PluginPictures single_;
  PluginPictures threaded_;
  std::deque<Pair> ahead_;
  size_t index_ = 0;
};

// libde265 1.0.15 never outputs the last picture it decodes in some streams (WI-2.162 note, #251), so ffmpeg_hevc
// outputs every libde265 picture and at most this many more.
constexpr size_t kMaxWithheld = 2;

/// How many ffmpeg_hevc pictures libde265 withheld before `ref`: in a hierarchical-B stream the withheld picture is
/// not the last in output order, so the pictures are matched in order. `ref` must equal the next unmatched ffmpeg_hevc
/// picture or, while fewer than kMaxWithheld pictures were withheld in all, one of the pictures after it; 0 when none
/// matches, and the next picture is then reported against `ref`.
size_t withheld_before(PluginOutput& out, const Grid& ref, size_t withheld) {
  const Grid* next = out.at(0);
  INFO("ffmpeg_hevc output fewer pictures than libde265");
  REQUIRE(next != nullptr);
  if (same_grid(*next, ref)) {
    return 0;
  }
  for (size_t k = 1; k + withheld <= kMaxWithheld; ++k) {
    const Grid* later = out.at(k);
    if (later == nullptr) {
      return 0;
    }
    if (same_grid(*later, ref)) {
      return k;
    }
  }
  return 0;
}

void compare_with_de265(const std::string& id) {
  if (kDe265GridDump == nullptr) {
    SKIP("this build has no patched libde265 for the oracle");
  }
  const std::filesystem::path path = ovt::test::corpus_or_skip(id);
  INFO("stream " << id);
  const std::vector<uint8_t> bytes = read_file(path);
  De265Pictures oracle(path);
  PluginOutput out(bytes);
  size_t withheld = 0;
  size_t pic = 0;
  for (Grid ref; oracle.next(ref); ++pic) {
    for (size_t k = withheld_before(out, ref, withheld); k > 0; --k, ++withheld) {
      WARN(id << ": libde265 did not output the picture at ffmpeg_hevc output index " << out.index());
      out.retire();
    }
    const Grid& got = *out.at(0);
    INFO("libde265 picture " << pic << ", ffmpeg_hevc picture " << out.index() << " (output order)");
    REQUIRE(got.cells_w == ref.cells_w);
    REQUIRE(got.cells_h == ref.cells_h);
    if (got.cells != ref.cells) {
      FAIL(grid_differences(got, "ffmpeg_hevc", ref, "libde265"));
    }
    out.retire();
  }
  size_t trailing = 0;
  for (; out.at(0) != nullptr; ++trailing) {
    out.retire();
  }
  INFO("libde265 output " << pic << " pictures, ffmpeg_hevc " << out.index());
  REQUIRE(out.index() > 0);
  REQUIRE(withheld + trailing <= kMaxWithheld);
  if (trailing > 0) {
    WARN(id << ": libde265 did not output the last " << trailing << " ffmpeg_hevc picture(s)");
  }
}

}  // namespace

TEST_CASE("ffmpeg_hevc plugin: caps and ABI table", "[fast][third_party]") {
  const ovt::analysis::LoadedPlugin* p = registry().find("ffmpeg_hevc");
  REQUIRE(p != nullptr);
  const ovt_AnalysisCaps& caps = *p->caps;
  CHECK(caps.codec == kCodecH265);
  CHECK(std::string(caps.id) == "ffmpeg_hevc");
  CHECK(caps.grid_fields == (OVT_GRID_BLOCK_ID | OVT_GRID_PRED | OVT_GRID_QP | OVT_GRID_MV0 | OVT_GRID_MV1 |
                             OVT_GRID_REF0 | OVT_GRID_REF1));
  CHECK(caps.bit_exact == 1);
}

TEST_CASE("ffmpeg_hevc plugin: never the default H.265 plugin", "[fast][third_party]") {
  // The plugin directory of this build has the ffmpeg plugins only (de265 and hm are not plugins yet, or live
  // elsewhere): the H.265 default stays empty instead of falling back to ffmpeg_hevc.
  ovt::analysis::PluginRegistry r(
      ovt::analysis::PluginRegistry::Options{std::string(OVT_FFMPEG_PLUGIN_DIR), std::vector<std::string>{}});
  REQUIRE(r.find("ffmpeg_hevc") != nullptr);
  const ovt::analysis::LoadedPlugin* def = r.default_for(kCodecH265);
  CHECK((def == nullptr || std::string(def->caps->id) != "ffmpeg_hevc"));
  // Chosen explicitly (analysis.default_plugin.h265), it is used.
  REQUIRE(r.set_default(kCodecH265, "ffmpeg_hevc") == OVT_OK);
  def = r.default_for(kCodecH265);
  REQUIRE(def != nullptr);
  CHECK(std::string(def->caps->id) == "ffmpeg_hevc");
}

TEST_CASE("ffmpeg_hevc plugin: malformed hvcC is rejected", "[fast][third_party]") {
  const std::array<uint8_t, 4> truncated = {1, 1, 0x60, 0};
  ovt_AnalysisDecoder* dec = nullptr;
  CHECK(api().create(truncated.data(), truncated.size(), 1, &dec) == OVT_E_CORRUPT);
  CHECK(dec == nullptr);
}

// Acceptance test 1: on the fast HEVC_v1 streams, the MV/QP grid of the patched FFmpeg equals libde265's.
// Left out: streams with pictures libde265 never outputs (OPFLAG_A, RAP_A/B, NoOutPrior_A; #251), SLIST_A (#254) and
// the RExt streams libde265 does not decode.
TEST_CASE("ffmpeg_hevc plugin: MV and QP grids equal libde265 on HEVC_v1", "[fast][third_party][needs-corpus]") {
  compare_with_de265(GENERATE(as<std::string>{}, "jctvc_AMP_A_Samsung_7", "jctvc_AMP_D_Hisilicon_3",
                              "jctvc_CAINIT_A_SHARP_4", "jctvc_CONFWIN_A_Sony_1", "jctvc_DSLICE_A_HHI_5",
                              "jctvc_MAXBINS_A_TI_5", "jctvc_MERGE_B_TI_3", "jctvc_PMERGE_A_TI_3",
                              "jctvc_POC_A_Bossen_3", "jctvc_PPS_A_qualcomm_7", "jctvc_RPS_A_docomo_5",
                              "jctvc_SAO_A_MediaTek_4", "jctvc_STRUCT_B_Samsung_7", "jctvc_TILES_B_Cisco_1",
                              "jctvc_TSCL_A_VIDYO_5", "jctvc_WP_A_Toshiba_3", "jctvc_MVCLIP_A_qualcomm_3",
                              "jctvc_MVEDGE_A_qualcomm_3", "jctvc_ipcm_A_NEC_3", "jctvc_WPP_A_ericsson_MAIN10_2"));
}
