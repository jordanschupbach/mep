// Microphone-free tests for audio_capture.h: the resampler (length,
// frequency, passband gain, anti-aliasing, streaming == one-shot), the WAV
// writer (header bytes, round trip through wav_load) and AudioSegmentWriter
// (segment sizes and names, final partial segment).

#include "audio_capture.h"
#include "wav_doc.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/str.h"

static int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static const double kPi = 3.14159265358979323846;

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static double max_double(double a, double b) { return a < b ? b : a; }

// n samples of a sine at `freq`; the caller frees the result.
static AudioFloats sine_amp(double freq, int rate, size_t n, double amp) {
    AudioFloats v = {NULL, 0, 0};
    v.items = (float *)calloc(n ? n : 1, sizeof(float));
    v.len = v.cap = n;
    for (size_t i = 0; i < n; ++i) v.items[i] = (float)(amp * sin(2.0 * kPi * freq * (double)i / rate));
    return v;
}
static AudioFloats sine(double freq, int rate, size_t n) { return sine_amp(freq, rate, n, 0.5); }

// Amplitude of the `freq` component (Goertzel-style single DFT bin) over
// v[from, to).
static double tone_amplitude(const AudioFloats *v, size_t from, size_t to, double freq, int rate) {
    double re = 0, im = 0;
    for (size_t i = from; i < to; ++i) {
        const double ph = 2.0 * kPi * freq * (double)i / rate;
        re += (double)v->items[i] * cos(ph);
        im += (double)v->items[i] * sin(ph);
    }
    return 2.0 * sqrt(re * re + im * im) / (double)(to - from);
}

static double rms(const AudioFloats *v, size_t from, size_t to) {
    double s = 0;
    for (size_t i = from; i < to; ++i) s += (double)v->items[i] * (double)v->items[i];
    return sqrt(s / (double)(to - from));
}

// Zero-crossing frequency estimate over v[from, to).
static double zero_cross_freq(const AudioFloats *v, size_t from, size_t to, int rate) {
    int crossings = 0;
    for (size_t i = from + 1; i < to; ++i)
        if ((v->items[i - 1] < 0) != (v->items[i] < 0)) ++crossings;
    return crossings / 2.0 / ((double)(to - from) / rate);
}

// The caller frees the result.
static AudioFloats resample_all(const AudioFloats *in, int from, int to, size_t block) {
    AudioResampler r;
    audio_resampler_init(&r, from, to);
    AudioFloats out = {NULL, 0, 0};
    for (size_t i = 0; i < in->len; i += block) audio_resampler_process(&r, in->items + i, min_size(block, in->len - i), &out);
    audio_resampler_flush(&r, &out);
    audio_resampler_free(&r);
    return out;
}

static void test_resampler(int in_rate) {
    const int out_rate = 16000;
    const size_t n = (size_t)in_rate * 2;  // 2 s
    // 1 kHz: correct length, frequency and gain.
    AudioFloats in = sine(1000.0, in_rate, n);
    AudioFloats out = resample_all(&in, in_rate, out_rate, 997);
    const size_t expect = (n * (size_t)out_rate + (size_t)in_rate / 2) / (size_t)in_rate;
    printf("resample %d->%d: %zu in, %zu out (expected %zu)\n", in_rate, out_rate, n, out.len, expect);
    CHECK(out.len == expect);
    const size_t a = 1000, b = out.len - 1000;  // skip edges
    const double f = zero_cross_freq(&out, a, b, out_rate);
    const double amp = tone_amplitude(&out, a, b, 1000.0, out_rate);
    printf("  1 kHz tone: zero-cross freq %.2f Hz, amplitude %.5f (in 0.5)\n", f, amp);
    CHECK(fabs(f - 1000.0) < 1.0);
    CHECK(fabs(amp - 0.5) < 0.5 * 0.002);
    // Phase/delay: output sample k must equal the input sine at time k/out.
    double max_err = 0;
    for (size_t k = a; k < b; ++k) {
        const double ideal = 0.5 * sin(2.0 * kPi * 1000.0 * (double)k / out_rate);
        max_err = max_double(max_err, fabs((double)out.items[k] - ideal));
    }
    printf("  max deviation from ideal 1 kHz at 16 kHz: %.2e\n", max_err);
    CHECK(max_err < 1e-3);

    // 3.4 kHz (top of the speech band): still passed.
    AudioFloats hi_in = sine(3400.0, in_rate, n);
    AudioFloats hi = resample_all(&hi_in, in_rate, out_rate, 4096);
    const double hi_amp = tone_amplitude(&hi, a, hi.len - 1000, 3400.0, out_rate);
    printf("  3.4 kHz amplitude %.5f\n", hi_amp);
    CHECK(fabs(hi_amp - 0.5) < 0.5 * 0.005);

    // 11 kHz is above the 8 kHz output Nyquist: it must be filtered, not
    // aliased down to 5 kHz.
    AudioFloats alias_in = sine(11000.0, in_rate, n);
    AudioFloats alias = resample_all(&alias_in, in_rate, out_rate, 4096);
    const double alias_rms = rms(&alias, a, alias.len - 1000);
    const double alias_db = 20.0 * log10(alias_rms / (0.5 / sqrt(2.0)) + 1e-30);
    printf("  11 kHz (out of band) residual: %.1f dB\n", alias_db);
    CHECK(alias_db < -70.0);

    // Just past the 8 kHz Nyquist (the transition band's far edge).
    AudioFloats edge_in = sine(8600.0, in_rate, n);
    AudioFloats edge = resample_all(&edge_in, in_rate, out_rate, 4096);
    const double edge_db = 20.0 * log10(rms(&edge, a, edge.len - 1000) / (0.5 / sqrt(2.0)) + 1e-30);
    printf("  8.6 kHz (just out of band) residual: %.1f dB\n", edge_db);
    CHECK(edge_db < -60.0);

    // Streaming in odd blocks gives the same samples as one big block.
    AudioFloats one = resample_all(&in, in_rate, out_rate, n);
    AudioFloats tiny = resample_all(&in, in_rate, out_rate, 7);
    CHECK(one.len == tiny.len);
    double diff = 0;
    for (size_t i = 0; i < min_size(one.len, tiny.len); ++i)
        diff = max_double(diff, (double)fabsf(one.items[i] - tiny.items[i]));
    CHECK(diff == 0.0);

    free(in.items);
    free(out.items);
    free(hi_in.items);
    free(hi.items);
    free(alias_in.items);
    free(alias.items);
    free(edge_in.items);
    free(edge.items);
    free(one.items);
    free(tiny.items);
}

static void test_upsample(void) {
    const size_t n = 8000 * 2;
    AudioFloats in = sine(440.0, 8000, n);
    AudioFloats out = resample_all(&in, 8000, 16000, 333);
    CHECK(out.len == n * 2);
    const double f = zero_cross_freq(&out, 1000, out.len - 1000, 16000);
    printf("resample 8000->16000: %zu out, %.2f Hz\n", out.len, f);
    CHECK(fabs(f - 440.0) < 1.0);
    free(in.items);
    free(out.items);
}

// The file's bytes (empty when unreadable); the caller frees the result.
static Str read_file(const char *path) {
    Str b = STR_INIT;
    if (!fs_read_file(path, &b)) str_clear(&b);
    return b;
}

static const unsigned char *bytes_of(const Str *s) { return (const unsigned char *)str_cstr(s); }

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8U | (uint32_t)p[2] << 16U | (uint32_t)p[3] << 24U;
}
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8U); }

static bool samples_equal(const WavData *doc, const int16_t *s, size_t n) {
    return doc->nsamples == n && (n == 0 || memcmp(doc->samples, s, n * sizeof(int16_t)) == 0);
}

static void test_wav(StrView dir) {
    const int16_t s[] = {0, 1, -1, 32767, -32768, 1234, -4321};
    const size_t s_len = sizeof s / sizeof s[0];
    Str path = path_join(dir, SV_LIT("w.wav"));
    Str err = STR_INIT;
    CHECK(wav_write_pcm16(str_cstr(&path), s, s_len, 16000, 1, &err));
    Str part = str_printf("%s.part", str_cstr(&path));
    CHECK(!fs_exists(str_cstr(&part)));
    str_free(&part);
    Str file = read_file(str_cstr(&path));
    const unsigned char *b = bytes_of(&file);
    CHECK(file.len == 44 + s_len * 2);
    if (file.len < 44) {
        str_free(&file);
        str_free(&err);
        str_free(&path);
        return;
    }
    CHECK(memcmp(b, "RIFF", 4) == 0);
    CHECK(le32(b + 4) == 36 + s_len * 2);
    CHECK(memcmp(b + 8, "WAVEfmt ", 8) == 0);
    CHECK(le32(b + 16) == 16);
    CHECK(le16(b + 20) == 1);      // PCM
    CHECK(le16(b + 22) == 1);      // mono
    CHECK(le32(b + 24) == 16000);  // rate
    CHECK(le32(b + 28) == 32000);  // byte rate
    CHECK(le16(b + 32) == 2);      // block align
    CHECK(le16(b + 34) == 16);     // bits
    CHECK(memcmp(b + 36, "data", 4) == 0);
    CHECK(le32(b + 40) == s_len * 2);
    WavData doc;
    wav_init(&doc);
    CHECK(wav_load(&doc, b, file.len));
    CHECK(doc.sample_rate == 16000 && doc.channels == 1);
    CHECK(samples_equal(&doc, s, s_len));
    wav_free(&doc);

    CHECK(audio_float_to_pcm16(1.5f) == 32767);
    CHECK(audio_float_to_pcm16(-1.5f) == -32767);
    CHECK(audio_float_to_pcm16(0.5f) == 16384);
    str_free(&file);
    str_free(&err);
    str_free(&path);
}

static void on_segment(void *ctx, const char *path) { strlist_push_cstr((StrList *)ctx, path); }

static void test_segments(StrView dir) {
    AudioSegmentOptions opt = AUDIO_SEGMENT_OPTIONS_INIT;
    Str seg_dir = path_join(dir, SV_LIT("segs"));  // does not exist yet
    opt.dir = str_cstr(&seg_dir);
    opt.prefix = "lua_abc";
    opt.chunk_seconds = 4;
    StrList got = STRLIST_INIT;
    AudioSegmentWriter w;
    audio_segment_writer_init(&w, &opt, 48000, on_segment, &got);
    AudioFloats in = sine(500.0, 48000, 48000 * 9 + 24000);  // 9.5 s
    Str err = STR_INIT;
    for (size_t i = 0; i < in.len; i += 4800) CHECK(audio_segment_writer_push(&w, in.items + i, min_size(4800, in.len - i), &err));
    CHECK(got.len == 2);  // two full 4 s segments while recording
    CHECK(audio_segment_writer_finish(&w, &err));
    CHECK(got.len == 3);  // + the 1.5 s tail
    const size_t expect[3] = {64000, 64000, 24000};
    for (size_t i = 0; i < got.len && i < 3; ++i) {
        char name[64];
        snprintf(name, sizeof name, "lua_abc_%03zu.wav", i);
        CHECK(sv_eq_cstr(path_basename(str_view(&got.items[i])), name));
        Str file = read_file(str_cstr(&got.items[i]));
        WavData doc;
        wav_init(&doc);
        CHECK(wav_load(&doc, bytes_of(&file), file.len));
        CHECK(doc.sample_rate == 16000 && doc.channels == 1);
        printf("segment %s: %zu samples\n", name, doc.nsamples);
        CHECK(doc.nsamples == expect[i]);
        wav_free(&doc);
        str_free(&file);
    }
    str_free(&err);
    free(in.items);
    audio_segment_writer_free(&w);
    strlist_free(&got);
    str_free(&seg_dir);
}

int main(void) {
    test_resampler(48000);
    test_resampler(44100);
    test_upsample();
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
    Str leaf = str_printf("mep-audio-capture-test-%d", rand());
    Str dir = path_join(str_view(&tmp), str_view(&leaf));
    fs_mkdir_p(str_cstr(&dir));
    test_wav(str_view(&dir));
    test_segments(str_view(&dir));
    fs_remove_all(str_cstr(&dir));
    str_free(&dir);
    str_free(&leaf);
    str_free(&tmp);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all audio capture tests passed\n");
    return 0;
}
