#ifndef MEP_JULIA_UNICODE_H
#define MEP_JULIA_UNICODE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

enum JuliaCharCategory {
    CAT_CN = 0, CAT_LU, CAT_LL, CAT_LT, CAT_LM, CAT_LO, CAT_MN, CAT_MC, CAT_ME, CAT_ND, CAT_NL, CAT_NO,
    CAT_PC, CAT_PD, CAT_PS, CAT_PE, CAT_PI, CAT_PF, CAT_PO, CAT_SM, CAT_SC, CAT_SK, CAT_SO, CAT_ZS,
    CAT_ZL, CAT_ZP, CAT_CC, CAT_CF, CAT_CS, CAT_CO,
};

/** @brief Julia represents characters as UTF-8 bytes left-aligned in 32 bits. */
static inline
#ifdef __cplusplus
constexpr
#endif
uint32_t julia_char(uint32_t u) {
    if (u < 0x80u) return u << 24;
    if (u < 0x800u) return ((0xc0u | (u >> 6)) << 24) | ((0x80u | (u & 0x3fu)) << 16);
    if (u < 0x10000u)
        return ((0xe0u | (u >> 12)) << 24) | ((0x80u | ((u >> 6) & 0x3fu)) << 16) |
               ((0x80u | (u & 0x3fu)) << 8);
    return ((0xf0u | (u >> 18)) << 24) | ((0x80u | ((u >> 12) & 0x3fu)) << 16) |
           ((0x80u | ((u >> 6) & 0x3fu)) << 8) | (0x80u | (u & 0x3fu));
}

bool julia_char_malformed(uint32_t c);
bool julia_char_overlong(uint32_t c);
bool julia_char_valid(uint32_t c);
uint32_t julia_char_codepoint(uint32_t c);
int julia_char_width(uint32_t c);
int julia_char_category(uint32_t c);
bool julia_char_printable(uint32_t c);
bool julia_char_space(uint32_t c);
bool julia_char_identifier(uint32_t c);
bool julia_char_identifier_start(uint32_t c);
bool julia_char_invisible(uint32_t c);
bool julia_char_never_identifier(uint32_t c);
void julia_repr_char(Str *out, uint32_t c);
void julia_repr_string(Str *out, StrView text);

#ifdef __cplusplus
}
#endif
#endif
