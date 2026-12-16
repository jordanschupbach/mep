#ifndef MEP_AUDIO_CAPTURE_H
#define MEP_AUDIO_CAPTURE_H

// In-house microphone capture (DEPENDENCY_REMOVAL_PLAN.md Phase 5): what
// speech-to-text used to run `ffmpeg -f pulse ... -f segment` for.
//
//   AudioCapture          default input device -> interleaved float frames
//                         on a backend thread. macOS: AudioQueue input
//                         (AudioToolbox) plus the AVFoundation microphone-
//                         permission check (audio_capture_macos.m).
//                         Windows: WASAPI shared mode. Linux: ALSA snd_pcm
//                         capture (until libasound goes). Emscripten:
//                         always fails with an error.
//   AudioResampler        streaming Kaiser-windowed-sinc sample-rate converter.
//   AudioSegmentWriter    mono float in, 16-bit WAV files of N seconds out,
//                         named <dir>/<prefix>_000.wav, _001.wav, ... -- the
//                         same names ffmpeg's segment muxer produced for the
//                         STT flow.
//   audio_record_segments AudioCapture + AudioSegmentWriter, blocking, for a
//                         Job task.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

// --- Capture (one backend per platform) ---------------------------------------

// `frames` frames of audio_capture_channels() interleaved samples in
// [-1, 1], called on a backend thread. Never called again once
// audio_capture_stop() has returned.
typedef void (*AudioFramesFn)(void *ctx, const float *interleaved, size_t frames);

typedef struct AudioCapture AudioCapture;

AudioCapture *audio_capture_new(void);
/** @brief Stops (see audio_capture_stop) and releases. */
void audio_capture_free(AudioCapture *c);
// Opens the default input device and starts delivering frames. On failure
// (no device, microphone permission denied, ...) returns false with a
// user-facing message in *error.
bool audio_capture_start(AudioCapture *c, AudioFramesFn fn, void *ctx, Str *error);
// Stops and closes the device; blocks until no callback is running.
void audio_capture_stop(AudioCapture *c);
// The format frames are delivered in; valid after a successful start.
int audio_capture_sample_rate(const AudioCapture *c);
int audio_capture_channels(const AudioCapture *c);
// True once the device failed after a successful start (unplugged, stream
// error); *error gets the reason.
bool audio_capture_failed(AudioCapture *c, Str *error);

// --- Resampling ---------------------------------------------------------------

typedef struct AudioFloats {
    float *items;
    size_t len, cap;
} AudioFloats;

// Streaming band-limited resampler for one channel. Each output sample is
// a Kaiser-windowed sinc (beta 9, 32 zero crossings each side) evaluated
// from a finely tabulated kernel, with the cutoff at 0.9 x the lower
// Nyquist, so downsampling does not alias. The filter's delay is
// compensated: output sample k corresponds to input time k * in/out, and
// after audio_resampler_flush exactly round(inputs * out/in) samples have
// come out.
typedef struct AudioResampler {
    int in_rate, out_rate;
    double step;     // input samples per output sample
    double cutoff;   // 2 * fc, fc in cycles per input sample
    int half_width;  // filter half length, in input samples
    float *table;
    AudioFloats buf;  // input history; buf.items[0] is input index base
    long long base;   // may start negative (the zero-padded lead-in)
    uint64_t total_in, total_out;
} AudioResampler;

void audio_resampler_init(AudioResampler *r, int in_rate, int out_rate);
void audio_resampler_free(AudioResampler *r);
/** @brief Feeds `count` input samples; appends the outputs they complete to `out`. */
void audio_resampler_process(AudioResampler *r, const float *in, size_t count, AudioFloats *out);
// Ends the stream: appends the samples still held back by the filter.
void audio_resampler_flush(AudioResampler *r, AudioFloats *out);

// Converts float to int16 with clipping and dither-free rounding.
int16_t audio_float_to_pcm16(float v);

// --- Segment files --------------------------------------------------------------

typedef struct AudioSegmentOptions {
    const char *dir;     // created if missing; NULL or "" is the current directory
    const char *prefix;  // files are <dir>/<prefix>_%03d.wav; NULL or "" is "chunk"
    double chunk_seconds;
    int out_rate;
    // A final partial segment shorter than this is dropped rather than
    // written (Whisper rejects audio under 0.1 s).
    double min_final_seconds;
} AudioSegmentOptions;

#define AUDIO_SEGMENT_OPTIONS_INIT {"", "chunk", 4.0, 16000, 0.1}

typedef void (*AudioSegmentFn)(void *ctx, const char *path);

typedef struct AudioSegmentWriter {
    Str dir, prefix;
    double chunk_seconds, min_final_seconds;
    int out_rate;
    AudioResampler resampler;
    AudioSegmentFn ready;
    void *ready_ctx;
    size_t chunk_samples;
    AudioFloats scratch;
    struct {
        int16_t *items;
        size_t len, cap;
    } pending;
    int index;  // segments written
} AudioSegmentWriter;

/** @brief `ready` (may be NULL) is called with each segment's path once written. */
void audio_segment_writer_init(AudioSegmentWriter *w, const AudioSegmentOptions *options, int in_rate,
                               AudioSegmentFn ready, void *ready_ctx);
void audio_segment_writer_free(AudioSegmentWriter *w);
// Mono input at in_rate. Returns false (with *error) if a file write failed.
bool audio_segment_writer_push(AudioSegmentWriter *w, const float *mono, size_t count, Str *error);
// Flushes the resampler and writes the final partial segment.
bool audio_segment_writer_finish(AudioSegmentWriter *w, Str *error);
/** @brief Replaces `*out` with segment `index`'s path. */
void audio_segment_writer_path(const AudioSegmentWriter *w, int index, Str *out);

// --- Recording ------------------------------------------------------------------

typedef struct AudioRecordEvents {
    void (*on_segment)(void *ctx, const char *path);  // may be NULL
    // Non-fatal problems, e.g. the input is pure digital silence (what a
    // muted device or a silently refused permission produces). May be NULL.
    void (*on_warning)(void *ctx, const char *message);
    bool (*cancelled)(void *ctx);  // polled about every 100 ms
    void *ctx;
} AudioRecordEvents;

// Records from the default input device into rolling segment files until
// `events->cancelled` returns true, then writes the final partial segment
// and returns 0. On failure returns non-zero with a message in *error.
int audio_record_segments(const AudioSegmentOptions *options, const AudioRecordEvents *events, Str *error);

#endif  // MEP_AUDIO_CAPTURE_H
