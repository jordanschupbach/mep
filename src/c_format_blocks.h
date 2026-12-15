#ifndef MEP_C_FORMAT_BLOCKS_H
#define MEP_C_FORMAT_BLOCKS_H

#include "c_format_cursor.h"
#include "c_format_delimiters.h"
#include "c_format_unwrapped.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtBraceKind {
    CFMT_BRACE_UNKNOWN,
    CFMT_BRACE_BLOCK,
    CFMT_BRACE_INITIALIZER,
} CFmtBraceKind;

typedef struct CFmtBraceTraits {
    CFmtBraceKind brace;
    unsigned column;
    bool enum_open, init_open, statement_macro, literal, binary_operator;
    bool unescaped_newline, directive_stops_scan;
} CFmtBraceTraits;

typedef ARRAY(bool) CFmtDeclarationStack;

typedef struct CFmtBlockParser {
    const CFmtDelimiterParser *delimiters;
    CFmtUnwrappedBuilder *builder;
    CFmtCursor *cursor;
    CFmtDeclarationStack *declarations;
    CFmtBraceTraits (*traits)(void *token);
    void (*set_brace)(void *token, CFmtBraceKind brace);
    void (*set_current)(void *context, void *token);
    void (*advance_level)(void *context, int level);
    void (*structural_element)(void *context, const void *opening, bool *do_while, bool *label);
    bool (*is_attribute)(void *token);
    void (*flush_comments)(void *context, bool newline_before_next);
    void (*clear_previous)(void *context);
    bool indent_case_labels;
} CFmtBlockParser;

void cfmt_declaration_enter(CFmtDeclarationStack *stack, CFmtUnwrappedLine *line, bool declaration);
void cfmt_declaration_leave(CFmtDeclarationStack *stack, CFmtUnwrappedLine *line);
void cfmt_declaration_free(CFmtDeclarationStack *stack);

void cfmt_calculate_brace_types(const CFmtBlockParser *parser, bool expect_class_body);
void cfmt_parse_file(const CFmtBlockParser *parser);
void cfmt_parse_level(const CFmtBlockParser *parser, const void *opening);
void cfmt_parse_block(const CFmtBlockParser *parser, bool declaration, unsigned add_levels, bool munch_semi);
void cfmt_parse_child_block(const CFmtBlockParser *parser);

#ifdef __cplusplus
}
#endif

#endif
