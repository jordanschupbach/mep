#ifndef MEP_C_FORMAT_TOKEN_TRAITS_H
#define MEP_C_FORMAT_TOKEN_TRAITS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtPrecedence {
    CFMT_PREC_UNKNOWN = 0,
    CFMT_PREC_COMMA = 1,
    CFMT_PREC_ASSIGNMENT = 2,
    CFMT_PREC_CONDITIONAL = 3,
    CFMT_PREC_LOGICAL_OR = 4,
    CFMT_PREC_LOGICAL_AND = 5,
    CFMT_PREC_INCLUSIVE_OR = 6,
    CFMT_PREC_EXCLUSIVE_OR = 7,
    CFMT_PREC_AND = 8,
    CFMT_PREC_EQUALITY = 9,
    CFMT_PREC_RELATIONAL = 10,
    CFMT_PREC_SPACESHIP = 11,
    CFMT_PREC_SHIFT = 12,
    CFMT_PREC_ADDITIVE = 13,
    CFMT_PREC_MULTIPLICATIVE = 14,
    CFMT_PREC_POINTER_TO_MEMBER = 15,
} CFmtPrecedence;

CFmtPrecedence cfmt_token_precedence(uint16_t kind);
bool cfmt_token_is_string(uint16_t kind);
bool cfmt_token_is_literal(uint16_t kind);
bool cfmt_token_is_type_specifier(uint16_t kind);
bool cfmt_token_is_type_name(uint16_t kind, StrView text);
bool cfmt_token_is_pointer_qualifier(uint16_t kind, bool attribute);
bool cfmt_token_is_function_like_keyword(uint16_t kind, bool attribute);
bool cfmt_token_is_label_string(uint16_t kind, StrView text);
bool cfmt_token_opens_block_or_list(uint16_t kind, uint8_t type, bool block);
bool cfmt_token_starts_parameter(uint16_t previous_kind, bool trailing_comment);
bool cfmt_token_is_line_comment(uint16_t kind, StrView text);

#ifdef __cplusplus
}
#endif

#endif
