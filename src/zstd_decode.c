// In-house Zstandard decoder (RFC 8878). See zstd_decode.h.
//
// Structure follows the RFC section by section: frames -> blocks ->
// (literals section, sequences section) -> sequence execution. Bitstreams
// are read through two small readers: ForwardBits for FSE table
// descriptions (little-endian, LSB first) and BackwardBits for the
// Huffman and FSE payload streams (read from the end, starting just
// below the final byte's highest set bit). BackwardBits tracks a signed
// bit position so "read past the beginning" (which the format uses to
// terminate the Huffman-weights stream) is just pos < 0.

#include "zstd_decode.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

#define FRAME_MAGIC 0xFD2FB528u
#define SKIPPABLE_MAGIC_MASK 0xFFFFFFF0u
#define SKIPPABLE_MAGIC 0x184D2A50u
#define MAX_BLOCK_SIZE ((size_t)128 * 1024)

static uint32_t read32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read64(const unsigned char *p) { return (uint64_t)read32(p) | ((uint64_t)read32(p + 4) << 32); }

// std::bit_width(v) - 1: the index of the highest set bit, -1 for 0.
static int high_bit(uint32_t v) {
    int b = -1;
    while (v) {
        v >>= 1;
        b++;
    }
    return b;
}

// Little-endian bit reader used for FSE table descriptions. Reads past the
// end return zero bits; callers check `bitpos` against the size afterward.
typedef struct ForwardBits {
    const unsigned char *p;
    size_t len;
    size_t bitpos;
} ForwardBits;

static uint32_t fb_peek(const ForwardBits *b, int n) {
    uint64_t v = 0;
    const size_t byte = b->bitpos >> 3;
    for (size_t i = 0; i < 5 && byte + i < b->len; i++) v |= (uint64_t)b->p[byte + i] << (8 * i);
    v >>= (b->bitpos & 7);
    return (uint32_t)(v & (((uint64_t)1 << n) - 1));
}

static void fb_skip(ForwardBits *b, int n) { b->bitpos += (size_t)n; }

static uint32_t fb_read(ForwardBits *b, int n) {
    const uint32_t v = fb_peek(b, n);
    fb_skip(b, n);
    return v;
}

// Reverse bitstream (RFC 8878 4.1): the last byte's highest set bit is a
// marker; data bits precede it and are consumed from the end toward the
// start. A read of n bits returns bits [pos-n, pos) with bit pos-1 most
// significant; bits before the stream start read as zero.
typedef struct BackwardBits {
    const unsigned char *p;
    size_t len;
    int64_t pos;
} BackwardBits;

static bool bb_init(BackwardBits *b, const unsigned char *data, size_t n) {
    b->p = data;
    b->len = n;
    b->pos = 0;
    if (n == 0) return false;
    const unsigned char last = data[n - 1];
    if (last == 0) return false;
    b->pos = (int64_t)((n - 1) * 8) + high_bit(last);
    return true;
}

// Bits [start, start+n), n <= 56, zero outside the buffer.
static uint64_t bb_extract(const BackwardBits *b, int64_t start, int n) {
    if (n <= 0) return 0;
    if (start < 0) {
        if (start + n <= 0) return 0;
        const int shift = (int)-start;
        return bb_extract(b, 0, n - shift) << shift;
    }
    const size_t byte = (size_t)(start >> 3);
    uint64_t v;
    if (byte + 8 <= b->len) {
        v = read64(b->p + byte);
    } else {
        v = 0;
        for (size_t i = 0; i < 8 && byte + i < b->len; i++) v |= (uint64_t)b->p[byte + i] << (8 * i);
    }
    v >>= (start & 7);
    return v & (((uint64_t)1 << n) - 1);
}

static uint64_t bb_read(BackwardBits *b, int n) {
    if (n == 0) return 0;
    b->pos -= n;
    return bb_extract(b, b->pos, n);
}

static uint64_t bb_peek(const BackwardBits *b, int n) { return bb_extract(b, b->pos - n, n); }
static void bb_skip(BackwardBits *b, int n) { b->pos -= n; }

typedef struct FseEntry {
    uint16_t symbol;
    uint8_t nb_bits;
    uint16_t baseline;
} FseEntry;

#define FSE_MAX_SIZE 512  // accuracy <= 9

typedef struct FseTable {
    FseEntry entries[FSE_MAX_SIZE];
    int accuracy;
    bool valid;
} FseTable;

static bool build_fse_table(const int16_t *norm, size_t nnorm, int accuracy, FseTable *out) {
    const size_t size = (size_t)1 << accuracy;
    memset(out->entries, 0, size * sizeof out->entries[0]);
    out->accuracy = accuracy;
    out->valid = false;
    uint32_t next[256];
    size_t high = size - 1;
    for (size_t s = 0; s < nnorm; s++) {
        if (norm[s] == -1) {
            out->entries[high].symbol = (uint16_t)s;
            if (high == 0) return false;
            high--;
            next[s] = 1;
        } else {
            next[s] = (uint32_t)(norm[s] > 0 ? norm[s] : 0);
        }
    }
    const size_t step = (size >> 1) + (size >> 3) + 3;
    const size_t mask = size - 1;
    size_t pos = 0;
    for (size_t s = 0; s < nnorm; s++) {
        for (int i = 0; i < norm[s]; i++) {
            out->entries[pos].symbol = (uint16_t)s;
            do {
                pos = (pos + step) & mask;
            } while (pos > high);
        }
    }
    if (pos != 0) return false;
    for (size_t u = 0; u < size; u++) {
        const uint16_t s = out->entries[u].symbol;
        const uint32_t ns = next[s]++;
        if (ns == 0) return false;
        const int nb = accuracy - high_bit(ns);
        if (nb < 0) return false;
        out->entries[u].nb_bits = (uint8_t)nb;
        out->entries[u].baseline = (uint16_t)((ns << nb) - size);
    }
    out->valid = true;
    return true;
}

static void build_rle_table(uint16_t symbol, FseTable *out) {
    out->entries[0].symbol = symbol;
    out->entries[0].nb_bits = 0;
    out->entries[0].baseline = 0;
    out->accuracy = 0;
    out->valid = true;
}

// RFC 8878 4.1.1: FSE table description. `max_symbol` is the largest
// symbol value allowed.
static bool read_fse_description(const unsigned char *p, size_t len, int max_symbol, int max_accuracy, FseTable *out,
                                 size_t *consumed) {
    if (len == 0) return false;
    ForwardBits br = {p, len, 0};
    const int accuracy = (int)fb_read(&br, 4) + 5;
    if (accuracy > max_accuracy) return false;
    int32_t remaining = ((int32_t)1 << accuracy) + 1;
    int32_t threshold = (int32_t)1 << accuracy;
    int nb_bits = accuracy + 1;
    int16_t norm[256];
    memset(norm, 0, sizeof norm);
    int s = 0;
    while (remaining > 1 && s <= max_symbol) {
        const int32_t max = (2 * threshold - 1) - remaining;
        int32_t count;
        const int32_t low = (int32_t)fb_peek(&br, nb_bits - 1);
        if (low < max) {
            count = low;
            fb_skip(&br, nb_bits - 1);
        } else {
            count = (int32_t)fb_peek(&br, nb_bits);
            if (count >= threshold) count -= max;
            fb_skip(&br, nb_bits);
        }
        count -= 1;
        remaining -= count < 0 ? -count : count;
        norm[s] = (int16_t)count;
        s++;
        if (count == 0) {
            for (;;) {
                const uint32_t r = fb_read(&br, 2);
                s += (int)r;
                if (s > max_symbol + 1) return false;
                if (r != 3) break;
            }
        }
        if (remaining < 1) return false;
        while (remaining < threshold) {
            nb_bits--;
            threshold >>= 1;
        }
        if (br.bitpos > len * 8) return false;
    }
    if (remaining != 1) return false;
    *consumed = (br.bitpos + 7) / 8;
    if (*consumed > len) return false;
    return build_fse_table(norm, (size_t)s, accuracy, out);
}

#define HUF_MAX_SIZE 2048  // max_bits <= 11

typedef struct HufTable {
    uint16_t entries[HUF_MAX_SIZE];  // symbol | (nb_bits << 8)
    int max_bits;
    bool valid;
} HufTable;

static bool build_huf_table(const uint8_t *weights, size_t nweights, HufTable *out) {
    uint32_t total = 0;
    for (size_t i = 0; i < nweights; i++) {
        if (weights[i] > 11) return false;
        if (weights[i] > 0) total += (uint32_t)1 << (weights[i] - 1);
    }
    if (total == 0) return false;
    const int max_bits = high_bit(total) + 1;
    const uint32_t rest = ((uint32_t)1 << max_bits) - total;
    if (rest == 0 || (rest & (rest - 1)) != 0) return false;
    uint8_t w[257];
    memcpy(w, weights, nweights);
    w[nweights] = (uint8_t)(high_bit(rest) + 1);
    const size_t nw = nweights + 1;
    if (max_bits > 11 || nw > 256) return false;
    out->max_bits = max_bits;
    const size_t table_size = (size_t)1 << max_bits;
    memset(out->entries, 0, table_size * sizeof out->entries[0]);
    size_t pos = 0;
    for (int weight = 1; weight <= max_bits; weight++) {
        const size_t span = (size_t)1 << (weight - 1);
        const uint16_t nb = (uint16_t)(max_bits + 1 - weight);
        for (size_t s = 0; s < nw; s++) {
            if (w[s] != weight) continue;
            if (pos + span > table_size) return false;
            for (size_t i = 0; i < span; i++) out->entries[pos + i] = (uint16_t)(s | ((size_t)nb << 8));
            pos += span;
        }
    }
    if (pos != table_size) return false;
    out->valid = true;
    return true;
}

// RFC 8878 4.2.1: Huffman tree description.
static bool read_huffman_tree(const unsigned char *p, size_t len, HufTable *out, size_t *consumed) {
    if (len == 0) return false;
    const unsigned header = p[0];
    uint8_t weights[256];
    size_t nweights = 0;
    if (header >= 128) {
        const size_t n = header - 127;
        const size_t bytes = (n + 1) / 2;
        if (1 + bytes > len) return false;
        for (size_t i = 0; i < n; i++) {
            const unsigned char b = p[1 + i / 2];
            weights[nweights++] = (uint8_t)((i % 2 == 0) ? (b >> 4) : (b & 15));
        }
        *consumed = 1 + bytes;
    } else {
        const size_t csize = header;
        if (csize == 0 || 1 + csize > len) return false;
        const unsigned char *q = p + 1;
        FseTable *ft = (FseTable *)xmalloc(sizeof *ft);
        size_t desc = 0;
        BackwardBits br;
        bool ok = read_fse_description(q, csize, 255, 6, ft, &desc) && desc < csize && bb_init(&br, q + desc, csize - desc);
        if (ok) {
            uint32_t s1 = (uint32_t)bb_read(&br, ft->accuracy);
            uint32_t s2 = (uint32_t)bb_read(&br, ft->accuracy);
            for (;;) {
                if (nweights >= 255) {
                    ok = false;
                    break;
                }
                const FseEntry e1 = ft->entries[s1];
                weights[nweights++] = (uint8_t)e1.symbol;
                s1 = e1.baseline + (uint32_t)bb_read(&br, e1.nb_bits);
                if (br.pos < 0) {
                    weights[nweights++] = (uint8_t)ft->entries[s2].symbol;
                    break;
                }
                if (nweights >= 255) {
                    ok = false;
                    break;
                }
                const FseEntry e2 = ft->entries[s2];
                weights[nweights++] = (uint8_t)e2.symbol;
                s2 = e2.baseline + (uint32_t)bb_read(&br, e2.nb_bits);
                if (br.pos < 0) {
                    weights[nweights++] = (uint8_t)ft->entries[s1].symbol;
                    break;
                }
            }
        }
        free(ft);
        if (!ok) return false;
        *consumed = 1 + csize;
    }
    return build_huf_table(weights, nweights, out);
}

static bool decode_huf_stream(const HufTable *t, const unsigned char *p, size_t len, unsigned char *out, size_t count) {
    BackwardBits br;
    if (!bb_init(&br, p, len)) return false;
    const int mb = t->max_bits;
    for (size_t i = 0; i < count; i++) {
        const uint16_t e = t->entries[(size_t)bb_peek(&br, mb)];
        out[i] = (unsigned char)(e & 0xFF);
        bb_skip(&br, e >> 8);
    }
    return br.pos == 0;
}

// Sequence code tables (RFC 8878 3.1.1.3.2.1).
static const uint32_t kLLBase[36] = {0,  1,  2,   3,   4,   5,    6,    7,    8,    9,     10,    11,
                                     12, 13, 14,  15,  16,  18,   20,   22,   24,   28,    32,    40,
                                     48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
static const uint8_t kLLBits[36] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  1,  1,
                                    1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const uint32_t kMLBase[53] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  12,  13,  14,   15,   16,   17,    18,    19,   20,
                                     21, 22, 23, 24, 25, 26, 27, 28, 29,  30,  31,  32,   33,   34,   35,    37,    39,   41,
                                     43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
static const uint8_t kMLBits[53] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0,  0, 0,
                                    0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const int16_t kLLDefault[36] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2,  2,  2,
                                       2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
static const int16_t kMLDefault[53] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1, 1,
                                       1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
static const int16_t kOFDefault[29] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1,
                                       1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

typedef struct FrameState {
    HufTable huf;
    FseTable ll, of, ml;
    uint64_t rep[3];
    size_t frame_start;
} FrameState;

typedef struct Decoder {
    Str *out;
    Str *error;
    size_t max_output;
    unsigned char *literals;
    size_t literals_len, literals_cap;
} Decoder;

static bool fail(Decoder *d, const char *msg) {
    if (d->error) {
        str_set(d->error, SV_LIT("zstd: "));
        str_append_cstr(d->error, msg);
    }
    return false;
}

static bool check_growth(Decoder *d, size_t extra) {
    if (d->max_output != 0 && d->out->len + extra > d->max_output) return fail(d, "output exceeds size limit");
    return true;
}

static void literals_resize(Decoder *d, size_t n) {
    if (n > d->literals_cap) {
        d->literals = (unsigned char *)xrealloc(d->literals, n);
        d->literals_cap = n;
    }
    d->literals_len = n;
}

static bool decode_literals(Decoder *d, const unsigned char *p, size_t len, FrameState *fs, size_t *consumed) {
    if (len == 0) return fail(d, "truncated literals header");
    const unsigned b0 = p[0];
    const unsigned type = b0 & 3;
    const unsigned sf = (b0 >> 2) & 3;
    if (type == 0 || type == 1) {
        size_t regen, hdr;
        if (sf == 0 || sf == 2) {
            regen = b0 >> 3;
            hdr = 1;
        } else if (sf == 1) {
            if (len < 2) return fail(d, "truncated literals header");
            regen = (b0 >> 4) | ((size_t)p[1] << 4);
            hdr = 2;
        } else {
            if (len < 3) return fail(d, "truncated literals header");
            regen = (b0 >> 4) | ((size_t)p[1] << 4) | ((size_t)p[2] << 12);
            hdr = 3;
        }
        if (regen > MAX_BLOCK_SIZE) return fail(d, "literals too large");
        if (type == 0) {
            if (hdr + regen > len) return fail(d, "truncated raw literals");
            literals_resize(d, regen);
            if (regen) memcpy(d->literals, p + hdr, regen);
            *consumed = hdr + regen;
        } else {
            if (hdr + 1 > len) return fail(d, "truncated RLE literals");
            literals_resize(d, regen);
            if (regen) memset(d->literals, p[hdr], regen);
            *consumed = hdr + 1;
        }
        return true;
    }
    size_t regen, csize, hdr;
    int streams;
    if (sf <= 1) {
        if (len < 3) return fail(d, "truncated literals header");
        const uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
        regen = (v >> 4) & 0x3FF;
        csize = (v >> 14) & 0x3FF;
        hdr = 3;
        streams = sf == 0 ? 1 : 4;
    } else if (sf == 2) {
        if (len < 4) return fail(d, "truncated literals header");
        const uint32_t v = read32(p);
        regen = (v >> 4) & 0x3FFF;
        csize = (v >> 18) & 0x3FFF;
        hdr = 4;
        streams = 4;
    } else {
        if (len < 5) return fail(d, "truncated literals header");
        const uint64_t v = (uint64_t)read32(p) | ((uint64_t)p[4] << 32);
        regen = (size_t)((v >> 4) & 0x3FFFF);
        csize = (size_t)((v >> 22) & 0x3FFFF);
        hdr = 5;
        streams = 4;
    }
    if (regen > MAX_BLOCK_SIZE) return fail(d, "literals too large");
    if (hdr + csize > len) return fail(d, "truncated compressed literals");
    const unsigned char *q = p + hdr;
    size_t qlen = csize;
    if (type == 2) {
        size_t tree = 0;
        if (!read_huffman_tree(q, qlen, &fs->huf, &tree)) return fail(d, "bad Huffman tree");
        q += tree;
        qlen -= tree;
    } else if (!fs->huf.valid) {
        return fail(d, "treeless literals without a previous Huffman table");
    }
    literals_resize(d, regen);
    if (streams == 1) {
        if (!decode_huf_stream(&fs->huf, q, qlen, d->literals, regen)) return fail(d, "bad Huffman stream");
    } else {
        if (qlen < 6) return fail(d, "truncated jump table");
        const size_t s1 = (size_t)q[0] | ((size_t)q[1] << 8);
        const size_t s2 = (size_t)q[2] | ((size_t)q[3] << 8);
        const size_t s3 = (size_t)q[4] | ((size_t)q[5] << 8);
        if (6 + s1 + s2 + s3 > qlen) return fail(d, "bad jump table");
        const size_t s4 = qlen - 6 - s1 - s2 - s3;
        const size_t seg = (regen + 3) / 4;
        if (seg * 3 > regen) return fail(d, "bad 4-stream literal size");
        const unsigned char *dd = q + 6;
        unsigned char *o = d->literals;
        if (!decode_huf_stream(&fs->huf, dd, s1, o, seg) || !decode_huf_stream(&fs->huf, dd + s1, s2, o + seg, seg) ||
            !decode_huf_stream(&fs->huf, dd + s1 + s2, s3, o + 2 * seg, seg) ||
            !decode_huf_stream(&fs->huf, dd + s1 + s2 + s3, s4, o + 3 * seg, regen - 3 * seg)) {
            return fail(d, "bad Huffman stream");
        }
    }
    *consumed = hdr + csize;
    return true;
}

static bool read_table(Decoder *d, unsigned mode, const unsigned char *p, size_t len, size_t *pos, int max_symbol,
                       int max_accuracy, const int16_t *def, size_t def_count, int def_accuracy, FseTable *table) {
    switch (mode) {
    case 0:
        if (!build_fse_table(def, def_count, def_accuracy, table)) return fail(d, "bad predefined table");
        return true;
    case 1:
        if (*pos >= len) return fail(d, "truncated RLE table");
        if (p[*pos] > max_symbol) return fail(d, "bad RLE symbol");
        build_rle_table(p[*pos], table);
        (*pos)++;
        return true;
    case 2: {
        size_t used = 0;
        if (!read_fse_description(p + *pos, len - *pos, max_symbol, max_accuracy, table, &used))
            return fail(d, "bad FSE table");
        *pos += used;
        return true;
    }
    default:
        if (!table->valid) return fail(d, "repeat table mode without a previous table");
        return true;
    }
}

static bool decode_block(Decoder *d, const unsigned char *p, size_t len, FrameState *fs) {
    size_t lit_used = 0;
    if (!decode_literals(d, p, len, fs, &lit_used)) return false;
    size_t pos = lit_used;
    if (pos >= len) return fail(d, "truncated sequences header");
    size_t nb_seq = p[pos];
    if (nb_seq < 128) {
        pos += 1;
    } else if (nb_seq < 255) {
        if (pos + 2 > len) return fail(d, "truncated sequences header");
        nb_seq = ((nb_seq - 128) << 8) + p[pos + 1];
        pos += 2;
    } else {
        if (pos + 3 > len) return fail(d, "truncated sequences header");
        nb_seq = (size_t)p[pos + 1] + ((size_t)p[pos + 2] << 8) + 0x7F00;
        pos += 3;
    }
    size_t lit_pos = 0;
    if (nb_seq > 0) {
        if (pos >= len) return fail(d, "truncated sequences header");
        const unsigned modes = p[pos++];
        if (modes & 3) return fail(d, "reserved sequence mode bits set");
        if (!read_table(d, (modes >> 6) & 3, p, len, &pos, 35, 9, kLLDefault, 36, 6, &fs->ll)) return false;
        if (!read_table(d, (modes >> 4) & 3, p, len, &pos, 31, 8, kOFDefault, 29, 5, &fs->of)) return false;
        if (!read_table(d, (modes >> 2) & 3, p, len, &pos, 52, 9, kMLDefault, 53, 6, &fs->ml)) return false;
        BackwardBits br;
        if (pos >= len || !bb_init(&br, p + pos, len - pos)) return fail(d, "bad sequence bitstream");
        uint32_t ll_state = (uint32_t)bb_read(&br, fs->ll.accuracy);
        uint32_t of_state = (uint32_t)bb_read(&br, fs->of.accuracy);
        uint32_t ml_state = (uint32_t)bb_read(&br, fs->ml.accuracy);
        for (size_t i = 0; i < nb_seq; i++) {
            const FseEntry lle = fs->ll.entries[ll_state];
            const FseEntry ofe = fs->of.entries[of_state];
            const FseEntry mle = fs->ml.entries[ml_state];
            const uint32_t of_code = ofe.symbol;
            if (of_code > 31) return fail(d, "bad offset code");
            if (mle.symbol >= 53 || lle.symbol >= 36) return fail(d, "bad length code");
            const uint64_t of_value = ((uint64_t)1 << of_code) + bb_read(&br, (int)of_code);
            const size_t ml = kMLBase[mle.symbol] + (size_t)bb_read(&br, kMLBits[mle.symbol]);
            const size_t ll = kLLBase[lle.symbol] + (size_t)bb_read(&br, kLLBits[lle.symbol]);
            uint64_t offset;
            if (of_value > 3) {
                offset = of_value - 3;
                fs->rep[2] = fs->rep[1];
                fs->rep[1] = fs->rep[0];
                fs->rep[0] = offset;
            } else {
                const uint64_t idx = of_value - 1 + (ll == 0 ? 1 : 0);
                if (idx == 0) {
                    offset = fs->rep[0];
                } else {
                    offset = idx == 3 ? fs->rep[0] - 1 : fs->rep[idx];
                    if (idx > 1) fs->rep[2] = fs->rep[1];
                    fs->rep[1] = fs->rep[0];
                    fs->rep[0] = offset;
                }
            }
            if (i + 1 < nb_seq) {
                ll_state = lle.baseline + (uint32_t)bb_read(&br, lle.nb_bits);
                ml_state = mle.baseline + (uint32_t)bb_read(&br, mle.nb_bits);
                of_state = ofe.baseline + (uint32_t)bb_read(&br, ofe.nb_bits);
            }
            // Execute.
            if (lit_pos + ll > d->literals_len) return fail(d, "sequence literal length out of range");
            if (!check_growth(d, ll + ml)) return false;
            str_append_n(d->out, (const char *)d->literals + lit_pos, ll);
            lit_pos += ll;
            const size_t produced = d->out->len - fs->frame_start;
            if (offset == 0 || offset > produced) return fail(d, "match offset out of range");
            const size_t off = (size_t)offset;
            const size_t base = d->out->len;
            str_reserve(d->out, base + ml);
            char *o = d->out->ptr;
            if (off >= ml) {
                memcpy(o + base, o + base - off, ml);
            } else {
                for (size_t k = 0; k < ml; k++) o[base + k] = o[base + k - off];
            }
            d->out->len = base + ml;
            d->out->ptr[d->out->len] = '\0';
        }
        if (br.pos != 0) return fail(d, "sequence bitstream not fully consumed");
    } else if (pos != len) {
        return fail(d, "trailing bytes after empty sequences section");
    }
    const size_t rest = d->literals_len - lit_pos;
    if (!check_growth(d, rest)) return false;
    str_append_n(d->out, (const char *)d->literals + lit_pos, rest);
    return true;
}

static bool decode_frame(Decoder *d, const unsigned char *p, size_t len, size_t *consumed, FrameState *fs) {
    if (len < 6) return fail(d, "truncated frame header");
    const unsigned fhd = p[4];
    const unsigned fcs_flag = fhd >> 6;
    const bool single = (fhd >> 5) & 1;
    const bool has_checksum = (fhd >> 2) & 1;
    const unsigned did_flag = fhd & 3;
    if (fhd & 8) return fail(d, "reserved frame header bit set");
    size_t pos = 5;
    if (!single) pos++;  // Window_Descriptor; we keep the whole output, so the window never limits us
    static const size_t kDidSize[4] = {0, 1, 2, 4};
    const size_t did_size = kDidSize[did_flag];
    if (pos + did_size > len) return fail(d, "truncated frame header");
    uint32_t dict_id = 0;
    for (size_t i = 0; i < did_size; i++) dict_id |= (uint32_t)p[pos + i] << (8 * i);
    pos += did_size;
    if (dict_id != 0) return fail(d, "frames that need a dictionary are not supported");
    const size_t fcs_size = fcs_flag == 0 ? (single ? 1 : 0) : ((size_t)1 << fcs_flag);
    if (pos + fcs_size > len) return fail(d, "truncated frame header");
    const bool has_fcs = fcs_size > 0;
    uint64_t fcs = 0;
    for (size_t i = 0; i < fcs_size; i++) fcs |= (uint64_t)p[pos + i] << (8 * i);
    if (fcs_size == 2) fcs += 256;
    pos += fcs_size;
    // A fresh frame state (the C++ made a new FrameState per frame).
    memset(fs, 0, sizeof *fs);
    fs->rep[0] = 1;
    fs->rep[1] = 4;
    fs->rep[2] = 8;
    fs->frame_start = d->out->len;
    if (has_fcs && (d->max_output == 0 || fcs <= d->max_output) && fcs < ((uint64_t)1 << 32))
        str_reserve(d->out, d->out->len + (size_t)fcs);
    for (;;) {
        if (pos + 3 > len) return fail(d, "truncated block header");
        const uint32_t bh = (uint32_t)p[pos] | ((uint32_t)p[pos + 1] << 8) | ((uint32_t)p[pos + 2] << 16);
        pos += 3;
        const bool last = bh & 1;
        const unsigned type = (bh >> 1) & 3;
        const size_t size = bh >> 3;
        if (type == 0) {
            if (pos + size > len) return fail(d, "truncated raw block");
            if (!check_growth(d, size)) return false;
            str_append_n(d->out, (const char *)p + pos, size);
            pos += size;
        } else if (type == 1) {
            if (pos + 1 > len) return fail(d, "truncated RLE block");
            if (size > MAX_BLOCK_SIZE) return fail(d, "RLE block too large");
            if (!check_growth(d, size)) return false;
            str_reserve(d->out, d->out->len + size);
            memset(d->out->ptr + d->out->len, p[pos], size);
            d->out->len += size;
            d->out->ptr[d->out->len] = '\0';
            pos += 1;
        } else if (type == 2) {
            if (pos + size > len) return fail(d, "truncated compressed block");
            if (size > MAX_BLOCK_SIZE) return fail(d, "compressed block too large");
            if (!decode_block(d, p + pos, size, fs)) return false;
            pos += size;
        } else {
            return fail(d, "reserved block type");
        }
        if (last) break;
    }
    const size_t produced = d->out->len - fs->frame_start;
    if (has_fcs && produced != fcs) return fail(d, "frame content size mismatch");
    if (has_checksum) {
        if (pos + 4 > len) return fail(d, "truncated checksum");
        const uint32_t want = read32(p + pos);
        const uint32_t got = (uint32_t)zstd_xxh64((const unsigned char *)str_cstr(d->out) + fs->frame_start, produced, 0);
        if (want != got) return fail(d, "content checksum mismatch");
        pos += 4;
    }
    *consumed = pos;
    return true;
}

static uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

#define P1 11400714785074694791ull
#define P2 14029467366897019727ull
#define P3 1609587929392839161ull
#define P4 9650029242287828579ull
#define P5 2870177450012600261ull

static uint64_t xx_round(uint64_t acc, uint64_t input) {
    acc += input * P2;
    acc = rotl(acc, 31);
    return acc * P1;
}

static uint64_t xx_merge(uint64_t acc, uint64_t val) {
    acc ^= xx_round(0, val);
    return acc * P1 + P4;
}

uint64_t zstd_xxh64(const unsigned char *data, size_t len, uint64_t seed) {
    const unsigned char *p = data;
    const unsigned char *end = data + len;
    uint64_t h;
    if (len >= 32) {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        while ((size_t)(end - p) >= 32) {
            v1 = xx_round(v1, read64(p));
            v2 = xx_round(v2, read64(p + 8));
            v3 = xx_round(v3, read64(p + 16));
            v4 = xx_round(v4, read64(p + 24));
            p += 32;
        }
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = xx_merge(h, v1);
        h = xx_merge(h, v2);
        h = xx_merge(h, v3);
        h = xx_merge(h, v4);
    } else {
        h = seed + P5;
    }
    h += (uint64_t)len;
    while ((size_t)(end - p) >= 8) {
        h ^= xx_round(0, read64(p));
        h = rotl(h, 27) * P1 + P4;
        p += 8;
    }
    if ((size_t)(end - p) >= 4) {
        h ^= (uint64_t)read32(p) * P1;
        h = rotl(h, 23) * P2 + P3;
        p += 4;
    }
    while (p < end) {
        h ^= (uint64_t)*p * P5;
        h = rotl(h, 11) * P1;
        p++;
    }
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return h;
}

bool zstd_looks_like(const unsigned char *data, size_t len) {
    if (len < 4) return false;
    const uint32_t m = read32(data);
    return m == FRAME_MAGIC || (m & SKIPPABLE_MAGIC_MASK) == SKIPPABLE_MAGIC;
}

bool zstd_decompress(const unsigned char *data, size_t len, Str *out, Str *error, size_t max_output) {
    Decoder d = {out, error, max_output, NULL, 0, 0};
    FrameState *fs = (FrameState *)xmalloc(sizeof *fs);  // ~8 KB of tables: off the stack
    size_t pos = 0;
    bool ok = true;
    if (len == 0) ok = fail(&d, "empty input");
    while (ok && pos < len) {
        if (len - pos < 4) {
            ok = fail(&d, "trailing garbage");
            break;
        }
        const uint32_t magic = read32(data + pos);
        if ((magic & SKIPPABLE_MAGIC_MASK) == SKIPPABLE_MAGIC) {
            if (len - pos < 8) {
                ok = fail(&d, "truncated skippable frame");
                break;
            }
            const uint64_t size = read32(data + pos + 4);
            if (size > len - pos - 8) {
                ok = fail(&d, "truncated skippable frame");
                break;
            }
            pos += 8 + (size_t)size;
            continue;
        }
        if (magic != FRAME_MAGIC) {
            ok = fail(&d, "bad frame magic");
            break;
        }
        size_t used = 0;
        if (!decode_frame(&d, data + pos, len - pos, &used, fs)) {
            ok = false;
            break;
        }
        pos += used;
    }
    free(fs);
    free(d.literals);
    return ok;
}
