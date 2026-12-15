#ifndef MEP_FISH_FORMAT_INDENT_H
#define MEP_FISH_FORMAT_INDENT_H

#include <stddef.h>
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Writes one indentation level per source codepoint. */
void fish_format_indents(const char32_t *text, size_t len, int *indents);

#ifdef __cplusplus
}
#endif
#endif
