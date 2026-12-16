#ifndef MEP_AAC_DECODER_H
#define MEP_AAC_DECODER_H

// In-house AAC-LC decoder (ISO/IEC 14496-3 GA, low-complexity profile) for
// the YouTube player's audio track -- the AAC half of what used to be an
// ffmpeg subprocess. Feed it the AudioSpecificConfig from an MP4 `esds`
// box once, then one raw access unit (one MP4 sample, no ADTS header) at a
// time; each yields 1024 interleaved int16 frames.
//
// Covered: SCE/CPE/LFE/DSE/PCE/FIL/END elements, long and short windows
// (all four window sequences, both window shapes), section data,
// scalefactors (including intensity and noise positions), spectral
// Huffman codebooks 1-11 with escapes, pulse data, TNS, M/S and intensity
// stereo, perceptual noise substitution, and the IMDCT/overlap-add
// filterbank. An SBR/PS extension (HE-AAC) is tolerated by decoding the LC
// core only, at the core sample rate. Not covered (Configure or Decode
// refuses them): other object types (Main, SSR, LTP, ER), 960-sample
// frames, coupling channel elements, and more than two output channels.
//
// No dependencies beyond the standard library, so it is unit-testable
// without a device (src/aac_decoder_test.cpp).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

/** @brief The most samples one access unit decodes to: 1024 frames of 2 channels. */
#define AAC_MAX_FRAME_SAMPLES 2048

typedef struct AacDecoder AacDecoder;

AacDecoder *aac_decoder_new(void);
void aac_decoder_free(AacDecoder *d);
/**
 * @brief Reads an AudioSpecificConfig (the DecoderSpecificInfo inside an MP4 esds box) and prepares to decode.
 * @return True when the decoder is ready; false with `*error` set when the stream is not AAC-LC mono/stereo with
 * 1024-sample frames.
 */
bool aac_decoder_configure(AacDecoder *d, const uint8_t *asc, size_t len, Str *error);
/** @brief The output sample rate (the LC core's, for an HE-AAC stream); 0 before configuring. */
int aac_decoder_sample_rate(const AacDecoder *d);
/** @brief The number of output channels (1 or 2); 0 before configuring. */
int aac_decoder_channels(const AacDecoder *d);
/**
 * @brief Decodes one raw access unit (one MP4 sample, no ADTS header).
 * @param out Receives 1024 * channels interleaved samples on success (room for AAC_MAX_FRAME_SAMPLES suffices).
 * @param error Set to why on a bitstream error; the caller may skip the unit and carry on.
 */
bool aac_decoder_decode(AacDecoder *d, const uint8_t *data, size_t len, int16_t *out, Str *error);
/** @brief Drops the overlap-add state, for a discontinuity such as a seek. */
void aac_decoder_reset(AacDecoder *d);
/**
 * @brief Self-check of the standard tables built into the decoder: every Huffman codebook (spectral 1-11 and the
 * scalefactor book) is prefix-free and complete, and every scalefactor band table ends at its window length.
 * @return True when all tables pass; false with `*error` set to the first problem. For the unit test.
 */
bool aac_check_tables(Str *error);

#endif  // MEP_AAC_DECODER_H
