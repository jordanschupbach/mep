#ifndef MEP_C_FORMAT_STATEMENTS_H
#define MEP_C_FORMAT_STATEMENTS_H

#include "c_format_delimiters.h"
#include "c_format_unwrapped.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtStatementParser {
    const CFmtDelimiterParser *delimiters;
    CFmtUnwrappedBuilder *builder;
    void (*structural_element)(void *context);
    void (*block)(void *context);
    void (*attributes)(void *context);
    void (*mark_previous_right_brace)(void *context, uint8_t type);
    uint16_t (*previous_kind)(void *context);
    bool (*has_pending_comments)(void *context);
    bool (*is_except)(void *context);
    bool wrap_before_else, wrap_before_while, wrap_after_case_label, single_line_loops;
} CFmtStatementParser;

void cfmt_parse_if(const CFmtStatementParser *parser);
void cfmt_parse_try(const CFmtStatementParser *parser);
void cfmt_parse_for_or_while(const CFmtStatementParser *parser);
void cfmt_parse_do_while(const CFmtStatementParser *parser);
void cfmt_parse_label(const CFmtStatementParser *parser, bool left_align);
void cfmt_parse_case(const CFmtStatementParser *parser);
void cfmt_parse_switch(const CFmtStatementParser *parser);

#ifdef __cplusplus
}
#endif

#endif
