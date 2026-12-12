// Stage B audio smoke test: exercises the actual gfx audio facade (gfx_*)
// against the native backend (device init, load, play/pause/resume,
// IsSoundPlaying, volume, unload). Takes a PCM16 WAV path as argv[1] --
// the only format the in-house ALSA backend supports (see
// MINIAUDIO_REMOVAL_PLAN.md: every real call site only ever needs WAV).
// Can't visually "see" correctness the way the 2D/3D smoke tests screenshot
// their result, so this checks the state machine mechanically: frameCount
// is nonzero after a successful load, IsSoundPlaying reflects start/pause/
// resume transitions, and nothing crashes across the whole sequence.


#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/thread.h"
#include "gfx/audio.h"
#include "gfx/backend_native.h"

int main(int argc, char **argv) {
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);

    if (gfx_is_audio_device_ready()) {
        fprintf(stderr, "smoke: FAILED -- device reports ready before InitAudioDevice\n");
        return 1;
    }
    gfx_init_audio_device();
    if (!gfx_is_audio_device_ready()) {
        fprintf(stderr, "smoke: FAILED -- IsAudioDeviceReady false after InitAudioDevice\n");
        return 1;
    }
    printf("smoke: audio device ready\n");

    const size_t tone_len = 44100 * 2;
    int16_t *tone = (int16_t *)malloc(tone_len * sizeof *tone);
    for (size_t i = 0; i < tone_len; i++)
        tone[i] = (int16_t)(2000 * sin(2 * 3.141592653589793 * 440 * (double)i / 44100));
    GfxSound sound = argc > 1 ? gfx_load_sound(argv[1]) : gfx_load_sound_from_pcm(tone, tone_len, 1, 44100);
    if (sound.frameCount == 0) {
        fprintf(stderr, "smoke: FAILED -- loading sound gave frameCount 0\n");
        return 1;
    }
    printf("smoke: loaded %u frames\n", sound.frameCount);

    gfx_set_sound_volume(sound, 0.3f);
    gfx_play_sound(sound);
    thread_sleep_ms(100);
    if (!gfx_is_sound_playing(sound)) {
        fprintf(stderr, "smoke: FAILED -- IsSoundPlaying false shortly after PlaySound\n");
        return 1;
    }
    printf("smoke: playing after PlaySound, as expected\n");

    gfx_pause_sound(sound);
    thread_sleep_ms(50);
    if (gfx_is_sound_playing(sound)) {
        fprintf(stderr, "smoke: FAILED -- IsSoundPlaying true after PauseSound\n");
        return 1;
    }
    printf("smoke: stopped after PauseSound, as expected\n");

    gfx_resume_sound(sound);
    thread_sleep_ms(50);
    if (!gfx_is_sound_playing(sound)) {
        fprintf(stderr, "smoke: FAILED -- IsSoundPlaying false after ResumeSound\n");
        return 1;
    }
    printf("smoke: playing again after ResumeSound, as expected\n");

    gfx_unload_sound(sound);
    GfxAudioStream stream = gfx_open_audio_stream(1, 44100);
    if (!stream.backend_handle) return 1;
    gfx_set_audio_stream_paused(stream, true);
    gfx_push_audio_stream(stream, tone, tone_len);
    const size_t queued = gfx_audio_stream_queued_frames(stream);
    const double paused_at = gfx_audio_stream_played_seconds(stream);
    thread_sleep_ms(100);
    if (queued == 0 || gfx_audio_stream_queued_frames(stream) != queued ||
        fabs(gfx_audio_stream_played_seconds(stream) - paused_at) > 0.03) return 1;
    gfx_set_audio_stream_volume(stream, 0.3f);
    gfx_set_audio_stream_paused(stream, false);
    thread_sleep_ms(250);
    if (gfx_audio_stream_played_seconds(stream) <= paused_at) return 1;
    gfx_close_audio_stream(stream);  // close while buffers are still in flight
    free(tone);
    printf("smoke: OK -- full audio lifecycle behaved correctly\n");
    return 0;
}
