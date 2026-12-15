// Coverage for aac_decoder.h: the standard tables' integrity, the
// AudioSpecificConfig parse (LC accepted, HE-AAC's LC core accepted, other
// object types and channel layouts refused), a hand-built silent access
// unit, and malformed input failing cleanly. Given an .m4a/.mp4 path it
// also decodes that file's whole AAC track (a small box walker below finds
// it), checks every access unit decodes, and with a second path writes the
// interleaved PCM16 there -- what the afconvert comparison reads. No
// network, no audio device.
//
// Usage: mep-aac-decoder-test [file.m4a [out.pcm]]

#include "aac_decoder.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef ARRAY(uint8_t) ByteArray;
typedef ARRAY(int16_t) PcmArray;
typedef ARRAY(size_t) SizeArray;

// MSB-first bit writer for hand-built access units.
typedef struct {
    ByteArray bytes;
    int used;
} BitWriter;

static void bw_init(BitWriter *w) {
    ByteArray empty = ARRAY_INIT;
    w->bytes = empty;
    w->used = 8;
}

static void bw_put(BitWriter *w, uint32_t value, int n) {
    for (int i = n - 1; i >= 0; --i) {
        if (w->used == 8) {
            array_push(&w->bytes, (uint8_t)0);
            w->used = 0;
        }
        if ((value >> i) & 1u) array_last(&w->bytes) = (uint8_t)(array_last(&w->bytes) | (0x80u >> w->used));
        ++w->used;
    }
}

// Decodes one access unit and appends its 1024 * channels samples to *pcm;
// on failure *error is replaced by the decoder's reason (empty if none).
static bool decode_append(AacDecoder *dec, const uint8_t *data, size_t len, PcmArray *pcm, Str *error) {
    int16_t buf[AAC_MAX_FRAME_SAMPLES];
    Str e = STR_INIT;
    const bool ok = aac_decoder_decode(dec, data, len, buf, &e);
    if (ok) {
        const size_t n = 1024 * (size_t)aac_decoder_channels(dec);
        array_reserve(pcm, pcm->len + n);
        memcpy(pcm->items + pcm->len, buf, n * sizeof(int16_t));
        pcm->len += n;
    } else {
        str_set(error, str_view(&e));
    }
    str_free(&e);
    return ok;
}

// Configure; on failure *error is replaced by the reason (empty if none).
static bool configure(AacDecoder *dec, const uint8_t *asc, size_t len, Str *error) {
    Str e = STR_INIT;
    const bool ok = aac_decoder_configure(dec, asc, len, &e);
    if (!ok) str_set(error, str_view(&e));
    str_free(&e);
    return ok;
}

static void test_tables(void) {
    Str error = STR_INIT;
    const bool ok = aac_check_tables(&error);
    if (!ok) fprintf(stderr, "%s\n", str_cstr(&error));
    CHECK(ok);
    str_free(&error);
}

static void test_configure(void) {
    AacDecoder *dec = aac_decoder_new();
    Str error = STR_INIT;
    const uint8_t lc_44k_stereo[] = {0x12, 0x10};  // AOT 2, index 4, config 2
    CHECK(configure(dec, lc_44k_stereo, sizeof lc_44k_stereo, &error));
    CHECK(aac_decoder_sample_rate(dec) == 44100 && aac_decoder_channels(dec) == 2);
    const uint8_t lc_48k_mono[] = {0x11, 0x88};  // AOT 2, index 3, config 1
    CHECK(configure(dec, lc_48k_mono, sizeof lc_48k_mono, &error));
    CHECK(aac_decoder_sample_rate(dec) == 48000 && aac_decoder_channels(dec) == 1);
    // Explicit HE-AAC: AOT 5, core rate 22050 (index 7), stereo, extension
    // rate 44100 (index 4), core AOT 2 -- decoded as its LC core.
    BitWriter he;
    bw_init(&he);
    bw_put(&he, 5, 5);
    bw_put(&he, 7, 4);
    bw_put(&he, 2, 4);
    bw_put(&he, 4, 4);
    bw_put(&he, 2, 5);
    bw_put(&he, 0, 3);
    CHECK(configure(dec, he.bytes.items, he.bytes.len, &error));
    CHECK(aac_decoder_sample_rate(dec) == 22050 && aac_decoder_channels(dec) == 2);
    const uint8_t main_profile[] = {0x0a, 0x10};  // AOT 1
    CHECK(!configure(dec, main_profile, sizeof main_profile, &error) && error.len != 0);
    const uint8_t six_channels[] = {0x12, 0x30};  // config 6
    CHECK(!configure(dec, six_channels, sizeof six_channels, &error));
    CHECK(!configure(dec, lc_44k_stereo, 1, &error));
    array_free(&he.bytes);
    str_free(&error);
    aac_decoder_free(dec);
}

// An SCE with max_sfb = 0 (no bands, all zero spectrum) then END.
// The caller frees the returned bytes.
static ByteArray silent_mono_frame(void) {
    BitWriter w;
    bw_init(&w);
    bw_put(&w, 0, 3);    // SCE
    bw_put(&w, 0, 4);    // element_instance_tag
    bw_put(&w, 100, 8);  // global_gain
    bw_put(&w, 0, 1);    // ics_reserved_bit
    bw_put(&w, 0, 2);    // ONLY_LONG
    bw_put(&w, 0, 1);    // sine window
    bw_put(&w, 0, 6);    // max_sfb
    bw_put(&w, 0, 1);    // predictor_data_present
    bw_put(&w, 0, 1);    // pulse_data_present
    bw_put(&w, 0, 1);    // tns_data_present
    bw_put(&w, 0, 1);    // gain_control_data_present
    bw_put(&w, 7, 3);    // END
    return w.bytes;
}

static void test_silent_frame(void) {
    AacDecoder *dec = aac_decoder_new();
    Str error = STR_INIT;
    const uint8_t lc_48k_mono[] = {0x11, 0x88};
    CHECK(configure(dec, lc_48k_mono, sizeof lc_48k_mono, &error));
    ByteArray frame = silent_mono_frame();
    PcmArray pcm = ARRAY_INIT;
    for (int i = 0; i < 3; ++i) CHECK(decode_append(dec, frame.items, frame.len, &pcm, &error));
    CHECK(pcm.len == 3 * 1024);
    for (size_t i = 0; i < pcm.len; ++i) CHECK(pcm.items[i] == 0);
    // A mono frame in a stereo stream plays on both channels.
    const uint8_t lc_44k_stereo[] = {0x12, 0x10};
    CHECK(configure(dec, lc_44k_stereo, sizeof lc_44k_stereo, &error));
    array_clear(&pcm);
    CHECK(decode_append(dec, frame.items, frame.len, &pcm, &error));
    CHECK(pcm.len == 2 * 1024);
    array_free(&pcm);
    array_free(&frame);
    str_free(&error);
    aac_decoder_free(dec);
}

static void test_malformed(void) {
    AacDecoder *dec = aac_decoder_new();
    Str error = STR_INIT;
    PcmArray pcm = ARRAY_INIT;
    const uint8_t junk[] = {0xff, 0xff};
    CHECK(!decode_append(dec, junk, sizeof junk, &pcm, &error));  // not configured
    const uint8_t lc_44k_stereo[] = {0x12, 0x10};
    CHECK(configure(dec, lc_44k_stereo, sizeof lc_44k_stereo, &error));
    ByteArray frame = silent_mono_frame();
    array_resize(&frame, 1);  // cut off before END
    CHECK(!decode_append(dec, frame.items, frame.len, &pcm, &error) && error.len != 0);
    CHECK(!decode_append(dec, NULL, 0, &pcm, &error));
    // Random bytes must fail or decode, never crash.
    uint32_t seed = 12345;
    uint8_t noise[300];
    for (int round = 0; round < 2000; ++round) {
        for (size_t i = 0; i < sizeof noise; ++i) {
            seed = seed * 1103515245u + 12345u;
            noise[i] = (uint8_t)(seed >> 24);
        }
        decode_append(dec, noise, 1 + (size_t)(seed % sizeof noise), &pcm, &error);
    }
    CHECK(pcm.len % 2048 == 0);
    array_free(&frame);
    array_free(&pcm);
    str_free(&error);
    aac_decoder_free(dec);
}

// --- Test-only MP4 reading: the first sound track's ASC and samples. ----------

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

typedef struct {
    char type[5];
    size_t body, end;
} Box;
typedef ARRAY(Box) BoxArray;

typedef struct {
    const uint8_t *data;
    size_t size;
} File;

// The child boxes of [begin, end). The caller frees the returned list.
static BoxArray children(const File *f, size_t begin, size_t end) {
    BoxArray out = ARRAY_INIT;
    size_t pos = begin;
    while (pos + 8 <= end) {
        uint64_t size = be32(&f->data[pos]);
        size_t header = 8;
        if (size == 1 && pos + 16 <= end) {
            size = (uint64_t)be32(&f->data[pos + 8]) << 32 | be32(&f->data[pos + 12]);
            header = 16;
        } else if (size == 0) {
            size = end - pos;
        }
        if (size < header || pos + size > end) break;
        Box b;
        memcpy(b.type, &f->data[pos + 4], 4);
        b.type[4] = '\0';
        b.body = pos + header;
        b.end = pos + (size_t)size;
        array_push(&out, b);
        pos += (size_t)size;
    }
    return out;
}

static bool box_is(const Box *b, const char *type) { return memcmp(b->type, type, 4) == 0 && b->type[4] == '\0'; }

// The first box of `type` in `boxes`, copied to *out (callers often search a temporary list).
static bool find(const BoxArray *boxes, const char *type, Box *out) {
    for (size_t i = 0; i < boxes->len; ++i)
        if (box_is(&boxes->items[i], type)) {
            *out = boxes->items[i];
            return true;
        }
    return false;
}

// find() over the children of [begin, end), freeing the temporary list.
static bool find_child(const File *f, size_t begin, size_t end, const char *type, Box *out) {
    BoxArray kids = children(f, begin, end);
    const bool found = find(&kids, type, out);
    array_free(&kids);
    return found;
}

// An MPEG-4 descriptor's length (up to four 7-bit groups).
static size_t descriptor_length(const File *f, size_t *pos) {
    size_t len = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t b = f->data[(*pos)++];
        len = (len << 7) | (b & 0x7fu);
        if (!(b & 0x80u)) break;
    }
    return len;
}

typedef struct {
    size_t offset, size;
} Sample;
typedef ARRAY(Sample) SampleArray;

typedef struct {
    ByteArray asc;
    SampleArray samples;
} AacTrack;

static void push_sample(SampleArray *samples, size_t off, size_t size) {
    Sample s = {off, size};
    array_push(samples, s);
}

// Samples of a fragmented file (YouTube's audio-only streams): each moof's track runs.
static void read_fragments(const File *f, AacTrack *out) {
    BoxArray top = children(f, 0, f->size);
    for (size_t m = 0; m < top.len; ++m) {
        const Box moof = top.items[m];
        if (!box_is(&moof, "moof")) continue;
        BoxArray trafs = children(f, moof.body, moof.end);
        for (size_t t = 0; t < trafs.len; ++t) {
            const Box traf = trafs.items[t];
            if (!box_is(&traf, "traf")) continue;
            BoxArray tk = children(f, traf.body, traf.end);
            Box tfhd;
            if (!find(&tk, "tfhd", &tfhd)) {
                array_free(&tk);
                continue;
            }
            const uint32_t tf = be32(&f->data[tfhd.body]) & 0xffffffu;
            size_t p = tfhd.body + 8, base = moof.body - 8;
            if (tf & 0x1u) {
                base = (size_t)((uint64_t)be32(&f->data[p]) << 32 | be32(&f->data[p + 4]));
                p += 8;
            }
            if (tf & 0x2u) p += 4;
            if (tf & 0x8u) p += 4;
            const uint32_t default_size = (tf & 0x10u) ? be32(&f->data[p]) : 0;
            for (size_t r = 0; r < tk.len; ++r) {
                const Box trun = tk.items[r];
                if (!box_is(&trun, "trun")) continue;
                const uint32_t rf = be32(&f->data[trun.body]) & 0xffffffu, n = be32(&f->data[trun.body + 4]);
                size_t q = trun.body + 8, off = base;
                if (rf & 0x1u) {
                    off = base + (size_t)(int32_t)be32(&f->data[q]);
                    q += 4;
                }
                if (rf & 0x4u) q += 4;
                for (uint32_t i = 0; i < n; ++i) {
                    if (rf & 0x100u) q += 4;
                    size_t size = default_size;
                    if (rf & 0x200u) {
                        size = be32(&f->data[q]);
                        q += 4;
                    }
                    if (rf & 0x400u) q += 4;
                    if (rf & 0x800u) q += 4;
                    push_sample(&out->samples, off, size);
                    off += size;
                }
            }
            array_free(&tk);
        }
        array_free(&trafs);
    }
    array_free(&top);
}

// The sound track's ASC and samples from the stbl box `stbl_box`; false when malformed.
static bool read_stbl(const File *f, const Box *stbl_box, AacTrack *out) {
    BoxArray st = children(f, stbl_box->body, stbl_box->end);
    Box stsd, stsz, stsc, stco, co64;
    const bool has_stsd = find(&st, "stsd", &stsd), has_stsz = find(&st, "stsz", &stsz),
               has_stsc = find(&st, "stsc", &stsc);
    const bool has_stco = find(&st, "stco", &stco), has_co64 = find(&st, "co64", &co64);
    array_free(&st);
    if (!has_stsd || !has_stsz || !has_stsc || (!has_stco && !has_co64)) return false;
    // stsd -> mp4a (28-byte sample entry body) -> esds -> ES_Descriptor -> DecoderConfig -> DecoderSpecificInfo.
    Box mp4a, esds;
    if (!find_child(f, stsd.body + 8, stsd.end, "mp4a", &mp4a)) return false;
    if (!find_child(f, mp4a.body + 28, mp4a.end, "esds", &esds)) return false;
    size_t pos = esds.body + 4;
    if (f->data[pos++] != 0x03) return false;
    descriptor_length(f, &pos);
    const uint8_t es_flags = f->data[pos + 2];
    pos += 3;
    if (es_flags & 0x80u) pos += 2;
    if (es_flags & 0x40u) pos += 1 + f->data[pos];
    if (es_flags & 0x20u) pos += 2;
    if (f->data[pos++] != 0x04) return false;
    descriptor_length(f, &pos);
    pos += 13;
    if (f->data[pos++] != 0x05) return false;
    const size_t asc_len = descriptor_length(f, &pos);
    array_clear(&out->asc);
    array_reserve(&out->asc, asc_len);
    if (asc_len) memcpy(out->asc.items, &f->data[pos], asc_len);
    out->asc.len = asc_len;
    // Sample sizes, chunk offsets, and the sample-to-chunk runs joining them.
    const uint32_t fixed_size = be32(&f->data[stsz.body + 4]), count = be32(&f->data[stsz.body + 8]);
    SizeArray sizes = ARRAY_INIT;
    array_resize(&sizes, (size_t)count);
    for (uint32_t i = 0; i < count; ++i)
        sizes.items[i] = fixed_size ? fixed_size : be32(&f->data[stsz.body + 12 + 4 * i]);
    SizeArray chunks = ARRAY_INIT;
    if (has_stco) {
        for (uint32_t i = 0, n = be32(&f->data[stco.body + 4]); i < n; ++i)
            array_push(&chunks, (size_t)be32(&f->data[stco.body + 8 + 4 * i]));
    } else {
        for (uint32_t i = 0, n = be32(&f->data[co64.body + 4]); i < n; ++i)
            array_push(&chunks, (size_t)((uint64_t)be32(&f->data[co64.body + 8 + 8 * i]) << 32 |
                                         be32(&f->data[co64.body + 12 + 8 * i])));
    }
    // A fragmented file (YouTube's audio-only streams): the samples are
    // in each moof's track runs instead.
    if (count == 0) {
        read_fragments(f, out);
        array_free(&sizes);
        array_free(&chunks);
        return true;
    }
    const uint32_t runs = be32(&f->data[stsc.body + 4]);
    size_t sample = 0;
    for (uint32_t r = 0; r < runs; ++r) {
        const uint8_t *e = &f->data[stsc.body + 8 + 12 * r];
        const uint32_t first = be32(e), per_chunk = be32(e + 4);
        const uint32_t last = r + 1 < runs ? be32(e + 12) : (uint32_t)chunks.len + 1;
        for (uint32_t c = first; c < last && c <= chunks.len; ++c) {
            size_t off = chunks.items[c - 1];
            for (uint32_t s = 0; s < per_chunk && sample < sizes.len; ++s, ++sample) {
                push_sample(&out->samples, off, sizes.items[sample]);
                off += sizes.items[sample];
            }
        }
    }
    array_free(&sizes);
    array_free(&chunks);
    return true;
}

static bool read_aac_track(const File *f, AacTrack *out) {
    Box moov;
    if (!find_child(f, 0, f->size, "moov", &moov)) return false;
    BoxArray traks = children(f, moov.body, moov.end);
    bool result = false;
    for (size_t i = 0; i < traks.len; ++i) {
        const Box trak = traks.items[i];
        if (!box_is(&trak, "trak")) continue;
        Box mdia;
        if (!find_child(f, trak.body, trak.end, "mdia", &mdia)) continue;
        BoxArray mdia_kids = children(f, mdia.body, mdia.end);
        Box hdlr, minf, stbl;
        const bool has_hdlr = find(&mdia_kids, "hdlr", &hdlr);
        const bool has_minf = find(&mdia_kids, "minf", &minf);
        array_free(&mdia_kids);
        if (!has_hdlr || memcmp(&f->data[hdlr.body + 8], "soun", 4) != 0) continue;
        const bool has_stbl = has_minf && find_child(f, minf.body, minf.end, "stbl", &stbl);
        result = has_stbl && read_stbl(f, &stbl, out);
        break;
    }
    array_free(&traks);
    return result;
}

static double now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void test_file(const char *path, const char *pcm_out) {
    Str contents = STR_INIT;
    if (!fs_read_file(path, &contents)) {
        printf("aac_decoder_test: %s not found, skipping the file decode\n", path);
        str_free(&contents);
        return;
    }
    const File f = {(const uint8_t *)contents.ptr, contents.len};
    AacTrack track = {ARRAY_INIT, ARRAY_INIT};
    CHECK(read_aac_track(&f, &track));
    AacDecoder *dec = aac_decoder_new();
    Str error = STR_INIT;
    CHECK(configure(dec, track.asc.items, track.asc.len, &error));
    PcmArray pcm = ARRAY_INIT;
    array_reserve(&pcm, track.samples.len * 1024 * (size_t)aac_decoder_channels(dec));
    int failures = 0;
    const double t0 = now_ms();
    for (size_t i = 0; i < track.samples.len; ++i) {
        const size_t off = track.samples.items[i].offset, size = track.samples.items[i].size;
        if (off + size > f.size || !decode_append(dec, &f.data[off], size, &pcm, &error)) {
            if (failures++ == 0) fprintf(stderr, "first failure: %s\n", str_cstr(&error));
        }
    }
    const double ms = now_ms() - t0;
    printf("aac_decoder_test: %zu access units, %d Hz x %d, %d failed, %.0f ms\n", track.samples.len,
           aac_decoder_sample_rate(dec), aac_decoder_channels(dec), failures, ms);
    CHECK(failures == 0);
    if (pcm_out) {
        FILE *o = fopen(pcm_out, "wb");
        if (o) {
            if (pcm.len) fwrite(pcm.items, sizeof(int16_t), pcm.len, o);
            fclose(o);
        }
    }
    array_free(&pcm);
    str_free(&error);
    aac_decoder_free(dec);
    array_free(&track.asc);
    array_free(&track.samples);
    str_free(&contents);
}

int main(int argc, char **argv) {
    test_tables();
    test_configure();
    test_silent_frame();
    test_malformed();
    if (argc > 1) test_file(argv[1], argc > 2 ? argv[2] : NULL);
    printf("aac_decoder_test: all checks passed\n");
    return 0;
}
