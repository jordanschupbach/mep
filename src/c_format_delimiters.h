#ifndef MEP_C_FORMAT_DELIMITERS_H
#define MEP_C_FORMAT_DELIMITERS_H

#include "c_format_cursor.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtDelimiterToken {
    void *token, *previous;
    uint16_t kind;
} CFmtDelimiterToken;

typedef struct CFmtLambdaTraits {
    bool type_name, attribute, identifier, literal, closes_scope;
} CFmtLambdaTraits;

typedef struct CFmtDelimiterParser {
    void *context;
    CFmtDelimiterToken (*current)(void *context);
    CFmtDelimiterToken (*describe)(void *token);
    void (*advance)(void *context);
    void (*flush_line)(void *context);
    uint16_t (*peek_non_comment)(void *context);
    CFmtLambdaTraits (*lambda_traits)(void *token);
    bool (*brace_is_block)(void *context);
    void (*child_block)(void *context);
    void (*mark_brace)(void *token, bool block);
    void (*finalize_type)(void *token, uint8_t type);
    bool single_line_enums;
} CFmtDelimiterParser;

bool cfmt_try_lambda(const CFmtDelimiterParser *parser);
bool cfmt_parse_braced_list(const CFmtDelimiterParser *parser, bool angle, bool enumeration);
bool cfmt_try_braced_list(const CFmtDelimiterParser *parser);
bool cfmt_parse_parens(const CFmtDelimiterParser *parser, uint8_t ampamp_type);
bool cfmt_try_cpp_attributes(const CFmtDelimiterParser *parser, CFmtCursor *cursor);
void cfmt_parse_square(const CFmtDelimiterParser *parser, bool lambda_intro);

#ifdef __cplusplus
}
#endif

#endif
