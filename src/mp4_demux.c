#include "mp4_demux.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

#define FOURCC(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static void set_err(Str *error, const char *msg) {
    if (error) str_set(error, sv_from_cstr(msg));
}

static void clear_err(Str *error) {
    if (error) str_clear(error);
}

// A bounds-checked big-endian cursor over one box's bytes. Reading past the
// end sets `bad` and yields zeros, so a parser can read a whole structure
// and check once.
typedef struct Cursor {
    const uint8_t *p;
    size_t len;
    size_t pos;
    bool bad;
} Cursor;

static Cursor cursor(const uint8_t *data, size_t n) {
    Cursor c = {data, n, 0, false};
    return c;
}

static size_t cur_left(const Cursor *c) { return c->pos <= c->len ? c->len - c->pos : 0; }

static bool cur_has(Cursor *c, size_t n) {
    if (n > cur_left(c)) c->bad = true;
    return !c->bad;
}

static uint8_t u8(Cursor *c) { return cur_has(c, 1) ? c->p[c->pos++] : 0; }

static uint16_t u16(Cursor *c) {
    if (!cur_has(c, 2)) return 0;
    const uint16_t v = (uint16_t)((c->p[c->pos] << 8) | c->p[c->pos + 1]);
    c->pos += 2;
    return v;
}

static uint32_t u24(Cursor *c) {
    if (!cur_has(c, 3)) return 0;
    const uint32_t v = ((uint32_t)c->p[c->pos] << 16) | ((uint32_t)c->p[c->pos + 1] << 8) | c->p[c->pos + 2];
    c->pos += 3;
    return v;
}

static uint32_t u32(Cursor *c) {
    if (!cur_has(c, 4)) return 0;
    const uint32_t v = ((uint32_t)c->p[c->pos] << 24) | ((uint32_t)c->p[c->pos + 1] << 16) |
                       ((uint32_t)c->p[c->pos + 2] << 8) | c->p[c->pos + 3];
    c->pos += 4;
    return v;
}

static uint64_t u64(Cursor *c) {
    const uint64_t hi = u32(c);
    return (hi << 32) | u32(c);
}

static void cur_skip(Cursor *c, size_t n) {
    if (cur_has(c, n)) c->pos += n;
}

// A child box found by boxes(): its type and payload.
typedef struct Box {
    uint32_t type;
    const uint8_t *data;
    size_t len;
} Box;

typedef struct Boxes {
    Box *items;
    size_t len, cap;
} Boxes;

// The boxes laid end to end in `data` (a container's payload), replacing
// `out`'s contents. Stops at the first malformed header.
static void boxes(const uint8_t *data, size_t len, Boxes *out) {
    out->len = 0;
    size_t pos = 0;
    while (len - pos >= 8) {
        Cursor c = cursor(data + pos, len - pos);
        uint64_t size = u32(&c);
        const uint32_t type = u32(&c);
        size_t header = 8;
        if (size == 1) {
            size = u64(&c);
            header = 16;
        } else if (size == 0) {
            size = len - pos;
        }
        if (c.bad || size < header || size > len - pos) break;
        const Box b = {type, data + pos + header, (size_t)size - header};
        array_push(out, b);
        pos += (size_t)size;
    }
}

static const Box *find(const Boxes *b, uint32_t type) {
    for (size_t i = 0; i < b->len; i++)
        if (b->items[i].type == type) return &b->items[i];
    return NULL;
}

// An MPEG-4 descriptor's length: up to four 7-bit groups.
static uint32_t descriptor_length(Cursor *c) {
    uint32_t n = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t b = u8(c);
        n = (n << 7) | (b & 0x7f);
        if (!(b & 0x80)) break;
    }
    return n;
}

static void set_config(Mp4Track *t, const uint8_t *data, size_t n) {
    free(t->config);
    t->config = (uint8_t *)xmalloc(n ? n : 1);
    if (n) memcpy(t->config, data, n);
    t->config_len = n;
}

// esds: ES_Descriptor > DecoderConfigDescriptor > DecoderSpecificInfo,
// whose bytes are the AudioSpecificConfig.
static bool parse_esds(const uint8_t *data, size_t len, Mp4Track *t) {
    Cursor c = cursor(data, len);
    cur_skip(&c, 4);  // version + flags
    if (u8(&c) != 0x03) return false;
    descriptor_length(&c);
    cur_skip(&c, 2);  // ES_ID
    const uint8_t flags = u8(&c);
    if (flags & 0x80) cur_skip(&c, 2);      // streamDependenceFlag
    if (flags & 0x40) cur_skip(&c, u8(&c));  // URL_Flag
    if (flags & 0x20) cur_skip(&c, 2);      // OCRstreamFlag
    if (u8(&c) != 0x04) return false;
    descriptor_length(&c);
    cur_skip(&c, 13);  // objectTypeIndication, streamType, bufferSizeDB, maxBitrate, avgBitrate
    if (u8(&c) != 0x05) return false;
    const uint32_t n = descriptor_length(&c);
    if (c.bad || !cur_has(&c, n)) return false;
    set_config(t, c.p + c.pos, n);
    return true;
}

// stsd: the first sample entry, for the codec four-cc and its setup.
static bool parse_stsd(const uint8_t *data, size_t len, Mp4Track *t) {
    Cursor c = cursor(data, len);
    cur_skip(&c, 4);
    if (u32(&c) == 0) return false;
    Boxes entries = {NULL, 0, 0}, kids = {NULL, 0, 0};
    boxes(c.p + c.pos, cur_left(&c), &entries);
    bool ok = entries.len > 0;
    if (ok) {
        const Box *e = &entries.items[0];
        for (int i = 0; i < 4; i++) t->codec[i] = (char)((e->type >> (24 - 8 * i)) & 0xff);
        t->codec[4] = '\0';
        Cursor ec = cursor(e->data, e->len);
        if (t->kind == MP4_TRACK_VIDEO) {
            // VisualSampleEntry: 6 reserved + data_reference_index, 16 bytes of
            // pre_defined/reserved, width, height, then 50 more bytes before
            // the child boxes.
            cur_skip(&ec, 8 + 16);
            t->width = u16(&ec);
            t->height = u16(&ec);
            cur_skip(&ec, 50);
            if (ec.bad) {
                ok = false;
            } else {
                boxes(ec.p + ec.pos, cur_left(&ec), &kids);
                for (size_t i = 0; i < kids.len; i++)
                    if (kids.items[i].type == FOURCC('a', 'v', 'c', 'C')) set_config(t, kids.items[i].data, kids.items[i].len);
            }
        } else if (t->kind == MP4_TRACK_AUDIO) {
            // AudioSampleEntry: 6 reserved + data_reference_index, version
            // (+ 6 reserved), channelcount, samplesize, 4 more, samplerate
            // 16.16. Version 1/2 entries (QuickTime) carry more before the
            // child boxes.
            cur_skip(&ec, 8);
            const uint16_t version = u16(&ec);
            cur_skip(&ec, 6);
            t->channels = u16(&ec);
            cur_skip(&ec, 6);
            t->sample_rate = (int)(u32(&ec) >> 16);
            if (version == 1) cur_skip(&ec, 16);
            if (version == 2) cur_skip(&ec, 36);
            if (ec.bad) {
                ok = false;
            } else {
                boxes(ec.p + ec.pos, cur_left(&ec), &kids);
                for (size_t i = 0; i < kids.len; i++)
                    if (kids.items[i].type == FOURCC('e', 's', 'd', 's')) parse_esds(kids.items[i].data, kids.items[i].len, t);
            }
        }
    }
    array_free(&entries);
    array_free(&kids);
    return ok;
}

typedef struct U64s {
    uint64_t *items;
    size_t len, cap;
} U64s;

// The sample table (stbl) into the track's samples.
static bool parse_stbl(const Boxes *stbl, Mp4Track *t, Str *error) {
    const Box *stsd = find(stbl, FOURCC('s', 't', 's', 'd'));
    if (!stsd || !parse_stsd(stsd->data, stsd->len, t)) {
        set_err(error, "mp4: no sample description");
        return false;
    }
    // Sizes.
    size_t n = 0;
    uint32_t *sizes = NULL;
    const Box *stsz = find(stbl, FOURCC('s', 't', 's', 'z'));
    const Box *stz2 = stsz ? NULL : find(stbl, FOURCC('s', 't', 'z', '2'));
    if (stsz) {
        Cursor c = cursor(stsz->data, stsz->len);
        cur_skip(&c, 4);
        const uint32_t fixed = u32(&c);
        const uint32_t count = u32(&c);
        if (c.bad || (fixed == 0 && cur_left(&c) / 4 < count)) {
            set_err(error, "mp4: bad stsz");
            return false;
        }
        n = count;
        sizes = (uint32_t *)xmalloc(xmul(n ? n : 1, sizeof *sizes));
        for (size_t i = 0; i < n; i++) sizes[i] = fixed == 0 ? u32(&c) : fixed;
    } else if (stz2) {
        Cursor c = cursor(stz2->data, stz2->len);
        cur_skip(&c, 7);
        const uint8_t field = u8(&c);
        const uint32_t count = u32(&c);
        if (c.bad || (field != 4 && field != 8 && field != 16)) {
            set_err(error, "mp4: bad stz2");
            return false;
        }
        // (The C++ read the 4-bit entries without a bounds check; each
        // entry kind is checked here.)
        const size_t need = field == 16 ? (size_t)count * 2 : field == 8 ? count : ((size_t)count + 1) / 2;
        if (cur_left(&c) < need) {
            set_err(error, "mp4: bad stz2");
            return false;
        }
        n = count;
        sizes = (uint32_t *)xmalloc(xmul(n ? n : 1, sizeof *sizes));
        for (size_t i = 0; i < n; i++) {
            if (field == 16) sizes[i] = u16(&c);
            else if (field == 8) sizes[i] = u8(&c);
            else sizes[i] = (i % 2 == 0) ? (uint32_t)(c.p[c.pos] >> 4) : (c.p[c.pos++] & 0x0fu);
        }
    }
    if (n == 0) {  // a fragmented file's empty table
        free(sizes);
        return true;
    }
    free(t->samples);
    t->samples = (Mp4Sample *)xcalloc(n, sizeof *t->samples);
    t->nsamples = n;
    for (size_t i = 0; i < n; i++) t->samples[i].size = sizes[i];
    free(sizes);

    // Chunk offsets, then stsc spreads the samples over the chunks.
    U64s chunks = {NULL, 0, 0};
    bool ok = true;
    const Box *stco = find(stbl, FOURCC('s', 't', 'c', 'o'));
    const Box *co64 = stco ? NULL : find(stbl, FOURCC('c', 'o', '6', '4'));
    if (stco) {
        Cursor c = cursor(stco->data, stco->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        if (c.bad || cur_left(&c) / 4 < count) {
            set_err(error, "mp4: bad stco");
            return false;
        }
        for (uint32_t i = 0; i < count; i++) array_push(&chunks, (uint64_t)u32(&c));
    } else if (co64) {
        Cursor c = cursor(co64->data, co64->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        if (c.bad || cur_left(&c) / 8 < count) {
            set_err(error, "mp4: bad co64");
            return false;
        }
        for (uint32_t i = 0; i < count; i++) array_push(&chunks, u64(&c));
    }
    const Box *stsc = find(stbl, FOURCC('s', 't', 's', 'c'));
    if (chunks.len == 0 || !stsc) {
        array_free(&chunks);
        set_err(error, "mp4: no chunk table");
        return false;
    }
    {
        Cursor c = cursor(stsc->data, stsc->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        if (c.bad || cur_left(&c) / 12 < count || count == 0) {
            array_free(&chunks);
            set_err(error, "mp4: bad stsc");
            return false;
        }
        uint32_t *first_chunk = (uint32_t *)xmalloc(xmul(count, sizeof(uint32_t)));
        uint32_t *per_chunk = (uint32_t *)xmalloc(xmul(count, sizeof(uint32_t)));
        for (uint32_t i = 0; i < count; i++) {
            first_chunk[i] = u32(&c);
            per_chunk[i] = u32(&c);
            cur_skip(&c, 4);  // sample_description_index
        }
        size_t s = 0;
        for (uint32_t r = 0; ok && r < count && s < n; r++) {
            const uint32_t first = first_chunk[r];
            const uint32_t last = r + 1 < count ? first_chunk[r + 1] : (uint32_t)chunks.len + 1;
            for (uint32_t chunk = first; ok && chunk < last && s < n; chunk++) {
                if (chunk == 0 || chunk > chunks.len) {
                    set_err(error, "mp4: stsc names a missing chunk");
                    ok = false;
                    break;
                }
                uint64_t off = chunks.items[chunk - 1];
                for (uint32_t k = 0; k < per_chunk[r] && s < n; k++, s++) {
                    t->samples[s].offset = off;
                    off += t->samples[s].size;
                }
            }
        }
        free(first_chunk);
        free(per_chunk);
        if (ok && s < n) {
            set_err(error, "mp4: chunk table shorter than the sample table");
            ok = false;
        }
    }
    array_free(&chunks);
    if (!ok) return false;

    // Decode times.
    const Box *stts = find(stbl, FOURCC('s', 't', 't', 's'));
    if (stts) {
        Cursor c = cursor(stts->data, stts->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        int64_t dts = 0;
        size_t s = 0;
        for (uint32_t i = 0; i < count && !c.bad; i++) {
            const uint32_t run = u32(&c);
            const uint32_t delta = u32(&c);
            for (uint32_t k = 0; k < run && s < n; k++, s++) {
                t->samples[s].dts = dts;
                t->samples[s].duration = delta;
                dts += delta;
            }
        }
        for (; s < n; s++) t->samples[s].dts = dts;
    }
    // Composition offsets (signed in version 1, and in practice in 0 too).
    const Box *ctts = find(stbl, FOURCC('c', 't', 't', 's'));
    if (ctts) {
        Cursor c = cursor(ctts->data, ctts->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        size_t s = 0;
        for (uint32_t i = 0; i < count && !c.bad; i++) {
            const uint32_t run = u32(&c);
            const int32_t off = (int32_t)u32(&c);
            for (uint32_t k = 0; k < run && s < n; k++, s++) t->samples[s].cto = off;
        }
    }
    // Sync samples: every sample when there is no stss.
    const Box *stss = find(stbl, FOURCC('s', 't', 's', 's'));
    if (stss) {
        Cursor c = cursor(stss->data, stss->len);
        cur_skip(&c, 4);
        const uint32_t count = u32(&c);
        for (uint32_t i = 0; i < count && !c.bad; i++) {
            const uint32_t k = u32(&c);
            if (k >= 1 && k <= n) t->samples[k - 1].sync = true;
        }
    } else {
        for (size_t i = 0; i < n; i++) t->samples[i].sync = true;
    }
    return true;
}

static void track_free(Mp4Track *t) {
    free(t->config);
    free(t->samples);
}

static bool parse_trak(const uint8_t *data, size_t len, uint32_t movie_timescale, Mp4Track *t, Str *error) {
    Boxes trak = {NULL, 0, 0}, sub = {NULL, 0, 0}, m = {NULL, 0, 0};
    bool ok = true;
    boxes(data, len, &trak);
    const Box *tkhd = find(&trak, FOURCC('t', 'k', 'h', 'd'));
    if (tkhd) {
        Cursor c = cursor(tkhd->data, tkhd->len);
        const uint8_t version = u8(&c);
        cur_skip(&c, 3);
        cur_skip(&c, version == 1 ? 16 : 8);  // creation/modification time
        t->id = u32(&c);
    }
    // Edit list: the first non-empty edit's media time; an empty first edit
    // delays the track.
    const Box *edts = find(&trak, FOURCC('e', 'd', 't', 's'));
    if (edts) {
        boxes(edts->data, edts->len, &sub);
        const Box *elst = find(&sub, FOURCC('e', 'l', 's', 't'));
        if (elst) {
            Cursor c = cursor(elst->data, elst->len);
            const uint8_t version = u8(&c);
            cur_skip(&c, 3);
            const uint32_t count = u32(&c);
            for (uint32_t i = 0; i < count && !c.bad; i++) {
                const uint64_t seg_duration = version == 1 ? u64(&c) : u32(&c);
                const int64_t media_time = version == 1 ? (int64_t)u64(&c) : (int64_t)(int32_t)u32(&c);
                cur_skip(&c, 4);  // media_rate
                if (media_time == -1) {
                    if (movie_timescale > 0) t->delay_sec += (double)seg_duration / movie_timescale;
                    continue;
                }
                t->media_time = media_time;
                break;
            }
        }
    }
    const Box *mdia = find(&trak, FOURCC('m', 'd', 'i', 'a'));
    if (!mdia) goto done;
    boxes(mdia->data, mdia->len, &m);
    const Box *mdhd = find(&m, FOURCC('m', 'd', 'h', 'd'));
    if (mdhd) {
        Cursor c = cursor(mdhd->data, mdhd->len);
        const uint8_t version = u8(&c);
        cur_skip(&c, 3);
        cur_skip(&c, version == 1 ? 16 : 8);
        t->timescale = u32(&c);
        t->duration = version == 1 ? u64(&c) : u32(&c);
    }
    const Box *hdlr = find(&m, FOURCC('h', 'd', 'l', 'r'));
    if (hdlr) {
        Cursor c = cursor(hdlr->data, hdlr->len);
        cur_skip(&c, 8);
        const uint32_t handler = u32(&c);
        if (handler == FOURCC('v', 'i', 'd', 'e')) t->kind = MP4_TRACK_VIDEO;
        else if (handler == FOURCC('s', 'o', 'u', 'n')) t->kind = MP4_TRACK_AUDIO;
    }
    if (t->kind == MP4_TRACK_OTHER || t->timescale == 0) goto done;
    const Box *minf = find(&m, FOURCC('m', 'i', 'n', 'f'));
    if (!minf) goto done;
    boxes(minf->data, minf->len, &sub);
    const Box *stbl = find(&sub, FOURCC('s', 't', 'b', 'l'));
    if (!stbl) goto done;
    {
        Boxes stbl_boxes = {NULL, 0, 0};
        boxes(stbl->data, stbl->len, &stbl_boxes);
        ok = parse_stbl(&stbl_boxes, t, error);
        array_free(&stbl_boxes);
    }
done:
    array_free(&trak);
    array_free(&sub);
    array_free(&m);
    return ok;
}

double mp4_track_seconds(const Mp4Track *t, int64_t time) {
    if (t->timescale == 0) return 0.0;
    return (double)(time - t->media_time) / t->timescale + t->delay_sec;
}

void mp4_movie_init(Mp4Movie *m) { memset(m, 0, sizeof *m); }

void mp4_movie_free(Mp4Movie *m) {
    for (size_t i = 0; i < m->ntracks; i++) track_free(&m->tracks[i]);
    free(m->tracks);
    free(m->segments);
    mp4_movie_init(m);
}

int mp4_movie_video_track(const Mp4Movie *m) {
    for (size_t i = 0; i < m->ntracks; i++)
        if (m->tracks[i].kind == MP4_TRACK_VIDEO && (strcmp(m->tracks[i].codec, "avc1") == 0 || strcmp(m->tracks[i].codec, "avc3") == 0))
            return (int)i;
    return -1;
}

int mp4_movie_audio_track(const Mp4Movie *m) {
    for (size_t i = 0; i < m->ntracks; i++)
        if (m->tracks[i].kind == MP4_TRACK_AUDIO && strcmp(m->tracks[i].codec, "mp4a") == 0) return (int)i;
    return -1;
}

typedef struct Tracks {
    Mp4Track *items;
    size_t len, cap;
} Tracks;

bool mp4_parse_moov(const uint8_t *data, size_t len, Mp4Movie *out, Str *error) {
    Mp4Movie movie;
    mp4_movie_init(&movie);
    Tracks tracks = {NULL, 0, 0};
    Boxes moov = {NULL, 0, 0}, mvex_boxes = {NULL, 0, 0};
    boxes(data, len, &moov);
    uint32_t movie_timescale = 0;
    uint64_t movie_duration = 0;
    bool ok = true;
    const Box *mvhd = find(&moov, FOURCC('m', 'v', 'h', 'd'));
    if (mvhd) {
        Cursor c = cursor(mvhd->data, mvhd->len);
        const uint8_t version = u8(&c);
        cur_skip(&c, 3);
        cur_skip(&c, version == 1 ? 16 : 8);
        movie_timescale = u32(&c);
        movie_duration = version == 1 ? u64(&c) : u32(&c);
    }
    for (size_t i = 0; ok && i < moov.len; i++) {
        if (moov.items[i].type != FOURCC('t', 'r', 'a', 'k')) continue;
        Mp4Track t;
        memset(&t, 0, sizeof t);
        t.kind = MP4_TRACK_OTHER;
        if (!parse_trak(moov.items[i].data, moov.items[i].len, movie_timescale, &t, error)) {
            track_free(&t);
            ok = false;
            break;
        }
        array_push(&tracks, t);
    }
    movie.tracks = tracks.items;
    movie.ntracks = tracks.len;
    if (ok) {
        const Box *mvex = find(&moov, FOURCC('m', 'v', 'e', 'x'));
        if (mvex) {
            movie.fragmented = true;
            boxes(mvex->data, mvex->len, &mvex_boxes);
            for (size_t i = 0; i < mvex_boxes.len; i++) {
                const Box *b = &mvex_boxes.items[i];
                if (b->type != FOURCC('t', 'r', 'e', 'x')) continue;
                Cursor c = cursor(b->data, b->len);
                cur_skip(&c, 4);
                const uint32_t id = u32(&c);
                cur_skip(&c, 4);  // default_sample_description_index
                const uint32_t duration = u32(&c), size = u32(&c), flags = u32(&c);
                for (size_t k = 0; k < movie.ntracks; k++) {
                    Mp4Track *t = &movie.tracks[k];
                    if (t->id != id) continue;
                    t->default_duration = duration;
                    t->default_size = size;
                    t->default_flags = flags;
                }
            }
        }
        if (movie_timescale > 0) movie.duration_sec = (double)movie_duration / movie_timescale;
        for (size_t k = 0; k < movie.ntracks; k++) {
            const Mp4Track *t = &movie.tracks[k];
            if (t->timescale > 0 && t->kind != MP4_TRACK_OTHER) {
                const double d = (double)t->duration / t->timescale;
                if (d > movie.duration_sec) movie.duration_sec = d;
            }
        }
        if (mp4_movie_video_track(&movie) < 0 && mp4_movie_audio_track(&movie) < 0) {
            set_err(error, "mp4: no H.264 video or AAC audio track");
            ok = false;
        }
    }
    array_free(&moov);
    array_free(&mvex_boxes);
    if (!ok) {
        mp4_movie_free(&movie);
        return false;
    }
    mp4_movie_free(out);
    *out = movie;
    return true;
}

typedef struct Segments {
    Mp4Segment *items;
    size_t len, cap;
} Segments;

bool mp4_parse_sidx(const uint8_t *data, size_t len, uint64_t box_end, Mp4Movie *movie, Str *error) {
    Cursor c = cursor(data, len);
    const uint8_t version = u8(&c);
    cur_skip(&c, 3);
    cur_skip(&c, 4);  // reference_ID
    const uint32_t timescale = u32(&c);
    const uint64_t earliest = version == 0 ? u32(&c) : u64(&c);
    const uint64_t first_offset = version == 0 ? u32(&c) : u64(&c);
    cur_skip(&c, 2);
    const uint16_t count = u16(&c);
    if (c.bad || timescale == 0) {
        set_err(error, "mp4: bad sidx");
        return false;
    }
    uint64_t offset = box_end + first_offset;
    uint64_t t = earliest;
    Segments segs = {NULL, 0, 0};
    for (uint16_t i = 0; i < count && !c.bad; i++) {
        const uint32_t ref = u32(&c);
        const uint32_t duration = u32(&c);
        cur_skip(&c, 4);  // SAP flags
        Mp4Segment s;
        s.offset = offset;
        s.size = ref & 0x7fffffffu;
        s.start_sec = (double)t / timescale;
        s.duration_sec = (double)duration / timescale;
        // (A reference to another sidx -- the top bit -- isn't followed:
        // YouTube's index is one level.)
        array_push(&segs, s);
        offset += s.size;
        t += duration;
    }
    free(movie->segments);
    movie->segments = segs.items;
    movie->nsegments = segs.len;
    return !c.bad;
}

static int fragment_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const uint64_t x = ((const Mp4FragmentSample *)a)->sample.offset, y = ((const Mp4FragmentSample *)b)->sample.offset;
    return x < y ? -1 : x > y;
}

bool mp4_parse_moof(const uint8_t *data, size_t len, uint64_t moof_offset, const Mp4Movie *movie, Mp4FragmentSamples *out,
                    Str *error) {
    Boxes trafs = {NULL, 0, 0}, kids = {NULL, 0, 0};
    boxes(data, len, &trafs);
    bool ok = true;
    for (size_t ti = 0; ok && ti < trafs.len; ti++) {
        const Box *traf = &trafs.items[ti];
        if (traf->type != FOURCC('t', 'r', 'a', 'f')) continue;
        boxes(traf->data, traf->len, &kids);
        const Box *tfhd = find(&kids, FOURCC('t', 'f', 'h', 'd'));
        if (!tfhd) {
            set_err(error, "mp4: traf without tfhd");
            ok = false;
            break;
        }
        Cursor h = cursor(tfhd->data, tfhd->len);
        const uint32_t tf_flags = u32(&h) & 0xffffffu;
        const uint32_t id = u32(&h);
        int track = -1;
        for (size_t i = 0; i < movie->ntracks; i++)
            if (movie->tracks[i].id == id) track = (int)i;
        if (track < 0) continue;
        const Mp4Track *t = &movie->tracks[track];
        uint64_t base = moof_offset;  // default-base-is-moof, and what YouTube's files mean without a base offset
        uint32_t def_duration = t->default_duration, def_size = t->default_size, def_flags = t->default_flags;
        if (tf_flags & 0x01) base = u64(&h);
        if (tf_flags & 0x02) cur_skip(&h, 4);
        if (tf_flags & 0x08) def_duration = u32(&h);
        if (tf_flags & 0x10) def_size = u32(&h);
        if (tf_flags & 0x20) def_flags = u32(&h);
        if (h.bad) {
            set_err(error, "mp4: bad tfhd");
            ok = false;
            break;
        }
        int64_t dts = 0;
        const Box *tfdt = find(&kids, FOURCC('t', 'f', 'd', 't'));
        if (tfdt) {
            Cursor c = cursor(tfdt->data, tfdt->len);
            const uint8_t version = u8(&c);
            cur_skip(&c, 3);
            dts = (int64_t)(version == 1 ? u64(&c) : u32(&c));
        }
        uint64_t next_offset = base;
        for (size_t bi = 0; ok && bi < kids.len; bi++) {
            const Box *b = &kids.items[bi];
            if (b->type != FOURCC('t', 'r', 'u', 'n')) continue;
            Cursor c = cursor(b->data, b->len);
            (void)u8(&c);  // version: a composition offset is read as signed either way
            const uint32_t flags = u24(&c);
            const uint32_t count = u32(&c);
            uint64_t offset = next_offset;
            if (flags & 0x01) offset = base + (uint64_t)(int64_t)(int32_t)u32(&c);
            const bool has_first_flags = (flags & 0x04) != 0;
            const uint32_t first_flags = has_first_flags ? u32(&c) : 0;
            for (uint32_t i = 0; i < count && !c.bad; i++) {
                Mp4Sample s;
                memset(&s, 0, sizeof s);
                s.duration = (flags & 0x100) ? u32(&c) : def_duration;
                s.size = (flags & 0x200) ? u32(&c) : def_size;
                uint32_t sflags = (flags & 0x400) ? u32(&c) : def_flags;
                if (i == 0 && has_first_flags) sflags = first_flags;
                if (flags & 0x800) s.cto = (int32_t)u32(&c);
                s.sync = (sflags & 0x10000u) == 0;  // sample_is_non_sync_sample
                s.offset = offset;
                s.dts = dts;
                offset += s.size;
                dts += s.duration;
                const Mp4FragmentSample fs = {track, s};
                array_push(out, fs);
            }
            if (c.bad) {
                set_err(error, "mp4: bad trun");
                ok = false;
                break;
            }
            next_offset = offset;
        }
    }
    array_free(&trafs);
    array_free(&kids);
    if (!ok) return false;
    sort_stable(out->items, out->len, sizeof *out->items, fragment_cmp, NULL);
    return true;
}

// --- Sources ------------------------------------------------------------------------------

bool mp4_source_skip_by_reading(Mp4Source *s, uint64_t n) {
    if (n > (1u << 20)) return s->ops->seek_to(s, s->ops->offset(s) + n);
    uint8_t buf[16384];
    while (n > 0) {
        const size_t take = (size_t)(n < sizeof buf ? n : sizeof buf);
        if (!s->ops->read(s, buf, take)) return false;
        n -= take;
    }
    return true;
}

bool mp4_source_skip(Mp4Source *s, uint64_t n) {
    return s->ops->skip ? s->ops->skip(s, n) : mp4_source_skip_by_reading(s, n);
}

void mp4_source_last_error(const Mp4Source *s, Str *out) {
    str_clear(out);
    if (s && s->ops->last_error) s->ops->last_error(s, out);
}

void mp4_source_free(Mp4Source *s) {
    if (s && s->ops->destroy) s->ops->destroy(s);
}

// --- The reader ---------------------------------------------------------------------------

void mp4_packet_init(Mp4Packet *p) { memset(p, 0, sizeof *p); }

void mp4_packet_free(Mp4Packet *p) {
    free(p->data);
    mp4_packet_init(p);
}

// Progressive: every sample of the tracks read, in file order.
typedef struct Entry {
    uint64_t offset;
    int track;
    uint32_t index;
} Entry;

struct Mp4Reader {
    Mp4Source *src;
    Mp4Movie movie;
    struct {
        Entry *items;
        size_t len, cap;
    } order;
    size_t cursor;
    // Fragmented: the current fragment's samples, and the file offset where
    // the boxes after the setup start.
    Mp4FragmentSamples fragment;
    size_t fragment_cursor;
    uint64_t data_start;
    uint64_t mdat_end;  // end of the mdat being read (fragmented)
};

Mp4Reader *mp4_reader_new(void) {
    Mp4Reader *r = (Mp4Reader *)xcalloc(1, sizeof *r);
    mp4_movie_init(&r->movie);
    return r;
}

void mp4_reader_free(Mp4Reader *r) {
    if (!r) return;
    mp4_movie_free(&r->movie);
    array_free(&r->order);
    array_free(&r->fragment);
    free(r);
}

const Mp4Movie *mp4_reader_movie(const Mp4Reader *r) { return &r->movie; }

static bool read_box_header(Mp4Reader *r, uint64_t *size, uint32_t *type, uint64_t *header_len) {
    uint8_t h[8];
    if (!r->src->ops->read(r->src, h, 8)) return false;
    Cursor c = cursor(h, 8);
    *size = u32(&c);
    *type = u32(&c);
    *header_len = 8;
    if (*size == 1) {
        uint8_t big[8];
        if (!r->src->ops->read(r->src, big, 8)) return false;
        Cursor b = cursor(big, 8);
        *size = u64(&b);
        *header_len = 16;
    }
    return true;
}

static int entry_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const uint64_t x = ((const Entry *)a)->offset, y = ((const Entry *)b)->offset;
    return x < y ? -1 : x > y;
}

bool mp4_reader_open(Mp4Reader *r, Mp4Source *src, Str *error) {
    r->src = src;
    mp4_movie_free(&r->movie);
    r->order.len = 0;
    r->cursor = 0;
    r->fragment.len = 0;
    r->fragment_cursor = 0;
    bool have_moov = false;
    for (;;) {
        const uint64_t at = src->ops->offset(src);
        uint64_t size = 0, header = 0;
        uint32_t type = 0;
        if (!read_box_header(r, &size, &type, &header)) {
            if (have_moov) {
                clear_err(error);
                break;
            }
            set_err(error, "mp4: no moov box");
            return false;
        }
        if (size == 0 || size < header) {
            set_err(error, "mp4: a box runs to the end of the file before the moov");
            return false;
        }
        const uint64_t payload = size - header;
        if (type == FOURCC('m', 'o', 'o', 'v') || (type == FOURCC('s', 'i', 'd', 'x') && have_moov)) {
            if (payload > (256u << 20)) {
                set_err(error, "mp4: header box too large");
                return false;
            }
            uint8_t *buf = (uint8_t *)xmalloc(payload ? (size_t)payload : 1);
            if (!src->ops->read(src, buf, (size_t)payload)) {
                free(buf);
                set_err(error, "mp4: the download ended inside the header");
                return false;
            }
            bool ok;
            if (type == FOURCC('m', 'o', 'o', 'v')) {
                ok = mp4_parse_moov(buf, (size_t)payload, &r->movie, error);
                free(buf);
                if (!ok) return false;
                have_moov = true;
                if (!r->movie.fragmented) break;
            } else {
                ok = mp4_parse_sidx(buf, (size_t)payload, at + size, &r->movie, error);
                free(buf);
                if (!ok) return false;
                r->data_start = at + size;
                break;
            }
            continue;
        }
        if (type == FOURCC('m', 'o', 'o', 'f') && have_moov) {
            // A fragmented file without a sidx: the fragments start here.
            r->data_start = at;
            if (!src->ops->seek_to(src, at)) return false;
            break;
        }
        if (!mp4_source_skip(src, payload)) {
            set_err(error, "mp4: the download ended before the moov");
            return false;
        }
    }
    if (!r->movie.fragmented) {
        const int video = mp4_movie_video_track(&r->movie), audio = mp4_movie_audio_track(&r->movie);
        for (size_t ti = 0; ti < r->movie.ntracks; ti++) {
            const int track = (int)ti;
            if (track != video && track != audio) continue;
            const Mp4Track *t = &r->movie.tracks[ti];
            for (size_t i = 0; i < t->nsamples; i++) {
                const Entry e = {t->samples[i].offset, track, (uint32_t)i};
                array_push(&r->order, e);
            }
        }
        sort_stable(r->order.items, r->order.len, sizeof *r->order.items, entry_cmp, NULL);
        // Back to the first sample (a trailing moov left the source past it).
        if (r->order.len && r->order.items[0].offset < src->ops->offset(src) && !src->ops->seek_to(src, r->order.items[0].offset)) {
            set_err(error, "mp4: cannot return to the media data");
            return false;
        }
    } else if (r->data_start == 0) {
        r->data_start = src->ops->offset(src);
    }
    return true;
}

bool mp4_reader_seek(Mp4Reader *r, double sec, Str *error) {
    if (r->movie.fragmented) {
        r->fragment.len = 0;
        r->fragment_cursor = 0;
        r->mdat_end = 0;
        uint64_t offset = r->data_start;
        for (size_t i = 0; i < r->movie.nsegments; i++)
            if (r->movie.segments[i].start_sec <= sec) offset = r->movie.segments[i].offset;
        if (!r->src->ops->seek_to(r->src, offset)) {
            set_err(error, "mp4: seek failed");
            return false;
        }
        return true;
    }
    // Progressive: the earliest byte of the video's sync sample at or before
    // `sec` and of the audio sample playing at `sec`.
    uint64_t offset = UINT64_MAX;
    const int video = mp4_movie_video_track(&r->movie), audio = mp4_movie_audio_track(&r->movie);
    if (video >= 0) {
        const Mp4Track *t = &r->movie.tracks[video];
        uint64_t key = t->nsamples ? t->samples[0].offset : 0;
        for (size_t i = 0; i < t->nsamples; i++) {
            const Mp4Sample *s = &t->samples[i];
            if (s->sync && mp4_track_seconds(t, s->dts + s->cto) <= sec + 1e-6) key = s->offset;
        }
        if (key < offset) offset = key;
    }
    if (audio >= 0) {
        const Mp4Track *t = &r->movie.tracks[audio];
        uint64_t found = t->nsamples ? t->samples[0].offset : 0;
        for (size_t i = 0; i < t->nsamples; i++) {
            const Mp4Sample *s = &t->samples[i];
            if (mp4_track_seconds(t, s->dts + s->cto) > sec) break;
            found = s->offset;
        }
        if (found < offset) offset = found;
    }
    if (offset == UINT64_MAX) offset = 0;
    size_t lo = 0, hi = r->order.len;  // lower_bound on offset
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (r->order.items[mid].offset < offset) lo = mid + 1;
        else hi = mid;
    }
    r->cursor = lo;
    if (r->cursor < r->order.len && !r->src->ops->seek_to(r->src, r->order.items[r->cursor].offset)) {
        set_err(error, "mp4: seek failed");
        return false;
    }
    return true;
}

static bool emit(Mp4Reader *r, int track, const Mp4Sample *s, Mp4Packet *out, Str *error) {
    Mp4Source *src = r->src;
    const uint64_t here = src->ops->offset(src);
    if (s->offset < here) {
        // Overlapping samples: not something a sane muxer writes.
        set_err(error, "mp4: samples overlap");
        return false;
    }
    if (s->offset > here && !mp4_source_skip(src, s->offset - here)) {
        clear_err(error);  // the download ended
        return false;
    }
    if (s->size > out->cap) {
        out->data = (uint8_t *)xrealloc(out->data, s->size);
        out->cap = s->size;
    }
    out->len = s->size;
    if (s->size > 0 && !src->ops->read(src, out->data, s->size)) {
        clear_err(error);
        return false;
    }
    const Mp4Track *t = &r->movie.tracks[track];
    out->track = track;
    out->sync = s->sync;
    out->pts_sec = mp4_track_seconds(t, s->dts + s->cto);
    out->duration_sec = t->timescale ? (double)s->duration / t->timescale : 0.0;
    return true;
}

static bool next_progressive(Mp4Reader *r, Mp4Packet *out, Str *error) {
    if (r->cursor >= r->order.len) {
        clear_err(error);
        return false;
    }
    const Entry e = r->order.items[r->cursor++];
    return emit(r, e.track, &r->movie.tracks[e.track].samples[e.index], out, error);
}

static bool next_fragmented(Mp4Reader *r, Mp4Packet *out, Str *error) {
    Mp4Source *src = r->src;
    const int video = mp4_movie_video_track(&r->movie), audio = mp4_movie_audio_track(&r->movie);
    for (;;) {
        if (r->fragment_cursor < r->fragment.len) {
            const Mp4FragmentSample fs = r->fragment.items[r->fragment_cursor++];
            if (fs.track != video && fs.track != audio) continue;
            return emit(r, fs.track, &fs.sample, out, error);
        }
        // Past the fragment's last sample: on to the next top-level box.
        if (r->mdat_end > src->ops->offset(src) && !mp4_source_skip(src, r->mdat_end - src->ops->offset(src))) {
            clear_err(error);
            return false;
        }
        const uint64_t at = src->ops->offset(src);
        uint64_t size = 0, header = 0;
        uint32_t type = 0;
        if (!read_box_header(r, &size, &type, &header)) {
            clear_err(error);
            return false;
        }
        if (size < header) {
            set_err(error, "mp4: bad box");
            return false;
        }
        const uint64_t payload = size - header;
        if (type == FOURCC('m', 'o', 'o', 'f')) {
            if (payload > (64u << 20)) {
                set_err(error, "mp4: moof too large");
                return false;
            }
            uint8_t *buf = (uint8_t *)xmalloc(payload ? (size_t)payload : 1);
            if (!src->ops->read(src, buf, (size_t)payload)) {
                free(buf);
                clear_err(error);
                return false;
            }
            r->fragment.len = 0;
            r->fragment_cursor = 0;
            const bool ok = mp4_parse_moof(buf, (size_t)payload, at, &r->movie, &r->fragment, error);
            free(buf);
            if (!ok) return false;
            r->mdat_end = 0;
            continue;
        }
        if (type == FOURCC('m', 'd', 'a', 't')) {
            // Its samples are what the moof before it listed; emit skips to
            // each one, and the next box starts at mdat_end.
            r->mdat_end = at + size;
            continue;
        }
        if (!mp4_source_skip(src, payload)) {
            clear_err(error);
            return false;
        }
    }
}

bool mp4_reader_next(Mp4Reader *r, Mp4Packet *out, Str *error) {
    if (!r->src) return false;
    return r->movie.fragmented ? next_fragmented(r, out, error) : next_progressive(r, out, error);
}
