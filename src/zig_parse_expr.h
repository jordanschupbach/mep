#ifndef MEP_ZIG_PARSE_EXPR_H
#define MEP_ZIG_PARSE_EXPR_H

#include "zig_parse_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Parse a fresh state and append the root node at index zero. */
void zig_parse_root(ZigParseState *parser, bool zon);

typedef enum ZigParseStatus {
    ZIG_PARSE_OK, ZIG_PARSE_INVALID, ZIG_PARSE_TOO_DEEP
} ZigParseStatus;

typedef struct ZigContainerMembers {
    size_t count;
    uint32_t first, second;
    bool trailing;
} ZigContainerMembers;

typedef struct ZigExprRules {
    ZigParseState *parser;
} ZigExprRules;

ZigParseStatus zig_parse_container_members(const ZigExprRules *rules, ZigContainerMembers *out);
ZigParseStatus zig_parse_c_style_container(const ZigExprRules *rules, bool *matched);

/* Success may return ZIG_INDEX_NONE when the current token does not start the rule. */
ZigParseStatus zig_parse_statement(const ZigExprRules *rules, bool block_level, ZigNodeIndex *out);
ZigParseStatus zig_parse_var_decl_proto(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_global_var_decl(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_container_field(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_fn_proto(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_block(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_block_expr(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_expression(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_assignment(const ZigExprRules *rules, bool destructure, ZigNodeIndex *out);
ZigParseStatus zig_parse_finish_assignment(const ZigExprRules *rules, ZigNodeIndex lhs, bool destructure,
                                           ZigNodeIndex *out);

ZigParseStatus zig_parse_type_expression(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_keyword_paren_expr(const ZigExprRules *rules, ZigTokenTag keyword, ZigNodeIndex *out);
ZigParseStatus zig_parse_error_union(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_builtin_call(const ZigExprRules *rules, ZigNodeIndex *out);

ZigParseStatus zig_parse_switch(const ZigExprRules *rules, bool labeled, ZigNodeIndex *out);
ZigParseStatus zig_parse_dot_initializer(const ZigExprRules *rules, ZigNodeIndex *out);
ZigParseStatus zig_parse_if_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out);
ZigParseStatus zig_parse_for_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out);
ZigParseStatus zig_parse_while_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out);
ZigParseStatus zig_parse_for_prefix(const ZigExprRules *rules, size_t *inputs);
ZigParseStatus zig_parse_while_continue(const ZigExprRules *rules, ZigNodeIndex *out);
ZigNodeIndex zig_parse_while_simple(ZigParseState *parser, ZigTokenIndex token, ZigNodeIndex condition,
                                    ZigNodeIndex continuation, ZigNodeIndex body);

#ifdef __cplusplus
}
#endif
#endif
