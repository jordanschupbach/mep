// In-house microphone capture -- see audio_capture.h. This file holds the
// platform-neutral parts (resampler, segment writer, audio_record_segments)
// and the Linux (ALSA), Windows (WASAPI) and Emscripten capture backends;
// the macOS backend is audio_capture_macos.m.

// alsa/asoundlib.h needs POSIX's declarations (struct timespec & co)
// under -std=c17; this must come before any system header.
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "audio_capture.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "wav_doc.h"

#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#elif !defined(__EMSCRIPTEN__) && !defined(__APPLE__) && !defined(MEP_FAST)
#include <alsa/asoundlib.h>

#include <errno.h>
#endif

// ---------------------------------------------------------------------------
// Resampler

#define kZeroCrossings 32     // kernel half length, in sinc zero crossings
#define kTableResolution 512  // table entries per zero crossing
#define KAISER_BETA 9.0  // ~ -90 dB sidelobes
#define PASSBAND 0.9     // cutoff as a fraction of the lower Nyquist
#define CAPTURE_PI 3.14159265358979323846

// Zeroth-order modified Bessel function of the first kind (power series).
static double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 64; ++k) {
        term *= q / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

void audio_resampler_init(AudioResampler *r, int in_rate, int out_rate) {
    memset(r, 0, sizeof *r);
    r->in_rate = in_rate > 0 ? in_rate : 1;
    r->out_rate = out_rate > 0 ? out_rate : 1;
    r->step = (double)r->in_rate / (double)r->out_rate;
    const double down = (double)r->out_rate / (double)r->in_rate;
    const double ratio = down < 1.0 ? down : 1.0;
    r->cutoff = PASSBAND * ratio;
    r->half_width = (int)ceil((double)kZeroCrossings / r->cutoff);
    // table[i] = sinc(u) * kaiser(u / Z) at u = i / kTableResolution zero
    // crossings; two guard entries keep the interpolation in bounds.
    const size_t n = (size_t)(kZeroCrossings * kTableResolution) + 2;
    r->table = (float *)xmalloc(xmul(n, sizeof *r->table));
    const double i0_beta = bessel_i0(KAISER_BETA);
    for (size_t i = 0; i < n; ++i) {
        const double u = (double)i / kTableResolution;
        if (u >= kZeroCrossings) {
            r->table[i] = 0.0f;
            continue;
        }
        const double sinc = u == 0.0 ? 1.0 : sin(CAPTURE_PI * u) / (CAPTURE_PI * u);
        const double rr = u / kZeroCrossings;
        const double window = bessel_i0(KAISER_BETA * sqrt(1.0 - rr * rr)) / i0_beta;
        r->table[i] = (float)(sinc * window);
    }
    // Lead-in: half_width zeros before input sample 0, so the first output
    // (centred on input 0) has a full history and the filter delay is
    // compensated.
    r->base = -(long long)r->half_width;
    array_reserve(&r->buf, (size_t)r->half_width);
    memset(r->buf.items, 0, (size_t)r->half_width * sizeof(float));
    r->buf.len = (size_t)r->half_width;
}

void audio_resampler_free(AudioResampler *r) {
    free(r->table);
    array_free(&r->buf);
    r->table = NULL;
}

static void floats_append(AudioFloats *a, const float *v, size_t n) {
    if (n == 0) return;
    array_reserve(a, a->len + n);
    memcpy(a->items + a->len, v, n * sizeof(float));
    a->len += n;
}

static void produce(AudioResampler *r, AudioFloats *out, uint64_t limit) {
    const uint64_t in = (uint64_t)r->in_rate, outr = (uint64_t)r->out_rate;
    const double scale = (double)kTableResolution * r->cutoff;
    const size_t table_last = (size_t)(kZeroCrossings * kTableResolution);
    while (r->total_out < limit) {
        // Exact rational position of this output on the input timeline:
        // no accumulated drift however long the recording runs.
        const uint64_t num = r->total_out * in;
        const long long whole = (long long)(num / outr);
        const double frac = (double)(num % outr) / (double)outr;
        const long long rel = whole - r->base;
        if (rel + r->half_width >= (long long)r->buf.len) break;
        double acc = 0.0;
        for (long long j = rel - r->half_width + 1; j <= rel + r->half_width; ++j) {
            const double d = fabs((double)(j - rel) - frac);
            const double x = d * scale;
            const size_t i = (size_t)x;
            if (i >= table_last) continue;
            const double t = x - (double)i;
            const double h = (double)r->table[i] * (1.0 - t) + (double)r->table[i + 1] * t;
            acc += h * (double)r->buf.items[j];
        }
        array_push(out, (float)(acc * r->cutoff));
        ++r->total_out;
    }
    // Drop history the next output no longer reaches (in batches, so the
    // move is amortised).
    const uint64_t next = r->total_out * in / outr;
    const long long keep_from = (long long)next - r->base - r->half_width;
    if (keep_from > 8192) {
        array_remove_n(&r->buf, 0, (size_t)keep_from);
        r->base += keep_from;
    }
}

void audio_resampler_process(AudioResampler *r, const float *in, size_t count, AudioFloats *out) {
    if (r->in_rate == r->out_rate) {
        floats_append(out, in, count);
        r->total_in += count;
        r->total_out += count;
        return;
    }
    floats_append(&r->buf, in, count);
    r->total_in += count;
    produce(r, out, UINT64_MAX);
}

void audio_resampler_flush(AudioResampler *r, AudioFloats *out) {
    if (r->in_rate == r->out_rate) return;
    const uint64_t in = (uint64_t)r->in_rate, outr = (uint64_t)r->out_rate;
    const uint64_t target = (r->total_in * outr + in / 2) / in;
    const size_t pad = (size_t)r->half_width + 2;
    array_reserve(&r->buf, r->buf.len + pad);
    memset(r->buf.items + r->buf.len, 0, pad * sizeof(float));
    r->buf.len += pad;
    produce(r, out, target);
}

int16_t audio_float_to_pcm16(float v) {
    if (!(v == v)) return 0;  // NaN
    const float c = v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
    return (int16_t)lround((double)c * 32767.0);
}

// ---------------------------------------------------------------------------
// Segment writer

void audio_segment_writer_init(AudioSegmentWriter *w, const AudioSegmentOptions *options, int in_rate,
                               AudioSegmentFn ready, void *ready_ctx) {
    memset(w, 0, sizeof *w);
    w->dir = str_from_cstr(options->dir ? options->dir : "");
    w->prefix = str_from_cstr(options->prefix && options->prefix[0] ? options->prefix : "chunk");
    w->chunk_seconds = options->chunk_seconds;
    w->min_final_seconds = options->min_final_seconds;
    w->out_rate = options->out_rate > 0 ? options->out_rate : 16000;
    audio_resampler_init(&w->resampler, in_rate, w->out_rate);
    w->ready = ready;
    w->ready_ctx = ready_ctx;
    const double secs = w->chunk_seconds > 0.1 ? w->chunk_seconds : 0.1;
    w->chunk_samples = (size_t)round(secs * w->out_rate);
}

void audio_segment_writer_free(AudioSegmentWriter *w) {
    str_free(&w->dir);
    str_free(&w->prefix);
    audio_resampler_free(&w->resampler);
    array_free(&w->scratch);
    array_free(&w->pending);
}

void audio_segment_writer_path(const AudioSegmentWriter *w, int index, Str *out) {
    char num[32];
    snprintf(num, sizeof num, "_%03d.wav", index);
    str_set(out, w->dir.len ? str_view(&w->dir) : SV_LIT("."));
    const char last = out->ptr[out->len - 1];
    if (last != '/' && last != '\\') str_push(out, '/');
    str_append(out, str_view(&w->prefix));
    str_append_cstr(out, num);
}

static bool write_segment(AudioSegmentWriter *w, const int16_t *samples, size_t count, Str *error) {
    if (w->index == 0 && w->dir.len) fs_mkdir_p(str_cstr(&w->dir));  // a failure shows in the write
    Str path = STR_INIT;
    audio_segment_writer_path(w, w->index, &path);
    const bool ok = wav_write_pcm16(str_cstr(&path), samples, count, w->out_rate, 1, error);
    if (ok) {
        ++w->index;
        if (w->ready) w->ready(w->ready_ctx, str_cstr(&path));
    }
    str_free(&path);
    return ok;
}

static void pend_scratch(AudioSegmentWriter *w) {
    array_reserve(&w->pending, w->pending.len + w->scratch.len);
    for (size_t i = 0; i < w->scratch.len; i++) w->pending.items[w->pending.len++] = audio_float_to_pcm16(w->scratch.items[i]);
}

// Writes every whole segment pending holds; returns how many samples that took.
static bool write_full_segments(AudioSegmentWriter *w, size_t *done, Str *error) {
    *done = 0;
    while (w->pending.len - *done >= w->chunk_samples) {
        if (!write_segment(w, w->pending.items + *done, w->chunk_samples, error)) return false;
        *done += w->chunk_samples;
    }
    return true;
}

bool audio_segment_writer_push(AudioSegmentWriter *w, const float *mono, size_t count, Str *error) {
    array_clear(&w->scratch);
    audio_resampler_process(&w->resampler, mono, count, &w->scratch);
    pend_scratch(w);
    size_t done = 0;
    if (!write_full_segments(w, &done, error)) return false;
    if (done) array_remove_n(&w->pending, 0, done);
    return true;
}

bool audio_segment_writer_finish(AudioSegmentWriter *w, Str *error) {
    array_clear(&w->scratch);
    audio_resampler_flush(&w->resampler, &w->scratch);
    pend_scratch(w);
    size_t done = 0;
    if (!write_full_segments(w, &done, error)) return false;
    const size_t rest = w->pending.len - done;
    const double min_final = (w->min_final_seconds > 0.0 ? w->min_final_seconds : 0.0) * w->out_rate;
    bool ok = true;
    if (rest > 0 && (double)rest >= min_final) ok = write_segment(w, w->pending.items + done, rest, error);
    array_clear(&w->pending);
    return ok;
}

// ---------------------------------------------------------------------------
// audio_record_segments

typedef struct RecordShared {
    Mutex mu;
    Cond cv;
    AudioFloats mono;
    AudioCapture *capture;
} RecordShared;

// Device callback: downmixes to mono and queues for the recording thread.
static void record_on_frames(void *ctx, const float *in, size_t frames) {
    RecordShared *shared = (RecordShared *)ctx;
    const int chans = audio_capture_channels(shared->capture);
    const int ch = chans > 1 ? chans : 1;
    mutex_lock(&shared->mu);
    if (ch == 1) {
        floats_append(&shared->mono, in, frames);
    } else {
        const size_t c = (size_t)ch;
        array_reserve(&shared->mono, shared->mono.len + frames);
        for (size_t f = 0; f < frames; ++f) {
            float sum = 0.0f;
            for (size_t k = 0; k < c; ++k) sum += in[f * c + k];
            shared->mono.items[shared->mono.len++] = sum / (float)ch;
        }
    }
    cond_signal(&shared->cv);
    mutex_unlock(&shared->mu);
}

static void forward_segment(void *ctx, const char *path) {
    const AudioRecordEvents *events = (const AudioRecordEvents *)ctx;
    if (events->on_segment) events->on_segment(events->ctx, path);
}

static int record_fail(Str *error, const Str *why) {
    if (error) str_set(error, str_view(why));
    return 1;
}

int audio_record_segments(const AudioSegmentOptions *options, const AudioRecordEvents *events, Str *error) {
    RecordShared shared;
    memset(&shared, 0, sizeof shared);
    mutex_init(&shared.mu);
    cond_init(&shared.cv);
    shared.capture = audio_capture_new();
    AudioSegmentWriter writer;
    bool have_writer = false;
    Str failure = STR_INIT;
    AudioFloats batch = {NULL, 0, 0};
    int rc = 1;

    if (!audio_capture_start(shared.capture, record_on_frames, &shared, &failure)) {
        record_fail(error, &failure);
        goto done;
    }
    audio_segment_writer_init(&writer, options, audio_capture_sample_rate(shared.capture), forward_segment,
                              (void *)events);
    have_writer = true;
    const int64_t started = time_monotonic_ns();
    const size_t silence_window = (size_t)audio_capture_sample_rate(shared.capture) * 2;
    size_t seen = 0;
    bool any_nonzero = false, warned = false;
    while (!events->cancelled(events->ctx)) {
        array_clear(&batch);
        mutex_lock(&shared.mu);
        // Wait up to 100 ms for frames.
        const int64_t deadline = time_monotonic_ns() + 100 * 1000000LL;
        while (shared.mono.len == 0) {
            const int64_t left = deadline - time_monotonic_ns();
            if (left <= 0) break;
            cond_wait_ms(&shared.cv, &shared.mu, (uint32_t)((left + 999999) / 1000000));
        }
        const AudioFloats tmp = batch;
        batch = shared.mono;
        shared.mono = tmp;
        mutex_unlock(&shared.mu);
        if (audio_capture_failed(shared.capture, &failure)) {
            audio_capture_stop(shared.capture);
            record_fail(error, &failure);
            goto done;
        }
        if (batch.len == 0) {
            if (seen == 0 && time_monotonic_ns() - started > 5 * 1000000000LL) {
                audio_capture_stop(shared.capture);
                if (error) str_set(error, SV_LIT("no audio arrived from the input device within 5 seconds"));
                goto done;
            }
            continue;
        }
        for (size_t i = 0; !any_nonzero && i < batch.len; i++) any_nonzero = batch.items[i] != 0.0f;
        seen += batch.len;
        if (!any_nonzero && !warned && seen >= silence_window) {
            warned = true;
            if (events->on_warning)
                events->on_warning(events->ctx,
                                   "the microphone delivers pure digital silence -- the input may be muted, or "
                                   "microphone access may have been refused");
        }
        if (!audio_segment_writer_push(&writer, batch.items, batch.len, &failure)) {
            audio_capture_stop(shared.capture);
            record_fail(error, &failure);
            goto done;
        }
    }
    audio_capture_stop(shared.capture);
    array_clear(&batch);
    mutex_lock(&shared.mu);
    {
        const AudioFloats tmp = batch;
        batch = shared.mono;
        shared.mono = tmp;
    }
    mutex_unlock(&shared.mu);
    if ((batch.len && !audio_segment_writer_push(&writer, batch.items, batch.len, &failure)) ||
        !audio_segment_writer_finish(&writer, &failure)) {
        record_fail(error, &failure);
        goto done;
    }
    rc = 0;
done:
    audio_capture_free(shared.capture);  // stopped by now; a no-op stop
    if (have_writer) audio_segment_writer_free(&writer);
    array_free(&batch);
    array_free(&shared.mono);
    cond_destroy(&shared.cv);
    mutex_destroy(&shared.mu);
    str_free(&failure);
    return rc;
}

// ---------------------------------------------------------------------------
// Capture backends (macOS: audio_capture_macos.m)

#if defined(__EMSCRIPTEN__) || defined(MEP_FAST)

struct AudioCapture {
    int unused;
};
AudioCapture *audio_capture_new(void) { return (AudioCapture *)xcalloc(1, sizeof(AudioCapture)); }
void audio_capture_free(AudioCapture *c) { free(c); }
bool audio_capture_start(AudioCapture *c, AudioFramesFn fn, void *ctx, Str *error) {
    (void)c;
    (void)fn;
    (void)ctx;
    if (error) str_set(error, SV_LIT("microphone capture is not available in this build"));
    return false;
}
void audio_capture_stop(AudioCapture *c) { (void)c; }
int audio_capture_sample_rate(const AudioCapture *c) {
    (void)c;
    return 0;
}
int audio_capture_channels(const AudioCapture *c) {
    (void)c;
    return 0;
}
bool audio_capture_failed(AudioCapture *c, Str *error) {
    (void)c;
    (void)error;
    return false;
}

#elif !defined(__APPLE__)

// What the ALSA and WASAPI backends share: the callback, the reader
// thread, and the first failure seen after a successful start.
typedef struct CaptureCommon {
    AudioFramesFn fn;
    void *ctx;
    Thread thread;
    bool thread_live;
    AtomicInt running;
    Mutex mu;
    Str failure;
    int rate, channels;
} CaptureCommon;

static void common_init(CaptureCommon *c, int rate, int channels) {
    memset(c, 0, sizeof *c);
    mutex_init(&c->mu);
    c->rate = rate;
    c->channels = channels;
}

static void common_fail(CaptureCommon *c, StrView msg) {
    mutex_lock(&c->mu);
    if (c->failure.len == 0) str_set(&c->failure, msg);
    mutex_unlock(&c->mu);
}

static void common_clear_failure(CaptureCommon *c) {
    mutex_lock(&c->mu);
    str_clear(&c->failure);
    mutex_unlock(&c->mu);
}

static void common_join(CaptureCommon *c) {
    atomic_int_store(&c->running, 0);
    if (c->thread_live) {
        thread_join(&c->thread);
        c->thread_live = false;
    }
}

static bool common_failed(CaptureCommon *c, Str *error) {
    mutex_lock(&c->mu);
    const bool failed = c->failure.len != 0;
    if (failed && error) str_set(error, str_view(&c->failure));
    mutex_unlock(&c->mu);
    return failed;
}

static void common_destroy(CaptureCommon *c) {
    mutex_destroy(&c->mu);
    str_free(&c->failure);
}

#if defined(_WIN32)

// WASAPI shared-mode capture of the default communications-or-console
// input (eCapture/eConsole), polled every 10 ms on a thread of our own.
// Everything COM is created and released on that thread.
struct AudioCapture {
    CaptureCommon common;
    // Start's handshake with the thread: done turns true once `err`
    // (empty = success) is final.
    Mutex ready_mu;
    Cond ready_cv;
    bool ready_done;
    Str ready_err;
};

// The COM class and interface ids, spelled out so no GUID library or
// __uuidof (C++ only) is needed.
static const CLSID kClsidMMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID kIidIMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const IID kIidIAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const IID kIidIAudioCaptureClient = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};

static void hr_message(Str *out, const char *what, HRESULT hr) {
    str_clear(out);
    if (hr == E_ACCESSDENIED)
        str_appendf(out,
                    "%s: microphone access denied -- allow desktop apps to use the microphone in "
                    "Settings > Privacy & security > Microphone (HRESULT 0x%08lX)",
                    what, (unsigned long)hr);
    else
        str_appendf(out, "%s failed (HRESULT 0x%08lX)", what, (unsigned long)hr);
}

static void wasapi_ready(AudioCapture *c, const Str *err) {
    mutex_lock(&c->ready_mu);
    str_set(&c->ready_err, str_view(err));
    c->ready_done = true;
    cond_signal(&c->ready_cv);
    mutex_unlock(&c->ready_mu);
}

// The capture thread: opens the device, reports the outcome through the
// ready handshake, then pumps packets until `running` turns false.
static void wasapi_thread(void *arg) {
    AudioCapture *impl = (AudioCapture *)arg;
    CaptureCommon *cc = &impl->common;
    const HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    IAudioCaptureClient *capture = NULL;
    WAVEFORMATEX *mix = NULL;
    Str err = STR_INIT;
    bool is_float = false;
    int bits = 0;
    HRESULT hr = CoCreateInstance(&kClsidMMDeviceEnumerator, NULL, CLSCTX_ALL, &kIidIMMDeviceEnumerator,
                                  (void **)&enumerator);
    if (FAILED(hr)) hr_message(&err, "creating the audio device enumerator", hr);
    if (err.len == 0) {
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eCapture, eConsole, &device);
        if (hr == (HRESULT)E_NOTFOUND) str_set(&err, SV_LIT("no microphone / input device found"));
        else if (FAILED(hr)) hr_message(&err, "opening the default input device", hr);
    }
    if (err.len == 0) {
        hr = IMMDevice_Activate(device, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client);
        if (FAILED(hr)) hr_message(&err, "activating the input device", hr);
    }
    if (err.len == 0) {
        hr = IAudioClient_GetMixFormat(client, &mix);
        if (FAILED(hr)) hr_message(&err, "reading the input format", hr);
    }
    if (err.len == 0) {
        bits = mix->wBitsPerSample;
        if (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
            is_float = true;
        } else if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22) {
            // The KSDATAFORMAT_SUBTYPE_* GUIDs are {0000000X-0000-0010-8000-
            // 00aa00389b71} with X the plain format tag, so Data1 tells them
            // apart without linking ksuser for the GUID constants.
            const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)mix;
            is_float = ext->SubFormat.Data1 == (unsigned long)WAVE_FORMAT_IEEE_FLOAT;
            if (!is_float && ext->SubFormat.Data1 != (unsigned long)WAVE_FORMAT_PCM)
                str_set(&err, SV_LIT("unsupported input sample format"));
        } else if (mix->wFormatTag != WAVE_FORMAT_PCM) {
            str_set(&err, SV_LIT("unsupported input sample format"));
        }
        if (err.len == 0 && !(is_float ? bits == 32 : (bits == 16 || bits == 32)))
            str_set(&err, SV_LIT("unsupported input sample size"));
    }
    if (err.len == 0) {
        const REFERENCE_TIME buffer_100ns = 2000000;  // 200 ms
        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, buffer_100ns, 0, mix, NULL);
        if (FAILED(hr)) hr_message(&err, "initializing the input stream", hr);
    }
    if (err.len == 0) {
        hr = IAudioClient_GetService(client, &kIidIAudioCaptureClient, (void **)&capture);
        if (FAILED(hr)) hr_message(&err, "getting the capture service", hr);
    }
    if (err.len == 0) {
        cc->rate = (int)mix->nSamplesPerSec;
        cc->channels = (int)mix->nChannels;
        hr = IAudioClient_Start(client);
        if (FAILED(hr)) hr_message(&err, "starting the input stream", hr);
    }
    const bool ok = err.len == 0;
    if (ok) atomic_int_store(&cc->running, 1);
    wasapi_ready(impl, &err);

    AudioFloats conv = {NULL, 0, 0};
    const size_t ch = ok ? (size_t)cc->channels : 0;
    Str msg = STR_INIT;
    while (ok && atomic_int_load(&cc->running)) {
        Sleep(10);
        UINT32 packet = 0;
        hr = IAudioCaptureClient_GetNextPacketSize(capture, &packet);
        while (SUCCEEDED(hr) && packet > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = IAudioCaptureClient_GetBuffer(capture, &data, &frames, &flags, NULL, NULL);
            if (FAILED(hr)) break;
            const size_t n = (size_t)frames * ch;
            array_reserve(&conv, n);
            conv.len = n;
            if (n) memset(conv.items, 0, n * sizeof(float));
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                if (is_float) {
                    memcpy(conv.items, data, n * sizeof(float));
                } else if (bits == 16) {
                    const int16_t *src = (const int16_t *)data;
                    for (size_t i = 0; i < n; ++i) conv.items[i] = (float)src[i] / 32768.0f;
                } else {
                    const int32_t *src = (const int32_t *)data;
                    for (size_t i = 0; i < n; ++i) conv.items[i] = (float)((double)src[i] / 2147483648.0);
                }
            }
            IAudioCaptureClient_ReleaseBuffer(capture, frames);
            if (frames && cc->fn) cc->fn(cc->ctx, conv.items, frames);
            hr = IAudioCaptureClient_GetNextPacketSize(capture, &packet);
        }
        if (FAILED(hr)) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) str_set(&msg, SV_LIT("the input device was disconnected"));
            else hr_message(&msg, "reading from the input device", hr);
            common_fail(cc, str_view(&msg));
            break;
        }
    }
    str_free(&msg);
    array_free(&conv);
    if (client && ok) IAudioClient_Stop(client);
    if (mix) CoTaskMemFree(mix);
    if (capture) IAudioCaptureClient_Release(capture);
    if (client) IAudioClient_Release(client);
    if (device) IMMDevice_Release(device);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    str_free(&err);
    if (SUCCEEDED(co)) CoUninitialize();
}

AudioCapture *audio_capture_new(void) {
    AudioCapture *c = (AudioCapture *)xcalloc(1, sizeof *c);
    common_init(&c->common, 0, 0);
    mutex_init(&c->ready_mu);
    cond_init(&c->ready_cv);
    return c;
}

void audio_capture_free(AudioCapture *c) {
    if (!c) return;
    audio_capture_stop(c);
    common_destroy(&c->common);
    mutex_destroy(&c->ready_mu);
    cond_destroy(&c->ready_cv);
    str_free(&c->ready_err);
    free(c);
}

bool audio_capture_start(AudioCapture *c, AudioFramesFn fn, void *ctx, Str *error) {
    audio_capture_stop(c);
    c->common.fn = fn;
    c->common.ctx = ctx;
    common_clear_failure(&c->common);
    c->ready_done = false;
    str_clear(&c->ready_err);
    if (!thread_start(&c->common.thread, wasapi_thread, c)) {
        if (error) str_set(error, SV_LIT("cannot start the audio input thread"));
        return false;
    }
    c->common.thread_live = true;
    mutex_lock(&c->ready_mu);
    while (!c->ready_done) cond_wait(&c->ready_cv, &c->ready_mu);
    mutex_unlock(&c->ready_mu);
    if (c->ready_err.len) {
        common_join(&c->common);
        if (error) str_set(error, str_view(&c->ready_err));
        return false;
    }
    return true;
}

void audio_capture_stop(AudioCapture *c) { common_join(&c->common); }

#else  // ALSA

// ALSA capture through the "default" PCM (PulseAudio/PipeWire's plugin on
// a desktop, dmix/dsnoop otherwise), mono S16 at 48 kHz -- the plug layer
// converts from whatever the hardware does, the resampler takes it to
// 16 kHz. A reader thread waits on the PCM (100 ms timeout, so stop never
// hangs on a stalled device) and reads what is available.
struct AudioCapture {
    CaptureCommon common;
    snd_pcm_t *pcm;
};

enum { kAlsaPeriod = 1024 };

static void alsa_fail(CaptureCommon *cc, int rc) {
    Str msg = str_from_cstr("audio input error: ");
    str_append_cstr(&msg, snd_strerror(rc));
    common_fail(cc, str_view(&msg));
    str_free(&msg);
}

static void alsa_thread(void *arg) {
    AudioCapture *impl = (AudioCapture *)arg;
    CaptureCommon *cc = &impl->common;
    const size_t n_raw = (size_t)kAlsaPeriod * (size_t)cc->channels;
    int16_t *raw = (int16_t *)xmalloc(xmul(n_raw, sizeof *raw));
    float *conv = (float *)xmalloc(xmul(n_raw, sizeof *conv));
    while (atomic_int_load(&cc->running)) {
        const int w = snd_pcm_wait(impl->pcm, 100);
        if (w == 0) continue;  // timeout: re-check running
        if (w < 0) {
            if (snd_pcm_recover(impl->pcm, w, 1) < 0) {
                alsa_fail(cc, w);
                break;
            }
            continue;
        }
        const snd_pcm_sframes_t n = snd_pcm_readi(impl->pcm, raw, kAlsaPeriod);
        if (n == -EAGAIN) continue;
        if (n < 0) {
            const int rc = snd_pcm_recover(impl->pcm, (int)n, 1);
            if (rc < 0) {
                alsa_fail(cc, rc);
                break;
            }
            continue;
        }
        const size_t samples = (size_t)n * (size_t)cc->channels;
        for (size_t i = 0; i < samples; ++i) conv[i] = (float)raw[i] / 32768.0f;
        if (n > 0 && cc->fn) cc->fn(cc->ctx, conv, (size_t)n);
    }
    free(conv);
    free(raw);
}

AudioCapture *audio_capture_new(void) {
    AudioCapture *c = (AudioCapture *)xcalloc(1, sizeof *c);
    common_init(&c->common, 48000, 1);
    return c;
}

void audio_capture_free(AudioCapture *c) {
    if (!c) return;
    audio_capture_stop(c);
    common_destroy(&c->common);
    free(c);
}

static void alsa_error(Str *error, const char *what, int rc) {
    if (!error) return;
    str_set(error, sv_from_cstr(what));
    str_append_cstr(error, snd_strerror(rc));
}

bool audio_capture_start(AudioCapture *c, AudioFramesFn fn, void *ctx, Str *error) {
    audio_capture_stop(c);
    c->common.fn = fn;
    c->common.ctx = ctx;
    common_clear_failure(&c->common);
    int rc = snd_pcm_open(&c->pcm, "default", SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (rc < 0) {
        c->pcm = NULL;
        alsa_error(error, "cannot open the default audio input: ", rc);
        return false;
    }
    rc = snd_pcm_set_params(c->pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, (unsigned int)c->common.channels,
                            (unsigned int)c->common.rate, 1 /* soft resample */, 200000 /* us latency */);
    if (rc >= 0) rc = snd_pcm_prepare(c->pcm);
    if (rc >= 0) rc = snd_pcm_start(c->pcm);
    if (rc < 0) {
        snd_pcm_close(c->pcm);
        c->pcm = NULL;
        alsa_error(error, "cannot configure the default audio input: ", rc);
        return false;
    }
    atomic_int_store(&c->common.running, 1);
    if (!thread_start(&c->common.thread, alsa_thread, c)) {
        atomic_int_store(&c->common.running, 0);
        snd_pcm_close(c->pcm);
        c->pcm = NULL;
        if (error) str_set(error, SV_LIT("cannot start the audio input thread"));
        return false;
    }
    c->common.thread_live = true;
    return true;
}

void audio_capture_stop(AudioCapture *c) {
    common_join(&c->common);
    if (c->pcm) {
        snd_pcm_drop(c->pcm);
        snd_pcm_close(c->pcm);
        c->pcm = NULL;
    }
}

#endif  // _WIN32 / ALSA

int audio_capture_sample_rate(const AudioCapture *c) { return c->common.rate; }
int audio_capture_channels(const AudioCapture *c) { return c->common.channels; }
bool audio_capture_failed(AudioCapture *c, Str *error) { return common_failed(&c->common, error); }

#endif  // backends (macOS: audio_capture_macos.m)
