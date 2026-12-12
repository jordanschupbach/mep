// Macroblock reconstruction for the H.264 decoder (h264_mb.h): the slice
// data loop, intra prediction (8.3), motion vector prediction and the
// direct modes (8.4.1), motion compensation with weighted prediction
// (8.4.2), and scaling plus the inverse transforms (8.5).

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "h264_internal.h"

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static void add_luma4x4(H264MbDecoder *self, const H264MbData *d, int blk);
static void add_luma8x8(H264MbDecoder *self, const H264MbData *d, int b8);
static void add_luma_residual(H264MbDecoder *self, const H264MbData *d);
static void add_chroma_residual(H264MbDecoder *self, const H264MbData *d);
static void intra_pred4x4_modes(H264MbDecoder *self, H264MbData *d);
static void intra_pred8x8_modes(H264MbDecoder *self, H264MbData *d);
static void predict_intra4x4(H264MbDecoder *self, int bx, int by, int mode);
static void predict_intra8x8(H264MbDecoder *self, int x8, int y8, int mode);
static void predict_intra16x16(H264MbDecoder *self, int mode);
static void predict_intra_chroma(H264MbDecoder *self, int mode);
static void predict_mv(H264MbDecoder *self, int list, int ref, int x, int y, int w, int h, int shape, int part, int mvp[2]);
static void p_skip_mv(H264MbDecoder *self, int mv[2]);
static void set_motion(H264MbDecoder *self, int list, int x, int y, int w, int h, int ref, const int mv[2]);
static void direct_spatial(H264MbDecoder *self, int b8_first, int b8_last);
static void direct_temporal(H264MbDecoder *self, int b8_first, int b8_last);
static void derive_motion(H264MbDecoder *self, H264MbData *d);
static void compute_implicit_weights(H264MbDecoder *self);
static void motion_compensate(H264MbDecoder *self, int x, int y, int w, int h);

void h264_mb_info_reset(H264MbInfo *m) {
    memset(m, 0, sizeof *m);
    m->slice_num = -1;
    for (int l = 0; l < 2; ++l)
        for (int i = 0; i < 4; ++i) {
            m->ref[l][i] = -1;
            m->ref_uid[l][i] = -1;
        }
}

void h264_mb_data_reset(H264MbData *d) {
    d->kind = H264_MB_I4;
    d->inter = d->t8 = false;
    d->i16_mode = d->chroma_mode = 0;
    d->cbp = 0;
    d->qp_delta = 0;
    d->part = H264_PART_16X16;
    d->part_pred[0] = d->part_pred[1] = 0;
    d->ref0_only = false;
    for (int i = 0; i < 4; ++i) {
        d->sub_shape[i] = 0;
        d->sub_pred[i] = 0;
        d->sub_direct[i] = false;
        d->ref[0][i] = d->ref[1][i] = -1;
    }
    memset(d->mvd, 0, sizeof d->mvd);
    d->coded4 = 0;
    d->coded8 = 0;
    d->coded_chroma[0] = d->coded_chroma[1] = 0;
    d->has_dc_luma = false;
    d->has_dc_chroma[0] = d->has_dc_chroma[1] = false;
}

H264MbDecoder *h264_mb_decoder_new(void) {
    H264MbDecoder *self = (H264MbDecoder *)xcalloc(1, sizeof *self);
    h264_mb_data_reset(&self->data_);
    return self;
}

void h264_mb_decoder_free(H264MbDecoder *self) { free(self); }

static inline int Clip3(int lo, int hi, int v) { return v < lo ? lo : (v > hi ? hi : v); }
static inline uint8_t Clip1(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }
static inline int Median(int a, int b, int c) { return imax(imin(a, b), imin(imax(a, b), c)); }
static inline int MinPositive(int a, int b) { return (a >= 0 && b >= 0) ? imin(a, b) : imax(a, b); }

// luma4x4BlkIdx (z-order) <-> raster position in the macroblock's 4x4 grid.
static const uint8_t kBlkX[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
static const uint8_t kBlkY[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
static const uint8_t kRasterToBlk[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};

// 8.5.12.2: the 4x4 inverse transform of `c` (raster), added to `dst`.
static void idct4_add(const int *c, uint8_t *dst, int stride) {
    int t[16];
    for (int i = 0; i < 4; ++i) {
        const int *r = c + i * 4;
        const int e = r[0] + r[2], f = r[0] - r[2];
        const int g = (r[1] >> 1) - r[3], h = r[1] + (r[3] >> 1);
        t[i * 4 + 0] = e + h;
        t[i * 4 + 1] = f + g;
        t[i * 4 + 2] = f - g;
        t[i * 4 + 3] = e - h;
    }
    for (int j = 0; j < 4; ++j) {
        const int e = t[j] + t[8 + j], f = t[j] - t[8 + j];
        const int g = (t[4 + j] >> 1) - t[12 + j], h = t[4 + j] + (t[12 + j] >> 1);
        const int out[4] = {e + h, f + g, f - g, e - h};
        for (int i = 0; i < 4; ++i) {
            uint8_t *p = &dst[i * stride + j];
            *p = Clip1(*p + ((out[i] + 32) >> 6));
        }
    }
}

// One 1-D pass of the 8x8 inverse transform.
static void idct8_one(const int *d, int step, int *o, int ostep) {
    const int a0 = d[0] + d[4 * step], a4 = d[0] - d[4 * step];
    const int a2 = (d[2 * step] >> 1) - d[6 * step], a6 = d[2 * step] + (d[6 * step] >> 1);
    const int b0 = a0 + a6, b2 = a4 + a2, b4 = a4 - a2, b6 = a0 - a6;
    const int d1 = d[step], d3 = d[3 * step], d5 = d[5 * step], d7 = d[7 * step];
    const int a1 = -d3 + d5 - d7 - (d7 >> 1);
    const int a3 = d1 + d7 - d3 - (d3 >> 1);
    const int a5 = -d1 + d7 + d5 + (d5 >> 1);
    const int a7 = d3 + d5 + d1 + (d1 >> 1);
    const int b1 = a1 + (a7 >> 2), b7 = a7 - (a1 >> 2);
    const int b3 = a3 + (a5 >> 2), b5 = (a3 >> 2) - a5;
    o[0] = b0 + b7;
    o[ostep] = b2 + b5;
    o[2 * ostep] = b4 + b3;
    o[3 * ostep] = b6 + b1;
    o[4 * ostep] = b6 - b1;
    o[5 * ostep] = b4 - b3;
    o[6 * ostep] = b2 - b5;
    o[7 * ostep] = b0 - b7;
}

// 8.5.13.2: the 8x8 inverse transform of `c` (raster), added to `dst`.
static void idct8_add(const int *c, uint8_t *dst, int stride) {
    int t[64];
    for (int i = 0; i < 8; ++i) idct8_one(c + i * 8, 1, t + i * 8, 1);
    int u[64];
    for (int j = 0; j < 8; ++j) idct8_one(t + j, 8, u + j, 8);
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j) {
            uint8_t *p = &dst[i * stride + j];
            *p = Clip1(*p + ((u[i * 8 + j] + 32) >> 6));
        }
}

// Coefficients are kept within what a conforming stream can produce, so a
// corrupt one can't overflow the transforms.
static inline int ClampCoef(int64_t v) { return (int)(v < -(1 << 22) ? -(1 << 22) : (v > (1 << 22) ? (1 << 22) : v)); }

// Scales one 4x4 coefficient (8.5.12.1, not a DC handled separately).
static inline int Scale4(int c, int level_scale, int qp) {
    const int64_t v = ((int64_t)(c)) * level_scale;
    if (qp >= 24) return ClampCoef(v * (((int64_t)1) << (qp / 6 - 4)));
    return ClampCoef((v + (1 << (3 - qp / 6))) >> (4 - qp / 6));
}
static inline int Scale8(int c, int level_scale, int qp) {
    const int64_t v = ((int64_t)(c)) * level_scale;
    if (qp >= 36) return ClampCoef(v * (((int64_t)1) << (qp / 6 - 6)));
    return ClampCoef((v + (1 << (5 - qp / 6))) >> (6 - qp / 6));
}



// --- The slice data loop (7.3.4) --------------------------------------------------

bool h264_mb_decode_slice(H264MbDecoder *self, const H264SliceContext *ctx, H264BitReader *br, Str *error) {
    self->ctx_ = ctx;
    self->frame_ = ctx->cur;
    self->mbs_ = self->frame_->mbs;
    self->width_mbs_ = ctx->sps->width_mbs;
    self->height_mbs_ = ctx->sps->height_mbs;
    self->slice_num_ = ctx->slice_num;
    const H264SliceHeader *sh = ctx->sh;
    self->prev_qp_ = sh->qp;
    // LevelScale4x4/8x8 = weightScale * normAdjust (8.5.9), from the
    // effective scaling lists.
    for (int list = 0; list < 6; ++list)
        for (int m = 0; m < 6; ++m)
            for (int p = 0; p < 16; ++p) {
                const int i = p >> 2, j = p & 3;
                const int v = (i % 2 == 0 && j % 2 == 0) ? h264_norm_adjust4x4[m][0] : ((i % 2 == 1 && j % 2 == 1) ? h264_norm_adjust4x4[m][1] : h264_norm_adjust4x4[m][2]);
                self->level4_[list][m][p] = ctx->pps->scaling.m4[list][p] * v;
            }
    for (int list = 0; list < 2; ++list)
        for (int m = 0; m < 6; ++m)
            for (int p = 0; p < 64; ++p) {
                const int i = p >> 3, j = p & 7;
                int k = 5;
                if (i % 4 == 0 && j % 4 == 0) k = 0;
                else if (i % 2 == 1 && j % 2 == 1) k = 1;
                else if (i % 4 == 2 && j % 4 == 2) k = 2;
                else if ((i % 4 == 0 && j % 2 == 1) || (i % 2 == 1 && j % 4 == 0)) k = 3;
                else if ((i % 4 == 0 && j % 4 == 2) || (i % 4 == 2 && j % 4 == 0)) k = 4;
                self->level8_[list][m][p] = ctx->pps->scaling.m8[list][p] * h264_norm_adjust8x8[m][k];
            }
    if (sh->type == H264_SLICE_B && ctx->pps->weighted_bipred_idc == 2) compute_implicit_weights(self);

    const int total = self->width_mbs_ * self->height_mbs_;
    int addr = sh->first_mb;
    if (addr >= total) {
        str_set(error, SV_LIT("first_mb_in_slice outside the picture"));
        return false;
    }
    if (ctx->pps->cabac) return h264_mb_decode_slice_cabac(self, br, addr, error);

    bool more = true;
    while (more) {
        if (sh->type != H264_SLICE_I) {
            const uint32_t run = h264_br_ue(br);
            if (run > (uint32_t)(total - addr) || br->overrun) {
                str_set(error, SV_LIT("bad mb_skip_run"));
                return false;
            }
            for (uint32_t k = 0; k < run; ++k) {
                h264_mb_start(self, addr++);
                h264_mb_data_reset(&self->data_);
                self->data_.kind = sh->type == H264_SLICE_P ? H264_MB_P_SKIP : H264_MB_B_SKIP;
                self->data_.inter = true;
                h264_mb_set_qp(self, &self->data_);
                h264_mb_reconstruct(self, &self->data_);
            }
            if (run > 0) {
                more = h264_br_more_rbsp_data(br);
                if (!more) break;
            }
        }
        if (addr >= total) {
            str_set(error, SV_LIT("slice runs past the end of the picture"));
            return false;
        }
        h264_mb_start(self, addr);
        h264_mb_data_reset(&self->data_);
        if (!h264_mb_parse_cavlc(self, br, &self->data_)) {
            self->cur_->slice_num = -1;
            str_set(error, SV_LIT("damaged macroblock"));
            return false;
        }
        h264_mb_reconstruct(self, &self->data_);
        ++addr;
        more = h264_br_more_rbsp_data(br);
        if (more && addr >= total) {
            str_set(error, SV_LIT("slice runs past the end of the picture"));
            return false;
        }
    }
    return true;
}

void h264_mb_start(H264MbDecoder *self, int addr) {
    self->mbx_ = addr % self->width_mbs_;
    self->mby_ = addr / self->width_mbs_;
    self->cur_ = &self->mbs_[addr];
    H264MbInfo *m = self->cur_;
    m->slice_num = self->slice_num_;
    m->intra = m->i16 = m->i4 = m->pcm = m->skip = m->t8 = m->direct16 = false;
    m->cbp = 0;
    m->chroma_pred = 0;
    m->cbf_dc = 0;
    m->coded = 0;
    memset(m->nz, 0, sizeof(m->nz));
    memset(m->nzc, 0, sizeof(m->nzc));
    memset(m->ipred, -1, sizeof(m->ipred));
    for (int l = 0; l < 2; ++l)
        for (int i = 0; i < 4; ++i) {
            m->ref[l][i] = -1;
            m->ref_uid[l][i] = -1;
            m->ref_poc[l][i] = 0;
            m->ref_long[l][i] = false;
        }
    memset(m->mv, 0, sizeof(m->mv));
    memset(m->mvd, 0, sizeof(m->mvd));
    for (int i = 0; i < 4; ++i) m->sub_direct[i] = false;
    m->dbf_idc = (int8_t)(self->ctx_->sh->disable_deblocking);
    m->alpha_off = (int8_t)(self->ctx_->sh->alpha_offset);
    m->beta_off = (int8_t)(self->ctx_->sh->beta_offset);
    self->decoded4_ = 0;
    self->spatial_cache_valid_ = false;
}

void h264_mb_set_qp(H264MbDecoder *self, H264MbData *d) {
    int qp = self->prev_qp_;
    if (d->qp_delta != 0) qp = (self->prev_qp_ + d->qp_delta + 52) % 52;
    self->prev_qp_ = qp;
    self->cur_->qp = (int8_t)(qp);
    for (int c = 0; c < 2; ++c) self->cur_->qpc[c] = (int8_t)(h264_chroma_qp[Clip3(0, 51, qp + self->ctx_->pps->chroma_qp_offset[c])]);
}

bool h264_mb_allows_8x8_transform(const H264MbDecoder *self, const H264MbData *d) {
    if (d->kind == H264_MB_B_DIRECT16) return self->ctx_->sps->direct_8x8_inference;
    if (d->kind != H264_MB_INTER) return false;
    if (d->part != H264_PART_8X8) return true;
    for (int i = 0; i < 4; ++i) {
        if (d->sub_direct[i]) {
            if (!self->ctx_->sps->direct_8x8_inference) return false;
        } else if (d->sub_shape[i] != H264_SUB_8X8) {
            return false;
        }
    }
    return true;
}

// --- Reconstruction --------------------------------------------------------------------

void h264_mb_reconstruct(H264MbDecoder *self, H264MbData *d) {
    H264MbInfo *m = self->cur_;
    const int W = self->frame_->width;
    if (d->kind == H264_MB_PCM) {
        m->intra = m->pcm = true;
        m->qp = 0;
        for (int c = 0; c < 2; ++c) m->qpc[c] = (int8_t)(h264_chroma_qp[Clip3(0, 51, self->ctx_->pps->chroma_qp_offset[c])]);
        m->cbp = 0x2f;
        memset(m->nz, 16, sizeof(m->nz));
        memset(m->nzc, 16, sizeof(m->nzc));
        m->cbf_dc = 7;
        m->coded = 0xffff;
        for (int y = 0; y < 16; ++y)
            memcpy(&self->frame_->y[(size_t)((self->mby_ * 16 + y) * W + self->mbx_ * 16)], &d->pcm[y * 16], 16);
        const int cw = W / 2;
        for (int c = 0; c < 2; ++c) {
            uint8_t *plane = c == 0 ? self->frame_->u : self->frame_->v;
            for (int y = 0; y < 8; ++y)
                memcpy(&plane[(size_t)((self->mby_ * 8 + y) * cw + self->mbx_ * 8)], &d->pcm[256 + c * 64 + y * 8], 8);
        }
        return;
    }
    m->cbp = d->cbp;
    m->t8 = d->t8;
    if (!d->inter) {
        m->intra = true;
        m->i16 = d->kind == H264_MB_I16;
        m->i4 = d->kind == H264_MB_I4 || d->kind == H264_MB_I8;
        m->chroma_pred = (uint8_t)(d->chroma_mode);
        if (d->kind == H264_MB_I4) {
            intra_pred4x4_modes(self, d);
            for (int b = 0; b < 16; ++b) {
                const int blk = kBlkY[b] * 4 + kBlkX[b];
                predict_intra4x4(self, kBlkX[b], kBlkY[b], m->ipred[blk]);
                if (d->coded4 & (1 << blk)) add_luma4x4(self, d, blk);
            }
        } else if (d->kind == H264_MB_I8) {
            intra_pred8x8_modes(self, d);
            for (int b8 = 0; b8 < 4; ++b8) {
                predict_intra8x8(self, b8 & 1, b8 >> 1, m->ipred[(b8 >> 1) * 8 + (b8 & 1) * 2]);
                if (d->coded8 & (1 << b8)) add_luma8x8(self, d, b8);
            }
        } else {
            predict_intra16x16(self, d->i16_mode);
            add_luma_residual(self, d);
        }
        predict_intra_chroma(self, d->chroma_mode);
    } else {
        m->skip = d->kind == H264_MB_P_SKIP || d->kind == H264_MB_B_SKIP;
        m->direct16 = d->kind == H264_MB_B_SKIP || d->kind == H264_MB_B_DIRECT16;
        derive_motion(self, d);
        add_luma_residual(self, d);
    }
    add_chroma_residual(self, d);
    uint16_t coded = d->coded4;
    for (int b8 = 0; b8 < 4; ++b8)
        if (d->coded8 & (1 << b8)) coded |= (uint16_t)(0x33 << ((b8 >> 1) * 8 + (b8 & 1) * 2));
    m->coded = coded;
}

static void add_luma4x4(H264MbDecoder *self, const H264MbData *d, int blk) {
    const int qp = self->cur_->qp;
    const int list = d->inter ? 3 : 0;
    const int *ls = self->level4_[list][qp % 6];
    int c[16];
    for (int p = 0; p < 16; ++p) c[p] = d->coef[blk][p] ? Scale4(d->coef[blk][p], ls[p], qp) : 0;
    const int W = self->frame_->width;
    idct4_add(c, &self->frame_->y[(size_t)((self->mby_ * 16 + (blk >> 2) * 4) * W + self->mbx_ * 16 + (blk & 3) * 4)], W);
}

static void add_luma8x8(H264MbDecoder *self, const H264MbData *d, int b8) {
    const int qp = self->cur_->qp;
    const int *ls = self->level8_[d->inter ? 1 : 0][qp % 6];
    int c[64];
    for (int p = 0; p < 64; ++p) c[p] = d->coef8[b8][p] ? Scale8(d->coef8[b8][p], ls[p], qp) : 0;
    const int W = self->frame_->width;
    idct8_add(c, &self->frame_->y[(size_t)((self->mby_ * 16 + (b8 >> 1) * 8) * W + self->mbx_ * 16 + (b8 & 1) * 8)], W);
}

static void add_luma_residual(H264MbDecoder *self, const H264MbData *d) {
    if (d->kind == H264_MB_I16) {
        // 8.5.10: the DC coefficients' Hadamard transform and scaling.
        const int qp = self->cur_->qp;
        int dc[16] = {0};
        if (d->has_dc_luma) {
            int t[16];
            const int16_t *c = d->dc_luma;
            for (int i = 0; i < 4; ++i) {
                const int a = c[i * 4 + 0], b = c[i * 4 + 1], e = c[i * 4 + 2], f = c[i * 4 + 3];
                t[i * 4 + 0] = a + b + e + f;
                t[i * 4 + 1] = a + b - e - f;
                t[i * 4 + 2] = a - b - e + f;
                t[i * 4 + 3] = a - b + e - f;
            }
            const int ls = self->level4_[0][qp % 6][0];
            for (int j = 0; j < 4; ++j) {
                const int a = t[j], b = t[4 + j], e = t[8 + j], f = t[12 + j];
                const int col[4] = {a + b + e + f, a + b - e - f, a - b - e + f, a - b + e - f};
                for (int i = 0; i < 4; ++i) {
                    const int64_t v = ((int64_t)(col[i])) * ls;
                    dc[i * 4 + j] = ClampCoef(qp >= 36 ? v * (((int64_t)1) << (qp / 6 - 6)) : (v + (1 << (5 - qp / 6))) >> (6 - qp / 6));
                }
            }
        }
        const int *ls = self->level4_[0][qp % 6];
        const int W = self->frame_->width;
        for (int blk = 0; blk < 16; ++blk) {
            const bool ac = (d->coded4 >> blk) & 1;
            if (!ac && dc[blk] == 0) continue;
            int c[16];
            c[0] = dc[blk];
            for (int p = 1; p < 16; ++p) c[p] = (ac && d->coef[blk][p]) ? Scale4(d->coef[blk][p], ls[p], qp) : 0;
            idct4_add(c, &self->frame_->y[(size_t)((self->mby_ * 16 + (blk >> 2) * 4) * W + self->mbx_ * 16 + (blk & 3) * 4)], W);
        }
        return;
    }
    if (d->t8) {
        for (int b8 = 0; b8 < 4; ++b8)
            if (d->coded8 & (1 << b8)) add_luma8x8(self, d, b8);
        return;
    }
    if (d->coded4 == 0) return;
    for (int blk = 0; blk < 16; ++blk)
        if (d->coded4 & (1 << blk)) add_luma4x4(self, d, blk);
}

static void add_chroma_residual(H264MbDecoder *self, const H264MbData *d) {
    if ((d->cbp & 0x30) == 0) return;
    const int cw = self->frame_->width / 2;
    for (int c = 0; c < 2; ++c) {
        const int qp = self->cur_->qpc[c];
        const int list = (d->inter ? 3 : 0) + 1 + c;
        const int *ls = self->level4_[list][qp % 6];
        int dc[4] = {0, 0, 0, 0};
        if (d->has_dc_chroma[c]) {
            // 8.5.11.1-2: 2x2 transform of the DC coefficients, then scaling.
            int cc[4];
            for (int i = 0; i < 4; ++i) cc[i] = d->dc_chroma[c][i];
            const int f[4] = {cc[0] + cc[1] + cc[2] + cc[3], cc[0] - cc[1] + cc[2] - cc[3], cc[0] + cc[1] - cc[2] - cc[3],
                              cc[0] - cc[1] - cc[2] + cc[3]};
            for (int i = 0; i < 4; ++i) dc[i] = ClampCoef((((int64_t)(f[i])) * ls[0] * (((int64_t)1) << (qp / 6))) >> 5);
        }
        uint8_t *plane = c == 0 ? self->frame_->u : self->frame_->v;
        for (int b = 0; b < 4; ++b) {
            const bool ac = (d->coded_chroma[c] >> b) & 1;
            if (!ac && dc[b] == 0) continue;
            int co[16];
            co[0] = dc[b];
            for (int p = 1; p < 16; ++p) co[p] = (ac && d->ac_chroma[c][b][p]) ? Scale4(d->ac_chroma[c][b][p], ls[p], qp) : 0;
            idct4_add(co, &plane[(size_t)((self->mby_ * 8 + (b >> 1) * 4) * cw + self->mbx_ * 8 + (b & 1) * 4)], cw);
        }
    }
}

// --- Intra prediction (8.3) ------------------------------------------------------------

// Intra4x4PredMode (8.3.1.1).
static void intra_pred4x4_modes(H264MbDecoder *self, H264MbData *d) {
    H264MbInfo *m = self->cur_;
    const bool constrained = self->ctx_->pps->constrained_intra_pred;
    for (int b = 0; b < 16; ++b) {
        const int bx = kBlkX[b], by = kBlkY[b];
        int mode_a = -1, mode_b = -1;
        bool dc_pred = false;
        // A: the block to the left; B: the block above.
        if (bx > 0) {
            mode_a = m->ipred[by * 4 + bx - 1];
        } else {
            const H264MbInfo *a = h264_mb_neighbor(self, -1, 0);
            if (!a || (constrained && !a->intra)) dc_pred = true;
            else mode_a = a->i4 ? a->ipred[by * 4 + 3] : 2;
        }
        if (by > 0) {
            mode_b = m->ipred[(by - 1) * 4 + bx];
        } else {
            const H264MbInfo *bb = h264_mb_neighbor(self, 0, -1);
            if (!bb || (constrained && !bb->intra)) dc_pred = true;
            else mode_b = bb->i4 ? bb->ipred[12 + bx] : 2;
        }
        const int pred = dc_pred ? 2 : imin(mode_a, mode_b);
        const int mode = d->prev_pred_flag[b] ? pred : (d->rem_pred_mode[b] < pred ? d->rem_pred_mode[b] : d->rem_pred_mode[b] + 1);
        m->ipred[by * 4 + bx] = (int8_t)(mode);
    }
}

// Intra8x8PredMode (8.3.2.1).
static void intra_pred8x8_modes(H264MbDecoder *self, H264MbData *d) {
    H264MbInfo *m = self->cur_;
    const bool constrained = self->ctx_->pps->constrained_intra_pred;
    for (int b8 = 0; b8 < 4; ++b8) {
        const int x8 = b8 & 1, y8 = b8 >> 1;
        int mode_a = -1, mode_b = -1;
        bool dc_pred = false;
        if (x8 > 0) {
            mode_a = m->ipred[y8 * 8];
        } else {
            const H264MbInfo *a = h264_mb_neighbor(self, -1, 0);
            if (!a || (constrained && !a->intra)) {
                dc_pred = true;
            } else if (!a->i4) {
                mode_a = 2;
            } else if (a->t8) {
                mode_a = a->ipred[y8 * 8 + 2];
            } else {
                mode_a = a->ipred[y8 * 8 + 3];  // its 8x8 block's 4x4 block 1 (top right)
            }
        }
        if (y8 > 0) {
            mode_b = m->ipred[x8 * 2];
        } else {
            const H264MbInfo *bb = h264_mb_neighbor(self, 0, -1);
            if (!bb || (constrained && !bb->intra)) {
                dc_pred = true;
            } else if (!bb->i4) {
                mode_b = 2;
            } else if (bb->t8) {
                mode_b = bb->ipred[8 + x8 * 2];
            } else {
                mode_b = bb->ipred[12 + x8 * 2];  // its 8x8 block's 4x4 block 2 (bottom left)
            }
        }
        const int pred = dc_pred ? 2 : imin(mode_a, mode_b);
        const int mode = d->prev_pred_flag[b8] ? pred : (d->rem_pred_mode[b8] < pred ? d->rem_pred_mode[b8] : d->rem_pred_mode[b8] + 1);
        for (int k = 0; k < 4; ++k) m->ipred[(y8 * 2 + (k >> 1)) * 4 + x8 * 2 + (k & 1)] = (int8_t)(mode);
    }
}

static void predict_intra4x4(H264MbDecoder *self, int bx, int by, int mode) {
    const int W = self->frame_->width;
    uint8_t *dst = &self->frame_->y[(size_t)((self->mby_ * 16 + by * 4) * W + self->mbx_ * 16 + bx * 4)];
    const bool left = bx > 0 || h264_mb_intra_neighbor(self, -1, 0);
    const bool top = by > 0 || h264_mb_intra_neighbor(self, 0, -1);
    bool topleft = false;
    if (bx > 0 && by > 0) topleft = true;
    else if (bx > 0) topleft = h264_mb_intra_neighbor(self, 0, -1) != NULL;
    else if (by > 0) topleft = h264_mb_intra_neighbor(self, -1, 0) != NULL;
    else topleft = h264_mb_intra_neighbor(self, -1, -1) != NULL;
    bool topright = false;
    if (by == 0) {
        topright = bx < 3 ? h264_mb_intra_neighbor(self, 0, -1) != NULL : h264_mb_intra_neighbor(self, 1, -1) != NULL;
    } else if (bx < 3) {
        topright = kRasterToBlk[(by - 1) * 4 + bx + 1] < kRasterToBlk[by * 4 + bx];
    }
    int T[8] = {0}, L[4] = {0}, Q = 0;
    if (top) {
        for (int i = 0; i < 4; ++i) T[i] = dst[-W + i];
        for (int i = 4; i < 8; ++i) T[i] = topright ? dst[-W + i] : T[3];
    }
    if (left)
        for (int i = 0; i < 4; ++i) L[i] = dst[i * W - 1];
    if (topleft) Q = dst[-W - 1];
#undef TQ
#undef LQ
#define TQ(i) ((i) < 0 ? Q : T[(i)])
#define LQ(i) ((i) < 0 ? Q : L[(i)])
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            int v = 128;
            switch (mode) {
                case 0: v = T[x]; break;
                case 1: v = L[y]; break;
                case 2:
                    if (left && top) v = (T[0] + T[1] + T[2] + T[3] + L[0] + L[1] + L[2] + L[3] + 4) >> 3;
                    else if (left) v = (L[0] + L[1] + L[2] + L[3] + 2) >> 2;
                    else if (top) v = (T[0] + T[1] + T[2] + T[3] + 2) >> 2;
                    break;
                case 3:
                    v = (x == 3 && y == 3) ? (T[6] + 3 * T[7] + 2) >> 2 : (T[x + y] + 2 * T[x + y + 1] + T[x + y + 2] + 2) >> 2;
                    break;
                case 4:
                    if (x > y) v = (TQ(x - y - 2) + 2 * TQ(x - y - 1) + TQ(x - y) + 2) >> 2;
                    else if (x < y) v = (LQ(y - x - 2) + 2 * LQ(y - x - 1) + LQ(y - x) + 2) >> 2;
                    else v = (T[0] + 2 * Q + L[0] + 2) >> 2;
                    break;
                case 5: {
                    const int z = 2 * x - y;
                    if (z >= 0 && (z & 1) == 0) v = (TQ(x - (y >> 1) - 1) + TQ(x - (y >> 1)) + 1) >> 1;
                    else if (z >= 0) v = (TQ(x - (y >> 1) - 2) + 2 * TQ(x - (y >> 1) - 1) + TQ(x - (y >> 1)) + 2) >> 2;
                    else if (z == -1) v = (L[0] + 2 * Q + T[0] + 2) >> 2;
                    else v = (LQ(y - 1) + 2 * LQ(y - 2) + LQ(y - 3) + 2) >> 2;
                    break;
                }
                case 6: {
                    const int z = 2 * y - x;
                    if (z >= 0 && (z & 1) == 0) v = (LQ(y - (x >> 1) - 1) + LQ(y - (x >> 1)) + 1) >> 1;
                    else if (z >= 0) v = (LQ(y - (x >> 1) - 2) + 2 * LQ(y - (x >> 1) - 1) + LQ(y - (x >> 1)) + 2) >> 2;
                    else if (z == -1) v = (L[0] + 2 * Q + T[0] + 2) >> 2;
                    else v = (TQ(x - 1) + 2 * TQ(x - 2) + TQ(x - 3) + 2) >> 2;
                    break;
                }
                case 7:
                    if ((y & 1) == 0) v = (T[x + (y >> 1)] + T[x + (y >> 1) + 1] + 1) >> 1;
                    else v = (T[x + (y >> 1)] + 2 * T[x + (y >> 1) + 1] + T[x + (y >> 1) + 2] + 2) >> 2;
                    break;
                case 8: {
                    const int z = x + 2 * y;
                    if (z > 5) v = L[3];
                    else if (z == 5) v = (L[2] + 3 * L[3] + 2) >> 2;
                    else if ((z & 1) == 0) v = (L[y + (x >> 1)] + L[y + (x >> 1) + 1] + 1) >> 1;
                    else v = (L[y + (x >> 1)] + 2 * L[y + (x >> 1) + 1] + L[y + (x >> 1) + 2] + 2) >> 2;
                    break;
                }
                default: break;
            }
            dst[y * W + x] = (uint8_t)(v);
        }
    }
}

static void predict_intra8x8(H264MbDecoder *self, int x8, int y8, int mode) {
    const int W = self->frame_->width;
    uint8_t *dst = &self->frame_->y[(size_t)((self->mby_ * 16 + y8 * 8) * W + self->mbx_ * 16 + x8 * 8)];
    const bool left = x8 > 0 || h264_mb_intra_neighbor(self, -1, 0);
    const bool top = y8 > 0 || h264_mb_intra_neighbor(self, 0, -1);
    bool topleft = false;
    if (x8 > 0 && y8 > 0) topleft = true;
    else if (x8 > 0) topleft = h264_mb_intra_neighbor(self, 0, -1) != NULL;
    else if (y8 > 0) topleft = h264_mb_intra_neighbor(self, -1, 0) != NULL;
    else topleft = h264_mb_intra_neighbor(self, -1, -1) != NULL;
    bool topright = false;
    if (y8 == 0) topright = x8 == 0 ? h264_mb_intra_neighbor(self, 0, -1) != NULL : h264_mb_intra_neighbor(self, 1, -1) != NULL;
    else topright = x8 == 0;
    // Unfiltered references p[-1..15, -1], p[-1, 0..7].
    int pt[16] = {0}, pl[8] = {0}, pq = 0;
    if (top) {
        for (int i = 0; i < 8; ++i) pt[i] = dst[-W + i];
        for (int i = 8; i < 16; ++i) pt[i] = topright ? dst[-W + i] : pt[7];
    }
    if (left)
        for (int i = 0; i < 8; ++i) pl[i] = dst[i * W - 1];
    if (topleft) pq = dst[-W - 1];
    // 8.3.2.2.1: reference sample filtering.
    int T[16] = {0}, L[8] = {0}, Q = 0;
    if (top) {
        T[0] = topleft ? (pq + 2 * pt[0] + pt[1] + 2) >> 2 : (3 * pt[0] + pt[1] + 2) >> 2;
        for (int i = 1; i < 15; ++i) T[i] = (pt[i - 1] + 2 * pt[i] + pt[i + 1] + 2) >> 2;
        T[15] = (pt[14] + 3 * pt[15] + 2) >> 2;
    }
    if (topleft) {
        if (top && left) Q = (pt[0] + 2 * pq + pl[0] + 2) >> 2;
        else if (top) Q = (3 * pq + pt[0] + 2) >> 2;
        else if (left) Q = (3 * pq + pl[0] + 2) >> 2;
        else Q = pq;
    }
    if (left) {
        L[0] = topleft ? (pq + 2 * pl[0] + pl[1] + 2) >> 2 : (3 * pl[0] + pl[1] + 2) >> 2;
        for (int i = 1; i < 7; ++i) L[i] = (pl[i - 1] + 2 * pl[i] + pl[i + 1] + 2) >> 2;
        L[7] = (pl[6] + 3 * pl[7] + 2) >> 2;
    }
#undef TQ
#undef LQ
#define TQ(i) ((i) < 0 ? Q : T[(i)])
#define LQ(i) ((i) < 0 ? Q : L[(i)])
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            int v = 128;
            switch (mode) {
                case 0: v = T[x]; break;
                case 1: v = L[y]; break;
                case 2: {
                    int st = 0, sl = 0;
                    for (int i = 0; i < 8; ++i) {
                        st += T[i];
                        sl += L[i];
                    }
                    if (top && left) v = (st + sl + 8) >> 4;
                    else if (left) v = (sl + 4) >> 3;
                    else if (top) v = (st + 4) >> 3;
                    break;
                }
                case 3:
                    v = (x == 7 && y == 7) ? (T[14] + 3 * T[15] + 2) >> 2 : (T[x + y] + 2 * T[x + y + 1] + T[x + y + 2] + 2) >> 2;
                    break;
                case 4:
                    if (x > y) v = (TQ(x - y - 2) + 2 * TQ(x - y - 1) + TQ(x - y) + 2) >> 2;
                    else if (x < y) v = (LQ(y - x - 2) + 2 * LQ(y - x - 1) + LQ(y - x) + 2) >> 2;
                    else v = (T[0] + 2 * Q + L[0] + 2) >> 2;
                    break;
                case 5: {
                    const int z = 2 * x - y;
                    if (z >= 0 && (z & 1) == 0) v = (TQ(x - (y >> 1) - 1) + TQ(x - (y >> 1)) + 1) >> 1;
                    else if (z >= 0) v = (TQ(x - (y >> 1) - 2) + 2 * TQ(x - (y >> 1) - 1) + TQ(x - (y >> 1)) + 2) >> 2;
                    else if (z == -1) v = (L[0] + 2 * Q + T[0] + 2) >> 2;
                    else v = (LQ(y - 2 * x - 1) + 2 * LQ(y - 2 * x - 2) + LQ(y - 2 * x - 3) + 2) >> 2;
                    break;
                }
                case 6: {
                    const int z = 2 * y - x;
                    if (z >= 0 && (z & 1) == 0) v = (LQ(y - (x >> 1) - 1) + LQ(y - (x >> 1)) + 1) >> 1;
                    else if (z >= 0) v = (LQ(y - (x >> 1) - 2) + 2 * LQ(y - (x >> 1) - 1) + LQ(y - (x >> 1)) + 2) >> 2;
                    else if (z == -1) v = (L[0] + 2 * Q + T[0] + 2) >> 2;
                    else v = (TQ(x - 2 * y - 1) + 2 * TQ(x - 2 * y - 2) + TQ(x - 2 * y - 3) + 2) >> 2;
                    break;
                }
                case 7:
                    if ((y & 1) == 0) v = (T[x + (y >> 1)] + T[x + (y >> 1) + 1] + 1) >> 1;
                    else v = (T[x + (y >> 1)] + 2 * T[x + (y >> 1) + 1] + T[x + (y >> 1) + 2] + 2) >> 2;
                    break;
                case 8: {
                    const int z = x + 2 * y;
                    if (z > 13) v = L[7];
                    else if (z == 13) v = (L[6] + 3 * L[7] + 2) >> 2;
                    else if ((z & 1) == 0) v = (L[y + (x >> 1)] + L[y + (x >> 1) + 1] + 1) >> 1;
                    else v = (L[y + (x >> 1)] + 2 * L[y + (x >> 1) + 1] + L[y + (x >> 1) + 2] + 2) >> 2;
                    break;
                }
                default: break;
            }
            dst[y * W + x] = (uint8_t)(v);
        }
    }
}

static void predict_intra16x16(H264MbDecoder *self, int mode) {
    const int W = self->frame_->width;
    uint8_t *dst = &self->frame_->y[(size_t)(self->mby_ * 16 * W + self->mbx_ * 16)];
    const bool left = h264_mb_intra_neighbor(self, -1, 0) != NULL;
    const bool top = h264_mb_intra_neighbor(self, 0, -1) != NULL;
    const bool topleft = h264_mb_intra_neighbor(self, -1, -1) != NULL;
    int T[16] = {0}, L[16] = {0}, Q = 0;
    if (top)
        for (int i = 0; i < 16; ++i) T[i] = dst[-W + i];
    if (left)
        for (int i = 0; i < 16; ++i) L[i] = dst[i * W - 1];
    if (topleft) Q = dst[-W - 1];
    if (mode == 3) {
        int H = 0, V = 0;
        for (int i = 0; i < 8; ++i) {
            H += (i + 1) * (T[8 + i] - (i == 7 ? Q : T[6 - i]));
            V += (i + 1) * (L[8 + i] - (i == 7 ? Q : L[6 - i]));
        }
        const int a = 16 * (L[15] + T[15]);
        const int b = (5 * H + 32) >> 6, c = (5 * V + 32) >> 6;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) dst[y * W + x] = Clip1((a + b * (x - 7) + c * (y - 7) + 16) >> 5);
        return;
    }
    int dc = 128;
    if (mode == 2) {
        int st = 0, sl = 0;
        for (int i = 0; i < 16; ++i) {
            st += T[i];
            sl += L[i];
        }
        if (top && left) dc = (st + sl + 16) >> 5;
        else if (left) dc = (sl + 8) >> 4;
        else if (top) dc = (st + 8) >> 4;
    }
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) dst[y * W + x] = (uint8_t)(mode == 0 ? T[x] : (mode == 1 ? L[y] : dc));
}

static void predict_intra_chroma(H264MbDecoder *self, int mode) {
    const int cw = self->frame_->width / 2;
    const bool left = h264_mb_intra_neighbor(self, -1, 0) != NULL;
    const bool top = h264_mb_intra_neighbor(self, 0, -1) != NULL;
    const bool topleft = h264_mb_intra_neighbor(self, -1, -1) != NULL;
    for (int c = 0; c < 2; ++c) {
        uint8_t *plane = c == 0 ? self->frame_->u : self->frame_->v;
        uint8_t *dst = &plane[(size_t)(self->mby_ * 8 * cw + self->mbx_ * 8)];
        int T[8] = {0}, L[8] = {0}, Q = 0;
        if (top)
            for (int i = 0; i < 8; ++i) T[i] = dst[-cw + i];
        if (left)
            for (int i = 0; i < 8; ++i) L[i] = dst[i * cw - 1];
        if (topleft) Q = dst[-cw - 1];
        if (mode == 0) {
            // 8.3.4.1-3: DC per 4x4 chroma block.
            for (int b = 0; b < 4; ++b) {
                const int xo = (b & 1) * 4, yo = (b >> 1) * 4;
                int st = 0, sl = 0;
                for (int i = 0; i < 4; ++i) {
                    st += T[xo + i];
                    sl += L[yo + i];
                }
                int v = 128;
                if ((xo == 0 && yo == 0) || (xo > 0 && yo > 0)) {
                    if (top && left) v = (st + sl + 4) >> 3;
                    else if (left) v = (sl + 2) >> 2;
                    else if (top) v = (st + 2) >> 2;
                } else if (xo > 0) {
                    if (top) v = (st + 2) >> 2;
                    else if (left) v = (sl + 2) >> 2;
                } else {
                    if (left) v = (sl + 2) >> 2;
                    else if (top) v = (st + 2) >> 2;
                }
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x) dst[(yo + y) * cw + xo + x] = (uint8_t)(v);
            }
        } else if (mode == 1) {
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) dst[y * cw + x] = (uint8_t)(L[y]);
        } else if (mode == 2) {
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) dst[y * cw + x] = (uint8_t)(T[x]);
        } else {
            int H = 0, V = 0;
            for (int i = 0; i < 4; ++i) {
                H += (i + 1) * (T[4 + i] - (i == 3 ? Q : T[2 - i]));
                V += (i + 1) * (L[4 + i] - (i == 3 ? Q : L[2 - i]));
            }
            const int a = 16 * (L[7] + T[7]);
            const int b = (34 * H + 32) >> 6, cc = (34 * V + 32) >> 6;
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) dst[y * cw + x] = Clip1((a + b * (x - 3) + cc * (y - 3) + 16) >> 5);
        }
    }
}

// --- Motion vectors (8.4.1) -------------------------------------------------------------

typedef struct Nb {
    bool avail;
    int ref;
    int mv[2];
} Nb;

static Nb neighbor_motion(const H264MbDecoder *self, int list, int x, int y) {
    Nb n = {false, -1, {0, 0}};
    const H264MbInfo *m = NULL;
    int bx = 0, by = 0;
    if (y < 0) {
        if (x < 0) m = h264_mb_neighbor(self, -1, -1);
        else if (x < 16) m = h264_mb_neighbor(self, 0, -1);
        else m = h264_mb_neighbor(self, 1, -1);
        by = 3;
        bx = (x & 15) >> 2;
    } else if (x < 0) {
        m = h264_mb_neighbor(self, -1, 0);
        bx = 3;
        by = y >> 2;
    } else if (x >= 16) {
        return n;
    } else {
        bx = x >> 2;
        by = y >> 2;
        if (!(self->decoded4_ & (1 << (by * 4 + bx)))) return n;
        m = self->cur_;
    }
    if (!m) return n;
    n.avail = true;
    if (m->intra) return n;
    const int ref = m->ref[list][(by >> 1) * 2 + (bx >> 1)];
    if (ref < 0) return n;
    n.ref = ref;
    n.mv[0] = m->mv[list][by * 4 + bx][0];
    n.mv[1] = m->mv[list][by * 4 + bx][1];
    return n;
}

// 8.4.1.3: the motion vector predictor of a partition at (x, y), w x h.
// `shape`: 1 for a 16x8 partition, 2 for 8x16, 0 otherwise.
static void predict_mv(H264MbDecoder *self, int list, int ref, int x, int y, int w, int h, int shape, int part, int mvp[2]) {
    (void)h;
    Nb a = neighbor_motion(self, list, x - 1, y);
    Nb b = neighbor_motion(self, list, x, y - 1);
    Nb c = neighbor_motion(self, list, x + w, y - 1);
    if (!c.avail) c = neighbor_motion(self, list, x - 1, y - 1);
    if (shape == 1) {
        if (part == 0 && b.ref == ref) {
            mvp[0] = b.mv[0];
            mvp[1] = b.mv[1];
            return;
        }
        if (part == 1 && a.ref == ref) {
            mvp[0] = a.mv[0];
            mvp[1] = a.mv[1];
            return;
        }
    } else if (shape == 2) {
        if (part == 0 && a.ref == ref) {
            mvp[0] = a.mv[0];
            mvp[1] = a.mv[1];
            return;
        }
        if (part == 1 && c.ref == ref) {
            mvp[0] = c.mv[0];
            mvp[1] = c.mv[1];
            return;
        }
    }
    if (!b.avail && !c.avail && a.avail) {
        b = a;
        c = a;
    }
    const int matches = (a.ref == ref) + (b.ref == ref) + (c.ref == ref);
    if (matches == 1) {
        const Nb *n = a.ref == ref ? &a : (b.ref == ref ? &b : &c);
        mvp[0] = n->mv[0];
        mvp[1] = n->mv[1];
        return;
    }
    mvp[0] = Median(a.mv[0], b.mv[0], c.mv[0]);
    mvp[1] = Median(a.mv[1], b.mv[1], c.mv[1]);
}

// 8.4.1.1: P_Skip.
static void p_skip_mv(H264MbDecoder *self, int mv[2]) {
    mv[0] = mv[1] = 0;
    const Nb a = neighbor_motion(self, 0, -1, 0);
    const Nb b = neighbor_motion(self, 0, 0, -1);
    if (!a.avail || !b.avail) return;
    if ((a.ref == 0 && a.mv[0] == 0 && a.mv[1] == 0) || (b.ref == 0 && b.mv[0] == 0 && b.mv[1] == 0)) return;
    predict_mv(self, 0, 0, 0, 0, 16, 16, 0, 0, mv);
}

static void set_motion(H264MbDecoder *self, int list, int x, int y, int w, int h, int ref, const int mv[2]) {
    H264MbInfo *m = self->cur_;
    for (int by = y >> 2; by < (y + h) >> 2; ++by)
        for (int bx = x >> 2; bx < (x + w) >> 2; ++bx) {
            m->mv[list][by * 4 + bx][0] = (int16_t)(ref >= 0 ? mv[0] : 0);
            m->mv[list][by * 4 + bx][1] = (int16_t)(ref >= 0 ? mv[1] : 0);
        }
    for (int b8y = y >> 3; b8y < (y + h + 7) >> 3; ++b8y)
        for (int b8x = x >> 3; b8x < (x + w + 7) >> 3; ++b8x) {
            const int b8 = b8y * 2 + b8x;
            m->ref[list][b8] = (int8_t)(ref);
            if (ref >= 0) {
                const H264Frame *f = self->ctx_->refs[list][(size_t)(ref)];
                m->ref_uid[list][b8] = f->uid;
                m->ref_poc[list][b8] = f->poc;
                m->ref_long[list][b8] = f->long_ref;
            } else {
                m->ref_uid[list][b8] = -1;
            }
        }
}

static void mark_decoded(uint16_t *mask, int x, int y, int w, int h) {
    for (int by = y >> 2; by < (y + h) >> 2; ++by)
        for (int bx = x >> 2; bx < (x + w) >> 2; ++bx) *mask = (uint16_t)(*mask | (1 << (by * 4 + bx)));
}

// 8.4.1.2.2: spatial direct prediction for the 8x8 blocks b8_first..b8_last.
static void direct_spatial(H264MbDecoder *self, int b8_first, int b8_last) {
    if (!self->spatial_cache_valid_) {
        // Reference indices and predictors come from the neighbours of the
        // whole macroblock, so they are worked out once per macroblock.
        const uint16_t saved = self->decoded4_;
        self->decoded4_ = 0;
        for (int list = 0; list < 2; ++list) {
            const Nb a = neighbor_motion(self, list, -1, 0);
            const Nb b = neighbor_motion(self, list, 0, -1);
            Nb c = neighbor_motion(self, list, 16, -1);
            if (!c.avail) c = neighbor_motion(self, list, -1, -1);
            self->spatial_ref_[list] = MinPositive(a.ref, MinPositive(b.ref, c.ref));
        }
        self->spatial_zero_ = self->spatial_ref_[0] < 0 && self->spatial_ref_[1] < 0;
        if (self->spatial_zero_) self->spatial_ref_[0] = self->spatial_ref_[1] = 0;
        for (int list = 0; list < 2; ++list) {
            self->spatial_mv_[list][0] = self->spatial_mv_[list][1] = 0;
            if (self->spatial_ref_[list] >= 0 && !self->spatial_zero_) predict_mv(self, list, self->spatial_ref_[list], 0, 0, 16, 16, 0, 0, self->spatial_mv_[list]);
        }
        self->decoded4_ = saved;
        self->spatial_cache_valid_ = true;
    }
    const H264Frame *col = self->ctx_->refs[1][0];
    const H264MbInfo *cm = &col->mbs[(size_t)(self->mby_ * self->width_mbs_ + self->mbx_)];
    const bool col_short = !col->long_ref;
    const bool inference = self->ctx_->sps->direct_8x8_inference;
    for (int b8 = b8_first; b8 <= b8_last; ++b8) {
        const int x8 = (b8 & 1) * 8, y8 = (b8 >> 1) * 8;
        for (int k = 0; k < (inference ? 1 : 4); ++k) {
            const int x = inference ? x8 : x8 + (k & 1) * 4, y = inference ? y8 : y8 + (k >> 1) * 4;
            const int size = inference ? 8 : 4;
            // The colocated 4x4 block: the 8x8 block's corner under direct_8x8_inference.
            const int cbx = inference ? ((b8 & 1) ? 3 : 0) : x >> 2, cby = inference ? ((b8 >> 1) ? 3 : 0) : y >> 2;
            bool col_zero = false;
            if (col_short && !cm->intra) {
                const int cb8 = (cby >> 1) * 2 + (cbx >> 1);
                const int cl = cm->ref[0][cb8] >= 0 ? 0 : 1;
                const int16_t *mv = cm->mv[cl][cby * 4 + cbx];
                col_zero = cm->ref[cl][cb8] == 0 && abs(mv[0]) <= 1 && abs(mv[1]) <= 1;
            }
            for (int list = 0; list < 2; ++list) {
                int mv[2] = {self->spatial_mv_[list][0], self->spatial_mv_[list][1]};
                if (self->spatial_zero_ || self->spatial_ref_[list] < 0 || (self->spatial_ref_[list] == 0 && col_zero)) mv[0] = mv[1] = 0;
                set_motion(self, list, x, y, size, size, self->spatial_ref_[list], mv);
            }
        }
        mark_decoded(&self->decoded4_, x8, y8, 8, 8);
    }
}

// 8.4.1.2.3: temporal direct prediction.
static void direct_temporal(H264MbDecoder *self, int b8_first, int b8_last) {
    const H264Frame *col = self->ctx_->refs[1][0];
    const H264MbInfo *cm = &col->mbs[(size_t)(self->mby_ * self->width_mbs_ + self->mbx_)];
    const bool inference = self->ctx_->sps->direct_8x8_inference;
    const int cur_poc = self->frame_->poc;
    for (int b8 = b8_first; b8 <= b8_last; ++b8) {
        const int x8 = (b8 & 1) * 8, y8 = (b8 >> 1) * 8;
        for (int k = 0; k < (inference ? 1 : 4); ++k) {
            const int x = inference ? x8 : x8 + (k & 1) * 4, y = inference ? y8 : y8 + (k >> 1) * 4;
            const int size = inference ? 8 : 4;
            const int cbx = inference ? ((b8 & 1) ? 3 : 0) : x >> 2, cby = inference ? ((b8 >> 1) ? 3 : 0) : y >> 2;
            int mv_col[2] = {0, 0};
            int ref0 = 0;
            if (!cm->intra) {
                const int cb8 = (cby >> 1) * 2 + (cbx >> 1);
                const int cl = cm->ref[0][cb8] >= 0 ? 0 : 1;
                mv_col[0] = cm->mv[cl][cby * 4 + cbx][0];
                mv_col[1] = cm->mv[cl][cby * 4 + cbx][1];
                // The lowest list 0 index of the picture the colocated block used.
                const int uid = cm->ref_uid[cl][cb8];
                for (size_t i = 0; i < (size_t)self->ctx_->num_refs[0]; ++i)
                    if (self->ctx_->refs[0][i]->uid == uid) {
                        ref0 = (int)(i);
                        break;
                    }
            }
            const H264Frame *pic0 = self->ctx_->refs[0][(size_t)(ref0)];
            const H264Frame *pic1 = self->ctx_->refs[1][0];
            int mv0[2], mv1[2];
            const int td_raw = pic1->poc - pic0->poc;
            if (pic0->long_ref || td_raw == 0) {
                mv0[0] = mv_col[0];
                mv0[1] = mv_col[1];
                mv1[0] = mv1[1] = 0;
            } else {
                const int tb = Clip3(-128, 127, cur_poc - pic0->poc);
                const int td = Clip3(-128, 127, td_raw);
                const int tx = (16384 + abs(td / 2)) / td;
                const int dsf = Clip3(-1024, 1023, (tb * tx + 32) >> 6);
                for (int i = 0; i < 2; ++i) {
                    mv0[i] = (dsf * mv_col[i] + 128) >> 8;
                    mv1[i] = mv0[i] - mv_col[i];
                }
            }
            set_motion(self, 0, x, y, size, size, ref0, mv0);
            set_motion(self, 1, x, y, size, size, 0, mv1);
        }
        mark_decoded(&self->decoded4_, x8, y8, 8, 8);
    }
}

static void direct(H264MbDecoder *self, int b8_first, int b8_last) {
    if (self->ctx_->sh->direct_spatial) {
        direct_spatial(self, b8_first, b8_last);
    } else {
        direct_temporal(self, b8_first, b8_last);
    }
}

// Motion-compensates a direct 8x8 block: whole, or as 4x4 blocks without
// direct_8x8_inference.
static void compensate_direct(H264MbDecoder *self, int b8) {
    const int x8 = (b8 & 1) * 8, y8 = (b8 >> 1) * 8;
    if (self->ctx_->sps->direct_8x8_inference) {
        motion_compensate(self, x8, y8, 8, 8);
    } else {
        for (int k = 0; k < 4; ++k) motion_compensate(self, x8 + (k & 1) * 4, y8 + (k >> 1) * 4, 4, 4);
    }
}

static void derive_motion(H264MbDecoder *self, H264MbData *d) {
    H264MbInfo *m = self->cur_;
    if (d->kind == H264_MB_P_SKIP) {
        int mv[2];
        p_skip_mv(self, mv);
        set_motion(self, 0, 0, 0, 16, 16, 0, mv);
        self->decoded4_ = 0xffff;
        motion_compensate(self, 0, 0, 16, 16);
        return;
    }
    if (d->kind == H264_MB_B_SKIP || d->kind == H264_MB_B_DIRECT16) {
        direct(self, 0, 3);
        for (int b8 = 0; b8 < 4; ++b8) {
            m->sub_direct[b8] = true;
            compensate_direct(self, b8);
        }
        return;
    }
    if (d->part != H264_PART_8X8) {
        const int parts = d->part == H264_PART_16X16 ? 1 : 2;
        for (int p = 0; p < parts; ++p) {
            int x = 0, y = 0, w = 16, h = 16;
            if (d->part == H264_PART_16X8) {
                y = p * 8;
                h = 8;
            } else if (d->part == H264_PART_8X16) {
                x = p * 8;
                w = 8;
            }
            const int shape = d->part == H264_PART_16X8 ? 1 : (d->part == H264_PART_8X16 ? 2 : 0);
            for (int list = 0; list < 2; ++list) {
                if (!(d->part_pred[p] & (1 << list))) continue;
                int mv[2];
                predict_mv(self, list, d->ref[list][p], x, y, w, h, shape, p, mv);
                mv[0] += d->mvd[list][p][0];
                mv[1] += d->mvd[list][p][1];
                set_motion(self, list, x, y, w, h, d->ref[list][p], mv);
                for (int by = y >> 2; by < (y + h) >> 2; ++by)
                    for (int bx = x >> 2; bx < (x + w) >> 2; ++bx) {
                        m->mvd[list][by * 4 + bx][0] = (uint8_t)(imin(abs((int)(d->mvd[list][p][0])), 255));
                        m->mvd[list][by * 4 + bx][1] = (uint8_t)(imin(abs((int)(d->mvd[list][p][1])), 255));
                    }
            }
            mark_decoded(&self->decoded4_, x, y, w, h);
            motion_compensate(self, x, y, w, h);
        }
        return;
    }
    for (int b8 = 0; b8 < 4; ++b8) {
        const int x8 = (b8 & 1) * 8, y8 = (b8 >> 1) * 8;
        if (d->sub_direct[b8]) {
            m->sub_direct[b8] = true;
            direct(self, b8, b8);
            compensate_direct(self, b8);
            continue;
        }
        const int shape = d->sub_shape[b8];
        const int parts = h264_sub_part_count(shape);
        const int sw = (shape == H264_SUB_8X8 || shape == H264_SUB_8X4) ? 8 : 4;
        const int sh = (shape == H264_SUB_8X8 || shape == H264_SUB_4X8) ? 8 : 4;
        for (int s = 0; s < parts; ++s) {
            const int x = x8 + (sw == 8 ? 0 : (s & 1) * 4);
            const int y = y8 + (sh == 8 ? 0 : (sw == 8 ? s * 4 : (s >> 1) * 4));
            for (int list = 0; list < 2; ++list) {
                if (!(d->sub_pred[b8] & (1 << list))) continue;
                int mv[2];
                predict_mv(self, list, d->ref[list][b8], x, y, sw, sh, 0, 0, mv);
                mv[0] += d->mvd[list][b8 * 4 + s][0];
                mv[1] += d->mvd[list][b8 * 4 + s][1];
                set_motion(self, list, x, y, sw, sh, d->ref[list][b8], mv);
                for (int by = y >> 2; by < (y + sh) >> 2; ++by)
                    for (int bx = x >> 2; bx < (x + sw) >> 2; ++bx) {
                        m->mvd[list][by * 4 + bx][0] = (uint8_t)(imin(abs((int)(d->mvd[list][b8 * 4 + s][0])), 255));
                        m->mvd[list][by * 4 + bx][1] = (uint8_t)(imin(abs((int)(d->mvd[list][b8 * 4 + s][1])), 255));
                    }
            }
            // A list this sub-macroblock doesn't use still needs its
            // reference index cleared for the 8x8 block.
            for (int list = 0; list < 2; ++list)
                if (!(d->sub_pred[b8] & (1 << list)) && s == 0) {
                    const int zero[2] = {0, 0};
                    set_motion(self, list, x8, y8, 8, 8, -1, zero);
                }
            mark_decoded(&self->decoded4_, x, y, sw, sh);
            motion_compensate(self, x, y, sw, sh);
        }
    }
}

// --- Motion compensation (8.4.2) ---------------------------------------------------------


// 8.4.2.2.1: luma sample interpolation for a w x h block whose integer
// position is (ix, iy) and fractional position (fx, fy) in quarter samples.
static int tap6(int a, int b, int c, int d, int e, int f) { return a - 5 * b + 20 * c + 20 * d - 5 * e + f; }

static void luma_interp(const H264Frame *ref, int ix, int iy, int fx, int fy, int w, int h, uint8_t *dst) {
    const int W = ref->width, H = ref->height;
    // The source window: 2 samples left/above, 3 right/below.
    uint8_t edge[(16 + 5) * (16 + 5)];
    const uint8_t *src = NULL;
    int ss = 0;
    if (ix - 2 >= 0 && iy - 2 >= 0 && ix + w + 3 <= W && iy + h + 3 <= H) {
        src = &ref->y[(size_t)(iy * W + ix)];
        ss = W;
    } else {
        ss = w + 5;
        for (int y = 0; y < h + 5; ++y) {
            const int sy = Clip3(0, H - 1, iy - 2 + y);
            for (int x = 0; x < w + 5; ++x) edge[y * ss + x] = ref->y[(size_t)(sy * W + Clip3(0, W - 1, ix - 2 + x))];
        }
        src = edge + 2 * ss + 2;
    }
#undef G
#define G(x, y) ((int)src[(y) * ss + (x)])
    if (fx == 0 && fy == 0) {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) dst[y * 16 + x] = (uint8_t)(G(x, y));
        return;
    }
    // b: horizontal half samples, rows 0..h (row h is 's' for the row
    // below); hh: vertical half samples, columns 0..w (column w is 'm');
    // j: the centre half samples.
    uint8_t b[17][16], hh[16][17], j[16][16];
    const bool need_s = fy == 3 && fx != 0;
    const bool need_m = fx == 3 && fy != 0;
    // Which intermediates the position uses: b for a b c e f g (and s),
    // h for d h n e i p (and m), j for f i j k q.
    const bool use_b = fx != 0 && fy != 2;
    const bool use_h = fy != 0 && fx != 2;
    const bool use_j = (fx == 2 && fy != 0) || (fy == 2 && fx != 0);
    if (use_b || need_s) {
        const int rows = need_s ? h + 1 : h;
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < w; ++x)
                b[y][x] = Clip1((tap6(G(x - 2, y), G(x - 1, y), G(x, y), G(x + 1, y), G(x + 2, y), G(x + 3, y)) + 16) >> 5);
    }
    if (use_h || need_m) {
        const int cols = need_m ? w + 1 : w;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < cols; ++x)
                hh[y][x] = Clip1((tap6(G(x, y - 2), G(x, y - 1), G(x, y), G(x, y + 1), G(x, y + 2), G(x, y + 3)) + 16) >> 5);
    }
    if (use_j) {
        int b1[21][16];
        for (int y = -2; y < h + 3; ++y)
            for (int x = 0; x < w; ++x) b1[y + 2][x] = tap6(G(x - 2, y), G(x - 1, y), G(x, y), G(x + 1, y), G(x + 2, y), G(x + 3, y));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                j[y][x] = Clip1((tap6(b1[y][x], b1[y + 1][x], b1[y + 2][x], b1[y + 3][x], b1[y + 4][x], b1[y + 5][x]) + 512) >> 10);
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int v = 0;
            switch (fy * 4 + fx) {
                case 1: v = (G(x, y) + b[y][x] + 1) >> 1; break;              // a
                case 2: v = b[y][x]; break;                                   // b
                case 3: v = (G(x + 1, y) + b[y][x] + 1) >> 1; break;          // c
                case 4: v = (G(x, y) + hh[y][x] + 1) >> 1; break;             // d
                case 5: v = (b[y][x] + hh[y][x] + 1) >> 1; break;             // e
                case 6: v = (b[y][x] + j[y][x] + 1) >> 1; break;              // f
                case 7: v = (b[y][x] + hh[y][x + 1] + 1) >> 1; break;         // g
                case 8: v = hh[y][x]; break;                                  // h
                case 9: v = (hh[y][x] + j[y][x] + 1) >> 1; break;             // i
                case 10: v = j[y][x]; break;                                  // j
                case 11: v = (j[y][x] + hh[y][x + 1] + 1) >> 1; break;        // k
                case 12: v = (G(x, y + 1) + hh[y][x] + 1) >> 1; break;        // n
                case 13: v = (hh[y][x] + b[y + 1][x] + 1) >> 1; break;        // p
                case 14: v = (j[y][x] + b[y + 1][x] + 1) >> 1; break;         // q
                case 15: v = (hh[y][x + 1] + b[y + 1][x] + 1) >> 1; break;    // r
                default: break;
            }
            dst[y * 16 + x] = (uint8_t)(v);
        }
    }
}

// 8.4.2.2.2: chroma sample interpolation (eighth samples).
static int chroma_at(const uint8_t *plane, bool inside, int cw, int ch, int x, int y) {
    if (inside) return plane[(size_t)(y * cw + x)];
    return plane[(size_t)(Clip3(0, ch - 1, y) * cw + Clip3(0, cw - 1, x))];
}

static void chroma_interp(const uint8_t *plane, int cw, int ch, int ix, int iy, int fx, int fy, int w, int h, uint8_t *dst) {
    const bool inside = ix >= 0 && iy >= 0 && ix + w + 1 <= cw && iy + h + 1 <= ch;
#define at(x, y) chroma_at(plane, inside, cw, ch, (x), (y))
    const int wa = (8 - fx) * (8 - fy), wb = fx * (8 - fy), wc = (8 - fx) * fy, wd = fx * fy;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int X = ix + x, Y = iy + y;
            dst[y * 8 + x] = (uint8_t)((wa * at(X, Y) + wb * at(X + 1, Y) + wc * at(X, Y + 1) + wd * at(X + 1, Y + 1) + 32) >> 6);
        }
}


static void compute_implicit_weights(H264MbDecoder *self) {
    const int cur_poc = self->frame_->poc;
    for (size_t i = 0; i < (size_t)self->ctx_->num_refs[0] && i < 32; ++i)
        for (size_t k = 0; k < (size_t)self->ctx_->num_refs[1] && k < 32; ++k) {
            const H264Frame *p0 = self->ctx_->refs[0][i];
            const H264Frame *p1 = self->ctx_->refs[1][k];
            int w1 = 32;
            const int td_raw = p1->poc - p0->poc;
            if (td_raw != 0 && !p0->long_ref && !p1->long_ref) {
                const int tb = Clip3(-128, 127, cur_poc - p0->poc);
                const int td = Clip3(-128, 127, td_raw);
                const int tx = (16384 + abs(td / 2)) / td;
                const int dsf = Clip3(-1024, 1023, (tb * tx + 32) >> 6);
                if ((dsf >> 2) >= -64 && (dsf >> 2) <= 128) w1 = dsf >> 2;
            }
            self->implicit_w_[i][k] = w1;
        }
}

// Explicit weighted prediction's weight and offset of `list` for one plane.
static void mc_weight(const H264SliceHeader *sh, const int refs[2], int plane, int list, int *wgt, int *off) {
    const int r = refs[list];
    if (plane == 0) {
        *wgt = sh->luma_weight[list][r];
        *off = sh->luma_offset[list][r];
    } else {
        *wgt = sh->chroma_weight[list][r][plane - 1];
        *off = sh->chroma_offset[list][r][plane - 1];
    }
}

// One plane: combines the per-list predictions into dst.
static void mc_combine(const H264MbDecoder *self, const int refs[2], bool implicit, bool explicit_w, const uint8_t *p0,
                       const uint8_t *p1, int pstride, uint8_t *dst, int dstride, int bw, int bh, int plane) {
    const H264SliceHeader *sh = self->ctx_->sh;
    const bool bi = refs[0] >= 0 && refs[1] >= 0;
    const int single = refs[0] >= 0 ? 0 : 1;
    if (bi && implicit) {
        const int w1 = self->implicit_w_[refs[0]][refs[1]], w0 = 64 - w1;
        for (int yy = 0; yy < bh; ++yy)
            for (int xx = 0; xx < bw; ++xx)
                dst[yy * dstride + xx] = Clip1((p0[yy * pstride + xx] * w0 + p1[yy * pstride + xx] * w1 + 32) >> 6);
        return;
    }
    if (explicit_w) {
        const int log_wd = plane == 0 ? sh->luma_log2_denom : sh->chroma_log2_denom;
        if (bi) {
            int w0 = 0, o0 = 0, w1 = 0, o1 = 0;
            mc_weight(sh, refs, plane, 0, &w0, &o0);
            mc_weight(sh, refs, plane, 1, &w1, &o1);
            for (int yy = 0; yy < bh; ++yy)
                for (int xx = 0; xx < bw; ++xx)
                    dst[yy * dstride + xx] = Clip1(((p0[yy * pstride + xx] * w0 + p1[yy * pstride + xx] * w1 + (1 << log_wd)) >> (log_wd + 1)) +
                                                   ((o0 + o1 + 1) >> 1));
        } else {
            int wgt = 0, off = 0;
            mc_weight(sh, refs, plane, single, &wgt, &off);
            const uint8_t *p = single == 0 ? p0 : p1;
            for (int yy = 0; yy < bh; ++yy)
                for (int xx = 0; xx < bw; ++xx) {
                    const int s = p[yy * pstride + xx];
                    dst[yy * dstride + xx] = log_wd >= 1 ? Clip1(((s * wgt + (1 << (log_wd - 1))) >> log_wd) + off) : Clip1(s * wgt + off);
                }
        }
        return;
    }
    if (bi) {
        for (int yy = 0; yy < bh; ++yy)
            for (int xx = 0; xx < bw; ++xx)
                dst[yy * dstride + xx] = (uint8_t)((p0[yy * pstride + xx] + p1[yy * pstride + xx] + 1) >> 1);
    } else {
        const uint8_t *p = single == 0 ? p0 : p1;
        for (int yy = 0; yy < bh; ++yy) memcpy(dst + yy * dstride, p + yy * pstride, (size_t)(bw));
    }
}

static void motion_compensate(H264MbDecoder *self, int x, int y, int w, int h) {
    const H264MbInfo *m = self->cur_;
    const H264SliceHeader *sh = self->ctx_->sh;
    const int b8 = (y >> 3) * 2 + (x >> 3), blk = (y >> 2) * 4 + (x >> 2);
    const int refs[2] = {m->ref[0][b8], m->ref[1][b8]};
    uint8_t pl[2][256], pcb[2][64], pcr[2][64];
    const int X = self->mbx_ * 16 + x, Y = self->mby_ * 16 + y;
    const int cw = self->frame_->width / 2, ch = self->frame_->height / 2;
    for (int list = 0; list < 2; ++list) {
        if (refs[list] < 0) continue;
        const H264Frame *rf = self->ctx_->refs[list][(size_t)(refs[list])];
        const int mvx = m->mv[list][blk][0], mvy = m->mv[list][blk][1];
        luma_interp(rf, X + (mvx >> 2), Y + (mvy >> 2), mvx & 3, mvy & 3, w, h, pl[list]);
        const int cx = X / 2 + (mvx >> 3), cy = Y / 2 + (mvy >> 3);
        chroma_interp(rf->u, cw, ch, cx, cy, mvx & 7, mvy & 7, w / 2, h / 2, pcb[list]);
        chroma_interp(rf->v, cw, ch, cx, cy, mvx & 7, mvy & 7, w / 2, h / 2, pcr[list]);
    }
    const int W = self->frame_->width;
    uint8_t *dy = &self->frame_->y[(size_t)(Y * W + X)];
    uint8_t *du = &self->frame_->u[(size_t)((Y / 2) * cw + X / 2)];
    uint8_t *dv = &self->frame_->v[(size_t)((Y / 2) * cw + X / 2)];
    const bool implicit = sh->type == H264_SLICE_B && self->ctx_->pps->weighted_bipred_idc == 2;
    const bool explicit_w = sh->has_weights;
    if (refs[0] < 0 && refs[1] < 0) return;  // (a damaged stream)
    mc_combine(self, refs, implicit, explicit_w, pl[0], pl[1], 16, dy, W, w, h, 0);
    mc_combine(self, refs, implicit, explicit_w, pcb[0], pcb[1], 8, du, cw, w / 2, h / 2, 1);
    mc_combine(self, refs, implicit, explicit_w, pcr[0], pcr[1], 8, dv, cw, w / 2, h / 2, 2);
}

