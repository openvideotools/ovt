// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-A.411 (#1736, Reviewer D's ruling): 9- to 11-bit planes on a GLES 3.0 pl_gpu without EXT_texture_norm16 go to
// R16F, holding the half float of code / 65535 (render/src/pipeline/plane_format.h). The conversion cases run in
// every render test build; the upload cases run in ovt_tests_render_gles on Mesa's surfaceless GLES: the 3.0 lane has
// no norm16 under the version override (gles_context.h), and the "GLES 3.2 with EXT_texture_norm16" registration
// (gles/CMakeLists.txt, OVT_REQUIRE_R16) has it. A plane is read back by sampling it in a small GLES 3.00 program
// that writes round(value * 65535) to an R16UI target, so the check is on what a shader sees, as in the render passes.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "ovt/render/probe.h"
#include "pipeline/plane_format.h"

#if defined(OVT_RENDER_GLES_TEST) && defined(__linux__) && !defined(__ANDROID__)
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <libplacebo/log.h>
#include <libplacebo/opengl.h>

#include <array>

#include "color/h273_map.h"
#include "gles_context.h"
#include "ovt/render/video_surface.h"
#include "pipeline/frame_upload.h"
#include "pipeline/render_params.h"
#include "render_test_support.h"
#include "surface/output_download.h"
#endif

namespace {

namespace d = ovt::render::detail;

// IEEE 754 binary16 -> double, for the checks (finite values only).
double half_to_double(std::uint16_t h) {
  const int exponent = (h >> 10U) & 0x1F;
  const double mantissa = h & 0x3FFU;
  const double value = exponent == 0 ? std::ldexp(mantissa, -24) : std::ldexp(1024.0 + mantissa, exponent - 25);
  return (h & 0x8000U) != 0 ? -value : value;
}

}  // namespace

TEST_CASE("render_plane_format: every 11-bit code survives code / 65535 as a half float", "[fast][render]") {
  int worst = 0;
  for (std::uint32_t c = 0; c < 2048; ++c) {
    const std::uint16_t h = d::unorm16_to_half(static_cast<std::uint16_t>(c));
    const long back = std::lround(half_to_double(h) * 65535.0);
    worst = std::max(worst, static_cast<int>(std::abs(back - static_cast<long>(c))));
  }
  CHECK(worst == 0);
  // The nearest half: no other half float is closer to c / 65535 (round to nearest, ties to even).
  int not_nearest = 0;
  for (std::uint32_t c = 1; c < 4096; ++c) {
    const std::uint16_t h = d::unorm16_to_half(static_cast<std::uint16_t>(c));
    const double want = c / 65535.0;
    const double err = std::abs(half_to_double(h) - want);
    if (std::abs(half_to_double(static_cast<std::uint16_t>(h + 1)) - want) < err ||
        std::abs(half_to_double(static_cast<std::uint16_t>(h - 1)) - want) < err) {
      ++not_nearest;
    }
  }
  CHECK(not_nearest == 0);
  CHECK(d::unorm16_to_half(0) == 0);
  CHECK(d::unorm16_to_half(65535) == 0x3C00);  // 1.0
  // 12-bit codes merge in a half float: why 12-bit pictures are refused on the fallback.
  int merged = 0;
  for (std::uint32_t c = 2048; c < 4096; ++c) {
    merged += std::lround(half_to_double(d::unorm16_to_half(static_cast<std::uint16_t>(c))) * 65535.0) != c ? 1 : 0;
  }
  CHECK(merged == 1024);
}

#if !defined(OVT_RENDER_GLES_TEST)
TEST_CASE("render_plane_format: ovt doctor's gpu probe reports r16_unorm", "[fast][render][vulkan]") {
  const std::string probe = ovt_render_probe_json();
  if (probe.find(R"("available":true)") == std::string::npos) {
    if (std::getenv("OVT_REQUIRE_VULKAN") != nullptr) {  // NOLINT(concurrency-mt-unsafe): test setup
      FAIL("CI host without a Vulkan device: " << probe);
    }
    SKIP("no Vulkan device: " << probe);
  }
  INFO(probe);
  CHECK(probe.find(R"("r16_unorm":true)") != std::string::npos);  // every Vulkan pl_gpu has R16 UNORM
}
#endif

#if defined(OVT_RENDER_GLES_TEST) && defined(__linux__) && !defined(__ANDROID__)

namespace {

using ovt::render::test::OwnedPicture;

bool require_r16() {
  return std::getenv("OVT_REQUIRE_R16") != nullptr;  // NOLINT(concurrency-mt-unsafe): test
}

// A pl_opengl on the test's surfaceless GLES context (gles_context.h).
class Gl {
 public:
  Gl() {
    const std::string& reason = ovt::render::test::make_gles_current();
    if (!reason.empty()) {
      if (std::getenv("OVT_REQUIRE_VULKAN") != nullptr) {  // NOLINT(concurrency-mt-unsafe): test setup
        FAIL("CI host without a surfaceless Mesa GLES context: " << reason);
      }
      SKIP(reason);
    }
    struct pl_log_params log_params = {};
    log_params.log_level = PL_LOG_ERR;
    log_ = pl_log_create(PL_API_VER, &log_params);
    struct pl_opengl_params params = pl_opengl_default_params;
    params.get_proc_addr = eglGetProcAddress;
    params.egl_display = eglGetCurrentDisplay();
    params.egl_context = eglGetCurrentContext();
    params.allow_software = true;  // llvmpipe
    gl_ = pl_opengl_create(log_, &params);
    REQUIRE(gl_ != nullptr);
  }
  ~Gl() {
    pl_opengl_destroy(&gl_);
    pl_log_destroy(&log_);
  }
  Gl(const Gl&) = delete;
  Gl& operator=(const Gl&) = delete;
  Gl(Gl&&) = delete;
  Gl& operator=(Gl&&) = delete;

  [[nodiscard]] pl_gpu gpu() const { return gl_->gpu; }

 private:
  pl_log log_ = nullptr;
  pl_opengl gl_ = nullptr;
};

GLuint compile(GLenum type, const char* src) {
  const GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  std::array<char, 512> info{};
  glGetShaderInfoLog(s, static_cast<GLsizei>(info.size()), nullptr, info.data());
  INFO("shader log: " << info.data());
  REQUIRE(ok == GL_TRUE);
  return s;
}

// The codes a shader sees in plane texture `tex` of w x h: round(texelFetch(tex).r * 65535) per sample, through an
// R16UI render target (colour-renderable in core GLES 3.0).
std::vector<std::uint32_t> sampled_codes(pl_gpu gpu, pl_tex tex, int w, int h) {
  unsigned int target = 0;
  const GLuint name = pl_opengl_unwrap(gpu, tex, &target, nullptr, nullptr);
  REQUIRE(name != 0);
  REQUIRE(target == GL_TEXTURE_2D);
  const GLuint vs = compile(GL_VERTEX_SHADER, R"(#version 300 es
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})");
  const GLuint fs = compile(GL_FRAGMENT_SHADER, R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D plane;
layout(location = 0) out highp uvec4 code;
void main() {
  float v = texelFetch(plane, ivec2(gl_FragCoord.xy), 0).r;
  code = uvec4(uint(floor(v * 65535.0 + 0.5)), 0u, 0u, 1u);
})");
  const GLuint prog = glCreateProgram();
  glAttachShader(prog, vs);
  glAttachShader(prog, fs);
  glLinkProgram(prog);
  GLint linked = 0;
  glGetProgramiv(prog, GL_LINK_STATUS, &linked);
  REQUIRE(linked == GL_TRUE);
  GLuint rb = 0;
  GLuint fbo = 0;
  GLuint vao = 0;
  glGenRenderbuffers(1, &rb);
  glBindRenderbuffer(GL_RENDERBUFFER, rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_R16UI, w, h);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
  REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  glGenVertexArrays(1, &vao);
  glBindVertexArray(vao);
  glViewport(0, 0, w, h);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glUseProgram(prog);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, name);
  // Complete without mipmaps (libplacebo sets the filters only when it samples the texture itself).
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glUniform1i(glGetUniformLocation(prog, "plane"), 0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  std::vector<std::uint32_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
  glReadPixels(0, 0, w, h, GL_RGBA_INTEGER, GL_UNSIGNED_INT, rgba.data());
  const GLenum gl_error = glGetError();
  glBindTexture(GL_TEXTURE_2D, 0);
  glBindVertexArray(0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glUseProgram(0);
  glDeleteVertexArrays(1, &vao);
  glDeleteFramebuffers(1, &fbo);
  glDeleteRenderbuffers(1, &rb);
  glDeleteProgram(prog);
  glDeleteShader(vs);
  glDeleteShader(fs);
  REQUIRE(gl_error == GL_NO_ERROR);
  std::vector<std::uint32_t> codes;
  codes.reserve(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    codes.push_back(rgba[i]);
  }
  return codes;
}

// A w x 2 4:2:0 limited-range BT.2020 PQ picture of `bits`, luma = x % (1 << bits) in both rows, chroma neutral.
OwnedPicture ramp_picture(std::uint32_t w, std::uint8_t bits) {
  OwnedPicture pic(w, 2, bits, 1, 2);
  pic.pic.color.primaries = 9;
  pic.pic.color.transfer = 16;
  pic.pic.color.matrix = 9;
  const std::uint32_t codes = 1U << bits;
  for (std::uint32_t y = 0; y < 2; ++y) {
    for (std::uint32_t x = 0; x < w; ++x) {
      pic.set(0, x, y, x % codes);
    }
  }
  pic.fill_plane(1, codes / 2);
  pic.fill_plane(2, codes / 2);
  pic.pic.generation = 1;
  return pic;
}

std::string upload(pl_gpu gpu, const OwnedPicture& pic, d::FrameSlot& slot) {
  d::H273NoticeLog notice_log;
  std::vector<std::string> notices;
  return d::upload_picture(gpu, pic.pic, slot, notice_log, notices);
}

// The upload and the sampled codes of the (1 << bits) x 2 ramp; `format` is the plane format it must have landed on.
void check_ramp(pl_gpu gpu, const char* format, std::uint8_t bits = 10) {
  const std::uint32_t codes = 1U << bits;
  const OwnedPicture pic = ramp_picture(codes, bits);
  d::FrameSlot slot;
  const std::string err = upload(gpu, pic, slot);
  INFO("upload: " << err);
  REQUIRE(err.empty());
  CHECK(std::string(slot.tex[0]->params.format->name) == format);
  CHECK(slot.frame.repr.bits.sample_depth == 16);  // the same normalized values as R16 UNORM
  CHECK(slot.frame.repr.bits.color_depth == bits);
  const auto w = static_cast<int>(codes);
  const std::vector<std::uint32_t> luma = sampled_codes(gpu, slot.tex[0], w, 2);
  int wrong = 0;
  for (std::uint32_t i = 0; i < luma.size(); ++i) {
    wrong += luma[i] != i % codes ? 1 : 0;
  }
  CHECK(wrong == 0);
  const std::vector<std::uint32_t> cb = sampled_codes(gpu, slot.tex[1], w / 2, 1);
  CHECK(std::count(cb.begin(), cb.end(), codes / 2) == w / 2);
  d::destroy_slot(gpu, slot);
}

}  // namespace

TEST_CASE("render_plane_format: a 10-bit PQ luma ramp 0..1023 uploads and samples exactly on GLES",
          "[fast][render][gles][gles_r16]") {
  const Gl gl;
  if (require_r16()) {
    // AT3: the GLES 3.2 lane must keep R16 UNORM, and fails if EXT_texture_norm16 is missing there.
    REQUIRE(d::r16_unorm_available(gl.gpu()));
    check_ramp(gl.gpu(), "r16");
  } else {
    // AT1: the harness's GLES 3.0 lane has no sampleable R16, so the plane is R16F and still exact.
    REQUIRE_FALSE(d::r16_unorm_available(gl.gpu()));
    check_ramp(gl.gpu(), "r16hf");
  }
}

TEST_CASE("render_plane_format: the forced R16F fallback is exact where R16 exists too",
          "[fast][render][gles][gles_r16]") {
  const Gl gl;
  const d::ScopedHalfPlanesForTest forced(true);
  check_ramp(gl.gpu(), "r16hf");
  check_ramp(gl.gpu(), "r16hf", 11);  // 11 bits are the most the fallback keeps exactly
}

// Hidden tag: only the ctest registration that sets OVT_RENDER_FORCE_NO_R16=1 on the GLES 3.2 lane runs it
// (gles/CMakeLists.txt), since the switch is read once per process.
TEST_CASE("render_plane_format: OVT_RENDER_FORCE_NO_R16=1 forces R16F where R16 exists", "[.gles_force_env]") {
  REQUIRE(std::getenv("OVT_RENDER_FORCE_NO_R16") != nullptr);  // NOLINT(concurrency-mt-unsafe): test
  const Gl gl;
  REQUIRE(d::r16_unorm_available(gl.gpu()));  // the probe still reports the GPU's own format
  CHECK(d::half_planes_forced());
  // Reviewer D's R1: the switch announces itself once per process, on the first upload it changes.
  const OwnedPicture pic = ramp_picture(1024, 10);
  const std::string notice = "OVT_RENDER_FORCE_NO_R16=1: 2-byte planes use R16F (test-only switch)";
  for (int round = 0; round < 2; ++round) {
    d::FrameSlot slot;
    d::H273NoticeLog notice_log;
    std::vector<std::string> notices;
    REQUIRE(d::upload_picture(gl.gpu(), pic.pic, slot, notice_log, notices).empty());
    CHECK(std::count(notices.begin(), notices.end(), notice) == (round == 0 ? 1 : 0));
    d::destroy_slot(gl.gpu(), slot);
  }
  check_ramp(gl.gpu(), "r16hf");
}

TEST_CASE("render_plane_format: 12-bit planes are refused on the R16F fallback", "[fast][render][gles][gles_r16]") {
  // AT2. On the 3.0 lane without forcing, on the 3.2 lane forced.
  const Gl gl;
  const d::ScopedHalfPlanesForTest forced(true);
  const OwnedPicture pic = ramp_picture(64, 12);
  d::FrameSlot slot;
  CHECK(upload(gl.gpu(), pic, slot) == "RND-0001 picture rejected: 12-bit planes need a sampleable r16 format");
  CHECK_FALSE(slot.valid);
  d::destroy_slot(gl.gpu(), slot);
  if (require_r16()) {
    d::ScopedHalfPlanesForTest::set(false);
    d::FrameSlot r16_slot;
    CHECK(upload(gl.gpu(), pic, r16_slot).empty());  // R16 UNORM takes 12 bits
    d::destroy_slot(gl.gpu(), r16_slot);
  }
}

TEST_CASE("render_plane_format: half subnormal codes 1-3 survive sampling on the test GPU", "[fast][render][gles]") {
  // Reviewer D's condition: the device line logs the same probe as "subnormals yes|no" (NATIVE GL:).
  const Gl gl;
  std::string err;
  const int sampled = d::half_subnormals_sampled(gl.gpu(), err);
  INFO("probe: " << err);
  CHECK(sampled == 1);
}

TEST_CASE("render_plane_format: R16 and the forced R16F fallback render alike at zoom 1.5",
          "[fast][render][gles_r16]") {
  // Reviewer D's optional check: the same 10-bit 4:2:0 picture, scaled (bilinear sampling of both formats), drawn to
  // Rgba16F once on R16 UNORM and once on the forced fallback, within 1/1023 per channel. BT.709 SDR, so the output
  // follows the sampled values closely: with PQ content to this scRGB target, libplacebo's tone mapping magnifies the
  // drivers' filtering differences near its clip point (llvmpipe: 0.0044 on a few pixels). The PQ form without any
  // tone or gamut mapping is test_android_native_gl.cpp's Pq10 window case, which agrees within 1/1023.
  if (!require_r16()) {
    SKIP("needs R16 UNORM: the GLES 3.2 lane (OVT_REQUIRE_R16) runs it");
  }
  constexpr std::uint32_t kPw = 64;
  constexpr std::uint32_t kPh = 48;
  constexpr int kVw = 96;
  constexpr int kVh = 72;
  OwnedPicture pic(kPw, kPh, 10, 1, 2);  // BT.709 limited range (OwnedPicture's default)
  for (std::uint32_t y = 0; y < kPh; ++y) {
    for (std::uint32_t x = 0; x < kPw; ++x) {
      pic.set(0, x, y, 64U + ((x * 13U + y * 7U) % 877U));
    }
  }
  for (std::uint8_t p = 1; p < 3; ++p) {
    for (std::uint32_t y = 0; y < kPh / 2; ++y) {
      for (std::uint32_t x = 0; x < kPw / 2; ++x) {
        pic.set(p, x, y, 64U + (((x + p) * 29U + y * 11U) % 897U));
      }
    }
  }
  // Rgba16F: GLES offers no readable Rgb10A2 target in libplacebo; half floats are finer than 1/1023 here.
  auto surface = ovt::render::test::surface_or_skip(kVw, kVh, ovt::render::DisplayTarget::OffscreenFormat::Rgba16F);
  ovt::render::ViewState view;
  view.zoom = 1.5;
  view.pan_x = kPw / 2.0;
  view.pan_y = kPh / 2.0;
  std::array<ovt::render::detail::OutputPixels, 2> out;
  const d::ScopedHalfPlanesForTest forced(false);
  for (std::size_t i = 0; i < out.size(); ++i) {
    d::ScopedHalfPlanesForTest::set(i == 1);
    pic.pic.generation = 1 + i;  // a new generation: uploaded again, on the other format
    surface->set_frame(pic.pic);
    surface->render(view);
    INFO("last_error: " << surface->last_error());
    REQUIRE(std::string(surface->last_error()).empty());
    REQUIRE(ovt::render::detail::download_output(*surface, out.at(i)));
  }
  d::ScopedHalfPlanesForTest::set(false);
  REQUIRE(out[0].bytes.size() == out[1].bytes.size());
  REQUIRE(out[0].texel_bytes == 8);
  double worst = 0.0;
  double brightest = 0.0;
  for (std::size_t i = 0; i + 7 < out[0].bytes.size(); i += 8) {
    for (std::size_t ch = 0; ch < 3; ++ch) {  // R, G, B; alpha is 1 in both
      std::array<double, 2> v{};
      for (std::size_t k = 0; k < 2; ++k) {
        const std::vector<std::uint8_t>& b = out.at(k).bytes;
        v.at(k) = half_to_double(static_cast<std::uint16_t>(b[i + (2 * ch)] | (b[i + (2 * ch) + 1] << 8U)));
      }
      worst = std::max(worst, std::abs(v[0] - v[1]));
      brightest = std::max(brightest, v[0]);
    }
  }
  INFO("worst difference " << worst << ", brightest " << brightest);
  CHECK(brightest > 0.0);        // something was drawn
  CHECK(worst <= 1.0 / 1023.0);  // within one 10-bit step
}

// #1985 (Reviewer D): why ToneMap::Auto's contrast recovery cannot apply, for its one log line per surface. Mesa's
// GLES has renderable RGBA formats on both lanes, so the reason is empty there; a pass libplacebo turned off is one.
TEST_CASE("render_plane_format: contrast recovery's reason is empty where a renderable RGBA format exists (#1985)",
          "[fast][render][gles]") {
  const Gl gl;
  CHECK(d::contrast_recovery_unavailable(gl.gpu(), false).empty());
  CHECK(d::contrast_recovery_unavailable(gl.gpu(), true) == "libplacebo turned it off after an error in its pass");
  CHECK(d::contrast_recovery_unavailable(nullptr, true).empty());
}

#endif  // OVT_RENDER_GLES_TEST
