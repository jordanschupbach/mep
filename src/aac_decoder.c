// aac_decoder (aac_decoder.h): AAC-LC per ISO/IEC 14496-3 subpart 4.
//
// The order of work for one access unit follows the standard's decoding
// process: parse every syntax element of the raw_data_block into per-
// channel side information and quantized spectra, inverse-quantize and
// rescale, apply the channel-pair tools (M/S, then intensity), perceptual
// noise substitution, TNS, and finally the IMDCT filterbank with
// windowing and overlap-add against the previous frame's second half.
//
// The Huffman codebooks, the scalefactor codebook and the scalefactor
// band tables below are the standard's own constants (ISO/IEC 14496-3
// tables 4.A.1-4.A.12 and 4.129-4.140); aac_decoder_test.cpp checks every
// codebook is prefix-free and complete.

#include "aac_decoder.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"

// The C++ used <cmath>'s float overloads (cos/sin/sqrt/nearbyint on
// floats) and libstdc++'s complex<float>; the float functions and the
// plain (ac - bd, ad + bc) products below are the same arithmetic.

#define AAC_PI 3.14159265358979323846

// --- Standard tables ----------------------------------------------------------

// clang-format off
static const uint32_t kScalefactorCode[121] = {
    0x3ffe8, 0x3ffe6, 0x3ffe7, 0x3ffe5, 0x7fff5, 0x7fff1, 0x7ffed, 0x7fff6,
    0x7ffee, 0x7ffef, 0x7fff0, 0x7fffc, 0x7fffd, 0x7ffff, 0x7fffe, 0x7fff7,
    0x7fff8, 0x7fffb, 0x7fff9, 0x3ffe4, 0x7fffa, 0x3ffe3, 0x1ffef, 0x1fff0,
    0x0fff5, 0x1ffee, 0x0fff2, 0x0fff3, 0x0fff4, 0x0fff1, 0x07ff6, 0x07ff7,
    0x03ff9, 0x03ff5, 0x03ff7, 0x03ff3, 0x03ff6, 0x03ff2, 0x01ff7, 0x01ff5,
    0x00ff9, 0x00ff7, 0x00ff6, 0x007f9, 0x00ff4, 0x007f8, 0x003f9, 0x003f7,
    0x003f5, 0x001f8, 0x001f7, 0x000fa, 0x000f8, 0x000f6, 0x00079, 0x0003a,
    0x00038, 0x0001a, 0x0000b, 0x00004, 0x00000, 0x0000a, 0x0000c, 0x0001b,
    0x00039, 0x0003b, 0x00078, 0x0007a, 0x000f7, 0x000f9, 0x001f6, 0x001f9,
    0x003f4, 0x003f6, 0x003f8, 0x007f5, 0x007f4, 0x007f6, 0x007f7, 0x00ff5,
    0x00ff8, 0x01ff4, 0x01ff6, 0x01ff8, 0x03ff8, 0x03ff4, 0x0fff0, 0x07ff4,
    0x0fff6, 0x07ff5, 0x3ffe2, 0x7ffd9, 0x7ffda, 0x7ffdb, 0x7ffdc, 0x7ffdd,
    0x7ffde, 0x7ffd8, 0x7ffd2, 0x7ffd3, 0x7ffd4, 0x7ffd5, 0x7ffd6, 0x7fff2,
    0x7ffdf, 0x7ffe7, 0x7ffe8, 0x7ffe9, 0x7ffea, 0x7ffeb, 0x7ffe6, 0x7ffe0,
    0x7ffe1, 0x7ffe2, 0x7ffe3, 0x7ffe4, 0x7ffe5, 0x7ffd7, 0x7ffec, 0x7fff4,
    0x7fff3,
};
static const uint8_t kScalefactorBits[121] = {
    18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
    19, 19, 19, 18, 19, 18, 17, 17, 16, 17, 16, 16, 16, 16, 15, 15,
    14, 14, 14, 14, 14, 14, 13, 13, 12, 12, 12, 11, 12, 11, 10, 10,
    10, 9, 9, 8, 8, 8, 7, 6, 6, 5, 4, 3, 1, 4, 4, 5,
    6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 10, 11, 11, 11, 11, 12,
    12, 13, 13, 13, 14, 14, 16, 15, 16, 15, 18, 19, 19, 19, 19, 19,
    19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
    19, 19, 19, 19, 19, 19, 19, 19, 19,
};
static const uint16_t kCodes1[81] = {
    0x07f8, 0x01f1, 0x07fd, 0x03f5, 0x0068, 0x03f0, 0x07f7, 0x01ec,
    0x07f5, 0x03f1, 0x0072, 0x03f4, 0x0074, 0x0011, 0x0076, 0x01eb,
    0x006c, 0x03f6, 0x07fc, 0x01e1, 0x07f1, 0x01f0, 0x0061, 0x01f6,
    0x07f2, 0x01ea, 0x07fb, 0x01f2, 0x0069, 0x01ed, 0x0077, 0x0017,
    0x006f, 0x01e6, 0x0064, 0x01e5, 0x0067, 0x0015, 0x0062, 0x0012,
    0x0000, 0x0014, 0x0065, 0x0016, 0x006d, 0x01e9, 0x0063, 0x01e4,
    0x006b, 0x0013, 0x0071, 0x01e3, 0x0070, 0x01f3, 0x07fe, 0x01e7,
    0x07f3, 0x01ef, 0x0060, 0x01ee, 0x07f0, 0x01e2, 0x07fa, 0x03f3,
    0x006a, 0x01e8, 0x0075, 0x0010, 0x0073, 0x01f4, 0x006e, 0x03f7,
    0x07f6, 0x01e0, 0x07f9, 0x03f2, 0x0066, 0x01f5, 0x07ff, 0x01f7,
    0x07f4,
};
static const uint8_t kBits1[81] = {
    11, 9, 11, 10, 7, 10, 11, 9, 11, 10, 7, 10, 7, 5, 7, 9,
    7, 10, 11, 9, 11, 9, 7, 9, 11, 9, 11, 9, 7, 9, 7, 5,
    7, 9, 7, 9, 7, 5, 7, 5, 1, 5, 7, 5, 7, 9, 7, 9,
    7, 5, 7, 9, 7, 9, 11, 9, 11, 9, 7, 9, 11, 9, 11, 10,
    7, 9, 7, 5, 7, 9, 7, 10, 11, 9, 11, 10, 7, 9, 11, 9,
    11,
};
static const uint16_t kCodes2[81] = {
    0x01f3, 0x006f, 0x01fd, 0x00eb, 0x0023, 0x00ea, 0x01f7, 0x00e8,
    0x01fa, 0x00f2, 0x002d, 0x0070, 0x0020, 0x0006, 0x002b, 0x006e,
    0x0028, 0x00e9, 0x01f9, 0x0066, 0x00f8, 0x00e7, 0x001b, 0x00f1,
    0x01f4, 0x006b, 0x01f5, 0x00ec, 0x002a, 0x006c, 0x002c, 0x000a,
    0x0027, 0x0067, 0x001a, 0x00f5, 0x0024, 0x0008, 0x001f, 0x0009,
    0x0000, 0x0007, 0x001d, 0x000b, 0x0030, 0x00ef, 0x001c, 0x0064,
    0x001e, 0x000c, 0x0029, 0x00f3, 0x002f, 0x00f0, 0x01fc, 0x0071,
    0x01f2, 0x00f4, 0x0021, 0x00e6, 0x00f7, 0x0068, 0x01f8, 0x00ee,
    0x0022, 0x0065, 0x0031, 0x0002, 0x0026, 0x00ed, 0x0025, 0x006a,
    0x01fb, 0x0072, 0x01fe, 0x0069, 0x002e, 0x00f6, 0x01ff, 0x006d,
    0x01f6,
};
static const uint8_t kBits2[81] = {
    9, 7, 9, 8, 6, 8, 9, 8, 9, 8, 6, 7, 6, 5, 6, 7,
    6, 8, 9, 7, 8, 8, 6, 8, 9, 7, 9, 8, 6, 7, 6, 5,
    6, 7, 6, 8, 6, 5, 6, 5, 3, 5, 6, 5, 6, 8, 6, 7,
    6, 5, 6, 8, 6, 8, 9, 7, 9, 8, 6, 8, 8, 7, 9, 8,
    6, 7, 6, 4, 6, 8, 6, 7, 9, 7, 9, 7, 6, 8, 9, 7,
    9,
};
static const uint16_t kCodes3[81] = {
    0x0000, 0x0009, 0x00ef, 0x000b, 0x0019, 0x00f0, 0x01eb, 0x01e6,
    0x03f2, 0x000a, 0x0035, 0x01ef, 0x0034, 0x0037, 0x01e9, 0x01ed,
    0x01e7, 0x03f3, 0x01ee, 0x03ed, 0x1ffa, 0x01ec, 0x01f2, 0x07f9,
    0x07f8, 0x03f8, 0x0ff8, 0x0008, 0x0038, 0x03f6, 0x0036, 0x0075,
    0x03f1, 0x03eb, 0x03ec, 0x0ff4, 0x0018, 0x0076, 0x07f4, 0x0039,
    0x0074, 0x03ef, 0x01f3, 0x01f4, 0x07f6, 0x01e8, 0x03ea, 0x1ffc,
    0x00f2, 0x01f1, 0x0ffb, 0x03f5, 0x07f3, 0x0ffc, 0x00ee, 0x03f7,
    0x7ffe, 0x01f0, 0x07f5, 0x7ffd, 0x1ffb, 0x3ffa, 0xffff, 0x00f1,
    0x03f0, 0x3ffc, 0x01ea, 0x03ee, 0x3ffb, 0x0ff6, 0x0ffa, 0x7ffc,
    0x07f2, 0x0ff5, 0xfffe, 0x03f4, 0x07f7, 0x7ffb, 0x0ff7, 0x0ff9,
    0x7ffa,
};
static const uint8_t kBits3[81] = {
    1, 4, 8, 4, 5, 8, 9, 9, 10, 4, 6, 9, 6, 6, 9, 9,
    9, 10, 9, 10, 13, 9, 9, 11, 11, 10, 12, 4, 6, 10, 6, 7,
    10, 10, 10, 12, 5, 7, 11, 6, 7, 10, 9, 9, 11, 9, 10, 13,
    8, 9, 12, 10, 11, 12, 8, 10, 15, 9, 11, 15, 13, 14, 16, 8,
    10, 14, 9, 10, 14, 12, 12, 15, 11, 12, 16, 10, 11, 15, 12, 12,
    15,
};
static const uint16_t kCodes4[81] = {
    0x0007, 0x0016, 0x00f6, 0x0018, 0x0008, 0x00ef, 0x01ef, 0x00f3,
    0x07f8, 0x0019, 0x0017, 0x00ed, 0x0015, 0x0001, 0x00e2, 0x00f0,
    0x0070, 0x03f0, 0x01ee, 0x00f1, 0x07fa, 0x00ee, 0x00e4, 0x03f2,
    0x07f6, 0x03ef, 0x07fd, 0x0005, 0x0014, 0x00f2, 0x0009, 0x0004,
    0x00e5, 0x00f4, 0x00e8, 0x03f4, 0x0006, 0x0002, 0x00e7, 0x0003,
    0x0000, 0x006b, 0x00e3, 0x0069, 0x01f3, 0x00eb, 0x00e6, 0x03f6,
    0x006e, 0x006a, 0x01f4, 0x03ec, 0x01f0, 0x03f9, 0x00f5, 0x00ec,
    0x07fb, 0x00ea, 0x006f, 0x03f7, 0x07f9, 0x03f3, 0x0fff, 0x00e9,
    0x006d, 0x03f8, 0x006c, 0x0068, 0x01f5, 0x03ee, 0x01f2, 0x07f4,
    0x07f7, 0x03f1, 0x0ffe, 0x03ed, 0x01f1, 0x07f5, 0x07fe, 0x03f5,
    0x07fc,
};
static const uint8_t kBits4[81] = {
    4, 5, 8, 5, 4, 8, 9, 8, 11, 5, 5, 8, 5, 4, 8, 8,
    7, 10, 9, 8, 11, 8, 8, 10, 11, 10, 11, 4, 5, 8, 4, 4,
    8, 8, 8, 10, 4, 4, 8, 4, 4, 7, 8, 7, 9, 8, 8, 10,
    7, 7, 9, 10, 9, 10, 8, 8, 11, 8, 7, 10, 11, 10, 12, 8,
    7, 10, 7, 7, 9, 10, 9, 11, 11, 10, 12, 10, 9, 11, 11, 10,
    11,
};
static const uint16_t kCodes5[81] = {
    0x1fff, 0x0ff7, 0x07f4, 0x07e8, 0x03f1, 0x07ee, 0x07f9, 0x0ff8,
    0x1ffd, 0x0ffd, 0x07f1, 0x03e8, 0x01e8, 0x00f0, 0x01ec, 0x03ee,
    0x07f2, 0x0ffa, 0x0ff4, 0x03ef, 0x01f2, 0x00e8, 0x0070, 0x00ec,
    0x01f0, 0x03ea, 0x07f3, 0x07eb, 0x01eb, 0x00ea, 0x001a, 0x0008,
    0x0019, 0x00ee, 0x01ef, 0x07ed, 0x03f0, 0x00f2, 0x0073, 0x000b,
    0x0000, 0x000a, 0x0071, 0x00f3, 0x07e9, 0x07ef, 0x01ee, 0x00ef,
    0x0018, 0x0009, 0x001b, 0x00eb, 0x01e9, 0x07ec, 0x07f6, 0x03eb,
    0x01f3, 0x00ed, 0x0072, 0x00e9, 0x01f1, 0x03ed, 0x07f7, 0x0ff6,
    0x07f0, 0x03e9, 0x01ed, 0x00f1, 0x01ea, 0x03ec, 0x07f8, 0x0ff9,
    0x1ffc, 0x0ffc, 0x0ff5, 0x07ea, 0x03f3, 0x03f2, 0x07f5, 0x0ffb,
    0x1ffe,
};
static const uint8_t kBits5[81] = {
    13, 12, 11, 11, 10, 11, 11, 12, 13, 12, 11, 10, 9, 8, 9, 10,
    11, 12, 12, 10, 9, 8, 7, 8, 9, 10, 11, 11, 9, 8, 5, 4,
    5, 8, 9, 11, 10, 8, 7, 4, 1, 4, 7, 8, 11, 11, 9, 8,
    5, 4, 5, 8, 9, 11, 11, 10, 9, 8, 7, 8, 9, 10, 11, 12,
    11, 10, 9, 8, 9, 10, 11, 12, 13, 12, 12, 11, 10, 10, 11, 12,
    13,
};
static const uint16_t kCodes6[81] = {
    0x07fe, 0x03fd, 0x01f1, 0x01eb, 0x01f4, 0x01ea, 0x01f0, 0x03fc,
    0x07fd, 0x03f6, 0x01e5, 0x00ea, 0x006c, 0x0071, 0x0068, 0x00f0,
    0x01e6, 0x03f7, 0x01f3, 0x00ef, 0x0032, 0x0027, 0x0028, 0x0026,
    0x0031, 0x00eb, 0x01f7, 0x01e8, 0x006f, 0x002e, 0x0008, 0x0004,
    0x0006, 0x0029, 0x006b, 0x01ee, 0x01ef, 0x0072, 0x002d, 0x0002,
    0x0000, 0x0003, 0x002f, 0x0073, 0x01fa, 0x01e7, 0x006e, 0x002b,
    0x0007, 0x0001, 0x0005, 0x002c, 0x006d, 0x01ec, 0x01f9, 0x00ee,
    0x0030, 0x0024, 0x002a, 0x0025, 0x0033, 0x00ec, 0x01f2, 0x03f8,
    0x01e4, 0x00ed, 0x006a, 0x0070, 0x0069, 0x0074, 0x00f1, 0x03fa,
    0x07ff, 0x03f9, 0x01f6, 0x01ed, 0x01f8, 0x01e9, 0x01f5, 0x03fb,
    0x07fc,
};
static const uint8_t kBits6[81] = {
    11, 10, 9, 9, 9, 9, 9, 10, 11, 10, 9, 8, 7, 7, 7, 8,
    9, 10, 9, 8, 6, 6, 6, 6, 6, 8, 9, 9, 7, 6, 4, 4,
    4, 6, 7, 9, 9, 7, 6, 4, 4, 4, 6, 7, 9, 9, 7, 6,
    4, 4, 4, 6, 7, 9, 9, 8, 6, 6, 6, 6, 6, 8, 9, 10,
    9, 8, 7, 7, 7, 7, 8, 10, 11, 10, 9, 9, 9, 9, 9, 10,
    11,
};
static const uint16_t kCodes7[64] = {
    0x0000, 0x0005, 0x0037, 0x0074, 0x00f2, 0x01eb, 0x03ed, 0x07f7,
    0x0004, 0x000c, 0x0035, 0x0071, 0x00ec, 0x00ee, 0x01ee, 0x01f5,
    0x0036, 0x0034, 0x0072, 0x00ea, 0x00f1, 0x01e9, 0x01f3, 0x03f5,
    0x0073, 0x0070, 0x00eb, 0x00f0, 0x01f1, 0x01f0, 0x03ec, 0x03fa,
    0x00f3, 0x00ed, 0x01e8, 0x01ef, 0x03ef, 0x03f1, 0x03f9, 0x07fb,
    0x01ed, 0x00ef, 0x01ea, 0x01f2, 0x03f3, 0x03f8, 0x07f9, 0x07fc,
    0x03ee, 0x01ec, 0x01f4, 0x03f4, 0x03f7, 0x07f8, 0x0ffd, 0x0ffe,
    0x07f6, 0x03f0, 0x03f2, 0x03f6, 0x07fa, 0x07fd, 0x0ffc, 0x0fff,
};
static const uint8_t kBits7[64] = {
    1, 3, 6, 7, 8, 9, 10, 11, 3, 4, 6, 7, 8, 8, 9, 9,
    6, 6, 7, 8, 8, 9, 9, 10, 7, 7, 8, 8, 9, 9, 10, 10,
    8, 8, 9, 9, 10, 10, 10, 11, 9, 8, 9, 9, 10, 10, 11, 11,
    10, 9, 9, 10, 10, 11, 12, 12, 11, 10, 10, 10, 11, 11, 12, 12,
};
static const uint16_t kCodes8[64] = {
    0x000e, 0x0005, 0x0010, 0x0030, 0x006f, 0x00f1, 0x01fa, 0x03fe,
    0x0003, 0x0000, 0x0004, 0x0012, 0x002c, 0x006a, 0x0075, 0x00f8,
    0x000f, 0x0002, 0x0006, 0x0014, 0x002e, 0x0069, 0x0072, 0x00f5,
    0x002f, 0x0011, 0x0013, 0x002a, 0x0032, 0x006c, 0x00ec, 0x00fa,
    0x0071, 0x002b, 0x002d, 0x0031, 0x006d, 0x0070, 0x00f2, 0x01f9,
    0x00ef, 0x0068, 0x0033, 0x006b, 0x006e, 0x00ee, 0x00f9, 0x03fc,
    0x01f8, 0x0074, 0x0073, 0x00ed, 0x00f0, 0x00f6, 0x01f6, 0x01fd,
    0x03fd, 0x00f3, 0x00f4, 0x00f7, 0x01f7, 0x01fb, 0x01fc, 0x03ff,
};
static const uint8_t kBits8[64] = {
    5, 4, 5, 6, 7, 8, 9, 10, 4, 3, 4, 5, 6, 7, 7, 8,
    5, 4, 4, 5, 6, 7, 7, 8, 6, 5, 5, 6, 6, 7, 8, 8,
    7, 6, 6, 6, 7, 7, 8, 9, 8, 7, 6, 7, 7, 8, 8, 10,
    9, 7, 7, 8, 8, 8, 9, 9, 10, 8, 8, 8, 9, 9, 9, 10,
};
static const uint16_t kCodes9[169] = {
    0x0000, 0x0005, 0x0037, 0x00e7, 0x01de, 0x03ce, 0x03d9, 0x07c8,
    0x07cd, 0x0fc8, 0x0fdd, 0x1fe4, 0x1fec, 0x0004, 0x000c, 0x0035,
    0x0072, 0x00ea, 0x00ed, 0x01e2, 0x03d1, 0x03d3, 0x03e0, 0x07d8,
    0x0fcf, 0x0fd5, 0x0036, 0x0034, 0x0071, 0x00e8, 0x00ec, 0x01e1,
    0x03cf, 0x03dd, 0x03db, 0x07d0, 0x0fc7, 0x0fd4, 0x0fe4, 0x00e6,
    0x0070, 0x00e9, 0x01dd, 0x01e3, 0x03d2, 0x03dc, 0x07cc, 0x07ca,
    0x07de, 0x0fd8, 0x0fea, 0x1fdb, 0x01df, 0x00eb, 0x01dc, 0x01e6,
    0x03d5, 0x03de, 0x07cb, 0x07dd, 0x07dc, 0x0fcd, 0x0fe2, 0x0fe7,
    0x1fe1, 0x03d0, 0x01e0, 0x01e4, 0x03d6, 0x07c5, 0x07d1, 0x07db,
    0x0fd2, 0x07e0, 0x0fd9, 0x0feb, 0x1fe3, 0x1fe9, 0x07c4, 0x01e5,
    0x03d7, 0x07c6, 0x07cf, 0x07da, 0x0fcb, 0x0fda, 0x0fe3, 0x0fe9,
    0x1fe6, 0x1ff3, 0x1ff7, 0x07d3, 0x03d8, 0x03e1, 0x07d4, 0x07d9,
    0x0fd3, 0x0fde, 0x1fdd, 0x1fd9, 0x1fe2, 0x1fea, 0x1ff1, 0x1ff6,
    0x07d2, 0x03d4, 0x03da, 0x07c7, 0x07d7, 0x07e2, 0x0fce, 0x0fdb,
    0x1fd8, 0x1fee, 0x3ff0, 0x1ff4, 0x3ff2, 0x07e1, 0x03df, 0x07c9,
    0x07d6, 0x0fca, 0x0fd0, 0x0fe5, 0x0fe6, 0x1feb, 0x1fef, 0x3ff3,
    0x3ff4, 0x3ff5, 0x0fe0, 0x07ce, 0x07d5, 0x0fc6, 0x0fd1, 0x0fe1,
    0x1fe0, 0x1fe8, 0x1ff0, 0x3ff1, 0x3ff8, 0x3ff6, 0x7ffc, 0x0fe8,
    0x07df, 0x0fc9, 0x0fd7, 0x0fdc, 0x1fdc, 0x1fdf, 0x1fed, 0x1ff5,
    0x3ff9, 0x3ffb, 0x7ffd, 0x7ffe, 0x1fe7, 0x0fcc, 0x0fd6, 0x0fdf,
    0x1fde, 0x1fda, 0x1fe5, 0x1ff2, 0x3ffa, 0x3ff7, 0x3ffc, 0x3ffd,
    0x7fff,
};
static const uint8_t kBits9[169] = {
    1, 3, 6, 8, 9, 10, 10, 11, 11, 12, 12, 13, 13, 3, 4, 6,
    7, 8, 8, 9, 10, 10, 10, 11, 12, 12, 6, 6, 7, 8, 8, 9,
    10, 10, 10, 11, 12, 12, 12, 8, 7, 8, 9, 9, 10, 10, 11, 11,
    11, 12, 12, 13, 9, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12,
    13, 10, 9, 9, 10, 11, 11, 11, 12, 11, 12, 12, 13, 13, 11, 9,
    10, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 11, 10, 10, 11, 11,
    12, 12, 13, 13, 13, 13, 13, 13, 11, 10, 10, 11, 11, 11, 12, 12,
    13, 13, 14, 13, 14, 11, 10, 11, 11, 12, 12, 12, 12, 13, 13, 14,
    14, 14, 12, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 12,
    11, 12, 12, 12, 13, 13, 13, 13, 14, 14, 15, 15, 13, 12, 12, 12,
    13, 13, 13, 13, 14, 14, 14, 14, 15,
};
static const uint16_t kCodes10[169] = {
    0x0022, 0x0008, 0x001d, 0x0026, 0x005f, 0x00d3, 0x01cf, 0x03d0,
    0x03d7, 0x03ed, 0x07f0, 0x07f6, 0x0ffd, 0x0007, 0x0000, 0x0001,
    0x0009, 0x0020, 0x0054, 0x0060, 0x00d5, 0x00dc, 0x01d4, 0x03cd,
    0x03de, 0x07e7, 0x001c, 0x0002, 0x0006, 0x000c, 0x001e, 0x0028,
    0x005b, 0x00cd, 0x00d9, 0x01ce, 0x01dc, 0x03d9, 0x03f1, 0x0025,
    0x000b, 0x000a, 0x000d, 0x0024, 0x0057, 0x0061, 0x00cc, 0x00dd,
    0x01cc, 0x01de, 0x03d3, 0x03e7, 0x005d, 0x0021, 0x001f, 0x0023,
    0x0027, 0x0059, 0x0064, 0x00d8, 0x00df, 0x01d2, 0x01e2, 0x03dd,
    0x03ee, 0x00d1, 0x0055, 0x0029, 0x0056, 0x0058, 0x0062, 0x00ce,
    0x00e0, 0x00e2, 0x01da, 0x03d4, 0x03e3, 0x07eb, 0x01c9, 0x005e,
    0x005a, 0x005c, 0x0063, 0x00ca, 0x00da, 0x01c7, 0x01ca, 0x01e0,
    0x03db, 0x03e8, 0x07ec, 0x01e3, 0x00d2, 0x00cb, 0x00d0, 0x00d7,
    0x00db, 0x01c6, 0x01d5, 0x01d8, 0x03ca, 0x03da, 0x07ea, 0x07f1,
    0x01e1, 0x00d4, 0x00cf, 0x00d6, 0x00de, 0x00e1, 0x01d0, 0x01d6,
    0x03d1, 0x03d5, 0x03f2, 0x07ee, 0x07fb, 0x03e9, 0x01cd, 0x01c8,
    0x01cb, 0x01d1, 0x01d7, 0x01df, 0x03cf, 0x03e0, 0x03ef, 0x07e6,
    0x07f8, 0x0ffa, 0x03eb, 0x01dd, 0x01d3, 0x01d9, 0x01db, 0x03d2,
    0x03cc, 0x03dc, 0x03ea, 0x07ed, 0x07f3, 0x07f9, 0x0ff9, 0x07f2,
    0x03ce, 0x01e4, 0x03cb, 0x03d8, 0x03d6, 0x03e2, 0x03e5, 0x07e8,
    0x07f4, 0x07f5, 0x07f7, 0x0ffb, 0x07fa, 0x03ec, 0x03df, 0x03e1,
    0x03e4, 0x03e6, 0x03f0, 0x07e9, 0x07ef, 0x0ff8, 0x0ffe, 0x0ffc,
    0x0fff,
};
static const uint8_t kBits10[169] = {
    6, 5, 6, 6, 7, 8, 9, 10, 10, 10, 11, 11, 12, 5, 4, 4,
    5, 6, 7, 7, 8, 8, 9, 10, 10, 11, 6, 4, 5, 5, 6, 6,
    7, 8, 8, 9, 9, 10, 10, 6, 5, 5, 5, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 7, 6, 6, 6, 6, 7, 7, 8, 8, 9, 9, 10,
    10, 8, 7, 6, 7, 7, 7, 8, 8, 8, 9, 10, 10, 11, 9, 7,
    7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 9, 8, 8, 8, 8,
    8, 9, 9, 9, 10, 10, 11, 11, 9, 8, 8, 8, 8, 8, 9, 9,
    10, 10, 10, 11, 11, 10, 9, 9, 9, 9, 9, 9, 10, 10, 10, 11,
    11, 12, 10, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 12, 11,
    10, 9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 12, 11, 10, 10, 10,
    10, 10, 10, 11, 11, 12, 12, 12, 12,
};
static const uint16_t kCodes11[289] = {
    0x0000, 0x0006, 0x0019, 0x003d, 0x009c, 0x00c6, 0x01a7, 0x0390,
    0x03c2, 0x03df, 0x07e6, 0x07f3, 0x0ffb, 0x07ec, 0x0ffa, 0x0ffe,
    0x038e, 0x0005, 0x0001, 0x0008, 0x0014, 0x0037, 0x0042, 0x0092,
    0x00af, 0x0191, 0x01a5, 0x01b5, 0x039e, 0x03c0, 0x03a2, 0x03cd,
    0x07d6, 0x00ae, 0x0017, 0x0007, 0x0009, 0x0018, 0x0039, 0x0040,
    0x008e, 0x00a3, 0x00b8, 0x0199, 0x01ac, 0x01c1, 0x03b1, 0x0396,
    0x03be, 0x03ca, 0x009d, 0x003c, 0x0015, 0x0016, 0x001a, 0x003b,
    0x0044, 0x0091, 0x00a5, 0x00be, 0x0196, 0x01ae, 0x01b9, 0x03a1,
    0x0391, 0x03a5, 0x03d5, 0x0094, 0x009a, 0x0036, 0x0038, 0x003a,
    0x0041, 0x008c, 0x009b, 0x00b0, 0x00c3, 0x019e, 0x01ab, 0x01bc,
    0x039f, 0x038f, 0x03a9, 0x03cf, 0x0093, 0x00bf, 0x003e, 0x003f,
    0x0043, 0x0045, 0x009e, 0x00a7, 0x00b9, 0x0194, 0x01a2, 0x01ba,
    0x01c3, 0x03a6, 0x03a7, 0x03bb, 0x03d4, 0x009f, 0x01a0, 0x008f,
    0x008d, 0x0090, 0x0098, 0x00a6, 0x00b6, 0x00c4, 0x019f, 0x01af,
    0x01bf, 0x0399, 0x03bf, 0x03b4, 0x03c9, 0x03e7, 0x00a8, 0x01b6,
    0x00ab, 0x00a4, 0x00aa, 0x00b2, 0x00c2, 0x00c5, 0x0198, 0x01a4,
    0x01b8, 0x038c, 0x03a4, 0x03c4, 0x03c6, 0x03dd, 0x03e8, 0x00ad,
    0x03af, 0x0192, 0x00bd, 0x00bc, 0x018e, 0x0197, 0x019a, 0x01a3,
    0x01b1, 0x038d, 0x0398, 0x03b7, 0x03d3, 0x03d1, 0x03db, 0x07dd,
    0x00b4, 0x03de, 0x01a9, 0x019b, 0x019c, 0x01a1, 0x01aa, 0x01ad,
    0x01b3, 0x038b, 0x03b2, 0x03b8, 0x03ce, 0x03e1, 0x03e0, 0x07d2,
    0x07e5, 0x00b7, 0x07e3, 0x01bb, 0x01a8, 0x01a6, 0x01b0, 0x01b2,
    0x01b7, 0x039b, 0x039a, 0x03ba, 0x03b5, 0x03d6, 0x07d7, 0x03e4,
    0x07d8, 0x07ea, 0x00ba, 0x07e8, 0x03a0, 0x01bd, 0x01b4, 0x038a,
    0x01c4, 0x0392, 0x03aa, 0x03b0, 0x03bc, 0x03d7, 0x07d4, 0x07dc,
    0x07db, 0x07d5, 0x07f0, 0x00c1, 0x07fb, 0x03c8, 0x03a3, 0x0395,
    0x039d, 0x03ac, 0x03ae, 0x03c5, 0x03d8, 0x03e2, 0x03e6, 0x07e4,
    0x07e7, 0x07e0, 0x07e9, 0x07f7, 0x0190, 0x07f2, 0x0393, 0x01be,
    0x01c0, 0x0394, 0x0397, 0x03ad, 0x03c3, 0x03c1, 0x03d2, 0x07da,
    0x07d9, 0x07df, 0x07eb, 0x07f4, 0x07fa, 0x0195, 0x07f8, 0x03bd,
    0x039c, 0x03ab, 0x03a8, 0x03b3, 0x03b9, 0x03d0, 0x03e3, 0x03e5,
    0x07e2, 0x07de, 0x07ed, 0x07f1, 0x07f9, 0x07fc, 0x0193, 0x0ffd,
    0x03dc, 0x03b6, 0x03c7, 0x03cc, 0x03cb, 0x03d9, 0x03da, 0x07d3,
    0x07e1, 0x07ee, 0x07ef, 0x07f5, 0x07f6, 0x0ffc, 0x0fff, 0x019d,
    0x01c2, 0x00b5, 0x00a1, 0x0096, 0x0097, 0x0095, 0x0099, 0x00a0,
    0x00a2, 0x00ac, 0x00a9, 0x00b1, 0x00b3, 0x00bb, 0x00c0, 0x018f,
    0x0004,
};
static const uint8_t kBits11[289] = {
    4, 5, 6, 7, 8, 8, 9, 10, 10, 10, 11, 11, 12, 11, 12, 12,
    10, 5, 4, 5, 6, 7, 7, 8, 8, 9, 9, 9, 10, 10, 10, 10,
    11, 8, 6, 5, 5, 6, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10,
    10, 10, 8, 7, 6, 6, 6, 7, 7, 8, 8, 8, 9, 9, 9, 10,
    10, 10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9,
    10, 10, 10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 9, 9, 9,
    9, 10, 10, 10, 10, 8, 9, 8, 8, 8, 8, 8, 8, 8, 9, 9,
    9, 10, 10, 10, 10, 10, 8, 9, 8, 8, 8, 8, 8, 8, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 8, 10, 9, 8, 8, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 8, 10, 9, 9, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 11, 8, 11, 9, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 11, 10, 11, 11, 8, 11, 10, 9, 9, 10,
    9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 8, 11, 10, 10, 10,
    10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 9, 11, 10, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 9, 11, 10,
    10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 9, 12,
    10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 12, 12, 9,
    9, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 9,
    5,
};
static const uint16_t kSwb1024_96[42] = {
    0, 4, 8, 12, 16, 20, 24, 28,
    32, 36, 40, 44, 48, 52, 56, 64,
    72, 80, 88, 96, 108, 120, 132, 144,
    156, 172, 188, 212, 240, 276, 320, 384,
    448, 512, 576, 640, 704, 768, 832, 896,
    960, 1024,
};
static const uint16_t kSwb1024_64[48] = {
    0, 4, 8, 12, 16, 20, 24, 28,
    32, 36, 40, 44, 48, 52, 56, 64,
    72, 80, 88, 100, 112, 124, 140, 156,
    172, 192, 216, 240, 268, 304, 344, 384,
    424, 464, 504, 544, 584, 624, 664, 704,
    744, 784, 824, 864, 904, 944, 984, 1024,
};
static const uint16_t kSwb1024_48[50] = {
    0, 4, 8, 12, 16, 20, 24, 28,
    32, 36, 40, 48, 56, 64, 72, 80,
    88, 96, 108, 120, 132, 144, 160, 176,
    196, 216, 240, 264, 292, 320, 352, 384,
    416, 448, 480, 512, 544, 576, 608, 640,
    672, 704, 736, 768, 800, 832, 864, 896,
    928, 1024,
};
static const uint16_t kSwb1024_32[52] = {
    0, 4, 8, 12, 16, 20, 24, 28,
    32, 36, 40, 48, 56, 64, 72, 80,
    88, 96, 108, 120, 132, 144, 160, 176,
    196, 216, 240, 264, 292, 320, 352, 384,
    416, 448, 480, 512, 544, 576, 608, 640,
    672, 704, 736, 768, 800, 832, 864, 896,
    928, 960, 992, 1024,
};
static const uint16_t kSwb1024_24[48] = {
    0, 4, 8, 12, 16, 20, 24, 28,
    32, 36, 40, 44, 52, 60, 68, 76,
    84, 92, 100, 108, 116, 124, 136, 148,
    160, 172, 188, 204, 220, 240, 260, 284,
    308, 336, 364, 396, 432, 468, 508, 552,
    600, 652, 704, 768, 832, 896, 960, 1024,
};
static const uint16_t kSwb1024_16[44] = {
    0, 8, 16, 24, 32, 40, 48, 56,
    64, 72, 80, 88, 100, 112, 124, 136,
    148, 160, 172, 184, 196, 212, 228, 244,
    260, 280, 300, 320, 344, 368, 396, 424,
    456, 492, 532, 572, 616, 664, 716, 772,
    832, 896, 960, 1024,
};
static const uint16_t kSwb1024_8[41] = {
    0, 12, 24, 36, 48, 60, 72, 84,
    96, 108, 120, 132, 144, 156, 172, 188,
    204, 220, 236, 252, 268, 288, 308, 328,
    348, 372, 396, 420, 448, 476, 508, 544,
    580, 620, 664, 712, 764, 820, 880, 944,
    1024,
};
static const uint16_t kSwb128_96[13] = {
    0, 4, 8, 12, 16, 20, 24, 32, 40, 48, 64, 92, 128,
};
static const uint16_t kSwb128_48[15] = {
    0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 128,
};
static const uint16_t kSwb128_24[16] = {
    0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 64, 76, 92, 108, 128,
};
static const uint16_t kSwb128_16[16] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 60, 72, 88, 108, 128,
};
static const uint16_t kSwb128_8[16] = {
    0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 60, 72, 88, 108, 128,
};
// clang-format on

static const int kSampleRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
static const uint8_t kNumSwb1024[13] = {41, 41, 47, 49, 49, 51, 47, 47, 43, 43, 43, 40, 40};
static const uint8_t kNumSwb128[13] = {12, 12, 12, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15};
static const uint8_t kTnsMaxBands1024[13] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39};
static const uint8_t kTnsMaxBands128[13] = {9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14};
static const uint16_t *const kSwb1024[13] = {kSwb1024_96, kSwb1024_96, kSwb1024_64, kSwb1024_48, kSwb1024_48, kSwb1024_32, kSwb1024_24,
                                      kSwb1024_24, kSwb1024_16, kSwb1024_16, kSwb1024_16, kSwb1024_8,  kSwb1024_8};
static const uint16_t *const kSwb128[13] = {kSwb128_96, kSwb128_96, kSwb128_96, kSwb128_48, kSwb128_48, kSwb128_48, kSwb128_24,
                                     kSwb128_24, kSwb128_16, kSwb128_16, kSwb128_16, kSwb128_8,  kSwb128_8};

// Band types (section codebooks) with a meaning beyond "Huffman codebook n".
enum {
    kZeroHcb = 0,
    kEscHcb = 11,
    kNoiseHcb = 13,
    kIntensityHcb2 = 14,  // out of phase
    kIntensityHcb = 15,   // in phase
};

enum { kOnlyLong = 0, kLongStart = 1, kEightShort = 2, kLongStop = 3 };

// --- Bit reading ---------------------------------------------------------------

// MSB-first reader over one access unit. Reading past the end yields zero
// bits and leaves br_overrun() true, which decode reports as an error.
typedef struct BitReader {
    const uint8_t *data;
    size_t size, bits, pos;
} BitReader;

static BitReader br_make(const uint8_t *data, size_t len) {
    BitReader br = {data, len, len * 8, 0};
    return br;
}

static uint32_t br_peek(const BitReader *br, int n) {
    if (n == 0) return 0;
    const size_t byte = br->pos >> 3;
    uint64_t v = 0;
    if (byte + 8 <= br->size) {
        for (int i = 0; i < 8; ++i) v = (v << 8) | br->data[byte + (size_t)i];
    } else {
        for (size_t i = 0; i < 8; ++i) v = (v << 8) | (byte + i < br->size ? br->data[byte + i] : 0u);
    }
    const int shift = 64 - (int)(br->pos & 7) - n;
    return (uint32_t)((v >> shift) & (((uint64_t)1 << n) - 1));
}

static uint32_t br_read(BitReader *br, int n) {
    const uint32_t v = br_peek(br, n);
    br->pos += (size_t)n;
    return v;
}

static bool br_bit(BitReader *br) { return br_read(br, 1) != 0; }
static void br_skip(BitReader *br, size_t n) { br->pos += n; }
static void br_byte_align(BitReader *br) { br->pos = (br->pos + 7) & ~(size_t)7; }
static bool br_overrun(const BitReader *br) { return br->pos > br->bits; }
static size_t br_left(const BitReader *br) { return br->pos >= br->bits ? 0 : br->bits - br->pos; }

// --- Huffman decoding ------------------------------------------------------------

// A two-level lookup table: the first VLC_PRIMARY_BITS of the stream index
// the primary table; a longer code's entry there points at a subtable
// indexed by the bits that follow.
#define VLC_PRIMARY_BITS 9

typedef struct VlcEntry {
    int32_t value;  // symbol, or a subtable's offset when len == 0
    int8_t len;
    int8_t sub_bits;
} VlcEntry;

typedef struct Vlc {
    VlcEntry *table;
    size_t size;
} Vlc;

static void vlc_set(VlcEntry *e, int32_t value, int8_t len, int8_t sub_bits) {
    e->value = value;
    e->len = len;
    e->sub_bits = sub_bits;
}

// `codes` holds `count` codes of `code_size` bytes (2 or 4) each.
static void vlc_build(Vlc *vlc, const void *codes, int code_size, const uint8_t *bits, int count) {
    const size_t primary = (size_t)1 << VLC_PRIMARY_BITS;
    int max_len[1 << VLC_PRIMARY_BITS] = {0};
#define CODE_AT(i) (code_size == 4 ? ((const uint32_t *)codes)[i] : (uint32_t)((const uint16_t *)codes)[i])
    for (int i = 0; i < count; ++i) {
        const int len = bits[i];
        if (len > VLC_PRIMARY_BITS) {
            const uint32_t prefix = CODE_AT(i) >> (len - VLC_PRIMARY_BITS);
            if (len > max_len[prefix]) max_len[prefix] = len;
        }
    }
    size_t total = primary;
    for (size_t prefix = 0; prefix < primary; ++prefix)
        if (max_len[prefix] != 0) total += (size_t)1 << (max_len[prefix] - VLC_PRIMARY_BITS);
    vlc->table = (VlcEntry *)xmalloc(xmul(total, sizeof *vlc->table));
    vlc->size = total;
    for (size_t i = 0; i < total; i++) vlc_set(&vlc->table[i], -1, 0, 0);
    for (int i = 0; i < count; ++i) {
        const int len = bits[i];
        if (len > VLC_PRIMARY_BITS) continue;
        const uint32_t first = CODE_AT(i) << (VLC_PRIMARY_BITS - len);
        for (uint32_t j = 0; j < (1u << (VLC_PRIMARY_BITS - len)); ++j) vlc_set(&vlc->table[first + j], i, (int8_t)len, 0);
    }
    size_t next = primary;
    for (size_t prefix = 0; prefix < primary; ++prefix) {
        if (max_len[prefix] == 0) continue;
        const int sub = max_len[prefix] - VLC_PRIMARY_BITS;
        vlc_set(&vlc->table[prefix], (int32_t)next, 0, (int8_t)sub);
        next += (size_t)1 << sub;
    }
    for (int i = 0; i < count; ++i) {
        const int len = bits[i];
        if (len <= VLC_PRIMARY_BITS) continue;
        const uint32_t code = CODE_AT(i);
        const VlcEntry head = vlc->table[code >> (len - VLC_PRIMARY_BITS)];
        const int rest = len - VLC_PRIMARY_BITS;
        const uint32_t first = (uint32_t)head.value + ((code & ((1u << rest) - 1u)) << (head.sub_bits - rest));
        for (uint32_t j = 0; j < (1u << (head.sub_bits - rest)); ++j) vlc_set(&vlc->table[first + j], i, (int8_t)len, 0);
    }
#undef CODE_AT
}

// The next symbol, or -1 for bits that are no code.
static int vlc_decode(const Vlc *vlc, BitReader *br) {
    const VlcEntry *e = &vlc->table[br_peek(br, VLC_PRIMARY_BITS)];
    if (e->len > 0) {
        br_skip(br, (size_t)e->len);
        return e->value;
    }
    if (e->sub_bits == 0) return -1;
    const uint32_t rest = br_peek(br, VLC_PRIMARY_BITS + e->sub_bits) & ((1u << e->sub_bits) - 1u);
    const VlcEntry *s = &vlc->table[(size_t)e->value + rest];
    if (s->len <= 0) return -1;
    br_skip(br, (size_t)s->len);
    return s->value;
}

// --- Filterbank ------------------------------------------------------------------

typedef struct Cplx {
    float re, im;
} Cplx;

static Cplx cmul(Cplx a, Cplx b) {
    Cplx r;
    r.re = a.re * b.re - a.im * b.im;
    r.im = a.re * b.im + a.im * b.re;
    return r;
}

static Cplx polar1(float theta) {
    Cplx r = {cosf(theta), sinf(theta)};
    return r;
}

// One fixed-size radix-2 complex FFT (forward, e^{-2 pi i nk/N}): its
// twiddles and bit-reversal permutation.
typedef struct Fft {
    int n;
    Cplx *twiddle;  // n / 2
    int *rev;       // n
} Fft;

static void fft_init(Fft *f, int n) {
    f->n = n;
    f->twiddle = (Cplx *)xmalloc(xmul((size_t)(n / 2), sizeof *f->twiddle));
    f->rev = (int *)xmalloc(xmul((size_t)n, sizeof *f->rev));
    for (int k = 0; k < n / 2; ++k) f->twiddle[k] = polar1((float)(-2.0 * AAC_PI * k / n));
    int bits = 0;
    while ((1 << bits) < n) ++bits;
    for (int i = 0; i < n; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b)
            if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        f->rev[i] = r;
    }
}

static void fft_run(const Fft *f, Cplx *x) {
    const int n = f->n;
    for (int i = 0; i < n; ++i) {
        const int r = f->rev[i];
        if (r > i) {
            const Cplx t = x[i];
            x[i] = x[r];
            x[r] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const int half = len / 2, step = n / len;
        for (int i = 0; i < n; i += len) {
            for (int j = 0; j < half; ++j) {
                const Cplx t = cmul(x[i + j + half], f->twiddle[j * step]);
                x[i + j + half].re = x[i + j].re - t.re;
                x[i + j + half].im = x[i + j].im - t.im;
                x[i + j].re += t.re;
                x[i + j].im += t.im;
            }
        }
    }
}

// IMDCT of window length N (2048 or 256) from N/2 coefficients, including
// the standard's 2/N scale: a DCT-IV of size M = N/2 through an M/2-point
// FFT, then unfolded into N samples by the DCT-IV's symmetries. The tables
// are shared; the scratch belongs to the decoder.
typedef struct Imdct {
    int n, m;
    Fft fft;
    Cplx *pre;  // n / 4
} Imdct;

static void imdct_init(Imdct *t, int n) {
    t->n = n;
    t->m = n / 2;
    fft_init(&t->fft, n / 4);
    t->pre = (Cplx *)xmalloc(xmul((size_t)(n / 4), sizeof *t->pre));
    for (int j = 0; j < t->m / 2; ++j) t->pre[j] = polar1((float)(-AAC_PI * (j + 0.125) / t->m));
}

// `buf` holds n/4 complex values, `dct` n/2 floats.
static void imdct_run(const Imdct *t, const float *in, float *out, Cplx *buf, float *dct) {
    const int m = t->m, q = m / 2;
    for (int j = 0; j < q; ++j) {
        const Cplx v = {in[2 * j], in[m - 1 - 2 * j]};
        buf[j] = cmul(v, t->pre[j]);
    }
    fft_run(&t->fft, buf);
    for (int k = 0; k < q; ++k) {
        const Cplx s = cmul(buf[k], t->pre[k]);
        dct[2 * k] = s.re;
        dct[m - 1 - 2 * k] = -s.im;
    }
    // y[n] = c(n + M/2), c being the DCT-IV extended by c(2M-1-m) = -c(m)
    // and c(m+2M) = -c(m).
    const float scale = 2.0f / (float)t->n;
    const int half = m / 2;
    for (int k = 0; k < half; ++k) out[k] = dct[k + half] * scale;
    for (int k = half; k < half + m; ++k) out[k] = -dct[2 * m - 1 - (k + half)] * scale;
    for (int k = half + m; k < t->n; ++k) out[k] = -dct[k + half - 2 * m] * scale;
}

// Zeroth-order modified Bessel function of the first kind, for the KBD window.
static double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 64; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-12) break;
    }
    return sum;
}

// The rising half (N/2 values) of a KBD window of length N, into `out`.
static void kbd_rise(int n, double alpha, float *out) {
    const int half = n / 2;
    double *w = (double *)xmalloc(xmul((size_t)(half + 1), sizeof *w));
    double total = 0.0;
    for (int k = 0; k <= half; ++k) {
        const double r = (k - n / 4.0) / (n / 4.0);
        const double under = 1.0 - r * r;
        w[k] = bessel_i0(AAC_PI * alpha * sqrt(under > 0.0 ? under : 0.0));
        total += w[k];
    }
    double acc = 0.0;
    for (int k = 0; k < half; ++k) {
        acc += w[k];
        out[k] = (float)sqrt(acc / total);
    }
    free(w);
}

static void sine_rise(int n, float *out) {
    for (int k = 0; k < n / 2; ++k) out[k] = (float)sin(AAC_PI / n * (k + 0.5));
}

// Everything built once and shared by every decoder.
static struct {
    Vlc scalefactor;
    Vlc spectral[11];
    float pow43[8192];  // |q|^(4/3)
    float gain[256];    // 2^(0.25 * (sf - 100))
    float long_rise[2][1024], short_rise[2][128];  // [shape]: 0 sine, 1 KBD
    Imdct long_imdct, short_imdct;
} g_tab;
static Once g_tab_once = ONCE_INIT;

static const uint16_t *const kCodes[11] = {kCodes1, kCodes2, kCodes3, kCodes4, kCodes5, kCodes6,
                                           kCodes7, kCodes8, kCodes9, kCodes10, kCodes11};
static const uint8_t *const kBits[11] = {kBits1, kBits2, kBits3, kBits4, kBits5, kBits6, kBits7, kBits8, kBits9, kBits10, kBits11};
static const int kBookSizes[11] = {81, 81, 81, 81, 81, 81, 64, 64, 169, 169, 289};

static void build_tables(void) {
    vlc_build(&g_tab.scalefactor, kScalefactorCode, 4, kScalefactorBits, 121);
    for (int i = 0; i < 11; ++i) vlc_build(&g_tab.spectral[i], kCodes[i], 2, kBits[i], kBookSizes[i]);
    for (size_t i = 0; i < 8192; ++i) g_tab.pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (size_t i = 0; i < 256; ++i) g_tab.gain[i] = (float)pow(2.0, 0.25 * ((double)i - 100.0));
    sine_rise(2048, g_tab.long_rise[0]);
    kbd_rise(2048, 4.0, g_tab.long_rise[1]);
    sine_rise(256, g_tab.short_rise[0]);
    kbd_rise(256, 6.0, g_tab.short_rise[1]);
    imdct_init(&g_tab.long_imdct, 2048);
    imdct_init(&g_tab.short_imdct, 256);
}

// --- Decoder state ---------------------------------------------------------------

typedef struct IcsInfo {
    int window_sequence;  // 0 long, 1 long start, 2 eight short, 3 long stop
    int window_shape;     // 0 sine, 1 KBD
    int max_sfb;
    int num_windows;
    int num_window_groups;
    int window_group_length[8];
    int num_swb;
    const uint16_t *swb_offset;  // num_swb + 1 entries
} IcsInfo;

typedef struct TnsFilter {
    int length, order;
    bool direction;
    float lpc[32];  // a[1..order]
} TnsFilter;

typedef struct Channel {
    IcsInfo ics;
    int global_gain;
    uint8_t band_type[8 * 64];  // [group * 64 + sfb]
    int sf[8 * 64];             // scalefactor / intensity position / noise energy
    bool tns_present;
    int tns_n_filt[8];
    TnsFilter tns[8][4];
    float spec[1024];  // window-major: [window * 128 + k] for short windows
    float overlap[1024];
    int prev_window_shape;
} Channel;

struct AacDecoder {
    int sample_rate;
    int sample_rate_index;
    int channels;
    Channel ch[2];
    Channel lfe;  // parsed and dropped
    uint32_t noise_seed;
    // Filterbank scratch.
    float buf[2048 + 256];
    Cplx imdct_buf[512];
    float imdct_dct[1024];
};

AacDecoder *aac_decoder_new(void) {
    once_run(&g_tab_once, build_tables);
    AacDecoder *d = (AacDecoder *)xcalloc(1, sizeof *d);
    d->sample_rate_index = -1;
    d->noise_seed = 0x1f2e3d4cu;
    for (int c = 0; c < 2; c++) {
        d->ch[c].ics.num_windows = 1;
        d->ch[c].ics.num_window_groups = 1;
    }
    return d;
}

void aac_decoder_free(AacDecoder *d) { free(d); }

int aac_decoder_sample_rate(const AacDecoder *d) { return d->sample_rate; }
int aac_decoder_channels(const AacDecoder *d) { return d->channels; }

// --- Syntax ----------------------------------------------------------------------

static bool fail(Str *error, const char *why) {
    if (error) str_set(error, sv_from_cstr(why));
    return false;
}

static bool read_ics_info(BitReader *br, int sr_index, IcsInfo *ics, Str *error) {
    br_skip(br, 1);  // ics_reserved_bit
    ics->window_sequence = (int)br_read(br, 2);
    ics->window_shape = (int)br_read(br, 1);
    memset(ics->window_group_length, 0, sizeof ics->window_group_length);
    if (ics->window_sequence == kEightShort) {
        ics->max_sfb = (int)br_read(br, 4);
        const uint32_t grouping = br_read(br, 7);
        ics->num_windows = 8;
        ics->num_window_groups = 1;
        ics->window_group_length[0] = 1;
        for (int i = 0; i < 7; ++i) {
            if (grouping & (1u << (6 - i))) {
                ++ics->window_group_length[ics->num_window_groups - 1];
            } else {
                ics->window_group_length[ics->num_window_groups] = 1;
                ++ics->num_window_groups;
            }
        }
        ics->num_swb = kNumSwb128[sr_index];
        ics->swb_offset = kSwb128[sr_index];
    } else {
        ics->max_sfb = (int)br_read(br, 6);
        ics->num_windows = 1;
        ics->num_window_groups = 1;
        ics->window_group_length[0] = 1;
        ics->num_swb = kNumSwb1024[sr_index];
        ics->swb_offset = kSwb1024[sr_index];
        if (br_bit(br)) return fail(error, "AAC: predictor data (AAC Main) in an LC stream");
    }
    if (ics->max_sfb > ics->num_swb) return fail(error, "AAC: max_sfb beyond the scalefactor bands");
    return true;
}

// Escape sequence of codebook 11: N ones, a zero, then an (N+4)-bit word.
static int read_escape(BitReader *br) {
    int n = 0;
    while (br_bit(br)) {
        if (++n > 8) return -1;
    }
    return (int)((1u << (n + 4)) | br_read(br, n + 4));
}

static void skip_program_config(BitReader *br) {
    br_skip(br, 4 + 2 + 4);  // element_instance_tag, object_type, sampling_frequency_index
    const int front = (int)br_read(br, 4), side = (int)br_read(br, 4), back = (int)br_read(br, 4);
    const int lfe = (int)br_read(br, 2), assoc = (int)br_read(br, 3), cc = (int)br_read(br, 4);
    if (br_bit(br)) br_skip(br, 4);  // mono mixdown
    if (br_bit(br)) br_skip(br, 4);  // stereo mixdown
    if (br_bit(br)) br_skip(br, 3);  // matrix mixdown
    br_skip(br, (size_t)((front + side + back) * 5 + lfe * 4 + assoc * 4 + cc * 5));
    br_byte_align(br);
    br_skip(br, (size_t)br_read(br, 8) * 8);  // comment field
}

static int read_object_type(BitReader *br) {
    int t = (int)br_read(br, 5);
    if (t == 31) t = 32 + (int)br_read(br, 6);
    return t;
}

static int read_rate_index(BitReader *br, int *explicit_rate) {
    const int index = (int)br_read(br, 4);
    if (index == 15) *explicit_rate = (int)br_read(br, 24);
    return index;
}

bool aac_decoder_configure(AacDecoder *d, const uint8_t *asc, size_t len, Str *error) {
    d->sample_rate = d->channels = 0;
    d->sample_rate_index = -1;
    BitReader br = br_make(asc, len);
    int aot = read_object_type(&br);
    int explicit_rate = 0;
    const int index = read_rate_index(&br, &explicit_rate);
    const int config = (int)br_read(&br, 4);
    if (aot == 5 || aot == 29) {
        // Explicit SBR (and PS): the extension's rate, then the core's object type.
        int ext_rate = 0;
        read_rate_index(&br, &ext_rate);
        aot = read_object_type(&br);
    }
    if (br_overrun(&br)) return fail(error, "AAC: truncated AudioSpecificConfig");
    if (aot != 2) {
        if (error) {
            str_clear(error);
            str_appendf(error, "AAC: unsupported audio object type %d (only AAC-LC is)", aot);
        }
        return false;
    }
    if (br_bit(&br)) return fail(error, "AAC: 960-sample frames are not supported");
    if (br_bit(&br)) br_skip(&br, 14);  // dependsOnCoreCoder: coreCoderDelay
    br_skip(&br, 1);                    // extensionFlag
    if (config != 1 && config != 2) {
        if (error) {
            str_clear(error);
            str_appendf(error, "AAC: unsupported channel configuration %d (only mono and stereo are)", config);
        }
        return false;
    }
    int sr_index = index;
    if (index == 15) {
        // An explicit rate: the nearest standard one picks the band tables.
        sr_index = 0;
        for (int i = 1; i < 13; ++i)
            if (abs(kSampleRates[i] - explicit_rate) < abs(kSampleRates[sr_index] - explicit_rate)) sr_index = i;
    } else if (index > 12) {
        return fail(error, "AAC: invalid sampling frequency index");
    }
    d->sample_rate_index = sr_index;
    d->sample_rate = index == 15 ? explicit_rate : kSampleRates[index];
    d->channels = config;
    aac_decoder_reset(d);
    return true;
}

void aac_decoder_reset(AacDecoder *d) {
    for (int c = 0; c < 2; c++) {
        memset(d->ch[c].overlap, 0, sizeof d->ch[c].overlap);
        d->ch[c].prev_window_shape = 0;
    }
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static bool decode_ics(AacDecoder *d, BitReader *br, Channel *ch, bool common_window, Str *error) {
    ch->global_gain = (int)br_read(br, 8);
    if (!common_window && !read_ics_info(br, d->sample_rate_index, &ch->ics, error)) return false;
    const IcsInfo *ics = &ch->ics;
    const bool is_long = ics->window_sequence != kEightShort;

    // Section data: the codebook of every scalefactor band.
    const int sect_bits = is_long ? 5 : 3;
    const int sect_esc = (1 << sect_bits) - 1;
    for (int g = 0; g < ics->num_window_groups; ++g) {
        int k = 0;
        while (k < ics->max_sfb) {
            const int cb = (int)br_read(br, 4);
            if (cb == 12) return fail(error, "AAC: reserved section codebook");
            int len = 0, incr;
            while ((incr = (int)br_read(br, sect_bits)) == sect_esc) {
                len += sect_esc;
                if (br_overrun(br)) return fail(error, "AAC: truncated section data");
            }
            len += incr;
            if (k + len > ics->max_sfb) return fail(error, "AAC: section beyond max_sfb");
            if (br_overrun(br)) return fail(error, "AAC: truncated section data");
            for (int i = 0; i < len; ++i) ch->band_type[g * 64 + k + i] = (uint8_t)cb;
            k += len;
        }
    }

    // Scalefactors, intensity positions and noise energies, each its own
    // differential chain.
    int sf = ch->global_gain, is_pos = 0, noise = ch->global_gain - 90;
    bool first_noise = true;
    for (int g = 0; g < ics->num_window_groups; ++g) {
        for (int b = 0; b < ics->max_sfb; ++b) {
            const size_t idx = (size_t)(g * 64 + b);
            const int cb = ch->band_type[idx];
            if (cb == kZeroHcb) {
                ch->sf[idx] = 0;
                continue;
            }
            if (cb == kNoiseHcb && first_noise) {
                first_noise = false;
                noise += (int)br_read(br, 9) - 256;
                ch->sf[idx] = noise;
                continue;
            }
            const int delta = vlc_decode(&g_tab.scalefactor, br);
            if (delta < 0) return fail(error, "AAC: invalid scalefactor code");
            if (cb == kIntensityHcb || cb == kIntensityHcb2) {
                is_pos += delta - 60;
                ch->sf[idx] = is_pos;
            } else if (cb == kNoiseHcb) {
                noise += delta - 60;
                ch->sf[idx] = noise;
            } else {
                sf += delta - 60;
                if (sf < 0 || sf > 255) return fail(error, "AAC: scalefactor out of range");
                ch->sf[idx] = sf;
            }
        }
    }

    // Pulse data (long windows only): applied to the quantized values below.
    int pulse_count = 0, pulse_start = 0;
    int pulse_offset[4] = {0}, pulse_amp[4] = {0};
    if (br_bit(br)) {
        if (!is_long) return fail(error, "AAC: pulse data in a short-window frame");
        pulse_count = (int)br_read(br, 2) + 1;
        pulse_start = (int)br_read(br, 6);
        if (pulse_start >= ics->num_swb) return fail(error, "AAC: pulse start beyond the bands");
        for (int i = 0; i < pulse_count; ++i) {
            pulse_offset[i] = (int)br_read(br, 5);
            pulse_amp[i] = (int)br_read(br, 4);
        }
    }

    // TNS: per window, up to 3 (long) or 1 (short) filters, kept as
    // direct-form LPC coefficients.
    ch->tns_present = br_bit(br);
    if (ch->tns_present) {
        for (int w = 0; w < ics->num_windows; ++w) {
            const int n_filt = (int)br_read(br, is_long ? 2 : 1);
            ch->tns_n_filt[w] = n_filt;
            if (n_filt == 0) continue;
            const int coef_res = (int)br_read(br, 1);
            for (int f = 0; f < n_filt; ++f) {
                TnsFilter *flt = &ch->tns[w][f];
                flt->length = (int)br_read(br, is_long ? 6 : 4);
                flt->order = (int)br_read(br, is_long ? 5 : 3);
                if (flt->order > (is_long ? 12 : 7)) return fail(error, "AAC: TNS order beyond the LC limit");
                if (flt->order == 0) continue;
                flt->direction = br_bit(br);
                const int compress = (int)br_read(br, 1);
                const int res_bits = coef_res + 3, coef_bits = res_bits - compress;
                const double iqfac = ((1 << (res_bits - 1)) - 0.5) / (AAC_PI / 2.0);
                const double iqfac_m = ((1 << (res_bits - 1)) + 0.5) / (AAC_PI / 2.0);
                float refl[32] = {0};
                for (int i = 0; i < flt->order; ++i) {
                    int v = (int)br_read(br, coef_bits);
                    if (v & (1 << (coef_bits - 1))) v -= 1 << coef_bits;
                    refl[i] = (float)sin(v / (v >= 0 ? iqfac : iqfac_m));
                }
                // Reflection coefficients to LPC (a[0] = 1 implied).
                float a[32] = {0}, b[32] = {0};
                for (int m = 1; m <= flt->order; ++m) {
                    for (int i = 1; i < m; ++i) b[i] = a[i] + refl[m - 1] * a[m - i];
                    for (int i = 1; i < m; ++i) a[i] = b[i];
                    a[m] = refl[m - 1];
                }
                memcpy(flt->lpc, a, sizeof a);
            }
        }
    }
    if (br_bit(br)) return fail(error, "AAC: gain control data (AAC SSR) in an LC stream");

    // Spectral data, window-major within each band of each group.
    int q[1024] = {0};
    int win0 = 0;
    for (int g = 0; g < ics->num_window_groups; ++g) {
        const int glen = ics->window_group_length[g];
        for (int b = 0; b < ics->max_sfb; ++b) {
            const int cb = ch->band_type[g * 64 + b];
            if (cb == kZeroHcb || cb >= kNoiseHcb) continue;
            const Vlc *vlc = &g_tab.spectral[cb - 1];
            const bool unsigned_cb = cb == 3 || cb == 4 || cb >= 7;
            const int dim = cb <= 4 ? 4 : 2;
            const int lav_mod = cb <= 2 ? 3 : cb <= 4 ? 3 : cb <= 6 ? 9 : cb <= 8 ? 8 : cb <= 10 ? 13 : 17;
            const int start = ics->swb_offset[b], end = ics->swb_offset[b + 1];
            for (int w = 0; w < glen; ++w) {
                int *out = q + (win0 + w) * 128;
                for (int k = start; k < end; k += dim) {
                    int sym = vlc_decode(vlc, br);
                    if (sym < 0) return fail(error, "AAC: invalid spectral code");
                    int v[4];
                    for (int i = dim - 1; i >= 0; --i) {
                        v[i] = sym % lav_mod;
                        sym /= lav_mod;
                    }
                    if (!unsigned_cb) {
                        const int off = lav_mod / 2;  // signed books center their values
                        for (int i = 0; i < dim; ++i) v[i] -= off;
                    } else {
                        for (int i = 0; i < dim; ++i)
                            if (v[i] != 0 && br_bit(br)) v[i] = -v[i];
                        if (cb == kEscHcb) {
                            for (int i = 0; i < dim; ++i) {
                                if (v[i] == 16 || v[i] == -16) {
                                    const int e = read_escape(br);
                                    if (e < 0) return fail(error, "AAC: invalid escape sequence");
                                    v[i] = v[i] < 0 ? -e : e;
                                }
                            }
                        }
                    }
                    for (int i = 0; i < dim; ++i) out[k + i] = v[i];
                }
            }
        }
        win0 += glen;
    }
    if (br_overrun(br)) return fail(error, "AAC: truncated channel stream");
    if (pulse_count > 0) {
        int k = ics->swb_offset[pulse_start];
        for (int i = 0; i < pulse_count; ++i) {
            k += pulse_offset[i];
            if (k >= 1024) return fail(error, "AAC: pulse beyond the spectrum");
            int *v = &q[k];
            *v += *v > 0 ? pulse_amp[i] : -pulse_amp[i];
        }
    }

    // Inverse quantization and scaling; noise bands filled with scaled,
    // energy-normalized noise; intensity bands left at zero for the pair.
    memset(ch->spec, 0, sizeof ch->spec);
    win0 = 0;
    for (int g = 0; g < ics->num_window_groups; ++g) {
        const int glen = ics->window_group_length[g];
        for (int b = 0; b < ics->max_sfb; ++b) {
            const size_t idx = (size_t)(g * 64 + b);
            const int cb = ch->band_type[idx];
            const int start = ics->swb_offset[b], end = ics->swb_offset[b + 1];
            if (cb == kZeroHcb || cb == kIntensityHcb || cb == kIntensityHcb2) continue;
            for (int w = 0; w < glen; ++w) {
                const int base = (win0 + w) * 128;
                float *out = ch->spec + base;
                if (cb == kNoiseHcb) {
                    float energy = 0.0f;
                    for (int k = start; k < end; ++k) {
                        d->noise_seed = d->noise_seed * 1664525u + 1013904223u;
                        out[k] = (float)(int32_t)d->noise_seed;
                        energy += out[k] * out[k];
                    }
                    const float scale = (float)pow(2.0, 0.25 * ch->sf[idx]) / sqrtf(energy > 1e-30f ? energy : 1e-30f);
                    for (int k = start; k < end; ++k) out[k] *= scale;
                    continue;
                }
                const float gain = g_tab.gain[ch->sf[idx]];
                const int *in = q + base;
                for (int k = start; k < end; ++k) {
                    const int v = in[k];
                    if (v == 0) continue;
                    const int mag = imin(abs(v), 8191);
                    out[k] = (v < 0 ? -g_tab.pow43[mag] : g_tab.pow43[mag]) * gain;
                }
            }
        }
        win0 += glen;
    }
    return true;
}

static void filterbank(AacDecoder *d, Channel *ch, float *time_out) {
    const IcsInfo *ics = &ch->ics;
    const bool is_long = ics->window_sequence != kEightShort;

    // TNS, an all-pole filter run over each filter's span of coefficients.
    if (ch->tns_present) {
        const int tns_max = is_long ? kTnsMaxBands1024[d->sample_rate_index] : kTnsMaxBands128[d->sample_rate_index];
        for (int w = 0; w < ics->num_windows; ++w) {
            float *x = ch->spec + w * 128;
            int bottom = ics->num_swb;
            for (int f = 0; f < ch->tns_n_filt[w]; ++f) {
                const TnsFilter *flt = &ch->tns[w][f];
                const int top = bottom;
                bottom = imax(top - flt->length, 0);
                if (flt->order == 0) continue;
                const int start = ics->swb_offset[imin(imin(bottom, tns_max), ics->max_sfb)];
                const int end = ics->swb_offset[imin(imin(top, tns_max), ics->max_sfb)];
                const int size = end - start;
                if (size <= 0) continue;
                int pos = flt->direction ? end - 1 : start;
                const int inc = flt->direction ? -1 : 1;
                float state[32] = {0};
                for (int n = 0; n < size; ++n, pos += inc) {
                    float y = x[pos];
                    for (int i = 1; i <= flt->order; ++i) y -= flt->lpc[i] * state[i - 1];
                    for (int i = flt->order - 1; i > 0; --i) state[i] = state[i - 1];
                    state[0] = y;
                    x[pos] = y;
                }
            }
        }
    }

    // IMDCT, windowing, overlap-add.
    float *buf = d->buf;
    float *tmp = d->buf + 2048;
    memset(d->buf, 0, sizeof d->buf);
    const float *long_prev = g_tab.long_rise[ch->prev_window_shape];
    const float *long_cur = g_tab.long_rise[ics->window_shape];
    const float *short_prev = g_tab.short_rise[ch->prev_window_shape];
    const float *short_cur = g_tab.short_rise[ics->window_shape];
    switch (ics->window_sequence) {
        case kOnlyLong:
            imdct_run(&g_tab.long_imdct, ch->spec, buf, d->imdct_buf, d->imdct_dct);
            for (int n = 0; n < 1024; ++n) {
                buf[n] *= long_prev[n];
                buf[1024 + n] *= long_cur[1023 - n];
            }
            break;
        case kLongStart:
            imdct_run(&g_tab.long_imdct, ch->spec, buf, d->imdct_buf, d->imdct_dct);
            for (int n = 0; n < 1024; ++n) buf[n] *= long_prev[n];
            for (int n = 0; n < 128; ++n) buf[1472 + n] *= short_cur[127 - n];
            for (int n = 1600; n < 2048; ++n) buf[n] = 0.0f;
            break;
        case kLongStop:
            imdct_run(&g_tab.long_imdct, ch->spec, buf, d->imdct_buf, d->imdct_dct);
            for (int n = 0; n < 448; ++n) buf[n] = 0.0f;
            for (int n = 0; n < 128; ++n) buf[448 + n] *= short_prev[n];
            for (int n = 0; n < 1024; ++n) buf[1024 + n] *= long_cur[1023 - n];
            break;
        default:  // eight short
            for (int w = 0; w < 8; ++w) {
                imdct_run(&g_tab.short_imdct, ch->spec + w * 128, tmp, d->imdct_buf, d->imdct_dct);
                const float *rise = w == 0 ? short_prev : short_cur;
                float *o = buf + 448 + w * 128;
                for (int n = 0; n < 128; ++n) {
                    o[n] += tmp[n] * rise[n];
                    o[128 + n] += tmp[128 + n] * short_cur[127 - n];
                }
            }
            break;
    }
    for (int n = 0; n < 1024; ++n) time_out[n] = ch->overlap[n] + buf[n];
    memcpy(ch->overlap, buf + 1024, 1024 * sizeof(float));
    ch->prev_window_shape = ics->window_shape;
}

bool aac_decoder_decode(AacDecoder *d, const uint8_t *data, size_t len, int16_t *out, Str *error) {
    if (d->sample_rate_index < 0) return fail(error, "AAC: decoder not configured");
    BitReader br = br_make(data, len);
    int decoded = 0;  // channels with a spectrum this frame
    uint8_t ms_used[8 * 64] = {0};
    int ms_mask_present = 0;
    bool have_pair = false;
    memset(&d->lfe, 0, sizeof d->lfe);
    d->lfe.ics.num_windows = 1;
    d->lfe.ics.num_window_groups = 1;
    for (;;) {
        if (br_left(&br) < 3) return fail(error, "AAC: access unit ends before its END element");
        const int id = (int)br_read(&br, 3);
        if (id == 7) break;  // END
        switch (id) {
            case 0:    // SCE
            case 3: {  // LFE
                br_skip(&br, 4);
                const bool use = id == 0 && decoded < d->channels;
                Channel *c = use ? &d->ch[decoded] : &d->lfe;
                if (!decode_ics(d, &br, c, false, error)) return false;
                if (use) ++decoded;
                break;
            }
            case 1: {  // CPE
                br_skip(&br, 4);
                if (d->channels != 2 || decoded != 0) return fail(error, "AAC: unexpected channel pair element");
                Channel *l = &d->ch[0], *r = &d->ch[1];
                const bool common = br_bit(&br);
                ms_mask_present = 0;
                if (common) {
                    if (!read_ics_info(&br, d->sample_rate_index, &l->ics, error)) return false;
                    r->ics = l->ics;
                    ms_mask_present = (int)br_read(&br, 2);
                    if (ms_mask_present == 3) return fail(error, "AAC: reserved ms_mask_present");
                    if (ms_mask_present == 1) {
                        for (int g = 0; g < l->ics.num_window_groups; ++g)
                            for (int b = 0; b < l->ics.max_sfb; ++b) ms_used[g * 64 + b] = br_bit(&br) ? 1 : 0;
                    } else if (ms_mask_present == 2) {
                        memset(ms_used, 1, sizeof ms_used);
                    }
                }
                if (!decode_ics(d, &br, l, common, error) || !decode_ics(d, &br, r, common, error)) return false;
                decoded = 2;
                have_pair = true;
                break;
            }
            case 2:
                return fail(error, "AAC: coupling channel elements are not supported");
            case 4: {  // DSE
                br_skip(&br, 4);
                const bool align = br_bit(&br);
                size_t count = br_read(&br, 8);
                if (count == 255) count += br_read(&br, 8);
                if (align) br_byte_align(&br);
                br_skip(&br, count * 8);
                break;
            }
            case 5:
                skip_program_config(&br);
                break;
            case 6: {  // FIL (an SBR payload among others: skipped)
                size_t count = br_read(&br, 4);
                if (count == 15) count += br_read(&br, 8) - 1;
                br_skip(&br, count * 8);
                break;
            }
            default:
                break;
        }
        if (br_overrun(&br)) return fail(error, "AAC: truncated access unit");
    }
    if (decoded == 0) return fail(error, "AAC: access unit holds no audio channel");

    if (have_pair) {
        Channel *l = &d->ch[0], *r = &d->ch[1];
        const IcsInfo *ics = &l->ics;
        int win0 = 0;
        for (int g = 0; g < ics->num_window_groups; ++g) {
            const int glen = ics->window_group_length[g];
            for (int b = 0; b < ics->max_sfb; ++b) {
                const size_t idx = (size_t)(g * 64 + b);
                const int lt = l->band_type[idx], rt = r->band_type[idx];
                const int start = ics->swb_offset[b], end = ics->swb_offset[b + 1];
                const bool ms = ms_mask_present != 0 && ms_used[idx];
                for (int w = 0; w < glen; ++w) {
                    float *a = l->spec + (win0 + w) * 128, *c = r->spec + (win0 + w) * 128;
                    if (ms && lt < kNoiseHcb && rt < kNoiseHcb) {
                        for (int k = start; k < end; ++k) {
                            const float m = a[k], s = c[k];
                            a[k] = m + s;
                            c[k] = m - s;
                        }
                    } else if (ms && lt == kNoiseHcb && rt == kNoiseHcb) {
                        // Correlated noise: the right channel takes the left's vector.
                        const float ratio = (float)pow(2.0, 0.25 * (r->sf[idx] - l->sf[idx]));
                        for (int k = start; k < end; ++k) c[k] = a[k] * ratio;
                    }
                    if (rt == kIntensityHcb || rt == kIntensityHcb2) {
                        float scale = (rt == kIntensityHcb ? 1.0f : -1.0f) * (float)pow(0.5, 0.25 * r->sf[idx]);
                        if (ms) scale = -scale;
                        for (int k = start; k < end; ++k) c[k] = a[k] * scale;
                    }
                }
            }
            win0 += glen;
        }
    }

    // Filterbank and interleave; a lone SCE in a stereo stream plays on both sides.
    float time[2][1024];
    for (int c = 0; c < decoded; ++c) filterbank(d, &d->ch[c], time[c]);
    if (decoded < d->channels) memcpy(time[1], time[0], sizeof time[0]);
    int16_t *o = out;
    for (int n = 0; n < 1024; ++n) {
        for (int c = 0; c < d->channels; ++c) {
            float v = nearbyintf(time[c][n]);
            v = v < -32768.0f ? -32768.0f : v > 32767.0f ? 32767.0f : v;
            *o++ = (int16_t)v;
        }
    }
    return true;
}

bool aac_check_tables(Str *error) {
    for (int book = -1; book < 11; ++book) {
        const char *name;
        const uint8_t *bits;
        int count;
        char num[4];
        if (book < 0) {
            name = "scalefactor";
            bits = kScalefactorBits;
            count = 121;
        } else {
            snprintf(num, sizeof num, "%d", book + 1);
            name = num;
            bits = kBits[book];
            count = kBookSizes[book];
        }
#define CODE(i) (book < 0 ? kScalefactorCode[i] : (uint32_t)kCodes[book][i])
        // Complete: the Kraft sum is exactly 1 (in units of 2^-32).
        uint64_t kraft = 0;
        for (int i = 0; i < count; ++i) {
            if (bits[i] == 0 || bits[i] > 32 || (bits[i] < 32 && CODE(i) >> bits[i]) != 0)
                return fail(error, "AAC tables: a code wider than its length");
            kraft += (uint64_t)1 << (32 - bits[i]);
        }
        if (kraft != ((uint64_t)1 << 32)) {
            if (error) {
                str_clear(error);
                str_appendf(error, "AAC tables: codebook %s is not complete", name);
            }
            return false;
        }
        // Prefix-free: no code is the start of another.
        for (int i = 0; i < count; ++i) {
            for (int j = 0; j < count; ++j) {
                if (i == j || bits[j] < bits[i]) continue;
                if ((CODE(j) >> (bits[j] - bits[i])) == CODE(i)) {
                    if (error) {
                        str_clear(error);
                        str_appendf(error, "AAC tables: codebook %s is not prefix-free", name);
                    }
                    return false;
                }
            }
        }
#undef CODE
    }
    for (int i = 0; i < 13; ++i) {
        if (kSwb1024[i][kNumSwb1024[i]] != 1024 || kSwb128[i][kNumSwb128[i]] != 128)
            return fail(error, "AAC tables: a scalefactor band table does not end at its window length");
    }
    return true;
}
