// The native audio backend: in-house audio for Stage B's native backend (see
// MINIAUDIO_REMOVAL_PLAN.md for the full removal writeup). Replaces
// third_party/miniaudio.h with a small ALSA playback backend + the
// existing in-tree WavDoc (wav_doc.h) decoder -- confirmed sufficient
// for every real call site: the UI's <audio>/<video> element bridge
// (HtmlMediaPlayback) only ever plays PCM16 WAV in practice (the html-
// doc-test fixture, and mep's own speech-to-text debug recordings via
// `ffmpeg -ar 16000 -ac 1`, both PCM16), which WavDoc already parses.
//
// Scope: Linux/ALSA, macOS/AudioToolbox, and Windows/waveOut. PulseAudio/PipeWire users
// are covered transparently via their ALSA compatibility shim, the same
// assumption raylib's own miniaudio-based ALSA path already made. On
// macOS each Sound/stream is an AudioQueue output in its own PCM16
// format (the queue converts to the device's rate itself); AudioToolbox
// is used for output only -- every decode stays in-house. Windows sends
// PCM16 to the default waveOut device, which handles device-rate conversion.
//
// Design: each Sound owns its own ALSA PCM handle, opened lazily on
// first Play and configured for that WAV's own sample rate/channel
// count, with a small background thread writing frames until stopped or
// finished. No cross-sound mixing -- mep never plays more than one
// <audio>/<video> element's sound at a time in practice, so this avoids
// the real complexity of a shared-device software mixer for no current
// benefit. Software volume gain is applied per-buffer before each
// `snd_pcm_writei` call.

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__)
#define _GNU_SOURCE 1  // ALSA's headers want POSIX/GNU declarations under -std=c17
#endif

#include "gfx/backend_native_audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"
#include "wav_doc.h"

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#undef PlaySound
#endif

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32) && !defined(__APPLE__) && !defined(MEP_FAST)
#define MEP_AUDIO_ALSA 1
#endif
#if !defined(__EMSCRIPTEN__) && defined(__APPLE__)
#define MEP_AUDIO_COREAUDIO 1
#endif

#if MEP_AUDIO_COREAUDIO
#include <AudioToolbox/AudioToolbox.h>
#endif

#if MEP_AUDIO_ALSA
#include <alsa/asoundlib.h>
#endif

typedef struct NativeAudio {
    GfxAudioBackend base;
    bool ready;
} NativeAudio;

static NativeAudio *native_of(GfxAudioBackend *b) { return (NativeAudio *)(void *)b; }

typedef struct Int16Array {
    int16_t *items;
    size_t len, cap;
} Int16Array;

#if MEP_AUDIO_ALSA || MEP_AUDIO_COREAUDIO
static size_t min_size(size_t a, size_t b) { return b < a ? b : a; }
#endif

#if !defined(__EMSCRIPTEN__) && !defined(MEP_FAST)
// std::clamp(v, lo, hi) for the floats here: lo/hi are never NaN.
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (hi < v ? hi : v); }
#endif

#if MEP_AUDIO_ALSA || MEP_AUDIO_COREAUDIO
// std::atomic<float> through the integer atomics: the float's bits.
static void atomic_float_store(AtomicInt *a, float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    atomic_int_store(a, (int64_t)u);
}
static float atomic_float_load(const AtomicInt *a) {
    const uint32_t u = (uint32_t)atomic_int_load(a);
    float v;
    memcpy(&v, &u, sizeof v);
    return v;
}
static bool atomic_bool_load(const AtomicInt *a) { return atomic_int_load(a) != 0; }
static void atomic_bool_store(AtomicInt *a, bool v) { atomic_int_store(a, v ? 1 : 0); }
#endif

#if MEP_AUDIO_ALSA || MEP_AUDIO_COREAUDIO
// Reads `file_name` and decodes it as a PCM16 WAV into `wav`, reporting
// failures to stderr; false when there's nothing to play.
static bool load_wav_file(const char *file_name, WavData *wav) {
    FILE *f = fopen(file_name, "rb");
    if (!f) {
        fprintf(stderr, "gfx native: failed to open sound '%s'\n", file_name);
        return false;
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        return false;
    }
    unsigned char *bytes = (unsigned char *)xmalloc((size_t)size);
    const size_t got = fread(bytes, 1, (size_t)size, f);
    fclose(f);
    const bool ok = got == (size_t)size && wav_load(wav, bytes, (size_t)size);
    free(bytes);
    if (!ok) {
        fprintf(stderr, "gfx native: failed to load sound '%s'%s%.*s\n", file_name, wav->error.len == 0 ? "" : ": ",
                (int)wav->error.len, wav->error.len ? wav->error.ptr : "");
    }
    return ok;
}
#endif

#if MEP_AUDIO_ALSA

// Runs on SoundState::thread: owns the PCM device for as long as
// playback is active, writing frames from `samples` until `stop`,
// finished, or a fatal ALSA error. Pausing (see PauseSound) just stops
// feeding the device -- the stream naturally underruns and goes silent,
// which is harmless for mep's own play/pause/resume usage (a media
// player's transport controls, not a low-latency real-time pipeline).
typedef struct SoundState {
    Int16Array samples;  // interleaved PCM16
    int channels;
    int rate;

    Mutex control_mutex;  // serializes Play/Pause/Resume/Unload against each other and the thread's own exit
    Thread thread;
    AtomicInt thread_running;  // the playback thread is alive (still owns the PCM device)
    AtomicInt stop_requested;
    AtomicInt paused;
    AtomicInt frame_pos;  // next frame index to write; read back by PlaySound's restart-from-0 reset
    AtomicInt volume;     // a float's bits
} SoundState;

static SoundState *sound_state_new(void) {
    SoundState *s = (SoundState *)xcalloc(1, sizeof *s);
    mutex_init(&s->control_mutex);
    atomic_float_store(&s->volume, 1.0f);
    return s;
}

static void sound_state_free(SoundState *s) {
    mutex_destroy(&s->control_mutex);
    array_free(&s->samples);
    free(s);
}

static size_t total_frames(const SoundState *s) { return s->channels > 0 ? s->samples.len / (size_t)s->channels : 0; }

static void playback_thread_main(void *ctx) {
    SoundState *s = (SoundState *)ctx;
    snd_pcm_t *pcm = NULL;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) {
        atomic_bool_store(&s->thread_running, false);
        return;
    }
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, (unsigned int)s->channels,
                           (unsigned int)s->rate, 1 /*allow resample*/,
                           200000 /*100ms-class latency, matches raylib/miniaudio's own default ballpark*/) < 0) {
        snd_pcm_close(pcm);
        atomic_bool_store(&s->thread_running, false);
        return;
    }

    const size_t total = total_frames(s);
    const snd_pcm_uframes_t kChunkFrames = 1024;
    int16_t *chunk = (int16_t *)xcalloc(kChunkFrames * (size_t)s->channels, sizeof(int16_t));

    while (!atomic_bool_load(&s->stop_requested)) {
        if (atomic_bool_load(&s->paused)) {
            thread_sleep_ms(10);
            continue;
        }
        const size_t pos = (size_t)atomic_int_load(&s->frame_pos);
        if (pos >= total) break;  // finished playing
        const size_t frames_left = total - pos;
        const snd_pcm_uframes_t frames_this_write = (snd_pcm_uframes_t)min_size(kChunkFrames, frames_left);
        const float vol = atomic_float_load(&s->volume);
        const int16_t *src = s->samples.items + pos * (size_t)s->channels;
        const size_t sample_count = frames_this_write * (size_t)s->channels;
        for (size_t i = 0; i < sample_count; i++) {
            float v = (float)src[i] * vol;
            v = clampf(v, -32768.0f, 32767.0f);
            chunk[i] = (int16_t)v;
        }
        snd_pcm_sframes_t written = snd_pcm_writei(pcm, chunk, frames_this_write);
        if (written < 0) {
            written = snd_pcm_recover(pcm, (int)written, 1);
            if (written < 0) break;  // unrecoverable device error -- stop, matching a failed LoadSound's silent-fail style
            continue;
        }
        atomic_int_add(&s->frame_pos, (int64_t)written);
    }
    free(chunk);
    snd_pcm_drain(pcm);
    snd_pcm_close(pcm);
    atomic_bool_store(&s->thread_running, false);
}

// Stops and joins the playback thread if one is running -- shared by
// PlaySound (restart) and UnloadSound (teardown). Caller holds
// `s->control_mutex`.
static void stop_and_join(SoundState *s) {
    if (!atomic_bool_load(&s->thread_running) && !s->thread.started) return;
    atomic_bool_store(&s->stop_requested, true);
    thread_join(&s->thread);
    atomic_bool_store(&s->stop_requested, false);
}

// A push-fed stream (gfx_open_audio_stream): the main thread appends
// decoded PCM16 as it arrives from a decoder pipe, the playback thread
// drains it in 1024-frame chunks. Starvation (queue empty -- the network
// hiccuped, or the decoder is still seeking) writes silence so the
// device stays open and the next real chunk plays without a reopen;
// that silence is tracked separately so the played-seconds clock (which
// a video track syncs to) only counts real audio.
typedef struct StreamState {
    int channels;
    int rate;

    Mutex queue_mutex;
    Int16Array queue;  // interleaved PCM16, consumed from `read_pos`
    size_t read_pos;

    Thread thread;
    AtomicInt stop_requested;
    AtomicInt paused;
    AtomicInt volume;               // a float's bits
    AtomicInt frames_written;       // everything handed to snd_pcm_writei
    AtomicInt silence_written;      // the starvation subset of frames_written
    AtomicInt device_delay_frames;  // snd_pcm_delay after the last write
    AtomicInt device_failed;
    double last_clock;  // gfx_audio_stream_played_seconds' monotonic floor (main thread only)
} StreamState;

static void stream_thread_main(void *ctx) {
    StreamState *s = (StreamState *)ctx;
    snd_pcm_t *pcm = NULL;
    if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) {
        atomic_bool_store(&s->device_failed, true);
        return;
    }
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, (unsigned int)s->channels,
                           (unsigned int)s->rate, 1 /*allow resample*/, 200000 /*same 200ms class as SoundState*/) < 0) {
        snd_pcm_close(pcm);
        atomic_bool_store(&s->device_failed, true);
        return;
    }
    const snd_pcm_uframes_t kChunkFrames = 1024;
    const size_t ch = (size_t)s->channels;
    int16_t *chunk = (int16_t *)xcalloc(kChunkFrames * ch, sizeof(int16_t));
    while (!atomic_bool_load(&s->stop_requested)) {
        if (atomic_bool_load(&s->paused)) {
            thread_sleep_ms(10);
            continue;
        }
        size_t frames_this_write = 0;
        bool silence = false;
        mutex_lock(&s->queue_mutex);
        {
            const size_t avail_samples = s->queue.len - s->read_pos;
            const size_t avail_frames = avail_samples / ch;
            frames_this_write = min_size(kChunkFrames, avail_frames);
            if (frames_this_write > 0) {
                const float vol = atomic_float_load(&s->volume);
                const int16_t *src = s->queue.items + s->read_pos;
                const size_t n = frames_this_write * ch;
                for (size_t i = 0; i < n; i++) {
                    float v = (float)src[i] * vol;
                    v = clampf(v, -32768.0f, 32767.0f);
                    chunk[i] = (int16_t)v;
                }
                s->read_pos += n;
                // Compact once the consumed prefix dominates, so the queue
                // never grows past roughly twice what's buffered.
                if (s->read_pos > (1u << 20) && s->read_pos * 2 > s->queue.len) {
                    array_remove_n(&s->queue, 0, s->read_pos);
                    s->read_pos = 0;
                }
            }
        }
        mutex_unlock(&s->queue_mutex);
        if (frames_this_write == 0) {
            // Starved: a short run of silence keeps the device fed without
            // delaying the next real chunk by more than its own length.
            frames_this_write = 256;
            memset(chunk, 0, frames_this_write * ch * sizeof(int16_t));
            silence = true;
        }
        snd_pcm_sframes_t written = snd_pcm_writei(pcm, chunk, (snd_pcm_uframes_t)frames_this_write);
        if (written < 0) {
            written = snd_pcm_recover(pcm, (int)written, 1);
            if (written < 0) {
                atomic_bool_store(&s->device_failed, true);
                break;
            }
            continue;
        }
        atomic_int_add(&s->frames_written, (int64_t)written);
        if (silence) atomic_int_add(&s->silence_written, (int64_t)written);
        snd_pcm_sframes_t delay = 0;
        if (snd_pcm_delay(pcm, &delay) == 0 && delay >= 0) atomic_int_store(&s->device_delay_frames, (int64_t)delay);
    }
    free(chunk);
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
}

static void na_init_audio_device(GfxAudioBackend *self) {
    NativeAudio *na = native_of(self);
    if (na->ready) return;
    // Probe the default device (PulseAudio/PipeWire's ALSA compat shim,
    // or real hardware) once at init time, matching miniaudio's own
    // ma_engine_init failure semantics -- LoadSound/PlaySound don't
    // re-probe per call.
    snd_pcm_t *probe = NULL;
    if (snd_pcm_open(&probe, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) {
        fprintf(stderr, "gfx native: no ALSA playback device available\n");
        return;
    }
    snd_pcm_close(probe);
    na->ready = true;
}

static bool na_is_audio_device_ready(GfxAudioBackend *self) { return native_of(self)->ready; }

static GfxSound na_load_sound(GfxAudioBackend *self, const char *file_name) {
    GfxSound out = {NULL, 0};
    if (!native_of(self)->ready) return out;
    WavData wav;
    wav_init(&wav);
    if (!load_wav_file(file_name, &wav)) {
        wav_free(&wav);
        return out;
    }
    SoundState *s = sound_state_new();
    array_reserve(&s->samples, wav.nsamples);
    if (wav.nsamples) memcpy(s->samples.items, wav.samples, wav.nsamples * sizeof(int16_t));
    s->samples.len = wav.nsamples;
    s->channels = wav.channels;
    s->rate = wav.sample_rate;
    wav_free(&wav);
    out.backend_handle = s;
    out.frameCount = (unsigned int)total_frames(s);
    return out;
}

static GfxSound na_load_sound_from_pcm(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate) {
    GfxSound out = {NULL, 0};
    if (!native_of(self)->ready || samples == NULL || count == 0 || channels <= 0 || rate <= 0) return out;
    SoundState *s = sound_state_new();
    array_reserve(&s->samples, count);
    memcpy(s->samples.items, samples, count * sizeof(int16_t));
    s->samples.len = count;
    s->channels = channels;
    s->rate = rate;
    out.backend_handle = s;
    out.frameCount = (unsigned int)total_frames(s);
    return out;
}

static void na_unload_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    stop_and_join(s);
    mutex_unlock(&s->control_mutex);
    sound_state_free(s);
}

static void na_play_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    // raylib's PlaySound always (re)starts from the beginning, unlike
    // ResumeSound -- see ui_html_media.c's own SyncHtmlMediaPlayback comment on
    // this exact distinction, preserved here.
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    stop_and_join(s);
    atomic_int_store(&s->frame_pos, 0);
    atomic_bool_store(&s->paused, false);
    atomic_bool_store(&s->thread_running, true);
    if (!thread_start(&s->thread, playback_thread_main, s)) atomic_bool_store(&s->thread_running, false);
    mutex_unlock(&s->control_mutex);
}

static void na_pause_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    atomic_bool_store(&((SoundState *)sound.backend_handle)->paused, true);
}

static void na_resume_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    // Mirrors miniaudio's ma_sound_stop/ma_sound_start distinction: pause
    // leaves the playback cursor (frame_pos) where it was, no implicit
    // seek, so clearing `paused` here resumes rather than restarts. If
    // playback already finished (thread exited), there's nothing to
    // resume -- matches ma_sound_start's own no-op-at-end-of-stream feel
    // closely enough for mep's actual play/pause/resume usage.
    if (sound.backend_handle == NULL) return;
    atomic_bool_store(&((SoundState *)sound.backend_handle)->paused, false);
}

static bool na_is_sound_playing(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return false;
    SoundState *s = (SoundState *)sound.backend_handle;
    return atomic_bool_load(&s->thread_running) && !atomic_bool_load(&s->paused);
}

static void na_set_sound_volume(GfxAudioBackend *self, GfxSound sound, float volume) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    atomic_float_store(&((SoundState *)sound.backend_handle)->volume, volume);
}

static double na_get_sound_time_played(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return 0.0;
    SoundState *s = (SoundState *)sound.backend_handle;
    if (s->rate <= 0) return 0.0;
    return (double)(size_t)atomic_int_load(&s->frame_pos) / (double)s->rate;
}

static GfxAudioStream na_open_audio_stream(GfxAudioBackend *self, int channels, int rate) {
    GfxAudioStream out = {NULL};
    if (!native_of(self)->ready || channels <= 0 || rate <= 0) return out;
    StreamState *s = (StreamState *)xcalloc(1, sizeof *s);
    mutex_init(&s->queue_mutex);
    atomic_float_store(&s->volume, 1.0f);
    s->channels = channels;
    s->rate = rate;
    array_reserve(&s->queue, (size_t)(rate * channels) * 2);
    thread_start(&s->thread, stream_thread_main, s);
    out.backend_handle = s;
    return out;
}

static void na_close_audio_stream(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    StreamState *s = (StreamState *)stream.backend_handle;
    atomic_bool_store(&s->stop_requested, true);
    thread_join(&s->thread);
    mutex_destroy(&s->queue_mutex);
    array_free(&s->queue);
    free(s);
}

static void na_push_audio_stream(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count) {
    (void)self;
    if (stream.backend_handle == NULL || samples == NULL || count == 0) return;
    StreamState *s = (StreamState *)stream.backend_handle;
    mutex_lock(&s->queue_mutex);
    array_reserve(&s->queue, s->queue.len + count);
    memcpy(s->queue.items + s->queue.len, samples, count * sizeof(int16_t));
    s->queue.len += count;
    mutex_unlock(&s->queue_mutex);
}

static size_t na_audio_stream_queued_frames(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return 0;
    StreamState *s = (StreamState *)stream.backend_handle;
    mutex_lock(&s->queue_mutex);
    const size_t frames = (s->queue.len - s->read_pos) / (size_t)s->channels;
    mutex_unlock(&s->queue_mutex);
    return frames;
}

static double na_audio_stream_played_seconds(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return 0.0;
    StreamState *s = (StreamState *)stream.backend_handle;
    if (atomic_bool_load(&s->device_failed)) return s->last_clock;
    const double written = (double)(size_t)atomic_int_load(&s->frames_written);
    const double silence = (double)(size_t)atomic_int_load(&s->silence_written);
    const double delay = (double)(long)atomic_int_load(&s->device_delay_frames);
    const double heard = written - delay - silence;
    const double secs = (heard < 0.0 ? 0.0 : heard) / (double)s->rate;
    if (secs > s->last_clock) s->last_clock = secs;
    return s->last_clock;
}

static void na_set_audio_stream_paused(GfxAudioBackend *self, GfxAudioStream stream, bool paused) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    atomic_bool_store(&((StreamState *)stream.backend_handle)->paused, paused);
}

static void na_set_audio_stream_volume(GfxAudioBackend *self, GfxAudioStream stream, float volume) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    atomic_float_store(&((StreamState *)stream.backend_handle)->volume, clampf(volume, 0.0f, 2.0f));
}

#elif MEP_AUDIO_COREAUDIO

// Three buffers in flight per queue, each this many frames: ~46ms apiece
// at 44.1kHz, so a few hundred ms of latency at most, the same class as
// the ALSA path's 200ms.
enum { kQueueBuffers = 3, kBufferFrames = 2048 };
// A starved stream's filler buffer: short, so real audio arriving later
// waits behind no more than this much silence (ALSA path: 256 frames).
enum { kSilenceFrames = 512 };

static AudioStreamBasicDescription pcm16_format(int channels, int rate) {
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof f);
    f.mSampleRate = (Float64)rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = (UInt32)channels;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = 2u * (UInt32)channels;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = f.mBytesPerFrame;
    return f;
}

// `n` samples of `src` into `dst` with software gain, as the ALSA path does.
static void copy_with_gain(int16_t *dst, const int16_t *src, size_t n, float vol) {
    for (size_t i = 0; i < n; i++) {
        float v = (float)src[i] * vol;
        v = clampf(v, -32768.0f, 32767.0f);
        dst[i] = (int16_t)v;
    }
}

// One Sound: the whole clip in memory, fed to its queue from frame_pos
// until it runs out. Pausing pauses the queue (its clock stops with it);
// the clip ending stops the queue once what was enqueued has played, and
// the IsRunning listener then marks it finished.
typedef struct SoundState {
    Int16Array samples;  // interleaved PCM16
    int channels;
    int rate;

    Mutex control_mutex;  // serializes Play/Pause/Resume/Unload
    AudioQueueRef queue;
    AtomicInt running;   // playing or paused, not yet finished
    AtomicInt paused;
    AtomicInt stopping;  // out of data: AudioQueueStop(async) issued
    AtomicInt frame_pos;  // next frame to enqueue
    AtomicInt volume;     // a float's bits
} SoundState;

static SoundState *sound_state_new(void) {
    SoundState *s = (SoundState *)xcalloc(1, sizeof *s);
    mutex_init(&s->control_mutex);
    atomic_float_store(&s->volume, 1.0f);
    return s;
}

static void sound_state_free(SoundState *s) {
    mutex_destroy(&s->control_mutex);
    array_free(&s->samples);
    free(s);
}

static size_t total_frames(const SoundState *s) { return s->channels > 0 ? s->samples.len / (size_t)s->channels : 0; }

static void sound_fill(void *user, AudioQueueRef q, AudioQueueBufferRef buf) {
    SoundState *s = (SoundState *)user;
    if (atomic_bool_load(&s->stopping)) return;
    const size_t total = total_frames(s);
    const size_t pos = (size_t)atomic_int_load(&s->frame_pos);
    if (pos >= total) {
        // Everything is enqueued; let it play out, then the queue stops.
        atomic_bool_store(&s->stopping, true);
        AudioQueueStop(q, false);
        return;
    }
    const size_t frames = min_size(kBufferFrames, total - pos);
    const size_t ch = (size_t)s->channels;
    copy_with_gain((int16_t *)buf->mAudioData, s->samples.items + pos * ch, frames * ch, atomic_float_load(&s->volume));
    buf->mAudioDataByteSize = (UInt32)(frames * ch * 2u);
    if (AudioQueueEnqueueBuffer(q, buf, 0, NULL) == noErr) atomic_int_add(&s->frame_pos, (int64_t)frames);
}

static void sound_running_changed(void *user, AudioQueueRef q, AudioQueuePropertyID id) {
    (void)id;
    SoundState *s = (SoundState *)user;
    UInt32 is_running = 0;
    UInt32 size = sizeof(is_running);
    if (AudioQueueGetProperty(q, kAudioQueueProperty_IsRunning, &is_running, &size) == noErr && !is_running) {
        atomic_bool_store(&s->running, false);
    }
}

// Disposes the queue (synchronously: no callback runs after this), shared
// by PlaySound (restart) and UnloadSound. Caller holds control_mutex.
static void dispose_queue(SoundState *s) {
    if (s->queue) AudioQueueDispose(s->queue, true);
    s->queue = NULL;
    atomic_bool_store(&s->running, false);
}

// A push-fed stream (gfx_open_audio_stream): the main thread appends
// decoded PCM16 as it arrives, the queue's callback drains it a buffer at
// a time and fills a starved buffer's tail -- or, with nothing queued at
// all, a short buffer -- with silence so the queue keeps going. Every
// enqueued buffer is logged with where it starts on the queue's own
// timeline and how many of its frames are real, so the played-seconds
// clock (which a video track syncs to) counts only real audio that the
// hardware has actually played: AudioQueueGetCurrentTime is the
// device-side position, output latency included, and it stands still
// while the queue is paused.
typedef struct Logged {
    double start;        // queue-timeline frame of its first frame
    size_t frames;       // all frames in it
    size_t real;         // the leading real (non-silence) ones
    double real_before;  // real frames in every earlier buffer
} Logged;

typedef struct StreamState {
    int channels;
    int rate;
    AudioQueueRef queue;

    Mutex queue_mutex;     // guards queue_pcm/read_pos and the buffer log
    Int16Array queue_pcm;  // interleaved PCM16, consumed from `read_pos`
    size_t read_pos;
    struct {
        Logged *items;
        size_t len, cap;
    } log;  // live entries are [log_head, log.len)
    size_t log_head;
    double timeline_end;  // where the next enqueued buffer starts
    double real_total;

    AtomicInt paused;
    AtomicInt volume;   // a float's bits
    bool started;       // AudioQueueStart has run (main thread only)
    double last_clock;  // gfx_audio_stream_played_seconds' monotonic floor (main thread only)
} StreamState;

static void stream_fill(void *user, AudioQueueRef q, AudioQueueBufferRef buf) {
    StreamState *s = (StreamState *)user;
    const size_t ch = (size_t)s->channels;
    int16_t *dst = (int16_t *)buf->mAudioData;
    size_t real = 0, frames = 0;
    mutex_lock(&s->queue_mutex);
    {
        const size_t avail = (s->queue_pcm.len - s->read_pos) / ch;
        real = min_size(kBufferFrames, avail);
        if (real > 0) {
            copy_with_gain(dst, s->queue_pcm.items + s->read_pos, real * ch, atomic_float_load(&s->volume));
            s->read_pos += real * ch;
            // Compact once the consumed prefix dominates (as the ALSA path).
            if (s->read_pos > (1u << 20) && s->read_pos * 2 > s->queue_pcm.len) {
                array_remove_n(&s->queue_pcm, 0, s->read_pos);
                s->read_pos = 0;
            }
        }
        // A partly-filled buffer is topped up with silence to a full one
        // (it ran dry mid-buffer); an empty one becomes a short silence.
        frames = real > 0 ? kBufferFrames : kSilenceFrames;
        memset(dst + real * ch, 0, (frames - real) * ch * sizeof(int16_t));
        Logged entry = {s->timeline_end, frames, real, s->real_total};
        // Drop consumed entries off the front before growing.
        if (s->log_head > 0 && s->log_head * 2 >= s->log.len) {
            array_remove_n(&s->log, 0, s->log_head);
            s->log_head = 0;
        }
        array_push(&s->log, entry);
        s->timeline_end += (double)frames;
        s->real_total += (double)real;
    }
    mutex_unlock(&s->queue_mutex);
    buf->mAudioDataByteSize = (UInt32)(frames * ch * 2u);
    AudioQueueEnqueueBuffer(q, buf, 0, NULL);
}

// Real frames played by queue-timeline position `t`. Drops log entries
// wholly behind `t` (keeping the newest, so `real_before` stays known).
static double real_frames_played(StreamState *s, double t) {
    mutex_lock(&s->queue_mutex);
    while (s->log.len - s->log_head > 1 && s->log.items[s->log_head + 1].start <= t) s->log_head++;
    double out;
    if (s->log.len == s->log_head) {
        out = s->real_total;
    } else {
        const Logged *e = &s->log.items[s->log_head];
        if (t <= e->start) {
            out = e->real_before;
        } else {
            const double into = t - e->start;
            out = e->real_before + ((double)e->real < into ? (double)e->real : into);
        }
    }
    mutex_unlock(&s->queue_mutex);
    return out;
}

static void probe_fill(void *user, AudioQueueRef q, AudioQueueBufferRef buf) {
    (void)user;
    (void)q;
    (void)buf;
}

static void na_init_audio_device(GfxAudioBackend *self) {
    NativeAudio *na = native_of(self);
    if (na->ready) return;
    // Probe once that an output queue can be made at all (no output
    // device, or audio services unavailable), as the ALSA path probes
    // its default device.
    AudioStreamBasicDescription f = pcm16_format(2, 44100);
    AudioQueueRef probe = NULL;
    if (AudioQueueNewOutput(&f, probe_fill, NULL, NULL, NULL, 0, &probe) != noErr) {
        fprintf(stderr, "gfx native: no CoreAudio output available\n");
        return;
    }
    AudioQueueDispose(probe, true);
    na->ready = true;
}

static bool na_is_audio_device_ready(GfxAudioBackend *self) { return native_of(self)->ready; }

static GfxSound na_load_sound(GfxAudioBackend *self, const char *file_name) {
    GfxSound out = {NULL, 0};
    if (!native_of(self)->ready) return out;
    WavData wav;
    wav_init(&wav);
    if (!load_wav_file(file_name, &wav)) {
        wav_free(&wav);
        return out;
    }
    SoundState *s = sound_state_new();
    array_reserve(&s->samples, wav.nsamples);
    if (wav.nsamples) memcpy(s->samples.items, wav.samples, wav.nsamples * sizeof(int16_t));
    s->samples.len = wav.nsamples;
    s->channels = wav.channels;
    s->rate = wav.sample_rate;
    wav_free(&wav);
    out.backend_handle = s;
    out.frameCount = (unsigned int)total_frames(s);
    return out;
}

static GfxSound na_load_sound_from_pcm(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate) {
    GfxSound out = {NULL, 0};
    if (!native_of(self)->ready || samples == NULL || count == 0 || channels <= 0 || rate <= 0) return out;
    SoundState *s = sound_state_new();
    array_reserve(&s->samples, count);
    memcpy(s->samples.items, samples, count * sizeof(int16_t));
    s->samples.len = count;
    s->channels = channels;
    s->rate = rate;
    out.backend_handle = s;
    out.frameCount = (unsigned int)total_frames(s);
    return out;
}

static void na_unload_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    dispose_queue(s);
    mutex_unlock(&s->control_mutex);
    sound_state_free(s);
}

static void na_play_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    // Always (re)starts from the beginning, unlike ResumeSound -- the
    // same raylib distinction the ALSA path keeps.
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    dispose_queue(s);
    atomic_int_store(&s->frame_pos, 0);
    atomic_bool_store(&s->paused, false);
    atomic_bool_store(&s->stopping, false);
    AudioStreamBasicDescription f = pcm16_format(s->channels, s->rate);
    if (AudioQueueNewOutput(&f, sound_fill, s, NULL, NULL, 0, &s->queue) != noErr) {
        s->queue = NULL;
        mutex_unlock(&s->control_mutex);
        return;
    }
    AudioQueueAddPropertyListener(s->queue, kAudioQueueProperty_IsRunning, sound_running_changed, s);
    const UInt32 bytes = kBufferFrames * 2u * (UInt32)s->channels;
    for (UInt32 i = 0; i < kQueueBuffers; i++) {
        AudioQueueBufferRef buf = NULL;
        if (AudioQueueAllocateBuffer(s->queue, bytes, &buf) != noErr) break;
        sound_fill(s, s->queue, buf);
    }
    atomic_bool_store(&s->running, true);
    if (AudioQueueStart(s->queue, NULL) != noErr) dispose_queue(s);
    mutex_unlock(&s->control_mutex);
}

static void na_pause_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    atomic_bool_store(&s->paused, true);
    if (s->queue) AudioQueuePause(s->queue);
    mutex_unlock(&s->control_mutex);
}

static void na_resume_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    // Resumes where it paused; a clip that already finished stays
    // finished (as the ALSA path's exited thread does).
    if (sound.backend_handle == NULL) return;
    SoundState *s = (SoundState *)sound.backend_handle;
    mutex_lock(&s->control_mutex);
    atomic_bool_store(&s->paused, false);
    if (s->queue && atomic_bool_load(&s->running)) AudioQueueStart(s->queue, NULL);
    mutex_unlock(&s->control_mutex);
}

static bool na_is_sound_playing(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    if (sound.backend_handle == NULL) return false;
    SoundState *s = (SoundState *)sound.backend_handle;
    return atomic_bool_load(&s->running) && !atomic_bool_load(&s->paused);
}

static void na_set_sound_volume(GfxAudioBackend *self, GfxSound sound, float volume) {
    (void)self;
    if (sound.backend_handle == NULL) return;
    atomic_float_store(&((SoundState *)sound.backend_handle)->volume, volume);
}

static double na_get_sound_time_played(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    // Frames handed to the output, as the ALSA path counts them.
    if (sound.backend_handle == NULL) return 0.0;
    SoundState *s = (SoundState *)sound.backend_handle;
    if (s->rate <= 0) return 0.0;
    return (double)(size_t)atomic_int_load(&s->frame_pos) / (double)s->rate;
}

static GfxAudioStream na_open_audio_stream(GfxAudioBackend *self, int channels, int rate) {
    GfxAudioStream out = {NULL};
    if (!native_of(self)->ready || channels <= 0 || rate <= 0) return out;
    StreamState *s = (StreamState *)xcalloc(1, sizeof *s);
    mutex_init(&s->queue_mutex);
    atomic_float_store(&s->volume, 1.0f);
    s->channels = channels;
    s->rate = rate;
    array_reserve(&s->queue_pcm, (size_t)(rate * channels) * 2);
    AudioStreamBasicDescription f = pcm16_format(channels, rate);
    if (AudioQueueNewOutput(&f, stream_fill, s, NULL, NULL, 0, &s->queue) != noErr) {
        mutex_destroy(&s->queue_mutex);
        array_free(&s->queue_pcm);
        free(s);
        return out;
    }
    const UInt32 bytes = kBufferFrames * 2u * (UInt32)channels;
    for (UInt32 i = 0; i < kQueueBuffers; i++) {
        AudioQueueBufferRef buf = NULL;
        if (AudioQueueAllocateBuffer(s->queue, bytes, &buf) != noErr) break;
        stream_fill(s, s->queue, buf);  // primes with short silences
    }
    s->started = AudioQueueStart(s->queue, NULL) == noErr;
    out.backend_handle = s;
    return out;
}

static void na_close_audio_stream(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    StreamState *s = (StreamState *)stream.backend_handle;
    if (s->queue) AudioQueueDispose(s->queue, true);  // synchronous: no callback after this
    mutex_destroy(&s->queue_mutex);
    array_free(&s->queue_pcm);
    array_free(&s->log);
    free(s);
}

static void na_push_audio_stream(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count) {
    (void)self;
    if (stream.backend_handle == NULL || samples == NULL || count == 0) return;
    StreamState *s = (StreamState *)stream.backend_handle;
    mutex_lock(&s->queue_mutex);
    array_reserve(&s->queue_pcm, s->queue_pcm.len + count);
    memcpy(s->queue_pcm.items + s->queue_pcm.len, samples, count * sizeof(int16_t));
    s->queue_pcm.len += count;
    mutex_unlock(&s->queue_mutex);
}

static size_t na_audio_stream_queued_frames(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return 0;
    StreamState *s = (StreamState *)stream.backend_handle;
    mutex_lock(&s->queue_mutex);
    const size_t frames = (s->queue_pcm.len - s->read_pos) / (size_t)s->channels;
    mutex_unlock(&s->queue_mutex);
    return frames;
}

static double na_audio_stream_played_seconds(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    if (stream.backend_handle == NULL) return 0.0;
    StreamState *s = (StreamState *)stream.backend_handle;
    AudioTimeStamp ts;
    memset(&ts, 0, sizeof ts);
    // Fails while the queue has not started rendering yet: keep the floor.
    if (s->queue && AudioQueueGetCurrentTime(s->queue, NULL, &ts, NULL) == noErr && (ts.mFlags & kAudioTimeStampSampleTimeValid)) {
        const double secs = real_frames_played(s, ts.mSampleTime < 0.0 ? 0.0 : ts.mSampleTime) / (double)s->rate;
        if (secs > s->last_clock) s->last_clock = secs;
    }
    return s->last_clock;
}

static void na_set_audio_stream_paused(GfxAudioBackend *self, GfxAudioStream stream, bool paused) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    StreamState *s = (StreamState *)stream.backend_handle;
    // std::atomic<bool>::exchange
    int64_t was = atomic_int_load(&s->paused);
    while (!atomic_int_cas(&s->paused, &was, paused ? 1 : 0)) {
    }
    if ((was != 0) == paused || !s->queue) return;
    if (paused) AudioQueuePause(s->queue);
    else s->started = AudioQueueStart(s->queue, NULL) == noErr;
}

static void na_set_audio_stream_volume(GfxAudioBackend *self, GfxAudioStream stream, float volume) {
    (void)self;
    if (stream.backend_handle == NULL) return;
    atomic_float_store(&((StreamState *)stream.backend_handle)->volume, clampf(volume, 0.0f, 2.0f));
}

#elif defined(_WIN32)

// waveOut owns each prepared header until it completes or reset returns.
// Keep headers and PCM at stable addresses for that entire lifetime.
typedef struct WinBuffer {
    WAVEHDR header;
    int16_t *pcm;
    size_t npcm;
} WinBuffer;

typedef struct WinStream {
    HWAVEOUT device;
    int channels, rate;
    bool paused;
    size_t completed;
    float volume;
    struct {
        WinBuffer **items;
        size_t len, cap;
    } buffers;  // live entries are [head, buffers.len)
    size_t head;
} WinStream;

static void win_buffer_free(WinBuffer *b) {
    free(b->pcm);
    free(b);
}

static void win_stream_free(WinStream *s) {
    if (!s) return;
    if (s->device) {
        waveOutReset(s->device);
        for (size_t i = s->head; i < s->buffers.len; i++) waveOutUnprepareHeader(s->device, &s->buffers.items[i]->header, sizeof(WAVEHDR));
        waveOutClose(s->device);
    }
    for (size_t i = s->head; i < s->buffers.len; i++) win_buffer_free(s->buffers.items[i]);
    array_free(&s->buffers);
    free(s);
}

static void win_stream_reap(WinStream *s) {
    while (s->head < s->buffers.len && (s->buffers.items[s->head]->header.dwFlags & WHDR_DONE)) {
        WinBuffer *b = s->buffers.items[s->head];
        s->completed += b->npcm / (size_t)s->channels;
        waveOutUnprepareHeader(s->device, &b->header, sizeof(WAVEHDR));
        win_buffer_free(b);
        s->head++;
    }
    if (s->head == s->buffers.len) {
        s->buffers.len = 0;
        s->head = 0;
    }
}

static WinStream *open_win_stream(int channels, int rate) {
    if (channels <= 0 || channels > 2 || rate <= 0 || rate > 384000) return NULL;
    WinStream *s = (WinStream *)xcalloc(1, sizeof *s);
    s->channels = channels;
    s->rate = rate;
    s->volume = 1.0f;
    WAVEFORMATEX f;
    memset(&f, 0, sizeof f);
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = (WORD)channels;
    f.nSamplesPerSec = (DWORD)rate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = (WORD)(channels * 2);
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    if (waveOutOpen(&s->device, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        fprintf(stderr, "gfx native: could not open Windows audio output\n");
        s->device = NULL;
        win_stream_free(s);
        return NULL;
    }
    return s;
}

typedef struct WinSound {
    int16_t *pcm;
    size_t npcm;
    int channels, rate;
    float volume;
    GfxAudioStream stream;
} WinSound;

static void na_init_audio_device(GfxAudioBackend *self) {
    NativeAudio *na = native_of(self);
    if (!na->ready) {
        WinStream *probe = open_win_stream(2, 44100);
        na->ready = probe != NULL;
        win_stream_free(probe);
    }
}

static bool na_is_audio_device_ready(GfxAudioBackend *self) { return native_of(self)->ready; }

static GfxAudioStream na_open_audio_stream(GfxAudioBackend *self, int channels, int rate) {
    GfxAudioStream out = {NULL};
    if (native_of(self)->ready) out.backend_handle = open_win_stream(channels, rate);
    return out;
}

static void na_close_audio_stream(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    win_stream_free((WinStream *)stream.backend_handle);
}

static void na_push_audio_stream(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count) {
    (void)self;
    WinStream *s = (WinStream *)stream.backend_handle;
    if (!s || !samples) return;
    win_stream_reap(s);
    count -= count % (size_t)s->channels;
    if (!count || count > MAXDWORD / sizeof(int16_t)) return;
    WinBuffer *b = (WinBuffer *)xcalloc(1, sizeof *b);
    b->pcm = (int16_t *)xmalloc(count * sizeof(int16_t));
    memcpy(b->pcm, samples, count * sizeof(int16_t));
    b->npcm = count;
    b->header.lpData = (LPSTR)b->pcm;
    b->header.dwBufferLength = (DWORD)(count * sizeof(int16_t));
    if (waveOutPrepareHeader(s->device, &b->header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
        win_buffer_free(b);
        return;
    }
    if (waveOutWrite(s->device, &b->header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
        waveOutUnprepareHeader(s->device, &b->header, sizeof(WAVEHDR));
        win_buffer_free(b);
        return;
    }
    array_push(&s->buffers, b);
}

static size_t na_audio_stream_queued_frames(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    WinStream *s = (WinStream *)stream.backend_handle;
    if (!s) return 0;
    win_stream_reap(s);
    size_t frames = 0;
    for (size_t i = s->head; i < s->buffers.len; i++) frames += s->buffers.items[i]->npcm / (size_t)s->channels;
    return frames;
}

static double na_audio_stream_played_seconds(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    WinStream *s = (WinStream *)stream.backend_handle;
    if (!s) return 0.0;
    win_stream_reap(s);
    MMTIME position;
    memset(&position, 0, sizeof position);
    position.wType = TIME_SAMPLES;
    if (waveOutGetPosition(s->device, &position, sizeof(position)) == MMSYSERR_NOERROR && position.wType == TIME_SAMPLES) {
        return (double)position.u.sample / s->rate;
    }
    return (double)s->completed / s->rate;
}

static void na_set_audio_stream_paused(GfxAudioBackend *self, GfxAudioStream stream, bool paused) {
    (void)self;
    WinStream *s = (WinStream *)stream.backend_handle;
    if (!s) return;
    if (paused) waveOutPause(s->device);
    else waveOutRestart(s->device);
    s->paused = paused;
}

static void na_set_audio_stream_volume(GfxAudioBackend *self, GfxAudioStream stream, float volume) {
    (void)self;
    WinStream *s = (WinStream *)stream.backend_handle;
    if (!s) return;
    s->volume = clampf(volume, 0.0f, 1.0f);
    const DWORD gain = (DWORD)(s->volume * 65535.0f);
    waveOutSetVolume(s->device, gain | (gain << 16));
}

static GfxSound na_load_sound_from_pcm(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate) {
    GfxSound out = {NULL, 0};
    if (!native_of(self)->ready || !samples || !count || channels <= 0 || channels > 2 || rate <= 0) return out;
    WinSound *s = (WinSound *)xcalloc(1, sizeof *s);
    s->pcm = (int16_t *)xmalloc(count * sizeof(int16_t));
    memcpy(s->pcm, samples, count * sizeof(int16_t));
    s->npcm = count;
    s->channels = channels;
    s->rate = rate;
    s->volume = 1.0f;
    out.frameCount = (unsigned int)(count / (size_t)channels);
    out.backend_handle = s;
    return out;
}

static GfxSound na_load_sound(GfxAudioBackend *self, const char *path) {
    GfxSound none = {NULL, 0};
    FILE *f = fopen(path, "rb");
    if (!f) return none;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    const size_t n = size > 0 ? (size_t)size : 0;
    unsigned char *bytes = (unsigned char *)xmalloc(n);
    const size_t got = fread(bytes, 1, n, f);
    fclose(f);
    WavData wav;
    wav_init(&wav);
    GfxSound out = none;
    if (got == n && wav_load(&wav, bytes, n)) out = na_load_sound_from_pcm(self, wav.samples, wav.nsamples, wav.channels, wav.sample_rate);
    wav_free(&wav);
    free(bytes);
    return out;
}

static void na_unload_sound(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    if (!s) return;
    na_close_audio_stream(self, s->stream);
    free(s->pcm);
    free(s);
}

static void na_play_sound(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    if (!s) return;
    na_close_audio_stream(self, s->stream);
    s->stream = na_open_audio_stream(self, s->channels, s->rate);
    na_set_audio_stream_volume(self, s->stream, s->volume);
    na_push_audio_stream(self, s->stream, s->pcm, s->npcm);
}

static void na_pause_sound(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    if (s) na_set_audio_stream_paused(self, s->stream, true);
}

static void na_resume_sound(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    if (s) na_set_audio_stream_paused(self, s->stream, false);
}

static bool na_is_sound_playing(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    WinStream *stream = s ? (WinStream *)s->stream.backend_handle : NULL;
    return stream && !stream->paused && na_audio_stream_queued_frames(self, s->stream) > 0;
}

static void na_set_sound_volume(GfxAudioBackend *self, GfxSound sound, float volume) {
    WinSound *s = (WinSound *)sound.backend_handle;
    if (s) {
        s->volume = volume;
        na_set_audio_stream_volume(self, s->stream, volume);
    }
}

static double na_get_sound_time_played(GfxAudioBackend *self, GfxSound sound) {
    WinSound *s = (WinSound *)sound.backend_handle;
    return s ? na_audio_stream_played_seconds(self, s->stream) : 0.0;
}

#else  // Emscripten: graceful no-op.

static void na_init_audio_device(GfxAudioBackend *self) { (void)self; }
static bool na_is_audio_device_ready(GfxAudioBackend *self) {
    (void)self;
    return false;
}
static GfxSound na_load_sound(GfxAudioBackend *self, const char *file_name) {
    (void)self;
    (void)file_name;
    GfxSound out = {NULL, 0};
    return out;
}
static GfxSound na_load_sound_from_pcm(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate) {
    (void)self;
    (void)samples;
    (void)count;
    (void)channels;
    (void)rate;
    GfxSound out = {NULL, 0};
    return out;
}
static void na_unload_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
}
static void na_play_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
}
static void na_pause_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
}
static void na_resume_sound(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
}
static bool na_is_sound_playing(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
    return false;
}
static void na_set_sound_volume(GfxAudioBackend *self, GfxSound sound, float volume) {
    (void)self;
    (void)sound;
    (void)volume;
}
static double na_get_sound_time_played(GfxAudioBackend *self, GfxSound sound) {
    (void)self;
    (void)sound;
    return 0.0;
}
static GfxAudioStream na_open_audio_stream(GfxAudioBackend *self, int channels, int rate) {
    (void)self;
    (void)channels;
    (void)rate;
    GfxAudioStream out = {NULL};
    return out;
}
static void na_close_audio_stream(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    (void)stream;
}
static void na_push_audio_stream(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count) {
    (void)self;
    (void)stream;
    (void)samples;
    (void)count;
}
static size_t na_audio_stream_queued_frames(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    (void)stream;
    return 0;
}
static double na_audio_stream_played_seconds(GfxAudioBackend *self, GfxAudioStream stream) {
    (void)self;
    (void)stream;
    return 0.0;
}
static void na_set_audio_stream_paused(GfxAudioBackend *self, GfxAudioStream stream, bool paused) {
    (void)self;
    (void)stream;
    (void)paused;
}
static void na_set_audio_stream_volume(GfxAudioBackend *self, GfxAudioStream stream, float volume) {
    (void)self;
    (void)stream;
    (void)volume;
}

#endif  // MEP_AUDIO_ALSA / MEP_AUDIO_COREAUDIO / _WIN32

static const GfxAudioBackendOps kNativeAudioOps = {
    na_init_audio_device,
    na_is_audio_device_ready,
    na_load_sound,
    na_load_sound_from_pcm,
    na_unload_sound,
    na_play_sound,
    na_pause_sound,
    na_resume_sound,
    na_is_sound_playing,
    na_set_sound_volume,
    na_get_sound_time_played,
    na_open_audio_stream,
    na_close_audio_stream,
    na_push_audio_stream,
    na_audio_stream_queued_frames,
    na_audio_stream_played_seconds,
    na_set_audio_stream_paused,
    na_set_audio_stream_volume,
};

GfxAudioBackend *gfx_native_audio_new(void) {
    NativeAudio *na = (NativeAudio *)xcalloc(1, sizeof *na);
    na->base.ops = &kNativeAudioOps;
    return &na->base;
}

void gfx_native_audio_free(GfxAudioBackend *audio) { free(native_of(audio)); }
