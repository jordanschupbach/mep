// The macroblock layer of the H.264 decoder (h264_slice.h): slice data
// parsing (CAVLC here; CABAC binarizations in h264_cabac_mb.c), and the
// slice entry point. Clause numbers refer to ITU-T H.264.

#include <stdlib.h>
#include <string.h>

#include "base/thread.h"
#include "h264_internal.h"

static int imin(int a, int b) { return a < b ? a : b; }

// --- CAVLC code tables ---------------------------------------------------------------

static struct {
    H264Vlc coeff_token[4];
    H264Vlc chroma_dc_token;
    H264Vlc total_zeros[15];
    H264Vlc chroma_dc_total_zeros[3];
    H264Vlc run[7];
    bool ok;
} g_vlcs;
static Once g_vlcs_once = ONCE_INIT;

static void build_vlcs(void) {
    bool ok = true;
    for (int i = 0; i < 4; ++i) ok &= h264_vlc_build(&g_vlcs.coeff_token[i], h264_coeff_token_len[i], h264_coeff_token_bits[i], 4 * 17);
    ok &= h264_vlc_build(&g_vlcs.chroma_dc_token, h264_chroma_dc_coeff_token_len, h264_chroma_dc_coeff_token_bits, 4 * 5);
    for (int i = 0; i < 15; ++i) ok &= h264_vlc_build(&g_vlcs.total_zeros[i], h264_total_zeros_len[i], h264_total_zeros_bits[i], 16 - i);
    for (int i = 0; i < 3; ++i)
        ok &= h264_vlc_build(&g_vlcs.chroma_dc_total_zeros[i], h264_chroma_dc_total_zeros_len[i], h264_chroma_dc_total_zeros_bits[i], 4 - i);
    for (int i = 0; i < 7; ++i) ok &= h264_vlc_build(&g_vlcs.run[i], h264_run_len[i], h264_run_bits[i], i < 6 ? i + 2 : 15);
    g_vlcs.ok = ok;
}

bool h264_cavlc_tables_ok(void) {
    once_run(&g_vlcs_once, build_vlcs);
    return g_vlcs.ok;
}

// --- Macroblock types (Tables 7-11, 7-13, 7-14, 7-17, 7-18) -------------------------


typedef struct InterType {
    int part;
    uint8_t pred[2];  // per partition: bit 0 list 0, bit 1 list 1
} InterType;

static const InterType kPTypes[5] = {
    {H264_PART_16X16, {1, 0}}, {H264_PART_16X8, {1, 1}}, {H264_PART_8X16, {1, 1}}, {H264_PART_8X8, {0, 0}}, {H264_PART_8X8, {0, 0}},
};
// B mb_type 0..22 (0 = B_Direct_16x16, 22 = B_8x8).
static const InterType kBTypes[23] = {
    {H264_PART_16X16, {0, 0}}, {H264_PART_16X16, {1, 0}}, {H264_PART_16X16, {2, 0}}, {H264_PART_16X16, {3, 0}}, {H264_PART_16X8, {1, 1}},
    {H264_PART_8X16, {1, 1}},  {H264_PART_16X8, {2, 2}},  {H264_PART_8X16, {2, 2}},  {H264_PART_16X8, {1, 2}},  {H264_PART_8X16, {1, 2}},
    {H264_PART_16X8, {2, 1}},  {H264_PART_8X16, {2, 1}},  {H264_PART_16X8, {1, 3}},  {H264_PART_8X16, {1, 3}},  {H264_PART_16X8, {2, 3}},
    {H264_PART_8X16, {2, 3}},  {H264_PART_16X8, {3, 1}},  {H264_PART_8X16, {3, 1}},  {H264_PART_16X8, {3, 2}},  {H264_PART_8X16, {3, 2}},
    {H264_PART_16X8, {3, 3}},  {H264_PART_8X16, {3, 3}},  {H264_PART_8X8, {0, 0}},
};

typedef struct SubType {
    int shape;  // H264_SUB_8X8 .. H264_SUB_4X4
    uint8_t pred;
} SubType;
static const SubType kPSubTypes[4] = {{H264_SUB_8X8, 1}, {H264_SUB_8X4, 1}, {H264_SUB_4X8, 1}, {H264_SUB_4X4, 1}};
// B sub_mb_type 0..12 (0 = B_Direct_8x8: shape is decided by direct_8x8_inference).
static const SubType kBSubTypes[13] = {
    {H264_SUB_8X8, 0}, {H264_SUB_8X8, 1}, {H264_SUB_8X8, 2}, {H264_SUB_8X8, 3}, {H264_SUB_8X4, 1}, {H264_SUB_4X8, 1}, {H264_SUB_8X4, 2},
    {H264_SUB_4X8, 2}, {H264_SUB_8X4, 3}, {H264_SUB_4X8, 3}, {H264_SUB_4X4, 1}, {H264_SUB_4X4, 2}, {H264_SUB_4X4, 3},
};


void h264_set_intra_mb_type(int t, H264MbData *d) {
    // I mb_type: 0 I_NxN, 1..24 I_16x16, 25 I_PCM.
    d->inter = false;
    if (t == 0) {
        d->kind = H264_MB_I4;  // (kI8 once transform_size_8x8_flag is read)
    } else if (t == 25) {
        d->kind = H264_MB_PCM;
    } else {
        d->kind = H264_MB_I16;
        d->i16_mode = (t - 1) % 4;
        d->cbp = (uint8_t)((((t - 1) / 4) % 3) << 4 | ((t >= 13) ? 15 : 0));
    }
}

bool h264_set_inter_mb_type(int slice_type, int t, H264MbData *d) {
    d->inter = true;
    d->kind = H264_MB_INTER;
    if (slice_type == H264_SLICE_P) {
        if (t > 4) return false;
        d->part = kPTypes[t].part;
        d->part_pred[0] = kPTypes[t].pred[0];
        d->part_pred[1] = kPTypes[t].pred[1];
        d->ref0_only = t == 4;
        return true;
    }
    if (t > 22) return false;
    if (t == 0) {
        d->kind = H264_MB_B_DIRECT16;
        d->part = H264_PART_16X16;
        return true;
    }
    d->part = kBTypes[t].part;
    d->part_pred[0] = kBTypes[t].pred[0];
    d->part_pred[1] = kBTypes[t].pred[1];
    return true;
}

bool h264_set_sub_mb_type(int slice_type, int i, int t, H264MbData *d) {
    if (slice_type == H264_SLICE_P) {
        if (t > 3) return false;
        d->sub_shape[i] = kPSubTypes[t].shape;
        d->sub_pred[i] = kPSubTypes[t].pred;
        d->sub_direct[i] = false;
        return true;
    }
    if (t > 12) return false;
    d->sub_shape[i] = kBSubTypes[t].shape;
    d->sub_pred[i] = kBSubTypes[t].pred;
    d->sub_direct[i] = t == 0;
    return true;
}

static bool read_residual_cavlc_mb(H264MbDecoder *self, H264BitReader *br, H264MbData *d);

// --- CAVLC macroblock parsing (7.3.5, 9.2) -------------------------------------------


// residual_block_cavlc: up to `max_coeff` levels at scan positions
// start..start+max_coeff-1, written through `scan` into `block`. `nc` is
// the coeff_token table selector (-1: chroma DC). Returns TotalCoeff, or
// -1 on a damaged block.
static int read_residual_cavlc(H264BitReader *br, int nc, int16_t *block, const uint8_t *scan, int start, int max_coeff) {
    int token = 0;
    if (nc < 0) {
        token = h264_vlc_read(&g_vlcs.chroma_dc_token, br);
    } else {
        token = h264_vlc_read(&g_vlcs.coeff_token[nc < 2 ? 0 : (nc < 4 ? 1 : (nc < 8 ? 2 : 3))], br);
    }
    if (token < 0) return -1;
    const int total = token >> 2, trailing = token & 3;
    if (total == 0) return 0;
    if (total > max_coeff) return -1;
    int levels[16];
    int suffix_length = (total > 10 && trailing < 3) ? 1 : 0;
    for (int i = 0; i < total; ++i) {
        if (i < trailing) {
            levels[i] = h264_br_u1(br) ? -1 : 1;
            continue;
        }
        int prefix = 0;
        while (h264_br_u1(br) == 0) {
            if (++prefix > 31 || br->overrun) return -1;
        }
        int level_code = imin(15, prefix) << suffix_length;
        if (suffix_length > 0 || prefix >= 14) {
            int size = suffix_length;
            if (prefix == 14 && suffix_length == 0) size = 4;
            if (prefix >= 15) size = prefix - 3;
            if (size > 0) level_code += (int)(h264_br_u(br, size));
        }
        if (prefix >= 15 && suffix_length == 0) level_code += 15;
        if (prefix >= 16) level_code += (1 << (prefix - 3)) - 4096;
        if (i == trailing && trailing < 3) level_code += 2;
        levels[i] = (level_code % 2 == 0) ? (level_code + 2) >> 1 : (-level_code - 1) >> 1;
        if (suffix_length == 0) suffix_length = 1;
        if (abs(levels[i]) > (3 << (suffix_length - 1)) && suffix_length < 6) ++suffix_length;
    }
    int zeros_left = 0;
    if (total < max_coeff) {
        zeros_left = nc < 0 ? h264_vlc_read(&g_vlcs.chroma_dc_total_zeros[total - 1], br) : h264_vlc_read(&g_vlcs.total_zeros[total - 1], br);
        if (zeros_left < 0) return -1;
    }
    if (zeros_left + total > max_coeff) return -1;
    int pos = total + zeros_left - 1;  // scan index (relative to start) of levels[0]
    for (int i = 0; i < total; ++i) {
        block[scan[start + pos]] = (int16_t)(levels[i]);
        if (i == total - 1) break;
        int run = 0;
        if (zeros_left > 0) {
            run = h264_vlc_read(&g_vlcs.run[imin(zeros_left, 7) - 1], br);
            if (run < 0 || run > zeros_left) return -1;
        }
        zeros_left -= run;
        pos -= run + 1;
    }
    return total;
}


static int luma_nc(H264MbDecoder *self, int bx, int by) {
    int n = 0, count = 0;
    if (bx > 0) {
        n += self->cur_->nz[by * 4 + bx - 1];
        ++count;
    } else {
        const H264MbInfo *a = h264_mb_neighbor(self, -1, 0);
        if (a) {
            n += a->nz[by * 4 + 3];
            ++count;
        }
    }
    if (by > 0) {
        n += self->cur_->nz[(by - 1) * 4 + bx];
        ++count;
    } else {
        const H264MbInfo *b = h264_mb_neighbor(self, 0, -1);
        if (b) {
            n += b->nz[12 + bx];
            ++count;
        }
    }
    return count == 2 ? (n + 1) >> 1 : n;
}

static int chroma_nc(H264MbDecoder *self, int c, int bx, int by) {
    int n = 0, count = 0;
    if (bx > 0) {
        n += self->cur_->nzc[c][by * 2];
        ++count;
    } else {
        const H264MbInfo *a = h264_mb_neighbor(self, -1, 0);
        if (a) {
            n += a->nzc[c][by * 2 + 1];
            ++count;
        }
    }
    if (by > 0) {
        n += self->cur_->nzc[c][bx];
        ++count;
    } else {
        const H264MbInfo *b = h264_mb_neighbor(self, 0, -1);
        if (b) {
            n += b->nzc[c][2 + bx];
            ++count;
        }
    }
    return count == 2 ? (n + 1) >> 1 : n;
}

static bool read_ref_idx(H264MbDecoder *self, H264BitReader *br, int list, int *out) {
    const int n = self->ctx_->sh->num_ref_idx[list];
    if (n <= 1) {
        *out = 0;
        return true;
    }
    const uint32_t v = n == 2 ? (h264_br_u1(br) ^ 1u) : h264_br_ue(br);
    if (v >= (uint32_t)(n)) return false;
    *out = (int)(v);
    return true;
}

bool h264_mb_parse_cavlc(H264MbDecoder *self, H264BitReader *br, H264MbData *d) {
    const H264SliceHeader *sh = self->ctx_->sh;
    uint32_t mb_type = h264_br_ue(br);
    if (sh->type == H264_SLICE_I) {
        if (mb_type > 25) return false;
        h264_set_intra_mb_type((int)(mb_type), d);
    } else if (sh->type == H264_SLICE_P) {
        if (mb_type < 5) {
            h264_set_inter_mb_type(H264_SLICE_P, (int)(mb_type), d);
        } else {
            if (mb_type - 5 > 25) return false;
            h264_set_intra_mb_type((int)(mb_type - 5), d);
        }
    } else {
        if (mb_type < 23) {
            h264_set_inter_mb_type(H264_SLICE_B, (int)(mb_type), d);
        } else {
            if (mb_type - 23 > 25) return false;
            h264_set_intra_mb_type((int)(mb_type - 23), d);
        }
    }
    if (d->kind == H264_MB_PCM) {
        while (!((br->pos & 7) == 0)) h264_br_u1(br);  // pcm_alignment_zero_bit
        for (int i = 0; i < 384; ++i) d->pcm[i] = (uint8_t)(h264_br_u(br, 8));
        return !br->overrun;
    }
    const H264Pps *pps = self->ctx_->pps;
    if (d->kind == H264_MB_I4) {
        if (pps->transform_8x8_mode && h264_br_u1(br)) {
            d->kind = H264_MB_I8;
            d->t8 = true;
        }
        const int n = d->kind == H264_MB_I8 ? 4 : 16;
        for (int i = 0; i < n; ++i) {
            d->prev_pred_flag[i] = h264_br_u1(br) != 0;
            d->rem_pred_mode[i] = d->prev_pred_flag[i] ? 0 : (int8_t)(h264_br_u(br, 3));
        }
    }
    if (!d->inter) {
        d->chroma_mode = (int)(h264_br_ue(br));
        if (d->chroma_mode > 3) return false;
    } else if (d->kind == H264_MB_INTER) {
        if (d->part == H264_PART_8X8) {
            for (int i = 0; i < 4; ++i)
                if (!h264_set_sub_mb_type(sh->type, i, (int)(h264_br_ue(br)), d)) return false;
            for (int list = 0; list < 2; ++list)
                for (int i = 0; i < 4; ++i) {
                    d->ref[list][i] = -1;
                    if (d->sub_direct[i] || !(d->sub_pred[i] & (1 << list))) continue;
                    if (d->ref0_only) {
                        d->ref[list][i] = 0;
                    } else if (!read_ref_idx(self, br, list, &d->ref[list][i])) {
                        return false;
                    }
                }
            for (int list = 0; list < 2; ++list)
                for (int i = 0; i < 4; ++i) {
                    if (d->sub_direct[i] || !(d->sub_pred[i] & (1 << list))) continue;
                    const int parts = h264_sub_part_count(d->sub_shape[i]);
                    for (int s = 0; s < parts; ++s) {
                        d->mvd[list][i * 4 + s][0] = (int16_t)(h264_br_se(br));
                        d->mvd[list][i * 4 + s][1] = (int16_t)(h264_br_se(br));
                    }
                }
        } else {
            const int parts = d->part == H264_PART_16X16 ? 1 : 2;
            for (int list = 0; list < 2; ++list)
                for (int p = 0; p < parts; ++p) {
                    d->ref[list][p] = -1;
                    if (d->part_pred[p] & (1 << list))
                        if (!read_ref_idx(self, br, list, &d->ref[list][p])) return false;
                }
            for (int list = 0; list < 2; ++list)
                for (int p = 0; p < parts; ++p) {
                    if (!(d->part_pred[p] & (1 << list))) continue;
                    d->mvd[list][p][0] = (int16_t)(h264_br_se(br));
                    d->mvd[list][p][1] = (int16_t)(h264_br_se(br));
                }
        }
    }
    if (d->kind != H264_MB_I16) {
        const uint32_t code = h264_br_ue(br);
        if (code > 47) return false;
        d->cbp = d->inter || d->kind == H264_MB_B_DIRECT16 ? h264_cbp_inter[code] : h264_cbp_intra[code];
        if ((d->cbp & 15) && pps->transform_8x8_mode && d->kind != H264_MB_I4 && d->kind != H264_MB_I8 && h264_mb_allows_8x8_transform(self, d))
            d->t8 = h264_br_u1(br) != 0;
    }
    if ((d->cbp & 0x3f) || d->kind == H264_MB_I16) {
        d->qp_delta = h264_br_se(br);
        if (d->qp_delta < -26 || d->qp_delta > 25) return false;
    }
    h264_mb_set_qp(self, d);
    return read_residual_cavlc_mb(self, br, d);
}

static bool read_residual_cavlc_mb(H264MbDecoder *self, H264BitReader *br, H264MbData *d) {
    H264MbInfo *m = self->cur_;
    if (d->kind == H264_MB_I16) {
        memset(d->dc_luma, 0, sizeof(d->dc_luma));
        const int n = read_residual_cavlc(br, luma_nc(self, 0, 0), d->dc_luma, h264_zigzag4x4, 0, 16);
        if (n < 0) return false;
        d->has_dc_luma = n > 0;
    }
    for (int b8 = 0; b8 < 4; ++b8) {
        if (!(d->cbp & (1 << b8))) continue;
        for (int i = 0; i < 4; ++i) {
            const int bx = (b8 & 1) * 2 + (i & 1), by = (b8 >> 1) * 2 + (i >> 1);
            const int blk = by * 4 + bx;
            int n = 0;
            if (d->t8) {
                // CAVLC carries an 8x8 block as four interleaved 4x4 ones.
                if (i == 0) memset(d->coef8[b8], 0, sizeof(d->coef8[b8]));
                uint8_t scan[16];
                for (int k = 0; k < 16; ++k) scan[k] = h264_zigzag8x8[4 * k + i];
                n = read_residual_cavlc(br, luma_nc(self, bx, by), d->coef8[b8], scan, 0, 16);
                if (n > 0) d->coded8 |= (uint8_t)(1 << b8);
            } else {
                memset(d->coef[blk], 0, sizeof(d->coef[blk]));
                if (d->kind == H264_MB_I16) {
                    n = read_residual_cavlc(br, luma_nc(self, bx, by), d->coef[blk], h264_zigzag4x4, 1, 15);
                } else {
                    n = read_residual_cavlc(br, luma_nc(self, bx, by), d->coef[blk], h264_zigzag4x4, 0, 16);
                }
                if (n > 0) d->coded4 |= (uint16_t)(1 << blk);
            }
            if (n < 0) return false;
            m->nz[blk] = (uint8_t)(n);
        }
    }
    if (d->cbp & 0x30) {
        for (int c = 0; c < 2; ++c) {
            memset(d->dc_chroma[c], 0, sizeof(d->dc_chroma[c]));
            static const uint8_t kRaster[4] = {0, 1, 2, 3};
            const int n = read_residual_cavlc(br, -1, d->dc_chroma[c], kRaster, 0, 4);
            if (n < 0) return false;
            d->has_dc_chroma[c] = n > 0;
        }
    }
    if (d->cbp & 0x20) {
        for (int c = 0; c < 2; ++c)
            for (int b = 0; b < 4; ++b) {
                memset(d->ac_chroma[c][b], 0, sizeof(d->ac_chroma[c][b]));
                const int n = read_residual_cavlc(br, chroma_nc(self, c, b & 1, b >> 1), d->ac_chroma[c][b], h264_zigzag4x4, 1, 15);
                if (n < 0) return false;
                m->nzc[c][b] = (uint8_t)(n);
                if (n > 0) d->coded_chroma[c] |= (uint8_t)(1 << b);
            }
    }
    return !br->overrun;
}

// --- The slice ----------------------------------------------------------------------

bool h264_slice_decode(H264MbDecoder *self, const H264SliceContext *ctx, H264BitReader *br, Str *error) {
    if (!h264_cavlc_tables_ok()) {
        str_set(error, SV_LIT("internal: CAVLC tables"));
        return false;
    }
    return h264_mb_decode_slice(self, ctx, br, error);
}
