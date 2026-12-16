#ifndef MEP_H264_DECODER_H
#define MEP_H264_DECODER_H

// An in-house H.264 / AVC (ITU-T H.264) video decoder for the YouTube
// player: MP4-style access units in, 8-bit 4:2:0 pictures out, in output
// order. No media library behind it -- parsing, entropy decoding,
// prediction, the inverse transforms, the deblocking filter and reference
// picture management are all here: h264_decoder.c (NAL units, parameter
// sets, reference pictures, output order), h264_slice.c and
// h264_cabac_mb.c (CAVLC and CABAC macroblock parsing), h264_mb.c
// (prediction and reconstruction), h264_deblock.c, h264_cabac.c (the
// arithmetic decoder) and h264_tables.c.
//
// Supported: progressive (frame_mbs_only) 8-bit 4:2:0 streams of the
// Constrained Baseline, Baseline, Main and High profiles -- CAVLC and
// CABAC, I/P/B slices, I_PCM, multiple slices and reference frames,
// reference list modification and memory management operations, long-term
// references, all three picture order count types, spatial and temporal
// direct prediction, explicit and implicit weighted prediction, the 8x8
// transform and scaling matrices. Output is bit-exact with the reference
// decoders (YouTube's own streams and the JVT conformance suite's progressive
// bitstreams were checked frame by frame). Rejected with an error:
// interlaced coding (field pictures, MBAFF), slice groups (FMO), data
// partitioning, SP/SI slices, bit depths above 8 and chroma formats other
// than 4:2:0. A picture that fails to decode partway is still output, its
// missing macroblocks filled from the previous reference picture, so a
// damaged slice costs a glitch rather than a stall.
//
// One H264Decoder decodes one stream on one thread at a time.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

// One decoded picture, cropped to the display size: tightly packed 8-bit
// planes, `y` width * height, `u` and `v` (width / 2) * (height / 2)
// (rounded up for odd sizes). The planes are malloc'd and owned by the
// picture: h264_decoder_get_picture reuses them, h264_picture_free frees them.
typedef struct H264Picture {
    int width, height;
    uint8_t *y, *u, *v;
    size_t y_cap, c_cap;  // allocated bytes of y and of each of u, v
    int64_t tag;      // the `tag` given to the decode call that produced it
    int matrix;       // VUI matrix_coefficients: 1 = BT.709, 5/6 = BT.601, 2 = unspecified
    bool full_range;  // VUI video_full_range_flag
} H264Picture;

#define H264_PICTURE_INIT {0, 0, NULL, NULL, NULL, 0, 0, 0, 2, false}

void h264_picture_free(H264Picture *pic);

typedef struct H264Decoder H264Decoder;

H264Decoder *h264_decoder_new(void);
void h264_decoder_free(H264Decoder *dec);
/**
 * @brief Takes the stream's parameter sets from an MP4 avcC box payload (AVCDecoderConfigurationRecord), the bytes
 * after its 8-byte box header.
 * @return False (with `*error` set) when the record is malformed or its SPS/PPS use something unsupported.
 */
bool h264_decoder_configure(H264Decoder *dec, const uint8_t *avcc, size_t len, Str *error);
/**
 * @brief Decodes one access unit in MP4 form (NAL units each preceded by a big-endian length of the size configure
 * read). `tag` is carried to the picture it produces (the sample's presentation time, say).
 * @return False (with `*error`, when given, set) on a decoding error; the decoder stays usable and pictures already
 * decoded remain available.
 */
bool h264_decoder_decode(H264Decoder *dec, const uint8_t *data, size_t len, int64_t tag, Str *error);
/** @brief Decodes an Annex B byte stream (start-code delimited NAL units, may include SPS/PPS), one access unit per call. */
bool h264_decoder_decode_annexb(H264Decoder *dec, const uint8_t *data, size_t len, int64_t tag, Str *error);
/** @brief Pops the next decoded picture in output (picture order count) order into `*out`; false when none is ready. */
bool h264_decoder_get_picture(H264Decoder *dec, H264Picture *out);
/** @brief End of stream: makes every picture still held for reordering available to h264_decoder_get_picture. */
void h264_decoder_flush(H264Decoder *dec);
/** @brief After a seek: drops every reference and pending picture; decoding resumes at the next IDR picture or recovery point. */
void h264_decoder_reset(H264Decoder *dec);

/** @brief Converts planes as an H264Picture lays them out to RGBA (alpha 255), using `matrix` (BT.709, else BT.601) and range. */
void h264_planes_to_rgba(const uint8_t *y, const uint8_t *u, const uint8_t *v, int width, int height, int matrix,
                         bool full_range, uint8_t *rgba);
/** @brief Converts a picture to RGBA into `rgba`, pic->width * pic->height * 4 bytes. */
void h264_to_rgba(const H264Picture *pic, uint8_t *rgba);

#endif  // MEP_H264_DECODER_H
