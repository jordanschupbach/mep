#ifndef MEP_CSHARP_FORMAT_TEXT_H
#define MEP_CSHARP_FORMAT_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

int cs_format_expand_tabs(const char16_t* text, int tab_size, int initial_column, int end_position);
size_t cs_format_last_line(const char16_t* text, size_t length);
bool cs_format_has_line_break(const char16_t* text, size_t length);
int cs_format_count_line_breaks(const char16_t* text, size_t length);
int cs_format_text_column(const char16_t* text, size_t length, int tab_size, int initial_column);
int cs_format_first_nonindent(const char16_t* text, size_t length);
void cs_format_indentation(int desired, bool use_tabs, int tab_size, int* tabs, int* spaces);
bool cs_format_dotnet_whitespace(char16_t c);

#ifdef __cplusplus
}
#endif

#endif
