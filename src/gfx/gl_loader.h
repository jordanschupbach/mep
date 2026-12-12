#ifndef MEP_GFX_GL_LOADER_H
#define MEP_GFX_GL_LOADER_H

// A minimal, self-contained OpenGL 3.3 core function-pointer loader for
// Stage B's native backend -- entry points beyond GL 1.1 aren't
// guaranteed to be exported directly by the platform's GL library, so
// they're resolved at runtime via glfwGetProcAddress, the same mechanism
// generated loaders like glad use. Deliberately hand-written rather than
// glad-generated (no code-gen step, no vendored file): the function set
// mep actually needs (2D batched quads/lines, basic 3D mesh draw,
// framebuffers, screen readback) is small and fixed, unlike a general-
// purpose game engine's.
//
// No dependency on any system GL header (no <GL/gl.h>/<GL/glcorearb.h>):
// every type/constant used here is defined locally below, exactly the
// way a generated loader's own glad.h would. The function pointers are named gfxgl<Name>
// (not gl<Name>), so they can never collide with a system GL header.

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// -- Types (glcorearb.h-compatible) --------------------------------------

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

// -- Constants (stable values, unchanged since GL's original ARB specs) --

enum {
    GL_FALSE_ = 0,
    GL_TRUE_ = 1,
    GL_POINTS = 0x0000,
    GL_LINES = 0x0001,
    GL_LINE_LOOP = 0x0002,
    GL_LINE_STRIP = 0x0003,
    GL_TRIANGLES = 0x0004,
    GL_TRIANGLE_STRIP = 0x0005,
    GL_TRIANGLE_FAN = 0x0006,
    GL_UNSIGNED_BYTE = 0x1401,
    GL_SHORT = 0x1402,
    GL_UNSIGNED_SHORT = 0x1403,
    GL_INT = 0x1404,
    GL_UNSIGNED_INT = 0x1405,
    GL_FLOAT = 0x1406,
    GL_DEPTH_BUFFER_BIT = 0x00000100,
    GL_STENCIL_BUFFER_BIT = 0x00000400,
    GL_COLOR_BUFFER_BIT = 0x00004000,
    GL_TEXTURE_2D = 0x0DE1,
    GL_RED = 0x1903,
    GL_ALPHA = 0x1906,
    GL_RGB = 0x1907,
    GL_RGBA = 0x1908,
    GL_RGBA8 = 0x8058,
    GL_R8 = 0x8229,
    GL_TEXTURE_SWIZZLE_R = 0x8E42,
    GL_TEXTURE_SWIZZLE_G = 0x8E43,
    GL_TEXTURE_SWIZZLE_B = 0x8E44,
    GL_TEXTURE_SWIZZLE_A = 0x8E45,
    GL_ONE_SWIZZLE = 1,  // GL_ONE, as a swizzle source
    GL_NEAREST = 0x2600,
    GL_LINEAR = 0x2601,
    GL_TEXTURE_MAG_FILTER = 0x2800,
    GL_TEXTURE_MIN_FILTER = 0x2801,
    GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803,
    GL_REPEAT = 0x2901,
    GL_CLAMP_TO_EDGE = 0x812F,
    GL_TEXTURE0 = 0x84C0,
    GL_UNPACK_ALIGNMENT = 0x0CF5,
    GL_PACK_ALIGNMENT = 0x0D05,
    GL_ARRAY_BUFFER = 0x8892,
    GL_ELEMENT_ARRAY_BUFFER = 0x8893,
    GL_STREAM_DRAW = 0x88E0,
    GL_STATIC_DRAW = 0x88E4,
    GL_DYNAMIC_DRAW = 0x88E8,
    GL_FRAGMENT_SHADER = 0x8B30,
    GL_VERTEX_SHADER = 0x8B31,
    GL_COMPILE_STATUS = 0x8B81,
    GL_LINK_STATUS = 0x8B82,
    GL_INFO_LOG_LENGTH = 0x8B84,
    GL_BLEND = 0x0BE2,
    GL_SRC_ALPHA = 0x0302,
    GL_ONE_MINUS_SRC_ALPHA = 0x0303,
    GL_SCISSOR_TEST = 0x0C11,
    GL_DEPTH_TEST = 0x0B71,
    GL_CULL_FACE = 0x0B44,
    GL_FRAMEBUFFER = 0x8D40,
    GL_RENDERBUFFER = 0x8D41,
    GL_COLOR_ATTACHMENT0 = 0x8CE0,
    GL_DEPTH_ATTACHMENT = 0x8D00,
    GL_DEPTH_COMPONENT = 0x1902,
    GL_DEPTH_COMPONENT24 = 0x81A6,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
    GL_FRONT_AND_BACK = 0x0408,
    GL_LINE = 0x1B01,
    GL_FILL = 0x1B02,
    GL_NO_ERROR = 0,
    GL_VENDOR = 0x1F00,
    GL_RENDERER = 0x1F01,
    GL_VERSION = 0x1F02,
};

// -- Function pointers ----------------------------------------------------
//
// Populated by gfxgl_load_functions() (gl_loader.c), which must run once,
// after the context is made current, before any of these are called.

extern void (*gfxglClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
extern void (*gfxglClear)(GLbitfield);
extern void (*gfxglViewport)(GLint, GLint, GLsizei, GLsizei);
extern void (*gfxglEnable)(GLenum);
extern void (*gfxglDisable)(GLenum);
extern void (*gfxglBlendFunc)(GLenum, GLenum);
extern void (*gfxglScissor)(GLint, GLint, GLsizei, GLsizei);
extern void (*gfxglPolygonMode)(GLenum, GLenum);
extern void (*gfxglLineWidth)(GLfloat);
extern void (*gfxglPixelStorei)(GLenum, GLint);
extern GLenum (*gfxglGetError)(void);
extern const GLubyte *(*gfxglGetString)(GLenum);
extern void (*gfxglReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern void (*gfxglGenTextures)(GLsizei, GLuint *);
extern void (*gfxglDeleteTextures)(GLsizei, const GLuint *);
extern void (*gfxglBindTexture)(GLenum, GLuint);
extern void (*gfxglTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
extern void (*gfxglTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
extern void (*gfxglTexParameteri)(GLenum, GLenum, GLint);
extern void (*gfxglActiveTexture)(GLenum);
extern void (*gfxglGenerateMipmap)(GLenum);
extern void (*gfxglGenBuffers)(GLsizei, GLuint *);
extern void (*gfxglDeleteBuffers)(GLsizei, const GLuint *);
extern void (*gfxglBindBuffer)(GLenum, GLuint);
extern void (*gfxglBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
extern void (*gfxglBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *);
extern void (*gfxglGenVertexArrays)(GLsizei, GLuint *);
extern void (*gfxglDeleteVertexArrays)(GLsizei, const GLuint *);
extern void (*gfxglBindVertexArray)(GLuint);
extern void (*gfxglVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
extern void (*gfxglEnableVertexAttribArray)(GLuint);
extern void (*gfxglDisableVertexAttribArray)(GLuint);
extern GLuint (*gfxglCreateShader)(GLenum);
extern void (*gfxglShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
extern void (*gfxglCompileShader)(GLuint);
extern void (*gfxglGetShaderiv)(GLuint, GLenum, GLint *);
extern void (*gfxglGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
extern void (*gfxglDeleteShader)(GLuint);
extern GLuint (*gfxglCreateProgram)(void);
extern void (*gfxglAttachShader)(GLuint, GLuint);
extern void (*gfxglLinkProgram)(GLuint);
extern void (*gfxglGetProgramiv)(GLuint, GLenum, GLint *);
extern void (*gfxglGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
extern void (*gfxglDeleteProgram)(GLuint);
extern void (*gfxglUseProgram)(GLuint);
extern GLint (*gfxglGetUniformLocation)(GLuint, const GLchar *);
extern void (*gfxglUniform1i)(GLint, GLint);
extern void (*gfxglUniform1f)(GLint, GLfloat);
extern void (*gfxglUniform2f)(GLint, GLfloat, GLfloat);
extern void (*gfxglUniform3f)(GLint, GLfloat, GLfloat, GLfloat);
extern void (*gfxglUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
extern void (*gfxglUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *);
extern void (*gfxglUniformMatrix3fv)(GLint, GLsizei, GLboolean, const GLfloat *);
// Array-uniform setters (MULTILIGHT_ANIMATION_PLAN.md Part A's uLightType[]/
// uLightPosOrDir[]/uLightColor[]/uLightIntensity[]/uLightRange[]) -- every
// other uniform in this file so far has been scalar (Uniform1i/Uniform3f/
// ...), one value per call.
extern void (*gfxglUniform1iv)(GLint, GLsizei, const GLint *);
extern void (*gfxglUniform1fv)(GLint, GLsizei, const GLfloat *);
extern void (*gfxglUniform3fv)(GLint, GLsizei, const GLfloat *);
extern void (*gfxglDrawArrays)(GLenum, GLint, GLsizei);
extern void (*gfxglDrawElements)(GLenum, GLsizei, GLenum, const void *);
extern void (*gfxglGenFramebuffers)(GLsizei, GLuint *);
extern void (*gfxglDeleteFramebuffers)(GLsizei, const GLuint *);
extern void (*gfxglBindFramebuffer)(GLenum, GLuint);
extern void (*gfxglFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum (*gfxglCheckFramebufferStatus)(GLenum);
extern void (*gfxglGenRenderbuffers)(GLsizei, GLuint *);
extern void (*gfxglDeleteRenderbuffers)(GLsizei, const GLuint *);
extern void (*gfxglBindRenderbuffer)(GLenum, GLuint);
extern void (*gfxglRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
extern void (*gfxglFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);

// Resolves every function pointer above via `get_proc_address` (pass
// glfwGetProcAddress). Returns false if any of them failed to resolve
// (logged to stderr with the missing symbol's name) -- callers should
// treat that as fatal, same as a failed InitWindow.
typedef void *(*GfxGLProcAddressFn)(const char *);
bool gfxgl_load_functions(GfxGLProcAddressFn get_proc_address);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
namespace gl {
using ::GLenum;
using ::GLboolean;
using ::GLbitfield;
using ::GLbyte;
using ::GLshort;
using ::GLint;
using ::GLsizei;
using ::GLubyte;
using ::GLushort;
using ::GLuint;
using ::GLfloat;
using ::GLclampf;
using ::GLdouble;
using ::GLchar;
using ::GLsizeiptr;
using ::GLintptr;
using ::GL_FALSE_;
using ::GL_TRUE_;
using ::GL_POINTS;
using ::GL_LINES;
using ::GL_LINE_LOOP;
using ::GL_LINE_STRIP;
using ::GL_TRIANGLES;
using ::GL_TRIANGLE_STRIP;
using ::GL_TRIANGLE_FAN;
using ::GL_UNSIGNED_BYTE;
using ::GL_SHORT;
using ::GL_UNSIGNED_SHORT;
using ::GL_INT;
using ::GL_UNSIGNED_INT;
using ::GL_FLOAT;
using ::GL_DEPTH_BUFFER_BIT;
using ::GL_STENCIL_BUFFER_BIT;
using ::GL_COLOR_BUFFER_BIT;
using ::GL_TEXTURE_2D;
using ::GL_RED;
using ::GL_ALPHA;
using ::GL_RGB;
using ::GL_RGBA;
using ::GL_RGBA8;
using ::GL_R8;
using ::GL_TEXTURE_SWIZZLE_R;
using ::GL_TEXTURE_SWIZZLE_G;
using ::GL_TEXTURE_SWIZZLE_B;
using ::GL_TEXTURE_SWIZZLE_A;
using ::GL_ONE_SWIZZLE;
using ::GL_NEAREST;
using ::GL_LINEAR;
using ::GL_TEXTURE_MAG_FILTER;
using ::GL_TEXTURE_MIN_FILTER;
using ::GL_TEXTURE_WRAP_S;
using ::GL_TEXTURE_WRAP_T;
using ::GL_REPEAT;
using ::GL_CLAMP_TO_EDGE;
using ::GL_TEXTURE0;
using ::GL_UNPACK_ALIGNMENT;
using ::GL_PACK_ALIGNMENT;
using ::GL_ARRAY_BUFFER;
using ::GL_ELEMENT_ARRAY_BUFFER;
using ::GL_STREAM_DRAW;
using ::GL_STATIC_DRAW;
using ::GL_DYNAMIC_DRAW;
using ::GL_FRAGMENT_SHADER;
using ::GL_VERTEX_SHADER;
using ::GL_COMPILE_STATUS;
using ::GL_LINK_STATUS;
using ::GL_INFO_LOG_LENGTH;
using ::GL_BLEND;
using ::GL_SRC_ALPHA;
using ::GL_ONE_MINUS_SRC_ALPHA;
using ::GL_SCISSOR_TEST;
using ::GL_DEPTH_TEST;
using ::GL_CULL_FACE;
using ::GL_FRAMEBUFFER;
using ::GL_RENDERBUFFER;
using ::GL_COLOR_ATTACHMENT0;
using ::GL_DEPTH_ATTACHMENT;
using ::GL_DEPTH_COMPONENT;
using ::GL_DEPTH_COMPONENT24;
using ::GL_FRAMEBUFFER_COMPLETE;
using ::GL_FRONT_AND_BACK;
using ::GL_LINE;
using ::GL_FILL;
using ::GL_NO_ERROR;
using ::GL_VENDOR;
using ::GL_RENDERER;
using ::GL_VERSION;
inline auto &ClearColor = ::gfxglClearColor;
inline auto &Clear = ::gfxglClear;
inline auto &Viewport = ::gfxglViewport;
inline auto &Enable = ::gfxglEnable;
inline auto &Disable = ::gfxglDisable;
inline auto &BlendFunc = ::gfxglBlendFunc;
inline auto &Scissor = ::gfxglScissor;
inline auto &PolygonMode = ::gfxglPolygonMode;
inline auto &LineWidth = ::gfxglLineWidth;
inline auto &PixelStorei = ::gfxglPixelStorei;
inline auto &GetError = ::gfxglGetError;
inline auto &GetString = ::gfxglGetString;
inline auto &ReadPixels = ::gfxglReadPixels;
inline auto &GenTextures = ::gfxglGenTextures;
inline auto &DeleteTextures = ::gfxglDeleteTextures;
inline auto &BindTexture = ::gfxglBindTexture;
inline auto &TexImage2D = ::gfxglTexImage2D;
inline auto &TexSubImage2D = ::gfxglTexSubImage2D;
inline auto &TexParameteri = ::gfxglTexParameteri;
inline auto &ActiveTexture = ::gfxglActiveTexture;
inline auto &GenerateMipmap = ::gfxglGenerateMipmap;
inline auto &GenBuffers = ::gfxglGenBuffers;
inline auto &DeleteBuffers = ::gfxglDeleteBuffers;
inline auto &BindBuffer = ::gfxglBindBuffer;
inline auto &BufferData = ::gfxglBufferData;
inline auto &BufferSubData = ::gfxglBufferSubData;
inline auto &GenVertexArrays = ::gfxglGenVertexArrays;
inline auto &DeleteVertexArrays = ::gfxglDeleteVertexArrays;
inline auto &BindVertexArray = ::gfxglBindVertexArray;
inline auto &VertexAttribPointer = ::gfxglVertexAttribPointer;
inline auto &EnableVertexAttribArray = ::gfxglEnableVertexAttribArray;
inline auto &DisableVertexAttribArray = ::gfxglDisableVertexAttribArray;
inline auto &CreateShader = ::gfxglCreateShader;
inline auto &ShaderSource = ::gfxglShaderSource;
inline auto &CompileShader = ::gfxglCompileShader;
inline auto &GetShaderiv = ::gfxglGetShaderiv;
inline auto &GetShaderInfoLog = ::gfxglGetShaderInfoLog;
inline auto &DeleteShader = ::gfxglDeleteShader;
inline auto &CreateProgram = ::gfxglCreateProgram;
inline auto &AttachShader = ::gfxglAttachShader;
inline auto &LinkProgram = ::gfxglLinkProgram;
inline auto &GetProgramiv = ::gfxglGetProgramiv;
inline auto &GetProgramInfoLog = ::gfxglGetProgramInfoLog;
inline auto &DeleteProgram = ::gfxglDeleteProgram;
inline auto &UseProgram = ::gfxglUseProgram;
inline auto &GetUniformLocation = ::gfxglGetUniformLocation;
inline auto &Uniform1i = ::gfxglUniform1i;
inline auto &Uniform1f = ::gfxglUniform1f;
inline auto &Uniform2f = ::gfxglUniform2f;
inline auto &Uniform3f = ::gfxglUniform3f;
inline auto &Uniform4f = ::gfxglUniform4f;
inline auto &UniformMatrix4fv = ::gfxglUniformMatrix4fv;
inline auto &UniformMatrix3fv = ::gfxglUniformMatrix3fv;
inline auto &Uniform1iv = ::gfxglUniform1iv;
inline auto &Uniform1fv = ::gfxglUniform1fv;
inline auto &Uniform3fv = ::gfxglUniform3fv;
inline auto &DrawArrays = ::gfxglDrawArrays;
inline auto &DrawElements = ::gfxglDrawElements;
inline auto &GenFramebuffers = ::gfxglGenFramebuffers;
inline auto &DeleteFramebuffers = ::gfxglDeleteFramebuffers;
inline auto &BindFramebuffer = ::gfxglBindFramebuffer;
inline auto &FramebufferTexture2D = ::gfxglFramebufferTexture2D;
inline auto &CheckFramebufferStatus = ::gfxglCheckFramebufferStatus;
inline auto &GenRenderbuffers = ::gfxglGenRenderbuffers;
inline auto &DeleteRenderbuffers = ::gfxglDeleteRenderbuffers;
inline auto &BindRenderbuffer = ::gfxglBindRenderbuffer;
inline auto &RenderbufferStorage = ::gfxglRenderbufferStorage;
inline auto &FramebufferRenderbuffer = ::gfxglFramebufferRenderbuffer;
using GLProcAddressFn = GfxGLProcAddressFn;
inline bool LoadGLFunctions(GLProcAddressFn get_proc_address) { return gfxgl_load_functions(get_proc_address); }
}  // namespace gl
}  // namespace gfx
#endif

#endif  // MEP_GFX_GL_LOADER_H
