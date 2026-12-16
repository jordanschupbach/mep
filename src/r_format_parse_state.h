#ifndef MEP_R_FORMAT_PARSE_STATE_H
#define MEP_R_FORMAT_PARSE_STATE_H

#include "r_format_ast.h"
#include "r_format_lex.h"

RFNode *r_format_parse(const RFLexResult *lex, Str *error, int *error_line);

#endif
