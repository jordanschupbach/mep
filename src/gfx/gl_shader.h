#ifndef MEP_GFX_GL_SHADER_H
#define MEP_GFX_GL_SHADER_H

// Small GLSL compile/link helper shared by the 2D and (later) 3D pieces
// of the native backend. Not part of gl_loader.h since it's a thin
// convenience on top of the raw function pointers there, not itself part
// of the GL binding.

#include "gfx/gl_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

// Compiles one shader stage. Returns 0 and prints the compile log to
// stderr on failure.
GLuint gfxgl_compile_shader_stage(GLenum type, const char *source);

// Links a vertex+fragment shader pair into a program, deleting both
// shader objects afterward either way (a linked program keeps its own
// copy). Returns 0 and prints the link log to stderr on failure.
GLuint gfxgl_link_shader_program(GLuint vertex_shader, GLuint fragment_shader);

// Convenience: compiles and links a vertex+fragment source pair in one
// call. Returns 0 on any failure (already logged by the two calls above).
GLuint gfxgl_build_program(const char *vertex_source, const char *fragment_source);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
namespace gl {
inline GLuint CompileShaderStage(GLenum type, const char *source) { return gfxgl_compile_shader_stage(type, source); }
inline GLuint LinkShaderProgram(GLuint vertex_shader, GLuint fragment_shader) {
    return gfxgl_link_shader_program(vertex_shader, fragment_shader);
}
inline GLuint BuildProgram(const char *vertex_source, const char *fragment_source) {
    return gfxgl_build_program(vertex_source, fragment_source);
}
}  // namespace gl
}  // namespace gfx
#endif

#endif  // MEP_GFX_GL_SHADER_H
