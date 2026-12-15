#ifndef MEP_ZIG_CHECK_RULES_H
#define MEP_ZIG_CHECK_RULES_H

#include "zig_ast_layout.h"
#include "zig_ast_metadata.h"
#include "zig_ast_records.h"
#include "zig_check_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigCheckBuiltinAction {
    ZIG_CHECK_BUILTIN_ERROR,
    ZIG_CHECK_BUILTIN_NORMAL,
    ZIG_CHECK_BUILTIN_IMPORT,
    ZIG_CHECK_BUILTIN_FIELD,
    ZIG_CHECK_BUILTIN_TYPEOF,
    ZIG_CHECK_BUILTIN_C_IMPORT,
} ZigCheckBuiltinAction;

/* On failure, writes the diagnostic message to error. */
ZigCheckBuiltinAction zig_check_builtin_action(StrView name, size_t arguments, bool in_function,
                                               bool in_c_import, Str *error);
const char *zig_check_import_path_error(StrView literal);

typedef enum ZigCheckComptimeAction {
    ZIG_CHECK_COMPTIME_WRAP,
    ZIG_CHECK_COMPTIME_DIRECT,
    ZIG_CHECK_COMPTIME_IDENTIFIER,
    ZIG_CHECK_COMPTIME_BLOCK,
} ZigCheckComptimeAction;

ZigCheckComptimeAction zig_check_comptime_action(ZigNodeTag tag);

bool zig_check_is_noreturn(ZigAstView tree, StrView source, ZigNodeIndex node);
bool zig_check_valid_lvalue(ZigAstView tree, StrView source, ZigNodeIndex node);

typedef enum ZigCheckStatementAction {
    ZIG_CHECK_STMT_EXPRESSION,
    ZIG_CHECK_STMT_VARIABLE,
    ZIG_CHECK_STMT_DESTRUCTURE,
    ZIG_CHECK_STMT_DEFER,
    ZIG_CHECK_STMT_ERRDEFER,
    ZIG_CHECK_STMT_ASSIGN,
    ZIG_CHECK_STMT_ASSIGN_OP,
    ZIG_CHECK_STMT_WHILE,
    ZIG_CHECK_STMT_FOR,
} ZigCheckStatementAction;

typedef bool ZigCheckVisitStatementFn(void *context, ZigCheckStatementAction action, ZigNodeIndex node);
typedef void ZigCheckUnreachableFn(void *context, ZigNodeIndex node, ZigNodeIndex reason);

bool zig_check_visit_statements(ZigAstView tree, StrView source, ZigNodeSlice statements,
                                ZigCheckVisitStatementFn *visit, ZigCheckUnreachableFn *unreachable,
                                void *context);

typedef enum ZigCheckOperandMode {
    ZIG_CHECK_OPERAND_EXPRESSION,
    ZIG_CHECK_OPERAND_COMPTIME,
    ZIG_CHECK_OPERAND_REACHABLE_COMPTIME,
} ZigCheckOperandMode;

typedef struct ZigCheckOperand {
    ZigNodeIndex node;
    ZigCheckResultInfo info;
    ZigCheckOperandMode mode;
} ZigCheckOperand;

typedef struct ZigCheckOperands {
    ZigCheckOperand items[6];
    size_t count;
    ZigNodeIndex unknown_array_length;
} ZigCheckOperands;

/* Returns false for expressions requiring a specialized visitor. */
bool zig_check_expression_operands(ZigAstView tree, StrView source, ZigNodeIndex index,
                                   ZigCheckResultInfo info, ZigCheckOperands *operands);

typedef struct ZigCheckSwitchValidation {
    const char *error;
    uint32_t error_index;
    bool error_is_token;
    const char *note;
    uint32_t note_index;
    bool note_is_token;
    bool reference_payload;
} ZigCheckSwitchValidation;

ZigCheckSwitchValidation zig_check_switch_prongs(ZigAstView tree, StrView source, ZigNodeSlice cases,
                                                bool error_switch);

typedef struct ZigCheckDeclValidation {
    const char *error;
    uint32_t error_index;
    bool error_is_token;
    bool is_extern;
    ZigNodeIndex operands[5];
    size_t operand_count;
} ZigCheckDeclValidation;

ZigCheckDeclValidation zig_check_global_declaration(ZigAstView tree, StrView source, ZigNodeIndex node);
ZigCheckDeclValidation zig_check_function_declaration(ZigAstView tree, StrView source, ZigNodeIndex node,
                                                     bool is_type, bool has_body);

typedef enum ZigCheckParameterKind {
    ZIG_CHECK_PARAM_END,
    ZIG_CHECK_PARAM_VISIT,
    ZIG_CHECK_PARAM_MISSING_TOKEN,
    ZIG_CHECK_PARAM_MISSING_NODE,
    ZIG_CHECK_PARAM_AMBIGUOUS,
} ZigCheckParameterKind;

typedef struct ZigCheckParameter {
    ZigCheckParameterKind kind;
    ZigTokenIndex name;
    ZigNodeIndex type;
    uint32_t error_index;
} ZigCheckParameter;

ZigParameterIterator zig_check_parameters(ZigAstView tree, const ZigFnRecord *function);
ZigCheckParameter zig_check_parameter_next(ZigParameterIterator *iterator, StrView source, bool named);

typedef enum ZigCheckFieldKind {
    ZIG_CHECK_FIELD_STRUCT, ZIG_CHECK_FIELD_TUPLE, ZIG_CHECK_FIELD_UNION, ZIG_CHECK_FIELD_ENUM
} ZigCheckFieldKind;

typedef struct ZigCheckFieldValidation {
    ZigNodeIndex type;
    ZigCheckDeclValidation checks;
    bool suggest_tagged_union;
} ZigCheckFieldValidation;

ZigNodeIndex zig_check_first_tuple_field(ZigAstView tree, ZigNodeSlice members);
ZigCheckFieldValidation zig_check_container_field(ZigAstView tree, ZigNodeIndex member,
                                                 ZigCheckFieldKind kind, ZigTokenTag layout, bool tagged);

typedef enum ZigCheckContainerKind {
    ZIG_CHECK_CONTAINER_UNKNOWN, ZIG_CHECK_CONTAINER_STRUCT, ZIG_CHECK_CONTAINER_UNION,
    ZIG_CHECK_CONTAINER_ENUM, ZIG_CHECK_CONTAINER_OPAQUE,
} ZigCheckContainerKind;

typedef enum ZigCheckMemberKind {
    ZIG_CHECK_MEMBER_OTHER, ZIG_CHECK_MEMBER_FIELD, ZIG_CHECK_MEMBER_VARIABLE,
    ZIG_CHECK_MEMBER_FUNCTION, ZIG_CHECK_MEMBER_COMPTIME, ZIG_CHECK_MEMBER_TEST,
} ZigCheckMemberKind;

typedef struct ZigCheckMember {
    ZigCheckMemberKind kind;
    ZigTokenIndex name;
    bool is_mutable;
} ZigCheckMember;

ZigCheckContainerKind zig_check_container_kind(ZigAstView tree, ZigTokenIndex token);
const char *zig_check_container_name(ZigCheckContainerKind kind);
ZigCheckMember zig_check_container_member(ZigAstView tree, ZigNodeIndex node, ZigCheckContainerKind container);

typedef struct ZigCheckCapture {
    ZigTokenIndex name, next, tag_name;
    bool by_reference, discarded;
} ZigCheckCapture;

typedef struct ZigCheckForInput {
    ZigCheckCapture capture;
    ZigNodeIndex first, second;
    bool bounded;
    const char *error;
    ZigTokenIndex error_token;
} ZigCheckForInput;

ZigCheckCapture zig_check_capture(ZigAstView tree, StrView source, ZigTokenIndex token);
ZigCheckForInput zig_check_for_input(ZigAstView tree, StrView source, ZigNodeIndex input, ZigTokenIndex token);

/* Selects a switch whose operand is the captured error, with the requested label form. */
bool zig_check_error_switch(ZigAstView tree, StrView source, ZigNodeIndex node,
                            ZigTokenIndex capture, bool needs_label, ZigSwitchRecord *out);

typedef enum ZigCheckLocalKind {
    ZIG_CHECK_LOCAL_EXPRESSION, ZIG_CHECK_LOCAL_DISCARD, ZIG_CHECK_LOCAL_DECLARATION
} ZigCheckLocalKind;

typedef struct ZigCheckLocal {
    ZigCheckLocalKind kind;
    ZigTokenIndex name, comptime;
    ZigNodeIndex type, align, initializer;
    bool constant, introduces_binding;
    bool invalid_name;
    ZigCheckDeclValidation restrictions;
    const char *comptime_error;
    const char *comptime_warning;
} ZigCheckLocal;

bool zig_check_is_discard(ZigAstView tree, StrView source, ZigNodeIndex node);
ZigCheckLocal zig_check_local_declaration(ZigAstView tree, StrView source, ZigNodeIndex node,
                                         bool destructure, bool in_comptime);

bool zig_check_scan_namespace(ZigAstView tree, StrView source, ZigNodeSlice members, ZigCheckContainerKind kind,
                              ZigCheckScopeStack *stack, int scope_index, int result_scope, ZigCheckResult *result);
bool zig_check_error_set(ZigAstView tree, StrView source, ZigNodeIndex node, ZigCheckResult *result);

#ifdef __cplusplus
}
#endif
#endif
