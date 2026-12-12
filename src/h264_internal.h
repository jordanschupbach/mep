#ifndef MEP_H264_INTERNAL_H
#define MEP_H264_INTERNAL_H

// Internals shared by the H.264 decoder's translation units (h264_decoder.c,
// h264_slice.c, h264_mb.c, h264_cabac_mb.c, h264_cabac.c, h264_deblock.c,
// h264_tables.c) and its test. Not part of the player-facing API -- that
// is h264_decoder.h. The hot inline helpers (bit reader, VLC lookup,
// neighbour lookup) are C only; C++ reaches the bit reader through the
// exported h264_br_* functions.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "h264_decoder.h"

#ifdef __cplusplus
extern "C" {
#endif

// --- Tables (h264_tables.c; ITU-T H.264 clause numbers alongside) ------------

// CAVLC (9.2): coeff_token by nC class [0..3] (0<=nC<2, 2<=nC<4, 4<=nC<8,
// 8<=nC), indexed TotalCoeff * 4 + TrailingOnes; length 0 = no such code.
extern const uint8_t h264_coeff_token_len[4][4 * 17];
extern const uint8_t h264_coeff_token_bits[4][4 * 17];
// coeff_token for chroma DC 4:2:0 (nC == -1), TotalCoeff 0..4.
extern const uint8_t h264_chroma_dc_coeff_token_len[4 * 5];
extern const uint8_t h264_chroma_dc_coeff_token_bits[4 * 5];
// total_zeros for 4x4 blocks, by TotalCoeff - 1 (Tables 9-7, 9-8).
extern const uint8_t h264_total_zeros_len[15][16];
extern const uint8_t h264_total_zeros_bits[15][16];
// total_zeros for 2x2 chroma DC, by TotalCoeff - 1 (Table 9-9a).
extern const uint8_t h264_chroma_dc_total_zeros_len[3][4];
extern const uint8_t h264_chroma_dc_total_zeros_bits[3][4];
// run_before by min(zerosLeft, 7) - 1 (Table 9-10).
extern const uint8_t h264_run_len[7][16];
extern const uint8_t h264_run_bits[7][16];
// coded_block_pattern me(v) mapping for ChromaArrayType 1/2 (Table 9-4):
// [codeNum] -> cbp, Intra_4x4/8x8 and Inter.
extern const uint8_t h264_cbp_intra[48];
extern const uint8_t h264_cbp_inter[48];
// Deblocking (Tables 8-16, 8-17): alpha', beta' by indexA/B, tC0' by
// indexA and bS - 1.
extern const uint8_t h264_alpha[52];
extern const uint8_t h264_beta[52];
extern const uint8_t h264_tc0[52][3];
// QPc from qPi (Table 8-15), qPi 0..51.
extern const uint8_t h264_chroma_qp[52];
// Frame zig-zag scans: scan index -> raster position (8.5.6).
extern const uint8_t h264_zigzag4x4[16];
extern const uint8_t h264_zigzag8x8[64];
// normAdjust4x4/8x8's v tables (8.5.9).
extern const uint8_t h264_norm_adjust4x4[6][3];
extern const uint8_t h264_norm_adjust8x8[6][6];
// Default scaling lists in zig-zag order (Tables 7-3, 7-4).
extern const uint8_t h264_default4x4_intra[16];
extern const uint8_t h264_default4x4_inter[16];
extern const uint8_t h264_default8x8_intra[64];
extern const uint8_t h264_default8x8_inter[64];

// --- Bitstream ----------------------------------------------------------------

typedef struct H264Bytes {
    uint8_t *items;
    size_t len, cap;
} H264Bytes;

// Strips emulation_prevention_three_byte (00 00 03) from a NAL unit's
// payload (after its header byte), replacing `out`'s contents.
void h264_unescape_rbsp(const uint8_t *data, size_t len, H264Bytes *out);

// MSB-first reader over an RBSP. Reads past the end yield zeros and set
// `overrun`, so a corrupt slice can't read out of bounds.
typedef struct H264BitReader {
    const uint8_t *data;
    size_t len;
    size_t pos;
    bool overrun;
} H264BitReader;

// ue(v) saturates here: no syntax element the decoder uses comes near it,
// so a corrupt value can't wrap when cast to int.
#define H264_MAX_UE (1u << 24)

void h264_br_init(H264BitReader *br, const uint8_t *data, size_t len);
/** @brief more_rbsp_data(): anything before the rbsp_stop_one_bit. */
bool h264_br_more_rbsp_data(const H264BitReader *br);
// Out-of-line forms of the inline readers below (for C++).
uint32_t h264_br_read_u(H264BitReader *br, int n);
uint32_t h264_br_read_u1(H264BitReader *br);
uint32_t h264_br_read_ue(H264BitReader *br);
int32_t h264_br_read_se(H264BitReader *br);
uint32_t h264_br_peek_bits(const H264BitReader *br, int n);
void h264_br_skip_bits(H264BitReader *br, int n);

#ifndef __cplusplus
/** @brief The next `n` (1..32) bits without consuming them. */
static inline uint32_t h264_br_peek(const H264BitReader *br, int n) {
    uint64_t v = 0;
    const size_t byte = br->pos >> 3;
    for (size_t i = 0; i < 5; ++i) v = (v << 8) | (byte + i < br->len ? br->data[byte + i] : 0u);
    v <<= 24 + (br->pos & 7);
    return (uint32_t)(v >> (64 - n));
}
/** @brief Consumes `n` bits. */
static inline void h264_br_skip(H264BitReader *br, int n) {
    br->pos += (size_t)n;
    if (br->pos > br->len * 8) br->overrun = true;
}
/** @brief Reads `n` (0..32) bits. */
static inline uint32_t h264_br_u(H264BitReader *br, int n) {
    if (n == 0) return 0;
    const uint32_t v = h264_br_peek(br, n);
    h264_br_skip(br, n);
    return v;
}
/** @brief Reads one bit. */
static inline uint32_t h264_br_u1(H264BitReader *br) {
    if (br->pos >= br->len * 8) {
        br->overrun = true;
        ++br->pos;
        return 0;
    }
    const uint32_t v = (uint32_t)(br->data[br->pos >> 3] >> (7 - (br->pos & 7))) & 1u;
    ++br->pos;
    return v;
}
/** @brief ue(v), Exp-Golomb, saturated at H264_MAX_UE. */
static inline uint32_t h264_br_ue(H264BitReader *br) {
    int zeros = 0;
    while (h264_br_u1(br) == 0) {
        if (++zeros > 31 || br->overrun) {
            br->overrun = true;
            return 0;
        }
    }
    const uint32_t v = zeros == 0 ? 0 : ((1u << zeros) - 1u + h264_br_u(br, zeros));
    return v > H264_MAX_UE ? H264_MAX_UE : v;
}
/** @brief se(v). */
static inline int32_t h264_br_se(H264BitReader *br) {
    const uint32_t k = h264_br_ue(br);
    return (k & 1u) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}
#endif

// A variable-length code decoded by one table lookup on the next
// `max_len` bits. Entries: value | (length << 8); 0 = invalid code.
typedef struct H264Vlc {
    int max_len;
    uint16_t *table;
} H264Vlc;

/** @brief Builds from parallel length/code arrays; entry i decodes to value i. Returns false if two codes collide. */
bool h264_vlc_build(H264Vlc *vlc, const uint8_t *lens, const uint8_t *bits, int count);

#ifndef __cplusplus
/** @brief Decodes one symbol; -1 on an invalid code. */
static inline int h264_vlc_read(const H264Vlc *vlc, H264BitReader *br) {
    const uint16_t e = vlc->table[h264_br_peek(br, vlc->max_len)];
    if (e == 0) {
        h264_br_skip(br, 1);
        return -1;
    }
    h264_br_skip(br, e >> 8);
    return e & 0xff;
}
#endif

// --- Parameter sets (7.3.2.1, 7.3.2.2) ----------------------------------------------

typedef struct H264ScalingLists {
    uint8_t m4[6][16];  // raster order; Y/Cb/Cr intra, Y/Cb/Cr inter
    uint8_t m8[2][64];  // raster order; Y intra, Y inter
} H264ScalingLists;

typedef struct H264Sps {
    bool valid;
    int profile_idc;
    int constraint_flags;
    int level_idc;
    int chroma_format_idc;
    int bit_depth_luma, bit_depth_chroma;
    bool transform_bypass;
    bool scaling_present;
    H264ScalingLists scaling;
    int log2_max_frame_num;
    int poc_type;
    int log2_max_poc_lsb;
    bool delta_pic_order_always_zero;
    int offset_for_non_ref_pic;
    int offset_for_top_to_bottom_field;
    int offset_for_ref_frame[255];
    int num_offset_for_ref_frame;
    int max_num_ref_frames;
    bool gaps_allowed;
    int width_mbs, height_mbs;
    bool frame_mbs_only;
    bool direct_8x8_inference;
    int crop_left, crop_right, crop_top, crop_bottom;  // in luma samples
    int matrix;
    bool full_range;
    int max_num_reorder;  // -1: not signalled
    int max_dec_frame_buffering;
} H264Sps;

typedef struct H264Pps {
    bool valid;
    int sps_id;
    bool cabac;
    bool bottom_field_pic_order_present;
    int num_ref_idx_default[2];
    bool weighted_pred;
    int weighted_bipred_idc;
    int pic_init_qp;
    int chroma_qp_offset[2];
    bool deblocking_control_present;
    bool constrained_intra_pred;
    bool redundant_pic_cnt_present;
    bool transform_8x8_mode;
    bool scaling_present;
    H264ScalingLists scaling;  // effective lists (after the SPS/default fall-backs)
} H264Pps;

// --- Slices ------------------------------------------------------------------------

enum { H264_SLICE_P = 0, H264_SLICE_B = 1, H264_SLICE_I = 2 };

typedef struct H264RefPicModification {
    int idc;
    uint32_t value;
} H264RefPicModification;

typedef struct H264Mmco {
    int op;
    uint32_t a, b;
} H264Mmco;

#define H264_MAX_LIST_OPS 100  // the slice header's loops stop there

typedef struct H264SliceHeader {
    int nal_ref_idc;
    bool idr;
    int first_mb;
    int type;
    int pps_id;
    int frame_num;
    int idr_pic_id;
    int poc_lsb;
    int delta_poc_bottom;
    int delta_poc[2];
    bool direct_spatial;
    int num_ref_idx[2];
    H264RefPicModification mods[2][H264_MAX_LIST_OPS];
    int num_mods[2];
    // pred_weight_table: [list][ref] luma weight/offset, chroma [cb/cr] weight/offset.
    int luma_log2_denom, chroma_log2_denom;
    bool has_weights;
    int16_t luma_weight[2][32], luma_offset[2][32];
    int16_t chroma_weight[2][32][2], chroma_offset[2][32][2];
    bool no_output_of_prior_pics;
    bool long_term_reference;
    bool adaptive_marking;
    H264Mmco mmcos[H264_MAX_LIST_OPS];
    int num_mmcos;
    int cabac_init_idc;
    int qp;
    int disable_deblocking;
    int alpha_offset, beta_offset;  // already doubled (FilterOffsetA/B)
} H264SliceHeader;

// --- Pictures ----------------------------------------------------------------------

// Per-macroblock state kept with a picture: what neighbours (CAVLC nC,
// CABAC contexts, prediction), the deblocking filter and temporal direct
// prediction of later pictures need. h264_mb_info_reset gives the defaults.
typedef struct H264MbInfo {
    int slice_num;  // -1: not decoded
    bool intra;
    bool i16;
    bool i4;  // Intra_4x4 or Intra_8x8 (has per-block pred modes)
    bool pcm;
    bool skip;
    bool t8;        // transform_size_8x8_flag
    bool direct16;  // B_Skip / B_Direct_16x16 (CABAC context)
    int8_t qp;      // QPy
    int8_t qpc[2];
    uint8_t cbp;
    uint8_t chroma_pred;
    uint8_t nz[16];      // luma total_coeff (CAVLC) / coded (CABAC), raster 4x4
    uint8_t nzc[2][4];   // chroma AC, raster 2x2
    uint8_t cbf_dc;      // CABAC coded_block_flag of the DC blocks: bit0 luma DC, bit1 Cb, bit2 Cr
    uint16_t coded;      // luma 4x4 blocks with nonzero coefficients (deblocking)
    int8_t ipred[16];    // Intra4x4/8x8 pred modes, raster 4x4 (-1: none)
    int8_t ref[2][4];
    int ref_uid[2][4];  // the reference pictures themselves
    int ref_poc[2][4];
    bool ref_long[2][4];
    int16_t mv[2][16][2];
    uint8_t mvd[2][16][2];  // |mvd| clipped to 255 (CABAC contexts)
    bool sub_direct[4];
    // Deblocking parameters of its slice.
    int8_t dbf_idc, alpha_off, beta_off;
} H264MbInfo;

/** @brief `*m` = the defaults (not decoded, no references). */
void h264_mb_info_reset(H264MbInfo *m);

typedef struct H264Frame {
    int uid;
    int width, height;  // in samples, whole macroblocks
    uint8_t *y, *u, *v;
    H264MbInfo *mbs;
    size_t num_mbs;
    int frame_num;
    int frame_num_wrap;
    int poc;
    int long_term_frame_idx;
    bool short_ref;
    bool long_ref;
    bool needs_output;
    bool non_existing;
    bool mmco5;
    int64_t tag;
    int matrix;
    bool full_range;
    int crop[4];  // left, right, top, bottom
    // Ownership (what shared_ptr counted): how many of the decoder's lists
    // (the DPB, the output queue, the current picture) hold it. A pooled
    // frame with no holders is free for reuse; an orphan (no longer in the
    // pool after a size change) is freed when its last holder lets go.
    int holders;
    bool orphan;
} H264Frame;

// --- CABAC engine (h264_cabac.c) -------------------------------------------------------

typedef struct H264Cabac {
    const uint8_t *data;
    size_t len, pos;
    int cur_byte, bits_left;
    uint32_t range, offset;
    uint8_t state[1024];  // pStateIdx
    uint8_t mps[1024];    // valMPS
} H264Cabac;

/**
 * @brief Initialises the engine on slice data starting at `data` (byte aligned, after cabac_alignment_one_bit) and
 * the context variables for a slice of `slice_type` (0 P, 1 B, 2 I), `cabac_init_idc` and SliceQPY `qp`.
 */
void h264_cabac_start(H264Cabac *c, const uint8_t *data, size_t len, int slice_type, int cabac_init_idc, int qp);
/** @brief Re-initialises only the arithmetic decoding engine (after I_PCM samples), keeping the contexts. */
void h264_cabac_restart(H264Cabac *c, const uint8_t *data, size_t len);
/** @brief Bits consumed from `data` so far. */
size_t h264_cabac_bit_position(const H264Cabac *c);
/** @brief DecodeDecision (9.3.3.2.1) with context index `ctx`. */
int h264_cabac_decision(H264Cabac *c, int ctx);
/** @brief DecodeBypass (9.3.3.2.3). */
int h264_cabac_bypass(H264Cabac *c);
/** @brief DecodeTerminate (9.3.3.2.2). */
int h264_cabac_terminate(H264Cabac *c);
/** @brief Whether the engine has read past the end of the slice data. */
bool h264_cabac_overrun(const H264Cabac *c);

// --- Macroblocks ---------------------------------------------------------------------

enum { H264_PART_16X16, H264_PART_16X8, H264_PART_8X16, H264_PART_8X8 };
enum { H264_SUB_8X8, H264_SUB_8X4, H264_SUB_4X8, H264_SUB_4X4 };

enum {
    H264_MB_I4,
    H264_MB_I8,
    H264_MB_I16,
    H264_MB_PCM,
    H264_MB_INTER,
    H264_MB_P_SKIP,
    H264_MB_B_SKIP,
    H264_MB_B_DIRECT16
};

// One macroblock's syntax, as either entropy decoder leaves it for the
// reconstruction.
typedef struct H264MbData {
    int kind;  // H264_MB_*
    bool inter;
    bool t8;
    int i16_mode;
    int chroma_mode;
    uint8_t cbp;  // bits 0..3 luma 8x8, bits 4..5 chroma (0, 1 = DC, 2 = DC + AC)
    int qp_delta;
    // Intra_4x4 / 8x8 prediction mode syntax, by luma4x4BlkIdx / luma8x8BlkIdx.
    bool prev_pred_flag[16];
    int8_t rem_pred_mode[16];
    // Inter partitions.
    int part;
    uint8_t part_pred[2];
    bool ref0_only;  // P_8x8ref0
    int sub_shape[4];
    uint8_t sub_pred[4];
    bool sub_direct[4];
    int ref[2][4];          // by partition (16x16/16x8/8x16) or 8x8 block
    int16_t mvd[2][16][2];  // by partition, or 8x8 block * 4 + sub-partition
    // Residual: transform coefficient levels at raster positions, not yet
    // scaled. Only blocks flagged in coded4 / coded8 / coded_chroma (and
    // the DC flags) hold meaningful data.
    int16_t coef[16][16];  // luma 4x4 blocks, raster block index
    int16_t coef8[4][64];  // luma 8x8 blocks
    int16_t dc_luma[16];   // Intra_16x16 DC, raster over the 4x4 blocks
    int16_t dc_chroma[2][4];
    int16_t ac_chroma[2][4][16];
    uint16_t coded4;
    uint8_t coded8;
    uint8_t coded_chroma[2];
    bool has_dc_luma;
    bool has_dc_chroma[2];
    uint8_t pcm[384];
} H264MbData;

/** @brief Clears the syntax for the next macroblock (not the coefficient arrays, which are cleared per coded block). */
void h264_mb_data_reset(H264MbData *d);
void h264_set_intra_mb_type(int t, H264MbData *d);
bool h264_set_inter_mb_type(int slice_type, int t, H264MbData *d);
bool h264_set_sub_mb_type(int slice_type, int i, int t, H264MbData *d);
bool h264_cavlc_tables_ok(void);

// Everything one slice's macroblocks need to know about their slice.
typedef struct H264SliceContext {
    const H264Sps *sps;
    const H264Pps *pps;
    const H264SliceHeader *sh;
    H264Frame *cur;
    int slice_num;
    // RefPicList0/1, num_refs entries each (never null).
    H264Frame *refs[2][33];
    int num_refs[2];
} H264SliceContext;

// Decodes the macroblocks of a slice into its picture. Kept across slices
// (its MbData and CABAC engine are reused).
typedef struct H264MbDecoder {
    const H264SliceContext *ctx_;
    H264Frame *frame_;
    H264MbInfo *mbs_;
    H264MbInfo *cur_;
    int width_mbs_, height_mbs_;
    int mbx_, mby_;
    int slice_num_;
    int prev_qp_;
    uint16_t decoded4_;  // this macroblock's 4x4 blocks whose motion is set (8.4.1.3 availability)
    bool spatial_cache_valid_;
    bool spatial_zero_;
    int spatial_ref_[2];
    int spatial_mv_[2][2];
    int implicit_w_[32][32];
    // Dequantisation tables for the slice's QP-independent part: LevelScale
    // (8.5.9) by list and qP % 6.
    int level4_[6][6][16];
    int level8_[2][6][64];
    H264Cabac cabac_;
    const uint8_t *cabac_data_;  // the engine's current input (moves past I_PCM samples)
    size_t cabac_len_;
    H264MbData data_;
} H264MbDecoder;

/** @brief A zeroed decoder with its macroblock syntax at the defaults. */
H264MbDecoder *h264_mb_decoder_new(void);
void h264_mb_decoder_free(H264MbDecoder *self);
/** @brief Decodes one slice's macroblocks into ctx->cur; false with `*error` set on damaged slice data. */
bool h264_slice_decode(H264MbDecoder *self, const H264SliceContext *ctx, H264BitReader *br, Str *error);
// The pieces h264_slice.c (CAVLC), h264_cabac_mb.c (CABAC) and h264_mb.c share.
bool h264_mb_decode_slice(H264MbDecoder *self, const H264SliceContext *ctx, H264BitReader *br, Str *error);
bool h264_mb_decode_slice_cabac(H264MbDecoder *self, H264BitReader *br, int addr, Str *error);
bool h264_mb_parse_cavlc(H264MbDecoder *self, H264BitReader *br, H264MbData *d);
void h264_mb_start(H264MbDecoder *self, int addr);
void h264_mb_set_qp(H264MbDecoder *self, H264MbData *d);
bool h264_mb_allows_8x8_transform(const H264MbDecoder *self, const H264MbData *d);
void h264_mb_reconstruct(H264MbDecoder *self, H264MbData *d);

#ifndef __cplusplus
// Neighbouring macroblock at (dx, dy) macroblocks away, when it is
// available (inside the picture and the current slice).
static inline const H264MbInfo *h264_mb_neighbor(const H264MbDecoder *self, int dx, int dy) {
    const int x = self->mbx_ + dx, y = self->mby_ + dy;
    if (x < 0 || y < 0 || x >= self->width_mbs_) return NULL;
    const H264MbInfo *m = &self->mbs_[y * self->width_mbs_ + x];
    return m->slice_num == self->slice_num_ ? m : NULL;
}
// ... and available for intra prediction (constrained_intra_pred).
static inline const H264MbInfo *h264_mb_intra_neighbor(const H264MbDecoder *self, int dx, int dy) {
    const H264MbInfo *m = h264_mb_neighbor(self, dx, dy);
    return m && (m->intra || !self->ctx_->pps->constrained_intra_pred) ? m : NULL;
}
static inline int h264_sub_part_count(int shape) { return shape == H264_SUB_8X8 ? 1 : (shape == H264_SUB_4X4 ? 4 : 2); }
#endif

// Deblocking filter over a decoded picture (h264_deblock.c).
void h264_deblock_picture(H264Frame *f, const H264Pps *pps);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// What h264_decoder_test.cpp reaches into.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace h264::detail {
inline bool CavlcTablesOk() { return h264_cavlc_tables_ok(); }
inline constexpr const auto &kZigzag4x4 = h264_zigzag4x4;
inline constexpr const auto &kZigzag8x8 = h264_zigzag8x8;
inline constexpr const auto &kChromaQp = h264_chroma_qp;
inline constexpr const auto &kAlpha = h264_alpha;
inline constexpr const auto &kBeta = h264_beta;
inline constexpr const auto &kTc0 = h264_tc0;
inline constexpr const auto &kCbpIntra = h264_cbp_intra;
inline constexpr const auto &kCbpInter = h264_cbp_inter;

inline void UnescapeRbsp(const uint8_t *data, size_t len, std::vector<uint8_t> *out) {
    H264Bytes b = {nullptr, 0, 0};
    h264_unescape_rbsp(data, len, &b);
    out->assign(b.items, b.items + b.len);
    std::free(b.items);
}

class BitReader {
public:
    BitReader() { h264_br_init(&br_, nullptr, 0); }
    BitReader(const uint8_t *data, size_t len) { h264_br_init(&br_, data, len); }
    uint32_t U(int n) { return h264_br_read_u(&br_, n); }
    uint32_t U1() { return h264_br_read_u1(&br_); }
    uint32_t Peek(int n) const { return h264_br_peek_bits(&br_, n); }
    void Skip(int n) { h264_br_skip_bits(&br_, n); }
    uint32_t Ue() { return h264_br_read_ue(&br_); }
    int32_t Se() { return h264_br_read_se(&br_); }
    bool MoreRbspData() const { return h264_br_more_rbsp_data(&br_); }
    size_t BitPos() const { return br_.pos; }
    bool overrun() const { return br_.overrun; }

private:
    H264BitReader br_;
};
}  // namespace h264::detail
#endif

#endif  // MEP_H264_INTERNAL_H
