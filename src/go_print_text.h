#ifndef MEP_GO_PRINT_TEXT_H
#define MEP_GO_PRINT_TEXT_H

#include "go_token.h"

enum {
    GO_PRINT_RAW = 1u << 0,
    GO_PRINT_TAB_INDENT = 1u << 1,
    GO_PRINT_USE_SPACES = 1u << 2,
    GO_PRINT_SOURCE_POS = 1u << 3,
    GO_PRINT_NORMALIZE_NUMBERS = 1u << 30,
};

/** @brief A physical byte position. Line zero denotes an invalid position. */
typedef struct GoPrintPosition {
    int offset, line, column;
} GoPrintPosition;

/** @brief Tests whether two adjacent token spellings need a separating space. */
bool go_print_may_combine(GoToken previous, char next);
/** @brief Writes the canonical number spelling when the formatter handles it. */
bool go_print_normalize_number(GoToken kind, StrView value, Str *out);
/** @brief Renders the printer buffer, consuming its whitespace and escapes. */
void go_print_finish(StrView text, unsigned mode, int tab_width,
                     const int *go_build, size_t go_count, const int *plus_build, size_t plus_count,
                     Str *out);

#endif
