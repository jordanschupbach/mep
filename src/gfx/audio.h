#ifndef MEP_GFX_AUDIO_H
#define MEP_GFX_AUDIO_H

// Facade over GfxAudioBackend (see gfx/backend.h). Usage in src/ is
// minimal today (a UI notification sound) so this stays small.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx/backend.h"
#include "gfx/types.h"


void gfx_init_audio_device(void);
bool gfx_is_audio_device_ready(void);
GfxSound gfx_load_sound(const char *file_name);
GfxSound gfx_load_sound_from_pcm(const int16_t *samples, size_t count, int channels, int rate);
void gfx_unload_sound(GfxSound sound);
void gfx_play_sound(GfxSound sound);
void gfx_pause_sound(GfxSound sound);
void gfx_resume_sound(GfxSound sound);
bool gfx_is_sound_playing(GfxSound sound);
void gfx_set_sound_volume(GfxSound sound, float volume);
double gfx_get_sound_time_played(GfxSound sound);
GfxAudioStream gfx_open_audio_stream(int channels, int rate);
void gfx_close_audio_stream(GfxAudioStream stream);
void gfx_push_audio_stream(GfxAudioStream stream, const int16_t *samples, size_t count);
size_t gfx_audio_stream_queued_frames(GfxAudioStream stream);
double gfx_audio_stream_played_seconds(GfxAudioStream stream);
void gfx_set_audio_stream_paused(GfxAudioStream stream, bool paused);
void gfx_set_audio_stream_volume(GfxAudioStream stream, float volume);


#endif  // MEP_GFX_AUDIO_H
