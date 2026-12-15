#ifndef MEP_BASH_PARSE_QUOTE_H
#define MEP_BASH_PARSE_QUOTE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashHeredocExtent {
    size_t body_end;
    size_t after;
    bool found;
} BashHeredocExtent;

/** @brief Scans raw lines for a here-document delimiter, optionally ignoring leading tabs. */
BashHeredocExtent bash_heredoc_extent(StrView source, size_t start, StrView delimiter, bool strip_tabs);

/** @brief Appends the decoded delimiter and reports whether its spelling contained quotes or escapes. */
bool bash_heredoc_delimiter(StrView raw, Str *out);

/** @brief Appends a literal word segment with the applicable backslash escapes removed. */
void bash_word_append_literal(StrView raw, bool quoted, Str *out);

#ifdef __cplusplus
}
#endif
#endif
