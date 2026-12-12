#include "gfx/gl_shader.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/mem.h"

// Callers pass shader bodies with no #version line of their own (see
// each shader source's own comment) -- this is prepended instead, so the
// same GLSL body compiles on both desktop GL 3.3 core and, under
// Emscripten, WebGL2/GLES 3.0, which needs its own #version token and
// (unlike desktop, where it's implied) an explicit default float
// precision.
#ifdef __EMSCRIPTEN__
static const char *const kGlslPreamble = "#version 300 es\nprecision highp float;\n";
#else
static const char *const kGlslPreamble = "#version 330 core\n";
#endif

GLuint gfxgl_compile_shader_stage(GLenum type, const char *source) {
    const GLuint shader = gfxglCreateShader(type);
    const char *sources[2] = {kGlslPreamble, source};
    gfxglShaderSource(shader, 2, sources, NULL);
    gfxglCompileShader(shader);
    GLint compiled = 0;
    gfxglGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == 0) {
        GLint log_len = 0;
        gfxglGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_len);
        const size_t n = (size_t)(log_len > 0 ? log_len : 1);
        char *log = (char *)xcalloc(n, 1);
        gfxglGetShaderInfoLog(shader, (GLsizei)n, NULL, log);
        fprintf(stderr, "gfx::gl: shader compile failed: %s\n", log);
        free(log);
        gfxglDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint gfxgl_link_shader_program(GLuint vertex_shader, GLuint fragment_shader) {
    const GLuint program = gfxglCreateProgram();
    gfxglAttachShader(program, vertex_shader);
    gfxglAttachShader(program, fragment_shader);
    gfxglLinkProgram(program);
    GLint linked = 0;
    gfxglGetProgramiv(program, GL_LINK_STATUS, &linked);
    gfxglDeleteShader(vertex_shader);
    gfxglDeleteShader(fragment_shader);
    if (linked == 0) {
        GLint log_len = 0;
        gfxglGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_len);
        const size_t n = (size_t)(log_len > 0 ? log_len : 1);
        char *log = (char *)xcalloc(n, 1);
        gfxglGetProgramInfoLog(program, (GLsizei)n, NULL, log);
        fprintf(stderr, "gfx::gl: program link failed: %s\n", log);
        free(log);
        gfxglDeleteProgram(program);
        return 0;
    }
    return program;
}

GLuint gfxgl_build_program(const char *vertex_source, const char *fragment_source) {
    const GLuint vs = gfxgl_compile_shader_stage(GL_VERTEX_SHADER, vertex_source);
    if (vs == 0) return 0;
    const GLuint fs = gfxgl_compile_shader_stage(GL_FRAGMENT_SHADER, fragment_source);
    if (fs == 0) {
        gfxglDeleteShader(vs);
        return 0;
    }
    return gfxgl_link_shader_program(vs, fs);
}
