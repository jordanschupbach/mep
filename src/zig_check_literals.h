#ifndef MEP_ZIG_CHECK_LITERALS_H
#define MEP_ZIG_CHECK_LITERALS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool zig_check_is_primitive(StrView name);
bool zig_check_is_primitive_instruction(StrView name);
typedef enum ZigCheckPrimitiveUse {
    ZIG_PRIMITIVE_NAME,
    ZIG_PRIMITIVE_VALID,
    ZIG_PRIMITIVE_LEADING_ZERO,
    ZIG_PRIMITIVE_TOO_WIDE,
} ZigCheckPrimitiveUse;

ZigCheckPrimitiveUse zig_check_primitive_use(StrView name);
/* Decode the bytes between the string token's outer quotes. Caller frees the result. */
Str zig_check_decode_string(StrView literal);
bool zig_check_identifiers_equal(StrView left, StrView right);
const char *zig_check_library_name_error(StrView literal);
const char *zig_check_test_name_error(StrView literal);

#ifdef __cplusplus
}
#endif
#endif
