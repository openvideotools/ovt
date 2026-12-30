// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// JNI glue of the Android app (chapter 13 §13.4.4, JNI block; WI-0.050). The ovt_jni_* functions are registered on
// org.openvideotools.studio.OvtNative from JNI_OnLoad; they are internal to the app, live in no public header and
// call only the C API of chapter 12. Every body is noexcept: errors are returned, never thrown into the JVM.
// WI-0.050 provides ovt_jni_version; WI-0.051 adds open_fd/close (plus ovt_jni_info_json and ovt_jni_file_size,
// additive helpers of the debug overlay and of the 64-bit size check); WI-0.052 (surface, headroom, display) and
// WI-0.053 (plugin paths) add the rest of the block. #1624 adds ovt_jni_analysis_probe, WI-A.400 resize/visibility.

#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "embedded_upload_timing.h"
#include "hdr_surface.h"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/io.h"
#include "ovt/plugins.h"
#include "ovt/status.h"
#include "ovt/version.h"
#include "ovt_model_generated.h"

#if OVT_HDR_SURFACE_NATIVE
#include <span>

#include "ovt/render/display_caps.h"
#include "platform/android_egl_rules.h"
#include "platform/display_caps_android_rules.h"
#endif

namespace {

constexpr const char* kLogTag = "OVT";
constexpr const char* kNativeClass = "org/openvideotools/studio/OvtNative";
// Debug builds only (android/app/src/debug): the test hooks of the instrumentation tests (#849).
constexpr const char* kTestClass = "org/openvideotools/studio/OvtNativeTest";

// One opened file: the descriptor-backed ovt_File and the container sniffed on it (the container must be closed
// first, ovt_file_close() documents the order). The jlong handed to Kotlin is a pointer to this.
struct Session {
  ovt_File* file = nullptr;
  ovt_Container* container = nullptr;
};

Session* session_from(jlong handle) noexcept {
  return reinterpret_cast<Session*>(handle);
}

// RAII for GetStringUTFChars so that every return path releases the characters.
class Utf8 {
 public:
  Utf8(JNIEnv* env, jstring value) : env_(env), value_(value) {
    if (value != nullptr) {
      chars_ = env->GetStringUTFChars(value, nullptr);
    }
  }
  ~Utf8() {
    if (chars_ != nullptr) {
      env_->ReleaseStringUTFChars(value_, chars_);
    }
  }
  Utf8(const Utf8&) = delete;
  Utf8& operator=(const Utf8&) = delete;
  Utf8(Utf8&&) = delete;
  Utf8& operator=(Utf8&&) = delete;
  [[nodiscard]] const char* get() const noexcept { return chars_; }

 private:
  JNIEnv* env_;
  jstring value_;
  const char* chars_ = nullptr;
};

// JSON string body (without quotes) of @p text: quotes, backslashes and control characters escaped.
std::string json_escape(const char* text) {
  std::string out;
  for (const char* p = text != nullptr ? text : ""; *p != '\0'; ++p) {
    const auto c = static_cast<unsigned char>(*p);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += static_cast<char>(c);
    } else if (c < 0x20) {
      static constexpr const char* kHex = "0123456789abcdef";
      out += "\\u00";
      out += kHex[c >> 4U];
      out += kHex[c & 0xFU];
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

void log_failure(const char* what, ovt_status status) {
  __android_log_print(ANDROID_LOG_ERROR, kLogTag, "%s: %s, last error %s", what, ovt_status_string(status),
                      ovt_last_error_json());
}

void close_session(Session* session) noexcept {
  if (session == nullptr) {
    return;
  }
  ovt_container_close(session->container);  // NULL is a no-op
  ovt_file_close(session->file);            // closes the descriptor adopted in ovt_jni_open_fd
  delete session;
}

// Handles of one analysis probe, released in reverse order of creation (the analysis session before its stream).
struct ProbeHandles {
  ovt_Stream* stream = nullptr;
  ovt_Analysis* analysis = nullptr;
  ovt_Buffer index{};
  ovt_Buffer frame{};
  ProbeHandles() = default;
  ProbeHandles(const ProbeHandles&) = delete;
  ProbeHandles& operator=(const ProbeHandles&) = delete;
  ProbeHandles(ProbeHandles&&) = delete;
  ProbeHandles& operator=(ProbeHandles&&) = delete;
  ~ProbeHandles() {
    ovt_buffer_free(&frame);
    ovt_buffer_free(&index);
    ovt_analysis_close(analysis);  // NULL is a no-op
    ovt_stream_close(stream);
  }
};

std::string probe_error(const char* step, ovt_status status) {
  log_failure(step, status);
  return std::string(R"({"error":")") + step + ": " + json_escape(ovt_status_string(status)) + R"(","last_error":)" +
         ovt_last_error_json() + "}";
}

// The body of ovt_jni_analysis_probe (see there).
std::string analysis_probe(const Session* session, int track_index, int decode_index) {
  if (session == nullptr) {
    return probe_error("session", OVT_E_INVALID_ARG);
  }
  ProbeHandles h;
  ovt_status status = ovt_stream_open(session->container, track_index, &h.stream);
  if (status != OVT_OK) {
    return probe_error("ovt_stream_open", status);
  }
  status = ovt_stream_build_index(h.stream, nullptr, &h.index);
  if (status != OVT_OK) {
    return probe_error("ovt_stream_build_index", status);
  }
  status = ovt_analysis_open(h.stream, nullptr, &h.analysis);  // the codec's default plugin (§7.5.1)
  if (status != OVT_OK) {
    return probe_error("ovt_analysis_open", status);
  }
  status = ovt_analysis_frame(h.analysis, decode_index, 0, nullptr, &h.frame);
  if (status != OVT_OK) {
    return probe_error("ovt_analysis_frame", status);
  }
  flatbuffers::Verifier verifier(h.frame.data, h.frame.size);
  if (!ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    return probe_error("FrameAnalysis verifier", OVT_E_CORRUPT);
  }
  const ovt::fb::FrameAnalysis* fa = ovt::fb::GetFrameAnalysis(h.frame.data);
  std::size_t blocks = 0;
  std::size_t leaves = 0;
  if (fa->blocks() != nullptr) {
    blocks = fa->blocks()->size();
    for (const ovt::fb::Block* block : *fa->blocks()) {
      if (block->children() == nullptr || block->children()->size() == 0) {
        ++leaves;
      }
    }
  }
  const std::size_t cells =
      fa->grid() == nullptr ? 0 : static_cast<std::size_t>(fa->grid()->cells_w()) * fa->grid()->cells_h();
  const std::size_t mvs = fa->mvs() == nullptr ? 0 : fa->mvs()->size();
  return std::string(R"({"plugin":")") + json_escape(ovt_analysis_plugin_id(h.analysis)) + R"(","codec":)" +
         std::to_string(ovt_stream_codec(h.stream)) + R"(,"decode_index":)" + std::to_string(decode_index) +
         R"(,"blocks":)" + std::to_string(blocks) + R"(,"leaf_blocks":)" + std::to_string(leaves) + R"(,"cells":)" +
         std::to_string(cells) + R"(,"mvs":)" + std::to_string(mvs) + "}";
}

}  // namespace

extern "C" {

// ovt_version_string() plus build information: {"version":"<x.y.z>","build":<ovt_build_info_json()>}. The version
// string is digits, dots and a suffix without quotes, and the build information is already JSON, so no escaping is
// needed. Returns null (no pending Java exception other than NewStringUTF's own) when memory runs out.
static jstring ovt_jni_version(JNIEnv* env, jclass /*clazz*/) noexcept {
  try {
    const std::string json =
        std::string(R"({"version":")") + ovt_version_string() + R"(","build":)" + ovt_build_info_json() + "}";
    return env->NewStringUTF(json.c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_version: %s", error.what());
    return nullptr;
  }
}

// ovt_file_open_fd(fd, size, take_ownership = 1, name) + ovt_container_open (§13.4.4 item 3). The descriptor comes
// from ParcelFileDescriptor.detachFd(), so ownership passes here at the call: it is closed on every failure path
// too (ovt_file_open_fd documents that), and by ovt_jni_close() on success. Returns 0 on error.
static jlong ovt_jni_open_fd(JNIEnv* env, jclass /*clazz*/, jint fd, jlong size, jstring display_name) noexcept {
  try {
    const Utf8 name(env, display_name);
    // A negative size (ParcelFileDescriptor.getStatSize() of -1) means unknown: 0 lets the library fstat.
    const uint64_t known_size = size > 0 ? static_cast<uint64_t>(size) : 0;
    auto session = std::unique_ptr<Session, decltype(&close_session)>(new Session(), &close_session);
    ovt_status status = ovt_file_open_fd(fd, known_size, /*take_ownership=*/1, name.get(), &session->file);
    if (status != OVT_OK) {
      log_failure("ovt_file_open_fd", status);
      return 0;
    }
    // Acceptance test 1 of WI-0.051 greps for exactly this line.
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "opened fd size=%llu",
                        static_cast<unsigned long long>(ovt_file_size(session->file)));
    status = ovt_container_open(session->file, &session->container);
    if (status != OVT_OK) {
      log_failure("ovt_container_open", status);
      return 0;
    }
    return reinterpret_cast<jlong>(session.release());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_open_fd: %s", error.what());
    return 0;
  }
}

// `ovt_plugins_add_search_path(dir)` (§13.4.6; PluginStore.kt calls it once per allowed directory, in search
// order). The spec signature returns void, so a refused directory (non-OK status) is only logged, never thrown.
static void ovt_jni_add_plugin_path(JNIEnv* env, jclass /*clazz*/, jstring dir) noexcept {
  const Utf8 path(env, dir);
  if (path.get() == nullptr) {
    return;
  }
  const ovt_status status = ovt_plugins_add_search_path(path.get());
  if (status != OVT_OK) {
    log_failure("ovt_plugins_add_search_path", status);
    return;
  }
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "plugin path added: %s", path.get());
}

// `ovt_plugins_list`: the PluginList FlatBuffer (chapter 06 §6.3) as bytes, or null on failure. Scans first when no
// scan has run. The instrumentation test of WI-0.053 looks for the stub's id in it.
static jbyteArray ovt_jni_plugins_list(JNIEnv* env, jclass /*clazz*/) noexcept {
  ovt_Buffer buffer{};
  const ovt_status status = ovt_plugins_list(&buffer);
  if (status != OVT_OK) {
    log_failure("ovt_plugins_list", status);
    return nullptr;
  }
  jbyteArray result = env->NewByteArray(static_cast<jsize>(buffer.size));
  if (result != nullptr && buffer.size > 0) {
    env->SetByteArrayRegion(result, 0, static_cast<jsize>(buffer.size), reinterpret_cast<const jbyte*>(buffer.data));
  }
  ovt_buffer_free(&buffer);
  return result;
}

static void ovt_jni_close(JNIEnv* /*env*/, jclass /*clazz*/, jlong session) noexcept {
  close_session(session_from(session));
}

// Size of the opened file in bytes as ovt_file_size() reports it (64-bit; acceptance test 2); 0 for no session.
static jlong ovt_jni_file_size(JNIEnv* /*env*/, jclass /*clazz*/, jlong session) noexcept {
  const Session* s = session_from(session);
  return s == nullptr ? 0 : static_cast<jlong>(ovt_file_size(s->file));
}

// The debug overlay's JSON: the file, the sniffed container format and one entry per track. SPEC-ASSUMPTION(#417):
// the FlatBuffer-to-JSON printer behind `ovt info` (WI-1.500) does not exist yet, so a track entry carries the
// size of its TrackInfo FlatBuffer (ovt_container_track_info) instead of the decoded fields; WI-1.500 can replace
// this with the printer's output without changing the JNI signature.
static jstring ovt_jni_info_json(JNIEnv* env, jclass /*clazz*/, jlong session) noexcept {
  const Session* s = session_from(session);
  if (s == nullptr) {
    return nullptr;
  }
  try {
    std::string json = std::string(R"({"name":")") + json_escape(ovt_file_display_name(s->file)) + R"(","size":)" +
                       std::to_string(ovt_file_size(s->file)) + R"(,"format":")" +
                       json_escape(ovt_container_format(s->container)) + R"(","track_count":)";
    const int count = ovt_container_track_count(s->container);
    json += std::to_string(count) + R"(,"tracks":[)";
    for (int i = 0; i < count; ++i) {
      ovt_Buffer buffer{};
      const ovt_status status = ovt_container_track_info(s->container, i, &buffer);
      json += (i > 0 ? "," : "") + std::string(R"({"index":)") + std::to_string(i);
      if (status == OVT_OK) {
        json += R"(,"track_info_bytes":)" + std::to_string(buffer.size);
      } else {
        json += R"(,"error":")" + json_escape(ovt_status_string(status)) + "\"";
      }
      json += "}";
      ovt_buffer_free(&buffer);
    }
    json += "]}";
    return env->NewStringUTF(json.c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_info_json: %s", error.what());
    return nullptr;
  }
}

// #1624: analyses one frame of a track of the session through the C API, as the app's analysis band does
// (ovt_stream_open, ovt_stream_build_index, ovt_analysis_open with the codec's default plugin, ovt_analysis_frame),
// and reports what came back:
// {"plugin":"<id>","codec":<ovt.fb.Codec>,"decode_index":<n>,"blocks":<n>,"leaf_blocks":<n>,"cells":<n>,"mvs":<n>},
// or {"error":"<step>: <status>","last_error":<ovt_last_error_json()>}. It is the emulator check that a bundled
// analysis plugin loads from nativeLibraryDir and yields block data (AnalysisPluginTest); internal like every
// ovt_jni_* entry. Null only when memory runs out.
static jstring ovt_jni_analysis_probe(JNIEnv* env, jclass /*clazz*/, jlong session, jint track_index,
                                      jint decode_index) noexcept {
  try {
    const std::string json = analysis_probe(session_from(session), track_index, decode_index);
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "analysis probe: %s", json.c_str());
    return env->NewStringUTF(json.c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_analysis_probe: %s", error.what());
    return nullptr;
  }
}

// WI-0.052, WI-A.400 (#849): HdrSurfaceView's SurfaceHolder callbacks, OvtNative.nativeSurface* and nativeSetVisible
// (ovt_jni_surface_attach/_resize/_detach, ovt_jni_set_visible), kept by hdr_surface.cpp. One surface per process.
static jboolean ovt_jni_surface_attach(JNIEnv* env, jclass /*clazz*/, jlong /*session*/, jobject surface) noexcept {
  if (surface == nullptr) {
    return JNI_FALSE;
  }
  ANativeWindow* window = ANativeWindow_fromSurface(env, surface);  // one reference, handed to hdr_surface_attach
  return ovt::android_shell::hdr_surface_attach(window) ? JNI_TRUE : JNI_FALSE;
}

static jboolean ovt_jni_surface_resize(JNIEnv* /*env*/, jclass /*clazz*/, jlong /*session*/, jint width,
                                       jint height) noexcept {
  return ovt::android_shell::hdr_surface_resize(width, height) ? JNI_TRUE : JNI_FALSE;
}

static void ovt_jni_surface_detach(JNIEnv* /*env*/, jclass /*clazz*/, jlong /*session*/) noexcept {
  ovt::android_shell::hdr_surface_detach();
}

static void ovt_jni_set_visible(JNIEnv* /*env*/, jclass /*clazz*/, jlong /*session*/, jboolean visible) noexcept {
  ovt::android_shell::hdr_set_visible(visible == JNI_TRUE);
}

// Debug-only test hook (OvtNativeTest, WI-A.400 AT2): the window bookkeeping in SurfaceStats order; null on OOM.
static jlongArray ovt_jni_surface_stats(JNIEnv* env, jclass /*clazz*/) noexcept {
  const ovt::android_shell::SurfaceLifecycle::Stats s = ovt::android_shell::hdr_surface_stats();
  const std::array<jlong, 10> values{s.held,
                                     static_cast<jlong>(s.acquired),
                                     static_cast<jlong>(s.released),
                                     static_cast<jlong>(s.inits),
                                     static_cast<jlong>(s.failures),
                                     static_cast<jlong>(s.resizes),
                                     s.width,
                                     s.height,
                                     s.visible ? 1 : 0,
                                     s.ready ? 1 : 0};
  jlongArray out = env->NewLongArray(static_cast<jsize>(values.size()));
  if (out != nullptr) {
    env->SetLongArrayRegion(out, 0, static_cast<jsize>(values.size()), values.data());
  }
  return out;
}

#if OVT_HDR_SURFACE_NATIVE
// WI-4.458: what libovt-render's display_probe() answers now, as one line of key=value fields (strings quoted).
static std::string display_caps_line() {
  const ovt::render::DisplayCaps caps = ovt::render::display_probe(ovt::render::DisplayTarget{});
  std::array<char, 512> line{};
  std::snprintf(line.data(), line.size(),
                "hdr_capable=%d hdr_active=%d supports_pq=%d supports_hlg=%d max_nits=%.1f min_nits=%.4f "
                "max_fall_nits=%.1f headroom=%.3f potential_headroom=%.3f source=\"%s\" reason=\"%s\" detail=\"%s\"",
                caps.hdr_capable ? 1 : 0, caps.hdr_active ? 1 : 0, caps.supports_pq ? 1 : 0, caps.supports_hlg ? 1 : 0,
                static_cast<double>(caps.max_nits), static_cast<double>(caps.min_nits),
                static_cast<double>(caps.max_fall_nits), static_cast<double>(caps.headroom),
                static_cast<double>(caps.potential_headroom), static_cast<const char*>(caps.source),
                static_cast<const char*>(caps.reason), static_cast<const char*>(caps.platform_detail));
  return line.data();
}

// One logcat line per change, on a tag of its own (OVT_CAPS): the reason it carries can name RND-0050, and the
// WI-A.401b / WI-0.052 tests count RND-0050 and "dataspace=" lines under OVT_HDR and OVT.
static void log_display_caps() {
  __android_log_print(ANDROID_LOG_INFO, "OVT_CAPS", "display caps: %s", display_caps_line().c_str());
}
#endif

// Debug-only test hooks of WI-A.401b part 2 (OvtNativeTest, HdrSurfaceTest): forced HDR types (null: the real
// ones), the libovt-render EGL faults, a reset, and the producer state as text.
static void ovt_jni_force_hdr_types(JNIEnv* env, jclass /*clazz*/, jintArray types) noexcept {
  try {
    std::vector<std::int32_t> values;
    if (types != nullptr) {
      values.resize(static_cast<std::size_t>(env->GetArrayLength(types)));
      env->GetIntArrayRegion(types, 0, static_cast<jsize>(values.size()), values.data());
    }
    ovt::android_shell::hdr_force_hdr_types_for_test(values.data(), values.size(), types != nullptr);
#if OVT_HDR_SURFACE_NATIVE
    // WI-4.458: the same forced types reach libovt-render's display probe, so the app's DisplayCaps follows.
    if (ovt::render::detail::force_android_hdr_types_for_test(std::span<const std::int32_t>(values),
                                                              types != nullptr)) {
      log_display_caps();
    }
#endif
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_force_hdr_types: %s", error.what());
  }
}

static void ovt_jni_fail_hdr(JNIEnv* /*env*/, jclass /*clazz*/, jint dataspace_rc,
                             jboolean fail_window_surface) noexcept {
  ovt::android_shell::hdr_fail_for_test(dataspace_rc, fail_window_surface == JNI_TRUE);
}

static void ovt_jni_force_half_planes(JNIEnv* /*env*/, jclass /*clazz*/, jboolean force) noexcept {
  ovt::android_shell::hdr_force_half_planes_for_test(force == JNI_TRUE);
}

static void ovt_jni_allow_sdr_native(JNIEnv* /*env*/, jclass /*clazz*/, jboolean allow) noexcept {
  ovt::android_shell::hdr_allow_sdr_native_for_test(allow == JNI_TRUE);
}

static jboolean ovt_jni_sdr_native_allowed(JNIEnv* /*env*/, jclass /*clazz*/) noexcept {
  return ovt::android_shell::hdr_sdr_native_allowed_for_test() ? JNI_TRUE : JNI_FALSE;
}

static void ovt_jni_reset_hdr(JNIEnv* /*env*/, jclass /*clazz*/) noexcept {
  ovt::android_shell::hdr_reset_for_test();
#if OVT_HDR_SURFACE_NATIVE
  try {
    if (ovt::render::detail::force_android_hdr_types_for_test({}, false)) {  // the report Kotlin pushed stays
      log_display_caps();
    }
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_reset_hdr: %s", error.what());
  }
#endif
}

#if OVT_HDR_SURFACE_NATIVE
static jstring ovt_jni_display_caps(JNIEnv* env, jclass /*clazz*/) noexcept {
  try {
    return env->NewStringUTF(display_caps_line().c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_display_caps: %s", error.what());
    return nullptr;
  }
}
#else
static jstring ovt_jni_display_caps(JNIEnv* /*env*/, jclass /*clazz*/) noexcept {
  return nullptr;  // no libovt-render in this build: no display probe
}
#endif

// #1968 (Reviewer D): libovt-render's readback of each NATIVE frame at window points (x, y pairs from the top left;
// null or empty: off), and the last frame's line ("" before one; null without libovt-render).
static void ovt_jni_native_readback_points(JNIEnv* env, jclass /*clazz*/, jintArray xy) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  try {
    std::vector<jint> values;
    if (xy != nullptr) {
      values.resize(static_cast<std::size_t>(env->GetArrayLength(xy)));
      env->GetIntArrayRegion(xy, 0, static_cast<jsize>(values.size()), values.data());
    }
    std::vector<ovt::render::detail::ReadbackPoint> points;
    for (std::size_t i = 0; i + 1 < values.size(); i += 2) {
      points.push_back({values[i], values[i + 1]});
    }
    ovt::render::detail::native_readback_points_for_test(std::move(points));
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_native_readback_points: %s", error.what());
  }
#else
  static_cast<void>(env);
  static_cast<void>(xy);
#endif
}

static jlong ovt_jni_native_first_composition(JNIEnv* /*env*/, jclass /*clazz*/) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  return static_cast<jlong>(ovt::render::detail::native_first_composition_ns_for_test());
#else
  return 0;
#endif
}

static jlong ovt_jni_native_first_present(JNIEnv* /*env*/, jclass /*clazz*/) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  return static_cast<jlong>(ovt::render::detail::native_first_present_ns_for_test());
#else
  return 0;
#endif
}

static jstring ovt_jni_native_readback(JNIEnv* env, jclass /*clazz*/) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  try {
    return env->NewStringUTF(ovt::render::detail::native_readback_for_test().c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_native_readback: %s", error.what());
    return nullptr;
  }
#else
  static_cast<void>(env);
  return nullptr;
#endif
}

static jstring ovt_jni_native_first_readback(JNIEnv* env, jclass /*clazz*/) noexcept {
#if OVT_HDR_SURFACE_NATIVE
  try {
    return env->NewStringUTF(ovt::render::detail::native_first_readback_for_test().c_str());
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_native_first_readback: %s", error.what());
    return nullptr;
  }
#else
  static_cast<void>(env);
  return nullptr;
#endif
}

static jstring ovt_jni_hdr_surface_state(JNIEnv* env, jclass /*clazz*/) noexcept {
  return env->NewStringUTF(ovt::android_shell::hdr_surface_test_state().c_str());
}

static jstring ovt_jni_time_hdr_upload(JNIEnv* env, jclass /*clazz*/, jboolean force_half, jint frames) noexcept {
  return env->NewStringUTF(ovt::android_shell::hdr_time_upload_for_test(force_half == JNI_TRUE, frames).c_str());
}

static jstring ovt_jni_probe_codes(JNIEnv* env, jclass /*clazz*/, jboolean force_half) noexcept {
  return env->NewStringUTF(ovt::android_shell::probe_codes_for_test(force_half == JNI_TRUE).c_str());
}

static void ovt_jni_set_headroom(JNIEnv* /*env*/, jclass /*clazz*/, jlong /*session*/, jfloat hdr_sdr_ratio) noexcept {
  ovt::android_shell::hdr_set_headroom(hdr_sdr_ratio);
#if OVT_HDR_SURFACE_NATIVE
  try {
    if (ovt::render::detail::set_android_headroom(hdr_sdr_ratio)) {  // only past the 5 % threshold
      log_display_caps();
    }
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_set_headroom: %s", error.what());
  }
#endif
}

// SPEC-ASSUMPTION(#436): the JNI block of §13.4.4 has no way to tell native code which HDR types the display has,
// which the §10.4.3 encoding rule needs. This entry takes the arguments of WI-4.458's nativeSetDisplayCaps.
// The entry is here, registered with the other OvtNative methods (WI-4.458, #1770), and forwards the report to
// libovt-render's display probe (set_android_display(), display_caps_android_rules.h), so libovt-render has no JNI.
static void ovt_jni_set_display_caps(JNIEnv* env, jclass /*clazz*/, jlong /*session*/, jintArray hdr_types,
                                     jfloat max_nits, jfloat min_nits, jfloat max_fall_nits, jfloat hdr_sdr_ratio,
                                     jint api_level) noexcept {
  try {
    std::vector<std::int32_t> types;
    if (hdr_types != nullptr) {
      types.resize(static_cast<std::size_t>(env->GetArrayLength(hdr_types)));
      env->GetIntArrayRegion(hdr_types, 0, static_cast<jsize>(types.size()), types.data());
    }
    ovt::android_shell::hdr_set_display(types, {max_nits, min_nits, max_fall_nits, hdr_sdr_ratio, api_level});
#if OVT_HDR_SURFACE_NATIVE
    // WI-4.458: the app's DisplayCaps (display_probe()) re-probes through the watcher when the caps changed.
    if (ovt::render::detail::set_android_display(std::span<const std::int32_t>(types), max_nits, min_nits,
                                                 max_fall_nits, hdr_sdr_ratio, api_level)) {
      log_display_caps();
    }
#endif
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni_set_display_caps: %s", error.what());
  }
}

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    return JNI_ERR;
  }
  jclass native_class = env->FindClass(kNativeClass);
  if (native_class == nullptr) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni: class %s not found", kNativeClass);
    return JNI_ERR;
  }
  // Kotlin name, JNI signature, function (§13.4.4 JNI block).
  const std::array<JNINativeMethod, 14> methods{{
      {"version", "()Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_version)},
      {"openFd", "(IJLjava/lang/String;)J", reinterpret_cast<void*>(&ovt_jni_open_fd)},
      {"close", "(J)V", reinterpret_cast<void*>(&ovt_jni_close)},
      {"fileSize", "(J)J", reinterpret_cast<void*>(&ovt_jni_file_size)},
      {"infoJson", "(J)Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_info_json)},
      {"nativeSurfaceCreated", "(JLandroid/view/Surface;)Z", reinterpret_cast<void*>(&ovt_jni_surface_attach)},
      {"nativeSurfaceChanged", "(JII)Z", reinterpret_cast<void*>(&ovt_jni_surface_resize)},
      {"nativeSurfaceDestroyed", "(J)V", reinterpret_cast<void*>(&ovt_jni_surface_detach)},
      {"nativeSetVisible", "(JZ)V", reinterpret_cast<void*>(&ovt_jni_set_visible)},
      {"setHeadroom", "(JF)V", reinterpret_cast<void*>(&ovt_jni_set_headroom)},
      {"setDisplayCaps", "(J[IFFFFI)V", reinterpret_cast<void*>(&ovt_jni_set_display_caps)},
      {"addPluginPath", "(Ljava/lang/String;)V", reinterpret_cast<void*>(&ovt_jni_add_plugin_path)},
      {"pluginsList", "()[B", reinterpret_cast<void*>(&ovt_jni_plugins_list)},
      {"analysisProbe", "(JII)Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_analysis_probe)},
  }};
  const jint registered = env->RegisterNatives(native_class, methods.data(), static_cast<jint>(methods.size()));
  env->DeleteLocalRef(native_class);
  if (registered != JNI_OK) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni: RegisterNatives failed (%d)", registered);
    return JNI_ERR;
  }
  // The test hooks exist only where the debug source set put OvtNativeTest into the APK.
  jclass test_class = env->FindClass(kTestClass);
  if (test_class == nullptr) {
    env->ExceptionClear();  // a release build: no test hooks
  } else {
    const std::array<JNINativeMethod, 16> test_methods{{
        {"surfaceStats", "()[J", reinterpret_cast<void*>(&ovt_jni_surface_stats)},
        {"forceHdrTypes", "([I)V", reinterpret_cast<void*>(&ovt_jni_force_hdr_types)},
        {"failHdr", "(IZ)V", reinterpret_cast<void*>(&ovt_jni_fail_hdr)},
        {"resetHdr", "()V", reinterpret_cast<void*>(&ovt_jni_reset_hdr)},
        {"hdrSurfaceState", "()Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_hdr_surface_state)},
        {"timeHdrUpload", "(ZI)Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_time_hdr_upload)},
        {"probeCodes", "(Z)Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_probe_codes)},
        {"displayCaps", "()Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_display_caps)},
        {"forceHalfPlanes", "(Z)V", reinterpret_cast<void*>(&ovt_jni_force_half_planes)},
        {"allowSdrNativeForTest", "(Z)V", reinterpret_cast<void*>(&ovt_jni_allow_sdr_native)},
        {"sdrNativeAllowedForTest", "()Z", reinterpret_cast<void*>(&ovt_jni_sdr_native_allowed)},
        {"nativeReadbackPointsForTest", "([I)V", reinterpret_cast<void*>(&ovt_jni_native_readback_points)},
        {"nativeReadbackForTest", "()Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_native_readback)},
        {"nativeFirstReadbackForTest", "()Ljava/lang/String;", reinterpret_cast<void*>(&ovt_jni_native_first_readback)},
        {"nativeFirstCompositionNsForTest", "()J", reinterpret_cast<void*>(&ovt_jni_native_first_composition)},
        {"nativeFirstPresentNsForTest", "()J", reinterpret_cast<void*>(&ovt_jni_native_first_present)},
    }};
    const jint test_registered =
        env->RegisterNatives(test_class, test_methods.data(), static_cast<jint>(test_methods.size()));
    env->DeleteLocalRef(test_class);
    if (test_registered != JNI_OK) {
      __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ovt_jni: RegisterNatives(%s) failed (%d)", kTestClass,
                          test_registered);
      return JNI_ERR;
    }
  }
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "ovt_jni loaded, core %s", ovt_version_string());
  return JNI_VERSION_1_6;
}

}  // extern "C"
