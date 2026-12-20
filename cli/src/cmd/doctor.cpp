// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `ovt doctor` (chapter 12 §12.2.16, WI-4.544). Collects, each probe on its own so that none can fail the command:
//   1. build info (ovt_build_info_json), $OVT_* variables, the plugin search path and PluginList (ovt/plugins.h);
//   2. hardware decoders per codec at 1080p and 4K (core/src/decode/hw_probe.cpp, ovt_decoder_open(.., 2));
//   3. GPU and display through ovt_render_probe_json() unless --no-gpu, in a child process so that a crashing Vulkan
//      loader is a `fail` row (POSIX; elsewhere in process);
//   4. CPU features as Highway reports them; 5. the cache (ovt_cache_report); 6. --decode-test.
// Findings are diagnostics: Warning DEC-PLUGIN-0001 for a missing H.264/H.265 analysis plugin, Info for no HDR display,
// no GPU or no hardware decoder.
// SPEC-ASSUMPTION(#1128): CLI-0012 carries the "not available" findings of failed probes (Warning) and of absent
// capabilities (Info); the --decode-test results are lines of `hw_decoders` because DoctorReport has no field for them.

#include "cmd/doctor.h"

#include <fcntl.h>
#include <hwy/targets.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app.h"
#include "cmd/cache.h"
#include "cmd/plugins.h"
#include "decode/hw_probe.h"
#include "output/json_writer.h"
#include "output/text_writer.h"
#include "ovt/cache.h"
#include "ovt/container.h"
#include "ovt/decode.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt/version.h"
#include "ovt_model_generated.h"

#if defined(OVT_CLI_WITH_RENDER_PROBE)
#include "ovt/render/probe.h"
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

extern char** environ;  // NOLINT(readability-redundant-declaration,misc-use-internal-linkage)

namespace ovt::cli::cmd {

namespace {

using nlohmann::json;

struct BufferGuard {
  ovt_Buffer b{};
  BufferGuard() = default;
  BufferGuard(const BufferGuard&) = delete;
  BufferGuard& operator=(const BufferGuard&) = delete;
  BufferGuard(BufferGuard&&) = delete;
  BufferGuard& operator=(BufferGuard&&) = delete;
  ~BufferGuard() { ovt_buffer_free(&b); }
};

Diagnostic make_diag(std::string severity, std::string code, std::string message) {
  return Diagnostic{std::move(severity), std::move(code), std::move(message), std::nullopt, ""};
}

// What the command gathered; the writers render it.
struct Report {
  std::string build_json = "{}";
  fb::PluginListT plugins;
  std::vector<std::string> hw_decoders;
  std::string gpu_json = "{}";
  std::string displays_json = "[]";
  std::vector<std::string> cpu_features;
  std::vector<std::string> env;
  std::unique_ptr<BufferGuard> cache_buf;
  const fb::CacheReport* cache = nullptr;
  bool probe_failed = false;  // a `fail` row: --strict turns it into exit 1
};

// ---- probes ----------------------------------------------------------------------------------------------

void collect_build(Report& r) {
  json build = json::object();
  try {
    build = json::parse(ovt_build_info_json());
  } catch (const json::exception&) {
    build = json::object();
  }
  r.build_json = json{{"version", ovt_version_string()}, {"build", std::move(build)}}.dump();
}

void collect_env(Report& r) {
  for (char** e = environ; e != nullptr && *e != nullptr;
       ++e) {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    if (std::string_view(*e).starts_with("OVT_")) {
      r.env.emplace_back(*e);
    }
  }
  std::sort(r.env.begin(), r.env.end());
}

void collect_cpu(Report& r) {
  const int64_t supported = hwy::SupportedTargets();
  for (int bit = 0; bit < 62; ++bit) {
    const int64_t target = int64_t{1} << bit;
    if ((supported & target) != 0) {
      r.cpu_features.emplace_back(hwy::TargetName(target));
    }
  }
}

bool has_analysis_plugin(const fb::PluginListT& list, fb::Codec codec) {
  for (const auto& p : list.plugins) {
    if (p != nullptr && p->kind == "analysis" && p->codec == codec) {
      return true;
    }
  }
  return false;
}

void collect_plugins(Report& r, const Globals& g, std::vector<Diagnostic>& diags) {
  apply_plugin_search_path(g);
  if (const ovt_status st = ovt_analysis_rescan_plugins(); st != OVT_OK) {
    diags.push_back(make_diag("Warning", "CLI-0012",
                              fmt::format("plugins is not available: scan failed ({})", ovt_status_string(st))));
    r.probe_failed = true;
  }
  BufferGuard buf;
  if (const ovt_status st = ovt_plugins_list(&buf.b); st != OVT_OK) {
    diags.push_back(make_diag("Warning", "CLI-0012",
                              fmt::format("plugins is not available: list failed ({})", ovt_status_string(st))));
    r.probe_failed = true;
    return;
  }
  flatbuffers::GetRoot<fb::PluginList>(buf.b.data)->UnPackTo(&r.plugins);
  // Chapter 07 §7.9: the AVC and HEVC analysis decoders are separate runtime-loaded plugins.
  for (const char* name : {"h264", "h265"}) {
    if (!has_analysis_plugin(r.plugins, name == std::string_view("h264") ? fb::Codec::H264 : fb::Codec::H265)) {
      diags.push_back(make_diag("Warning", "DEC-PLUGIN-0001", fmt::format("decoder plugin not installed ({})", name)));
    }
  }
}

void collect_hw(Report& r, std::vector<Diagnostic>& diags) {
  bool any_ok = false;
  for (const decode::HwProbeRow& row : decode::probe_hw_decoders()) {
    std::string line = fmt::format("{} {}p: {}", row.codec, row.height, row.status);
    if (!row.decoder.empty()) {
      line += " " + row.decoder;
    }
    if (!row.detail.empty()) {
      line += " (" + row.detail + ")";
    }
    r.hw_decoders.push_back(std::move(line));
    any_ok = any_ok || row.status == "ok";
    if (row.status == "fail") {
      r.probe_failed = true;
      diags.push_back(
          make_diag("Warning", "CLI-0012",
                    fmt::format("hardware {} {}p decoder is not available: {}", row.codec, row.height, row.detail)));
    }
  }
  if (!any_ok) {
    diags.push_back(make_diag("Info", "CLI-0012", "hardware decoder is not available: no codec opened with hardware"));
  }
}

void collect_cache(Report& r, std::vector<Diagnostic>& diags) {
  auto buf = std::make_unique<BufferGuard>();
  if (const ovt_status st = ovt_cache_report(&buf->b); st != OVT_OK) {
    diags.push_back(make_diag("Warning", "CLI-0012",
                              fmt::format("cache is not available: report failed ({})", ovt_status_string(st))));
    r.probe_failed = true;
    return;
  }
  r.cache = flatbuffers::GetRoot<fb::CacheReport>(buf->b.data);
  r.cache_buf = std::move(buf);
}

#if defined(OVT_CLI_WITH_RENDER_PROBE)
struct GpuResult {
  bool ok = false;
  std::string json;   // the probe's JSON object when ok
  std::string error;  // why not
};

// Appends everything `fd` delivers to `out` until end of file; returns true when `limit` ran out first.
bool read_until_eof(int fd, std::chrono::seconds limit, std::string& out) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  std::array<char, 4096> chunk{};
  for (;;) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) {
      return true;
    }
    pollfd pfd{fd, POLLIN, 0};
    if (poll(&pfd, 1, static_cast<int>(left.count())) <= 0) {
      continue;  // interrupted or timed out: the deadline is re-evaluated
    }
    const ssize_t n = read(fd, chunk.data(), chunk.size());
    if (n <= 0) {
      return false;
    }
    out.append(chunk.data(), static_cast<std::size_t>(n));
  }
}

// The path of this executable, which the probe child re-executes. $OVT_DOCTOR_SELF overrides it (tests run inside a
// test binary, not inside `ovt`).
std::string self_executable() {
  const char* over = std::getenv("OVT_DOCTOR_SELF");  // NOLINT(concurrency-mt-unsafe): read before any thread starts
  if (over != nullptr && *over != '\0') {
    return over;
  }
#if defined(__APPLE__)
  std::uint32_t size = 0;
  static_cast<void>(_NSGetExecutablePath(nullptr, &size));
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0) {
    return {};
  }
  path.resize(std::strlen(path.c_str()));
  return path;
#else
  std::error_code ec;
  const auto path = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::string() : path.string();
#endif
}

// Runs `ovt doctor --gpu-probe-child` as a fresh process (posix_spawn, never a bare fork: after decoders, frameworks
// or worker threads exist a forked child is not safe, e.g. it traps in Core Foundation on macOS). A crashing Vulkan
// loader or driver kills that process, not this command. The child prints ovt_render_probe_json() on stdout; the
// parent waits at most 30 s.
GpuResult run_probe_isolated() {
  GpuResult res;
  const std::string self = self_executable();
  if (self.empty()) {
    res.error = "cannot locate the ovt executable";
    return res;
  }
  std::array<int, 2> fds{};
  if (pipe(fds.data()) != 0) {
    res.error = "cannot create a pipe";
    return res;
  }
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addclose(&actions, fds[0]);
  std::string arg1 = "doctor";
  std::string arg2 = "--gpu-probe-child";
  std::array<char*, 4> argv = {const_cast<char*>(self.c_str()), arg1.data(), arg2.data(),
                               nullptr};  // NOLINT(cppcoreguidelines-pro-type-const-cast)
  pid_t pid = 0;
  const int rc = posix_spawn(&pid, self.c_str(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  static_cast<void>(close(fds[1]));
  if (rc != 0) {
    static_cast<void>(close(fds[0]));
    res.error = fmt::format("cannot start the probe process ({})", std::strerror(rc));  // NOLINT(concurrency-mt-unsafe)
    return res;
  }
  const bool timed_out = read_until_eof(fds[0], std::chrono::seconds(30), res.json);
  static_cast<void>(close(fds[0]));
  if (timed_out) {
    static_cast<void>(kill(pid, SIGKILL));
  }
  int status = 0;
  static_cast<void>(waitpid(pid, &status, 0));
  if (timed_out) {
    res.error = "probe timed out after 30 s";
  } else if (WIFSIGNALED(status)) {
    res.error = fmt::format("probe crashed (signal {})", WTERMSIG(status));
  } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    res.error = "probe failed";
  } else {
    res.ok = true;
  }
  return res;
}
#endif

void collect_gpu(Report& r, const DoctorArgs& args, std::vector<Diagnostic>& diags) {
  if (args.no_gpu) {
    return;  // gpu_json stays "{}", displays_json "[]"
  }
#if defined(OVT_CLI_WITH_RENDER_PROBE)
  const GpuResult res = run_probe_isolated();
  if (!res.ok) {
    r.probe_failed = true;
    r.gpu_json = json{{"available", false}, {"error", res.error}, {"devices", json::array()}}.dump();
    diags.push_back(make_diag("Warning", "CLI-0012", fmt::format("gpu is not available: {}", res.error)));
    return;
  }
  const json doc = json::parse(res.json, nullptr, false);
  if (doc.is_discarded() || !doc.contains("gpu") || !doc.contains("displays")) {
    r.probe_failed = true;
    diags.push_back(make_diag("Warning", "CLI-0012", "gpu is not available: unreadable probe result"));
    return;
  }
  r.gpu_json = doc.at("gpu").dump();
  r.displays_json = doc.at("displays").dump();
  if (!doc.at("gpu").value("available", false)) {
    diags.push_back(make_diag("Info", "CLI-0012",
                              fmt::format("gpu is not available: {}", doc.at("gpu").value("error", std::string()))));
  }
  const bool hdr = std::any_of(doc.at("displays").begin(), doc.at("displays").end(),
                               [](const json& d) { return d.value("hdr_capable", false); });
  if (!hdr) {
    const std::string why = doc.at("displays").empty() ? std::string("no display found")
                                                       : doc.at("displays").front().value("reason", std::string());
    diags.push_back(make_diag("Info", "CLI-0012", fmt::format("HDR display is not available: {}", why)));
  }
#else
  diags.push_back(make_diag("Info", "CLI-0012", "gpu is not available: this build has no render probe"));
  static_cast<void>(r);
#endif
}

// ---- --decode-test -----------------------------------------------------------------------------------------

struct Closer {
  void operator()(ovt_File* f) const noexcept { ovt_file_close(f); }
  void operator()(ovt_Container* c) const noexcept { ovt_container_close(c); }
  void operator()(ovt_Stream* s) const noexcept { ovt_stream_close(s); }
  void operator()(ovt_Decoder* d) const noexcept { ovt_decoder_close(d); }
};

// "ffmpeg:<codec>" software, the platform hardware paths and dav1d for AV1: every id ovt_decoder_open_with() takes
// for the codec; the ones this build or machine lacks come back OVT_E_UNSUPPORTED and are skipped.
std::vector<std::string> decoder_ids(uint8_t codec) {
  const char* name = codec == 1 ? "h264" : codec == 2 ? "hevc" : codec == 3 ? "av1" : nullptr;
  std::vector<std::string> ids;
  if (name == nullptr) {
    return ids;
  }
  ids.push_back(std::string("ffmpeg:") + name);
  for (const char* hw : {"videotoolbox", "mediacodec", "vaapi"}) {
    ids.push_back(std::string("ffmpeg:") + name + "_" + hw);
  }
  if (codec == 3) {
    ids.emplace_back("dav1d");
  }
  return ids;
}

void run_decode_test(Report& r, const std::string& path, std::vector<Diagnostic>& diags) {
  ovt_File* file_raw = nullptr;
  if (const ovt_status st = ovt_file_open(path.c_str(), &file_raw); st != OVT_OK) {
    diags.push_back(make_diag("Warning", "CLI-0009", fmt::format("input '{}': {}", path, ovt_status_string(st))));
    return;
  }
  const std::unique_ptr<ovt_File, Closer> file(file_raw);
  ovt_Container* container_raw = nullptr;
  if (const ovt_status st = ovt_container_open(file.get(), &container_raw); st != OVT_OK) {
    diags.push_back(make_diag("Warning", "CLI-0009", fmt::format("input '{}': {}", path, ovt_status_string(st))));
    return;
  }
  const std::unique_ptr<ovt_Container, Closer> container(container_raw);
  ovt_Stream* stream_raw = nullptr;
  BufferGuard index;
  if (ovt_stream_open(container.get(), -1, &stream_raw) != OVT_OK ||
      ovt_stream_build_index(stream_raw, nullptr, &index.b) != OVT_OK) {
    if (stream_raw != nullptr) {
      ovt_stream_close(stream_raw);
    }
    diags.push_back(make_diag("Warning", "CLI-0009", fmt::format("input '{}': no decodable video stream", path)));
    return;
  }
  const std::unique_ptr<ovt_Stream, Closer> stream(stream_raw);
  for (const std::string& id : decoder_ids(ovt_stream_codec(stream.get()))) {
    ovt_Decoder* dec_raw = nullptr;
    if (ovt_decoder_open_with(stream.get(), id.c_str(), &dec_raw) != OVT_OK) {
      continue;
    }
    const std::unique_ptr<ovt_Decoder, Closer> dec(dec_raw);
    const auto t0 = std::chrono::steady_clock::now();
    int frames = 0;
    ovt_status st = OVT_OK;
    while (frames < 10) {
      ovt_Picture* pic = nullptr;
      st = ovt_decoder_next(dec.get(), &pic);
      if (st != OVT_OK || pic == nullptr) {
        break;
      }
      ovt_picture_release(pic);
      ++frames;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (st != OVT_OK) {
      r.hw_decoders.push_back(
          fmt::format("decode-test {}: fail after {} frames ({})", id, frames, ovt_status_string(st)));
    } else {
      r.hw_decoders.push_back(fmt::format("decode-test {}: ok {} frames, {:.1f} fps", id, frames,
                                          seconds > 0 ? static_cast<double>(frames) / seconds : 0.0));
    }
  }
}

// ---- output ---------------------------------------------------------------------------------------------

void write_strings(JsonWriter& w, std::string_view key, const std::vector<std::string>& values) {
  w.key(key);
  w.begin_array();
  for (const std::string& v : values) {
    w.string(v);
  }
  w.end_array();
}

// The DoctorReport in schema order (§6.8.1 form).
void write_json_result(JsonWriter& w, const Report& r) {
  w.begin_object();
  w.key("build_json");
  w.string(r.build_json);
  w.key("plugins");
  write_plugin_list_json(w, r.plugins);
  write_strings(w, "hw_decoders", r.hw_decoders);
  w.key("gpu_json");
  w.string(r.gpu_json);
  w.key("displays_json");
  w.string(r.displays_json);
  write_strings(w, "cpu_features", r.cpu_features);
  write_strings(w, "env", r.env);
  w.key("cache");
  if (r.cache != nullptr) {
    write_cache_report_json(w, *r.cache);
  } else {
    w.begin_object();
    w.end_object();
  }
  w.end_object();
}

bool put(std::FILE* out, const std::string& s) {
  return std::fwrite(s.data(), 1, s.size(), out) == s.size();
}

std::string list_or_dash(const std::vector<std::string>& v, std::string_view sep) {
  std::string out;
  for (const std::string& s : v) {
    out += (out.empty() ? "" : std::string(sep)) + s;
  }
  return out.empty() ? "-" : out;
}

// The "plugins" section: the table, then the search path.
bool write_plugins_text(std::FILE* out, const Report& r, bool color) {
  Table table;
  for (const char* h : {"id", "kind", "codec", "version", "licence", "path"}) {
    table.add_column(h);
  }
  for (const auto& p : r.plugins.plugins) {
    const auto dash = [](const std::string& v) { return v.empty() ? std::string("-") : v; };
    table.add_row({p->id, p->kind, p->codec == fb::Codec::Unknown ? "-" : fb::EnumNameCodec(p->codec), dash(p->version),
                   dash(p->license), p->path});
  }
  return table.write(out, color) && put(out, "  search paths: " + list_or_dash(r.plugins.search_paths, ", ") + "\n");
}

// The "gpu" section from gpu_json and displays_json.
std::string gpu_text(const Report& r) {
  std::string t = "\ngpu\n";
  const json gpu = json::parse(r.gpu_json, nullptr, false);
  if (!gpu.is_object() || gpu.empty()) {
    return t + "  skipped\n";
  }
  const std::string error = gpu.value("error", std::string());
  t += fmt::format("  libplacebo/Vulkan: {}{}\n", gpu.value("available", false) ? "ok" : "unavailable",
                   error.empty() ? "" : " (" + error + ")");
  for (const json& d : gpu.value("devices", json::array())) {
    t += fmt::format("  device {} ({}, Vulkan {})\n", d.value("name", ""), d.value("type", ""),
                     d.value("api_version", ""));
  }
  const json displays = json::parse(r.displays_json, nullptr, false);
  for (const json& d : displays.is_array() ? displays : json::array()) {
    const std::string reason = d.value("reason", std::string());
    t += fmt::format("  display: hdr_capable={} max_nits={} headroom={} primaries={} source={}{}\n",
                     d.value("hdr_capable", false), d.value("max_nits", 0.0), d.value("headroom", 1.0),
                     d.value("primaries", ""), d.value("source", ""), reason.empty() ? "" : " (" + reason + ")");
  }
  return t;
}

std::string cache_text(const Report& r) {
  if (r.cache == nullptr) {
    return "";
  }
  return fmt::format("\ncache\n  dir {}\n  entries {}, {} of {} bytes, hits {}, misses {}\n",
                     r.cache->dir() != nullptr ? r.cache->dir()->str() : std::string("-"),
                     r.cache->entries() != nullptr ? r.cache->entries()->size() : 0U, r.cache->total_bytes(),
                     r.cache->max_bytes(), r.cache->hits(), r.cache->misses());
}

bool write_text(std::FILE* out, const Report& r, bool color) {
  const json build = json::parse(r.build_json, nullptr, false);
  const json b = build.is_object() ? build.value("build", json::object()) : json::object();
  std::string t =
      fmt::format("ovt doctor\n\nbuild\n  version   {}\n  commit    {}\n  profile   {}\n  platform  {}\n\nplugins\n",
                  build.value("version", ""), b.value("commit", ""), b.value("profile", ""), b.value("platform", ""));
  if (!put(out, t) || !write_plugins_text(out, r, color)) {
    return false;
  }
  t = "\nhardware decoders\n";
  for (const std::string& line : r.hw_decoders) {
    t += "  " + line + "\n";
  }
  t += gpu_text(r);
  t += "\ncpu features: " + list_or_dash(r.cpu_features, ", ") + "\n\nenvironment\n";
  for (const std::string& e : r.env) {
    t += "  " + e + "\n";
  }
  if (r.env.empty()) {
    t += "  no OVT_* variables set\n";
  }
  return put(out, t + cache_text(r));
}

}  // namespace

void add_doctor_command(Cli& cli, DoctorArgs& args) {
  args.app = cli.app().add_subcommand("doctor", "Environment report: plugins, HW decoders, GPU/HDR, cache");
  args.app->add_flag("--no-gpu", args.no_gpu, "Skip the Vulkan/libplacebo probe (headless CI)");
  args.app->add_flag("--strict", args.strict, "Exit 1 when a probe failed");
  // Internal: the process `doctor` spawns for its GPU probe; prints the probe JSON and nothing else.
  args.app->add_flag("--gpu-probe-child", args.gpu_probe_child)->group("");
  args.app->add_option("--decode-test", args.decode_test,
                       "Decode the first 10 frames of the file with every available playback decoder");
}

DoctorOutcome run_doctor(const DoctorArgs& args, const Globals& g, std::FILE* out) {
  DoctorOutcome o;
  if (args.gpu_probe_child) {
#if defined(OVT_CLI_WITH_RENDER_PROBE)
    const bool wrote = std::fputs(ovt_render_probe_json(), out) >= 0 && std::fflush(out) == 0;
    // Leave without running exit handlers: a Vulkan driver's teardown can crash, and a leak checker (the sanitizer
    // builds) would fail the child for allocations the driver keeps until exit. The parent has the JSON already.
    _exit(wrote ? 0 : 2);
#else
    return o;
#endif
  }
  Report r;
  collect_gpu(r, args, o.diagnostics);  // first: nothing else has started threads or frameworks yet
  collect_build(r);
  collect_env(r);
  collect_cpu(r);
  collect_plugins(r, g, o.diagnostics);
  collect_hw(r, o.diagnostics);
  collect_cache(r, o.diagnostics);
  if (!args.decode_test.empty()) {
    run_decode_test(r, args.decode_test, o.diagnostics);
  }
  if (args.strict && r.probe_failed) {
    o.code = ExitCode::Error;
  }

  Envelope env;
  env.command = "doctor";
  env.diagnostics = o.diagnostics;
  env.status = o.code;
  if (g.format == Format::Json) {
    o.write_failed = !write_json_envelope(out, g.pretty, env, [&](JsonWriter& w) { write_json_result(w, r); });
  } else {
    o.write_failed = !write_text(out, r, g.color == ColorMode::Always);
  }
  return o;
}

}  // namespace ovt::cli::cmd
