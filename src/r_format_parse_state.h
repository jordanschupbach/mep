#ifndef MEP_R_FORMAT_PARSE_STATE_H
#define MEP_R_FORMAT_PARSE_STATE_H

#include "r_format_ast.h"
#include "r_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

RFNode *r_format_parse(const RFLexResult *lex, Str *error, int *error_line);

#ifdef __cplusplus
}
#endif
#endif
