// The H.264 decoder's top level (h264_decoder.h): NAL units, parameter
// sets, slice headers, picture order counts, reference picture management
// and output order, plus the RGBA conversion. Macroblocks -- their parsing,
// prediction, residual and the deblocking filter -- are h264_slice.c's,
// h264_cabac_mb.c's, h264_mb.c's and h264_deblock.c's; the CABAC engine is
// h264_cabac.c's.

#include "h264_decoder.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "h264_internal.h"

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// The defaults the C++ structs carried as member initializers.
static void h264_sps_defaults(H264Sps *s) {
    memset(s, 0, sizeof *s);
    s->chroma_format_idc = 1;
    s->bit_depth_luma = s->bit_depth_chroma = 8;
    s->log2_max_frame_num = 4;
    s->log2_max_poc_lsb = 4;
    s->frame_mbs_only = true;
    s->matrix = 2;
    s->max_num_reorder = -1;
    s->max_dec_frame_buffering = -1;
}

static void pps_defaults(H264Pps *p) {
    memset(p, 0, sizeof *p);
    p->num_ref_idx_default[0] = p->num_ref_idx_default[1] = 1;
    p->pic_init_qp = 26;
}

static void slice_header_defaults(H264SliceHeader *sh) {
    memset(sh, 0, sizeof *sh);
    sh->type = H264_SLICE_I;
    sh->qp = 26;
}

// --- Parameter sets ------------------------------------------------------------------

#define kMaxSps 32
#define kMaxPps 256

// scaling_list() (7.3.2.1.1.1) into raster order. `use_default` reports
// useDefaultScalingMatrixFlag.
static void read_scaling_list(H264BitReader *br, uint8_t *raster, int size, bool *use_default) {
    const uint8_t *zz = size == 16 ? h264_zigzag4x4 : h264_zigzag8x8;
    int last = 8, next = 8;
    *use_default = false;
    for (int j = 0; j < size; ++j) {
        if (next != 0) {
            const int delta = h264_br_se(br);
            next = (last + delta + 256) % 256;
            if (j == 0 && next == 0) {
                *use_default = true;
                return;
            }
        }
        const int v = next == 0 ? last : next;
        raster[zz[j]] = (uint8_t)(v);
        last = v;
    }
}

static void default_list(uint8_t *raster, int size, bool intra) {
    const uint8_t *zz = size == 16 ? h264_zigzag4x4 : h264_zigzag8x8;
    const uint8_t *def = size == 16 ? (intra ? h264_default4x4_intra : h264_default4x4_inter) : (intra ? h264_default8x8_intra : h264_default8x8_inter);
    for (int j = 0; j < size; ++j) raster[zz[j]] = def[j];
}

// The scaling lists of an SPS or PPS with scaling_matrix_present set, with
// fall-back rule A (SPS: `base` null) or B (PPS: `base` the SPS's lists).
static void read_scaling_lists(H264BitReader *br, int count, const H264ScalingLists *base, H264ScalingLists *out) {
    for (int i = 0; i < count; ++i) {
        const bool present = h264_br_u1(br) != 0;
        const bool is4 = i < 6;
        uint8_t *dst = is4 ? out->m4[i] : out->m8[i - 6];
        const int size = is4 ? 16 : 64;
        const bool intra = is4 ? i < 3 : i == 6;
        bool use_default = false;
        if (present) {
            read_scaling_list(br, dst, size, &use_default);
            if (use_default) default_list(dst, size, intra);
            continue;
        }
        // Fall-back: the first list of a kind comes from the default
        // (rule A) or the SPS (rule B); the others repeat the one before.
        if (i == 0 || i == 3 || i >= 6) {
            if (base) {
                memcpy(dst, is4 ? base->m4[i] : base->m8[i - 6], (size_t)(size));
            } else {
                default_list(dst, size, intra);
            }
        } else {
            memcpy(dst, out->m4[i - 1], 16);
        }
    }
}

static void flat_lists(H264ScalingLists *s) {
    memset(s->m4, 16, sizeof(s->m4));
    memset(s->m8, 16, sizeof(s->m8));
}

static void skip_hrd(H264BitReader *br) {
    const uint32_t cpb_cnt = h264_br_ue(br) + 1;
    h264_br_u(br, 4);
    h264_br_u(br, 4);
    for (uint32_t i = 0; i < cpb_cnt && i < 32; ++i) {
        h264_br_ue(br);
        h264_br_ue(br);
        h264_br_u1(br);
    }
    h264_br_u(br, 5);
    h264_br_u(br, 5);
    h264_br_u(br, 5);
    h264_br_u(br, 5);
}

static void parse_vui(H264BitReader *br, H264Sps *sps) {
    if (h264_br_u1(br)) {  // aspect_ratio_info_present_flag
        if (h264_br_u(br, 8) == 255) {
            h264_br_u(br, 16);
            h264_br_u(br, 16);
        }
    }
    if (h264_br_u1(br)) h264_br_u1(br);  // overscan
    if (h264_br_u1(br)) {         // video_signal_type_present_flag
        h264_br_u(br, 3);
        sps->full_range = h264_br_u1(br) != 0;
        if (h264_br_u1(br)) {
            h264_br_u(br, 8);
            h264_br_u(br, 8);
            sps->matrix = (int)(h264_br_u(br, 8));
        }
    }
    if (h264_br_u1(br)) {  // chroma_loc_info_present_flag
        h264_br_ue(br);
        h264_br_ue(br);
    }
    if (h264_br_u1(br)) {  // timing_info_present_flag
        h264_br_u(br, 32);
        h264_br_u(br, 32);
        h264_br_u1(br);
    }
    const bool nal_hrd = h264_br_u1(br) != 0;
    if (nal_hrd) skip_hrd(br);
    const bool vcl_hrd = h264_br_u1(br) != 0;
    if (vcl_hrd) skip_hrd(br);
    if (nal_hrd || vcl_hrd) h264_br_u1(br);  // low_delay_hrd_flag
    h264_br_u1(br);                          // pic_struct_present_flag
    if (h264_br_u1(br)) {                    // bitstream_restriction_flag
        h264_br_u1(br);
        h264_br_ue(br);
        h264_br_ue(br);
        h264_br_ue(br);
        h264_br_ue(br);
        sps->max_num_reorder = (int)(h264_br_ue(br));
        sps->max_dec_frame_buffering = (int)(h264_br_ue(br));
        if (br->overrun) sps->max_num_reorder = sps->max_dec_frame_buffering = -1;
    }
}

static bool parse_sps(H264BitReader *br, H264Sps *sps, int *id, Str *error) {
    h264_sps_defaults(sps);
    sps->profile_idc = (int)(h264_br_u(br, 8));
    sps->constraint_flags = (int)(h264_br_u(br, 8));
    sps->level_idc = (int)(h264_br_u(br, 8));
    *id = (int)(h264_br_ue(br));
    if (*id >= kMaxSps) {
        str_set(error, SV_LIT("bad seq_parameter_set_id"));
        return false;
    }
    flat_lists(&sps->scaling);
    const int p = sps->profile_idc;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 || p == 128 || p == 138 ||
        p == 139 || p == 134 || p == 135) {
        sps->chroma_format_idc = (int)(h264_br_ue(br));
        if (sps->chroma_format_idc == 3) h264_br_u1(br);  // separate_colour_plane_flag
        sps->bit_depth_luma = (int)(h264_br_ue(br)) + 8;
        sps->bit_depth_chroma = (int)(h264_br_ue(br)) + 8;
        sps->transform_bypass = h264_br_u1(br) != 0;
        sps->scaling_present = h264_br_u1(br) != 0;
        if (sps->scaling_present) read_scaling_lists(br, sps->chroma_format_idc == 3 ? 12 : 8, NULL, &sps->scaling);
    }
    sps->log2_max_frame_num = (int)(h264_br_ue(br)) + 4;
    sps->poc_type = (int)(h264_br_ue(br));
    if (sps->poc_type == 0) {
        sps->log2_max_poc_lsb = (int)(h264_br_ue(br)) + 4;
    } else if (sps->poc_type == 1) {
        sps->delta_pic_order_always_zero = h264_br_u1(br) != 0;
        sps->offset_for_non_ref_pic = h264_br_se(br);
        sps->offset_for_top_to_bottom_field = h264_br_se(br);
        const uint32_t n = h264_br_ue(br);
        if (n > 255) {
            str_set(error, SV_LIT("bad num_ref_frames_in_pic_order_cnt_cycle"));
            return false;
        }
        for (uint32_t i = 0; i < n; ++i) sps->offset_for_ref_frame[sps->num_offset_for_ref_frame++] = h264_br_se(br);
    }
    sps->max_num_ref_frames = (int)(h264_br_ue(br));
    sps->gaps_allowed = h264_br_u1(br) != 0;
    sps->width_mbs = (int)(h264_br_ue(br)) + 1;
    sps->height_mbs = (int)(h264_br_ue(br)) + 1;
    sps->frame_mbs_only = h264_br_u1(br) != 0;
    if (!sps->frame_mbs_only) h264_br_u1(br);  // mb_adaptive_frame_field_flag
    sps->direct_8x8_inference = h264_br_u1(br) != 0;
    if (h264_br_u1(br)) {  // frame_cropping_flag (4:2:0: units of 2 samples)
        sps->crop_left = (int)(h264_br_ue(br)) * 2;
        sps->crop_right = (int)(h264_br_ue(br)) * 2;
        sps->crop_top = (int)(h264_br_ue(br)) * 2;
        sps->crop_bottom = (int)(h264_br_ue(br)) * 2;
    }
    if (h264_br_u1(br)) parse_vui(br, sps);
    if (br->overrun) {
        str_set(error, SV_LIT("truncated sequence parameter set"));
        return false;
    }
    if (!sps->frame_mbs_only) {
        str_set(error, SV_LIT("interlaced video (field coding) is not supported"));
        return false;
    }
    if (sps->chroma_format_idc != 1) {
        str_set(error, SV_LIT("only 4:2:0 video is supported"));
        return false;
    }
    if (sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8) {
        str_set(error, SV_LIT("only 8-bit video is supported"));
        return false;
    }
    if (sps->width_mbs > 512 || sps->height_mbs > 512 || sps->width_mbs * sps->height_mbs > 139264 || sps->max_num_ref_frames > 16 ||
        sps->log2_max_frame_num > 16 || sps->log2_max_poc_lsb > 16 || sps->poc_type > 2) {
        str_set(error, SV_LIT("unsupported sequence parameter set values"));
        return false;
    }
    const int w = sps->width_mbs * 16, h = sps->height_mbs * 16;
    if (sps->crop_left + sps->crop_right >= w || sps->crop_top + sps->crop_bottom >= h)
        sps->crop_left = sps->crop_right = sps->crop_top = sps->crop_bottom = 0;
    sps->valid = true;
    return true;
}

// The parts of a PPS that need its SPS to be read (the scaling lists and
// their fall-backs) are kept raw here and resolved when a slice activates it.
typedef struct PpsRaw {
    H264Pps pps;
    H264Bytes rbsp;   // for re-reading the tail against the SPS
    size_t tail_bit;  // bit position of transform_8x8_mode_flag, when present
    bool has_tail;
} PpsRaw;

static bool parse_pps_head(H264BitReader *br, PpsRaw *raw, int *id, Str *error) {
    H264Pps *pps = &raw->pps;
    pps_defaults(pps);
    *id = (int)(h264_br_ue(br));
    pps->sps_id = (int)(h264_br_ue(br));
    if (*id >= kMaxPps || pps->sps_id >= kMaxSps) {
        str_set(error, SV_LIT("bad picture parameter set id"));
        return false;
    }
    pps->cabac = h264_br_u1(br) != 0;
    pps->bottom_field_pic_order_present = h264_br_u1(br) != 0;
    if (h264_br_ue(br) != 0) {
        str_set(error, SV_LIT("flexible macroblock ordering (slice groups) is not supported"));
        return false;
    }
    pps->num_ref_idx_default[0] = (int)(h264_br_ue(br)) + 1;
    pps->num_ref_idx_default[1] = (int)(h264_br_ue(br)) + 1;
    pps->weighted_pred = h264_br_u1(br) != 0;
    pps->weighted_bipred_idc = (int)(h264_br_u(br, 2));
    pps->pic_init_qp = 26 + h264_br_se(br);
    h264_br_se(br);  // pic_init_qs_minus26
    pps->chroma_qp_offset[0] = h264_br_se(br);
    pps->deblocking_control_present = h264_br_u1(br) != 0;
    pps->constrained_intra_pred = h264_br_u1(br) != 0;
    pps->redundant_pic_cnt_present = h264_br_u1(br) != 0;
    pps->chroma_qp_offset[1] = pps->chroma_qp_offset[0];
    raw->has_tail = h264_br_more_rbsp_data(br);
    raw->tail_bit = br->pos;
    if (br->overrun || pps->num_ref_idx_default[0] > 32 || pps->num_ref_idx_default[1] > 32 || pps->pic_init_qp < 0 ||
        pps->pic_init_qp > 51 || abs(pps->chroma_qp_offset[0]) > 12) {
        str_set(error, SV_LIT("bad picture parameter set"));
        return false;
    }
    pps->valid = true;
    return true;
}

// Resolves a PPS against its SPS: the High-profile tail and the effective
// scaling lists.
static H264Pps resolve_pps(const PpsRaw *raw, const H264Sps *sps) {
    H264Pps pps = raw->pps;
    pps.scaling = sps->scaling;  // no pic lists: the sequence's (Flat when it has none)
    if (raw->has_tail) {
        H264BitReader brs;
        H264BitReader *br = &brs;
        h264_br_init(br, raw->rbsp.items, raw->rbsp.len);
        br->pos = raw->tail_bit;
        pps.transform_8x8_mode = h264_br_u1(br) != 0;
        pps.scaling_present = h264_br_u1(br) != 0;
        if (pps.scaling_present) {
            // Rule B falls back to the SPS's lists when the SPS has them,
            // else rule A (the defaults).
            H264ScalingLists lists;
            memset(&lists, 0, sizeof lists);
            flat_lists(&lists);
            read_scaling_lists(br, 6 + (pps.transform_8x8_mode ? 2 : 0), sps->scaling_present ? &sps->scaling : NULL, &lists);
            if (!pps.transform_8x8_mode) memcpy(lists.m8, sps->scaling.m8, sizeof(lists.m8));
            pps.scaling = lists;
        }
        pps.chroma_qp_offset[1] = h264_br_se(br);
        if (br->overrun) pps.chroma_qp_offset[1] = pps.chroma_qp_offset[0];
    }
    return pps;
}

// --- The decoder state ---------------------------------------------------------------

typedef ARRAY(H264Frame *) FrameList;

struct H264Decoder {
    H264Sps sps[kMaxSps];
    PpsRaw pps[kMaxPps];
    int nal_length_size;

    // The active sequence and the pictures it decodes into.
    int active_sps;
    H264Sps cur_sps;
    FrameList dpb;    // reference frames and frames waiting for output
    FrameList pool;   // the frames of the active size (spare when they have no holders)
    FrameList ready;  // output order, waiting for get_picture
    int next_uid;
    int dpb_capacity;   // frames (references and pictures awaiting output) the DPB holds
    int reorder_depth;  // pictures that may wait for output ahead of a later-decoded one

    // Picture order count / frame_num state carried between pictures.
    int prev_poc_msb, prev_poc_lsb;
    int prev_frame_num_offset;
    int prev_frame_num;
    int prev_ref_frame_num;
    int cur_poc_top, cur_poc_bottom;
    int max_long_term_frame_idx;  // -1: "no long-term frame indices"
    bool waiting_for_keyframe;
    // Decoding resumed at a non-IDR I picture (after a reset): pictures that
    // would be shown before it predict from the GOP that was skipped, so
    // they are decoded but not output, until the next IDR picture.
    bool recovering;
    int recovery_poc;

    // The picture being decoded.
    H264Frame *cur;
    H264SliceHeader first_header;
    int slices_in_picture;
    bool picture_error;
    H264Bytes rbsp;
    H264MbDecoder *mb;
};

static int max_frame_num_of(const H264Decoder *st) { return 1 << st->cur_sps.log2_max_frame_num; }

// --- Frames and their holders --------------------------------------------------------

static void frame_destroy(H264Frame *f) {
    free(f->y);
    free(f->u);
    free(f->v);
    free(f->mbs);
    free(f);
}

static void frame_hold(H264Frame *f) { ++f->holders; }

static void frame_release(H264Frame *f) {
    if (--f->holders == 0 && f->orphan) frame_destroy(f);
}

static void list_push(FrameList *l, H264Frame *f) {
    frame_hold(f);
    array_push(l, f);
}

static void list_clear(FrameList *l) {
    for (size_t i = 0; i < l->len; ++i) frame_release(l->items[i]);
    l->len = 0;
}

static void set_cur(H264Decoder *st, H264Frame *f) {
    if (f) frame_hold(f);
    if (st->cur) frame_release(st->cur);
    st->cur = f;
}

// MaxDpbFrames from the level (Table A-1's MaxDpbMbs) for the frame size.
static int max_dpb_frames(const H264Sps *sps) {
    int max_dpb_mbs = 0;
    switch (sps->level_idc) {
        case 9: case 10: max_dpb_mbs = 396; break;
        case 11: max_dpb_mbs = (sps->constraint_flags & 0x10) && sps->profile_idc != 100 ? 396 : 900; break;
        case 12: case 13: case 20: max_dpb_mbs = 2376; break;
        case 21: max_dpb_mbs = 4752; break;
        case 22: case 30: max_dpb_mbs = 8100; break;
        case 31: max_dpb_mbs = 18000; break;
        case 32: max_dpb_mbs = 20480; break;
        case 40: case 41: max_dpb_mbs = 32768; break;
        case 42: max_dpb_mbs = 34816; break;
        case 50: max_dpb_mbs = 110400; break;
        case 51: case 52: max_dpb_mbs = 184320; break;
        default: max_dpb_mbs = 696320; break;
    }
    const int frames = max_dpb_mbs / (sps->width_mbs * sps->height_mbs);
    return clamp_int(frames, 1, 16);
}

static void output(H264Decoder *st, bool flush_all);

static bool activate_sps(H264Decoder *st, int id, Str *error) {
    const H264Sps *s = &st->sps[id];
    if (!s->valid) {
        str_set(error, SV_LIT("slice refers to a missing sequence parameter set"));
        return false;
    }
    const bool resize = st->active_sps < 0 || s->width_mbs != st->cur_sps.width_mbs || s->height_mbs != st->cur_sps.height_mbs;
    st->active_sps = id;
    st->cur_sps = *s;
    if (resize) {
        output(st, true);
        list_clear(&st->dpb);
        // Frames still waiting in `ready` outlive the pool (they are freed
        // when get_picture or a reset lets go of them).
        for (size_t i = 0; i < st->pool.len; ++i) {
            H264Frame *f = st->pool.items[i];
            if (f->holders == 0) frame_destroy(f);
            else f->orphan = true;
        }
        st->pool.len = 0;
    }
    // C.4.5.3's bumping: a picture is output when the DPB has no room for
    // the next one, or -- when the VUI bounds the reordering -- as soon as
    // more pictures wait than any later one can precede. (Even a Baseline
    // stream may order its pictures non-monotonically.)
    st->dpb_capacity = clamp_int(s->max_dec_frame_buffering >= 0 ? imax(s->max_dec_frame_buffering, s->max_num_ref_frames)
                                                                 : max_dpb_frames(s),
                                 1, 16);
    st->reorder_depth = clamp_int(s->max_num_reorder >= 0 ? s->max_num_reorder : st->dpb_capacity, 0, 16);
    return true;
}

static H264Frame *new_frame(H264Decoder *st) {
    H264Frame *f = NULL;
    // A pool frame nobody holds any more (not in the DPB, not waiting in
    // `ready`, not the current picture) is reused as it is; its planes are
    // overwritten.
    for (size_t i = 0; i < st->pool.len; ++i) {
        if (st->pool.items[i]->holders == 0) {
            f = st->pool.items[i];
            break;
        }
    }
    if (!f) {
        f = (H264Frame *)xcalloc(1, sizeof *f);
        f->matrix = 2;
        f->width = st->cur_sps.width_mbs * 16;
        f->height = st->cur_sps.height_mbs * 16;
        const size_t luma = (size_t)f->width * (size_t)f->height;
        f->y = (uint8_t *)xcalloc(luma ? luma : 1, 1);
        f->u = (uint8_t *)xmalloc(luma / 4 ? luma / 4 : 1);
        f->v = (uint8_t *)xmalloc(luma / 4 ? luma / 4 : 1);
        memset(f->u, 128, luma / 4);
        memset(f->v, 128, luma / 4);
        f->num_mbs = (size_t)(st->cur_sps.width_mbs * st->cur_sps.height_mbs);
        f->mbs = (H264MbInfo *)xmalloc(xmul(f->num_mbs ? f->num_mbs : 1, sizeof *f->mbs));
        for (size_t i = 0; i < f->num_mbs; ++i) h264_mb_info_reset(&f->mbs[i]);
        array_push(&st->pool, f);
    }
    f->uid = st->next_uid++;
    f->short_ref = f->long_ref = f->needs_output = f->non_existing = f->mmco5 = false;
    f->long_term_frame_idx = 0;
    f->poc = 0;
    f->matrix = st->cur_sps.matrix;
    f->full_range = st->cur_sps.full_range;
    f->crop[0] = st->cur_sps.crop_left;
    f->crop[1] = st->cur_sps.crop_right;
    f->crop[2] = st->cur_sps.crop_top;
    f->crop[3] = st->cur_sps.crop_bottom;
    for (size_t i = 0; i < f->num_mbs; ++i) f->mbs[i].slice_num = -1;
    return f;
}

static bool parse_slice_header(H264Decoder *st, H264BitReader *br, int nal_type, int nal_ref_idc, H264SliceHeader *sh, Str *error) {
    sh->nal_ref_idc = nal_ref_idc;
    sh->idr = nal_type == 5;
    sh->first_mb = (int)(h264_br_ue(br));
    const uint32_t raw_type = h264_br_ue(br);
    if (raw_type > 9) {
        str_set(error, SV_LIT("bad slice_type"));
        return false;
    }
    const int t = (int)(raw_type % 5);
    if (t == 3 || t == 4) {
        str_set(error, SV_LIT("SP/SI slices are not supported"));
        return false;
    }
    sh->type = t == 0 ? H264_SLICE_P : (t == 1 ? H264_SLICE_B : H264_SLICE_I);
    sh->pps_id = (int)(h264_br_ue(br));
    if (sh->pps_id >= kMaxPps || !st->pps[sh->pps_id].pps.valid) {
        str_set(error, SV_LIT("slice refers to a missing picture parameter set"));
        return false;
    }
    const H264Pps *p = &st->pps[sh->pps_id].pps;
    const H264Sps *s = &st->sps[p->sps_id];
    if (!s->valid) {
        str_set(error, SV_LIT("slice refers to a missing sequence parameter set"));
        return false;
    }
    sh->frame_num = (int)(h264_br_u(br, s->log2_max_frame_num));
    if (sh->idr) sh->idr_pic_id = (int)(h264_br_ue(br));
    if (s->poc_type == 0) {
        sh->poc_lsb = (int)(h264_br_u(br, s->log2_max_poc_lsb));
        if (p->bottom_field_pic_order_present) sh->delta_poc_bottom = h264_br_se(br);
    } else if (s->poc_type == 1 && !s->delta_pic_order_always_zero) {
        sh->delta_poc[0] = h264_br_se(br);
        if (p->bottom_field_pic_order_present) sh->delta_poc[1] = h264_br_se(br);
    }
    if (p->redundant_pic_cnt_present && h264_br_ue(br) != 0) {
        str_set(error, SV_LIT("redundant"));  // a redundant coded picture: skipped by the caller
        return false;
    }
    if (sh->type == H264_SLICE_B) sh->direct_spatial = h264_br_u1(br) != 0;
    sh->num_ref_idx[0] = p->num_ref_idx_default[0];
    sh->num_ref_idx[1] = p->num_ref_idx_default[1];
    if (sh->type != H264_SLICE_I) {
        if (h264_br_u1(br)) {
            sh->num_ref_idx[0] = (int)(h264_br_ue(br)) + 1;
            if (sh->type == H264_SLICE_B) sh->num_ref_idx[1] = (int)(h264_br_ue(br)) + 1;
        }
        if (sh->num_ref_idx[0] > 32 || sh->num_ref_idx[1] > 32) {
            str_set(error, SV_LIT("bad num_ref_idx_active"));
            return false;
        }
    }
    if (sh->type != H264_SLICE_B) sh->num_ref_idx[1] = 0;
    if (sh->type == H264_SLICE_I) sh->num_ref_idx[0] = 0;
    for (int list = 0; list < 2; ++list) {
        sh->num_mods[list] = 0;
        if ((list == 0 && sh->type != H264_SLICE_I) || (list == 1 && sh->type == H264_SLICE_B)) {
            if (h264_br_u1(br)) {
                for (int n = 0; n < 100; ++n) {
                    H264RefPicModification m = {3, 0};
                    m.idc = (int)(h264_br_ue(br));
                    if (m.idc == 3) break;
                    if (m.idc > 2 || br->overrun) {
                        str_set(error, SV_LIT("bad ref_pic_list_modification"));
                        return false;
                    }
                    m.value = h264_br_ue(br);
                    sh->mods[list][sh->num_mods[list]++] = m;
                }
            }
        }
    }
    sh->has_weights = (p->weighted_pred && sh->type == H264_SLICE_P) || (p->weighted_bipred_idc == 1 && sh->type == H264_SLICE_B);
    if (sh->has_weights) {
        sh->luma_log2_denom = (int)(h264_br_ue(br));
        sh->chroma_log2_denom = (int)(h264_br_ue(br));
        if (sh->luma_log2_denom > 7 || sh->chroma_log2_denom > 7) {
            str_set(error, SV_LIT("bad pred_weight_table"));
            return false;
        }
        for (int list = 0; list < (sh->type == H264_SLICE_B ? 2 : 1); ++list) {
            for (int i = 0; i < sh->num_ref_idx[list]; ++i) {
                sh->luma_weight[list][i] = (int16_t)(1 << sh->luma_log2_denom);
                sh->luma_offset[list][i] = 0;
                if (h264_br_u1(br)) {
                    sh->luma_weight[list][i] = (int16_t)(h264_br_se(br));
                    sh->luma_offset[list][i] = (int16_t)(h264_br_se(br));
                }
                for (int c = 0; c < 2; ++c) {
                    sh->chroma_weight[list][i][c] = (int16_t)(1 << sh->chroma_log2_denom);
                    sh->chroma_offset[list][i][c] = 0;
                }
                if (h264_br_u1(br)) {
                    for (int c = 0; c < 2; ++c) {
                        sh->chroma_weight[list][i][c] = (int16_t)(h264_br_se(br));
                        sh->chroma_offset[list][i][c] = (int16_t)(h264_br_se(br));
                    }
                }
            }
        }
    }
    sh->num_mmcos = 0;
    sh->adaptive_marking = false;
    if (nal_ref_idc != 0) {
        if (sh->idr) {
            sh->no_output_of_prior_pics = h264_br_u1(br) != 0;
            sh->long_term_reference = h264_br_u1(br) != 0;
        } else {
            sh->adaptive_marking = h264_br_u1(br) != 0;
            if (sh->adaptive_marking) {
                for (int n = 0; n < 100; ++n) {
                    H264Mmco m = {0, 0, 0};
                    m.op = (int)(h264_br_ue(br));
                    if (m.op == 0) break;
                    if (m.op > 6 || br->overrun) {
                        str_set(error, SV_LIT("bad memory_management_control_operation"));
                        return false;
                    }
                    if (m.op == 1 || m.op == 3) m.a = h264_br_ue(br);
                    if (m.op == 2) m.a = h264_br_ue(br);
                    if (m.op == 3 || m.op == 6) m.b = h264_br_ue(br);
                    if (m.op == 4) m.a = h264_br_ue(br);
                    sh->mmcos[sh->num_mmcos++] = m;
                }
            }
        }
    }
    sh->cabac_init_idc = 0;
    if (p->cabac && sh->type != H264_SLICE_I) {
        sh->cabac_init_idc = (int)(h264_br_ue(br));
        if (sh->cabac_init_idc > 2) {
            str_set(error, SV_LIT("bad cabac_init_idc"));
            return false;
        }
    }
    sh->qp = p->pic_init_qp + h264_br_se(br);
    if (sh->qp < 0 || sh->qp > 51) {
        str_set(error, SV_LIT("bad slice_qp_delta"));
        return false;
    }
    sh->disable_deblocking = 0;
    sh->alpha_offset = sh->beta_offset = 0;
    if (p->deblocking_control_present) {
        sh->disable_deblocking = (int)(h264_br_ue(br));
        if (sh->disable_deblocking > 2) {
            str_set(error, SV_LIT("bad disable_deblocking_filter_idc"));
            return false;
        }
        if (sh->disable_deblocking != 1) {
            sh->alpha_offset = h264_br_se(br) * 2;
            sh->beta_offset = h264_br_se(br) * 2;
            if (abs(sh->alpha_offset) > 12 || abs(sh->beta_offset) > 12) {
                str_set(error, SV_LIT("bad deblocking filter offsets"));
                return false;
            }
        }
    }
    if (br->overrun) {
        str_set(error, SV_LIT("truncated slice header"));
        return false;
    }
    return true;
}

static void compute_poc(H264Decoder *st, const H264SliceHeader *sh, H264Frame *f) {
    const H264Sps *s = &st->cur_sps;
    const int max_frame_num = max_frame_num_of(st);
    int top = 0, bottom = 0;
    if (s->poc_type == 0) {
        // (After a picture with mmco5, FinishPicture has already set
        // st->prev_poc_msb/lsb to 0 and its adjusted top POC.)
        if (sh->idr) st->prev_poc_msb = st->prev_poc_lsb = 0;
        const int max_lsb = 1 << s->log2_max_poc_lsb;
        int msb = st->prev_poc_msb;
        if (sh->poc_lsb < st->prev_poc_lsb && st->prev_poc_lsb - sh->poc_lsb >= max_lsb / 2) {
            msb = st->prev_poc_msb + max_lsb;
        } else if (sh->poc_lsb > st->prev_poc_lsb && sh->poc_lsb - st->prev_poc_lsb > max_lsb / 2) {
            msb = st->prev_poc_msb - max_lsb;
        }
        top = msb + sh->poc_lsb;
        bottom = top + sh->delta_poc_bottom;
        if (sh->nal_ref_idc != 0) {
            st->prev_poc_msb = msb;
            st->prev_poc_lsb = sh->poc_lsb;
        }
    } else {
        int frame_num_offset = 0;
        if (!sh->idr) {
            frame_num_offset = st->prev_frame_num > sh->frame_num ? st->prev_frame_num_offset + max_frame_num : st->prev_frame_num_offset;
        }
        if (s->poc_type == 1) {
            const int n = s->num_offset_for_ref_frame;
            int abs_frame_num = n != 0 ? frame_num_offset + sh->frame_num : 0;
            if (sh->nal_ref_idc == 0 && abs_frame_num > 0) --abs_frame_num;
            int expected = 0;
            if (abs_frame_num > 0) {
                int delta_per_cycle = 0;
                for (int i = 0; i < n; ++i) delta_per_cycle += s->offset_for_ref_frame[i];
                const int cycle = (abs_frame_num - 1) / n;
                const int in_cycle = (abs_frame_num - 1) % n;
                expected = cycle * delta_per_cycle;
                for (int i = 0; i <= in_cycle; ++i) expected += s->offset_for_ref_frame[i];
            }
            if (sh->nal_ref_idc == 0) expected += s->offset_for_non_ref_pic;
            top = expected + sh->delta_poc[0];
            bottom = top + s->offset_for_top_to_bottom_field + sh->delta_poc[1];
        } else {
            int temp = 0;
            if (!sh->idr) temp = sh->nal_ref_idc == 0 ? 2 * (frame_num_offset + sh->frame_num) - 1 : 2 * (frame_num_offset + sh->frame_num);
            top = bottom = temp;
        }
        st->prev_frame_num_offset = frame_num_offset;
    }
    f->poc = imin(top, bottom);
    st->cur_poc_top = top;
    st->cur_poc_bottom = bottom;
}

static void sliding_window(H264Decoder *st);

// 8.2.5.2: frames for the frame_num values a stream skipped -- "non-existing"
// short-term references so the sliding window and later PicNums come out as
// the encoder meant. Their pictures copy the latest reference (they are
// never output, and only a damaged stream would predict from them).
static void fill_frame_num_gap(H264Decoder *st, const H264SliceHeader *sh) {
    const int max_frame_num = max_frame_num_of(st);
    H264Frame *latest = NULL;
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        if ((f->short_ref || f->long_ref) && (!latest || f->uid > latest->uid)) latest = f;
    }
    int n = (st->prev_ref_frame_num + 1) % max_frame_num;
    // Only the last max_num_ref_frames of a long gap can still be
    // referenced; the frames before them would slide straight out.
    const int gap = (sh->frame_num - n + max_frame_num) % max_frame_num;
    const int keep = imax(st->cur_sps.max_num_ref_frames, 1);
    if (gap > keep) {
        n = (n + gap - keep) % max_frame_num;
        st->prev_frame_num_offset += (st->prev_frame_num > n) ? max_frame_num : 0;
        st->prev_frame_num = n;
    }
    for (int guard = 0; n != sh->frame_num && guard < keep; ++guard) {
        H264Frame *f = new_frame(st);
        if (latest) {
            memcpy(f->y, latest->y, (size_t)f->width * (size_t)f->height);
            memcpy(f->u, latest->u, (size_t)f->width * (size_t)f->height / 4);
            memcpy(f->v, latest->v, (size_t)f->width * (size_t)f->height / 4);
            memcpy(f->mbs, latest->mbs, f->num_mbs * sizeof *f->mbs);
        }
        f->frame_num = n;
        f->non_existing = true;
        if (st->prev_frame_num > n) st->prev_frame_num_offset += max_frame_num;
        f->poc = latest ? latest->poc : 0;
        for (size_t i = 0; i < st->dpb.len; ++i) {
            H264Frame *g = st->dpb.items[i];
            g->frame_num_wrap = g->frame_num > n ? g->frame_num - max_frame_num : g->frame_num;
        }
        sliding_window(st);
        f->short_ref = true;
        f->frame_num_wrap = n;
        list_push(&st->dpb, f);
        st->prev_ref_frame_num = st->prev_frame_num = n;
        n = (n + 1) % max_frame_num;
    }
}

static void sliding_window(H264Decoder *st) {
    const int max_refs = imax(st->cur_sps.max_num_ref_frames, 1);
    for (;;) {
        int count = 0;
        H264Frame *oldest = NULL;
        for (size_t i = 0; i < st->dpb.len; ++i) {
            H264Frame *f = st->dpb.items[i];
            if (f == st->cur) continue;
            if (f->short_ref || f->long_ref) ++count;
            if (f->short_ref && (!oldest || f->frame_num_wrap < oldest->frame_num_wrap)) oldest = f;
        }
        if (count < max_refs || !oldest) return;
        oldest->short_ref = false;
    }
}

static H264Frame *short_by_pic_num(H264Decoder *st, int pic_num) {
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        if (f != st->cur && f->short_ref && f->frame_num_wrap == pic_num) return f;
    }
    return NULL;
}

// 8.2.5: marks the current picture and applies its marking operations.
static void mark_references(H264Decoder *st, const H264SliceHeader *sh) {
    const int max_frame_num = max_frame_num_of(st);
    H264Frame *cur = st->cur;
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        f->frame_num_wrap = f->frame_num > cur->frame_num ? f->frame_num - max_frame_num : f->frame_num;
    }
    if (sh->idr) {
        for (size_t i = 0; i < st->dpb.len; ++i) st->dpb.items[i]->short_ref = st->dpb.items[i]->long_ref = false;
        if (sh->long_term_reference) {
            cur->long_ref = true;
            cur->long_term_frame_idx = 0;
            st->max_long_term_frame_idx = 0;
        } else {
            cur->short_ref = true;
            st->max_long_term_frame_idx = -1;
        }
        return;
    }
    if (sh->adaptive_marking) {
        const int curr_pic_num = cur->frame_num;
        for (int k = 0; k < sh->num_mmcos; ++k) {
            const H264Mmco *m = &sh->mmcos[k];
            switch (m->op) {
                case 1: {
                    H264Frame *f = short_by_pic_num(st, curr_pic_num - (int)(m->a + 1));
                    if (f) f->short_ref = false;
                    break;
                }
                case 2:
                    for (size_t i = 0; i < st->dpb.len; ++i) {
                        H264Frame *f = st->dpb.items[i];
                        if (f->long_ref && f->long_term_frame_idx == (int)m->a) f->long_ref = false;
                    }
                    break;
                case 3: {
                    H264Frame *target = short_by_pic_num(st, curr_pic_num - (int)(m->a + 1));
                    for (size_t i = 0; i < st->dpb.len; ++i) {
                        H264Frame *f = st->dpb.items[i];
                        if (f != target && f->long_ref && f->long_term_frame_idx == (int)m->b) f->long_ref = false;
                    }
                    if (target) {
                        target->short_ref = false;
                        target->long_ref = true;
                        target->long_term_frame_idx = (int)m->b;
                    }
                    break;
                }
                case 4:
                    st->max_long_term_frame_idx = (int)m->a - 1;
                    for (size_t i = 0; i < st->dpb.len; ++i) {
                        H264Frame *f = st->dpb.items[i];
                        if (f->long_ref && f->long_term_frame_idx > st->max_long_term_frame_idx) f->long_ref = false;
                    }
                    break;
                case 5:
                    for (size_t i = 0; i < st->dpb.len; ++i) {
                        H264Frame *f = st->dpb.items[i];
                        if (f != cur) f->short_ref = f->long_ref = false;
                    }
                    st->max_long_term_frame_idx = -1;
                    cur->mmco5 = true;
                    break;
                case 6:
                    for (size_t i = 0; i < st->dpb.len; ++i) {
                        H264Frame *f = st->dpb.items[i];
                        if (f != cur && f->long_ref && f->long_term_frame_idx == (int)m->b) f->long_ref = false;
                    }
                    cur->long_ref = true;
                    cur->long_term_frame_idx = (int)m->b;
                    break;
                default: break;
            }
        }
    } else {
        sliding_window(st);
    }
    if (!cur->long_ref) cur->short_ref = true;
    // A stream that keeps more references than it declared loses its oldest.
    sliding_window(st);
}

static int cmp_long_idx(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const H264Frame *x = *(H264Frame *const *)a, *y = *(H264Frame *const *)b;
    return (x->long_term_frame_idx > y->long_term_frame_idx) - (x->long_term_frame_idx < y->long_term_frame_idx);
}
static int cmp_wrap_desc(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const H264Frame *x = *(H264Frame *const *)a, *y = *(H264Frame *const *)b;
    return (x->frame_num_wrap < y->frame_num_wrap) - (x->frame_num_wrap > y->frame_num_wrap);
}
static int cmp_poc_desc(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const H264Frame *x = *(H264Frame *const *)a, *y = *(H264Frame *const *)b;
    return (x->poc < y->poc) - (x->poc > y->poc);
}
static int cmp_poc_asc(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const H264Frame *x = *(H264Frame *const *)a, *y = *(H264Frame *const *)b;
    return (x->poc > y->poc) - (x->poc < y->poc);
}

static void append_frames(H264Frame **dst, size_t *n, H264Frame *const *src, size_t count) {
    for (size_t i = 0; i < count; ++i) dst[(*n)++] = src[i];
}

static bool build_ref_lists(H264Decoder *st, const H264SliceHeader *sh, H264SliceContext *ctx, Str *error) {
    const int max_frame_num = max_frame_num_of(st);
    H264Frame *cur = st->cur;
    const size_t cap = st->dpb.len + 1;
    H264Frame **shorts = (H264Frame **)xmalloc(xmul(cap, sizeof *shorts));
    H264Frame **longs = (H264Frame **)xmalloc(xmul(cap, sizeof *longs));
    H264Frame **before = (H264Frame **)xmalloc(xmul(cap, sizeof *before));
    H264Frame **after = (H264Frame **)xmalloc(xmul(cap, sizeof *after));
    // Initial lists (before truncation to num_ref_idx): at most every DPB frame.
    H264Frame **init[2];
    size_t init_len[2] = {0, 0};
    init[0] = (H264Frame **)xmalloc(xmul(cap, sizeof **init));
    init[1] = (H264Frame **)xmalloc(xmul(cap, sizeof **init));
    size_t ns = 0, nl = 0, nb = 0, na = 0;
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        if (f == cur) continue;
        if (f->short_ref) {
            f->frame_num_wrap = f->frame_num > cur->frame_num ? f->frame_num - max_frame_num : f->frame_num;
            shorts[ns++] = f;
        } else if (f->long_ref) {
            longs[nl++] = f;
        }
    }
    sort_stable(longs, nl, sizeof *longs, cmp_long_idx, NULL);
    if (sh->type == H264_SLICE_P) {
        sort_stable(shorts, ns, sizeof *shorts, cmp_wrap_desc, NULL);
        append_frames(init[0], &init_len[0], shorts, ns);
        append_frames(init[0], &init_len[0], longs, nl);
    } else if (sh->type == H264_SLICE_B) {
        for (size_t i = 0; i < ns; ++i) {
            if (shorts[i]->poc < cur->poc) before[nb++] = shorts[i];
            else after[na++] = shorts[i];
        }
        sort_stable(before, nb, sizeof *before, cmp_poc_desc, NULL);
        sort_stable(after, na, sizeof *after, cmp_poc_asc, NULL);
        append_frames(init[0], &init_len[0], before, nb);
        append_frames(init[0], &init_len[0], after, na);
        append_frames(init[0], &init_len[0], longs, nl);
        append_frames(init[1], &init_len[1], after, na);
        append_frames(init[1], &init_len[1], before, nb);
        append_frames(init[1], &init_len[1], longs, nl);
        if (init_len[1] > 1 && init_len[1] == init_len[0] && memcmp(init[1], init[0], init_len[0] * sizeof **init) == 0) {
            H264Frame *t = init[1][0];
            init[1][0] = init[1][1];
            init[1][1] = t;
        }
    }
    for (int x = 0; x < 2; ++x) {
        const int n = sh->num_ref_idx[x];
        H264Frame *list[34];
        int size = n;
        for (int i = 0; i < n; ++i) list[i] = (size_t)i < init_len[x] ? init[x][i] : NULL;
        // 8.2.4.3: modifications.
        int pred = cur->frame_num;
        int ref_idx = 0;
        for (int k = 0; k < sh->num_mods[x]; ++k) {
            const H264RefPicModification *m = &sh->mods[x][k];
            if (ref_idx >= n) break;
            H264Frame *pic = NULL;
            bool is_long = false;
            int pic_num = 0;
            if (m->idc == 0 || m->idc == 1) {
                const int abs_diff = (int)m->value + 1;
                int no_wrap = 0;
                if (m->idc == 0) {
                    no_wrap = pred - abs_diff;
                    if (no_wrap < 0) no_wrap += max_frame_num;
                } else {
                    no_wrap = pred + abs_diff;
                    if (no_wrap >= max_frame_num) no_wrap -= max_frame_num;
                }
                pred = no_wrap;
                pic_num = no_wrap > cur->frame_num ? no_wrap - max_frame_num : no_wrap;
                for (size_t i = 0; i < ns; ++i)
                    if (shorts[i]->frame_num_wrap == pic_num) pic = shorts[i];
            } else {
                is_long = true;
                pic_num = (int)m->value;
                for (size_t i = 0; i < nl; ++i)
                    if (longs[i]->long_term_frame_idx == pic_num) pic = longs[i];
            }
            if (!pic) {
                str_set(error, SV_LIT("ref_pic_list_modification names a missing picture"));
                continue;
            }
            memmove(list + ref_idx + 1, list + ref_idx, (size_t)(size - ref_idx) * sizeof *list);
            list[ref_idx] = pic;
            ++size;
            ++ref_idx;
            int n_idx = ref_idx;
            for (int c = ref_idx; c < size; ++c) {
                H264Frame *f = list[c];
                const bool same = f && (is_long ? (f->long_ref && f->long_term_frame_idx == pic_num)
                                                : (f->short_ref && f->frame_num_wrap == pic_num));
                if (!same) list[n_idx++] = f;
            }
            // resize(n): drops the tail; entries past n_idx keep what
            // they held, as the C++'s did.
            size = n;
        }
        // Damaged or truncated lists still decode (badly) rather than crash.
        H264Frame *fallback = NULL;
        for (int i = 0; i < size; ++i)
            if (list[i] && !fallback) fallback = list[i];
        if (!fallback && ns) fallback = shorts[0];
        if (!fallback && nl) fallback = longs[0];
        if (!fallback) fallback = cur;
        for (int i = 0; i < size; ++i) ctx->refs[x][i] = list[i] ? list[i] : fallback;
        ctx->num_refs[x] = size;
    }
    free(shorts);
    free(longs);
    free(before);
    free(after);
    free(init[0]);
    free(init[1]);
    return true;
}

// Moves pictures to `ready` in output order: all of them (flush_all), or
// while the DPB is over capacity or more than reorder_depth wait.
static void output(H264Decoder *st, bool flush_all) {
    for (;;) {
        H264Frame *best = NULL;
        int waiting = 0, held = 0;
        for (size_t i = 0; i < st->dpb.len; ++i) {
            H264Frame *f = st->dpb.items[i];
            if (f->needs_output || f->short_ref || f->long_ref) ++held;
            if (!f->needs_output) continue;
            ++waiting;
            if (!best || f->poc < best->poc) best = f;
        }
        if (!best || (!flush_all && held <= st->dpb_capacity && waiting <= st->reorder_depth)) break;
        best->needs_output = false;
        for (size_t i = 0; i < st->dpb.len; ++i)
            if (st->dpb.items[i] == best) list_push(&st->ready, best);
    }
    size_t keep = 0;
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        if (!f->needs_output && !f->short_ref && !f->long_ref) frame_release(f);
        else st->dpb.items[keep++] = f;
    }
    st->dpb.len = keep;
}

static void drop_all(H264Decoder *st) {
    set_cur(st, NULL);
    list_clear(&st->dpb);
    list_clear(&st->ready);
    st->prev_poc_msb = st->prev_poc_lsb = 0;
    st->prev_frame_num_offset = st->prev_frame_num = st->prev_ref_frame_num = 0;
    st->max_long_term_frame_idx = -1;
    st->waiting_for_keyframe = true;
    st->recovering = false;
}

static bool start_picture(H264Decoder *st, const H264SliceHeader *sh, int64_t tag, Str *error) {
    if (!activate_sps(st, st->pps[sh->pps_id].pps.sps_id, error)) return false;
    if (sh->idr) {
        // Everything before an IDR picture comes out before it (or is
        // dropped, when the stream says so).
        if (sh->no_output_of_prior_pics) {
            for (size_t i = 0; i < st->dpb.len; ++i) st->dpb.items[i]->needs_output = false;
        }
        for (size_t i = 0; i < st->dpb.len; ++i) st->dpb.items[i]->short_ref = st->dpb.items[i]->long_ref = false;
        output(st, true);
    } else if (sh->frame_num != st->prev_ref_frame_num && sh->frame_num != (st->prev_ref_frame_num + 1) % max_frame_num_of(st)) {
        fill_frame_num_gap(st, sh);
    }
    set_cur(st, new_frame(st));
    st->cur->frame_num = sh->frame_num;
    st->cur->tag = tag;
    compute_poc(st, sh, st->cur);
    st->first_header = *sh;
    st->slices_in_picture = 0;
    st->picture_error = false;
    return true;
}

// Macroblocks no slice reached (lost or damaged slice data) are filled
// from the latest reference picture, so a glitch shows the scene a moment
// ago rather than whatever an old pooled frame held.
static void conceal_missing(H264Decoder *st) {
    H264Frame *cur = st->cur;
    H264Frame *src = NULL;
    for (size_t i = 0; i < st->dpb.len; ++i) {
        H264Frame *f = st->dpb.items[i];
        if (f != cur && (f->short_ref || f->long_ref) && (!src || f->uid > src->uid)) src = f;
    }
    const int wmbs = cur->width / 16, cw = cur->width / 2;
    for (size_t i = 0; i < cur->num_mbs; ++i) {
        H264MbInfo *m = &cur->mbs[i];
        if (m->slice_num >= 0) continue;
        h264_mb_info_reset(m);
        m->intra = true;  // (no motion for later pictures' direct prediction to borrow)
        const int mbx = (int)i % wmbs, mby = (int)i / wmbs;
        for (int y = 0; y < 16; ++y) {
            uint8_t *d = &cur->y[(size_t)((mby * 16 + y) * cur->width + mbx * 16)];
            if (src) memcpy(d, &src->y[(size_t)((mby * 16 + y) * cur->width + mbx * 16)], 16);
            else memset(d, 16, 16);
        }
        for (int y = 0; y < 8; ++y) {
            const size_t o = (size_t)((mby * 8 + y) * cw + mbx * 8);
            if (src) {
                memcpy(&cur->u[o], &src->u[o], 8);
                memcpy(&cur->v[o], &src->v[o], 8);
            } else {
                memset(&cur->u[o], 128, 8);
                memset(&cur->v[o], 128, 8);
            }
        }
    }
}

static void finish_picture(H264Decoder *st) {
    if (!st->cur) return;
    H264Frame *cur = st->cur;
    conceal_missing(st);
    const H264Pps pps = resolve_pps(&st->pps[st->first_header.pps_id], &st->cur_sps);
    h264_deblock_picture(cur, &pps);
    const H264SliceHeader *sh = &st->first_header;
    if (sh->nal_ref_idc != 0) mark_references(st, sh);
    if (cur->mmco5) {
        // 8.2.1: the picture after an mmco5 counts from zero again, and
        // everything before it is output first.
        const int temp = imin(st->cur_poc_top, st->cur_poc_bottom);
        cur->poc = 0;
        cur->frame_num = 0;
        st->prev_poc_msb = 0;
        st->prev_poc_lsb = st->cur_poc_top - temp;
        st->prev_frame_num_offset = 0;
        st->prev_frame_num = st->prev_ref_frame_num = 0;
        output(st, true);
    } else {
        st->prev_frame_num = sh->frame_num;
        if (sh->nal_ref_idc != 0) st->prev_ref_frame_num = sh->frame_num;
    }
    cur->needs_output = !(st->recovering && cur->poc < st->recovery_poc);
    if (cur->mmco5) st->recovering = false;
    list_push(&st->dpb, cur);
    set_cur(st, NULL);
    output(st, false);
}

static bool decode_nal(H264Decoder *st, const uint8_t *nal, size_t len, int64_t tag, Str *error) {
    if (len < 1) return true;
    const int nal_type = nal[0] & 0x1f;
    const int nal_ref_idc = (nal[0] >> 5) & 3;
    switch (nal_type) {
        case 7: {
            h264_unescape_rbsp(nal + 1, len - 1, &st->rbsp);
            H264BitReader br;
            h264_br_init(&br, st->rbsp.items, st->rbsp.len);
            H264Sps s;
            int id = 0;
            if (!parse_sps(&br, &s, &id, error)) return false;
            st->sps[id] = s;
            return true;
        }
        case 8: {
            PpsRaw raw;
            memset(&raw, 0, sizeof raw);
            h264_unescape_rbsp(nal + 1, len - 1, &raw.rbsp);
            H264BitReader br;
            h264_br_init(&br, raw.rbsp.items, raw.rbsp.len);
            int id = 0;
            if (!parse_pps_head(&br, &raw, &id, error)) {
                free(raw.rbsp.items);
                return false;
            }
            free(st->pps[id].rbsp.items);
            st->pps[id] = raw;
            return true;
        }
        case 1:
        case 5: {
            h264_unescape_rbsp(nal + 1, len - 1, &st->rbsp);
            H264BitReader br;
            h264_br_init(&br, st->rbsp.items, st->rbsp.len);
            H264SliceHeader sh;
            slice_header_defaults(&sh);
            Str err = STR_INIT;
            if (!parse_slice_header(st, &br, nal_type, nal_ref_idc, &sh, &err)) {
                const bool redundant = sv_eq_cstr(str_view(&err), "redundant");
                if (!redundant) str_set(error, str_view(&err));
                str_free(&err);
                return redundant;
            }
            str_free(&err);
            if (st->cur && sh.first_mb == 0) finish_picture(st);
            if (!st->cur) {
                bool recovery_point = false;
                if (st->waiting_for_keyframe) {
                    if (!sh.idr && sh.type != H264_SLICE_I) return true;  // until a picture that needs no references
                    st->waiting_for_keyframe = false;
                    recovery_point = !sh.idr;
                }
                if (!start_picture(st, &sh, tag, error)) return false;
                if (sh.idr) st->recovering = false;
                if (recovery_point) {
                    st->recovering = true;
                    st->recovery_poc = st->cur->poc;
                }
            }
            const H264Pps p = resolve_pps(&st->pps[sh.pps_id], &st->cur_sps);
            H264SliceContext ctx;
            ctx.sps = &st->cur_sps;
            ctx.pps = &p;
            ctx.sh = &sh;
            ctx.cur = st->cur;
            ctx.slice_num = st->slices_in_picture++;
            ctx.num_refs[0] = ctx.num_refs[1] = 0;
            if (!build_ref_lists(st, &sh, &ctx, error)) return false;
            if (!h264_slice_decode(st->mb, &ctx, &br, error)) {
                st->picture_error = true;
                return false;
            }
            return true;
        }
        case 2:
        case 3:
        case 4: str_set(error, SV_LIT("data partitioning is not supported")); return false;
        default: return true;  // SEI, delimiters, filler, end of sequence/stream
    }
}

// --- The decoder -----------------------------------------------------------------------

H264Decoder *h264_decoder_new(void) {
    H264Decoder *st = (H264Decoder *)xcalloc(1, sizeof *st);
    for (int i = 0; i < kMaxSps; ++i) h264_sps_defaults(&st->sps[i]);
    for (int i = 0; i < kMaxPps; ++i) pps_defaults(&st->pps[i].pps);
    st->nal_length_size = 4;
    st->active_sps = -1;
    h264_sps_defaults(&st->cur_sps);
    st->next_uid = 1;
    st->dpb_capacity = 16;
    st->reorder_depth = 16;
    st->max_long_term_frame_idx = -1;
    st->waiting_for_keyframe = true;
    slice_header_defaults(&st->first_header);
    st->mb = h264_mb_decoder_new();
    return st;
}

void h264_decoder_free(H264Decoder *st) {
    if (!st) return;
    set_cur(st, NULL);
    list_clear(&st->dpb);
    list_clear(&st->ready);
    for (size_t i = 0; i < st->pool.len; ++i) frame_destroy(st->pool.items[i]);
    array_free(&st->pool);
    array_free(&st->dpb);
    array_free(&st->ready);
    for (int i = 0; i < kMaxPps; ++i) free(st->pps[i].rbsp.items);
    free(st->rbsp.items);
    h264_mb_decoder_free(st->mb);
    free(st);
}

bool h264_decoder_configure(H264Decoder *st, const uint8_t *avcc, size_t len, Str *error) {
    Str scratch = STR_INIT;
    if (!error) error = &scratch;
    bool ok = true;
    if (len < 7 || avcc[0] != 1) {
        str_set(error, SV_LIT("not an AVCDecoderConfigurationRecord"));
        ok = false;
    } else {
        st->nal_length_size = (avcc[4] & 3) + 1;
        size_t pos = 5;
        for (int kind = 0; ok && kind < 2; ++kind) {
            if (pos >= len) break;
            const int count = kind == 0 ? (avcc[pos] & 0x1f) : avcc[pos];
            ++pos;
            for (int i = 0; ok && i < count; ++i) {
                if (pos + 2 > len) {
                    str_set(error, SV_LIT("truncated avcC"));
                    ok = false;
                    break;
                }
                const size_t n = ((size_t)avcc[pos] << 8) | avcc[pos + 1];
                pos += 2;
                if (pos + n > len) {
                    str_set(error, SV_LIT("truncated avcC"));
                    ok = false;
                    break;
                }
                if (!decode_nal(st, avcc + pos, n, 0, error)) ok = false;
                pos += n;
            }
        }
    }
    str_free(&scratch);
    return ok;
}

bool h264_decoder_decode(H264Decoder *st, const uint8_t *data, size_t len, int64_t tag, Str *error) {
    const size_t ls = (size_t)st->nal_length_size;
    size_t pos = 0;
    bool ok = true;
    Str first_error = STR_INIT, err = STR_INIT;
    while (pos + ls <= len) {
        size_t n = 0;
        for (size_t i = 0; i < ls; ++i) n = (n << 8) | data[pos + i];
        pos += ls;
        if (n > len - pos) {
            str_set(&first_error, SV_LIT("truncated NAL unit"));
            ok = false;
            break;
        }
        str_clear(&err);
        if (!decode_nal(st, data + pos, n, tag, &err)) {
            if (ok) str_set(&first_error, str_view(&err));
            ok = false;
        }
        pos += n;
    }
    finish_picture(st);
    if (!ok && error) str_set(error, str_view(&first_error));
    str_free(&first_error);
    str_free(&err);
    return ok;
}

static size_t find_start(const uint8_t *data, size_t len, size_t from) {
    for (size_t k = from; k + 3 <= len; ++k)
        if (data[k] == 0 && data[k + 1] == 0 && data[k + 2] == 1) return k;
    return len;
}

bool h264_decoder_decode_annexb(H264Decoder *st, const uint8_t *data, size_t len, int64_t tag, Str *error) {
    bool ok = true;
    Str first_error = STR_INIT, err = STR_INIT;
    size_t i = find_start(data, len, 0);
    while (i < len) {
        const size_t begin = i + 3;
        const size_t next = find_start(data, len, begin);
        size_t end = next;
        while (end > begin && data[end - 1] == 0) --end;  // trailing_zero_8bits / the next start code's leading zero
        str_clear(&err);
        if (!decode_nal(st, data + begin, end - begin, tag, &err)) {
            if (ok) str_set(&first_error, str_view(&err));
            ok = false;
        }
        i = next;
    }
    finish_picture(st);
    if (!ok && error) str_set(error, str_view(&first_error));
    str_free(&first_error);
    str_free(&err);
    return ok;
}

void h264_picture_free(H264Picture *pic) {
    free(pic->y);
    free(pic->u);
    free(pic->v);
    pic->y = pic->u = pic->v = NULL;
    pic->y_cap = pic->c_cap = 0;
}

bool h264_decoder_get_picture(H264Decoder *st, H264Picture *out) {
    if (st->ready.len == 0) return false;
    H264Frame *f = st->ready.items[0];
    array_remove(&st->ready, 0);
    const int w = f->width - f->crop[0] - f->crop[1];
    const int h = f->height - f->crop[2] - f->crop[3];
    out->width = w;
    out->height = h;
    out->tag = f->tag;
    out->matrix = f->matrix;
    out->full_range = f->full_range;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    const size_t ny = (size_t)w * (size_t)h, nc = (size_t)cw * (size_t)ch;
    if (out->y_cap < ny || !out->y) {
        out->y = (uint8_t *)xrealloc(out->y, ny ? ny : 1);
        out->y_cap = ny;
    }
    if (out->c_cap < nc || !out->u || !out->v) {
        out->u = (uint8_t *)xrealloc(out->u, nc ? nc : 1);
        out->v = (uint8_t *)xrealloc(out->v, nc ? nc : 1);
        out->c_cap = nc;
    }
    for (int r = 0; r < h; ++r)
        memcpy(&out->y[(size_t)(r * w)], &f->y[(size_t)((r + f->crop[2]) * f->width + f->crop[0])], (size_t)w);
    const int fcw = f->width / 2;
    for (int r = 0; r < ch; ++r) {
        const size_t src = (size_t)((r + f->crop[2] / 2) * fcw + f->crop[0] / 2);
        memcpy(&out->u[(size_t)(r * cw)], &f->u[src], (size_t)cw);
        memcpy(&out->v[(size_t)(r * cw)], &f->v[src], (size_t)cw);
    }
    frame_release(f);
    return true;
}

void h264_decoder_flush(H264Decoder *st) {
    finish_picture(st);
    output(st, true);
}

void h264_decoder_reset(H264Decoder *st) { drop_all(st); }

void h264_planes_to_rgba(const uint8_t *y, const uint8_t *u, const uint8_t *v, int width, int height, int matrix,
                         bool full_range, uint8_t *rgba) {
    // Fixed-point (x 2^16) Y'CbCr -> R'G'B' for the picture's matrix and
    // range. BT.709 when the stream says so, else BT.601 -- what an
    // unspecified SD stream (most of YouTube's itag 18) is encoded with.
    const bool bt709 = matrix == 1;
    const double kr = bt709 ? 0.2126 : 0.299, kb = bt709 ? 0.0722 : 0.114;
    const double kg = 1.0 - kr - kb;
    const double ys = full_range ? 1.0 : 255.0 / 219.0;
    const double cs = full_range ? 1.0 : 255.0 / 224.0;
    const int y_mul = (int)(ys * 65536.0 + 0.5);
    const int y_off = full_range ? 0 : 16;
    const int cr_r = (int)(2.0 * (1.0 - kr) * cs * 65536.0 + 0.5);
    const int cb_b = (int)(2.0 * (1.0 - kb) * cs * 65536.0 + 0.5);
    const int cb_g = (int)(2.0 * (1.0 - kb) * kb / kg * cs * 65536.0 + 0.5);
    const int cr_g = (int)(2.0 * (1.0 - kr) * kr / kg * cs * 65536.0 + 0.5);
    const int w = width, h = height, cw = (w + 1) / 2;
    for (int r = 0; r < h; ++r) {
        const uint8_t *yr = &y[(size_t)(r * w)];
        const uint8_t *ur = &u[(size_t)((r / 2) * cw)];
        const uint8_t *vr = &v[(size_t)((r / 2) * cw)];
        uint8_t *o = rgba + (size_t)r * (size_t)w * 4u;
        for (int x = 0; x < w; ++x) {
            const int yy = (yr[x] - y_off) * y_mul + 32768;
            const int cb = ur[x >> 1] - 128, cr = vr[x >> 1] - 128;
            const int rr = (yy + cr_r * cr) >> 16, gg = (yy - cb_g * cb - cr_g * cr) >> 16, bb = (yy + cb_b * cb) >> 16;
            o[0] = (uint8_t)(rr < 0 ? 0 : (rr > 255 ? 255 : rr));
            o[1] = (uint8_t)(gg < 0 ? 0 : (gg > 255 ? 255 : gg));
            o[2] = (uint8_t)(bb < 0 ? 0 : (bb > 255 ? 255 : bb));
            o[3] = 255;
            o += 4;
        }
    }
}

void h264_to_rgba(const H264Picture *pic, uint8_t *rgba) {
    h264_planes_to_rgba(pic->y, pic->u, pic->v, pic->width, pic->height, pic->matrix, pic->full_range, rgba);
}
