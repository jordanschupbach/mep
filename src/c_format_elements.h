#ifndef MEP_C_FORMAT_ELEMENTS_H
#define MEP_C_FORMAT_ELEMENTS_H

#include "base/str.h"
#include "c_format_blocks.h"
#include "c_format_statements.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtElementToken {
    StrView text;
    uint8_t type;
    bool identifier, type_name;
} CFmtElementToken;

typedef struct CFmtElementParser {
    const CFmtBlockParser *blocks;
    const CFmtStatementParser *statements;
    CFmtElementToken (*describe)(void *token);
    void (*finalize)(void *token);
    void (*break_before)(void *token);
    bool (*followed_by_newline)(void *context);
    bool wrap_extern, wrap_function, indent_goto_labels;
    bool wrap_enum, wrap_struct, wrap_union;
} CFmtElementParser;

void cfmt_parse_element(const CFmtElementParser *parser, const void *opening, bool *do_while, bool *label);

#ifdef __cplusplus
}
#endif

#endif
