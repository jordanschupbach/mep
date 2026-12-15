#ifndef MEP_C_FORMAT_LEX_SUPPORT_H
#define MEP_C_FORMAT_LEX_SUPPORT_H

#include "base/str.h"
#include "c_format_token_kind.h"

#ifdef __cplusplus
extern "C" {
#endif

uint16_t cfmt_keyword(StrView text);
uint8_t cfmt_pp_keyword(StrView text);
uint8_t cfmt_macro_type(StrView text);
bool cfmt_format_toggle(StrView comment, bool on);
unsigned cfmt_column_width(StrView text);
unsigned cfmt_column_width_tabs(StrView text, unsigned start_column, unsigned tab_width);
unsigned cfmt_code_point_bytes(char first);
unsigned cfmt_escape_length(StrView text);

#ifdef __cplusplus
}
#endif
#endif
