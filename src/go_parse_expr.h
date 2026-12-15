#ifndef MEP_GO_PARSE_EXPR_H
#define MEP_GO_PARSE_EXPR_H

#include "go_parse_cursor.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoParseTypeParam {
    GoAstIdent *name;
    GoAstNode *type;
} GoParseTypeParam;

/** @brief Splits the first type parameter from syntax shared with array lengths. */
GoParseTypeParam go_parse_extract_name(GoAstStorage *nodes, GoAstNode *expr, bool force);
/** @brief Builds an index expression, taking the list storage for multiple indices. */
GoAstNode *go_parse_pack_index(GoAstStorage *nodes, GoAstNode *expr, GoAstPos open,
                             GoAstNodeArray *indices, GoAstPos close);
/** @brief Recognizes a type switch guard and reports the position of an invalid '='. */
bool go_parse_type_switch_guard(const GoAstNode *stmt, GoAstPos *invalid_assign);

/** @brief Shared state for recursive grammar rules. NULL node results signal bailout. */
typedef struct GoParseExprRules {
    int *level;
    bool *in_rhs;
    GoAstImportSpecArray *imports;
    const uint64_t *expr_end;
    const uint64_t *stmt_start;
} GoParseExprRules;

/** @brief Parses an operand and its suffixes, with an optional already parsed operand. */
GoAstNode *go_parse_primary(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr);
GoAstNode *go_parse_binary(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *expr, int precedence);
GoAstNode *go_parse_rhs(GoParseCursor *cursor, const GoParseExprRules *rules);

/** @brief A successful optional type parse may set *type to NULL on an unrelated token. */
bool go_parse_try_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode **type);
GoAstNode *go_parse_type(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstNode *go_parse_type_name(GoParseCursor *cursor, GoAstIdent *name);
GoAstNode *go_parse_type_instance(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type);
GoAstNode *go_parse_qualified_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdent *name);
GoAstNode *go_parse_array_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstPos open, GoAstNode *len);
GoParseTypeParam go_parse_array_field(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstIdent *name);
GoAstNode *go_parse_dots_type(GoParseCursor *cursor, const GoParseExprRules *rules);

GoAstStructType *go_parse_struct_type(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstInterfaceType *go_parse_interface_type(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstFuncType *go_parse_func_type(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstNode *go_parse_embedded_elem(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNode *type);
bool go_parse_parameters(GoParseCursor *cursor, const GoParseExprRules *rules, bool result, GoAstFieldList **out);
bool go_parse_type_parameters(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstFieldList **out);

bool go_parse_parameter_list(GoParseCursor *cursor, const GoParseExprRules *rules, GoParseTypeParam first,
                             GoToken closing, bool variadic, GoAstFieldArray *fields);
bool go_parse_generic_type(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstTypeSpec *spec,
                           GoAstPos open, GoParseTypeParam first);

typedef enum GoParseStmtMode {
    GO_PARSE_BASIC, GO_PARSE_LABEL, GO_PARSE_RANGE,
} GoParseStmtMode;

bool go_parse_expr_list(GoParseCursor *cursor, const GoParseExprRules *rules, bool in_rhs, GoAstNodeArray *out);
GoAstNode *go_parse_simple_stmt(GoParseCursor *cursor, const GoParseExprRules *rules, GoParseStmtMode mode,
                                bool *is_range);
GoAstNode *go_parse_call_stmt(GoParseCursor *cursor, const GoParseExprRules *rules, GoToken token);
GoAstNode *go_parse_return_stmt(GoParseCursor *cursor, const GoParseExprRules *rules);
bool go_parse_stmt_expr(GoParseCursor *cursor, GoAstNode *stmt, StrView expected, GoAstNode **out);
bool go_parse_stmt_list(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstNodeArray *out);
GoAstBlockStmt *go_parse_block(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstNode *go_parse_if_stmt(GoParseCursor *cursor, const GoParseExprRules *rules);

GoAstNode *go_parse_stmt(GoParseCursor *cursor, const GoParseExprRules *rules);
GoAstNode *go_parse_decl(GoParseCursor *cursor, const GoParseExprRules *rules, const uint64_t sync[2]);

#ifdef __cplusplus
}
#endif
#endif
