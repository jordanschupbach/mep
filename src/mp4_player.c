#include "mp4_player.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aac_decoder.h"
#include "base/array.h"
#include "base/mem.h"
#include "h264_decoder.h"
#include "job.h"

// Queue caps. A muxed file's thread may overrun one (up to kHardCap times
// it) while the other queue runs dry -- see the header comment.
#define MAX_FRAMES 24
#define MAX_AUDIO_SEC 3.0
#define HARD_CAP 4
// A queue counts as starving below this: the clock is about to stop.
#define LOW_FRAMES 2
#define LOW_AUDIO_SEC 0.5
// How often a dropped transfer is restarted before the stream fails.
#define MAX_RETRIES 4
#define CURL_HTTP_ERROR 22

// --- The HTTP source -------------------------------------------------------------------

typedef struct HttpSource {
    Mp4Source base;
    Str url, user_agent;
    const AtomicInt *cancel;
    MepJob *job;
    uint64_t job_offset;
    Str buf;
    size_t have, used;
    uint64_t offset;
    int retries;
    Str error;
} HttpSource;

// The Mp4Source an op receives is the first member of an HttpSource; the
// cast goes through void * because Mp4Source alone is less aligned on
// 32-bit targets (wasm), which -Wcast-align would flag.
static HttpSource *http_of(Mp4Source *s) { return (HttpSource *)(void *)s; }
static const HttpSource *http_of_c(const Mp4Source *s) { return (const HttpSource *)(const void *)s; }

static bool http_skip(Mp4Source *s, uint64_t n);

static void http_drop_job(HttpSource *h) {
    job_free(h->job);
    h->job = NULL;
}

    // Refills buf from the transfer (starting one at offset_ if none
    // runs), waiting for curl as needed. False at the end, on cancel, or
    // once the transfer has failed kMaxRetries times running.
static bool http_fill(HttpSource *h) {
    str_clear(&h->buf);
    h->have = h->used = 0;
    for (;;) {
        if (h->cancel && atomic_int_load(h->cancel)) return false;
        if (!h->job) {
            char range[32];
            snprintf(range, sizeof range, "%llu-", (unsigned long long)h->offset);
            const char *argv[] = {"curl", "-s", "-L", "--fail", "--connect-timeout", "15", "--speed-limit", "1", "--speed-time",
                                  "30", "-A", str_cstr(&h->user_agent), "-r", range, str_cstr(&h->url)};
            JobSpawnOptions o;
            memset(&o, 0, sizeof o);
            o.raw_stdout = true;
            h->job = job_spawn(argv, sizeof argv / sizeof argv[0], "", &o);
            h->job_offset = h->offset;
            if (job_spawn_failed(h->job)) {
                http_drop_job(h);
                return false;
            }
        }
        StrList chunks = STRLIST_INIT;
        job_drain_raw(h->job, 1u << 20, SIZE_MAX, &chunks);
        for (size_t i = 0; i < chunks.len; i++) str_append(&h->buf, str_view(&chunks.items[i]));
        strlist_free(&chunks);
        if (h->buf.len) {
            h->have = h->buf.len;
            h->retries = 0;
            return true;
        }
        if (job_finished(h->job)) {
                // Drained and done: the end of the resource, or a dropped
                // transfer to pick up where it stopped.
            if (job_has_pending_raw(h->job)) continue;
            const int code = job_killed(h->job) ? -1 : job_exit_code(h->job);
            const bool progressed = h->offset > h->job_offset;
            http_drop_job(h);
            if (code == 0) return false;
                // curl's 22 is an HTTP error status (--fail). Before any
                // data it is a refusal, not a dropped transfer: googlevideo
                // answers 403 for a URL it won't serve (an expired one, or
                // one that wants a PO token past its first few hundred KB).
            if (code == CURL_HTTP_ERROR && !progressed) {
                str_clear(&h->error);
                str_appendf(&h->error, "YouTube refused the stream download at byte %llu (HTTP error)", (unsigned long long)h->offset);
                return false;
            }
            if (progressed) h->retries = 0;
            if (++h->retries > MAX_RETRIES) {
                str_clear(&h->error);
                str_appendf(&h->error, "the stream download kept failing (curl exit %d)", code);
                return false;
            }
            thread_sleep_ms((uint32_t)(200 * h->retries));
            continue;
        }
        thread_sleep_ms(3);
    }
}

static bool http_read(Mp4Source *s, uint8_t *dst, size_t n) {
    HttpSource *h = http_of(s);
    while (n > 0) {
        if (h->have > h->used) {
            const size_t take = n < h->have - h->used ? n : h->have - h->used;
            memcpy(dst, h->buf.ptr + h->used, take);
            h->used += take;
            h->offset += take;
            dst += take;
            n -= take;
            continue;
        }
        if (!http_fill(h)) return false;
    }
    return true;
}

static bool http_seek_to(Mp4Source *s, uint64_t offset) {
    HttpSource *h = http_of(s);
        // Close ahead: read up to it rather than reconnect.
    if (offset >= h->offset && offset - h->offset <= (256u << 10) && h->job) return http_skip(s, offset - h->offset);
    if (offset == h->offset && !h->job) return true;
    http_drop_job(h);
    str_clear(&h->buf);
    h->have = h->used = 0;
    h->offset = offset;
    return true;
}

static uint64_t http_offset(const Mp4Source *s) { return http_of_c(s)->offset; }

static bool http_skip(Mp4Source *s, uint64_t n) {
    HttpSource *h = http_of(s);
        // A long skip reconnects at the target instead of downloading the gap.
    if (n > (2u << 20)) return http_seek_to(s, h->offset + n);
    while (n > 0) {
        if (h->have > h->used) {
            const size_t take = (size_t)(n < h->have - h->used ? n : h->have - h->used);
            h->used += take;
            h->offset += take;
            n -= take;
            continue;
        }
        if (!http_fill(h)) return false;
    }
    return true;
}

static void http_last_error(const Mp4Source *s, Str *out) { str_set(out, str_view(&http_of_c(s)->error)); }

static void http_destroy(Mp4Source *s) {
    HttpSource *h = http_of(s);
    http_drop_job(h);
    str_free(&h->url);
    str_free(&h->user_agent);
    str_free(&h->buf);
    str_free(&h->error);
    free(h);
}

static const Mp4SourceOps kHttpOps = {http_read, http_seek_to, http_offset, http_skip, http_last_error, http_destroy};

Mp4Source *mp4_http_source_new(const char *url, const char *user_agent, const AtomicInt *cancel) {
    HttpSource *h = (HttpSource *)xcalloc(1, sizeof *h);
    h->base.ops = &kHttpOps;
    h->url = str_from_cstr(url ? url : "");
    h->user_agent = str_from_cstr(user_agent ? user_agent : "");
    h->cancel = cancel;
    return &h->base;
}

// --- The player ----------------------------------------------------------------------------

typedef struct Frame {
    double pts;
    int width, height;
    uint8_t *rgba;
} Frame;

typedef struct Frames {
    Frame *items;
    size_t head, len, cap;  // live entries are items[head..len)
} Frames;

typedef struct Samples {
    int16_t *items;
    size_t head, len, cap;  // live entries are items[head..len)
} Samples;

typedef struct RunArgs {
    Mp4Player *player;
    Str url, user_agent;
    bool want_video, want_audio;
    double start_sec;
} RunArgs;

typedef struct Threads {
    Thread *items;
    size_t len, cap;
} Threads;

struct Mp4Player {
    Threads threads;
    AtomicInt stop;
    Mutex mu;
    Cond room;
    Frames frames;
    Samples audio;
    AtomicInt audio_rate, audio_channels;
    bool has_video, has_audio;
    bool video_eof, audio_eof;
    Str error;
    Mp4SourceFactory factory;
    void *factory_ctx;
};

static size_t frames_count(const Frames *f) { return f->len - f->head; }
static size_t samples_count(const Samples *s) { return s->len - s->head; }

static void frames_clear(Frames *f) {
    for (size_t i = f->head; i < f->len; i++) free(f->items[i].rgba);
    f->head = f->len = 0;
}

Mp4Player *mp4_player_new(void) {
    Mp4Player *p = (Mp4Player *)xcalloc(1, sizeof *p);
    mutex_init(&p->mu);
    cond_init(&p->room);
    return p;
}

void mp4_player_stop(Mp4Player *p) {
    atomic_int_store(&p->stop, 1);
    mutex_lock(&p->mu);
    cond_broadcast(&p->room);
    mutex_unlock(&p->mu);
    for (size_t i = 0; i < p->threads.len; i++) thread_join(&p->threads.items[i]);
    p->threads.len = 0;
    atomic_int_store(&p->stop, 0);
    mutex_lock(&p->mu);
    frames_clear(&p->frames);
    p->audio.head = p->audio.len = 0;
    p->has_video = p->has_audio = false;
    p->video_eof = p->audio_eof = false;
    str_clear(&p->error);
    atomic_int_store(&p->audio_rate, 0);
    atomic_int_store(&p->audio_channels, 0);
    mutex_unlock(&p->mu);
}

void mp4_player_free(Mp4Player *p) {
    if (!p) return;
    mp4_player_stop(p);
    array_free(&p->threads);
    free(p->frames.items);
    free(p->audio.items);
    str_free(&p->error);
    cond_destroy(&p->room);
    mutex_destroy(&p->mu);
    free(p);
}

static void fail(Mp4Player *p, StrView error) {
    mutex_lock(&p->mu);
    if (p->error.len == 0) str_set(&p->error, error);
    mutex_unlock(&p->mu);
}

bool mp4_player_failed(Mp4Player *p, Str *error) {
    mutex_lock(&p->mu);
    const bool failed = p->error.len != 0;
    if (failed && error) str_set(error, str_view(&p->error));
    mutex_unlock(&p->mu);
    return failed;
}

int mp4_player_audio_rate(Mp4Player *p) { return (int)atomic_int_load(&p->audio_rate); }
int mp4_player_audio_channels(Mp4Player *p) { return (int)atomic_int_load(&p->audio_channels); }

// Whether the queue a sample of this kind goes to has room (mu held).
static bool has_room(Mp4Player *p, bool video, bool feeds_other) {
    if (atomic_int_load(&p->stop)) return true;
    const int rate = (int)atomic_int_load(&p->audio_rate), channels = (int)atomic_int_load(&p->audio_channels);
    const double audio_sec = rate > 0 && channels > 0 ? (double)samples_count(&p->audio) / channels / rate : 0.0;
    const bool other_starving = feeds_other && (video ? audio_sec < LOW_AUDIO_SEC : frames_count(&p->frames) < LOW_FRAMES);
    if (video) return frames_count(&p->frames) < MAX_FRAMES || (other_starving && frames_count(&p->frames) < MAX_FRAMES * HARD_CAP);
    return audio_sec < MAX_AUDIO_SEC || (other_starving && audio_sec < MAX_AUDIO_SEC * HARD_CAP);
}

// Waits until the queue a sample of this kind goes to has room, then
// returns with mu held; false (mu released) when stopping.
static bool wait_for_room(Mp4Player *p, bool video, bool feeds_other) {
    mutex_lock(&p->mu);
    while (!has_room(p, video, feeds_other)) cond_wait(&p->room, &p->mu);
    if (atomic_int_load(&p->stop)) {
        mutex_unlock(&p->mu);
        return false;
    }
    return true;
}

static void push_frame(Mp4Player *p, Frame f) {  // mu held
    Frames *q = &p->frames;
    if (q->head && q->len == q->cap) {
        memmove(q->items, q->items + q->head, (q->len - q->head) * sizeof *q->items);
        q->len -= q->head;
        q->head = 0;
    }
    q->items = (Frame *)array_grow_(q->items, &q->cap, q->len + 1, sizeof *q->items);
    q->items[q->len++] = f;
}

static void push_audio(Mp4Player *p, const int16_t *pcm, size_t n) {  // mu held
    Samples *q = &p->audio;
    if (q->head && q->len + n > q->cap) {
        memmove(q->items, q->items + q->head, (q->len - q->head) * sizeof *q->items);
        q->len -= q->head;
        q->head = 0;
    }
    q->items = (int16_t *)array_grow_(q->items, &q->cap, q->len + n, sizeof *q->items);
    memcpy(q->items + q->len, pcm, n * sizeof *pcm);
    q->len += n;
}

static void finish(Mp4Player *p, bool want_video, bool want_audio) {
    mutex_lock(&p->mu);
    if (want_video) p->video_eof = true;
    if (want_audio) p->audio_eof = true;
    mutex_unlock(&p->mu);
}

    // The source's own reason (a refused download) beats the demuxer's
    // view of the same failure ("no moov box", a truncated sample).
static void fail_why(Mp4Player *p, Mp4Source *src, StrView demux_error) {
    Str reason = STR_INIT;
    if (src) mp4_source_last_error(src, &reason);
    fail(p, reason.len ? str_view(&reason) : demux_error);
    str_free(&reason);
}

static bool emit_pictures(Mp4Player *p, H264Decoder *video, H264Picture *picture, double start_sec, double frame_slop,
                          bool feeds_both) {
    while (h264_decoder_get_picture(video, picture)) {
        const double pts = (double)picture->tag / 1e6;
        if (pts + frame_slop < start_sec) continue;
        Frame f;
        f.pts = pts;
        f.width = picture->width;
        f.height = picture->height;
        f.rgba = (uint8_t *)xmalloc(xmul((size_t)picture->width * (size_t)picture->height, 4u) + 1);
        h264_to_rgba(picture, f.rgba);
        if (!wait_for_room(p, true, feeds_both)) {
            free(f.rgba);
            return false;
        }
        push_frame(p, f);
        mutex_unlock(&p->mu);
    }
    return true;
}

static void run(void *arg) {
    RunArgs *a = (RunArgs *)arg;
    Mp4Player *p = a->player;
    const Mp4PlayerSource source = {str_cstr(&a->url), str_cstr(&a->user_agent)};
    Mp4Source *src = p->factory ? p->factory(p->factory_ctx, &source, &p->stop)
                                : mp4_http_source_new(source.url, source.user_agent, &p->stop);
    Mp4Reader *reader = mp4_reader_new();
    Str error = STR_INIT;
    H264Decoder *video = NULL;
    AacDecoder *audio = NULL;
    H264Picture picture = H264_PICTURE_INIT;
    Mp4Packet packet;
    mp4_packet_init(&packet);
    int16_t pcm[AAC_MAX_FRAME_SAMPLES];
    if (!src || !mp4_reader_open(reader, src, &error)) {
        if (!atomic_int_load(&p->stop)) fail_why(p, src, error.len ? str_view(&error) : SV_LIT("the stream could not be downloaded"));
        goto done;
    }
    {
        const Mp4Movie *movie = mp4_reader_movie(reader);
        const int video_track = a->want_video ? mp4_movie_video_track(movie) : -1;
        const int audio_track = a->want_audio ? mp4_movie_audio_track(movie) : -1;
        if (a->want_video && video_track < 0) fail(p, SV_LIT("the stream has no H.264 video"));
        if (a->want_audio && audio_track < 0) fail(p, SV_LIT("the stream has no AAC audio"));
        bool video_ok = false, audio_ok = false;
        Str msg = STR_INIT;
        if (video_track >= 0) {
            const Mp4Track *t = &movie->tracks[video_track];
            video = h264_decoder_new();
            video_ok = h264_decoder_configure(video, t->config, t->config_len, &error);
            if (!video_ok) {
                str_set(&msg, SV_LIT("video: "));
                str_append(&msg, str_view(&error));
                fail(p, str_view(&msg));
            }
        }
        if (audio_track >= 0) {
            const Mp4Track *t = &movie->tracks[audio_track];
            audio = aac_decoder_new();
            audio_ok = aac_decoder_configure(audio, t->config, t->config_len, &error);
            if (audio_ok) {
                atomic_int_store(&p->audio_rate, aac_decoder_sample_rate(audio));
                atomic_int_store(&p->audio_channels, aac_decoder_channels(audio));
            } else {
                str_set(&msg, SV_LIT("audio: "));
                str_append(&msg, str_view(&error));
                fail(p, str_view(&msg));
            }
        }
        str_free(&msg);
        if (a->start_sec > 0.0 && !mp4_reader_seek(reader, a->start_sec, &error)) {
            if (!atomic_int_load(&p->stop)) fail_why(p, src, str_view(&error));
            goto done;
        }
        const bool feeds_both = video_ok && audio_ok;
    // A frame belongs to the start position once it would still be on
    // screen there; samples before it are cut off exactly.
        const double frame_slop = 0.5 / 30.0;
        while (!atomic_int_load(&p->stop)) {
            str_clear(&error);
            if (!mp4_reader_next(reader, &packet, &error)) {
                if (!atomic_int_load(&p->stop)) {
                    Str why = STR_INIT;
                    if (error.len == 0) mp4_source_last_error(src, &why);
                    if (error.len || why.len) fail_why(p, src, str_view(&error));
                    str_free(&why);
                }
                break;
            }
            if (packet.track == video_track && video_ok) {
                const int64_t tag = (int64_t)llround(packet.pts_sec * 1e6);
                h264_decoder_decode(video, packet.data, packet.len, tag, &error);  // a bad unit is skipped
                if (!emit_pictures(p, video, &picture, a->start_sec, frame_slop, feeds_both)) break;
            } else if (packet.track == audio_track && audio_ok) {
                if (!aac_decoder_decode(audio, packet.data, packet.len, pcm, &error)) continue;
                const int channels = aac_decoder_channels(audio), rate = aac_decoder_sample_rate(audio);
                if (channels <= 0 || rate <= 0) continue;
                const size_t n = 1024 * (size_t)channels;
                size_t skip = 0;
                if (packet.pts_sec < a->start_sec) {
                    const double cut = (a->start_sec - packet.pts_sec) * rate;
                    const size_t want = (size_t)cut * (size_t)channels;
                    skip = want < n ? want : n;
                }
                if (skip >= n) continue;
                if (!wait_for_room(p, false, feeds_both)) break;
                push_audio(p, pcm + skip, n - skip);
                mutex_unlock(&p->mu);
            }
        }
        if (video_ok && !atomic_int_load(&p->stop)) {
            h264_decoder_flush(video);
            emit_pictures(p, video, &picture, a->start_sec, frame_slop, feeds_both);
        }
    }
done:
    finish(p, a->want_video, a->want_audio);
    h264_picture_free(&picture);
    mp4_packet_free(&packet);
    h264_decoder_free(video);
    aac_decoder_free(audio);
    mp4_reader_free(reader);
    mp4_source_free(src);
    str_free(&error);
    str_free(&a->url);
    str_free(&a->user_agent);
    free(a);
}

static void spawn(Mp4Player *p, const Mp4PlayerSource *source, bool want_video, bool want_audio, double start_sec) {
    RunArgs *a = (RunArgs *)xcalloc(1, sizeof *a);
    a->player = p;
    a->url = str_from_cstr(source->url);
    a->user_agent = str_from_cstr(source->user_agent ? source->user_agent : "");
    a->want_video = want_video;
    a->want_audio = want_audio;
    a->start_sec = start_sec;
    Thread t;
    if (thread_start(&t, run, a)) {
        array_push(&p->threads, t);
    } else {
        finish(p, want_video, want_audio);
        str_free(&a->url);
        str_free(&a->user_agent);
        free(a);
    }
}

void mp4_player_start(Mp4Player *p, const Mp4PlayerSource *video, const Mp4PlayerSource *audio, double start_sec,
                      Mp4SourceFactory factory, void *factory_ctx) {
    mp4_player_stop(p);
    p->factory = factory;
    p->factory_ctx = factory_ctx;
    const bool has_video = video && video->url && video->url[0];
    const bool has_audio = audio && audio->url && audio->url[0];
    mutex_lock(&p->mu);
    p->has_video = has_video;
    p->has_audio = has_audio;
    p->video_eof = !has_video;
    p->audio_eof = !has_audio;
    mutex_unlock(&p->mu);
    if (start_sec < 0.0) start_sec = 0.0;
    if (has_video && has_audio && strcmp(video->url, audio->url) == 0) {
        spawn(p, video, true, true, start_sec);
        return;
    }
    if (has_video) spawn(p, video, true, false, start_sec);
    if (has_audio) spawn(p, audio, false, true, start_sec);
}

bool mp4_player_peek_frame(Mp4Player *p, double *pts) {
    mutex_lock(&p->mu);
    const bool any = frames_count(&p->frames) > 0;
    if (any && pts) *pts = p->frames.items[p->frames.head].pts;
    mutex_unlock(&p->mu);
    return any;
}

bool mp4_player_pop_frame(Mp4Player *p, uint8_t **rgba, int *width, int *height, double *pts) {
    mutex_lock(&p->mu);
    if (frames_count(&p->frames) == 0) {
        mutex_unlock(&p->mu);
        return false;
    }
    const Frame f = p->frames.items[p->frames.head++];
    if (p->frames.head == p->frames.len) p->frames.head = p->frames.len = 0;
    cond_broadcast(&p->room);
    mutex_unlock(&p->mu);
    if (rgba) *rgba = f.rgba;
    else free(f.rgba);
    if (width) *width = f.width;
    if (height) *height = f.height;
    if (pts) *pts = f.pts;
    return true;
}

size_t mp4_player_queued_frames(Mp4Player *p) {
    mutex_lock(&p->mu);
    const size_t n = frames_count(&p->frames);
    mutex_unlock(&p->mu);
    return n;
}

static size_t channels_or_one(Mp4Player *p) {
    const int c = (int)atomic_int_load(&p->audio_channels);
    return (size_t)(c > 1 ? c : 1);
}

size_t mp4_player_take_audio(Mp4Player *p, int16_t *out, size_t max_frames) {
    mutex_lock(&p->mu);
    const size_t channels = channels_or_one(p);
    const size_t have = samples_count(&p->audio) / channels;
    const size_t frames = max_frames < have ? max_frames : have;
    const size_t n = frames * channels;
    if (n) memcpy(out, p->audio.items + p->audio.head, n * sizeof *out);
    p->audio.head += n;
    if (p->audio.head == p->audio.len) p->audio.head = p->audio.len = 0;
    if (frames > 0) cond_broadcast(&p->room);
    mutex_unlock(&p->mu);
    return frames;
}

size_t mp4_player_queued_audio_frames(Mp4Player *p) {
    mutex_lock(&p->mu);
    const size_t n = samples_count(&p->audio) / channels_or_one(p);
    mutex_unlock(&p->mu);
    return n;
}

bool mp4_player_video_done(Mp4Player *p) {
    mutex_lock(&p->mu);
    const bool done = p->video_eof && frames_count(&p->frames) == 0;
    mutex_unlock(&p->mu);
    return done;
}

bool mp4_player_audio_done(Mp4Player *p) {
    mutex_lock(&p->mu);
    const bool done = p->audio_eof && samples_count(&p->audio) < channels_or_one(p);
    mutex_unlock(&p->mu);
    return done;
}
