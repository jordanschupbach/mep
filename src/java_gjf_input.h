#ifndef MEP_JAVA_GJF_INPUT_H
#define MEP_JAVA_GJF_INPUT_H

#include <stdint.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JavaGjfRange {
    int lo, hi;
} JavaGjfRange;

typedef ARRAY(int) JavaGjfOffsets;
typedef ARRAY(size_t) JavaGjfGroupIndices;
typedef ARRAY(StrView) JavaGjfLines;

int java_gjf_utf16_length(StrView text);
size_t java_gjf_byte_index(StrView text, int utf16);
uint32_t java_gjf_decode(StrView text, size_t offset, size_t *length);
uint32_t java_gjf_decode_before(StrView text, size_t end, size_t *length);
bool java_gjf_identifier_start(uint32_t cp);
bool java_gjf_guava_whitespace(uint32_t cp);
bool java_gjf_java_whitespace(uint32_t cp);
StrView java_gjf_trim_leading(StrView text);
StrView java_gjf_trim_trailing(StrView text);
StrView java_gjf_trim(StrView text);
StrView java_gjf_java_trim(StrView text);
int java_gjf_first_nonwhitespace(StrView text);

JavaGjfOffsets java_gjf_line_offsets(StrView text);
JavaGjfLines java_gjf_lines(StrView text);
int java_gjf_newline_count(StrView text);
int java_gjf_first_break(StrView text);
int java_gjf_newline_at(StrView text, size_t offset);
bool java_gjf_is_newline(StrView text);
bool java_gjf_contains_breaks(StrView text);
StrView java_gjf_line_ending(StrView text);
StrView java_gjf_guess_line_separator(StrView text);

typedef enum JavaGjfRawKind {
    JAVA_GJF_RAW_WHITESPACE, JAVA_GJF_RAW_COMMENT, JAVA_GJF_RAW_TOKEN, JAVA_GJF_RAW_STRING, JAVA_GJF_RAW_EOF,
} JavaGjfRawKind;

typedef struct JavaGjfRawToken {
    JavaGjfRawKind kind;
    int pos, end;
    StrView string_value, keyword;
} JavaGjfRawToken;

typedef struct JavaGjfInputToken {
    int index, position, column, len16;
    bool is_token;
    StrView original, text, kind;
} JavaGjfInputToken;

typedef struct JavaGjfInputGroup {
    size_t token, start, end;
    JavaGjfRange positions;
    ARRAY(size_t) before, after;
} JavaGjfInputGroup;

typedef struct JavaGjfInput {
    ARRAY(JavaGjfInputToken) tokens;
    ARRAY(JavaGjfInputGroup) groups;
    ARRAY(JavaGjfRange) ranges;
    JavaGjfGroupIndices token_groups;
    JavaGjfOffsets line_starts;
    IntMap position_columns;
    StrView source;
    int token_count, line_count;
    Arena literals;
} JavaGjfInput;

/** @brief Builds the annotated token stream. Views borrow the source text. */
bool java_gjf_input_build(JavaGjfInput *out, StrView text, const JavaGjfRawToken *raw, size_t count);
void java_gjf_input_free(JavaGjfInput *input);
size_t java_gjf_input_group_at(const JavaGjfInput *input, int position);
size_t java_gjf_input_group_for_token(const JavaGjfInput *input, int token);
JavaGjfGroupIndices java_gjf_input_groups_intersecting(const JavaGjfInput *input, int lo, int hi);
void java_gjf_group_indices_free(JavaGjfGroupIndices *indices);
int java_gjf_input_position_column(const JavaGjfInput *input, int position);
int java_gjf_input_line_number(const JavaGjfInput *input, int position);
int java_gjf_input_column_number(const JavaGjfInput *input, int position);
bool java_gjf_input_actual_size(const JavaGjfInput *input, int position, int length, int *size);
bool java_gjf_input_actual_start(const JavaGjfInput *input, int position, int *start);
JavaGjfRange java_gjf_input_range(const JavaGjfInput *input, int line);
void java_gjf_offsets_free(JavaGjfOffsets *offsets);
void java_gjf_lines_free(JavaGjfLines *lines);

#ifdef __cplusplus
}
#endif
#endif
