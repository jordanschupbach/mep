#ifndef MEP_JULIA_PARSE_KINDS_H
#define MEP_JULIA_PARSE_KINDS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaSourceIndex {
    StrView text;
    ARRAY(int64_t) starts;
} JuliaSourceIndex;

typedef struct JuliaLineCol {
    int line, column;
} JuliaLineCol;

const char *julia_kind_name(uint16_t kind);
uint16_t julia_kind_from_name(StrView name);
Str julia_head_string(uint16_t kind, uint16_t flags, bool include_flag_suffixes);
uint32_t julia_read_char_str(StrView text, size_t pos, size_t *length);
void julia_source_init(JuliaSourceIndex *index, StrView text);
JuliaLineCol julia_source_location(const JuliaSourceIndex *index, int64_t byte);
void julia_source_free(JuliaSourceIndex *index);

#ifdef __cplusplus
}
#endif
#endif
