#ifndef MEP_TS_GENERATE_REGEX_UNICODE_H
#define MEP_TS_GENERATE_REGEX_UNICODE_H

#include "regex_class.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsRegexPerlClass {
    TS_REGEX_DIGIT,
    TS_REGEX_SPACE,
    TS_REGEX_WORD,
} TsRegexPerlClass;

bool ts_regex_is_alphabetic(uint32_t c);
bool ts_regex_is_alphanumeric(uint32_t c);
bool ts_regex_is_whitespace(uint32_t c);
bool ts_regex_unicode_has_fold(uint32_t c);
void ts_regex_unicode_fold(TsRegexClass *out);
void ts_regex_unicode_perl(TsRegexClass *out, TsRegexPerlClass kind);

// A null value selects a binary property or an unqualified category or script.
// Returns null on success and a static diagnostic on failure.
const char *ts_regex_unicode_query(TsRegexClass *out, const char *name, size_t name_len,
                                  const char *value, size_t value_len);

#ifdef __cplusplus
}
#endif
#endif
