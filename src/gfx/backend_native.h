#ifndef MEP_GFX_BACKEND_NATIVE_H
#define MEP_GFX_BACKEND_NATIVE_H

// mep's in-house gfx backend (formerly "Stage B" during the raylib
// removal -- see PLAN, and GLFW_REMOVAL_PLAN.md for the X11/GLX
// windowing swap): a hand-written X11/GLX windowing/input/context layer
// (gfx/backend_native.c), hand-rolled OpenGL 3.3 core / OpenGL ES 3.0
// (gfx/gl_loader.h) for rendering, an in-house ALSA backend for audio
// (see MINIAUDIO_REMOVAL_PLAN.md), and hand-written importers for OBJ/
// IQM/VOX/M3D/glTF model files. Implements all six backend interfaces (see
// gfx/backend.h) and is the only backend main.cpp installs via
// gfx_set_backends.

#include "base/defaults.h"
#include "gfx/backend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GfxNativeBackendSet GfxNativeBackendSet;
// Creates the backend set (it lives for the process). No window exists
// yet at this point -- the platform backend's init_window does the
// window/GL context creation and loads the GL functions itself, the
// "InitWindow does everything" contract every gfx caller relies on.
GfxNativeBackendSet *gfx_native_backend_set_new(void);
// The set's backends, for gfx_set_backends. On X11 the renderers are the
// CPU pair once InitWindow has switched to them.
MEP_BEGIN_C_STRUCT_RETURNS
GfxBackends gfx_native_backend_set_backends(const GfxNativeBackendSet *set);
MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
namespace gfx {
using NativeBackendSet = GfxNativeBackendSet;
inline NativeBackendSet *CreateNativeBackendSet() { return gfx_native_backend_set_new(); }
inline Backends ToBackends(NativeBackendSet *set) { return gfx_native_backend_set_backends(set); }
}  // namespace gfx
#endif

#endif  // MEP_GFX_BACKEND_NATIVE_H
