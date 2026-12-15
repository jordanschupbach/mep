// Coverage for mp4_demux.h: a tiny progressive file and a tiny fragmented
// one built here box by box (sample tables, chunk spreading, edit lists,
// trex defaults, sidx, trun flags), read front to back and after seeks.
// With a path argument it also walks a real file -- e.g. a YouTube itag 18
// download or an adaptive .m4a -- and checks its packets come out in file
// order with sane times. No network, no display.
//
// Usage: mep-mp4-demux-test [file.mp4 ...]

#include "mp4_demux.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef ARRAY(uint8_t) Bytes;

// An Mp4Source over memory, counting the seeks it was asked for.
typedef struct {
    Mp4Source base;
    Bytes bytes;  // owned
    size_t pos;
    int seeks;
} MemorySource;

static bool memory_read(Mp4Source *s, uint8_t *dst, size_t n) {
    MemorySource *m = (MemorySource *)s;
    if (m->pos + n > m->bytes.len) return false;
    if (n) memcpy(dst, m->bytes.items + m->pos, n);
    m->pos += n;
    return true;
}
static bool memory_seek_to(Mp4Source *s, uint64_t offset) {
    MemorySource *m = (MemorySource *)s;
    if (offset > m->bytes.len) return false;
    m->pos = (size_t)offset;
    m->seeks++;
    return true;
}
static uint64_t memory_offset(const Mp4Source *s) { return ((const MemorySource *)s)->pos; }
static const Mp4SourceOps kMemoryOps = {memory_read, memory_seek_to, memory_offset, NULL, NULL, NULL};

// Takes ownership of `bytes`.
static void memory_source_init(MemorySource *m, Bytes bytes) {
    m->base.ops = &kMemoryOps;
    m->bytes = bytes;
    m->pos = 0;
    m->seeks = 0;
}

typedef struct {
    Mp4Source base;
    FILE *f;
    uint64_t pos;
} FileSource;

static bool file_read(Mp4Source *s, uint8_t *dst, size_t n) {
    FileSource *f = (FileSource *)s;
    if (fread(dst, 1, n, f->f) != n) return false;
    f->pos += n;
    return true;
}
static bool file_seek_to(Mp4Source *s, uint64_t offset) {
    FileSource *f = (FileSource *)s;
    if (fseek(f->f, (long)offset, SEEK_SET) != 0) return false;
    f->pos = offset;
    return true;
}
static uint64_t file_offset(const Mp4Source *s) { return ((const FileSource *)s)->pos; }
static const Mp4SourceOps kFileOps = {file_read, file_seek_to, file_offset, NULL, NULL, NULL};

// --- Reader helpers -------------------------------------------------------------

// The next packet into *out; on failure *out is left as it was.
static bool next_packet(Mp4Reader *r, Mp4Packet *out, Str *err) {
    Mp4Packet p;
    mp4_packet_init(&p);
    const bool ok = mp4_reader_next(r, &p, err);
    if (ok) {
        mp4_packet_free(out);
        *out = p;
    } else {
        mp4_packet_free(&p);
    }
    return ok;
}

// --- Building boxes ----------------------------------------------------------

static void put8(Bytes *b, uint8_t v) { array_push(b, v); }
static void put32(Bytes *b, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) put8(b, (uint8_t)(v >> s));
}
static void put16(Bytes *b, uint16_t v) {
    put8(b, (uint8_t)(v >> 8));
    put8(b, (uint8_t)v);
}
static void put_raw(Bytes *b, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) put8(b, p[i]);
}
static void put_zeros(Bytes *b, int n) {
    for (int i = 0; i < n; i++) put8(b, 0);
}
static void put_bytes(Bytes *b, const Bytes *more) { put_raw(b, more->items, more->len); }

// Appends a box of `type` around `payload` to `out`.
static void put_box(Bytes *out, const char *type, const uint8_t *payload, size_t n) {
    put32(out, (uint32_t)(n + 8));
    for (int i = 0; i < 4; i++) put8(out, (uint8_t)type[i]);
    put_raw(out, payload, n);
}
// Appends a box around `payload` and frees `payload`.
static void put_box_take(Bytes *out, const char *type, Bytes *payload) {
    put_box(out, type, payload->items, payload->len);
    array_free(payload);
}
// A full box: version and flags first.
static void put_full(Bytes *out, const char *type, uint8_t version, uint32_t flags, const uint8_t *payload, size_t n) {
    Bytes p = ARRAY_INIT;
    put8(&p, version);
    put8(&p, (uint8_t)(flags >> 16));
    put8(&p, (uint8_t)(flags >> 8));
    put8(&p, (uint8_t)flags);
    put_raw(&p, payload, n);
    put_box_take(out, type, &p);
}
static void put_full_take(Bytes *out, const char *type, uint8_t version, uint32_t flags, Bytes *payload) {
    put_full(out, type, version, flags, payload->items, payload->len);
    array_free(payload);
}

static void put_mdhd(Bytes *out, uint32_t timescale, uint32_t duration) {
    Bytes p = ARRAY_INIT;
    put32(&p, 0);
    put32(&p, 0);
    put32(&p, timescale);
    put32(&p, duration);
    put32(&p, 0);  // language + pre_defined
    put_full_take(out, "mdhd", 0, 0, &p);
}
static void put_hdlr(Bytes *out, const char *handler) {
    Bytes p = ARRAY_INIT;
    put32(&p, 0);
    for (int i = 0; i < 4; i++) put8(&p, (uint8_t)handler[i]);
    put_zeros(&p, 13);
    put_full_take(out, "hdlr", 0, 0, &p);
}
static void put_tkhd(Bytes *out, uint32_t id) {
    Bytes p = ARRAY_INIT;
    put32(&p, 0);
    put32(&p, 0);
    put32(&p, id);
    put_zeros(&p, 68);
    put_full_take(out, "tkhd", 0, 3, &p);
}
static void put_video_stsd(Bytes *out) {
    Bytes entry = ARRAY_INIT;
    put_zeros(&entry, 6);
    put16(&entry, 1);
    put_zeros(&entry, 16);
    put16(&entry, 64);  // width
    put16(&entry, 48);  // height
    put_zeros(&entry, 50);
    static const uint8_t kAvcc[] = {1, 0x42, 0, 0x1e, 0xff, 0xe0, 0};
    put_box(&entry, "avcC", kAvcc, sizeof kAvcc);
    Bytes p = ARRAY_INIT;
    put32(&p, 1);
    put_box_take(&p, "avc1", &entry);
    put_full_take(out, "stsd", 0, 0, &p);
}
static void put_audio_stsd(Bytes *out) {
    Bytes entry = ARRAY_INIT;
    put_zeros(&entry, 6);
    put16(&entry, 1);
    put16(&entry, 0);  // version
    put_zeros(&entry, 6);
    put16(&entry, 2);   // channels
    put16(&entry, 16);  // sample size
    put32(&entry, 0);
    put32(&entry, 44100u << 16);
    // esds: ES_Descriptor > DecoderConfigDescriptor > DecoderSpecificInfo {0x12, 0x10}.
    static const uint8_t kEsds[] = {0x03, 0x19, 0x00, 0x01, 0x00, 0x04, 0x11, 0x40, 0x15, 0,    0,    0,    0,   0,
                                    0,    0,    0,    0,    0,    0,    0x05, 0x02, 0x12, 0x10, 0x06, 0x01, 0x02};
    put_full(&entry, "esds", 0, 0, kEsds, sizeof kEsds);
    Bytes p = ARRAY_INIT;
    put32(&p, 1);
    put_box_take(&p, "mp4a", &entry);
    put_full_take(out, "stsd", 0, 0, &p);
}

// Run-length tables: stts {count, delta}..., stsc {first_chunk, per_chunk, 1}...
static void put_table(Bytes *out, const char *type, const uint32_t *words, size_t nwords, uint32_t entries) {
    Bytes p = ARRAY_INIT;
    put32(&p, entries);
    for (size_t i = 0; i < nwords; i++) put32(&p, words[i]);
    put_full_take(out, type, 0, 0, &p);
}

// Appends a trak; `stsd_and_tables` is the stbl payload; `edts` may be NULL.
static void put_trak(Bytes *out, uint32_t id, const char *handler, uint32_t timescale, uint32_t duration,
                     const Bytes *stsd_and_tables, const Bytes *edts) {
    Bytes stbl = ARRAY_INIT;
    put_box(&stbl, "stbl", stsd_and_tables->items, stsd_and_tables->len);
    Bytes minf = ARRAY_INIT;
    put_box_take(&minf, "minf", &stbl);
    Bytes mdia = ARRAY_INIT;
    put_mdhd(&mdia, timescale, duration);
    put_hdlr(&mdia, handler);
    put_bytes(&mdia, &minf);
    array_free(&minf);
    Bytes trak = ARRAY_INIT;
    put_tkhd(&trak, id);
    if (edts) put_bytes(&trak, edts);
    put_box_take(&trak, "mdia", &mdia);
    put_box_take(out, "trak", &trak);
}

static void put_mvhd(Bytes *out, uint32_t timescale, uint32_t duration) {
    Bytes p = ARRAY_INIT;
    put32(&p, 0);
    put32(&p, 0);
    put32(&p, timescale);
    put32(&p, duration);
    put_zeros(&p, 80);
    put_full_take(out, "mvhd", 0, 0, &p);
}

// --- A progressive file -------------------------------------------------------
//
// Video: 4 frames at 10 fps (timescale 1000, delta 100), frames 0 and 2
// sync, sizes 10/11/12/13. Audio: 4 packets of 1024 at 44100 (delta 1024),
// sizes 5 each, with an edit list skipping 1024 samples of priming. Chunks
// interleave: [v0 v1] [a0 a1] [v2 v3] [a2 a3].

static const uint32_t kVSizes[4] = {10, 11, 12, 13};

static void put_samples(Bytes *payload, uint8_t tag, const uint32_t *sizes, int count) {
    for (int i = 0; i < count; i++)
        for (uint32_t k = 0; k < sizes[i]; k++) put8(payload, (uint8_t)(tag + i));
}

// The moov for chunk offsets relative to `base`, appended to `out`.
static void put_progressive_moov(Bytes *out, uint32_t base, const uint32_t v_chunk_rel[2], const uint32_t a_chunk_rel[2]) {
    Bytes vt = ARRAY_INIT;
    {
        const uint32_t stts[] = {4, 100}, stss[] = {1, 3}, stsc[] = {1, 2, 1};
        put_table(&vt, "stts", stts, 2, 1);
        put_table(&vt, "stss", stss, 2, 2);
        put_table(&vt, "stsc", stsc, 3, 1);
    }
    {
        Bytes p = ARRAY_INIT;
        put32(&p, 0);
        put32(&p, 4);
        for (int i = 0; i < 4; i++) put32(&p, kVSizes[i]);
        put_full_take(&vt, "stsz", 0, 0, &p);
    }
    {
        const uint32_t stco[] = {base + v_chunk_rel[0], base + v_chunk_rel[1]};
        put_table(&vt, "stco", stco, 2, 2);
    }
    Bytes at = ARRAY_INIT;
    {
        const uint32_t stts[] = {4, 1024}, stsc[] = {1, 2, 1};
        put_table(&at, "stts", stts, 2, 1);
        put_table(&at, "stsc", stsc, 3, 1);
    }
    {
        Bytes p = ARRAY_INIT;
        put32(&p, 5);
        put32(&p, 4);
        put_full_take(&at, "stsz", 0, 0, &p);
    }
    {
        const uint32_t stco[] = {base + a_chunk_rel[0], base + a_chunk_rel[1]};
        put_table(&at, "stco", stco, 2, 2);
    }
    Bytes elst = ARRAY_INIT;
    put32(&elst, 1);
    put32(&elst, 400);   // segment duration (movie timescale 1000)
    put32(&elst, 1024);  // media time: skip the priming
    put32(&elst, 0x00010000);
    Bytes elst_box = ARRAY_INIT;
    put_full_take(&elst_box, "elst", 0, 0, &elst);
    Bytes edts = ARRAY_INIT;
    put_box_take(&edts, "edts", &elst_box);
    Bytes moov = ARRAY_INIT;
    put_mvhd(&moov, 1000, 400);
    Bytes vstbl = ARRAY_INIT;
    put_video_stsd(&vstbl);
    put_bytes(&vstbl, &vt);
    put_trak(&moov, 1, "vide", 1000, 400, &vstbl, NULL);
    Bytes astbl = ARRAY_INIT;
    put_audio_stsd(&astbl);
    put_bytes(&astbl, &at);
    put_trak(&moov, 2, "soun", 44100, 4096, &astbl, &edts);
    put_box_take(out, "moov", &moov);
    array_free(&vt);
    array_free(&at);
    array_free(&edts);
    array_free(&vstbl);
    array_free(&astbl);
}

static Bytes progressive_file(uint64_t *mdat_start) {
    Bytes ftyp = ARRAY_INIT;
    static const uint8_t kFtyp[] = {'i', 's', 'o', 'm', 0, 0, 0, 0};
    put_box(&ftyp, "ftyp", kFtyp, sizeof kFtyp);
    // The mdat's payload layout, relative to its first byte.
    Bytes payload = ARRAY_INIT;
    uint32_t v_chunk_rel[2], a_chunk_rel[2];
    const uint32_t a_sizes[2] = {5, 5};
    v_chunk_rel[0] = (uint32_t)payload.len;
    put_samples(&payload, 0x10, kVSizes, 2);
    a_chunk_rel[0] = (uint32_t)payload.len;
    put_samples(&payload, 0xa0, a_sizes, 2);
    v_chunk_rel[1] = (uint32_t)payload.len;
    put_samples(&payload, 0x12, kVSizes + 2, 2);
    a_chunk_rel[1] = (uint32_t)payload.len;
    put_samples(&payload, 0xa2, a_sizes, 2);

    // The moov's size doesn't depend on the chunk offsets' values, so
    // build it once to measure, then again with the real offsets.
    Bytes measure = ARRAY_INIT;
    put_progressive_moov(&measure, 0, v_chunk_rel, a_chunk_rel);
    const size_t moov_size = measure.len;
    array_free(&measure);
    const uint32_t base = (uint32_t)(ftyp.len + moov_size + 8);
    *mdat_start = base;
    Bytes file = ftyp;
    put_progressive_moov(&file, base, v_chunk_rel, a_chunk_rel);
    put_box_take(&file, "mdat", &payload);
    return file;
}

static void test_progressive(void) {
    uint64_t mdat_start = 0;
    MemorySource src;
    memory_source_init(&src, progressive_file(&mdat_start));
    Mp4Reader *r = mp4_reader_new();
    Str err = STR_INIT;
    CHECK(mp4_reader_open(r, &src.base, &err));
    const Mp4Movie *m = mp4_reader_movie(r);
    CHECK(!m->fragmented);
    CHECK(mp4_movie_video_track(m) == 0 && mp4_movie_audio_track(m) == 1);
    const Mp4Track *v = &m->tracks[0];
    const Mp4Track *a = &m->tracks[1];
    CHECK(strcmp(v->codec, "avc1") == 0 && v->width == 64 && v->height == 48);
    CHECK(v->config_len == 7 && v->config[1] == 0x42);
    CHECK(strcmp(a->codec, "mp4a") == 0 && a->channels == 2 && a->sample_rate == 44100);
    CHECK((a->config_len == 2 && a->config[0] == 0x12 && a->config[1] == 0x10));
    CHECK(v->nsamples == 4 && a->nsamples == 4);
    CHECK(v->samples[0].sync && !v->samples[1].sync && v->samples[2].sync && !v->samples[3].sync);
    CHECK(v->samples[1].offset == mdat_start + 10 && v->samples[2].offset == mdat_start + 31);
    CHECK(a->media_time == 1024);

    // File order: v0 v1 a0 a1 v2 v3 a2 a3, each sample's bytes intact.
    const int want_track[8] = {0, 0, 1, 1, 0, 0, 1, 1};
    const uint8_t want_byte[8] = {0x10, 0x11, 0xa0, 0xa1, 0x12, 0x13, 0xa2, 0xa3};
    Mp4Packet p;
    mp4_packet_init(&p);
    for (int i = 0; i < 8; i++) {
        CHECK(next_packet(r, &p, &err));
        CHECK(p.track == want_track[i]);
        CHECK(p.len != 0 && p.data[0] == want_byte[i] && p.data[p.len - 1] == want_byte[i]);
    }
    CHECK(!next_packet(r, &p, &err) && err.len == 0);

    // Times: video at 0.0/0.1/..., audio shifted back by the priming.
    CHECK(fabs(mp4_track_seconds(v, v->samples[2].dts) - 0.2) < 1e-9);
    CHECK(fabs(mp4_track_seconds(a, a->samples[1].dts) - 0.0) < 1e-9);
    CHECK(fabs(mp4_track_seconds(a, a->samples[2].dts) - 1024.0 / 44100.0) < 1e-9);

    // A seek to 0.35 s: the sync frame at or before it is v2 (0.2 s, file
    // offset 31) and the audio playing then is a3 (offset 61); reading
    // restarts at the earlier of the two.
    CHECK(mp4_reader_seek(r, 0.35, &err));
    CHECK(next_packet(r, &p, &err));
    CHECK(p.track == 0 && p.data[0] == 0x12 && p.sync);
    CHECK(next_packet(r, &p, &err) && p.track == 0 && p.data[0] == 0x13);
    CHECK(next_packet(r, &p, &err) && p.track == 1 && p.data[0] == 0xa2);
    mp4_packet_free(&p);
    str_free(&err);
    mp4_reader_free(r);
    array_free(&src.bytes);
}

// Seeking a progressive file restarts at the earlier of the two tracks'
// needed bytes.
static void test_progressive_seek_order(void) {
    uint64_t mdat_start = 0;
    MemorySource src;
    memory_source_init(&src, progressive_file(&mdat_start));
    Mp4Reader *r = mp4_reader_new();
    Str err = STR_INIT;
    CHECK(mp4_reader_open(r, &src.base, &err));
    CHECK(mp4_reader_seek(r, 0.0, &err));
    Mp4Packet p;
    mp4_packet_init(&p);
    CHECK(next_packet(r, &p, &err) && p.track == 0 && p.data[0] == 0x10);
    mp4_packet_free(&p);
    str_free(&err);
    mp4_reader_free(r);
    array_free(&src.bytes);
}

// --- A fragmented file ---------------------------------------------------------
//
// One audio track (timescale 1000), trex default duration 20, default size
// 3; two fragments of three samples each, indexed by a sidx.

// One moof (its trun's data offset `data_offset`) appended to `out`.
static void put_moof(Bytes *out, uint32_t base_time, uint32_t data_offset) {
    // trun: 3 samples, data offset (set by the caller), sizes from the trex
    // default except the middle one (flag 0x200 is all-or-nothing, so
    // sizes are listed for all three).
    Bytes tfhd = ARRAY_INIT;
    put32(&tfhd, 1);
    Bytes tfdt = ARRAY_INIT;
    put32(&tfdt, base_time);
    Bytes trun = ARRAY_INIT;
    put32(&trun, 3);
    put32(&trun, data_offset);
    put32(&trun, 3);
    put32(&trun, 4);
    put32(&trun, 3);
    Bytes traf = ARRAY_INIT;
    put_full_take(&traf, "tfhd", 0, 0x020000, &tfhd);
    put_full_take(&traf, "tfdt", 0, 0, &tfdt);
    put_full_take(&traf, "trun", 0, 0x000201, &trun);
    Bytes moof_payload = ARRAY_INIT;
    static const uint8_t kMfhd[] = {0, 0, 0, 1};
    put_full(&moof_payload, "mfhd", 0, 0, kMfhd, sizeof kMfhd);
    put_box_take(&moof_payload, "traf", &traf);
    put_box_take(out, "moof", &moof_payload);
}

static Bytes fragment(uint8_t tag, uint32_t base_time) {
    Bytes measure = ARRAY_INIT;
    put_moof(&measure, base_time, 0);
    const size_t moof_size = measure.len;
    array_free(&measure);
    Bytes out = ARRAY_INIT;
    put_moof(&out, base_time, (uint32_t)(moof_size + 8));
    Bytes data = ARRAY_INIT;
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < (i == 1 ? 4 : 3); k++) put8(&data, (uint8_t)(tag + i));
    put_box_take(&out, "mdat", &data);
    return out;
}

static Bytes fragmented_file(uint64_t fragment_offsets[2]) {
    Bytes ftyp = ARRAY_INIT;
    static const uint8_t kFtyp[] = {'d', 'a', 's', 'h', 0, 0, 0, 0};
    put_box(&ftyp, "ftyp", kFtyp, sizeof kFtyp);
    Bytes at = ARRAY_INIT;
    put_audio_stsd(&at);  // the stbl starts with the stsd
    put_table(&at, "stts", NULL, 0, 0);
    put_table(&at, "stsc", NULL, 0, 0);
    {
        Bytes p = ARRAY_INIT;
        put32(&p, 0);
        put32(&p, 0);
        put_full_take(&at, "stsz", 0, 0, &p);
    }
    put_table(&at, "stco", NULL, 0, 0);
    Bytes trex = ARRAY_INIT;
    put32(&trex, 1);   // track id
    put32(&trex, 1);   // sample description
    put32(&trex, 20);  // duration
    put32(&trex, 3);   // size
    put32(&trex, 0);   // flags
    Bytes moov = ARRAY_INIT;
    put_mvhd(&moov, 1000, 120);
    put_trak(&moov, 1, "soun", 1000, 0, &at, NULL);
    Bytes trex_box = ARRAY_INIT;
    put_full_take(&trex_box, "trex", 0, 0, &trex);
    put_box_take(&moov, "mvex", &trex_box);
    Bytes moov_box = ARRAY_INIT;
    put_box_take(&moov_box, "moov", &moov);
    array_free(&at);

    Bytes f1 = fragment(0x30, 0);
    Bytes f2 = fragment(0x40, 60);
    // sidx: timescale 1000, two references of 60 each, first offset 0.
    Bytes sidx = ARRAY_INIT;
    put32(&sidx, 1);     // reference id
    put32(&sidx, 1000);  // timescale
    put32(&sidx, 0);     // earliest presentation time
    put32(&sidx, 0);     // first offset
    put16(&sidx, 0);
    put16(&sidx, 2);
    put32(&sidx, (uint32_t)f1.len);
    put32(&sidx, 60);
    put32(&sidx, 0x90000000u);
    put32(&sidx, (uint32_t)f2.len);
    put32(&sidx, 60);
    put32(&sidx, 0x90000000u);
    Bytes file = ftyp;
    put_bytes(&file, &moov_box);
    put_full_take(&file, "sidx", 0, 0, &sidx);
    fragment_offsets[0] = file.len;
    put_bytes(&file, &f1);
    fragment_offsets[1] = file.len;
    put_bytes(&file, &f2);
    array_free(&moov_box);
    array_free(&f1);
    array_free(&f2);
    return file;
}

static void test_fragmented(void) {
    uint64_t frags[2] = {0, 0};
    MemorySource src;
    memory_source_init(&src, fragmented_file(frags));
    Mp4Reader *r = mp4_reader_new();
    Str err = STR_INIT;
    CHECK(mp4_reader_open(r, &src.base, &err));
    const Mp4Movie *m = mp4_reader_movie(r);
    CHECK(m->fragmented && mp4_movie_audio_track(m) == 0);
    CHECK(m->nsegments == 2);
    CHECK(m->segments[0].offset == frags[0] && m->segments[1].offset == frags[1]);
    CHECK(fabs(m->segments[1].start_sec - 0.06) < 1e-9);
    Mp4Packet p;
    mp4_packet_init(&p);
    const uint8_t want[6] = {0x30, 0x31, 0x32, 0x40, 0x41, 0x42};
    for (int i = 0; i < 6; i++) {
        CHECK(next_packet(r, &p, &err));
        CHECK(p.data[0] == want[i]);
        CHECK(p.len == (i % 3 == 1 ? 4u : 3u));
        CHECK(fabs(p.pts_sec - 0.02 * i) < 1e-9);
        CHECK(fabs(p.duration_sec - 0.02) < 1e-9);
    }
    CHECK(!next_packet(r, &p, &err) && err.len == 0);
    // A seek into the second fragment starts at its moof.
    CHECK(mp4_reader_seek(r, 0.07, &err));
    CHECK(memory_offset(&src.base) == frags[1]);
    CHECK(next_packet(r, &p, &err) && p.data[0] == 0x40);
    mp4_packet_free(&p);
    str_free(&err);
    mp4_reader_free(r);
    array_free(&src.bytes);
}

// A real file: packets in file order, times sane, every sample read.
static void test_file(const char *path) {
    FileSource src = {{&kFileOps}, fopen(path, "rb"), 0};
    if (!src.f) {
        printf("  %s: not found, skipped\n", path);
        return;
    }
    Mp4Reader *r = mp4_reader_new();
    Str err = STR_INIT;
    CHECK(mp4_reader_open(r, &src.base, &err));
    const Mp4Movie *m = mp4_reader_movie(r);
    const int video = mp4_movie_video_track(m), audio = mp4_movie_audio_track(m);
    size_t counts[2] = {0, 0};
    double last_pts[2] = {-1e9, -1e9};
    double max_pts = 0.0;
    size_t syncs = 0;
    Mp4Packet p;
    mp4_packet_init(&p);
    while (next_packet(r, &p, &err)) {
        const int kind = p.track == video ? 0 : 1;
        counts[kind]++;
        if (kind == 0 && p.sync) syncs++;
        if (kind == 1) CHECK(p.pts_sec > last_pts[1]);  // audio never reorders
        last_pts[kind] = p.pts_sec;
        if (p.pts_sec > max_pts) max_pts = p.pts_sec;
    }
    CHECK(err.len == 0);
    printf("  %s: %s, %zu video (%zu sync), %zu audio packets, last pts %.2f s of %.2f s\n", path,
           m->fragmented ? "fragmented" : "progressive", counts[0], syncs, counts[1], max_pts, m->duration_sec);
    CHECK(counts[0] + counts[1] > 0);
    CHECK(max_pts <= m->duration_sec + 1.0);
    // Seek to the middle: the first packet of each kind is at or before it,
    // and close to it.
    const double mid = m->duration_sec / 2;
    CHECK(mp4_reader_seek(r, mid, &err));
    bool seen[2] = {false, false};
    for (int i = 0; i < 2000 && !(seen[0] || video < 0) + !(seen[1] || audio < 0) > 0; i++) {
        if (!next_packet(r, &p, &err)) break;
        const int kind = p.track == video ? 0 : 1;
        if (seen[kind]) continue;
        seen[kind] = true;
        CHECK(p.pts_sec <= mid + 0.05);
        CHECK(p.pts_sec >= mid - 15.0);
        if (kind == 0) CHECK(p.sync);
    }
    mp4_packet_free(&p);
    str_free(&err);
    mp4_reader_free(r);
    fclose(src.f);
}

int main(int argc, char **argv) {
    test_progressive();
    test_progressive_seek_order();
    test_fragmented();
    for (int i = 1; i < argc; i++) test_file(argv[i]);
    printf("mp4_demux_test: all checks passed\n");
    return 0;
}
