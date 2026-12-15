// The native backend set on every platform: the C window/input layer
// (backend_native.c on X11, backend_native_emscripten.c in the browser,
// backend_native_win32.c, backend_native_macos.m), audio, and the GL
// renderers -- on X11 also the CPU pair InitWindow switches to.

#include <stdlib.h>

#include "base/mem.h"
#include "gfx/backend_native.h"
#include "gfx/backend_native_audio.h"
#include "gfx/backend_native_internal.h"

struct GfxNativeBackendSet {
    GfxNativeContext *c_context;
    GfxPlatformBackend *platform;
    GfxInputBackend *input;
    GfxAudioBackend *audio;
    GfxNativeRenderer2D *renderer2d;
    GfxTextBackend *text;
    GfxNativeRenderer3D *renderer3d;
    // The CPU pair InitWindow switches to when there is no usable OpenGL
    // (created then, not up front -- most runs never need them).
    GfxNativeRenderer2D *software2d;
    GfxNativeRenderer3D *software3d;
};

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__)
// (X11 only: the CPU renderer is not built for the other platforms.)
static void on_software(void *user) {
    GfxNativeBackendSet *self = (GfxNativeBackendSet *)user;
    self->software2d = gfx_software_renderer2d_new(self->c_context);
    self->software3d = gfx_software_renderer3d_new(self->c_context, self->software2d);
    gfx_native_text_set_renderer2d(self->text, self->software2d);
    gfx_replace_renderers(&self->renderer2d->base, &self->software2d->base, &self->renderer3d->base, &self->software3d->base);
}
#endif

GfxNativeBackendSet *gfx_native_backend_set_new(void) {
    GfxNativeBackendSet *set = (GfxNativeBackendSet *)xcalloc(1, sizeof *set);
    set->c_context = gfx_native_context_new();
    set->platform = gfx_native_platform_new(set->c_context);
    set->input = gfx_native_input_new(set->c_context);
    set->audio = gfx_native_audio_new();
    set->renderer2d = gfx_native_renderer2d_new(set->c_context, NULL);
    // Glyphs draw through the 2D renderer's own DrawTexturePro -- see
    // backend_native_renderer2d.c's top comment for why.
    set->text = gfx_native_text_new(set->renderer2d);
    set->renderer3d = gfx_native_renderer3d_new(set->c_context, NULL);
#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__)
    gfx_native_context_set_on_software(set->c_context, on_software, set);
#endif
    return set;
}

GfxBackends gfx_native_backend_set_backends(const GfxNativeBackendSet *set) {
    GfxBackends b;
    b.platform = set->platform;
    b.input = set->input;
    b.audio = set->audio;
    b.text = set->text;
    b.renderer2d = set->software2d ? &set->software2d->base : &set->renderer2d->base;
    b.renderer3d = set->software3d ? &set->software3d->base : &set->renderer3d->base;
    return b;
}
