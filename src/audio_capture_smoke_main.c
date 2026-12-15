// mep-audio-capture-smoke: records from the default microphone through
// audio_record_segments (the path speech-to-text uses) and prints
// each segment's stats. Needs a microphone and, on macOS, microphone
// permission for the app the binary runs under (the terminal).
//
//   mep-audio-capture-smoke [seconds=2] [out_dir=<tmp>/mep-audio-capture-smoke]

#include "audio_capture.h"
#include "wav_doc.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/str.h"
#include "base/thread.h"

typedef struct {
    StrList segments;
    AtomicInt cancelled;
    double seconds;
} Smoke;

static void on_segment(void *ctx, const char *path) { strlist_push_cstr(&((Smoke *)ctx)->segments, path); }
static void on_warning(void *ctx, const char *message) {
    (void)ctx;
    fprintf(stderr, "warning: %s\n", message);
}
static bool is_cancelled(void *ctx) { return atomic_int_load(&((Smoke *)ctx)->cancelled) != 0; }

static void stopper(void *ctx) {
    Smoke *smoke = (Smoke *)ctx;
    const long long ms = (long long)(smoke->seconds * 1000.0);
    if (ms > 0) thread_sleep_ms(ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms);
    atomic_int_store(&smoke->cancelled, 1);
}

static int report(const StrList *segments) {
    for (size_t i = 0; i < segments->len; ++i) {
        const char *path = str_cstr(&segments->items[i]);
        Str bytes = STR_INIT;
        if (!fs_read_file(path, &bytes)) str_clear(&bytes);
        WavData doc;
        wav_init(&doc);
        if (!wav_load(&doc, (const unsigned char *)str_cstr(&bytes), bytes.len)) {
            fprintf(stderr, "%s: invalid WAV: %s\n", path, str_cstr(&doc.error));
            wav_free(&doc);
            str_free(&bytes);
            return 4;
        }
        int peak = 0;
        double sum = 0;
        for (size_t k = 0; k < doc.nsamples; ++k) {
            const int v = doc.samples[k];
            const int mag = abs(v);
            if (mag > peak) peak = mag;
            sum += (double)v * v;
        }
        const double rms = doc.nsamples == 0 ? 0.0 : sqrt(sum / (double)doc.nsamples) / 32768.0;
        const size_t frames = doc.nsamples / (size_t)(doc.channels > 1 ? doc.channels : 1);
        const int rate = doc.sample_rate > 1 ? doc.sample_rate : 1;
        printf("%s: %d Hz, %d ch, %zu frames (%.2f s), peak %.4f (%.1f dBFS), RMS %.4f (%.1f dBFS)\n", path,
               doc.sample_rate, doc.channels, frames, (double)frames / rate, peak / 32768.0,
               20.0 * log10(peak / 32768.0 + 1e-12), rms, 20.0 * log10(rms + 1e-12));
        wav_free(&doc);
        str_free(&bytes);
    }
    return 0;
}

int main(int argc, char **argv) {
    Smoke smoke = {STRLIST_INIT, {0}, argc > 1 ? atof(argv[1]) : 2.0};
    Str dir = STR_INIT;
    if (argc > 2) {
        str_set(&dir, sv_from_cstr(argv[2]));
    } else {
        Str tmp = STR_INIT;
        fs_temp_dir(&tmp);
        dir = path_join(str_view(&tmp), SV_LIT("mep-audio-capture-smoke"));
        str_free(&tmp);
    }

    AudioSegmentOptions opt = AUDIO_SEGMENT_OPTIONS_INIT;
    opt.dir = str_cstr(&dir);
    opt.prefix = "smoke";
    opt.chunk_seconds = smoke.seconds;  // one segment for the whole recording
    const AudioRecordEvents ev = {on_segment, on_warning, is_cancelled, &smoke};

    Thread stop_thread;
    thread_start(&stop_thread, stopper, &smoke);
    printf("recording %.1f s from the default input into %s ...\n", smoke.seconds, str_cstr(&dir));
    Str error = STR_INIT;
    const int rc = audio_record_segments(&opt, &ev, &error);
    atomic_int_store(&smoke.cancelled, 1);
    thread_join(&stop_thread);
    int result = 0;
    if (rc != 0) {
        fprintf(stderr, "capture failed: %s\n", str_cstr(&error));
        result = 2;
    } else if (smoke.segments.len == 0) {
        fprintf(stderr, "no segment was written\n");
        result = 3;
    } else {
        result = report(&smoke.segments);
    }
    str_free(&error);
    strlist_free(&smoke.segments);
    str_free(&dir);
    return result;
}
