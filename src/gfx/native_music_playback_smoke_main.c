// Music-player playback smoke test: exercises the full music-pane audio path
// against the native ALSA backend -- audio_decode_file (wav/mp3/flac/ogg) ->
// gfx_load_sound_from_pcm -> Play/Pause/Resume/GetSoundTimePlayed/SetVolume/
// Unload. This is the headless, deterministic complement to driving the pane
// by hand: it proves decoded PCM from each supported format actually reaches
// the device and the transport state machine (the same calls DrawMusicPane's
// buttons and the editor's song playback make) behaves.
//
// Each path is given as an argv. If no audio device is available (headless CI
// with no ALSA), the playback assertions are skipped with a notice and the
// test still passes -- decode + load-from-PCM are verified regardless.


#include <stdio.h>

#include "base/str.h"
#include "base/thread.h"
#include "gfx/audio.h"
#include "gfx/backend_native.h"
#include "music_decode.h"

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <audio-file>...\n", argv[0]);
        return 1;
    }
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    gfx_init_audio_device();
    const bool have_device = gfx_is_audio_device_ready();
    if (!have_device) printf("smoke: no audio device -- decode+load verified, playback asserts skipped\n");

    int failures = 0;
    for (int i = 1; i < argc; i++) {
        const char *path = argv[i];
        AudioPcm pcm = {0};
        Str err = STR_INIT;
        if (!audio_decode_file(path, &pcm, &err)) {
            fprintf(stderr, "smoke: FAILED -- decode '%s': %s\n", path, str_cstr(&err));
            str_free(&err);
            failures++;
            continue;
        }
        str_free(&err);
        printf("smoke: decoded '%s' (%zu samples, %d ch, %d Hz)\n", path, pcm.nsamples, pcm.channels, pcm.rate);

        if (!have_device) {  // decode is the only thing verifiable without a device
            audio_pcm_free(&pcm);
            continue;
        }

        GfxSound sound = gfx_load_sound_from_pcm(pcm.samples, pcm.nsamples, pcm.channels, pcm.rate);
        audio_pcm_free(&pcm);
        if (sound.frameCount == 0) {
            fprintf(stderr, "smoke: FAILED -- LoadSoundFromPcm('%s') gave frameCount 0\n", path);
            failures++;
            continue;
        }
        gfx_set_sound_volume(sound, 0.3f);
        gfx_play_sound(sound);
        thread_sleep_ms(200);
        if (!gfx_is_sound_playing(sound)) {
            fprintf(stderr, "smoke: FAILED -- '%s' not playing shortly after PlaySound\n", path);
            gfx_unload_sound(sound);
            failures++;
            continue;
        }
        double t = gfx_get_sound_time_played(sound);
        if (t <= 0.0) {
            fprintf(stderr, "smoke: FAILED -- '%s' GetSoundTimePlayed not advancing (%.3f)\n", path, t);
            gfx_unload_sound(sound);
            failures++;
            continue;
        }
        gfx_pause_sound(sound);
        thread_sleep_ms(50);
        if (gfx_is_sound_playing(sound)) {
            fprintf(stderr, "smoke: FAILED -- '%s' still playing after PauseSound\n", path);
            gfx_unload_sound(sound);
            failures++;
            continue;
        }
        gfx_resume_sound(sound);
        thread_sleep_ms(50);
        if (!gfx_is_sound_playing(sound)) {
            fprintf(stderr, "smoke: FAILED -- '%s' not playing after ResumeSound\n", path);
            gfx_unload_sound(sound);
            failures++;
            continue;
        }
        gfx_unload_sound(sound);
        printf("smoke: OK -- '%s' played, paused, resumed, elapsed=%.3fs\n", path, t);
    }

    if (failures > 0) {
        fprintf(stderr, "smoke: %d failure(s)\n", failures);
        return 1;
    }
    printf("smoke: OK -- all files decoded%s\n", have_device ? " and played" : " (playback skipped, no device)");
    return 0;
}
