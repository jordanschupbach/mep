#ifndef MEP_GFX_AUDIO_H
#define MEP_GFX_AUDIO_H

// Facade over GfxAudioBackend (see gfx/backend.h). Usage in src/ is
// minimal today (a UI notification sound) so this stays small.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "gfx/backend.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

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

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---

namespace gfx {
inline void InitAudioDevice() {
    gfx_init_audio_device();
}
inline bool IsAudioDeviceReady() {
    return gfx_is_audio_device_ready();
}
inline Sound LoadSound(const char *file_name) {
    return gfx_load_sound(file_name);
}
inline Sound LoadSoundFromPcm(const int16_t *samples, size_t count, int channels, int rate) {
    return gfx_load_sound_from_pcm(samples, count, channels, rate);
}
inline void UnloadSound(Sound sound) {
    gfx_unload_sound(sound);
}
inline void PlaySound(Sound sound) {
    gfx_play_sound(sound);
}
inline void PauseSound(Sound sound) {
    gfx_pause_sound(sound);
}
inline void ResumeSound(Sound sound) {
    gfx_resume_sound(sound);
}
inline bool IsSoundPlaying(Sound sound) {
    return gfx_is_sound_playing(sound);
}
inline void SetSoundVolume(Sound sound, float volume) {
    gfx_set_sound_volume(sound, volume);
}
inline double GetSoundTimePlayed(Sound sound) {
    return gfx_get_sound_time_played(sound);
}
inline AudioStream OpenAudioStream(int channels, int rate) {
    return gfx_open_audio_stream(channels, rate);
}
inline void CloseAudioStream(AudioStream stream) {
    gfx_close_audio_stream(stream);
}
inline void PushAudioStream(AudioStream stream, const int16_t *samples, size_t count) {
    gfx_push_audio_stream(stream, samples, count);
}
inline size_t AudioStreamQueuedFrames(AudioStream stream) {
    return gfx_audio_stream_queued_frames(stream);
}
inline double AudioStreamPlayedSeconds(AudioStream stream) {
    return gfx_audio_stream_played_seconds(stream);
}
inline void SetAudioStreamPaused(AudioStream stream, bool paused) {
    gfx_set_audio_stream_paused(stream, paused);
}
inline void SetAudioStreamVolume(AudioStream stream, float volume) {
    gfx_set_audio_stream_volume(stream, volume);
}
}  // namespace gfx
#endif

#endif  // MEP_GFX_AUDIO_H
