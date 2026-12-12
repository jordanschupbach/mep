#include "mov_container.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"

bool mov_is_path(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return false;
    Str ext = str_from(sv_tail(path, dot + 1));
    str_ascii_lower(&ext);
    const bool yes = sv_eq_cstr(str_view(&ext), "mov");
    str_free(&ext);
    return yes;
}

static void put_u8(Str *out, uint8_t v) { str_push(out, (char)v); }
static void put_u16(Str *out, uint16_t v) {
    str_push(out, (char)((v >> 8) & 0xFF));
    str_push(out, (char)(v & 0xFF));
}
static void put_u32(Str *out, uint32_t v) {
    str_push(out, (char)((v >> 24) & 0xFF));
    str_push(out, (char)((v >> 16) & 0xFF));
    str_push(out, (char)((v >> 8) & 0xFF));
    str_push(out, (char)(v & 0xFF));
}
static void put_fourcc(Str *out, const char fourcc[4]) { str_append_n(out, fourcc, 4); }
static void put_zeros(Str *out, size_t n) {
    for (size_t i = 0; i < n; i++) str_push(out, '\0');
}

// Wraps `payload` in a standard ISO-base-media-family box: a 4-byte
// big-endian size (payload + this 8-byte header) followed by the 4-byte
// type code. Every box in this file (ftyp/mdat/moov and everything
// nested inside moov) is built by nesting calls to this bottom-up --
// build each child's full bytes first, concatenate into the parent's
// payload, then wrap that.
static void put_box(Str *out, const char fourcc[4], StrView payload) {
    put_u32(out, (uint32_t)(payload.len + 8));
    put_fourcc(out, fourcc);
    str_append(out, payload);
}

// Wraps `*payload` in a box in place (the payload buffer is consumed).
static Str make_box(const char fourcc[4], Str *payload) {
    Str box = STR_INIT;
    put_box(&box, fourcc, str_view(payload));
    str_free(payload);
    return box;
}

static uint16_t read_u16(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t read_u32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// One immediate child box within a byte range: [payload_start,
// payload_start+payload_size) in whatever buffer it was parsed from,
// plus its own type code -- everything parse_boxes/find_box need to walk
// or recurse into the box tree without caring what's actually inside a
// box neither of them looks at.
typedef struct RawBox {
    char fourcc[4];
    size_t payload_start;
    size_t payload_size;
} RawBox;

typedef struct RawBoxes {
    RawBox *items;
    size_t len, cap;
} RawBoxes;

// Walks the flat sequence of sibling boxes in `data[start,end)`. Stops
// (returning whatever was parsed so far) at the first malformed/
// truncated box rather than throwing -- callers that need a specific box
// present just check find_box's result for NULL.
static void parse_boxes(const unsigned char *data, size_t start, size_t end, RawBoxes *boxes) {
    boxes->len = 0;
    size_t pos = start;
    while (pos + 8 <= end) {
        const uint32_t size = read_u32(data + pos);
        if (size < 8 || pos + size > end) break;
        boxes->items = (RawBox *)array_grow_(boxes->items, &boxes->cap, boxes->len + 1, sizeof *boxes->items);
        RawBox *b = &boxes->items[boxes->len++];
        memcpy(b->fourcc, data + pos + 4, 4);
        b->payload_start = pos + 8;
        b->payload_size = size - 8;
        pos += size;
    }
}

static const RawBox *find_box(const RawBoxes *boxes, const char *fourcc) {
    for (size_t i = 0; i < boxes->len; i++)
        if (memcmp(boxes->items[i].fourcc, fourcc, 4) == 0) return &boxes->items[i];
    return NULL;
}

// Standard unity 3x3 transform matrix (9 values, alternating 16.16 and
// 2.30 fixed-point per the spec) shared by mvhd and tkhd -- both use
// exactly this "no transform" identity.
static void put_identity_matrix(Str *out) {
    put_u32(out, 0x00010000);
    put_u32(out, 0);
    put_u32(out, 0);
    put_u32(out, 0);
    put_u32(out, 0x00010000);
    put_u32(out, 0);
    put_u32(out, 0);
    put_u32(out, 0);
    put_u32(out, 0x40000000);
}

static bool fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return false;
}

// Concatenates up to five boxes (consuming them) and wraps the result.
static Str wrap(const char fourcc[4], Str *a, Str *b, Str *c, Str *d, Str *e) {
    Str payload = STR_INIT;
    Str *parts[5] = {a, b, c, d, e};
    for (int i = 0; i < 5; i++) {
        if (!parts[i]) continue;
        str_append(&payload, str_view(parts[i]));
        str_free(parts[i]);
    }
    return make_box(fourcc, &payload);
}

bool mov_write_file(const char *path, int width, int height, int fps_num, int fps_den, const StrView *frames,
                    size_t nframes, Str *out_error) {
    if (nframes == 0) return fail(out_error, "mov: no frames to write");
    if (width <= 0 || height <= 0 || fps_num <= 0 || fps_den <= 0)
        return fail(out_error, "mov: invalid dimensions/frame rate");
    const uint32_t num_frames = (uint32_t)nframes;

    Str p = STR_INIT;
    put_fourcc(&p, "qt  ");  // major_brand
    put_u32(&p, 0);          // minor_version
    put_fourcc(&p, "qt  ");  // compatible_brands[0]
    Str ftyp = make_box("ftyp", &p);

    // Frame offsets are absolute file byte positions, so they can only be
    // computed once we know exactly how big everything written before
    // `mdat`'s payload is -- ftyp, then mdat's own 8-byte header.
    uint64_t cursor = ftyp.len + 8;
    uint64_t *offsets = (uint64_t *)xmalloc(xmul(nframes, sizeof *offsets));
    uint64_t mdat_payload = 0;
    for (uint32_t i = 0; i < num_frames; i++) {
        offsets[i] = cursor;
        cursor += frames[i].len;
        mdat_payload += frames[i].len;
    }

    const uint32_t duration = num_frames * (uint32_t)fps_den;

    p = (Str)STR_INIT;
    put_u32(&p, 0);                  // version(0)+flags
    put_u32(&p, 0);                  // creation_time
    put_u32(&p, 0);                  // modification_time
    put_u32(&p, (uint32_t)fps_num);  // timescale
    put_u32(&p, duration);
    put_u32(&p, 0x00010000);  // rate 1.0
    put_u16(&p, 0x0100);      // volume 1.0
    put_u16(&p, 0);           // reserved
    put_zeros(&p, 8);         // reserved[2]
    put_identity_matrix(&p);
    put_zeros(&p, 24);  // pre_defined[6]
    put_u32(&p, 2);     // next_track_ID
    Str mvhd = make_box("mvhd", &p);

    p = (Str)STR_INIT;
    put_u8(&p, 0);
    put_u8(&p, 0);
    put_u8(&p, 0);
    put_u8(&p, 0x07);  // flags: enabled | in_movie | in_preview
    put_u32(&p, 0);    // creation_time
    put_u32(&p, 0);    // modification_time
    put_u32(&p, 1);    // track_ID
    put_u32(&p, 0);    // reserved
    put_u32(&p, duration);
    put_zeros(&p, 8);  // reserved[2]
    put_u16(&p, 0);    // layer
    put_u16(&p, 0);    // alternate_group
    put_u16(&p, 0);    // volume (0 for a video track)
    put_u16(&p, 0);    // reserved
    put_identity_matrix(&p);
    put_u32(&p, (uint32_t)width << 16);
    put_u32(&p, (uint32_t)height << 16);
    Str tkhd = make_box("tkhd", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);                  // version+flags
    put_u32(&p, 0);                  // creation_time
    put_u32(&p, 0);                  // modification_time
    put_u32(&p, (uint32_t)fps_num);  // timescale
    put_u32(&p, duration);
    put_u16(&p, 0x55C4);  // language: packed ISO-639-2 "und" (undetermined)
    put_u16(&p, 0);       // pre_defined
    Str mdhd = make_box("mdhd", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 0);  // pre_defined
    put_fourcc(&p, "vide");
    put_zeros(&p, 12);  // reserved[3]
    str_append(&p, SV_LIT("mep video handler"));
    str_push(&p, '\0');
    Str hdlr = make_box("hdlr", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 1);    // version(0)+flags(1) -- flags=1 is required for vmhd
    put_u16(&p, 0);    // graphicsmode
    put_zeros(&p, 6);  // opcolor[3]
    Str vmhd = make_box("vmhd", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 1);  // version(0)+flags(1) -- "media data is in this same file"
    Str url_box = make_box("url ", &p);
    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 1);  // entry_count
    str_append(&p, str_view(&url_box));
    str_free(&url_box);
    Str dref = make_box("dref", &p);
    Str dinf = make_box("dinf", &dref);

    p = (Str)STR_INIT;
    put_zeros(&p, 6);   // reserved
    put_u16(&p, 1);     // data_reference_index
    put_u16(&p, 0);     // pre_defined
    put_u16(&p, 0);     // reserved
    put_zeros(&p, 12);  // pre_defined[3]
    put_u16(&p, (uint16_t)width);
    put_u16(&p, (uint16_t)height);
    put_u32(&p, 0x00480000);  // horizresolution 72dpi
    put_u32(&p, 0x00480000);  // vertresolution 72dpi
    put_u32(&p, 0);           // reserved
    put_u16(&p, 1);           // frame_count
    put_zeros(&p, 32);        // compressorname (empty pascal string)
    put_u16(&p, 0x0018);      // depth: 24-bit color
    put_u16(&p, 0xFFFF);      // pre_defined
    Str sample_entry = make_box("jpeg", &p);
    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 1);  // entry_count
    str_append(&p, str_view(&sample_entry));
    str_free(&sample_entry);
    Str stsd = make_box("stsd", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 1);  // entry_count
    put_u32(&p, num_frames);
    put_u32(&p, (uint32_t)fps_den);  // constant sample duration
    Str stts = make_box("stts", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 1);  // entry_count
    put_u32(&p, 1);  // first_chunk
    put_u32(&p, 1);  // samples_per_chunk -- one sample per chunk throughout
    put_u32(&p, 1);  // sample_description_index
    Str stsc = make_box("stsc", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, 0);  // sample_size=0 -- sizes vary, table follows
    put_u32(&p, num_frames);
    for (size_t i = 0; i < nframes; i++) put_u32(&p, (uint32_t)frames[i].len);
    Str stsz = make_box("stsz", &p);

    p = (Str)STR_INIT;
    put_u32(&p, 0);  // version+flags
    put_u32(&p, num_frames);
    for (size_t i = 0; i < nframes; i++) put_u32(&p, (uint32_t)offsets[i]);
    Str stco = make_box("stco", &p);
    free(offsets);

    Str stbl = wrap("stbl", &stsd, &stts, &stsc, &stsz, &stco);
    Str minf = wrap("minf", &vmhd, &dinf, &stbl, NULL, NULL);
    Str mdia = wrap("mdia", &mdhd, &hdlr, &minf, NULL, NULL);
    Str trak = wrap("trak", &tkhd, &mdia, NULL, NULL, NULL);
    Str moov = wrap("moov", &mvhd, &trak, NULL, NULL, NULL);

    // mdat is streamed straight from the frames rather than concatenated
    // into one more copy of every frame first.
    Str mdat_hdr = STR_INIT;
    put_u32(&mdat_hdr, (uint32_t)(mdat_payload + 8));
    put_fourcc(&mdat_hdr, "mdat");

    bool ok = false;
    FILE *f = fopen(path, "wb");
    if (!f) {
        fail(out_error, "mov: can't open output file");
    } else {
        bool wrote = fwrite(ftyp.ptr, 1, ftyp.len, f) == ftyp.len;
        wrote = wrote && fwrite(mdat_hdr.ptr, 1, mdat_hdr.len, f) == mdat_hdr.len;
        for (size_t i = 0; wrote && i < nframes; i++)
            wrote = frames[i].len == 0 || fwrite(frames[i].ptr, 1, frames[i].len, f) == frames[i].len;
        wrote = wrote && fwrite(moov.ptr, 1, moov.len, f) == moov.len;
        wrote = (fclose(f) == 0) && wrote;
        ok = wrote || fail(out_error, "mov: write failed");
    }
    str_free(&mdat_hdr);
    str_free(&moov);
    str_free(&ftyp);
    return ok;
}

void mov_info_free(MovInfo *mov) {
    free(mov->frames);
    mov->frames = NULL;
    mov->nframes = 0;
}

// The open-file half of mov_open_file: everything after the moov box has
// been read into memory.
static bool parse_moov(const unsigned char *m, size_t msize, MovInfo *out, Str *out_error) {
    RawBoxes moov = {0}, trak = {0}, mdia = {0}, minf = {0}, stbl = {0}, stsd_entries = {0};
    bool ok = false;
    const RawBox *b_trak, *b_mdia, *b_mdhd, *b_minf, *b_stbl, *stsd, *stts, *stsz, *stco;
    parse_boxes(m, 0, msize, &moov);
    if (!(b_trak = find_box(&moov, "trak"))) {
        fail(out_error, "mov: no trak box found");
        goto done;
    }
    parse_boxes(m, b_trak->payload_start, b_trak->payload_start + b_trak->payload_size, &trak);
    if (!(b_mdia = find_box(&trak, "mdia"))) {
        fail(out_error, "mov: no mdia box found");
        goto done;
    }
    parse_boxes(m, b_mdia->payload_start, b_mdia->payload_start + b_mdia->payload_size, &mdia);
    b_mdhd = find_box(&mdia, "mdhd");
    b_minf = find_box(&mdia, "minf");
    if (!b_mdhd || b_mdhd->payload_size < 20 || !b_minf) {
        fail(out_error, "mov: malformed mdia box");
        goto done;
    }
    const uint32_t timescale = read_u32(m + b_mdhd->payload_start + 12);

    parse_boxes(m, b_minf->payload_start, b_minf->payload_start + b_minf->payload_size, &minf);
    if (!(b_stbl = find_box(&minf, "stbl"))) {
        fail(out_error, "mov: no stbl box found");
        goto done;
    }
    parse_boxes(m, b_stbl->payload_start, b_stbl->payload_start + b_stbl->payload_size, &stbl);
    stsd = find_box(&stbl, "stsd");
    stts = find_box(&stbl, "stts");
    stsz = find_box(&stbl, "stsz");
    stco = find_box(&stbl, "stco");
    if (!stsd || !stts || !stsz || !stco) {
        fail(out_error, "mov: missing sample table box");
        goto done;
    }

    // stsd payload: version+flags(4) + entry_count(4) + one nested
    // VisualSampleEntry box, whose payload starts 6+2+2+2+12=24 bytes in
    // (reserved/data_reference_index/pre_defined/reserved/pre_defined[3])
    // and is followed immediately by width(2)/height(2).
    if (stsd->payload_size < 8) {
        fail(out_error, "mov: malformed stsd box");
        goto done;
    }
    parse_boxes(m, stsd->payload_start + 8, stsd->payload_start + stsd->payload_size, &stsd_entries);
    if (stsd_entries.len == 0 || stsd_entries.items[0].payload_size < 28) {
        fail(out_error, "mov: malformed stsd sample entry");
        goto done;
    }
    const RawBox *entry = &stsd_entries.items[0];
    const uint16_t width = read_u16(m + entry->payload_start + 24);
    const uint16_t height = read_u16(m + entry->payload_start + 26);

    if (stts->payload_size < 16) {
        fail(out_error, "mov: malformed stts box");
        goto done;
    }
    const uint32_t sample_delta = read_u32(m + stts->payload_start + 12);
    if (sample_delta == 0 || timescale == 0) {
        fail(out_error, "mov: invalid frame rate");
        goto done;
    }

    if (stsz->payload_size < 12) {
        fail(out_error, "mov: malformed stsz box");
        goto done;
    }
    const uint32_t sample_count = read_u32(m + stsz->payload_start + 8);
    if (stsz->payload_size < 12 + (size_t)sample_count * 4) {
        fail(out_error, "mov: truncated stsz table");
        goto done;
    }
    if (stco->payload_size < 8) {
        fail(out_error, "mov: malformed stco box");
        goto done;
    }
    const uint32_t chunk_count = read_u32(m + stco->payload_start + 4);
    if (stco->payload_size < 8 + (size_t)chunk_count * 4) {
        fail(out_error, "mov: truncated stco table");
        goto done;
    }
    // mov_write_file always emits exactly one sample per chunk, so
    // sample_count and chunk_count line up index-for-index -- a real
    // general demuxer would walk stsc to map samples to chunks, but that
    // generality is explicitly out of scope (see mov_container.h).
    if (chunk_count != sample_count) {
        fail(out_error, "mov: unsupported sample-to-chunk layout (not 1 sample/chunk)");
        goto done;
    }
    mov_info_free(out);
    out->width = width;
    out->height = height;
    out->fps = (double)timescale / (double)sample_delta;
    out->nframes = sample_count;
    out->frames = (MovFrameRef *)xmalloc(xmul(sample_count ? sample_count : 1, sizeof *out->frames));
    for (uint32_t i = 0; i < sample_count; i++) {
        out->frames[i].offset = read_u32(m + stco->payload_start + 8 + (size_t)i * 4);
        out->frames[i].size = read_u32(m + stsz->payload_start + 12 + (size_t)i * 4);
    }
    ok = true;
done:
    free(moov.items);
    free(trak.items);
    free(mdia.items);
    free(minf.items);
    free(stbl.items);
    free(stsd_entries.items);
    return ok;
}

bool mov_open_file(const char *path, MovInfo *out, Str *out_error) {
    FILE *f = fopen(path, "rb");
    if (!f) return fail(out_error, "mov: can't open file");
    uint64_t file_size = 0;
    if (!fs_seek_end(f, &file_size) || file_size < 8) {
        fclose(f);
        return fail(out_error, "mov: file too small");
    }

    // Walk top-level boxes via seeks, reading only `moov`'s bytes into
    // memory -- `mdat` (the bulk of the file) is never loaded here.
    Str moov = STR_INIT;
    const char *err = NULL;
    uint64_t pos = 0;
    while (pos + 8 <= file_size) {
        unsigned char hdr[8];
        if (!fs_seek(f, pos) || fread(hdr, 1, 8, f) != 8) {
            err = "mov: truncated box header";
            break;
        }
        const uint32_t size = read_u32(hdr);
        if (size < 8 || pos + size > file_size) {
            err = "mov: malformed box";
            break;
        }
        if (memcmp(hdr + 4, "moov", 4) == 0) {
            const size_t n = size - 8;
            str_reserve(&moov, n);
            if (fread(moov.ptr, 1, n, f) != n) {
                err = "mov: truncated moov box";
                break;
            }
            moov.len = n;
            moov.ptr[n] = '\0';
        }
        pos += size;
    }
    fclose(f);
    bool ok = false;
    if (err) fail(out_error, err);
    else if (moov.len == 0) fail(out_error, "mov: no moov box found");
    else ok = parse_moov((const unsigned char *)moov.ptr, moov.len, out, out_error);
    str_free(&moov);
    return ok;
}

bool mov_read_range(const char *path, uint64_t offset, uint32_t size, Str *out) {
    str_clear(out);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fs_seek(f, offset);
    if (ok) {
        str_reserve(out, size);
        ok = fread(out->ptr, 1, size, f) == size;
        if (ok) {
            out->len = size;
            out->ptr[size] = '\0';
        }
    }
    fclose(f);
    if (!ok) str_clear(out);
    return ok;
}

bool mov_read_frame_jpeg(const char *path, const MovInfo *mov, int frame_index, Str *out) {
    if (frame_index < 0 || (size_t)frame_index >= mov->nframes) {
        str_clear(out);
        return false;
    }
    const MovFrameRef *r = &mov->frames[frame_index];
    return mov_read_range(path, r->offset, r->size, out);
}
