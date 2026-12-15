#ifndef MEP_GAP_EXPRESSION_H
#define MEP_GAP_EXPRESSION_H

#include "gap_cursor.h"
#include "gap_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GAP_MAX_NESTING = 400 };

typedef struct GapNativeParse {
    GapCursor cursor;
    GapTree tree;
} GapNativeParse;

/* The input view must outlive the returned parse. */
void gap_parse_read(GapNativeParse *result, StrView input, bool as_function);
void gap_parse_free(GapNativeParse *result);
Str gap_parse_check(StrView input, bool as_function);

#ifdef __cplusplus
}
#endif
#endif
