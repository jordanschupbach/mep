#ifndef MEP_HTML_DOC_INTERNAL_H
#define MEP_HTML_DOC_INTERNAL_H

// Shared between html_doc.c (parsing, the DOM, resources, media,
// accessibility) and html_css.c (selectors and the CSS cascade). Not for
// use outside those two files.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "html_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief `s` with every byte passed through tolower() (std::tolower on unsigned char, as the C++ did). */
Str html_lower(StrView s);
/** @brief Whether `c` is space for an istream in the classic locale (" \t\n\v\f\r"). */
bool html_is_stream_space(char c);
/** @brief The next whitespace-separated word at or after `*pos` (an istream's `>> std::string`); false at the end. */
bool html_next_word(StrView s, size_t *pos, StrView *word);
/** @brief `s` with " \t\r\n" trimmed from both ends (find_first_not_of/find_last_not_of). */
StrView html_trim_ws(StrView s);
/** @brief Appends the UTF-8 form of `cp` (no validity checks beyond the caller's). */
void html_push_utf8(Str *out, long cp);

/** @brief Frees a html_compute_styles rule cache (NULL is a no-op). */
void html_css_cache_free(HtmlCssRuleCache *cache);

#ifdef __cplusplus
}
#endif

#endif  // MEP_HTML_DOC_INTERNAL_H
