#ifndef MEP_C_FORMAT_TOKEN_WRAP_H
#define MEP_C_FORMAT_TOKEN_WRAP_H

#include "c_format_break_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtWrapEditKind {
    CFMT_WRAP_LINE_START,
    CFMT_WRAP_COMPRESS,
    CFMT_WRAP_INSERT_BREAK,
    CFMT_WRAP_REFLOW,
    CFMT_WRAP_TRAILING_BREAK,
} CFmtWrapEditKind;

typedef struct CFmtWrapEdit {
    CFmtWrapEditKind kind;
    unsigned line, tail, indent;
    CFmtTextSplit split;
} CFmtWrapEdit;

typedef struct CFmtTokenWrap {
    void *context;
    unsigned line_count, column_limit, tail_length, break_penalty, excess_penalty;
    bool dry_run, strict, supports_reflow, initial_break;
    unsigned (*start_column)(void *, unsigned line, bool after_break);
    unsigned (*remaining)(void *, unsigned line, unsigned tail, unsigned column);
    unsigned (*range)(void *, unsigned line, unsigned tail, size_t length, unsigned column);
    unsigned (*indent)(void *, unsigned line);
    CFmtTextSplit (*split)(void *, unsigned line, unsigned tail, unsigned limit, unsigned column);
    CFmtTextSplit (*reflow_split)(void *, unsigned line);
    CFmtTextSplit (*trailing_split)(void *, unsigned tail);
    void (*edit)(void *, CFmtWrapEdit edit);
} CFmtTokenWrap;

typedef struct CFmtWrapResult {
    unsigned column, penalty;
    bool exceeded, broke;
} CFmtWrapResult;

CFmtWrapResult cfmt_wrap_token(const CFmtTokenWrap *wrap);

#ifdef __cplusplus
}
#endif

#endif
