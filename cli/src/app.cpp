// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <unistd.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "cmd/dump_diff.h"
#include "cmd/record_io_c.h"
#include "input_open.h"
#include "input_spool.h"
#include "output/fb_writer.h"
#include "output/json_writer.h"
#include "ovt/cache.h"
#include "ovt/log.h"
#include "ovt/plugins.h"
#include "ovt/version.h"
#include "ovt_model_generated.h"
#include "ovt_version_full.h"  // generated: OVT_VERSION_FULL = <VERSION>+<git sha>

namespace ovt::cli {

namespace {

constexpr std::string_view kName = OVT_CLI_NAME_VALUE;
constexpr unsigned kMaxDefaultThreads = 16;

constexpr std::array<std::string_view, 7> kLevelNames = {"trace", "debug", "info", "warn", "error", "fatal", "off"};

struct UsageError {
  std::string code;     // CLI-* code (§12.1.3 registry)
  std::string message;  // without the trailing "See '...'." part
  std::string command;  // "ovt" or "ovt <sub>"
};

std::optional<std::string> env_value(const Context& ctx, const std::string& name) {
  if (ctx.getenv) {
    return ctx.getenv(name);
  }
  const char* v = std::getenv(name.c_str());  // NOLINT(concurrency-mt-unsafe): read before any thread starts
  return v != nullptr ? std::optional<std::string>(v) : std::nullopt;
}

std::optional<int> parse_level(std::string_view name) {
  const auto* it = std::find(kLevelNames.begin(), kLevelNames.end(), name);
  return it == kLevelNames.end() ? std::nullopt : std::optional<int>(static_cast<int>(it - kLevelNames.begin()));
}

std::optional<unsigned> parse_unsigned(std::string_view s) {
  unsigned long long v = 0;
  for (const char c : s) {
    if (c < '0' || c > '9' || v > 100000000ULL) {
      return std::nullopt;
    }
    v = v * 10 + static_cast<unsigned>(c - '0');
  }
  return s.empty() ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(v));
}

std::string default_cache_dir(const Context& ctx) {
  const std::string home = env_value(ctx, "HOME").value_or("");
#if defined(__APPLE__)
  return home + "/Library/Caches/org.openvideotools.ovt/";
#else
  const std::string xdg = env_value(ctx, "XDG_CACHE_HOME").value_or("");
  return xdg.empty() ? home + "/.cache/ovt/" : xdg + "/ovt/";
#endif
}

std::size_t edit_distance(std::string_view a, std::string_view b) {
  std::vector<std::size_t> row(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) {
    row[j] = j;
  }
  for (std::size_t i = 1; i <= a.size(); ++i) {
    std::size_t diag = row[0];
    row[0] = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t up = row[j];
      row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (a[i - 1] == b[j - 1] ? 0U : 1U)});
      diag = up;
    }
  }
  return row[b.size()];
}

// The closest long option or subcommand name within edit distance 2, for the CLI-0001 hint.
std::string closest_spelling(const CLI::App& app, std::string_view word) {
  std::vector<std::string> names;
  for (const CLI::App* a : {&app, app.get_parent()}) {
    if (a == nullptr) {
      continue;
    }
    for (const CLI::Option* opt : a->get_options()) {
      for (const std::string& l : opt->get_lnames()) {
        names.push_back("--" + l);
      }
    }
    for (const CLI::App* sub : a->get_subcommands({})) {
      names.push_back(sub->get_name());
    }
  }
  std::string best;
  std::size_t best_d = 3;
  for (const std::string& n : names) {
    const std::size_t d = edit_distance(word, n);
    if (d < best_d) {
      best_d = d;
      best = n;
    }
  }
  return best;
}

// ---- Logging (step 8) ------------------------------------------------------------------------------------

struct LogTarget {
  std::FILE* file = nullptr;
  bool json = false;
  bool color = false;
  int level = OVT_LOG_WARN;
};

void write_log_line(const LogTarget& t, int level, std::string_view module, std::string_view msg) noexcept {
  try {
    const std::string_view name = kLevelNames.at(static_cast<std::size_t>(std::clamp(level, 0, 5)));
    std::string line;
    if (t.json) {
      line = fmt::format("{{\"level\":{},\"module\":{},\"msg\":{}}}\n", json_quote(name), json_quote(module),
                         json_quote(msg));
    } else {
      const auto now = std::chrono::system_clock::now();
      const std::time_t secs = std::chrono::system_clock::to_time_t(now);
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
      std::tm tm{};
      static_cast<void>(gmtime_r(&secs, &tm));  // cannot fail for a time_t from system_clock
      std::string upper(name);
      std::transform(upper.begin(), upper.end(), upper.begin(), [](char c) { return static_cast<char>(c - 32); });
      const char* on =
          !t.color ? "" : (level >= OVT_LOG_ERROR ? "\x1b[31m" : (level == OVT_LOG_WARN ? "\x1b[33m" : ""));
      line = fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z {}{:<5}{} {} {}\n", tm.tm_year + 1900,
                         tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ms, on, upper,
                         *on != '\0' ? "\x1b[0m" : "", module, msg);
    }
    static_cast<void>(std::fwrite(line.data(), 1, line.size(), t.file));
    static_cast<void>(std::fflush(t.file));
  } catch (...) {  // NOLINT(bugprone-empty-catch): a log line that cannot be formatted is dropped
  }
}

// The target of the running invocation, for log_message(); set and cleared by run().
const LogTarget* g_active_log = nullptr;

void library_log(int level, const char* module, const char* msg, void* user) noexcept {
  write_log_line(*static_cast<const LogTarget*>(user), level, module != nullptr ? module : "",
                 msg != nullptr ? msg : "");
}

// ---- Option resolution (step 2) --------------------------------------------------------------------------

struct Resolved {
  std::optional<Globals> globals;
  std::optional<UsageError> error;
};

std::optional<UsageError> resolve_format(const Cli& cli, const Context& ctx, Globals& g) {
  const Cli::Raw& r = cli.raw();
  std::vector<std::pair<std::string, Format>> chosen;  // (spelling, format) from flags
  if (cli.given("format")) {
    chosen.emplace_back("--format " + r.format, parse_format(r.format).value_or(Format::Json));  // IsMember-checked
  }
  for (const auto& [on, flag, f] :
       {std::tuple{r.json, "--json", Format::Json}, std::tuple{r.text, "--text", Format::Text},
        std::tuple{r.flatbuffers, "--flatbuffers", Format::Fb}}) {
    if (on) {
      chosen.emplace_back(flag, f);
    }
  }
  for (const auto& c : chosen) {
    if (c.second != chosen.front().second) {
      return UsageError{"CLI-0006",
                        fmt::format("options {} and {} are mutually exclusive", chosen.front().first, c.first),
                        std::string(kName)};
    }
  }
  if (!chosen.empty()) {
    g.format = chosen.front().second;
    g.format_from_flag = true;
  } else if (const auto env = env_value(ctx, "OVT_FORMAT"); env && !env->empty()) {
    const auto f = parse_format(*env);
    if (!f) {  // #101 (accepted): CLI-0011
      return UsageError{"CLI-0011", fmt::format("invalid value '{}' in OVT_FORMAT", *env), std::string(kName)};
    }
    g.format = *f;
  } else {
    g.format = ctx.stdout_tty ? Format::Text : Format::Json;
  }
  if (r.pretty && r.compact) {
    return UsageError{"CLI-0006", "options --pretty and --compact are mutually exclusive", std::string(kName)};
  }
  g.pretty = r.pretty || (!r.compact && ctx.stdout_tty);
  return std::nullopt;
}

void resolve_paths(const Cli& cli, const Context& ctx, Globals& g) {
  const Cli::Raw& r = cli.raw();
  g.cache_dir = cli.given("cache-dir") ? r.cache_dir : env_value(ctx, "OVT_CACHE_DIR").value_or("");
  g.cache_dir_given = !g.cache_dir.empty();
  if (g.cache_dir.empty()) {
    g.cache_dir = default_cache_dir(ctx);
  }
  g.no_cache = r.no_cache;
  if (cli.given("plugin-dir")) {  // #101 (accepted): the flag replaces OVT_PLUGIN_PATH
    g.plugin_dirs = r.plugin_dirs;
    g.plugin_dirs_from_flag = true;
  } else if (const auto env = env_value(ctx, "OVT_PLUGIN_PATH")) {
    std::string_view rest(*env);
    while (!rest.empty()) {
      const std::size_t colon = std::min(rest.find(':'), rest.size());
      if (colon > 0) {
        g.plugin_dirs.emplace_back(rest.substr(0, colon));
      }
      rest.remove_prefix(std::min(colon + 1, rest.size()));
    }
  }
}

Resolved resolve(const Cli& cli, const Context& ctx) {
  const Cli::Raw& r = cli.raw();
  Globals g;
  if (auto err = resolve_format(cli, ctx, g)) {
    return {std::nullopt, std::move(err)};
  }
  g.output = r.output;
  // #101 (accepted): `completion` ignores OVT_FORMAT and the TTY default, so only a --format flag can make it
  // refuse binary output here.
  const bool format_used = g.format_from_flag || !cli.completion()->parsed();  // `cache` uses the format
  if (format_used && g.format == Format::Fb && g.output == "-" && ctx.stdout_tty) {
    return {std::nullopt, UsageError{"CLI-0010", std::string(kRefuseBinaryOnTty), std::string(kName)}};
  }
  resolve_paths(cli, ctx, g);
  if (cli.given("threads")) {
    g.threads = r.threads;
  } else if (const auto env = env_value(ctx, "OVT_THREADS"); env && !env->empty()) {
    const auto v = parse_unsigned(*env);
    if (!v) {
      return {std::nullopt,
              UsageError{"CLI-0011", fmt::format("invalid value '{}' in OVT_THREADS", *env), std::string(kName)}};
    }
    g.threads = *v;
  }
  if (cli.given("log-level")) {
    g.log_level = parse_level(r.log_level).value_or(OVT_LOG_WARN);  // IsMember-checked
  } else if (r.quiet) {  // #101 (accepted): --log-level > --quiet > OVT_LOG_LEVEL
    g.log_level = OVT_LOG_ERROR;
  } else if (const auto env = env_value(ctx, "OVT_LOG_LEVEL"); env && !env->empty()) {
    const auto level = parse_level(*env);
    if (!level) {
      return {std::nullopt,
              UsageError{"CLI-0011", fmt::format("invalid value '{}' in OVT_LOG_LEVEL", *env), std::string(kName)}};
    }
    g.log_level = *level;
  }
  g.log_file = r.log_file;
  g.partial_ok = r.partial_ok;
  g.progress = r.progress;
  g.time = r.time;
  g.quiet = r.quiet;
  g.color = r.color == "always" ? ColorMode::Always : (r.color == "never" ? ColorMode::Never : ColorMode::Auto);
  return {std::move(g), std::nullopt};
}

// #101 (accepted): exit-2 messages are always one human line, even under --format json.
void print_usage_error(const Context& ctx, const UsageError& e) {
  const std::string code = e.code.empty() ? "" : e.code + " ";
  const std::string line = fmt::format("error: {}{}. See '{} --help'.\n", code, e.message, e.command);
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), ctx.err));
}

// A non-usage CLI diagnostic on stderr: JSON Lines with --format json, otherwise "error: <code> <message>".
void report(const Context& ctx, const Globals& g, const Diagnostic& d) {
  if (g.format == Format::Json) {
    JsonWriter w(ctx.err, false);
    write_diagnostic(w, d);
    static_cast<void>(w.finish());
  } else {
    std::string severity = d.severity;
    std::transform(severity.begin(), severity.end(), severity.begin(), [](char c) { return std::tolower(c); });
    const std::string line = fmt::format("{}: {} {}\n", severity, d.code, display_input(d.message));
    static_cast<void>(std::fwrite(line.data(), 1, line.size(), ctx.err));
  }
}

std::optional<UsageError> check_format(const Globals& g, std::string_view command,
                                       std::initializer_list<Format> supported) {
  if (std::find(supported.begin(), supported.end(), g.format) != supported.end()) {
    return std::nullopt;
  }
  std::vector<std::string_view> names;
  for (const Format f : supported) {
    names.push_back(format_name(f));
  }
  std::sort(names.begin(), names.end());
  return UsageError{"CLI-0002",
                    fmt::format("format '{}' is not supported by '{}'; supported: {}", format_name(g.format), command,
                                fmt::join(names, ", ")),
                    std::string(kName) + (command == "--version" ? "" : " " + std::string(command))};
}

// ---- Output target: -o handling and partial-file removal (§12.1.2 --partial-ok) -------------------------

class OutputTarget {
 public:
  OutputTarget(const Context& ctx, const Globals& g) : g_(g), stream_(ctx.out) {}
  OutputTarget(const OutputTarget&) = delete;
  OutputTarget& operator=(const OutputTarget&) = delete;
  OutputTarget(OutputTarget&&) = delete;
  OutputTarget& operator=(OutputTarget&&) = delete;
  ~OutputTarget() {
    if (owned_) {
      static_cast<void>(std::fclose(stream_));
    }
  }

  // nullopt on success, else CLI-0004.
  std::optional<Diagnostic> open() {
    if (g_.output == "-") {
      return std::nullopt;
    }
    stream_ = std::fopen(g_.output.c_str(), "wb");
    if (stream_ == nullptr) {
      return cannot_write();
    }
    owned_ = true;
    return std::nullopt;
  }
  [[nodiscard]] std::FILE* stream() const noexcept { return stream_; }

  // Closes the file; removes it on exit 5/7 unless --partial-ok. Write errors become CLI-0004.
  std::optional<Diagnostic> close(ExitCode code) {
    bool ok = std::fflush(stream_) == 0;
    if (owned_) {
      ok = std::fclose(stream_) == 0 && ok;
      owned_ = false;
      if ((code == ExitCode::Corrupt || code == ExitCode::Cancelled) && !g_.partial_ok) {
        static_cast<void>(std::remove(g_.output.c_str()));
      }
    }
    if (ok) {
      return std::nullopt;
    }
    return cannot_write();
  }

 private:
  [[nodiscard]] Diagnostic cannot_write() const {
    const char* why = std::strerror(errno);  // NOLINT(concurrency-mt-unsafe): single-threaded at this point
    return Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}': {}", g_.output, why), std::nullopt, ""};
  }

  const Globals& g_;
  std::FILE* stream_;
  bool owned_ = false;
};

// ---- Commands -------------------------------------------------------------------------------------------

// The plugins ovt_plugins_list() reports, as {id, version, license} in list order (FR-GEN-010). An empty list when
// the call fails: `--version` must not fail because a plugin directory is unreadable.
struct PluginVersion {
  std::string id;
  std::string version;
  std::string license;
};

std::vector<PluginVersion> plugin_versions() {
  std::vector<PluginVersion> out;
  ovt_Buffer buf{};
  if (ovt_plugins_list(&buf) != OVT_OK) {
    return out;
  }
  const auto str = [](const flatbuffers::String* v) { return v == nullptr ? std::string() : v->str(); };
  const auto* list = flatbuffers::GetRoot<fb::PluginList>(buf.data);
  if (list != nullptr && list->plugins() != nullptr) {
    for (const fb::PluginInfo* p : *list->plugins()) {
      out.push_back({str(p->id()), str(p->version()), str(p->license())});
    }
  }
  ovt_buffer_free(&buf);
  return out;
}

// Spec rc123 (#1369): chapter 12 §12.2 defines the text as one line and the JSON with five keys. Here the text
// continues with a "third-party:" and a "plugins:" section after that line, and the JSON gains "plugins" and
// "third_party" (FR-GEN-010). third_party[] is the array of ovt_build_info_json(); Qt is not linked by the CLI, so it
// is not in this list (the GUI appends its own Qt entry).
bool write_version(const Globals& g, std::FILE* out) {
  const auto build = nlohmann::json::parse(ovt_build_info_json(), nullptr, false);
  const auto third_party = [&](const auto& visit) {
    if (build.is_object() && build.contains("third_party") && build["third_party"].is_array()) {
      for (const auto& e : build["third_party"]) {
        visit(e.value("name", std::string()), e.value("version", std::string()));
      }
    }
  };
  const std::vector<PluginVersion> plugins = plugin_versions();
  if (g.format == Format::Text) {
    std::string text = fmt::format("{} {} (core {}, api {}.{}.{})\n", kName, OVT_VERSION_FULL, ovt_version_string(),
                                   OVT_API_VERSION_MAJOR, OVT_API_VERSION_MINOR, OVT_API_VERSION_PATCH);
    text += "third-party:\n";
    third_party(
        [&](const std::string& name, const std::string& version) { text += fmt::format("  {} {}\n", name, version); });
    text += "plugins:\n";
    for (const PluginVersion& p : plugins) {
      text += fmt::format("  {} {} ({})\n", p.id, p.version, p.license);
    }
    return std::fwrite(text.data(), 1, text.size(), out) == text.size();
  }
  const auto member = [&](const char* key) {
    return build.is_object() && build.contains(key) && build[key].is_string() ? build[key].get<std::string>() : "";
  };
  JsonWriter w(out, g.pretty);
  w.begin_object();
  w.key("ovt");
  w.string(OVT_CLI_VERSION_VALUE);
  w.key("core");
  w.string(ovt_version_string());
  w.key("api");
  w.string(fmt::format("{}.{}.{}", OVT_API_VERSION_MAJOR, OVT_API_VERSION_MINOR, OVT_API_VERSION_PATCH));
  w.key("build");
  w.begin_object();
  for (const char* key : {"commit", "profile", "platform"}) {
    w.key(key);
    w.string(member(key));
  }
  w.end_object();
  w.key("features");
  w.begin_array();
  if (build.is_object() && build.contains("features") && build["features"].is_array()) {
    for (const auto& f : build["features"]) {
      if (f.is_string()) {
        w.string(f.get<std::string>());
      }
    }
  }
  w.end_array();
  w.key("plugins");
  w.begin_array();
  for (const PluginVersion& p : plugins) {
    w.begin_object();
    w.key("id");
    w.string(p.id);
    w.key("version");
    w.string(p.version);
    w.key("license");
    w.string(p.license);
    w.end_object();
  }
  w.end_array();
  w.key("third_party");
  w.begin_array();
  third_party([&](const std::string& name, const std::string& version) {
    w.begin_object();
    w.key("name");
    w.string(name);
    w.key("version");
    w.string(version);
    w.end_object();
  });
  w.end_array();
  w.end_object();
  return w.finish();
}

std::string_view completion_script(const Context& ctx, std::string_view shell) {
  if (shell == "bash") {
    return ctx.completions.bash;
  }
  return shell == "zsh" ? ctx.completions.zsh : ctx.completions.fish;
}

std::atomic<int> g_signal_count{0};
std::atomic<void (*)(void*)> g_cancel_fn{nullptr};
std::atomic<void*> g_cancel_arg{nullptr};

extern "C" void ovt_cli_on_signal(int /*signo*/) {
  if (g_signal_count.fetch_add(1) > 0) {
    unlink_spool_signal_safe();
    _exit(kExitSecondSignal);
  }
  void (*fn)(void*) = g_cancel_fn.load();
  if (fn != nullptr) {
    fn(g_cancel_arg.load());
  }
}

// Parses; on --help prints the help of the innermost subcommand. Returns the exit code to stop with, or
// nullopt to continue.
std::optional<int> parse(Cli& cli, const std::vector<std::string>& args, Context& ctx) {
  CLI::App& app = cli.app();
  const auto innermost = [&app]() {
    const CLI::App* sub = &app;
    std::string name(kName);
    while (!sub->get_subcommands().empty()) {
      sub = sub->get_subcommands().front();
      name += " " + sub->get_name();
    }
    return std::pair{sub, name};
  };
  try {
    std::vector<std::string> reversed(args.rbegin(), args.rend());
    app.parse(reversed);
  } catch (const CLI::CallForHelp&) {
    const std::string text = innermost().first->help();
    static_cast<void>(std::fwrite(text.data(), 1, text.size(), ctx.out));
    return static_cast<int>(ExitCode::Ok);
  } catch (const CLI::ParseError& e) {
    print_usage_error(ctx, UsageError{"CLI-0001", e.what(), innermost().second});
    return static_cast<int>(ExitCode::Usage);
  }
  const auto [sub, name] = innermost();
  const std::vector<std::string> extras = app.remaining(true);
  if (extras.empty()) {
    return std::nullopt;
  }
  const std::string word = extras.front().substr(0, extras.front().find('='));
  std::string message;
  if (word.starts_with('-')) {
    message = fmt::format("unknown option '{}' for '{}'", word, name);
  } else if (sub == &app) {
    message = fmt::format("unknown subcommand '{}'", word);
  } else {
    message = fmt::format("unexpected argument '{}' for '{}'", word, name);
  }
  if (const std::string hint = closest_spelling(*sub, word); !hint.empty()) {
    message += fmt::format(" (did you mean '{}'?)", hint);
  }
  print_usage_error(ctx, UsageError{"CLI-0001", message, name});
  return static_cast<int>(ExitCode::Usage);
}

int dispatch_cache(const Cli& cli, const Globals& g, Context& ctx) {
  const cmd::CacheEnv env{ctx.in,
                          ctx.err,
                          ctx.stdin_tty,
                          ctx.stderr_tty,
                          g.color == ColorMode::Always || (g.color == ColorMode::Auto && ctx.stdout_tty),
                          ctx.record_io != nullptr ? ctx.record_io : &cmd::c_api_record_io()};
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::CacheOutcome outcome = cmd::run_cache(cli.cache(), g, env, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope; text and csv print them on stderr.
  if (g.format != Format::Json && g.format != Format::Fb) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_info(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "info", {Format::Text, Format::Json, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::InfoOutcome outcome = cmd::run_info(cli.info(), g, target.stream());
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // A successful json or fb run carries the diagnostics in the envelope; text and failures print them on stderr.
  if (code != ExitCode::Ok || (g.format != Format::Json && g.format != Format::Fb)) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// `ovt hdr` (§12.2.11, WI-3.532): text, json, fb and the per-frame csv of --measure.
int dispatch_hdr(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "hdr", {Format::Text, Format::Json, Format::Csv, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::HdrOutcome outcome = cmd::run_hdr(cli.hdr(), g, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // A successful json or fb run carries the diagnostics in the envelope; text, csv and failures print them on stderr.
  if (code != ExitCode::Ok || (g.format != Format::Json && g.format != Format::Fb)) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// `ovt metrics` (§12.2.9, WI-3.530): text, json, fb and csv; vmaf-json is refused until WI-3.310a.
int dispatch_metrics(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad =
          check_format(g, "metrics", {Format::Text, Format::Json, Format::Csv, Format::Fb, Format::VmafJson})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::MetricsOutcome outcome = cmd::run_metrics(cli.metrics(), g, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope; text and csv print them on stderr.
  if (g.format != Format::Json && g.format != Format::Fb) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_plugins(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "plugins", {Format::Text, Format::Json, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::PluginsOutcome outcome = cmd::run_plugins(cli.plugins(), g, target.stream());
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope; text prints them on stderr.
  if (g.format != Format::Json && g.format != Format::Fb) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_doctor(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "doctor", {Format::Text, Format::Json})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::DoctorOutcome outcome = cmd::run_doctor(cli.doctor(), g, target.stream());
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope; text prints them on stderr.
  if (g.format != Format::Json && g.format != Format::Fb) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_probe(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "probe", {Format::Text, Format::Json, Format::Csv, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  if (const auto issue = cmd::check_probe_args(cli.probe(), g)) {
    print_usage_error(ctx, UsageError{issue->code, issue->message, issue->command});
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::ProbeOutcome outcome = cmd::run_probe(cli.probe(), g, target.stream(), ctx.err);
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope; text, csv and failures print them on stderr.
  const bool in_output =
      (code == ExitCode::Ok || code == ExitCode::Corrupt) && (g.format == Format::Json || g.format == Format::Fb);
  if (!in_output) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_syntax(const Cli& cli, const Globals& globals, Context& ctx, bool as_units) {
  const cmd::SyntaxArgs& args = cli.syntax();
  Globals g = globals;
  // --trace implies --format text (§12.2.3); an explicit other --format is CLI-0006 (run_syntax).
  if (args.trace && !g.format_from_flag) {
    g.format = Format::Text;
  }
  if (const auto bad =
          check_format(g, as_units ? "units" : "syntax", {Format::Text, Format::Json, Format::Fb, Format::Csv})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::SyntaxOutcome outcome = cmd::run_syntax(args, as_units, g, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // A successful json or fb run carries the diagnostics in the envelope; text, csv and failures print them on stderr.
  if (code != ExitCode::Ok || (g.format != Format::Json && g.format != Format::Fb)) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_index(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "index", {Format::Text, Format::Json, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::IndexOutcome outcome = cmd::run_index(cli.index(), g, target.stream(), {ctx.err, ctx.stderr_tty});
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope (also for exit 5 and 7, whose result is still written); text
  // and failures print them on stderr.
  const bool in_output = (code == ExitCode::Ok || code == ExitCode::Corrupt || code == ExitCode::Cancelled) &&
                         (g.format == Format::Json || g.format == Format::Fb);
  if (!in_output) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_frames(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "frames", {Format::Text, Format::Json, Format::Csv, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::FramesOutcome outcome = cmd::run_frames(cli.frames(), g, target.stream(), {ctx.err, ctx.stderr_tty});
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json and fb carry the diagnostics in the envelope (also for exit 5 and 7, whose result is still written); text,
  // csv and failures print them on stderr.
  const bool in_output = (code == ExitCode::Ok || code == ExitCode::Corrupt || code == ExitCode::Cancelled) &&
                         (g.format == Format::Json || g.format == Format::Fb);
  if (!in_output) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// `ovt analyze` (WI-2.521a): the records stream to the output as the analysis delivers them.
int dispatch_analyze(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(
          g, "analyze",
          {Format::Text, Format::Json, Format::Fb, Format::Csv, Format::MvCsv, Format::Yuview, Format::AomInspect})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::AnalyzeOutcome outcome = cmd::run_analyze(cli.analyze(), g, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  if (!outcome.diagnostics_written) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

int dispatch_stats(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "stats", {Format::Text, Format::Json, Format::Csv})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::StatsOutcome outcome = cmd::run_stats(cli.stats(), g, target.stream());
  if (outcome.usage) {
    static_cast<void>(target.close(ExitCode::Usage));
    if (g.output != "-") {
      static_cast<void>(std::remove(g.output.c_str()));
    }
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  const auto closed = target.close(code);
  // json carries the diagnostics in the envelope when the result is written; otherwise they go to stderr.
  const bool in_output = code == ExitCode::Ok && g.format == Format::Json;
  if (!in_output) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// `ovt dump --diff A B` (WI-1.507b): no input stream; -o is the report, as for the other commands.
int dispatch_dump_diff(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = cmd::check_diff_usage(cli.dump(), g)) {
    print_usage_error(ctx, UsageError{bad->code, bad->message, bad->command});
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  const cmd::DiffOutcome outcome = cmd::run_dump_diff(cli.dump(), g, target.stream());
  const auto closed = target.close(outcome.code);
  if (!outcome.diagnostics_written) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(outcome.code);
}

// `ovt dump` opens its own picture output: -o names the pictures there, not the result (§12.2.6).
int dispatch_dump(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "dump", {Format::Text, Format::Json, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  if (!cli.dump().diff.empty()) {
    return dispatch_dump_diff(cli, g, ctx);
  }
  const cmd::DumpStreams io{ctx.out, ctx.err, cli.given("output"), ctx.stdout_tty, ctx.stderr_tty};
  const cmd::DumpOutcome outcome = cmd::run_dump(cli.dump(), g, io);
  if (outcome.usage) {
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  if (!outcome.diagnostics_written) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed) {
    report(ctx, g,
           Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", outcome.failed_path), std::nullopt, ""});
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// `ovt extract` writes its stream where `ovt dump` writes its pictures: -o names the stream, not the result (§12.2.7).
int dispatch_extract(const Cli& cli, const Globals& g, Context& ctx) {
  if (const auto bad = check_format(g, "extract", {Format::Text, Format::Json, Format::Fb})) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  const cmd::ExtractStreams io{ctx.out, ctx.err, cli.given("output"), ctx.stdout_tty, ctx.stderr_tty};
  const cmd::ExtractOutcome outcome = cmd::run_extract(cli.extract(), g, io);
  if (outcome.usage) {
    print_usage_error(ctx, UsageError{outcome.usage->code, outcome.usage->message, outcome.usage->command});
    return static_cast<int>(ExitCode::Usage);
  }
  ExitCode code = outcome.code;
  if (cancel_requested()) {
    code = ExitCode::Cancelled;
  }
  if (!outcome.diagnostics_written) {
    for (const Diagnostic& d : outcome.diagnostics) {
      report(ctx, g, d);
    }
  }
  if (outcome.write_failed) {
    report(ctx, g,
           Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", outcome.failed_path), std::nullopt, ""});
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

// The subcommand that was parsed, run; nullopt when none of them was (completion, --version or nothing).
std::optional<int> dispatch_subcommand(const Cli& cli, const Globals& g, Context& ctx) {
  if (cli.info().app->parsed()) {
    return dispatch_info(cli, g, ctx);
  }
  if (cli.probe().app->parsed()) {
    return dispatch_probe(cli, g, ctx);
  }
  if (cli.index().app->parsed()) {
    return dispatch_index(cli, g, ctx);
  }
  if (cli.frames().app->parsed()) {
    return dispatch_frames(cli, g, ctx);
  }
  if (cli.stats().app->parsed()) {
    return dispatch_stats(cli, g, ctx);
  }
  if (cli.analyze().app->parsed()) {
    return dispatch_analyze(cli, g, ctx);
  }
  if (cli.hdr().app->parsed()) {
    return dispatch_hdr(cli, g, ctx);
  }
  if (cli.metrics().app->parsed()) {
    return dispatch_metrics(cli, g, ctx);
  }
  if (cli.syntax().app->parsed() || cli.syntax().units->parsed()) {
    return dispatch_syntax(cli, g, ctx, cli.syntax().units->parsed());
  }
  if (cli.cache().app->parsed()) {
    return dispatch_cache(cli, g, ctx);
  }
  if (cli.plugins().app->parsed()) {
    return dispatch_plugins(cli, g, ctx);
  }
  if (cli.doctor().app->parsed()) {
    return dispatch_doctor(cli, g, ctx);
  }
  if (cli.dump().app->parsed()) {
    return dispatch_dump(cli, g, ctx);
  }
  if (cli.extract().app->parsed()) {
    return dispatch_extract(cli, g, ctx);
  }
  return std::nullopt;
}

int dispatch(const Cli& cli, const Globals& g, Context& ctx) {
  const bool version = cli.raw().version;
  if (!version) {
    if (const std::optional<int> code = dispatch_subcommand(cli, g, ctx)) {
      return *code;
    }
  }
  if (!version && !cli.completion()->parsed()) {
    print_usage_error(ctx, UsageError{"CLI-0001", "a subcommand is required", std::string(kName)});
    return static_cast<int>(ExitCode::Usage);
  }
  const bool completion = !version;
  // #101 (accepted): --version supports text/json; completion rejects only a --format flag.
  const auto bad = version ? check_format(g, "--version", {Format::Json, Format::Text})
                           : (g.format_from_flag ? check_format(g, "completion", {Format::Text}) : std::nullopt);
  if (bad) {
    print_usage_error(ctx, *bad);
    return static_cast<int>(ExitCode::Usage);
  }
  OutputTarget target(ctx, g);
  if (auto d = target.open()) {
    report(ctx, g, *d);
    return static_cast<int>(ExitCode::Io);
  }
  bool ok = true;
  if (completion) {
    const std::string_view script = completion_script(ctx, cli.raw().shell);
    ok = std::fwrite(script.data(), 1, script.size(), target.stream()) == script.size();
  } else {
    ok = write_version(g, target.stream());
  }
  const ExitCode code = cancel_requested() ? ExitCode::Cancelled : ExitCode::Ok;
  const auto closed = target.close(code);
  if (!ok || closed) {
    report(
        ctx, g,
        closed.value_or(Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.output), std::nullopt, ""}));
    return static_cast<int>(ExitCode::Io);
  }
  return static_cast<int>(code);
}

}  // namespace

std::string_view format_name(Format f) noexcept {
  switch (f) {
    case Format::Json:
      return "json";
    case Format::Fb:
      return "fb";
    case Format::Csv:
      return "csv";
    case Format::Yuview:
      return "yuview";
    case Format::AomInspect:
      return "aom-inspect";
    case Format::MvCsv:
      return "mv-csv";
    case Format::VmafJson:
      return "vmaf-json";
    case Format::Text:
      break;
  }
  return "text";
}

std::optional<Format> parse_format(std::string_view name) noexcept {
  if (name == "yuview-csv") {  // older spelling, alias of yuview (§12.2.0)
    return Format::Yuview;
  }
  for (const Format f : {Format::Text, Format::Json, Format::Fb, Format::Csv, Format::Yuview, Format::AomInspect,
                         Format::MvCsv, Format::VmafJson}) {
    if (format_name(f) == name) {
      return f;
    }
  }
  return std::nullopt;
}

unsigned effective_threads(const Globals& g) noexcept {
  if (g.threads != 0) {
    return g.threads;
  }
  return std::clamp(std::thread::hardware_concurrency(), 1U, kMaxDefaultThreads);
}

void apply_plugin_search_path(const Globals& g) {
  if (g.plugin_dirs_from_flag) {
    // §12.1.2: the flag replaces the variable. The host reads the process environment, so the variable is removed
    // before the first scan; the platform defaults follow the flag's directories (§12.3.11 with no variable set).
    static_cast<void>(unsetenv("OVT_PLUGIN_PATH"));  // NOLINT(concurrency-mt-unsafe): before any worker thread
  }
  for (const std::string& dir : g.plugin_dirs) {
    static_cast<void>(ovt_plugins_add_search_path(dir.c_str()));  // a repeated directory keeps its first position
  }
}

CLI::Option* Cli::add_choice(CLI::App& app, const std::string& name, std::string& var, const std::string& help,
                             std::vector<std::string> canonical, std::vector<std::string> extra) {
  std::vector<std::string> accepted = canonical;
  accepted.insert(accepted.end(), extra.begin(), extra.end());
  CLI::Option* opt = app.add_option(name, var, help)->check(CLI::IsMember(accepted));
  choices_[opt] = std::move(canonical);
  return opt;
}

const std::vector<std::string>* Cli::choices(const CLI::Option* opt) const {
  const auto it = choices_.find(opt);
  return it == choices_.end() ? nullptr : &it->second;
}

bool Cli::given(std::string_view long_name) const {
  const CLI::Option* opt = app_.get_option_no_throw("--" + std::string(long_name));
  return opt != nullptr && opt->count() > 0;
}

Cli::Cli()
    : app_("Open Video Tools: bitstream, container and quality analysis for H.264, H.265 and AV1", OVT_CLI_NAME_VALUE) {
  app_.require_subcommand(0, 1);
  app_.fallthrough();   // global options are accepted before or after the subcommand (§12.1.2)
  app_.allow_extras();  // unknown words are reported by parse() as CLI-0001 with a spelling hint
  app_.set_help_flag("-h,--help", "Help for the tool or the subcommand")->group("Global options");
  app_.option_defaults()->group("Global options");
  add_choice(app_, "-f,--format", raw_.format, "Output encoding (default: json if stdout is not a TTY, else text)",
             {"json", "fb", "csv", "yuview", "text", "aom-inspect", "mv-csv", "vmaf-json"}, {"yuview-csv"});
  app_.add_flag("--pretty", raw_.pretty, "2-space-indented JSON regardless of the TTY test");
  app_.add_flag("--compact", raw_.compact, "Single-line JSON regardless of the TTY test");
  app_.add_option("-o,--output", raw_.output, "Write the result to a file instead of stdout");
  app_.add_option("--cache-dir", raw_.cache_dir, "Location of the on-disk cache (env OVT_CACHE_DIR)");
  app_.add_flag("--no-cache", raw_.no_cache, "Neither read nor write the cache");
  app_.add_option("--plugin-dir", raw_.plugin_dirs, "Additional plugin directory, repeatable (env OVT_PLUGIN_PATH)")
      ->allow_extra_args(false);
  app_.add_option("--threads", raw_.threads,
                  "Worker threads; 0 = hardware concurrency, capped at 16 (env OVT_THREADS)");
  add_choice(app_, "--log-level", raw_.log_level, "Log threshold for stderr, default warn (env OVT_LOG_LEVEL)",
             {"trace", "debug", "info", "warn", "error", "fatal", "off"});
  app_.add_option("--log-file", raw_.log_file, "Append log lines to this file instead of stderr");
  app_.add_flag("--partial-ok", raw_.partial_ok, "Keep a partial --output file on exit 5 or 7");
  app_.add_flag("--progress", raw_.progress, "Emit progress to stderr");
  app_.add_flag("--time", raw_.time, "Append a timing object to the result");
  app_.add_flag("-q,--quiet", raw_.quiet, "Equivalent to --log-level error");
  add_choice(app_, "--color", raw_.color, "ANSI colour in text output", {"auto", "always", "never"});
  app_.add_flag("-V,--version", raw_.version, "Print the version and exit");
  app_.add_flag("--json", raw_.json, "Alias of --format json")->group("Aliases");
  app_.add_flag("--text", raw_.text, "Alias of --format text")->group("Aliases");
  app_.add_flag("--flatbuffers", raw_.flatbuffers, "Alias of --format fb")->group("Aliases");

  cmd::add_cache_command(*this, cache_);
  cmd::add_doctor_command(*this, doctor_);
  cmd::add_dump_command(*this, dump_);
  cmd::add_analyze_command(*this, analyze_);
  cmd::add_extract_command(*this, extract_);
  cmd::add_index_command(*this, index_);
  cmd::add_frames_command(*this, frames_);
  cmd::add_hdr_command(*this, hdr_);
  cmd::add_stats_command(*this, stats_);
  cmd::add_info_command(*this, info_);
  cmd::add_metrics_command(*this, metrics_);
  cmd::add_plugins_command(*this, plugins_);
  cmd::add_probe_command(*this, probe_);
  cmd::add_syntax_command(*this, syntax_);
  add_input_options(app_);  // --input-format, --raw-format, --raw-candidates on every command with a `file`
  completion_ = app_.add_subcommand("completion", "Shell completion scripts (bash, zsh, fish)");
  add_choice(*completion_, "shell", raw_.shell, "Shell to print the completion script for", {"bash", "zsh", "fish"})
      ->required();
}

// §12.2.0 `--no-cache` ("neither read nor write the cache") and `--cache-dir` / $OVT_CACHE_DIR reach the library
// here: an analysis session opens the process default cache by itself (ovt_analysis_open, chapter 7 §7.5.5), so
// without this the flags governed only the StreamIndex cache of `ovt index`, and `ovt analyze --no-cache` still read
// and wrote frame records (#1792). A directory is passed only when the user named one; otherwise NULL lets the library
// resolve the same platform default. `ovt cache` sets both again for its own commands (cmd/cache.cpp).
void apply_cache_globals(const Globals& g) {
  if (g.no_cache) {
    static_cast<void>(ovt_cache_set_enabled(0));
    return;
  }
  // The directory is process-wide and persists: NULL restores the §6.7.1 rule, so an earlier run's --cache-dir (or
  // `ovt cache`'s own setting) does not carry over into a run that named none. Not g.cache_dir: that is resolved
  // through ctx, which need not be the environment the library reads.
  static_cast<void>(ovt_cache_set_dir(g.cache_dir_given ? g.cache_dir.c_str() : nullptr));
  static_cast<void>(ovt_cache_set_enabled(1));
}

int run(const std::vector<std::string>& args, Context& ctx) {
  // FR-CLI-010; the writers are locale independent anyway. Runs before any thread exists.
  static_cast<void>(std::setlocale(LC_NUMERIC, "C"));  // NOLINT(concurrency-mt-unsafe)
  Cli cli;
  if (const auto stop = parse(cli, args, ctx)) {
    return *stop;
  }
  Resolved res = resolve(cli, ctx);
  if (res.error || !res.globals) {
    print_usage_error(ctx, res.error.value_or(UsageError{}));
    return static_cast<int>(ExitCode::Usage);
  }
  Globals g = *res.globals;
  StdinSpool spool;  // removes its file on every way out of run()
  if (const auto stop = prepare_stdin_input(cli, g, ctx, spool)) {
    return *stop;
  }
  apply_cache_globals(g);

  LogTarget log{ctx.err, g.format == Format::Json, false, g.log_level};
  std::FILE* log_file = nullptr;
  if (!g.log_file.empty()) {
    log_file = std::fopen(g.log_file.c_str(), "ab");
    if (log_file == nullptr) {
      report(ctx, g, Diagnostic{"Error", "CLI-0004", fmt::format("cannot write '{}'", g.log_file), std::nullopt, ""});
      return static_cast<int>(ExitCode::Io);
    }
    log.file = log_file;
  }
  log.color = log_file == nullptr && !log.json &&
              (g.color == ColorMode::Always || (g.color == ColorMode::Auto && ctx.stderr_tty));
  ovt_set_log_level(g.log_level);
  ovt_set_logger(&library_log, &log);
  g_active_log = &log;
  if (g.log_level <= OVT_LOG_DEBUG) {
    write_log_line(log, OVT_LOG_DEBUG, "cli",
                   fmt::format("{} {}: format {}, threads {}, cache {}", kName, OVT_VERSION_FULL, format_name(g.format),
                               effective_threads(g), g.no_cache ? "off" : g.cache_dir));
  }
  const int code = dispatch(cli, g, ctx);
  g_active_log = nullptr;
  ovt_set_logger(nullptr, nullptr);
  if (log_file != nullptr) {
    static_cast<void>(std::fclose(log_file));
  }
  return code;
}

void log_message(int level, std::string_view module, std::string_view msg) noexcept {
  if (g_active_log != nullptr && level >= g_active_log->level) {
    write_log_line(*g_active_log, level, module, msg);
  }
}

void install_signal_handlers() {
  struct sigaction sa{};
  sa.sa_handler = &ovt_cli_on_signal;
  sigemptyset(&sa.sa_mask);
  static_cast<void>(sigaction(SIGINT, &sa, nullptr));
  static_cast<void>(sigaction(SIGTERM, &sa, nullptr));
}

bool cancel_requested() noexcept {
  return g_signal_count.load() > 0;
}

void set_cancel_hook(void (*fn)(void*), void* arg) noexcept {
  g_cancel_arg.store(arg);
  g_cancel_fn.store(fn);
}

void reset_cancel_state_for_testing() noexcept {
  g_signal_count.store(0);
  set_cancel_hook(nullptr, nullptr);
}

ProgressReporter::ProgressReporter(std::FILE* err, bool tty, std::string stage, std::string unit, Clock clock)
    : err_(err), tty_(tty), stage_(std::move(stage)), unit_(std::move(unit)), clock_(std::move(clock)) {
  if (!clock_) {
    clock_ = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  }
  start_ = clock_();
}

void ProgressReporter::update(double fraction, std::uint64_t done, std::uint64_t total) {
  const double f = std::clamp(fraction, 0.0, 1.0);
  const int percent = static_cast<int>(f * 100.0);
  if (percent <= last_percent_) {
    return;
  }
  last_percent_ = percent;
  std::string line;
  if (tty_) {
    constexpr int kBar = 10;
    const int filled = percent * kBar / 100;
    std::string eta = "--:--";
    if (f > 0.0) {
      const auto left = std::llround((clock_() - start_) * (1.0 - f) / f);
      eta = left >= 3600 ? fmt::format("{:02}:{:02}:{:02}", left / 3600, left / 60 % 60, left % 60)
                         : fmt::format("{:02}:{:02}", left / 60, left % 60);
    }
    line = fmt::format("\r[{}{}] {}% {} {}/{} ETA {}\x1b[K", std::string(static_cast<std::size_t>(filled), '#'),
                       std::string(static_cast<std::size_t>(kBar - filled), ' '), percent, unit_, done, total, eta);
  } else {
    line = fmt::format("{{\"progress\":{},\"done\":{},\"total\":{},\"stage\":{}}}\n", percent / 100.0, done, total,
                       json_quote(stage_));
  }
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), err_));
  static_cast<void>(std::fflush(err_));
}

void ProgressReporter::finish() {
  if (tty_ && last_percent_ >= 0) {
    static_cast<void>(std::fputc('\n', err_));
  }
}

}  // namespace ovt::cli
