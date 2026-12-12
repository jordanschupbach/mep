#include "jpeg_codec.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"

// Zigzag-to-natural-order index mapping (JPEG spec Annex A, Figure A.6)
// -- coefficients arrive in this zigzag scan order and must be placed at
// the corresponding natural (row-major) position in the 8x8 block before
// dequantization/IDCT.
static const int kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                             12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                             35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                             58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// Canonical JPEG Huffman table (spec Annex C): `values` are the symbols in
// code order (the DHT segment's own order), and min_code/max_code/val_ptr
// per code length are the classic reference-decoder lookup (spec Annex
// F.2.2.3).
typedef struct HuffTable {
    bool present;
    uint8_t *values;
    int nvalues;
    int counts[17];
    int min_code[18];
    int max_code[18];
    int val_ptr[18];
} HuffTable;

static void huff_build(HuffTable *t) {
    int code = 0, at = 0;
    for (int len = 1; len <= 16; len++) {
        t->val_ptr[len] = at;
        if (t->counts[len] == 0) {
            t->min_code[len] = 0;
            t->max_code[len] = -1;  // no codes of this length
        } else {
            t->min_code[len] = code;
            code += t->counts[len];
            at += t->counts[len];
            t->max_code[len] = code - 1;
        }
        code <<= 1;
    }
}

typedef struct Component {
    int id;
    int h, v;  // sampling factors
    int quant_table;
    int dc_table, ac_table;
    int dc_pred;
} Component;

typedef struct BitReader {
    const unsigned char *data;
    size_t len;
    size_t pos;
    unsigned char cur_byte;
    int bit_pos;
} BitReader;

// Returns -1 on a marker/EOF encountered where a data bit was expected
// (byte-stuffed 0xFF00 is transparently unstuffed and returns the literal
// 0xFF byte's bits; any other 0xFFxx sequence is a real marker, meaning
// the entropy-coded segment has ended).
static int br_get_bit(BitReader *br) {
    if (br->bit_pos == 0) {
        if (br->pos >= br->len) return -1;
        const unsigned char b = br->data[br->pos];
        if (b == 0xFF) {
            if (br->pos + 1 >= br->len) return -1;
            const unsigned char next = br->data[br->pos + 1];
            if (next == 0x00) br->pos += 2;  // stuffed byte -- consume both, value is the literal 0xFF
            else return -1;                  // a real marker (restart, DNL, EOI, ...) -- stop before consuming it
        } else {
            br->pos++;
        }
        br->cur_byte = b;
        br->bit_pos = 8;
    }
    br->bit_pos--;
    return (br->cur_byte >> br->bit_pos) & 1;
}

static long br_get_bits(BitReader *br, int n) {
    long v = 0;
    for (int i = 0; i < n; i++) {
        const int b = br_get_bit(br);
        if (b < 0) return -1;
        v = (v << 1) | b;
    }
    return v;
}

// Resets to the next byte boundary and skips a restart marker (RST0-RST7,
// 0xFFD0-0xFFD7) if the stream is now sitting on one -- called between MCUs
// when a restart interval boundary is reached.
static void br_sync_to_restart(BitReader *br) {
    br->bit_pos = 0;
    if (br->pos + 1 < br->len && br->data[br->pos] == 0xFF && br->data[br->pos + 1] >= 0xD0 &&
        br->data[br->pos + 1] <= 0xD7)
        br->pos += 2;
}

static int decode_huffman_symbol(BitReader *br, const HuffTable *table) {
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        const int bit = br_get_bit(br);
        if (bit < 0) return -1;
        code = (code << 1) | bit;
        if (table->max_code[len] >= 0 && code <= table->max_code[len] && code >= table->min_code[len]) {
            const int idx = table->val_ptr[len] + (code - table->min_code[len]);
            if (idx < 0 || idx >= table->nvalues) return -1;
            return table->values[idx];
        }
    }
    return -1;
}

// Reads a JPEG-encoded signed value of `size` bits (spec Annex F.1.2.1's
// "EXTEND" procedure): the raw bits are the magnitude in an offset encoding
// where the top half of the range represents positive values and the
// bottom half represents negative ones.
static int extend_sign(long raw, int size) {
    if (size == 0) return 0;
    const long vt = 1L << (size - 1);
    if (raw < vt) return (int)(raw - (1L << size) + 1);
    return (int)raw;
}

static bool decode_block(BitReader *br, const HuffTable *dc_table, const HuffTable *ac_table, int *dc_pred, int block[64]) {
    memset(block, 0, 64 * sizeof(int));
    const int dc_sym = decode_huffman_symbol(br, dc_table);
    if (dc_sym < 0 || dc_sym > 11) return false;
    const long dc_bits = dc_sym > 0 ? br_get_bits(br, dc_sym) : 0;
    if (dc_sym > 0 && dc_bits < 0) return false;
    *dc_pred += extend_sign(dc_bits, dc_sym);
    block[0] = *dc_pred;
    int k = 1;
    while (k < 64) {
        const int rs = decode_huffman_symbol(br, ac_table);
        if (rs < 0) return false;
        const int run = rs >> 4, size = rs & 0x0F;
        if (size == 0) {
            if (run == 15) {
                k += 16;  // ZRL: 16 zero coefficients
                continue;
            }
            break;  // EOB
        }
        k += run;
        if (k >= 64) return false;
        const long bits = br_get_bits(br, size);
        if (bits < 0) return false;
        block[kZigzag[k]] = extend_sign(bits, size);
        k++;
    }
    return true;
}

// cosf: the C++ called std::cos on a float, which is cosf.
static float g_cos_table[8][8];
static Once g_cos_once = ONCE_INIT;

static void build_cos_table(void) {
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++) g_cos_table[x][u] = cosf((float)((2 * x + 1) * u) * 3.14159265358979323846f / 16.0f);
}

static float cu(int u) { return u == 0 ? 0.70710678118654752440f : 1.0f; }

// Separable 1D-row-then-1D-column IDCT (AAN-style scaled algorithm is
// faster, but this direct floating-point form is simpler to verify correct
// and fast enough -- these are decoded once, not per-frame). Operates in
// place: `block` holds dequantized natural-order coefficients in,
// spatial-domain samples (still centered on 0, caller adds the level
// shift) out.
static void idct8x8(float block[64]) {
    once_run(&g_cos_once, build_cos_table);
    float tmp[64];
    for (int y = 0; y < 8; y++) {  // Rows: for each row `y`, compute 1D IDCT along x.
        for (int x = 0; x < 8; x++) {
            float sum = 0.0f;
            for (int u = 0; u < 8; u++) sum += cu(u) * block[y * 8 + u] * g_cos_table[x][u];
            tmp[y * 8 + x] = sum * 0.5f;
        }
    }
    for (int x = 0; x < 8; x++) {  // Columns: for each column `x`, compute 1D IDCT along y.
        for (int y = 0; y < 8; y++) {
            float sum = 0.0f;
            for (int v = 0; v < 8; v++) sum += cu(v) * tmp[v * 8 + x] * g_cos_table[y][v];
            block[y * 8 + x] = sum * 0.5f;
        }
    }
}

static uint16_t read_u16be(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }

// --- Progressive scans (spec Annex G) --------------------------------------------------
//
// A progressive JPEG sends each block's coefficients over several scans:
// the DC terms first (then their lower bits), the AC bands after, each band
// first at reduced precision (successive approximation, `al` bits short)
// and then refined a bit at a time. The coefficients therefore accumulate
// in per-block buffers across scans and only become pixels once the last
// scan is in. Coefficients are kept in natural order.

static bool decode_dc_first(BitReader *br, const HuffTable *dc, int *pred, int al, int *coef) {
    const int s = decode_huffman_symbol(br, dc);
    if (s < 0 || s > 11) return false;
    const long bits = s > 0 ? br_get_bits(br, s) : 0;
    if (s > 0 && bits < 0) return false;
    *pred += extend_sign(bits, s);
    coef[0] = *pred * (1 << al);
    return true;
}

static bool decode_dc_refine(BitReader *br, int al, int *coef) {
    const int bit = br_get_bit(br);
    if (bit < 0) return false;
    if (bit) coef[0] |= 1 << al;
    return true;
}

// `eobrun`: how many more blocks of this band are all zero (an EOBn code
// covers a run of blocks, not just the rest of one).
static bool decode_ac_first(BitReader *br, const HuffTable *ac, int ss, int se, int al, int *eobrun, int *coef) {
    if (*eobrun > 0) {
        --*eobrun;
        return true;
    }
    for (int k = ss; k <= se;) {
        const int rs = decode_huffman_symbol(br, ac);
        if (rs < 0) return false;
        const int r = rs >> 4;
        const int sz = rs & 0x0F;
        if (sz == 0) {
            if (r < 15) {
                *eobrun = (1 << r) - 1;
                if (r > 0) {
                    const long extra = br_get_bits(br, r);
                    if (extra < 0) return false;
                    *eobrun += (int)extra;
                }
                break;
            }
            k += 16;  // ZRL
            continue;
        }
        k += r;
        if (k > 63) return false;
        const long bits = br_get_bits(br, sz);
        if (bits < 0) return false;
        coef[kZigzag[k]] = extend_sign(bits, sz) * (1 << al);
        k++;
    }
    return true;
}

static bool refine(BitReader *br, int *c, int p1, int m1) {
    const int bit = br_get_bit(br);
    if (bit < 0) return false;
    if (bit && (*c & p1) == 0) *c += *c >= 0 ? p1 : m1;
    return true;
}

// The refinement pass for an AC band: one more bit for every coefficient
// already nonzero, and newly nonzero ones (always +-1 << al) placed among
// the zeros (libjpeg's decode_mcu_AC_refine, step for step).
static bool decode_ac_refine(BitReader *br, const HuffTable *ac, int ss, int se, int al, int *eobrun, int *coef) {
    const int p1 = 1 << al;
    const int m1 = -p1;
    int k = ss;
    if (*eobrun <= 0) {
        for (; k <= se; k++) {
            const int rs = decode_huffman_symbol(br, ac);
            if (rs < 0) return false;
            int r = rs >> 4;
            const int sz = rs & 0x0F;
            int value = 0;
            if (sz != 0) {
                if (sz != 1) return false;
                const int bit = br_get_bit(br);
                if (bit < 0) return false;
                value = bit ? p1 : m1;
            } else if (r != 15) {
                *eobrun = 1 << r;
                if (r > 0) {
                    const long extra = br_get_bits(br, r);
                    if (extra < 0) return false;
                    *eobrun += (int)extra;
                }
                break;
            }
            // Skip `r` zero coefficients (refining the nonzero ones passed
            // on the way); the new value goes in the zero after them.
            while (k <= se) {
                int *c = &coef[kZigzag[k]];
                if (*c != 0) {
                    if (!refine(br, c, p1, m1)) return false;
                } else {
                    if (r == 0) break;
                    r--;
                }
                k++;
            }
            if (value != 0 && k <= se) coef[kZigzag[k]] = value;
        }
    }
    if (*eobrun > 0) {
        // The rest of the band is in an end-of-band run: only refinements.
        for (; k <= se; k++) {
            int *c = &coef[kZigzag[k]];
            if (*c != 0 && !refine(br, c, p1, m1)) return false;
        }
        --*eobrun;
    }
    return true;
}

// --- Decoder ------------------------------------------------------------------------------

typedef struct DecodeState {
    uint16_t quant_tables[4][64];
    HuffTable dc_tables[4], ac_tables[4];
    Component comps[3];
    int ncomps;
    int *coefs[3];
    int blocks_w[3], blocks_h[3];
} DecodeState;

static void state_free(DecodeState *s) {
    for (int i = 0; i < 4; i++) {
        free(s->dc_tables[i].values);
        free(s->ac_tables[i].values);
    }
    for (int i = 0; i < 3; i++) free(s->coefs[i]);
}

typedef struct ScanCtx {
    DecodeState *s;
    BitReader *br;
    bool progressive;
    int ss, se, ah, al;
    int eobrun;
} ScanCtx;

static bool scan_decode_block(ScanCtx *x, int ci, int bx, int by) {
    Component *c = &x->s->comps[ci];
    int *coef = x->s->coefs[ci] + ((size_t)by * (size_t)x->s->blocks_w[ci] + (size_t)bx) * 64;
    if (!x->progressive)
        return decode_block(x->br, &x->s->dc_tables[c->dc_table], &x->s->ac_tables[c->ac_table], &c->dc_pred, coef);
    if (x->ss == 0)
        return x->ah == 0 ? decode_dc_first(x->br, &x->s->dc_tables[c->dc_table], &c->dc_pred, x->al, coef)
                          : decode_dc_refine(x->br, x->al, coef);
    return x->ah == 0 ? decode_ac_first(x->br, &x->s->ac_tables[c->ac_table], x->ss, x->se, x->al, &x->eobrun, coef)
                      : decode_ac_refine(x->br, &x->s->ac_tables[c->ac_table], x->ss, x->se, x->al, &x->eobrun, coef);
}

static unsigned char *decode_fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return NULL;
}

// Everything after the marker walk: dequantize + IDCT each component's
// blocks into a plane, then upsample/convert to RGBA.
static unsigned char *render(const DecodeState *s, int width_v, int height_v, int h_max, int v_max, Str *out_error) {
    unsigned char *planes[3] = {NULL, NULL, NULL};
    int plane_w[3] = {0, 0, 0};
    for (int ci = 0; ci < s->ncomps; ci++) {
        plane_w[ci] = s->blocks_w[ci] * 8;
        planes[ci] = (unsigned char *)xcalloc((size_t)plane_w[ci] * (size_t)s->blocks_h[ci] * 8 + 1, 1);
        const uint16_t *q = s->quant_tables[s->comps[ci].quant_table];
        for (int by = 0; by < s->blocks_h[ci]; by++) {
            for (int bx = 0; bx < s->blocks_w[ci]; bx++) {
                const int *coef = s->coefs[ci] + ((size_t)by * (size_t)s->blocks_w[ci] + (size_t)bx) * 64;
                float fblock[64];
                for (int i = 0; i < 64; i++) fblock[i] = (float)(coef[i] * q[i]);
                idct8x8(fblock);
                const int px0 = bx * 8, py0 = by * 8;
                for (int yy = 0; yy < 8; yy++) {
                    for (int xx = 0; xx < 8; xx++) {
                        const int iv = clampi((int)lroundf(fblock[yy * 8 + xx] + 128.0f), 0, 255);
                        planes[ci][(size_t)(py0 + yy) * (size_t)plane_w[ci] + (size_t)(px0 + xx)] = (unsigned char)iv;
                    }
                }
            }
        }
    }
    // Plain malloc, not xmalloc: an absurd size is "out of memory", not an abort.
    unsigned char *out = (unsigned char *)malloc((size_t)width_v * (size_t)height_v * 4);
    if (out) {
        const Component *c = s->comps;
        for (int y = 0; y < height_v; y++) {
            for (int x = 0; x < width_v; x++) {
                unsigned char r, g, b;
                if (s->ncomps == 1) {
                    const int sx = x * c[0].h / h_max, sy = y * c[0].v / v_max;
                    r = g = b = planes[0][(size_t)sy * (size_t)plane_w[0] + (size_t)sx];
                } else {
                    const int sx0 = x * c[0].h / h_max, sy0 = y * c[0].v / v_max;
                    const int sx1 = x * c[1].h / h_max, sy1 = y * c[1].v / v_max;
                    const int sx2 = x * c[2].h / h_max, sy2 = y * c[2].v / v_max;
                    const float yv = planes[0][(size_t)sy0 * (size_t)plane_w[0] + (size_t)sx0];
                    const float cb = planes[1][(size_t)sy1 * (size_t)plane_w[1] + (size_t)sx1] - 128.0f;
                    const float cr = planes[2][(size_t)sy2 * (size_t)plane_w[2] + (size_t)sx2] - 128.0f;
                    const int rv = (int)lroundf(yv + 1.402f * cr);
                    const int gv = (int)lroundf(yv - 0.344136f * cb - 0.714136f * cr);
                    const int bv = (int)lroundf(yv + 1.772f * cb);
                    r = (unsigned char)clampi(rv, 0, 255);
                    g = (unsigned char)clampi(gv, 0, 255);
                    b = (unsigned char)clampi(bv, 0, 255);
                }
                const size_t di = ((size_t)y * (size_t)width_v + (size_t)x) * 4;
                out[di + 0] = r;
                out[di + 1] = g;
                out[di + 2] = b;
                out[di + 3] = 255;
            }
        }
    }
    for (int ci = 0; ci < 3; ci++) free(planes[ci]);
    if (!out) return decode_fail(out_error, "JPEG: out of memory");
    return out;
}

unsigned char *jpeg_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) return decode_fail(out_error, "not a JPEG file");
    DecodeState *s = (DecodeState *)xcalloc(1, sizeof *s);
    const char *err = NULL;
    int width_v = 0, height_v = 0;
    int restart_interval = 0;
    size_t pos = 2;
    bool have_sof = false, progressive = false, have_scan = false;
    int h_max = 1, v_max = 1, mcus_x = 0, mcus_y = 0;
    while (!err && pos + 4 <= len) {
        if (data[pos] != 0xFF) {
            err = "JPEG: malformed marker segment";
            break;
        }
        while (pos + 2 < len && data[pos + 1] == 0xFF) pos++;  // fill bytes before a marker
        const unsigned char marker = data[pos + 1];
        pos += 2;
        if (marker == 0xD9) break;                                               // EOI
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;     // no-length markers
        if (pos + 2 > len) {
            err = "JPEG: truncated marker";
            break;
        }
        const uint16_t seg_len = read_u16be(data + pos);
        if (seg_len < 2 || pos + seg_len > len) {
            err = "JPEG: truncated marker segment";
            break;
        }
        const unsigned char *seg = data + pos + 2;
        const uint16_t seg_data_len = (uint16_t)(seg_len - 2);
        if (marker == 0xDB) {  // DQT
            size_t p = 0;
            while (p < seg_data_len) {
                const int precision = seg[p] >> 4, table_id = seg[p] & 0x0F;
                p++;
                if (table_id > 3) {
                    err = "JPEG: invalid quantization table id";
                    break;
                }
                if (p + (size_t)(precision == 0 ? 64 : 128) > seg_data_len) {
                    err = "JPEG: truncated quantization table";
                    break;
                }
                for (int i = 0; i < 64; i++) {
                    if (precision == 0) {
                        s->quant_tables[table_id][kZigzag[i]] = seg[p];
                        p++;
                    } else {
                        s->quant_tables[table_id][kZigzag[i]] = read_u16be(seg + p);
                        p += 2;
                    }
                }
            }
        } else if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {  // SOF0/1: sequential, SOF2: progressive
            if (have_sof) {
                err = "JPEG: more than one frame";
                break;
            }
            if (seg_data_len < 6) {
                err = "JPEG: truncated frame header";
                break;
            }
            if (seg[0] != 8) {
                err = "JPEG: only 8-bit sample precision is supported";
                break;
            }
            progressive = marker == 0xC2;
            height_v = read_u16be(seg + 1);
            width_v = read_u16be(seg + 3);
            const int nc = seg[5];
            if (nc != 1 && nc != 3) {
                err = "JPEG: only grayscale or 3-component (YCbCr) images are supported";
                break;
            }
            if (width_v <= 0 || height_v <= 0) {
                err = "JPEG: no image size (DNL is not supported)";
                break;
            }
            if (seg_data_len < 6 + nc * 3) {
                err = "JPEG: truncated frame header";
                break;
            }
            s->ncomps = nc;
            for (int i = 0; i < nc && !err; i++) {
                const unsigned char *cp = seg + 6 + i * 3;
                Component *c = &s->comps[i];
                c->id = cp[0];
                c->h = cp[1] >> 4;
                c->v = cp[1] & 0x0F;
                c->quant_table = cp[2] & 0x03;
                if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) err = "JPEG: invalid sampling factors";
                if (c->h > h_max) h_max = c->h;
                if (c->v > v_max) v_max = c->v;
            }
            if (err) break;
            mcus_x = (width_v + 8 * h_max - 1) / (8 * h_max);
            mcus_y = (height_v + 8 * v_max - 1) / (8 * v_max);
            for (int i = 0; i < nc; i++) {
                s->blocks_w[i] = mcus_x * s->comps[i].h;
                s->blocks_h[i] = mcus_y * s->comps[i].v;
                s->coefs[i] = (int *)xcalloc((size_t)s->blocks_w[i] * (size_t)s->blocks_h[i] * 64, sizeof(int));
            }
            have_sof = true;
        } else if (marker >= 0xC3 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            err = "JPEG: only baseline, extended and progressive Huffman DCT are supported, not arithmetic/lossless";
            break;
        } else if (marker == 0xC4) {  // DHT
            size_t p = 0;
            while (p < seg_data_len) {
                const int table_class = seg[p] >> 4, table_id = seg[p] & 0x0F;
                p++;
                if (table_id > 3) {
                    err = "JPEG: invalid Huffman table id";
                    break;
                }
                if (p + 16 > seg_data_len) {
                    err = "JPEG: truncated Huffman table";
                    break;
                }
                HuffTable *t = table_class == 0 ? &s->dc_tables[table_id] : &s->ac_tables[table_id];
                int counts[17] = {0};
                int total = 0;
                for (int i = 1; i <= 16; i++) {
                    counts[i] = seg[p + (size_t)i - 1];
                    total += counts[i];
                }
                p += 16;
                if (p + (size_t)total > seg_data_len) {
                    err = "JPEG: truncated Huffman table";
                    break;
                }
                free(t->values);
                t->values = (uint8_t *)xmalloc((size_t)total + 1);
                memcpy(t->values, seg + p, (size_t)total);
                t->nvalues = total;
                memcpy(t->counts, counts, sizeof counts);
                p += (size_t)total;
                huff_build(t);
                t->present = true;
            }
        } else if (marker == 0xDD) {  // DRI
            restart_interval = read_u16be(seg);
        } else if (marker == 0xDA) {  // SOS
            if (!have_sof) {
                err = "JPEG: SOS before SOF";
                break;
            }
            const int ns = seg[0];
            if (ns < 1 || ns > 4 || seg_data_len < 4 + ns * 2) {
                err = "JPEG: invalid scan header";
                break;
            }
            int scan_comps[4];
            int nscan = 0;
            for (int i = 0; i < ns && !err; i++) {
                const int cid = seg[1 + i * 2];
                const int tables = seg[2 + i * 2];
                bool found = false;
                for (int ci = 0; ci < s->ncomps; ci++) {
                    if (s->comps[ci].id != cid) continue;
                    s->comps[ci].dc_table = (tables >> 4) & 0x03;
                    s->comps[ci].ac_table = tables & 0x03;
                    scan_comps[nscan++] = ci;
                    found = true;
                    break;
                }
                if (!found) err = "JPEG: SOS references an undeclared component";
            }
            if (err) break;
            const int ss = seg[1 + ns * 2], se = seg[2 + ns * 2];
            const int ah = seg[3 + ns * 2] >> 4, al = seg[3 + ns * 2] & 0x0F;
            if (progressive && (ss > se || se > 63 || (ss == 0 && se != 0) || (ss > 0 && ns != 1) || al > 13)) {
                err = "JPEG: invalid progressive scan parameters";
                break;
            }
            for (int i = 0; i < nscan; i++) {
                const Component *c = &s->comps[scan_comps[i]];
                const bool need_dc = !progressive || (ss == 0 && ah == 0);
                const bool need_ac = !progressive || ss > 0;
                if ((need_dc && !s->dc_tables[c->dc_table].present) || (need_ac && !s->ac_tables[c->ac_table].present))
                    err = "JPEG: scan references an undefined Huffman table";
            }
            if (err) break;
            const size_t scan_start = pos + seg_len;
            BitReader br = {data + scan_start, len - scan_start, 0, 0, 0};
            for (int ci = 0; ci < s->ncomps; ci++) s->comps[ci].dc_pred = 0;
            ScanCtx x = {s, &br, progressive, ss, se, ah, al, 0};
            int units_since_restart = 0;
            if (nscan == 1) {
                const int ci = scan_comps[0];
                const int comp_w = (width_v * s->comps[ci].h + h_max - 1) / h_max;
                const int comp_h = (height_v * s->comps[ci].v + v_max - 1) / v_max;
                const int bw = (comp_w + 7) / 8, bh = (comp_h + 7) / 8;
                for (int by = 0; by < bh && !err; by++) {
                    for (int bx = 0; bx < bw && !err; bx++) {
                        if (!scan_decode_block(&x, ci, bx, by)) {
                            err = "JPEG: corrupt entropy-coded data";
                            break;
                        }
                        const bool last = by == bh - 1 && bx == bw - 1;
                        if (restart_interval > 0 && ++units_since_restart >= restart_interval && !last) {
                            br_sync_to_restart(&br);
                            for (int k = 0; k < s->ncomps; k++) s->comps[k].dc_pred = 0;
                            x.eobrun = 0;
                            units_since_restart = 0;
                        }
                    }
                }
            } else {
                for (int my = 0; my < mcus_y && !err; my++) {
                    for (int mx = 0; mx < mcus_x && !err; mx++) {
                        for (int i = 0; i < nscan && !err; i++) {
                            const int ci = scan_comps[i];
                            for (int by = 0; by < s->comps[ci].v && !err; by++) {
                                for (int bx = 0; bx < s->comps[ci].h && !err; bx++) {
                                    if (!scan_decode_block(&x, ci, mx * s->comps[ci].h + bx, my * s->comps[ci].v + by))
                                        err = "JPEG: corrupt entropy-coded data";
                                }
                            }
                        }
                        if (err) break;
                        const bool last = my == mcus_y - 1 && mx == mcus_x - 1;
                        if (restart_interval > 0 && ++units_since_restart >= restart_interval && !last) {
                            br_sync_to_restart(&br);
                            for (int k = 0; k < s->ncomps; k++) s->comps[k].dc_pred = 0;
                            x.eobrun = 0;
                            units_since_restart = 0;
                        }
                    }
                }
            }
            if (err) break;
            have_scan = true;
            size_t next = scan_start;
            while (next + 1 < len &&
                   !(data[next] == 0xFF && data[next + 1] != 0x00 && !(data[next + 1] >= 0xD0 && data[next + 1] <= 0xD7)))
                next++;
            pos = next;
            continue;
        }
        if (err) break;
        pos += seg_len;
    }
    unsigned char *out = NULL;
    if (err) {
        decode_fail(out_error, err);
    } else if (!have_scan) {
        decode_fail(out_error, "JPEG: no scan data found (missing SOS)");
    } else {
        out = render(s, width_v, height_v, h_max, v_max, out_error);
        if (out) {
            *width = width_v;
            *height = height_v;
        }
    }
    state_free(s);
    free(s);
    return out;
}

// ===================== Encoder =====================
//
// Standard Annex-K quantization/Huffman tables below are used as reasonable
// defaults, not because encode/decode round-trip correctness depends on
// matching the spec's published byte values exactly: a JFIF DQT/DHT segment
// is self-describing (the file carries whatever table it actually used), so
// any *valid* table produces a fully spec-compliant, independently-decodable
// baseline JPEG. Using the well-known standard tables is still the right
// choice for broad interoperability with real-world decoders.

static void write_u16be(Str *out, uint16_t v) {
    str_push(out, (char)((v >> 8) & 0xFF));
    str_push(out, (char)(v & 0xFF));
}

// Standard IJG luminance/chrominance base quantization tables (natural,
// row-major order -- spec Annex K.1), scaled per component/quality by
// scale_quant_value below.
static const int kBaseQuantLuma[64] = {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55,
                                     14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
                                     18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
                                     49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
static const int kBaseQuantChroma[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                                       24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                       99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                       99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

// Standard IJG quality->scale formula (jcparam.c's jpeg_quality_scaling +
// the base-table application it feeds): quality 50 reproduces the base
// table unchanged; below/above 50 scales down/up asymmetrically. Baseline
// 8-bit precision requires every quantization value to fit one byte
// (1-255), hence the clamp.
static uint16_t scale_quant_value(int base_val, int quality) {
    quality = clampi(quality, 1, 100);
    const int scale = quality < 50 ? (5000 / quality) : (200 - quality * 2);
    const int v = (base_val * scale + 50) / 100;
    return (uint16_t)clampi(v, 1, 255);
}

static void build_quant_table(const int base[64], int quality, uint16_t out_natural[64]) {
    for (int i = 0; i < 64; i++) out_natural[i] = scale_quant_value(base[i], quality);
}

// Standard Annex-K Huffman tables: bits[1..16] = how many codes of each
// length (bits[0] unused, kept for 1-indexing symmetry with the spec's own
// numbering); vals = symbols in code order, length-major. DC symbols are
// literal size categories (0-11); AC symbols pack (run<<4|size), 0x00 =
// EOB, 0xF0 = ZRL (16 zero run).
static const uint8_t kDcLumaBits[17] = {0, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t kDcLumaVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kDcChromaBits[17] = {0, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t kDcChromaVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kAcLumaBits[17] = {0, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t kAcLumaVals[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
    0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
static const uint8_t kAcChromaBits[17] = {0, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
static const uint8_t kAcChromaVals[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
    0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
    0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36,
    0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba,
    0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

typedef struct EncodeHuffEntry {
    uint16_t code;
    uint8_t length;
} EncodeHuffEntry;

// Canonical Huffman code assignment (spec Annex C, Figure C.2) in the
// encode direction (symbol -> code/length).
static void build_encode_huff_table(const uint8_t bits[17], const uint8_t *vals, EncodeHuffEntry table[256]) {
    memset(table, 0, 256 * sizeof *table);
    int code = 0;
    int vi = 0;
    for (int len = 1; len <= 16; len++) {
        for (int i = 0; i < bits[len]; i++) {
            const uint8_t symbol = vals[vi++];
            table[symbol].code = (uint16_t)code;
            table[symbol].length = (uint8_t)len;
            code++;
        }
        code <<= 1;
    }
}

typedef struct BitWriter {
    uint32_t acc;
    int nbits;
    Str *out;
} BitWriter;

static void bw_emit_byte(BitWriter *bw, unsigned char b) {
    str_push(bw->out, (char)b);
    if (b == 0xFF) str_push(bw->out, (char)0x00);
}

static void bw_put_bits(BitWriter *bw, uint32_t value, int nbits) {
    if (nbits <= 0) return;
    bw->acc = (bw->acc << nbits) | (value & ((1u << nbits) - 1u));
    bw->nbits += nbits;
    while (bw->nbits >= 8) {
        bw->nbits -= 8;
        bw_emit_byte(bw, (unsigned char)((bw->acc >> bw->nbits) & 0xFF));
    }
}

static void bw_put_huff(BitWriter *bw, const EncodeHuffEntry *table, int symbol) {
    bw_put_bits(bw, table[symbol].code, table[symbol].length);
}

static void bw_flush(BitWriter *bw) {
    if (bw->nbits > 0) {
        const unsigned char byte =
            (unsigned char)(((bw->acc << (8 - bw->nbits)) | ((1u << (8 - bw->nbits)) - 1u)) & 0xFF);
        bw_emit_byte(bw, byte);
        bw->nbits = 0;
    }
}

static int value_category(int v) {
    int m = v < 0 ? -v : v;
    int size = 0;
    while (m) {
        size++;
        m >>= 1;
    }
    return size;
}

static uint32_t value_bits(int v, int size) {
    if (v >= 0) return (uint32_t)v;
    return (uint32_t)(v + (1 << size) - 1);
}

static int clamp_to_category(int v, int max_category) {
    const int limit = (1 << max_category) - 1;
    return clampi(v, -limit, limit);
}

#define MAX_DC_CATEGORY 11
#define MAX_AC_CATEGORY 10

static void fdct8x8(float block[64]) {
    once_run(&g_cos_once, build_cos_table);
    float tmp[64];
    for (int y = 0; y < 8; y++) {
        for (int u = 0; u < 8; u++) {
            float sum = 0.0f;
            for (int x = 0; x < 8; x++) sum += block[y * 8 + x] * g_cos_table[x][u];
            tmp[y * 8 + u] = sum * cu(u) * 0.5f;
        }
    }
    for (int u = 0; u < 8; u++) {
        for (int v = 0; v < 8; v++) {
            float sum = 0.0f;
            for (int y = 0; y < 8; y++) sum += tmp[y * 8 + u] * g_cos_table[y][v];
            block[v * 8 + u] = sum * cu(v) * 0.5f;
        }
    }
}

static float sample_plane(const float *plane, int w, int h, int x, int y) {
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    return plane[(size_t)y * (size_t)w + (size_t)x];
}

static void extract_block(const float *plane, int w, int h, int bx0, int by0, float block[64]) {
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) block[y * 8 + x] = sample_plane(plane, w, h, bx0 + x, by0 + y) - 128.0f;
}

static void write_block_entropy(BitWriter *bw, const EncodeHuffEntry *dc_table, const EncodeHuffEntry *ac_table,
                                const int zz[64], int *dc_pred) {
    const int dc_diff = clamp_to_category(zz[0] - *dc_pred, MAX_DC_CATEGORY);
    *dc_pred += dc_diff;
    const int dc_size = value_category(dc_diff);
    bw_put_huff(bw, dc_table, dc_size);
    if (dc_size > 0) bw_put_bits(bw, value_bits(dc_diff, dc_size), dc_size);
    int run = 0;
    for (int k = 1; k < 64; k++) {
        const int v = clamp_to_category(zz[k], MAX_AC_CATEGORY);
        if (v == 0) {
            run++;
            continue;
        }
        while (run > 15) {
            bw_put_huff(bw, ac_table, 0xF0);
            run -= 16;
        }
        const int size = value_category(v);
        bw_put_huff(bw, ac_table, (run << 4) | size);
        bw_put_bits(bw, value_bits(v, size), size);
        run = 0;
    }
    if (run > 0) bw_put_huff(bw, ac_table, 0x00);
}

static void write_dqt_segment(Str *out, int id, const uint16_t q_natural[64]) {
    str_push(out, (char)0xFF);
    str_push(out, (char)0xDB);
    write_u16be(out, (uint16_t)(2 + 1 + 64));
    str_push(out, (char)(id & 0x0F));  // precision nibble 0 (8-bit) | table id
    for (int k = 0; k < 64; k++) str_push(out, (char)(q_natural[kZigzag[k]] & 0xFF));
}

static void write_dht_segment(Str *out, int table_class, int id, const uint8_t bits[17], const uint8_t *vals) {
    int nvals = 0;
    for (int i = 1; i <= 16; i++) nvals += bits[i];
    str_push(out, (char)0xFF);
    str_push(out, (char)0xC4);
    write_u16be(out, (uint16_t)(2 + 1 + 16 + nvals));
    str_push(out, (char)((table_class << 4) | id));
    for (int i = 1; i <= 16; i++) str_push(out, (char)bits[i]);
    for (int i = 0; i < nvals; i++) str_push(out, (char)vals[i]);
}

static void quantize(const float block[64], const uint16_t q[64], int zz[64]) {
    for (int k = 0; k < 64; k++) zz[k] = (int)lroundf(block[kZigzag[k]] / (float)q[kZigzag[k]]);
}

void jpeg_encode(int width, int height, int comp, const unsigned char *pixels, int stride_bytes, int quality, Str *out) {
    if (width <= 0 || height <= 0) return;
    if (comp != 1 && comp != 3 && comp != 4) return;
    const bool color = comp != 1;
    const size_t npix = (size_t)width * (size_t)height;
    float *plane_y = (float *)xmalloc(xmul(npix, sizeof(float)));
    float *plane_cb = color ? (float *)xmalloc(xmul(npix, sizeof(float))) : NULL;
    float *plane_cr = color ? (float *)xmalloc(xmul(npix, sizeof(float))) : NULL;
    for (int y = 0; y < height; y++) {
        const unsigned char *row = pixels + (size_t)y * (size_t)stride_bytes;
        for (int x = 0; x < width; x++) {
            const size_t idx = (size_t)y * (size_t)width + (size_t)x;
            if (!color) {
                plane_y[idx] = (float)row[x];
                continue;
            }
            const unsigned char *px = row + (size_t)x * (size_t)comp;
            const float r = (float)px[0], g = (float)px[1], b = (float)px[2];
            plane_y[idx] = 0.299f * r + 0.587f * g + 0.114f * b;
            plane_cb[idx] = -0.168736f * r - 0.331264f * g + 0.5f * b + 128.0f;
            plane_cr[idx] = 0.5f * r - 0.418688f * g - 0.081312f * b + 128.0f;
        }
    }
    uint16_t q_luma[64], q_chroma[64];
    build_quant_table(kBaseQuantLuma, quality, q_luma);
    if (color) build_quant_table(kBaseQuantChroma, quality, q_chroma);
    EncodeHuffEntry *huff = (EncodeHuffEntry *)xmalloc(4 * 256 * sizeof *huff);
    EncodeHuffEntry *dc_luma = huff, *ac_luma = huff + 256, *dc_chroma = huff + 512, *ac_chroma = huff + 768;
    build_encode_huff_table(kDcLumaBits, kDcLumaVals, dc_luma);
    build_encode_huff_table(kAcLumaBits, kAcLumaVals, ac_luma);
    if (color) {
        build_encode_huff_table(kDcChromaBits, kDcChromaVals, dc_chroma);
        build_encode_huff_table(kAcChromaBits, kAcChromaVals, ac_chroma);
    }
    str_push(out, (char)0xFF);
    str_push(out, (char)0xD8);  // SOI
    str_push(out, (char)0xFF);
    str_push(out, (char)0xE0);  // APP0 (JFIF)
    write_u16be(out, 16);
    str_append(out, SV_LIT("JFIF"));
    str_push(out, (char)0x00);
    str_push(out, (char)0x01);  // version 1.01
    str_push(out, (char)0x01);
    str_push(out, (char)0x00);  // density units: none, aspect ratio only
    write_u16be(out, 1);         // Xdensity
    write_u16be(out, 1);         // Ydensity
    str_push(out, (char)0x00);   // no thumbnail
    str_push(out, (char)0x00);
    write_dqt_segment(out, 0, q_luma);
    if (color) write_dqt_segment(out, 1, q_chroma);
    const int nc = color ? 3 : 1;
    str_push(out, (char)0xFF);
    str_push(out, (char)0xC0);  // SOF0
    write_u16be(out, (uint16_t)(2 + 1 + 2 + 2 + 1 + 3 * nc));
    str_push(out, (char)8);  // 8-bit sample precision
    write_u16be(out, (uint16_t)height);
    write_u16be(out, (uint16_t)width);
    str_push(out, (char)nc);
    str_push(out, (char)1);
    str_push(out, (char)0x11);
    str_push(out, (char)0);  // quant table 0 (luma)
    if (color) {
        str_push(out, (char)2);
        str_push(out, (char)0x11);
        str_push(out, (char)1);  // quant table 1 (chroma)
        str_push(out, (char)3);
        str_push(out, (char)0x11);
        str_push(out, (char)1);
    }
    write_dht_segment(out, 0, 0, kDcLumaBits, kDcLumaVals);
    write_dht_segment(out, 1, 0, kAcLumaBits, kAcLumaVals);
    if (color) {
        write_dht_segment(out, 0, 1, kDcChromaBits, kDcChromaVals);
        write_dht_segment(out, 1, 1, kAcChromaBits, kAcChromaVals);
    }
    str_push(out, (char)0xFF);
    str_push(out, (char)0xDA);  // SOS
    write_u16be(out, (uint16_t)(2 + 1 + 2 * nc + 3));
    str_push(out, (char)nc);
    str_push(out, (char)1);
    str_push(out, (char)0x00);  // component 1: DC table 0, AC table 0
    if (color) {
        str_push(out, (char)2);
        str_push(out, (char)0x11);  // component 2: DC table 1, AC table 1
        str_push(out, (char)3);
        str_push(out, (char)0x11);
    }
    str_push(out, (char)0);   // Ss
    str_push(out, (char)63);  // Se
    str_push(out, (char)0);   // Ah/Al
    Str scan = STR_INIT;
    BitWriter bw = {0, 0, &scan};
    const int mcus_x = (width + 7) / 8, mcus_y = (height + 7) / 8;
    int dc_pred_y = 0, dc_pred_cb = 0, dc_pred_cr = 0;
    for (int my = 0; my < mcus_y; my++) {
        for (int mx = 0; mx < mcus_x; mx++) {
            const int bx0 = mx * 8, by0 = my * 8;
            float block[64];
            int zz[64];
            extract_block(plane_y, width, height, bx0, by0, block);
            fdct8x8(block);
            quantize(block, q_luma, zz);
            write_block_entropy(&bw, dc_luma, ac_luma, zz, &dc_pred_y);
            if (color) {
                extract_block(plane_cb, width, height, bx0, by0, block);
                fdct8x8(block);
                quantize(block, q_chroma, zz);
                write_block_entropy(&bw, dc_chroma, ac_chroma, zz, &dc_pred_cb);
                extract_block(plane_cr, width, height, bx0, by0, block);
                fdct8x8(block);
                quantize(block, q_chroma, zz);
                write_block_entropy(&bw, dc_chroma, ac_chroma, zz, &dc_pred_cr);
            }
        }
    }
    bw_flush(&bw);
    str_append(out, str_view(&scan));
    str_free(&scan);
    str_push(out, (char)0xFF);
    str_push(out, (char)0xD9);  // EOI
    free(huff);
    free(plane_cr);
    free(plane_cb);
    free(plane_y);
}
