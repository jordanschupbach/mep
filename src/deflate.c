#include "deflate.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"

// Eight bytes as a little-endian number (one load, once compiled).
static inline uint64_t load_le64(const unsigned char *p) {
    return (uint64_t)p[0] | (uint64_t)p[1] << 8 | (uint64_t)p[2] << 16 | (uint64_t)p[3] << 24 | (uint64_t)p[4] << 32 |
           (uint64_t)p[5] << 40 | (uint64_t)p[6] << 48 | (uint64_t)p[7] << 56;
}

// -- CRC-32 (IEEE 802.3 polynomial, reflected) ----------------------------------------

// [0] is the usual byte table; [k][b] is byte b's effect k bytes further on,
// so eight bytes are folded in at once.
static uint32_t g_crc_table[8][256];
static Once g_crc_once = ONCE_INIT;

static void make_crc_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc_table[0][i] = c;
    }
    for (int k = 1; k < 8; k++)
        for (int i = 0; i < 256; i++)
            g_crc_table[k][i] = g_crc_table[0][g_crc_table[k - 1][i] & 0xFF] ^ (g_crc_table[k - 1][i] >> 8);
}

uint32_t deflate_crc32(uint32_t crc, const unsigned char *data, size_t len) {
    once_run(&g_crc_once, make_crc_table);
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (; len >= 8; len -= 8, data += 8) {
        const uint64_t v = load_le64(data) ^ c;
        c = g_crc_table[7][v & 0xFF] ^ g_crc_table[6][(v >> 8) & 0xFF] ^ g_crc_table[5][(v >> 16) & 0xFF] ^
            g_crc_table[4][(v >> 24) & 0xFF] ^ g_crc_table[3][(v >> 32) & 0xFF] ^ g_crc_table[2][(v >> 40) & 0xFF] ^
            g_crc_table[1][(v >> 48) & 0xFF] ^ g_crc_table[0][v >> 56];
    }
    for (size_t i = 0; i < len; i++) c = g_crc_table[0][(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t deflate_adler32(uint32_t adler, const unsigned char *data, size_t len) {
    uint32_t a = adler & 0xFFFF, b = (adler >> 16) & 0xFFFF;
    const uint32_t kMod = 65521;
    // zlib's NMAX: the most bytes that can be summed before `b` could
    // overflow 32 bits, so the (slow) modulo runs once per chunk rather
    // than twice per byte -- it was ~30% of decoding a large PDF page.
    const size_t kNMax = 5552;
    while (len > 0) {
        size_t n = len < kNMax ? len : kNMax;
        len -= n;
        for (; n > 0; --n) {
            a += *data++;
            b += a;
        }
        a %= kMod;
        b %= kMod;
    }
    return (b << 16) | a;
}

// =========================================================================================
// Shared Huffman machinery (RFC 1951 section 3.2.2's canonical-code
// construction, used by both the fixed tables and dynamic per-block
// tables, on both the decode and encode sides).
// =========================================================================================

#define MAX_BITS 15
#define MAX_SYMBOLS 320  // the largest table: 288 literal/length codes
// `fast` resolves any code of up to FAST_BITS bits in one lookup, indexed
// by the next FAST_BITS input bits (LSB-first, as read): entry =
// symbol | (code length << 12), 0 = longer code (take the slow walk).
#define FAST_BITS 9

// Decode-side canonical Huffman table: count[len] = how many codes of
// that length exist, symbol[] = symbols in canonical code order --
// mirrors the well-known "puff.c" reference approach (RFC 1951's own
// appendix describes the same algorithm).
typedef struct HuffTable {
    int count[MAX_BITS + 1];
    int symbol[MAX_SYMBOLS];
    uint16_t fast[1 << FAST_BITS];
} HuffTable;

static void construct_decode_table(HuffTable *h, const uint8_t *lengths, int n) {
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    int offs[MAX_BITS + 2] = {0};
    for (int len = 1; len <= MAX_BITS; len++) offs[len + 1] = offs[len] + h->count[len];
    memset(h->symbol, 0, sizeof h->symbol);
    for (int i = 0; i < n; i++)
        if (lengths[i] != 0) h->symbol[offs[lengths[i]]++] = i;
    // Canonical code values (RFC 1951 3.2.2), bit-reversed into the
    // LSB-first order the stream delivers them, for the fast table.
    memset(h->fast, 0, sizeof h->fast);
    uint32_t next_code[MAX_BITS + 1] = {0};
    uint32_t code = 0;
    for (int bits = 1; bits <= MAX_BITS; bits++) {
        code = (code + (uint32_t)h->count[bits - 1]) << 1;
        next_code[bits] = code;
    }
    for (int i = 0; i < n; i++) {
        const int len = lengths[i];
        if (len == 0) continue;
        const uint32_t c = next_code[len]++;
        if (len > FAST_BITS) continue;
        uint32_t rev = 0;
        for (int b = 0; b < len; b++) rev |= ((c >> b) & 1u) << (len - 1 - b);
        for (uint32_t idx = rev; idx < (1u << FAST_BITS); idx += 1u << len) h->fast[idx] = (uint16_t)(i | (len << 12));
    }
}

// Encode-side: canonical code *values* for each symbol (RFC 1951 3.2.2's
// pseudocode directly).
static void construct_encode_codes(const uint8_t *lengths, int n, uint16_t *codes) {
    int count[MAX_BITS + 1] = {0};
    for (int i = 0; i < n; i++) count[lengths[i]]++;
    count[0] = 0;
    uint32_t next_code[MAX_BITS + 1] = {0};
    uint32_t code = 0;
    for (int bits = 1; bits <= MAX_BITS; bits++) {
        code = (code + (uint32_t)count[bits - 1]) << 1;
        next_code[bits] = code;
    }
    for (int i = 0; i < n; i++) codes[i] = lengths[i] != 0 ? (uint16_t)next_code[lengths[i]]++ : 0;
}

// -- Length/distance extra-bits tables (RFC 1951 section 3.2.5) ------------------------
static const uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t kDistBase[30] = {1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
                                       33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const int kCodeLengthOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// -- Fixed Huffman tables (RFC 1951 section 3.2.6) ---------------------------------------
static void fixed_lit_lengths(uint8_t *lengths /*[288]*/) {
    int i = 0;
    for (; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
}

static void fixed_dist_lengths(uint8_t *lengths /*[30]*/) {
    for (int i = 0; i < 30; i++) lengths[i] = 5;
}

// =========================================================================================
// Inflate (decode)
// =========================================================================================

typedef struct BitReader {
    const unsigned char *data;
    size_t len;
    size_t byte_pos;
    int bit_pos;
} BitReader;

// -1 on exhausted input.
static int br_get_bit(BitReader *br) {
    if (br->byte_pos >= br->len) return -1;
    const int bit = (br->data[br->byte_pos] >> br->bit_pos) & 1;
    br->bit_pos++;
    if (br->bit_pos == 8) {
        br->bit_pos = 0;
        br->byte_pos++;
    }
    return bit;
}

// Up to the next 17 bits without consuming them (LSB-first); *avail says
// how many of those actually exist before the end of input.
static uint32_t br_peek_bits(const BitReader *br, int *avail) {
    const size_t left = br->len - br->byte_pos;
    uint32_t v = 0;
    for (size_t i = 0; i < 3 && i < left; i++) v |= (uint32_t)br->data[br->byte_pos + i] << (8 * i);
    *avail = (int)((left < 3 ? left : 3) * 8) - br->bit_pos;
    return v >> br->bit_pos;
}

static void br_skip_bits(BitReader *br, int n) {
    const int total = br->bit_pos + n;
    br->byte_pos += (size_t)(total / 8);
    br->bit_pos = total % 8;
}

// Input bytes consumed so far, rounded up: a DEFLATE stream can end
// mid-byte, and whatever follows it (a zlib Adler-32) starts at the next
// byte boundary.
static size_t br_bytes_consumed(const BitReader *br) { return br->byte_pos + (br->bit_pos ? 1 : 0); }

// Raw multi-bit value, LSB-first (RFC 1951 3.1.1: "packed starting with
// the least-significant bit"). -1 on exhausted input.
static long br_get_bits(BitReader *br, int n) {
    int avail = 0;
    const uint32_t peek = br_peek_bits(br, &avail);
    if (n <= avail && n <= 16) {
        br_skip_bits(br, n);
        return (long)(peek & ((1u << n) - 1u));
    }
    long val = 0;
    for (int i = 0; i < n; i++) {
        const int b = br_get_bit(br);
        if (b < 0) return -1;
        val |= (long)b << i;
    }
    return val;
}

static void br_align_to_byte(BitReader *br) {
    if (br->bit_pos != 0) {
        br->bit_pos = 0;
        br->byte_pos++;
    }
}

static bool br_read_bytes(BitReader *br, unsigned char *out, size_t n) {
    if (br->byte_pos + n > br->len) return false;
    memcpy(out, br->data + br->byte_pos, n);
    br->byte_pos += n;
    return true;
}

// Decodes one Huffman-coded symbol, MSB-of-code-first (matches how
// deflate_raw's bit writer emits Huffman codes -- see its own comment).
// Returns -1 on error/exhausted input.
static int decode_symbol(BitReader *br, const HuffTable *h) {
    int avail = 0;
    const uint32_t peek = br_peek_bits(br, &avail);
    const uint16_t e = h->fast[peek & ((1u << FAST_BITS) - 1u)];
    if (e != 0 && (e >> 12) <= avail) {
        br_skip_bits(br, e >> 12);
        return e & 0x1FF;
    }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAX_BITS; len++) {
        const int bit = br_get_bit(br);
        if (bit < 0) return -1;
        code |= bit;
        const int count = h->count[len];
        if (code - first < count) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

// The bulk of a block, while there are eight input bytes to load at once: that is
// at least 57 bits, enough for two literals (9 bits each here) and a whole
// match (9 + 5 + 9 + 13). It stops, with `br` before a symbol, at anything
// else -- a long code, the end of the block or input, an error -- which
// the careful loop in inflate_block_data then takes.
static void inflate_fast(BitReader *br, const HuffTable *lit_table, const HuffTable *dist_table, Str *out) {
    const uint32_t mask = (1u << FAST_BITS) - 1u;
    while (br->len - br->byte_pos >= 8) {
        // The longest match, two literals, and what an 8-byte copy overruns.
        str_reserve(out, out->len + 258 + 2 + 8);
        uint64_t bits = load_le64(br->data + br->byte_pos) >> br->bit_pos;
        int used = 0;
        uint16_t e = lit_table->fast[bits & mask];
        for (int k = 0; k < 2 && e != 0 && (e & 0x1FF) < 256; k++) {
            out->ptr[out->len++] = (char)(e & 0xFF);
            bits >>= e >> 12;
            used += e >> 12;
            e = lit_table->fast[bits & mask];
        }
        const int sym = e & 0x1FF;
        if (e == 0 || sym == 256 || sym - 257 >= 29) {
            br_skip_bits(br, used);
            break;
        }
        if (sym > 256) {
            int n = e >> 12;
            uint64_t rest = bits >> n;
            const int idx = sym - 257;
            const size_t length = kLengthBase[idx] + (size_t)(rest & ((1u << kLengthExtra[idx]) - 1u));
            rest >>= kLengthExtra[idx];
            n += kLengthExtra[idx];
            const uint16_t d = dist_table->fast[rest & mask];
            const int dsym = d & 0x1FF;
            if (d == 0 || dsym >= 30) {
                br_skip_bits(br, used);
                break;
            }
            rest >>= d >> 12;
            n += d >> 12;
            const size_t distance = kDistBase[dsym] + (size_t)(rest & ((1u << kDistExtra[dsym]) - 1u));
            n += kDistExtra[dsym];
            if (distance > out->len) {
                br_skip_bits(br, used);
                break;
            }
            char *dst = out->ptr + out->len;
            const char *src = dst - distance;
            if (distance >= 8)
                for (size_t i = 0; i < length; i += 8) memcpy(dst + i, src + i, 8);
            else
                for (size_t i = 0; i < length; i++) dst[i] = src[i];
            out->len += length;
            used += n;
        }
        br_skip_bits(br, used);
    }
    if (out->ptr) out->ptr[out->len] = '\0';
}

static bool inflate_block_data(BitReader *br, const HuffTable *lit_table, const HuffTable *dist_table, Str *out) {
    for (;;) {
        inflate_fast(br, lit_table, dist_table, out);
        const int sym = decode_symbol(br, lit_table);
        if (sym < 0) return false;
        if (sym < 256) {
            str_push(out, (char)sym);
        } else if (sym == 256) {
            return true;  // end of block
        } else {
            const int idx = sym - 257;
            if (idx >= 29) return false;
            const long extra = kLengthExtra[idx] > 0 ? br_get_bits(br, kLengthExtra[idx]) : 0;
            if (extra < 0) return false;
            const long length = kLengthBase[idx] + extra;
            const int dsym = decode_symbol(br, dist_table);
            if (dsym < 0 || dsym >= 30) return false;
            const long dextra = kDistExtra[dsym] > 0 ? br_get_bits(br, kDistExtra[dsym]) : 0;
            if (dextra < 0) return false;
            const long distance = kDistBase[dsym] + dextra;
            if ((size_t)distance > out->len) return false;
            const size_t start = out->len - (size_t)distance;
            // Byte at a time: the copy may overlap what it is producing.
            str_reserve(out, out->len + (size_t)length);
            char *dst = out->ptr + out->len;
            const char *src = out->ptr + start;
            for (long i = 0; i < length; i++) dst[i] = src[i];
            out->len += (size_t)length;
            out->ptr[out->len] = '\0';
        }
    }
}

static bool inflate_dynamic_block(BitReader *br, Str *out) {
    long hlit = br_get_bits(br, 5);
    long hdist = br_get_bits(br, 5);
    long hclen = br_get_bits(br, 4);
    if (hlit < 0 || hdist < 0 || hclen < 0) return false;
    hlit += 257;
    hdist += 1;
    hclen += 4;
    uint8_t cl_lengths[19] = {0};
    for (long i = 0; i < hclen; i++) {
        const long v = br_get_bits(br, 3);
        if (v < 0) return false;
        cl_lengths[kCodeLengthOrder[i]] = (uint8_t)v;
    }
    HuffTable *tables = (HuffTable *)xmalloc(3 * sizeof *tables);  // ~3 KB each: off the stack
    HuffTable *cl_table = &tables[0], *lit_table = &tables[1], *dist_table = &tables[2];
    construct_decode_table(cl_table, cl_lengths, 19);
    const size_t nlengths = (size_t)(hlit + hdist);
    uint8_t lengths[288 + 32] = {0};
    size_t i = 0;
    bool ok = true;
    while (ok && i < nlengths) {
        const int sym = decode_symbol(br, cl_table);
        if (sym < 0) {
            ok = false;
        } else if (sym < 16) {
            lengths[i++] = (uint8_t)sym;
        } else if (sym == 16) {
            if (i == 0) {
                ok = false;
                break;
            }
            const long rep = br_get_bits(br, 2);
            if (rep < 0) {
                ok = false;
                break;
            }
            const uint8_t prev = lengths[i - 1];
            for (long r = 0; r < rep + 3 && i < nlengths; r++) lengths[i++] = prev;
        } else if (sym == 17) {
            const long rep = br_get_bits(br, 3);
            if (rep < 0) {
                ok = false;
                break;
            }
            for (long r = 0; r < rep + 3 && i < nlengths; r++) lengths[i++] = 0;
        } else {  // 18
            const long rep = br_get_bits(br, 7);
            if (rep < 0) {
                ok = false;
                break;
            }
            for (long r = 0; r < rep + 11 && i < nlengths; r++) lengths[i++] = 0;
        }
    }
    if (ok) {
        construct_decode_table(lit_table, lengths, (int)hlit);
        construct_decode_table(dist_table, lengths + hlit, (int)hdist);
        ok = inflate_block_data(br, lit_table, dist_table, out);
    }
    free(tables);
    return ok;
}

bool deflate_inflate_raw(const unsigned char *data, size_t len, Str *out, size_t *out_consumed) {
    BitReader br = {data, len, 0, 0};
    str_clear(out);
    if (out_consumed) *out_consumed = 0;
    HuffTable *fixed = NULL;  // built on first use: [0] literal/length, [1] distance
    bool ok = true;
    for (;;) {
        const long bfinal = br_get_bit(&br);
        if (bfinal < 0) {
            ok = false;
            break;
        }
        const long btype = br_get_bits(&br, 2);
        if (btype < 0) {
            ok = false;
            break;
        }
        if (btype == 0) {  // stored
            br_align_to_byte(&br);
            unsigned char hdr[4];
            if (!br_read_bytes(&br, hdr, 4)) {
                ok = false;
                break;
            }
            const uint16_t block_len = (uint16_t)(hdr[0] | (hdr[1] << 8));
            const uint16_t nlen = (uint16_t)(hdr[2] | (hdr[3] << 8));
            if ((uint16_t)~block_len != nlen) {
                ok = false;
                break;
            }
            // As the C++ did: the output is grown first (zero-filled) and
            // the bytes read into it, so a short stored block leaves the
            // zeros in place for a tolerant reader.
            const size_t old_size = out->len;
            str_reserve(out, old_size + block_len);
            memset(out->ptr + old_size, 0, block_len);
            out->len = old_size + block_len;
            out->ptr[out->len] = '\0';
            if (block_len > 0 && !br_read_bytes(&br, (unsigned char *)out->ptr + old_size, block_len)) {
                ok = false;
                break;
            }
        } else if (btype == 1) {  // fixed Huffman
            if (!fixed) {
                fixed = (HuffTable *)xmalloc(2 * sizeof *fixed);
                uint8_t lit_lengths[288], dist_lengths[30];
                fixed_lit_lengths(lit_lengths);
                fixed_dist_lengths(dist_lengths);
                construct_decode_table(&fixed[0], lit_lengths, 288);
                construct_decode_table(&fixed[1], dist_lengths, 30);
            }
            if (!inflate_block_data(&br, &fixed[0], &fixed[1], out)) {
                ok = false;
                break;
            }
        } else if (btype == 2) {  // dynamic Huffman
            if (!inflate_dynamic_block(&br, out)) {
                ok = false;
                break;
            }
        } else {
            ok = false;  // btype == 3 is reserved/invalid
            break;
        }
        if (bfinal) break;
    }
    free(fixed);
    if (ok && out_consumed) *out_consumed = br_bytes_consumed(&br);
    return ok;
}

// =========================================================================================
// Deflate (encode) -- fixed Huffman blocks only, see deflate.h's top comment
// for why.
// =========================================================================================

typedef struct BitWriter {
    Str *out;
    uint64_t bitbuf;
    int bitcount;  // < 8 between calls
} BitWriter;

// Raw multi-bit value, LSB-first, of at most 32 bits.
static void bw_put_bits(BitWriter *bw, uint32_t val, int n) {
    bw->bitbuf |= (uint64_t)val << bw->bitcount;
    bw->bitcount += n;
    while (bw->bitcount >= 8) {
        str_push(bw->out, (char)(bw->bitbuf & 0xFF));
        bw->bitbuf >>= 8;
        bw->bitcount -= 8;
    }
}

// Huffman codes are packed starting with their most significant bit (RFC
// 1951 3.1.1), so the encoder keeps them reversed for bw_put_bits.
static void reverse_codes(uint16_t *codes, const uint8_t *lengths, int n) {
    for (int i = 0; i < n; i++) {
        unsigned rev = 0;
        for (int b = 0; b < lengths[i]; b++) rev |= (((unsigned)codes[i] >> b) & 1u) << (lengths[i] - 1 - b);
        codes[i] = (uint16_t)rev;
    }
}

static void bw_finish_byte(BitWriter *bw) {
    if (bw->bitcount > 0) {
        str_push(bw->out, (char)bw->bitbuf);
        bw->bitbuf = 0;
        bw->bitcount = 0;
    }
}

typedef struct Token {
    bool is_match;
    unsigned char literal;
    int length;    // match only
    int distance;  // match only
} Token;

#define MIN_MATCH 3
#define MAX_MATCH 258
#define WINDOW_SIZE 32768
#define HASH_BITS 15
#define HASH_SIZE (1 << HASH_BITS)
#define MAX_CHAIN 64  // bounded match-search depth -- speed isn't critical for mep's own payloads

static uint32_t hash3(const unsigned char *p) {
    uint32_t h = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
    h = (h * 2654435761u) >> (32 - HASH_BITS);
    return h & (HASH_SIZE - 1);
}

typedef struct Tokens {
    Token *items;
    size_t len, cap;
} Tokens;

static void push_token(Tokens *t, Token tok) {
    t->items = (Token *)array_grow_(t->items, &t->cap, t->len + 1, sizeof *t->items);
    t->items[t->len++] = tok;
}

// Hash-chain LZ77 match finder (classic zlib-style structure: a head[]
// table of the most recent position per 3-byte hash, plus a prev[] chain
// linking earlier positions with the same hash) -- greedy (always takes the
// best match found within MAX_CHAIN candidates, no lazy-matching one-byte-
// ahead lookahead), which is exactly the simplification
// MINIZ_REMOVAL_PLAN.md's Scoping decision 3 calls sufficient.
static void find_matches(const unsigned char *data, size_t n, Tokens *tokens) {
    int *head = (int *)xmalloc(HASH_SIZE * sizeof *head);
    for (int k = 0; k < HASH_SIZE; k++) head[k] = -1;
    int *prev = (int *)xmalloc(xmul(n, sizeof *prev));
    for (size_t k = 0; k < n; k++) prev[k] = -1;
    size_t i = 0;
    while (i < n) {
        int best_len = 0;
        int best_dist = 0;
        if (i + MIN_MATCH <= n) {
            const uint32_t h = hash3(data + i);
            int cand = head[h];
            int tries = MAX_CHAIN;
            while (cand >= 0 && tries-- > 0) {
                if (i - (size_t)cand > WINDOW_SIZE) break;
                const size_t max_len = n - i < MAX_MATCH ? n - i : MAX_MATCH;
                // Only a longer match counts, so one that differs at best_len is out.
                if ((size_t)best_len >= max_len) break;
                if (data[(size_t)cand + (size_t)best_len] != data[i + (size_t)best_len]) {
                    cand = prev[cand];
                    continue;
                }
                size_t len = 0;
                while (len + 8 <= max_len && memcmp(data + (size_t)cand + len, data + i + len, 8) == 0) len += 8;
                while (len < max_len && data[(size_t)cand + len] == data[i + len]) len++;
                if ((int)len > best_len) {
                    best_len = (int)len;
                    best_dist = (int)i - cand;
                    if (best_len >= MAX_MATCH) break;
                }
                cand = prev[cand];
            }
        }
        if (best_len >= MIN_MATCH) {
            const Token t = {true, 0, best_len, best_dist};
            push_token(tokens, t);
            const size_t end = i + (size_t)best_len;
            for (; i < end && i + MIN_MATCH <= n; i++) {
                const uint32_t h = hash3(data + i);
                prev[i] = head[h];
                head[h] = (int)i;
            }
            i = end;
        } else {
            const Token t = {false, data[i], 0, 0};
            push_token(tokens, t);
            if (i + MIN_MATCH <= n) {
                const uint32_t h = hash3(data + i);
                prev[i] = head[h];
                head[h] = (int)i;
            }
            i++;
        }
    }
    free(prev);
    free(head);
}

static int length_symbol(int length, int *extra_bits, int *extra_val) {
    for (int i = 28; i >= 0; i--) {
        if (length >= kLengthBase[i]) {
            *extra_bits = kLengthExtra[i];
            *extra_val = length - kLengthBase[i];
            return 257 + i;
        }
    }
    return -1;
}

static int dist_symbol(int distance, int *extra_bits, int *extra_val) {
    for (int i = 29; i >= 0; i--) {
        if (distance >= kDistBase[i]) {
            *extra_bits = kDistExtra[i];
            *extra_val = distance - kDistBase[i];
            return i;
        }
    }
    return -1;
}

void deflate_raw(const unsigned char *data, size_t len, Str *out) {
    uint8_t lit_lengths[288], dist_lengths[30];
    fixed_lit_lengths(lit_lengths);
    fixed_dist_lengths(dist_lengths);
    uint16_t lit_codes[288], dist_codes[30];
    construct_encode_codes(lit_lengths, 288, lit_codes);
    construct_encode_codes(dist_lengths, 30, dist_codes);
    reverse_codes(lit_codes, lit_lengths, 288);
    reverse_codes(dist_codes, dist_lengths, 30);
    BitWriter bw = {out, 0, 0};
    // BFINAL: a single block covers the whole input -- simplest valid
    // encoding, no size limit that matters for mep's own document-sized payloads.
    bw_put_bits(&bw, 1, 1);
    bw_put_bits(&bw, 1, 2);  // BTYPE: fixed Huffman
    Tokens tokens = {NULL, 0, 0};
    if (len > 0) find_matches(data, len, &tokens);
    for (size_t k = 0; k < tokens.len; k++) {
        const Token *t = &tokens.items[k];
        if (!t->is_match) {
            bw_put_bits(&bw, lit_codes[t->literal], lit_lengths[t->literal]);
        } else {
            int extra_bits = 0, extra_val = 0;
            const int lsym = length_symbol(t->length, &extra_bits, &extra_val);
            bw_put_bits(&bw, lit_codes[lsym], lit_lengths[lsym]);
            if (extra_bits > 0) bw_put_bits(&bw, (uint32_t)extra_val, extra_bits);
            int dextra_bits = 0, dextra_val = 0;
            const int dsym = dist_symbol(t->distance, &dextra_bits, &dextra_val);
            bw_put_bits(&bw, dist_codes[dsym], dist_lengths[dsym]);
            if (dextra_bits > 0) bw_put_bits(&bw, (uint32_t)dextra_val, dextra_bits);
        }
    }
    free(tokens.items);
    bw_put_bits(&bw, lit_codes[256], lit_lengths[256]);  // end-of-block
    bw_finish_byte(&bw);
}

// =========================================================================================
// zlib wrapper (RFC 1950)
// =========================================================================================

bool deflate_inflate_zlib(const unsigned char *data, size_t len, Str *out) {
    if (len < 6) return false;
    const uint8_t cmf = data[0];
    if ((cmf & 0x0F) != 8) return false;  // compression method must be 8 (deflate)
    // FDICT (preset dictionary) isn't produced by any writer mep needs to
    // read (PNG/M3D neither use one) -- reject rather than silently
    // mis-decode if it's ever set.
    if (data[1] & 0x20) return false;
    size_t consumed = 0;
    if (!deflate_inflate_raw(data + 2, len - 2, out, &consumed)) return false;
    // The trailer sits right after the DEFLATE data, NOT at the end of the
    // buffer -- see deflate.h for the PDF streams that distinction rescues.
    // A buffer that stops before the trailer is a truncated stream, not a
    // corrupt one: keep what inflated rather than throwing it all away.
    const size_t trailer = 2 + consumed;
    if (trailer + 4 > len) return true;
    const uint32_t stored_adler = ((uint32_t)data[trailer] << 24) | ((uint32_t)data[trailer + 1] << 16) |
                                  ((uint32_t)data[trailer + 2] << 8) | (uint32_t)data[trailer + 3];
    const uint32_t actual = deflate_adler32(1, (const unsigned char *)str_cstr(out), out->len);
    return actual == stored_adler;
}

void deflate_zlib(const unsigned char *data, size_t len, Str *out) {
    str_push(out, (char)0x78);  // CMF: deflate, 32K window
    str_push(out, (char)0x9C);  // FLG: default level, no preset dictionary, valid check bits for this CMF/FLG pair
    deflate_raw(data, len, out);
    const uint32_t adler = deflate_adler32(1, data, len);
    str_push(out, (char)((adler >> 24) & 0xFF));
    str_push(out, (char)((adler >> 16) & 0xFF));
    str_push(out, (char)((adler >> 8) & 0xFF));
    str_push(out, (char)(adler & 0xFF));
}
