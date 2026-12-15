#ifndef MEP_BASH_PARSE_ARITH_H
#define MEP_BASH_PARSE_ARITH_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashArithSpan {
    size_t start;
    size_t end;
} BashArithSpan;

typedef void BashArithRefFn(void *context, BashArithSpan span, bool assigned);

/** @brief Reports arithmetic identifiers in source order, skipping quoted text and expansions. */
void bash_arith_scan_refs(StrView source, BashArithSpan expression,
                          const BashArithSpan *skip, size_t skip_count,
                          BashArithRefFn *report, void *context);

typedef enum BashArithCloser {
    BASH_ARITH_PARENS,
    BASH_ARITH_BRACKET,
    BASH_ARITH_SEMICOLON,
} BashArithCloser;

typedef enum BashArithAction {
    BASH_ARITH_STOP,
    BASH_ARITH_EOF,
    BASH_ARITH_MISSING_EXPRESSION,
    BASH_ARITH_UNEXPECTED_PAREN,
    BASH_ARITH_DOLLAR,
    BASH_ARITH_BACKQUOTE,
    BASH_ARITH_DOUBLE_QUOTE,
    BASH_ARITH_SINGLE_QUOTE,
} BashArithAction;

/** @brief Advances to the next expansion, quote, delimiter, or error. */
BashArithAction bash_arith_scan_next(StrView text, BashArithCloser closer, size_t *pos, int *depth);

#ifdef __cplusplus
}
#endif
#endif
