#ifndef MEP_FISH_PARSE_VALIDATION_H
#define MEP_FISH_PARSE_VALIDATION_H

#include "base/str.h"
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {FISH_ENCODE_DIRECT_BASE = 0xF600};

enum {
    FISH_HOME_DIRECTORY = 0xFDD0, FISH_PROCESS_EXPAND_SELF, FISH_VARIABLE_EXPAND, FISH_VARIABLE_EXPAND_SINGLE,
    FISH_BRACE_BEGIN, FISH_BRACE_END, FISH_BRACE_SEP, FISH_BRACE_SPACE, FISH_INTERNAL_SEPARATOR,
    FISH_VARIABLE_EXPAND_EMPTY, FISH_ANY_CHAR, FISH_ANY_STRING, FISH_ANY_STRING_RECURSIVE
};

typedef void (*FishValidationError)(void *ctx, size_t start, size_t length, StrView message);
typedef bool (*FishNameChar)(char32_t codepoint);

Str fish_validation_encode(const char32_t *text, size_t len);
bool fish_reserved_codepoint(char32_t codepoint);
bool fish_valid_var_name_char(char32_t codepoint);
bool fish_validation_whitespace(char32_t codepoint);
bool fish_validation_clean_command(const char32_t *text, size_t len);
bool fish_validate_argument_variables(const char32_t *text, size_t len, size_t offset,
                                      FishNameChar valid, FishValidationError emit, void *ctx);
bool fish_validate_command_variables(const char32_t *text, size_t len, size_t offset,
                                     FishNameChar valid, FishValidationError emit, void *ctx, bool *any);

#ifdef __cplusplus
}
#endif
#endif
