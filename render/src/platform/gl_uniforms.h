// SPDX-FileCopyrightText: 2027 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1989: every OpenGL pass pushes all of its uniforms each time it runs (libplacebo patch 0004's switch). libplacebo
// skips a uniform whose value equals the one it pushed last time, and the Android emulator's GLES translator can
// keep drawing with a wrong value that way (one patch column black); a few glUniform calls per pass cost nothing
// measurable. Vulkan is never affected.
//
// The debug switch for control runs keeps libplacebo's skip: the property debug.ovt.gl_uniform_cache=1 on Android,
// OVT_RENDER_GL_UNIFORM_CACHE=1 elsewhere.

#ifndef OVT_RENDER_SRC_PLATFORM_GL_UNIFORMS_H
#define OVT_RENDER_SRC_PLATFORM_GL_UNIFORMS_H

namespace ovt::render::detail {

// Whether the debug switch keeps libplacebo's skip of unchanged uniforms (read on each call).
bool gl_uniform_cache_kept();

// Sets the switch from gl_uniform_cache_kept(); called before each pl_opengl_create, so a control run can change it
// between windows. Process-wide.
void apply_gl_uniform_policy();

// Host test seam: overrides the debug switch (true keeps the skip) until reset with clear_gl_uniform_cache_for_test().
void keep_gl_uniform_cache_for_test(bool keep);
void clear_gl_uniform_cache_for_test();

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PLATFORM_GL_UNIFORMS_H
