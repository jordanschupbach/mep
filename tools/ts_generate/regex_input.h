#ifndef MEP_TS_GENERATE_REGEX_INPUT_H
#define MEP_TS_GENERATE_REGEX_INPUT_H

#include "base/array.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRegexInput {
    ARRAY(uint32_t) codepoints;
    size_t pos;
} TsRegexInput;

size_t ts_regex_utf8_width(uint32_t c);
size_t ts_regex_utf8_encode(uint32_t c, char out[4]);
bool ts_regex_utf8_single(const char *bytes, size_t len, uint32_t *out);

void ts_regex_input_decode(TsRegexInput *input, const char *bytes, size_t len);
void ts_regex_input_free(TsRegexInput *input);
bool ts_regex_input_bump(TsRegexInput *input);
bool ts_regex_input_bump_if(TsRegexInput *input, const char *prefix);
void ts_regex_input_skip_space(TsRegexInput *input);
bool ts_regex_input_peek(const TsRegexInput *input, bool skip_space, uint32_t *out);

bool ts_regex_is_escapable(uint32_t c);
bool ts_regex_is_hex(uint32_t c);

#ifdef __cplusplus
}
#endif
#endif
