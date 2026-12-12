#include "gfx/gl_loader.h"

#include <stdio.h>
#include <string.h>

void (*gfxglClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = NULL;
void (*gfxglClear)(GLbitfield) = NULL;
void (*gfxglViewport)(GLint, GLint, GLsizei, GLsizei) = NULL;
void (*gfxglEnable)(GLenum) = NULL;
void (*gfxglDisable)(GLenum) = NULL;
void (*gfxglBlendFunc)(GLenum, GLenum) = NULL;
void (*gfxglScissor)(GLint, GLint, GLsizei, GLsizei) = NULL;
void (*gfxglPolygonMode)(GLenum, GLenum) = NULL;
void (*gfxglLineWidth)(GLfloat) = NULL;
void (*gfxglPixelStorei)(GLenum, GLint) = NULL;
GLenum (*gfxglGetError)(void) = NULL;
const GLubyte *(*gfxglGetString)(GLenum) = NULL;
void (*gfxglReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = NULL;
void (*gfxglGenTextures)(GLsizei, GLuint *) = NULL;
void (*gfxglDeleteTextures)(GLsizei, const GLuint *) = NULL;
void (*gfxglBindTexture)(GLenum, GLuint) = NULL;
void (*gfxglTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *) = NULL;
void (*gfxglTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *) = NULL;
void (*gfxglTexParameteri)(GLenum, GLenum, GLint) = NULL;
void (*gfxglActiveTexture)(GLenum) = NULL;
void (*gfxglGenerateMipmap)(GLenum) = NULL;
void (*gfxglGenBuffers)(GLsizei, GLuint *) = NULL;
void (*gfxglDeleteBuffers)(GLsizei, const GLuint *) = NULL;
void (*gfxglBindBuffer)(GLenum, GLuint) = NULL;
void (*gfxglBufferData)(GLenum, GLsizeiptr, const void *, GLenum) = NULL;
void (*gfxglBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *) = NULL;
void (*gfxglGenVertexArrays)(GLsizei, GLuint *) = NULL;
void (*gfxglDeleteVertexArrays)(GLsizei, const GLuint *) = NULL;
void (*gfxglBindVertexArray)(GLuint) = NULL;
void (*gfxglVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) = NULL;
void (*gfxglEnableVertexAttribArray)(GLuint) = NULL;
void (*gfxglDisableVertexAttribArray)(GLuint) = NULL;
GLuint (*gfxglCreateShader)(GLenum) = NULL;
void (*gfxglShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *) = NULL;
void (*gfxglCompileShader)(GLuint) = NULL;
void (*gfxglGetShaderiv)(GLuint, GLenum, GLint *) = NULL;
void (*gfxglGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = NULL;
void (*gfxglDeleteShader)(GLuint) = NULL;
GLuint (*gfxglCreateProgram)(void) = NULL;
void (*gfxglAttachShader)(GLuint, GLuint) = NULL;
void (*gfxglLinkProgram)(GLuint) = NULL;
void (*gfxglGetProgramiv)(GLuint, GLenum, GLint *) = NULL;
void (*gfxglGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = NULL;
void (*gfxglDeleteProgram)(GLuint) = NULL;
void (*gfxglUseProgram)(GLuint) = NULL;
GLint (*gfxglGetUniformLocation)(GLuint, const GLchar *) = NULL;
void (*gfxglUniform1i)(GLint, GLint) = NULL;
void (*gfxglUniform1f)(GLint, GLfloat) = NULL;
void (*gfxglUniform2f)(GLint, GLfloat, GLfloat) = NULL;
void (*gfxglUniform3f)(GLint, GLfloat, GLfloat, GLfloat) = NULL;
void (*gfxglUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat) = NULL;
void (*gfxglUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *) = NULL;
void (*gfxglUniformMatrix3fv)(GLint, GLsizei, GLboolean, const GLfloat *) = NULL;
void (*gfxglUniform1iv)(GLint, GLsizei, const GLint *) = NULL;
void (*gfxglUniform1fv)(GLint, GLsizei, const GLfloat *) = NULL;
void (*gfxglUniform3fv)(GLint, GLsizei, const GLfloat *) = NULL;
void (*gfxglDrawArrays)(GLenum, GLint, GLsizei) = NULL;
void (*gfxglDrawElements)(GLenum, GLsizei, GLenum, const void *) = NULL;
void (*gfxglGenFramebuffers)(GLsizei, GLuint *) = NULL;
void (*gfxglDeleteFramebuffers)(GLsizei, const GLuint *) = NULL;
void (*gfxglBindFramebuffer)(GLenum, GLuint) = NULL;
void (*gfxglFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = NULL;
GLenum (*gfxglCheckFramebufferStatus)(GLenum) = NULL;
void (*gfxglGenRenderbuffers)(GLsizei, GLuint *) = NULL;
void (*gfxglDeleteRenderbuffers)(GLsizei, const GLuint *) = NULL;
void (*gfxglBindRenderbuffer)(GLenum, GLuint) = NULL;
void (*gfxglRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei) = NULL;
void (*gfxglFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint) = NULL;

// The caller-supplied get_proc_address (glXGetProcAddressARB on the
// native backend) hands back a function pointer as void*; every GL entry
// point is resolved through this one helper so a missing symbol is
// reported with its name instead of silently leaving a null function
// pointer that crashes on first use.
static bool load(GfxGLProcAddressFn get_proc_address, void **out, const char *name) {
    void *p = get_proc_address(name);
    if (p == NULL) {
        fprintf(stderr, "gfx::gl: failed to resolve GL function '%s'\n", name);
        return false;
    }
    *out = p;
    return true;
}

bool gfxgl_load_functions(GfxGLProcAddressFn get_proc_address) {
    bool ok = true;
    // (void * -> function pointer through memcpy: the one conversion ISO C
    // leaves undefined, done the way POSIX dlsym callers do.)
#define GFX_GL_LOAD(name)                                                  \
    do {                                                                   \
        void *p_ = NULL;                                                   \
        ok = load(get_proc_address, &p_, "gl" #name) && ok;               \
        if (p_) memcpy(&gfxgl##name, &p_, sizeof p_);                      \
    } while (0)
    GFX_GL_LOAD(ClearColor);
    GFX_GL_LOAD(Clear);
    GFX_GL_LOAD(Viewport);
    GFX_GL_LOAD(Enable);
    GFX_GL_LOAD(Disable);
    GFX_GL_LOAD(BlendFunc);
    GFX_GL_LOAD(Scissor);
#ifndef __EMSCRIPTEN__
    // glPolygonMode doesn't exist on OpenGL ES/WebGL -- resolving it is
    // not required for startup to succeed there; the two call sites
    // (NativeRenderer3DBackend::Enable/DisableWireMode) are themselves
    // compiled out under Emscripten, so the pointer is simply never used.
    GFX_GL_LOAD(PolygonMode);
#endif
    GFX_GL_LOAD(LineWidth);
    GFX_GL_LOAD(PixelStorei);
    GFX_GL_LOAD(GetError);
    GFX_GL_LOAD(GetString);
    GFX_GL_LOAD(ReadPixels);

    GFX_GL_LOAD(GenTextures);
    GFX_GL_LOAD(DeleteTextures);
    GFX_GL_LOAD(BindTexture);
    GFX_GL_LOAD(TexImage2D);
    GFX_GL_LOAD(TexSubImage2D);
    GFX_GL_LOAD(TexParameteri);
    GFX_GL_LOAD(ActiveTexture);
    GFX_GL_LOAD(GenerateMipmap);

    GFX_GL_LOAD(GenBuffers);
    GFX_GL_LOAD(DeleteBuffers);
    GFX_GL_LOAD(BindBuffer);
    GFX_GL_LOAD(BufferData);
    GFX_GL_LOAD(BufferSubData);

    GFX_GL_LOAD(GenVertexArrays);
    GFX_GL_LOAD(DeleteVertexArrays);
    GFX_GL_LOAD(BindVertexArray);
    GFX_GL_LOAD(VertexAttribPointer);
    GFX_GL_LOAD(EnableVertexAttribArray);
    GFX_GL_LOAD(DisableVertexAttribArray);

    GFX_GL_LOAD(CreateShader);
    GFX_GL_LOAD(ShaderSource);
    GFX_GL_LOAD(CompileShader);
    GFX_GL_LOAD(GetShaderiv);
    GFX_GL_LOAD(GetShaderInfoLog);
    GFX_GL_LOAD(DeleteShader);
    GFX_GL_LOAD(CreateProgram);
    GFX_GL_LOAD(AttachShader);
    GFX_GL_LOAD(LinkProgram);
    GFX_GL_LOAD(GetProgramiv);
    GFX_GL_LOAD(GetProgramInfoLog);
    GFX_GL_LOAD(DeleteProgram);
    GFX_GL_LOAD(UseProgram);
    GFX_GL_LOAD(GetUniformLocation);
    GFX_GL_LOAD(Uniform1i);
    GFX_GL_LOAD(Uniform1f);
    GFX_GL_LOAD(Uniform2f);
    GFX_GL_LOAD(Uniform3f);
    GFX_GL_LOAD(Uniform4f);
    GFX_GL_LOAD(UniformMatrix4fv);
    GFX_GL_LOAD(UniformMatrix3fv);
    GFX_GL_LOAD(Uniform1iv);
    GFX_GL_LOAD(Uniform1fv);
    GFX_GL_LOAD(Uniform3fv);

    GFX_GL_LOAD(DrawArrays);
    GFX_GL_LOAD(DrawElements);

    GFX_GL_LOAD(GenFramebuffers);
    GFX_GL_LOAD(DeleteFramebuffers);
    GFX_GL_LOAD(BindFramebuffer);
    GFX_GL_LOAD(FramebufferTexture2D);
    GFX_GL_LOAD(CheckFramebufferStatus);
    GFX_GL_LOAD(GenRenderbuffers);
    GFX_GL_LOAD(DeleteRenderbuffers);
    GFX_GL_LOAD(BindRenderbuffer);
    GFX_GL_LOAD(RenderbufferStorage);
    GFX_GL_LOAD(FramebufferRenderbuffer);
#undef GFX_GL_LOAD
    return ok;
}
