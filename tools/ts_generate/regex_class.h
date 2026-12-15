#ifndef MEP_TS_GENERATE_REGEX_CLASS_H
#define MEP_TS_GENERATE_REGEX_CLASS_H

#include "base/array.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRegexRange {
    uint32_t first, second;
} TsRegexRange;

// Inclusive ranges. Canonical classes are sorted, disjoint and non-adjacent.
typedef ARRAY(TsRegexRange) TsRegexClass;

typedef struct TsRegexFold {
    uint32_t c, offset, count;
} TsRegexFold;

typedef struct TsRegexAsciiClass TsRegexAsciiClass;
const TsRegexAsciiClass *ts_regex_ascii_class(const uint32_t *name, size_t len);
void ts_regex_class_load_ascii(TsRegexClass *out, const TsRegexAsciiClass *ascii);

void ts_regex_class_free(TsRegexClass *cls);
void ts_regex_class_copy(TsRegexClass *out, const TsRegexClass *cls);
void ts_regex_class_append(TsRegexClass *cls, uint32_t lower, uint32_t upper);
bool ts_regex_class_equal(const TsRegexClass *left, const TsRegexClass *right);
void ts_regex_class_canonicalize(TsRegexClass *cls);
void ts_regex_class_union(TsRegexClass *cls, const TsRegexClass *other);
void ts_regex_class_intersect(TsRegexClass *cls, const TsRegexClass *other);
void ts_regex_class_difference(TsRegexClass *cls, const TsRegexClass *other);
void ts_regex_class_symmetric_difference(TsRegexClass *cls, const TsRegexClass *other);
void ts_regex_class_negate(TsRegexClass *cls);
// Folds are sorted by code point and refer to slices of targets.
bool ts_regex_has_case_fold(const TsRegexFold *folds, size_t count, uint32_t codepoint);
void ts_regex_class_case_fold(TsRegexClass *cls, const TsRegexFold *folds, size_t count, const uint32_t *targets);

#ifdef __cplusplus
}
#endif
#endif
