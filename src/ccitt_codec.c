#include "ccitt_codec.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"

// --- the T.4 run-length code tables ----------------------------------
//
// Written out as (code bits, bit count, run length) triples straight
// from T.4 Tables 1-3 rather than generated, because there is no
// pattern to generate them from: they are a hand-assigned Huffman
// code. `bits` holds the code right-aligned, so `len` says how many
// of its low bits are the code.
typedef struct RunCode {
    unsigned short bits;
    unsigned char len;
    short run;
} RunCode;

static const RunCode kWhiteTerm[] = {
    {0x35, 8, 0},   {0x07, 6, 1},   {0x07, 4, 2},   {0x08, 4, 3},   {0x0B, 4, 4},   {0x0C, 4, 5},
    {0x0E, 4, 6},   {0x0F, 4, 7},   {0x13, 5, 8},   {0x14, 5, 9},   {0x07, 5, 10},  {0x08, 5, 11},
    {0x08, 6, 12},  {0x03, 6, 13},  {0x34, 6, 14},  {0x35, 6, 15},  {0x2A, 6, 16},  {0x2B, 6, 17},
    {0x27, 7, 18},  {0x0C, 7, 19},  {0x08, 7, 20},  {0x17, 7, 21},  {0x03, 7, 22},  {0x04, 7, 23},
    {0x28, 7, 24},  {0x2B, 7, 25},  {0x13, 7, 26},  {0x24, 7, 27},  {0x18, 7, 28},  {0x02, 8, 29},
    {0x03, 8, 30},  {0x1A, 8, 31},  {0x1B, 8, 32},  {0x12, 8, 33},  {0x13, 8, 34},  {0x14, 8, 35},
    {0x15, 8, 36},  {0x16, 8, 37},  {0x17, 8, 38},  {0x28, 8, 39},  {0x29, 8, 40},  {0x2A, 8, 41},
    {0x2B, 8, 42},  {0x2C, 8, 43},  {0x2D, 8, 44},  {0x04, 8, 45},  {0x05, 8, 46},  {0x0A, 8, 47},
    {0x0B, 8, 48},  {0x52, 8, 49},  {0x53, 8, 50},  {0x54, 8, 51},  {0x55, 8, 52},  {0x24, 8, 53},
    {0x25, 8, 54},  {0x58, 8, 55},  {0x59, 8, 56},  {0x5A, 8, 57},  {0x5B, 8, 58},  {0x4A, 8, 59},
    {0x4B, 8, 60},  {0x32, 8, 61},  {0x33, 8, 62},  {0x34, 8, 63},
};
static const RunCode kWhiteMakeup[] = {
    {0x1B, 5, 64},    {0x12, 5, 128},   {0x17, 6, 192},   {0x37, 7, 256},   {0x36, 8, 320},
    {0x37, 8, 384},   {0x64, 8, 448},   {0x65, 8, 512},   {0x68, 8, 576},   {0x67, 8, 640},
    {0xCC, 9, 704},   {0xCD, 9, 768},   {0xD2, 9, 832},   {0xD3, 9, 896},   {0xD4, 9, 960},
    {0xD5, 9, 1024},  {0xD6, 9, 1088},  {0xD7, 9, 1152},  {0xD8, 9, 1216},  {0xD9, 9, 1280},
    {0xDA, 9, 1344},  {0xDB, 9, 1408},  {0x98, 9, 1472},  {0x99, 9, 1536},  {0x9A, 9, 1600},
    {0x18, 6, 1664},  {0x9B, 9, 1728},
};
static const RunCode kBlackTerm[] = {
    {0x037, 10, 0},  {0x002, 3, 1},   {0x003, 2, 2},   {0x002, 2, 3},   {0x003, 3, 4},   {0x003, 4, 5},
    {0x002, 4, 6},   {0x003, 5, 7},   {0x005, 6, 8},   {0x004, 6, 9},   {0x004, 7, 10},  {0x005, 7, 11},
    {0x007, 7, 12},  {0x004, 8, 13},  {0x007, 8, 14},  {0x018, 9, 15},  {0x017, 10, 16}, {0x018, 10, 17},
    {0x008, 10, 18}, {0x067, 11, 19}, {0x068, 11, 20}, {0x06C, 11, 21}, {0x037, 11, 22}, {0x028, 11, 23},
    {0x017, 11, 24}, {0x018, 11, 25}, {0xCA, 12, 26},  {0xCB, 12, 27},  {0xCC, 12, 28},  {0xCD, 12, 29},
    {0x68, 12, 30},  {0x69, 12, 31},  {0x6A, 12, 32},  {0x6B, 12, 33},  {0xD2, 12, 34},  {0xD3, 12, 35},
    {0xD4, 12, 36},  {0xD5, 12, 37},  {0xD6, 12, 38},  {0xD7, 12, 39},  {0x6C, 12, 40},  {0x6D, 12, 41},
    {0xDA, 12, 42},  {0xDB, 12, 43},  {0x54, 12, 44},  {0x55, 12, 45},  {0x56, 12, 46},  {0x57, 12, 47},
    {0x64, 12, 48},  {0x65, 12, 49},  {0x52, 12, 50},  {0x53, 12, 51},  {0x24, 12, 52},  {0x37, 12, 53},
    {0x38, 12, 54},  {0x27, 12, 55},  {0x28, 12, 56},  {0x58, 12, 57},  {0x59, 12, 58},  {0x2B, 12, 59},
    {0x2C, 12, 60},  {0x5A, 12, 61},  {0x66, 12, 62},  {0x67, 12, 63},
};
static const RunCode kBlackMakeup[] = {
    {0x0F, 10, 64},   {0xC8, 12, 128},  {0xC9, 12, 192},  {0x5B, 12, 256},  {0x33, 12, 320},
    {0x34, 12, 384},  {0x35, 12, 448},  {0x6C, 13, 512},  {0x6D, 13, 576},  {0x4A, 13, 640},
    {0x4B, 13, 704},  {0x4C, 13, 768},  {0x4D, 13, 832},  {0x72, 13, 896},  {0x73, 13, 960},
    {0x74, 13, 1024}, {0x75, 13, 1088}, {0x76, 13, 1152}, {0x77, 13, 1216}, {0x52, 13, 1280},
    {0x53, 13, 1344}, {0x54, 13, 1408}, {0x55, 13, 1472}, {0x5A, 13, 1536}, {0x5B, 13, 1600},
    {0x64, 13, 1664}, {0x65, 13, 1728},
};
static const RunCode kExtMakeup[] = {
    {0x08, 11, 1792}, {0x0C, 11, 1856}, {0x0D, 11, 1920}, {0x12, 12, 1984}, {0x13, 12, 2048},
    {0x14, 12, 2112}, {0x15, 12, 2176}, {0x16, 12, 2240}, {0x17, 12, 2304}, {0x1C, 12, 2368},
    {0x1D, 12, 2432}, {0x1E, 12, 2496}, {0x1F, 12, 2560},
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// The longest run code is 13 bits (black make-ups), so a flat table
// over the next 13 bits of input decodes any of them in one indexed
// read -- 8192 entries each for white and black, built once. Prefix-
// freeness is what makes this work: every 13-bit window starting with
// a given code maps to that code, so the table is just each code
// splatted across its own suffix range.
#define LOOKUP_BITS 13
#define LOOKUP_SIZE (1 << LOOKUP_BITS)

typedef struct Decoded {
    short run;  // -1 = no code starts here
    unsigned char len;
} Decoded;

static Decoded g_white[LOOKUP_SIZE], g_black[LOOKUP_SIZE];
static Once g_tables_once = ONCE_INIT;

static void splat(Decoded *t, const RunCode *codes, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const RunCode *c = &codes[i];
        const int shift = LOOKUP_BITS - c->len;
        const int base = (int)c->bits << shift;
        for (int s = 0; s < (1 << shift); ++s) {
            t[base + s].run = c->run;
            t[base + s].len = c->len;
        }
    }
}

static void build_tables(void) {
    for (int i = 0; i < LOOKUP_SIZE; i++) {
        g_white[i].run = g_black[i].run = -1;
        g_white[i].len = g_black[i].len = 0;
    }
    splat(g_white, kWhiteTerm, COUNT(kWhiteTerm));
    splat(g_white, kWhiteMakeup, COUNT(kWhiteMakeup));
    splat(g_white, kExtMakeup, COUNT(kExtMakeup));
    splat(g_black, kBlackTerm, COUNT(kBlackTerm));
    splat(g_black, kBlackMakeup, COUNT(kBlackMakeup));
    splat(g_black, kExtMakeup, COUNT(kExtMakeup));
}

typedef struct BitReader {
    const unsigned char *data;
    size_t len;
    size_t pos;
} BitReader;

static unsigned br_peek(const BitReader *br, int n) {
    unsigned v = 0;
    for (int i = 0; i < n; ++i) {
        const size_t bit = br->pos + (size_t)i;
        const size_t byte = bit >> 3;
        const unsigned b = byte < br->len ? ((br->data[byte] >> (7 - (bit & 7))) & 1u) : 0u;
        v = (v << 1) | b;
    }
    return v;
}

static void br_skip(BitReader *br, int n) { br->pos += (size_t)n; }
static void br_align_byte(BitReader *br) { br->pos = (br->pos + 7) & ~(size_t)7; }
static bool br_exhausted(const BitReader *br) { return br->pos >= br->len * 8; }

// One colour's total run: any number of make-up codes (>= 64) followed
// by one terminating code (0-63), per T.4 4.1.3. Returns -1 if the bits
// here aren't a valid code at all.
static int read_run(BitReader *br, bool white) {
    const Decoded *t = white ? g_white : g_black;
    int total = 0;
    for (int guard = 0; guard < 64; ++guard) {
        if (br_exhausted(br)) return -1;
        const Decoded d = t[br_peek(br, LOOKUP_BITS)];
        if (d.run < 0) return -1;
        br_skip(br, d.len);
        total += d.run;
        if (d.run < 64) return total;  // terminating code ends the run
    }
    return -1;
}

// An EOL is eleven or more 0 bits followed by a single 1 (T.4 4.1.2 --
// the "or more" is fill, inserted to pad a line out to a minimum
// transmission time). Consumes one if it is next; returns false and
// leaves the position alone otherwise.
static bool skip_eol(BitReader *br) {
    int zeros = 0;
    while (zeros < 64) {
        const unsigned bit = br_peek(br, zeros + 1) & 1u;
        if (bit == 1u) break;
        ++zeros;
    }
    if (zeros < 11) return false;
    br_skip(br, zeros + 1);
    return true;
}

// The changing elements of a row: the x of every colour transition,
// left to right. A row starts white, so changes[0] is where the first
// black run begins, changes[1] where it ends, and so on. Both T.4's
// two-dimensional mode and the final paint step work off these rather
// than off pixels.
typedef struct Changes {
    int *items;
    size_t len, cap;
} Changes;

static void changes_push(Changes *c, int v) {
    c->items = (int *)array_grow_(c->items, &c->cap, c->len + 1, sizeof *c->items);
    c->items[c->len++] = v;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

// b1 per T.4 4.2.1.3.1: the first changing element on the reference
// line strictly right of a0 whose colour (the colour it changes *to*)
// is the opposite of `colour` -- i.e. an even index when the current
// colour is white, an odd one when it is black.
static int find_b1(const Changes *ref, int a0, bool white, int columns) {
    for (size_t i = white ? 0 : 1; i < ref->len; i += 2)
        if (ref->items[i] > a0) return ref->items[i];
    return columns;
}

static int find_b2(const Changes *ref, int b1, int columns) {
    for (size_t i = 0; i < ref->len; ++i) {
        if (ref->items[i] == b1 && i + 1 < ref->len) return ref->items[i + 1];
        if (ref->items[i] > b1) return ref->items[i];
    }
    return columns;
}

static bool decode_row_1d(BitReader *br, int columns, Changes *out) {
    out->len = 0;
    int pos = 0;
    bool white = true;
    while (pos < columns) {
        const int run = read_run(br, white);
        if (run < 0) return false;
        pos = imin(pos + run, columns);
        changes_push(out, pos);
        white = !white;
    }
    return true;
}

static bool decode_row_2d(BitReader *br, const Changes *ref, int columns, Changes *out) {
    out->len = 0;
    int a0 = -1;
    bool white = true;
    int guard = 0;
    while (a0 < columns) {
        if (++guard > 2 * columns + 64) return false;
        if (br_exhausted(br)) return false;
        const int b1 = find_b1(ref, a0, white, columns);
        const int b2 = find_b2(ref, b1, columns);
        const unsigned w = br_peek(br, 7);
        int a1;
        if ((w >> 6) == 0x1u) {  // V0: 1
            br_skip(br, 1);
            a1 = b1;
        } else if ((w >> 4) == 0x3u) {  // VR1: 011
            br_skip(br, 3);
            a1 = b1 + 1;
        } else if ((w >> 4) == 0x2u) {  // VL1: 010
            br_skip(br, 3);
            a1 = b1 - 1;
        } else if ((w >> 4) == 0x1u) {  // H: 001
            br_skip(br, 3);
            const int start = a0 < 0 ? 0 : a0;
            const int r1 = read_run(br, white);
            if (r1 < 0) return false;
            const int r2 = read_run(br, !white);
            if (r2 < 0) return false;
            const int m1 = imin(start + r1, columns);
            const int m2 = imin(m1 + r2, columns);
            changes_push(out, m1);
            changes_push(out, m2);
            a0 = m2;
            continue;  // colour is unchanged by a horizontal pair
        } else if ((w >> 3) == 0x1u) {  // P: 0001
            br_skip(br, 4);
            a0 = b2;  // the run of `white` simply extends past b2
            continue;
        } else if ((w >> 1) == 0x3u) {  // VR2: 000011
            br_skip(br, 6);
            a1 = b1 + 2;
        } else if ((w >> 1) == 0x2u) {  // VL2: 000010
            br_skip(br, 6);
            a1 = b1 - 2;
        } else if (w == 0x3u) {  // VR3: 0000011
            br_skip(br, 7);
            a1 = b1 + 3;
        } else if (w == 0x2u) {  // VL3: 0000010
            br_skip(br, 7);
            a1 = b1 - 3;
        } else {
            return false;  // EOL, an extension code, or damage
        }
        a1 = a1 < 0 ? 0 : a1 > columns ? columns : a1;
        changes_push(out, a1);
        a0 = a1;
        white = !white;
    }
    return true;
}

// Paints one row's changing elements into packed 1-bpp samples.
// `white_bit` is what a white pixel reads as, which /BlackIs1 picks.
static void paint_row(const Changes *changes, int columns, unsigned char white_bit, unsigned char *row) {
    const size_t stride = ((size_t)columns + 7) / 8;
    memset(row, white_bit ? 0xFF : 0x00, stride);
    for (size_t i = 0; i + 1 <= changes->len; i += 2) {
        const int from = changes->items[i];
        const int to = (i + 1 < changes->len) ? changes->items[i + 1] : columns;
        for (int x = imax(0, from); x < imin(to, columns); ++x) {
            const size_t byte = (size_t)x >> 3;
            const unsigned char mask = (unsigned char)(0x80u >> (x & 7));
            if (white_bit) row[byte] = (unsigned char)(row[byte] & ~mask);
            else row[byte] = (unsigned char)(row[byte] | mask);
        }
    }
}

bool ccitt_decode(StrView raw, const CcittParams *p, Str *out, int *out_rows) {
    str_clear(out);
    if (out_rows) *out_rows = 0;
    if (p->columns <= 0 || p->columns > 1 << 16) return false;
    once_run(&g_tables_once, build_tables);
    const size_t stride = ((size_t)p->columns + 7) / 8;
    const unsigned char white_bit = p->black_is_1 ? 0u : 1u;
    const bool height_known = p->rows > 0;
    if (height_known) {
        const size_t total = stride * (size_t)p->rows;
        str_reserve(out, total);
        memset(out->ptr, white_bit ? 0xFF : 0x00, total);
        out->len = total;
        out->ptr[total] = '\0';
    }
    BitReader br = {(const unsigned char *)raw.ptr, raw.len, 0};
    Changes ref = {NULL, 0, 0}, cur = {NULL, 0, 0};
    changes_push(&ref, p->columns);
    changes_push(&ref, p->columns);
    unsigned char *row = (unsigned char *)xmalloc(stride);
    int y = 0;
    for (;; ++y) {
        if (height_known && y >= p->rows) break;
        if (br_exhausted(&br)) break;
        if (p->byte_align && p->k >= 0) br_align_byte(&br);
        const bool had_eol = skip_eol(&br);
        if (br_exhausted(&br)) break;
        bool two_d;
        if (p->k < 0) {
            two_d = true;
        } else if (p->k == 0) {
            two_d = false;
        } else if (had_eol) {
            two_d = br_peek(&br, 1) == 0;
            br_skip(&br, 1);
        } else {
            two_d = false;
        }
        if (p->byte_align && p->k < 0) br_align_byte(&br);
        const bool ok = two_d ? decode_row_2d(&br, &ref, p->columns, &cur) : decode_row_1d(&br, p->columns, &cur);
        if (!ok) break;
        paint_row(&cur, p->columns, white_bit, row);
        if (height_known) memcpy(out->ptr + stride * (size_t)y, row, stride);
        else str_append_n(out, (const char *)row, stride);
        ref.len = 0;
        for (size_t i = 0; i < cur.len; i++) changes_push(&ref, cur.items[i]);
        changes_push(&ref, p->columns);
        changes_push(&ref, p->columns);
    }
    free(row);
    free(cur.items);
    free(ref.items);
    if (out_rows) *out_rows = y;
    if (y == 0) {
        str_clear(out);
        return false;
    }
    return true;
}
