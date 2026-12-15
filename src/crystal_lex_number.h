#ifndef MEP_CRYSTAL_LEX_NUMBER_H
#define MEP_CRYSTAL_LEX_NUMBER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "crystal_token.h"

#ifdef __cplusplus
extern "C" {
#endif

int crystal_digit_value(uint32_t codepoint);
/* Writes up to 39 decimal digits without a terminator, or returns zero on overflow or invalid input. */
size_t crystal_number_to_decimal(const char* text, size_t length, int base, char out[39]);
bool crystal_decimal_fits(const char* text, size_t length, bool is_unsigned, int bits);

int crystal_number_base(uint32_t prefix);
typedef uint32_t (*CrystalNumberNext)(void* context);
/* On failure, returns the diagnostic after consuming the same suffix characters as a valid prefix. */
const char* crystal_number_suffix(uint32_t prefix, CrystalNumberNext next, void* context, CrystalNumberKind* kind);

typedef struct {
    CrystalNumberNext next, peek, current;
    int (*position)(void* context);
} CrystalNumberCursor;
typedef struct {
    int base, digits, suffix_size, after_prefix;
    CrystalNumberKind kind;
    bool decimal, underscores, suffix_error;
} CrystalNumberBody;
const char* crystal_scan_number_body(int start, const CrystalNumberCursor* cursor, void* context,
                                     CrystalNumberBody* body);

typedef struct {
    CrystalNumberKind kind;
    const char* bounds_type;
    const char* alternative;
    bool invalid_decimal_suffix, negative_unsigned, unsigned_warning;
} CrystalNumberType;
CrystalNumberType crystal_number_type(const CrystalNumberBody* body, int digits, const char* text, size_t size,
                                     bool negative, bool has_value);

bool crystal_number_normalize(const CrystalNumberBody* body, StrView raw, char sign, Str* value, int* digits);

#ifdef __cplusplus
}
#endif

#endif
