#ifndef MEP_CSHARP_EXPRESSION_GRAMMAR_H
#define MEP_CSHARP_EXPRESSION_GRAMMAR_H

#include "csharp_variable_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CS_EXPR_Expression = 0,
    CS_EXPR_Assignment = CS_EXPR_Expression,
    CS_EXPR_Lambda = CS_EXPR_Assignment,
    CS_EXPR_Conditional,
    CS_EXPR_Coalescing,
    CS_EXPR_ConditionalOr,
    CS_EXPR_ConditionalAnd,
    CS_EXPR_LogicalOr,
    CS_EXPR_LogicalXor,
    CS_EXPR_LogicalAnd,
    CS_EXPR_Equality,
    CS_EXPR_Relational,
    CS_EXPR_Shift,
    CS_EXPR_Additive,
    CS_EXPR_Multiplicative,
    CS_EXPR_Switch,
    CS_EXPR_Range,
    CS_EXPR_Unary,
    CS_EXPR_Cast,
    CS_EXPR_PointerIndirection,
    CS_EXPR_AddressOf,
    CS_EXPR_Primary,
} CsExpressionPrecedence;

typedef struct {
    bool (*dot_dot)(void* parser);
    bool (*anonymous_or_lambda)(void* parser);
    bool (*identifier)(void* parser);
} CsExpressionStartOps;

bool cs_expression_possible(void* parser, const CsUsingParserOps* tokens, const CsExpressionStartOps* ops,
                             bool allow_binary, bool allow_assignment);
bool cs_expression_invalid_subexpression(CsSyntaxKind kind);
bool cs_expression_right_associative(CsSyntaxKind op);
CsExpressionPrecedence cs_expression_precedence(CsSyntaxKind op);
CsGreenNode* cs_expression_statement(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                      CsGreenNode* attributes, CsGreenNode* expression, bool script);

typedef struct {
    CsSyntaxKind token;
    CsSyntaxKind expression;
} CsExpressionOperator;

typedef struct {
    CsExpressionOperator (*get_operator)(void* parser);
    CsGreenNode* (*eat_operator)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*precedence_error)(void* parser, CsGreenNode* token, bool pattern);
    CsGreenNode* (*as_type)(void* parser);
    CsGreenNode* (*special)(void* parser, CsSyntaxKind kind, CsGreenNode* left, CsGreenNode* token);
    bool (*can_start)(void* parser);
    CsGreenNode* (*subexpression)(void* parser, CsExpressionPrecedence precedence);
    CsGreenNode* (*conditional)(void* parser, CsGreenNode* left);
} CsExpressionContinueOps;

CsGreenNode* cs_expression_continue(void* parser, const CsUsingParserOps* tokens, const CsExpressionContinueOps* ops,
                                     CsGreenNode* left, CsExpressionPrecedence precedence);

CsExpressionOperator cs_expression_operator(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_expression_eat_operator(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                        CsSyntaxKind kind, CsGreenNode* (*triple_dot_error)(void*, CsGreenNode*));
bool cs_expression_dot_pair(const CsGreenNode* first, const CsGreenNode* second);

typedef struct {
    void (*mark)(void* context, bool original_branch);
    void (*rewind)(void* context, bool original_branch);
    void (*release_retry)(void* context);
    CsGreenNode* (*branch)(void* parser, bool force_access);
    bool (*forced_access)(void* parser);
    bool (*interpolation_colon)(void* parser);
    CsGreenNode* (*interpolation_error)(void* parser, CsGreenNode* expression);
    unsigned when_true_field;
} CsConditionalExpressionOps;

CsGreenNode* cs_expression_conditional(void* parser, const CsUsingParserOps* tokens,
                                        const CsConditionalExpressionOps* ops, void* context, CsSyntaxArena* arena,
                                        CsSyntaxBuilder* pending, CsGreenNode* left);

typedef struct {
    CsGreenNode* (*invalid)(void* parser, CsGreenNode* expression, CsSyntaxKind kind);
    CsGreenNode* (*missing_name)(void* parser);
    CsGreenNode* (*eat_range)(void* parser);
    bool (*can_start)(void* parser);
    bool (*await_expression)(void* parser);
    bool (*query)(void* parser);
    CsGreenNode* (*query_expression)(void* parser, CsExpressionPrecedence precedence);
    bool (*in_query)(void* parser);
    CsGreenNode* (*invalid_from)(void* parser);
    CsGreenNode* (*throw_expression)(void* parser);
    bool (*deconstruction)(void* parser, CsExpressionPrecedence precedence);
    CsGreenNode* (*declaration)(void* parser);
    CsGreenNode* (*primary)(void* parser, CsExpressionPrecedence precedence);
    CsGreenNode* (*subexpression)(void* parser, CsExpressionPrecedence precedence);
    CsGreenNode* (*continued)(void* parser, CsGreenNode* left, CsExpressionPrecedence precedence);
} CsUnaryExpressionOps;

CsGreenNode* cs_expression_subexpression(void* parser, const CsUsingParserOps* tokens,
                                          const CsUnaryExpressionOps* ops, CsExpressionPrecedence precedence);

typedef enum {
    CS_PRIMARY_NAME,
    CS_PRIMARY_LAMBDA,
    CS_PRIMARY_ANONYMOUS,
    CS_PRIMARY_DECLARATION,
    CS_PRIMARY_COLLECTION,
    CS_PRIMARY_INTERPOLATED,
    CS_PRIMARY_RAW,
    CS_PRIMARY_PAREN,
    CS_PRIMARY_NEW,
    CS_PRIMARY_STACKALLOC,
    CS_PRIMARY_TRY_LAMBDA,
    CS_PRIMARY_EXPRESSION,
} CsPrimaryProduction;

typedef enum {
    CS_PRIMARY_CURRENT_TEXT, CS_PRIMARY_EXPECTED, CS_PRIMARY_OPERATOR, CS_PRIMARY_FIXED_TEXT,
} CsPrimaryError;

typedef struct {
    CsGreenNode* (*parse)(void* parser, CsPrimaryProduction production);
    bool (*identifier)(void* parser);
    bool (*anonymous)(void* parser);
    bool (*lambda)(void* parser, CsExpressionPrecedence precedence);
    bool (*deconstruction)(void* parser, CsExpressionPrecedence precedence);
    bool (*field)(void* parser);
    CsGreenNode* (*type)(void* parser, bool allow_void);
    CsGreenNode* (*parenthesized_expression)(void* parser);
    CsGreenNode* (*error)(void* parser, CsGreenNode* expression, CsPrimaryError error, CsSyntaxKind kind);
} CsPrimaryExpressionOps;

CsGreenNode* cs_expression_primary(void* parser, const CsUsingParserOps* tokens, const CsPrimaryExpressionOps* ops,
                                    CsExpressionPrecedence precedence);

typedef struct {
    CsGreenNode* (*arguments)(void* parser, bool bracketed);
    CsGreenNode* (*name)(void* parser);
    CsGreenNode* (*missing_name)(void* parser);
    CsGreenNode* (*alias_dot)(void* parser);
    CsGreenNode* (*stray_alias)(void* parser);
    CsGreenNode* (*conditional_access)(void* parser, CsGreenNode* expression);
} CsPostfixExpressionOps;

CsGreenNode* cs_expression_postfix(void* parser, const CsUsingParserOps* tokens, const CsPostfixExpressionOps* ops,
                                    CsGreenNode* expression);

typedef struct {
    bool (*element_binding)(void* parser);
    CsGreenNode* (*arguments)(void* parser, bool bracketed);
    CsGreenNode* (*name)(void* parser);
    void (*mark)(void* context);
    void (*rewind)(void* context);
    void (*release)(void* context);
    CsGreenNode* (*nested)(void* parser, CsGreenNode* expression);
    CsGreenNode* (*assignment)(void* parser, CsExpressionOperator op, CsGreenNode* expression);
} CsConditionalAccessOps;

CsGreenNode* cs_expression_conditional_access(void* parser, const CsUsingParserOps* tokens,
                                               const CsConditionalAccessOps* ops, void* context, CsGreenNode* primary);

typedef struct {
    CsGreenNode* (*eat_as)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*items)(void* parser, CsGreenNode** open, bool indexer, bool empty_indexer);
} CsArgumentListOps;

bool cs_expression_argument_list_end(CsSyntaxKind kind);
bool cs_expression_argument_ref_kind(CsSyntaxKind kind);
CsGreenNode* cs_expression_argument_list(void* parser, const CsUsingParserOps* tokens, const CsArgumentListOps* ops,
                                          bool indexer);

typedef struct {
    bool (*ref_lambda)(void* parser);
    CsGreenNode* (*missing)(void* parser, bool indexer);
    CsGreenNode* (*expression)(void* parser, bool declaration_allowed);
} CsArgumentExpressionOps;

CsGreenNode* cs_expression_argument(void* parser, const CsUsingParserOps* tokens, const CsArgumentExpressionOps* ops,
                                     bool indexer);

typedef struct {
    void (*attributes)(void* parser);
    void (*modifiers)(void* parser);
    bool (*type)(void* parser);
    void (*identifier)(void* parser);
} CsLambdaScanOps;

bool cs_expression_scan_simple_lambda(void* parser, const CsUsingParserOps* tokens,
                                       bool (*identifier)(void*, CsGreenNode*), CsExpressionPrecedence precedence);
bool cs_expression_scan_typed_lambda(void* parser, const CsUsingParserOps* tokens, const CsLambdaScanOps* ops);

typedef struct {
    bool (*cast)(void* parser);
    void (*rewind)(void* checkpoint);
    CsGreenNode* (*type)(void* parser);
    CsGreenNode* (*cast_operand)(void* parser);
    CsGreenNode* (*element)(void* parser, bool first);
    CsGreenNode* (*recover)(void* parser, CsGreenNode* expression);
    CsGreenNode* (*missing_element)(void* parser);
} CsParenExpressionOps;

CsGreenNode* cs_expression_parenthesized(void* parser, const CsUsingParserOps* tokens, const CsParenExpressionOps* ops,
                                          void* checkpoint, CsSyntaxArena* arena, CsSyntaxBuilder* tuple);

bool cs_expression_await(void* parser, const CsUsingParserOps* tokens, bool asynchronous);
bool cs_expression_anonymous_method(void* parser, const CsUsingParserOps* tokens);
bool cs_expression_deconstruction_start(const CsGreenNode* token, CsExpressionPrecedence precedence);
bool cs_expression_scan_deconstruction(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*));

CsGreenNode* cs_expression_assignment(void* parser, const CsUsingParserOps* tokens, CsSyntaxKind kind,
                                       CsGreenNode* left, CsGreenNode* op, bool (*lambda)(void*),
                                       CsGreenNode* (*rhs)(void*));
CsGreenNode* cs_expression_declaration(void* parser, const CsUsingParserOps* tokens, CsTypeParseMode mode,
                                        bool scoped, CsGreenNode* (*type)(void*, CsTypeParseMode),
                                        CsGreenNode* (*designation)(void*));
CsGreenNode* cs_expression_throw(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*operand)(void*));
CsGreenNode* cs_expression_is(CsGreenNode* left, CsGreenNode* op, CsGreenNode* right);

CsGreenNode* cs_expression_collection(void* parser, const CsUsingParserOps* tokens,
                                       CsGreenNode* (*elements)(void*, CsGreenNode**));
CsGreenNode* cs_expression_collection_element(void* parser, const CsUsingParserOps* tokens,
                                               CsGreenNode* (*arguments)(void*), CsGreenNode* (*range)(void*));

typedef struct {
    CsGreenNode* (*anonymous_members)(void* parser, CsGreenNode** open);
    bool (*implicit_object)(void* parser);
    CsGreenNode* (*type)(void* parser);
    CsGreenNode* (*initializer)(void* parser, bool array);
    CsGreenNode* (*arguments)(void* parser);
    CsGreenNode* (*missing_arguments)(void* parser, bool report_error);
    bool (*progress)(void* parser, int* previous);
    CsGreenNode* (*invalid_size)(void* parser);
} CsCreationExpressionOps;

CsGreenNode* cs_expression_new(void* parser, const CsUsingParserOps* tokens, const CsCreationExpressionOps* ops,
                                CsSyntaxArena* arena, CsSyntaxBuilder* commas);
bool cs_expression_implicit_object(void* parser, const CsUsingParserOps* tokens, bool (*tuple)(void*));
CsGreenNode* cs_expression_anonymous_member(void* parser, const CsUsingParserOps* tokens,
                                             CsGreenNode* (*name)(void*));

typedef enum {
    CS_INITIALIZER_WITH, CS_INITIALIZER_OBJECT_OR_COLLECTION, CS_INITIALIZER_COMPLEX, CS_INITIALIZER_ARRAY
} CsInitializerMode;

CsGreenNode* cs_expression_initializer(void* parser, const CsUsingParserOps* tokens, CsInitializerMode mode,
                                        CsGreenNode* (*items)(void*, CsGreenNode**, CsInitializerMode),
                                        unsigned left_field);
CsGreenNode* cs_expression_with(CsGreenNode* receiver, CsGreenNode* keyword, CsGreenNode* initializer);

typedef struct {
    CsGreenNode* (*initializer)(void* parser, CsInitializerMode mode);
    CsGreenNode* (*bracket_arguments)(void* parser);
    bool (*named)(void* parser);
    CsGreenNode* (*colon_as_equals)(void* parser);
    CsGreenNode* (*ref_expression)(void* parser);
} CsInitializerMemberOps;

CsGreenNode* cs_expression_initializer_member(void* parser, const CsUsingParserOps* tokens,
                                                const CsInitializerMemberOps* ops);

typedef struct {
    CsGreenNode* (*type)(void* parser);
    CsGreenNode* (*initializer)(void* parser);
    bool (*progress)(void* parser, int* previous);
    CsGreenNode* (*invalid_size)(void* parser);
    CsGreenNode* (*invalid_comma)(void* parser, CsGreenNode* comma);
} CsStackAllocOps;

CsGreenNode* cs_expression_stackalloc(void* parser, const CsUsingParserOps* tokens, const CsStackAllocOps* ops);

bool cs_expression_anonymous_async_modifier(CsSyntaxKind next);
bool cs_expression_anonymous_modifiers(void* parser, const CsUsingParserOps* tokens, CsSyntaxBuilder* modifiers);
CsGreenNode* cs_expression_anonymous_body(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                           CsGreenNode* modifiers, CsGreenNode* (*parameters)(void*),
                                           CsGreenNode* (*block)(void*));
bool cs_expression_retry_nullable_lambda(const CsGreenNode* lambda, CsSyntaxKind next, unsigned return_type_field);

typedef struct {
    CsGreenNode* (*return_type)(void* parser);
    CsGreenNode* (*parameters)(void* parser);
    CsGreenNode* (*converted_name)(void* parser);
    CsGreenNode* (*block)(void* parser);
    CsGreenNode* (*ref_expression)(void* parser);
} CsLambdaExpressionOps;

CsGreenNode* cs_expression_lambda(void* parser, const CsUsingParserOps* tokens, const CsLambdaExpressionOps* ops,
                                    CsGreenNode* attributes, CsGreenNode* modifiers);
CsGreenNode* cs_expression_lambda_parameters(void* parser, const CsUsingParserOps* tokens,
                                               CsGreenNode* (*items)(void*, CsGreenNode**));

typedef struct {
    bool (*identifier)(void* parser);
    bool (*function_pointer)(void* parser);
} CsLambdaParameterLookahead;

bool cs_expression_lambda_parameter_start(void* parser, const CsUsingParserOps* tokens,
                                           const CsLambdaParameterLookahead* ops);
bool cs_expression_lambda_parameter_type(void* parser, const CsUsingParserOps* tokens,
                                          const CsLambdaParameterLookahead* ops);
CsGreenNode* cs_expression_lambda_parameter(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                              CsGreenNode* (*modifiers)(void*), CsGreenNode* (*type)(void*));
bool cs_expression_query_clause(CsSyntaxKind kind);
bool cs_expression_query_keyword(CsSyntaxKind kind);

bool cs_expression_query_after_from(void* parser, const CsUsingParserOps* tokens, bool variable, bool member,
                                     bool (*typed_from)(void*));
CsGreenNode* cs_expression_query(void* parser, CsExpressionPrecedence precedence,
                                   CsGreenNode* (*from)(void*), CsGreenNode* (*body)(void*),
                                   CsGreenNode* (*precedence_error)(void*, CsGreenNode*));
CsGreenNode* cs_expression_query_body(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                        CsSyntaxBuilder* clauses, CsGreenNode* (*clause)(void*, CsSyntaxKind));

typedef struct {
    CsGreenNode* (*invalid_from_name)(void* parser, CsGreenNode* token);
    CsGreenNode* (*reserved_name)(void* parser);
    CsGreenNode* (*expected_contextual)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*missing_select)(void* parser);
    CsGreenNode* (*missing_name)(void* parser);
    CsGreenNode* (*order_by)(void* parser);
    CsGreenNode* (*body)(void* parser);
} CsQueryClauseOps;

CsGreenNode* cs_expression_query_clause_parse(void* parser, const CsUsingParserOps* tokens,
                                               const CsQueryClauseOps* ops, CsSyntaxKind kind);
CsGreenNode* cs_expression_query_order_by(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                         CsSyntaxBuilder* orderings);

typedef struct {
    bool (*possible)(void* context);
    CsGreenNode* (*element)(void* context);
    bool (*abort)(void* context, CsGreenNode* element);
    bool (*skip)(void* context, CsGreenNode** open, CsSyntaxBuilder* list,
                 CsSyntaxKind expected, CsSyntaxKind close);
    bool (*progress)(void* parser, int* previous);
    CsGreenNode* (*semicolon)(void* parser);
} CsSeparatedListOps;

bool cs_expression_separated_list(void* parser, const CsUsingParserOps* tokens, const CsSeparatedListOps* ops,
                                   void* context, CsSyntaxBuilder* list, CsGreenNode** open, CsSyntaxKind close,
                                   bool trailing, bool require_element, bool semicolons);

bool cs_expression_scan_cast(void* parser, const CsUsingParserOps* tokens, bool pattern, bool switch_arm,
                               CsTypeScan (*scan_type)(void*, bool), bool (*subpattern)(void*));

typedef struct {
    CsGreenNode* (*attributes)(void* parser);
    void (*return_type)(void* parser);
    bool (*parameters)(void* parser, CsExpressionPrecedence precedence);
    unsigned close_bracket_field;
} CsLambdaLookaheadOps;

bool cs_expression_lambda_lookahead(void* parser, const CsUsingParserOps* tokens, const CsLambdaLookaheadOps* ops,
                                      CsExpressionPrecedence precedence);
CsGreenNode* cs_expression_consume_unexpected(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                               CsSyntaxBuilder* trailing, CsGreenNode* node,
                                               CsGreenNode* (*error)(void*, CsGreenNode*, CsGreenNode*));
bool cs_expression_contains_error(CsGreenNode* node, CsSyntaxBuilder* pending, bool (*is_error)(uint16_t),
                                   bool* found);

#ifdef __cplusplus
}
#endif

#endif
