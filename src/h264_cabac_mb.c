// CABAC slice data for the H.264 decoder (7.3.4, 7.3.5, 9.3): the
// binarizations of the macroblock-layer syntax elements and the context
// index increments that pick their context variables from the neighbouring
// macroblocks and blocks. The arithmetic engine is h264_cabac.c's.

#include <stdlib.h>
#include <string.h>

#include "h264_internal.h"

static int imin(int a, int b) { return a < b ? a : b; }

// ctxIdxInc of significant_coeff_flag / last_significant_coeff_flag for
// frame-coded 8x8 blocks (Table 9-43), by coefficient index.
static const uint8_t kSig8x8[63] = {
    0, 1, 2, 3, 4,  5,  5,  4,  4, 3, 3,  4,  4,  4,  5,  5,  4,  4,  4,  4,  3,  3,  6, 7, 7, 7, 8,  9,  10, 9,  8,  7,
    7, 6, 11, 12, 13, 11, 6, 7, 8, 9, 14, 10, 9,  8,  6,  11, 12, 13, 11, 6,  9,  14, 10, 9, 11, 12, 13, 11, 14, 10, 12,
};
static const uint8_t kLast8x8[63] = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8,
};

// ctxBlockCat: 0 Intra16x16 DC, 1 Intra16x16 AC, 2 luma 4x4, 3 chroma DC,
// 4 chroma AC, 5 luma 8x8. Context offsets per category (Table 9-40).
static const int kCbfBase[6] = {85, 89, 93, 97, 101, 1012};
static const int kSigBase[6] = {105 + 0, 105 + 15, 105 + 29, 105 + 44, 105 + 47, 402};
static const int kLastBase[6] = {166 + 0, 166 + 15, 166 + 29, 166 + 44, 166 + 47, 417};
static const int kAbsBase[6] = {227 + 0, 227 + 10, 227 + 20, 227 + 30, 227 + 39, 426};


// Parses CABAC macroblocks for an H264MbDecoder: its neighbours and the
// macroblock being decoded.
typedef struct CabacParser {
    H264MbDecoder *m;
    H264Cabac *c;
    bool last_dqp_nonzero;
} CabacParser;

static bool cmp_skip_flag(CabacParser *p) {
    const bool b = p->m->ctx_->sh->type == H264_SLICE_B;
    int inc = 0;
    const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0);
    if (a && !a->skip) ++inc;
    const H264MbInfo *t = h264_mb_neighbor(p->m, 0, -1);
    if (t && !t->skip) ++inc;
    return h264_cabac_decision(p->c, (b ? 24 : 11) + inc) != 0;
}

// The neighbouring block covering luma sample (x, y) relative to the
// macroblock (x or y may be -1): its macroblock and raster 4x4 index;
// NULL when unavailable.
static const H264MbInfo *cmp_block(const CabacParser *p, int x, int y, int *blk) {
    const H264MbInfo *mb = NULL;
    if (x < 0) mb = h264_mb_neighbor(p->m, -1, 0);
    else if (y < 0) mb = h264_mb_neighbor(p->m, 0, -1);
    else mb = p->m->cur_;
    *blk = ((y & 15) >> 2) * 4 + ((x & 15) >> 2);
    return mb;
}

static bool cmp_transform8x8_flag(CabacParser *p) {
    int inc = 0;
    const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0);
    if (a && a->t8) ++inc;
    const H264MbInfo *t = h264_mb_neighbor(p->m, 0, -1);
    if (t && t->t8) ++inc;
    return h264_cabac_decision(p->c, 399 + inc) != 0;
}

// mb_type of an intra macroblock (Table 9-36), prefix context `base`
// (3 in I slices, 17/32 for the suffix in P/B slices).
static int cmp_intra_mb_type(CabacParser *p, int base, bool intra_slice) {
    if (intra_slice) {
        int inc = 0;
        {
            const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0);
            if (a && !a->i4) ++inc;
        }
        {
            const H264MbInfo *t = h264_mb_neighbor(p->m, 0, -1);
            if (t && !t->i4) ++inc;
        }
        if (h264_cabac_decision(p->c, base + inc) == 0) return 0;
        base += 2;
    } else {
        if (h264_cabac_decision(p->c, base) == 0) return 0;
    }
    if (h264_cabac_terminate(p->c)) return 25;  // I_PCM
    const int s = intra_slice ? 1 : 0;
    int t = 1 + 12 * h264_cabac_decision(p->c, base + 1);
    if (h264_cabac_decision(p->c, base + 2)) t += 4 + 4 * h264_cabac_decision(p->c, base + 2 + s);
    t += 2 * h264_cabac_decision(p->c, base + 3 + s);
    t += h264_cabac_decision(p->c, base + 3 + 2 * s);
    return t;
}

static int cmp_chroma_pred_mode(CabacParser *p) {
    int inc = 0;
    {
        const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0);
        if (a && a->intra && !a->pcm && a->chroma_pred != 0) ++inc;
    }
    {
        const H264MbInfo *t = h264_mb_neighbor(p->m, 0, -1);
        if (t && t->intra && !t->pcm && t->chroma_pred != 0) ++inc;
    }
    if (h264_cabac_decision(p->c, 64 + inc) == 0) return 0;
    if (h264_cabac_decision(p->c, 67) == 0) return 1;
    return h264_cabac_decision(p->c, 67) == 0 ? 2 : 3;
}

static int ref_idx_cond(const CabacParser *p, int list, int nx, int ny) {
    int blk = 0;
    const H264MbInfo *n = cmp_block(p, nx, ny, &blk);
    if (!n || n->intra || n->skip) return 0;
    const int b8 = (blk >> 3) * 2 + ((blk & 3) >> 1);
    if (n->direct16 || n->sub_direct[b8]) return 0;
    return n->ref[list][b8] > 0 ? 1 : 0;
}

// ref_idx_lX for the partition whose top-left 4x4 block is at (x, y).
static int cmp_ref_idx(CabacParser *p, int list, int x, int y) {
    int ctx = ref_idx_cond(p, list, x - 1, y) + 2 * ref_idx_cond(p, list, x, y - 1);
    int ref = 0;
    while (h264_cabac_decision(p->c, 54 + ctx)) {
        ++ref;
        ctx = (ctx >> 2) + 4;
        if (ref >= 32) return -1;
    }
    return ref;
}

// One component of mvd_lX for the (sub-)partition whose top-left 4x4
// block is at (x, y): UEG3, signed, prefix cMax 9.
static int cmp_mvd(CabacParser *p, int list, int comp, int x, int y) {
    int sum = 0;
    int blk = 0;
    {
        const H264MbInfo *a = cmp_block(p, x - 1, y, &blk);
        if (a) sum += a->mvd[list][blk][comp];
    }
    {
        const H264MbInfo *b = cmp_block(p, x, y - 1, &blk);
        if (b) sum += b->mvd[list][blk][comp];
    }
    const int base = comp == 0 ? 40 : 47;
    if (!h264_cabac_decision(p->c, base + (sum > 2 ? 1 : 0) + (sum > 32 ? 1 : 0))) return 0;
    int v = 1;
    int ctx = base + 3;
    while (v < 9 && h264_cabac_decision(p->c, ctx)) {
        if (v < 4) ++ctx;
        ++v;
    }
    if (v >= 9) {
        int k = 3;
        while (h264_cabac_bypass(p->c)) {
            v += 1 << k;
            if (++k > 24) return 0;
        }
        while (k--) v += h264_cabac_bypass(p->c) << k;
    }
    return h264_cabac_bypass(p->c) ? -v : v;
}

// condTermFlagN is 1 when the neighbouring 8x8 block coded no luma.
static int cbp_outside(const H264MbInfo *n, int b8) {
    if (!n || n->pcm) return 0;
    if (!n->skip && ((n->cbp >> b8) & 1)) return 0;
    return 1;
}

static int cbp_chroma(const H264MbInfo *n) { return !n ? 0 : (n->pcm ? 2 : (n->skip ? 0 : (n->cbp >> 4))); }

// coded_block_pattern: four luma bits (FL, each with its own context) and
// the chroma part (TU, cMax 2) (9.3.3.1.1.4).
static int cmp_cbp(CabacParser *p) {
    const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0), *t = h264_mb_neighbor(p->m, 0, -1);
    // condTermFlagN is 1 when the neighbouring 8x8 block coded no luma.
    int cbp = 0;
    for (int b8 = 0; b8 < 4; ++b8) {
        const int x8 = b8 & 1, y8 = b8 >> 1;
        const int ca = x8 ? !((cbp >> (b8 - 1)) & 1) : cbp_outside(a, b8 + 1);
        const int cb = y8 ? !((cbp >> (b8 - 2)) & 1) : cbp_outside(t, b8 + 2);
        cbp |= h264_cabac_decision(p->c, 73 + ca + 2 * cb) << b8;
    }
    const int ca = cbp_chroma(a), cb = cbp_chroma(t);
    if (h264_cabac_decision(p->c, 77 + (ca > 0) + 2 * (cb > 0)) == 0) return cbp;
    return cbp | ((1 + h264_cabac_decision(p->c, 77 + 4 + (ca == 2) + 2 * (cb == 2))) << 4);
}

static int cmp_qp_delta(CabacParser *p) {
    if (!h264_cabac_decision(p->c, 60 + (p->last_dqp_nonzero ? 1 : 0))) return 0;
    int k = 1;
    int ctx = 62;
    while (h264_cabac_decision(p->c, ctx)) {
        ctx = 63;
        if (++k > 52) return 0;
    }
    return (k & 1) ? (k + 1) / 2 : -(k / 2);
}

static int cbf_cond(const CabacParser *p, int cat, int c, int bx, int by, int unavailable, bool left) {
    if (cat == 0 || cat == 3) {
        const H264MbInfo *n = left ? h264_mb_neighbor(p->m, -1, 0) : h264_mb_neighbor(p->m, 0, -1);
        if (!n) return unavailable;
        return (n->cbf_dc >> (cat == 0 ? 0 : 1 + c)) & 1;
    }
    if (cat == 4) {
        const H264MbInfo *n = NULL;
        int idx = 0;
        if (left) {
            if (bx > 0) {
                n = p->m->cur_;
                idx = by * 2;
            } else {
                n = h264_mb_neighbor(p->m, -1, 0);
                idx = by * 2 + 1;
            }
        } else if (by > 0) {
            n = p->m->cur_;
            idx = bx;
        } else {
            n = h264_mb_neighbor(p->m, 0, -1);
            idx = 2 + bx;
        }
        if (!n) return unavailable;
        return n->nzc[c][idx] > 0 ? 1 : 0;
    }
    int blk = 0;
    const H264MbInfo *n = left ? cmp_block(p, bx * 4 - 1, by * 4, &blk) : cmp_block(p, bx * 4, by * 4 - 1, &blk);
    if (!n) return unavailable;
    return n->nz[blk] > 0 ? 1 : 0;
}

// coded_block_flag's ctxIdxInc (9.3.3.1.1.9) for block (bx, by) of
// category `cat` (chroma component `c` for 3 and 4).
static int cmp_cbf(CabacParser *p, int cat, int c, int bx, int by) {
    const int unavailable = p->m->cur_->intra ? 1 : 0;
    return kCbfBase[cat] + cbf_cond(p, cat, c, bx, by, unavailable, true) + 2 * cbf_cond(p, cat, c, bx, by, unavailable, false);
}

// residual_block_cabac (7.3.5.3.3): returns the number of nonzero
// coefficients (0 when coded_block_flag is 0), levels written through
// `scan` (from index `start`) into `out`. `cbf_ctx` < 0: no
// coded_block_flag (an 8x8 block in 4:2:0).
static int cmp_residual_block(CabacParser *p, int cat, int cbf_ctx, int max_coeff, int16_t *out, const uint8_t *scan, int start) {
    if (cbf_ctx >= 0 && !h264_cabac_decision(p->c, cbf_ctx)) return 0;
    int idx[64];
    int count = 0;
    const int sig = kSigBase[cat], last = kLastBase[cat];
    int i = 0;
    for (; i < max_coeff - 1; ++i) {
        const int inc = cat == 5 ? kSig8x8[i] : (cat == 3 ? imin(i, 2) : i);
        if (h264_cabac_decision(p->c, sig + inc)) {
            idx[count++] = i;
            const int linc = cat == 5 ? kLast8x8[i] : (cat == 3 ? imin(i, 2) : i);
            if (h264_cabac_decision(p->c, last + linc)) break;
        }
    }
    if (i == max_coeff - 1) idx[count++] = max_coeff - 1;
    const int abs_base = kAbsBase[cat];
    int eq1 = 0, gt1 = 0;
    for (int k = count - 1; k >= 0; --k) {
        int abs = 1;
        if (h264_cabac_decision(p->c, abs_base + (gt1 != 0 ? 0 : imin(4, 1 + eq1)))) {
            const int ctx = abs_base + 5 + imin(4 - (cat == 3 ? 1 : 0), gt1);
            abs = 2;
            while (abs < 15 && h264_cabac_decision(p->c, ctx)) ++abs;
            if (abs >= 15) {
                int j = 0;
                while (h264_cabac_bypass(p->c)) {
                    if (++j > 23) return -1;
                }
                int v = 1;
                while (j--) v = 2 * v + h264_cabac_bypass(p->c);
                abs = v + 14;
            }
        }
        if (abs == 1) ++eq1;
        else ++gt1;
        out[scan[start + idx[k]]] = (int16_t)(h264_cabac_bypass(p->c) ? -abs : abs);
    }
    return count;
}

static bool cmp_residual(CabacParser *p, H264MbData *d) {
    H264MbInfo *mi = p->m->cur_;
    static const uint8_t kRaster[4] = {0, 1, 2, 3};
    static const uint8_t kBlkX[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
    static const uint8_t kBlkY[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
    if (d->kind == H264_MB_I16) {
        memset(d->dc_luma, 0, sizeof(d->dc_luma));
        const int n = cmp_residual_block(p, 0, cmp_cbf(p, 0, 0, 0, 0), 16, d->dc_luma, h264_zigzag4x4, 0);
        if (n < 0) return false;
        d->has_dc_luma = n > 0;
        if (n > 0) mi->cbf_dc |= 1;
    }
    for (int b = 0; b < 16; ++b) {
        const int b8 = b >> 2;
        if (!(d->cbp & (1 << b8))) continue;
        const int bx = kBlkX[b], by = kBlkY[b], blk = by * 4 + bx;
        if (d->t8) {
            if ((b & 3) != 0) continue;
            memset(d->coef8[b8], 0, sizeof(d->coef8[b8]));
            const int n = cmp_residual_block(p, 5, -1, 64, d->coef8[b8], h264_zigzag8x8, 0);
            if (n < 0) return false;
            if (n > 0) d->coded8 |= (uint8_t)(1 << b8);
            for (int k = 0; k < 4; ++k) mi->nz[(by + (k >> 1)) * 4 + bx + (k & 1)] = (uint8_t)(n);
            continue;
        }
        memset(d->coef[blk], 0, sizeof(d->coef[blk]));
        const bool ac = d->kind == H264_MB_I16;
        const int n = cmp_residual_block(p, ac ? 1 : 2, cmp_cbf(p, ac ? 1 : 2, 0, bx, by), ac ? 15 : 16, d->coef[blk], h264_zigzag4x4, ac ? 1 : 0);
        if (n < 0) return false;
        mi->nz[blk] = (uint8_t)(n);
        if (n > 0) d->coded4 |= (uint16_t)(1 << blk);
    }
    if (d->cbp & 0x30) {
        for (int c = 0; c < 2; ++c) {
            memset(d->dc_chroma[c], 0, sizeof(d->dc_chroma[c]));
            const int n = cmp_residual_block(p, 3, cmp_cbf(p, 3, c, 0, 0), 4, d->dc_chroma[c], kRaster, 0);
            if (n < 0) return false;
            d->has_dc_chroma[c] = n > 0;
            if (n > 0) mi->cbf_dc = (uint8_t)(mi->cbf_dc | (2 << c));
        }
    }
    if (d->cbp & 0x20) {
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < 4; ++b) {
                memset(d->ac_chroma[c][b], 0, sizeof(d->ac_chroma[c][b]));
                const int n = cmp_residual_block(p, 4, cmp_cbf(p, 4, c, b & 1, b >> 1), 15, d->ac_chroma[c][b], h264_zigzag4x4, 1);
                if (n < 0) return false;
                mi->nzc[c][b] = (uint8_t)(n);
                if (n > 0) d->coded_chroma[c] |= (uint8_t)(1 << b);
            }
    }
    return !h264_cabac_overrun(p->c);
}

// A 16x16/16x8/8x16 partition's position and size.
static void part_geometry(const H264MbData *d, int pi, int *x, int *y, int *w, int *h) {
    *x = 0;
    *y = 0;
    *w = 16;
    *h = 16;
    if (d->part == H264_PART_16X8) {
        *y = pi * 8;
        *h = 8;
    } else if (d->part == H264_PART_8X16) {
        *x = pi * 8;
        *w = 8;
    }
}

static bool cmp_parse(CabacParser *p, H264MbData *d) {
    H264MbInfo *cur = p->m->cur_;
    const H264SliceHeader *sh = p->m->ctx_->sh;
    const H264Pps *pps = p->m->ctx_->pps;
    // mb_type (Tables 9-36, 9-37).
    if (sh->type == H264_SLICE_I) {
        h264_set_intra_mb_type(cmp_intra_mb_type(p, 3, true), d);
    } else if (sh->type == H264_SLICE_P) {
        if (h264_cabac_decision(p->c, 14) == 0) {
            int t = 0;
            if (h264_cabac_decision(p->c, 15) == 0) t = 3 * h264_cabac_decision(p->c, 16);
            else t = 2 - h264_cabac_decision(p->c, 17);
            h264_set_inter_mb_type(H264_SLICE_P, t, d);
        } else {
            h264_set_intra_mb_type(cmp_intra_mb_type(p, 17, false), d);
        }
    } else {
        int inc = 0;
        {
            const H264MbInfo *a = h264_mb_neighbor(p->m, -1, 0);
            if (a && !a->direct16) ++inc;
        }
        {
            const H264MbInfo *t = h264_mb_neighbor(p->m, 0, -1);
            if (t && !t->direct16) ++inc;
        }
        int t = 0;
        bool intra = false;
        if (!h264_cabac_decision(p->c, 27 + inc)) {
            t = 0;
        } else if (!h264_cabac_decision(p->c, 27 + 3)) {
            t = 1 + h264_cabac_decision(p->c, 27 + 5);
        } else {
            int bits = h264_cabac_decision(p->c, 27 + 4) << 3;
            bits |= h264_cabac_decision(p->c, 27 + 5) << 2;
            bits |= h264_cabac_decision(p->c, 27 + 5) << 1;
            bits |= h264_cabac_decision(p->c, 27 + 5);
            if (bits < 8) t = bits + 3;
            else if (bits == 13) intra = true;
            else if (bits == 14) t = 11;
            else if (bits == 15) t = 22;
            else t = ((bits << 1) | h264_cabac_decision(p->c, 27 + 5)) - 4;
        }
        if (intra) h264_set_intra_mb_type(cmp_intra_mb_type(p, 32, false), d);
        else h264_set_inter_mb_type(H264_SLICE_B, t, d);
    }
    if (d->kind == H264_MB_PCM) {
        // After the terminating bin: alignment, then the samples, after
        // which the engine starts afresh (9.3.1.2).
        const size_t bit = h264_cabac_bit_position(p->c);
        const size_t byte = (bit + 7) / 8;
        const uint8_t *base = p->m->cabac_data_;
        if (byte + 384 > p->m->cabac_len_) return false;
        memcpy(d->pcm, base + byte, 384);
        p->m->cabac_data_ = base + byte + 384;
        p->m->cabac_len_ -= byte + 384;
        h264_cabac_restart(p->c, p->m->cabac_data_, p->m->cabac_len_);
        p->last_dqp_nonzero = false;
        return true;
    }
    if (d->kind == H264_MB_I4) {
        if (pps->transform_8x8_mode && cmp_transform8x8_flag(p)) {
            d->kind = H264_MB_I8;
            d->t8 = true;
        }
        const int n = d->kind == H264_MB_I8 ? 4 : 16;
        for (int i = 0; i < n; ++i) {
            d->prev_pred_flag[i] = h264_cabac_decision(p->c, 68) != 0;
            if (!d->prev_pred_flag[i]) {
                int r = h264_cabac_decision(p->c, 69);
                r |= h264_cabac_decision(p->c, 69) << 1;
                r |= h264_cabac_decision(p->c, 69) << 2;
                d->rem_pred_mode[i] = (int8_t)(r);
            }
        }
    }
    if (!d->inter) {
        d->chroma_mode = cmp_chroma_pred_mode(p);
    } else if (d->kind == H264_MB_INTER) {
        if (d->part == H264_PART_8X8) {
            for (int i = 0; i < 4; ++i) {
                int t = 0;
                if (sh->type == H264_SLICE_P) {
                    if (h264_cabac_decision(p->c, 21)) t = 0;
                    else if (!h264_cabac_decision(p->c, 22)) t = 1;
                    else t = h264_cabac_decision(p->c, 23) ? 2 : 3;
                } else if (!h264_cabac_decision(p->c, 36)) {
                    t = 0;
                } else if (!h264_cabac_decision(p->c, 37)) {
                    t = 1 + h264_cabac_decision(p->c, 39);
                } else {
                    t = 3;
                    bool done = false;
                    if (h264_cabac_decision(p->c, 38)) {
                        if (h264_cabac_decision(p->c, 39)) {
                            t = 11 + h264_cabac_decision(p->c, 39);
                            done = true;
                        } else {
                            t += 4;
                        }
                    }
                    if (!done) {
                        t += 2 * h264_cabac_decision(p->c, 39);
                        t += h264_cabac_decision(p->c, 39);
                    }
                }
                h264_set_sub_mb_type(sh->type, i, t, d);
                cur->sub_direct[i] = d->sub_direct[i];
            }
            for (int list = 0; list < 2; ++list)
                for (int i = 0; i < 4; ++i) {
                    d->ref[list][i] = -1;
                    if (d->sub_direct[i] || !(d->sub_pred[i] & (1 << list))) continue;
                    d->ref[list][i] = sh->num_ref_idx[list] > 1 ? cmp_ref_idx(p, list, (i & 1) * 8, (i >> 1) * 8) : 0;
                    if (d->ref[list][i] < 0 || d->ref[list][i] >= sh->num_ref_idx[list]) return false;
                    cur->ref[list][i] = (int8_t)(d->ref[list][i]);
                }
            for (int list = 0; list < 2; ++list)
                for (int i = 0; i < 4; ++i) {
                    if (d->sub_direct[i] || !(d->sub_pred[i] & (1 << list))) continue;
                    const int shape = d->sub_shape[i];
                    const int sw = (shape == H264_SUB_8X8 || shape == H264_SUB_8X4) ? 8 : 4;
                    const int shh = (shape == H264_SUB_8X8 || shape == H264_SUB_4X8) ? 8 : 4;
                    for (int s = 0; s < h264_sub_part_count(shape); ++s) {
                        const int x = (i & 1) * 8 + (sw == 8 ? 0 : (s & 1) * 4);
                        const int y = (i >> 1) * 8 + (shh == 8 ? 0 : (sw == 8 ? s * 4 : (s >> 1) * 4));
                        for (int comp = 0; comp < 2; ++comp) {
                            const int v = cmp_mvd(p, list, comp, x, y);
                            d->mvd[list][i * 4 + s][comp] = (int16_t)(v);
                            const uint8_t a = (uint8_t)(imin(abs(v), 255));
                            for (int by = y >> 2; by < (y + shh) >> 2; ++by)
                                for (int bx = x >> 2; bx < (x + sw) >> 2; ++bx) cur->mvd[list][by * 4 + bx][comp] = a;
                        }
                    }
                }
        } else {
            const int parts = d->part == H264_PART_16X16 ? 1 : 2;
            for (int list = 0; list < 2; ++list)
                for (int pi = 0; pi < parts; ++pi) {
                    d->ref[list][pi] = -1;
                    if (!(d->part_pred[pi] & (1 << list))) continue;
                    int x, y, w, h;
                    part_geometry(d, pi, &x, &y, &w, &h);
                    d->ref[list][pi] = sh->num_ref_idx[list] > 1 ? cmp_ref_idx(p, list, x, y) : 0;
                    if (d->ref[list][pi] < 0 || d->ref[list][pi] >= sh->num_ref_idx[list]) return false;
                    // The partition's 8x8 blocks (16x16: all; 16x8: a row; 8x16: a column).
                    const int mask = d->part == H264_PART_16X16 ? 0xf : (d->part == H264_PART_16X8 ? (pi ? 0xc : 0x3) : (pi ? 0xa : 0x5));
                    for (int b8 = 0; b8 < 4; ++b8)
                        if (mask & (1 << b8)) cur->ref[list][b8] = (int8_t)(d->ref[list][pi]);
                }
            for (int list = 0; list < 2; ++list)
                for (int pi = 0; pi < parts; ++pi) {
                    if (!(d->part_pred[pi] & (1 << list))) continue;
                    int x, y, w, h;
                    part_geometry(d, pi, &x, &y, &w, &h);
                    for (int comp = 0; comp < 2; ++comp) {
                        const int v = cmp_mvd(p, list, comp, x, y);
                        d->mvd[list][pi][comp] = (int16_t)(v);
                        const uint8_t a = (uint8_t)(imin(abs(v), 255));
                        for (int by = y >> 2; by < (y + h) >> 2; ++by)
                            for (int bx = x >> 2; bx < (x + w) >> 2; ++bx) cur->mvd[list][by * 4 + bx][comp] = a;
                    }
                }
        }
    }
    if (d->kind != H264_MB_I16) {
        d->cbp = (uint8_t)(cmp_cbp(p));
        if ((d->cbp & 15) && pps->transform_8x8_mode && d->kind != H264_MB_I4 && d->kind != H264_MB_I8 && h264_mb_allows_8x8_transform(p->m, d))
            d->t8 = cmp_transform8x8_flag(p);
    }
    // (Decoded before the residual so coded_block_flag contexts can tell intra from inter.)
    cur->intra = !d->inter;
    if ((d->cbp & 0x3f) || d->kind == H264_MB_I16) {
        d->qp_delta = cmp_qp_delta(p);
        p->last_dqp_nonzero = d->qp_delta != 0;
        if (d->qp_delta < -26 || d->qp_delta > 25) return false;
    } else {
        p->last_dqp_nonzero = false;
    }
    h264_mb_set_qp(p->m, d);
    return cmp_residual(p, d);
}

bool h264_mb_decode_slice_cabac(H264MbDecoder *self, H264BitReader *br, int addr, Str *error) {
    const H264SliceHeader *sh = self->ctx_->sh;
    while (!((br->pos & 7) == 0)) h264_br_u1(br);  // cabac_alignment_one_bit
    const size_t byte = br->pos / 8;
    if (byte >= br->len) {
        str_set(error, SV_LIT("empty CABAC slice"));
        return false;
    }
    self->cabac_data_ = br->data + byte;
    self->cabac_len_ = br->len - byte;
    h264_cabac_start(&self->cabac_, self->cabac_data_, self->cabac_len_, sh->type, sh->cabac_init_idc, sh->qp);
    CabacParser parser = {self, &self->cabac_, false};
    const int total = self->width_mbs_ * self->height_mbs_;
    for (;;) {
        h264_mb_start(self, addr);
        h264_mb_data_reset(&self->data_);
        if (sh->type != H264_SLICE_I && cmp_skip_flag(&parser)) {
            self->data_.kind = sh->type == H264_SLICE_P ? H264_MB_P_SKIP : H264_MB_B_SKIP;
            self->data_.inter = true;
            h264_mb_set_qp(self, &self->data_);
            parser.last_dqp_nonzero = false;
        } else if (!cmp_parse(&parser, &self->data_)) {
            self->cur_->slice_num = -1;
            str_set(error, SV_LIT("damaged macroblock"));
            return false;
        }
        h264_mb_reconstruct(self, &self->data_);
        if (h264_cabac_overrun(&self->cabac_)) {
            str_set(error, SV_LIT("CABAC slice data overrun"));
            return false;
        }
        ++addr;
        if (h264_cabac_terminate(&self->cabac_)) break;  // end_of_slice_flag
        if (addr >= total) {
            str_set(error, SV_LIT("slice runs past the end of the picture"));
            return false;
        }
    }
    return true;
}

