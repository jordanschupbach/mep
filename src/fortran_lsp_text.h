#ifndef MEP_FORTRAN_LSP_TEXT_H
#define MEP_FORTRAN_LSP_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool fortran_lsp_name_char(char c);
StrView fortran_lsp_word_at(StrView line, int column, int *start, int *end);
bool fortran_lsp_in_comment(StrView line, int column);
Str fortran_lsp_type_name(StrView type);
StrList fortran_lsp_member_chain(StrView line, int percent);
StrList fortran_lsp_scan_modules(StrView text);
bool fortran_lsp_doc_line(StrView line, char mark, StrView *text);
StrView fortran_lsp_doc_trim(StrView text);
Str fortran_lsp_doc_inline_tags(StrView text);
Str fortran_lsp_doc_summary(StrView text);

#ifdef __cplusplus
}
#endif
#endif
