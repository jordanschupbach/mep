#ifndef MEP_GFX_BACKEND_NATIVE_AUDIO_H
#define MEP_GFX_BACKEND_NATIVE_AUDIO_H

// The native backend's audio (see backend_native_audio.c): ALSA on Linux,
// AudioToolbox on macOS, waveOut on Windows, a silent no-op under
// Emscripten. Owned by the native backend set.

#include "gfx/backend.h"

#ifdef __cplusplus
extern "C" {
#endif

GfxAudioBackend *gfx_native_audio_new(void);
void gfx_native_audio_free(GfxAudioBackend *audio);

#ifdef __cplusplus
}
#endif

#endif  // MEP_GFX_BACKEND_NATIVE_AUDIO_H
