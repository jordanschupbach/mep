#ifndef MEP_CSHARP_STATEMENT_GRAMMAR_H
#define MEP_CSHARP_STATEMENT_GRAMMAR_H

#include "csharp_parser_directives.h"
#include "csharp_variable_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CS_STMT_FIXED, CS_STMT_BREAK, CS_STMT_CONTINUE, CS_STMT_TRY, CS_STMT_CHECKED, CS_STMT_DO,
    CS_STMT_FOR, CS_STMT_FOREACH, CS_STMT_GOTO, CS_STMT_IF, CS_STMT_ELSE, CS_STMT_LOCK,
    CS_STMT_RETURN, CS_STMT_SWITCH, CS_STMT_THROW, CS_STMT_UNSAFE, CS_STMT_USING, CS_STMT_WHILE,
    CS_STMT_BLOCK, CS_STMT_IDENTIFIER, CS_STMT_REST
} CsStatementProduction;

CsGreenNode* cs_statement_dispatch(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                    void* context, CsGreenNode* (*parse)(void*, CsStatementProduction));
bool cs_statement_definite(CsSyntaxKind kind);
bool cs_statement_possible(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*),
                           bool (*expression)(void*));

typedef enum {
    CS_CONTEXT_FOREACH, CS_CONTEXT_USING, CS_CONTEXT_LABEL, CS_CONTEXT_YIELD, CS_CONTEXT_EXPRESSION, CS_CONTEXT_QUERY
} CsContextStatement;

typedef struct {
    bool (*identifier)(void* context);
    bool (*await_expression)(void* context);
    bool (*query)(void* context);
    CsGreenNode* (*parse)(void* context, CsContextStatement production, CsGreenNode* await_token);
} CsContextStatementOps;

bool cs_statement_await_using(void* parser, const CsUsingParserOps* tokens);
bool cs_statement_yield(void* parser, const CsUsingParserOps* tokens);
bool cs_statement_label(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*), void* context);
bool cs_statement_unsafe(void* parser, const CsUsingParserOps* tokens);
bool cs_statement_using_block(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_statement_contextual(void* parser, const CsUsingParserOps* tokens,
                                      const CsContextStatementOps* ops, void* context);

typedef struct {
    bool (*switch_section)(void* parser);
    bool (*progress)(void* parser, int* previous);
    bool (*possible)(void* parser);
    CsGreenNode* (*statement)(void* parser);
    bool (*skip)(void* parser, CsSyntaxBuilder* statements, CsGreenNode** trivia);
} CsStatementListOps;

bool cs_statement_list(void* parser, const CsUsingParserOps* tokens, const CsStatementListOps* ops,
                        CsGreenNode** previous, CsSyntaxBuilder* statements, bool stop_on_switch);

typedef struct {
    CsGreenNode* (*missing_accessor_brace)(void* parser);
    void (*statements)(void* parser, CsGreenNode** open, CsSyntaxBuilder* list);
} CsBlockParserOps;

CsGreenNode* cs_statement_block(void* parser, const CsUsingParserOps* tokens, const CsBlockParserOps* ops,
                                 CsSyntaxArena* arena, CsSyntaxBuilder* statements, CsGreenNode* attributes,
                                 bool method_body, bool accessor_body);

typedef enum { CS_TRY_BLOCK, CS_CATCH_DECLARATION, CS_CATCH_FILTER, CS_CATCH_BLOCK } CsTryTerminator;
typedef struct CsTryParserOps {
    CsGreenNode* (*block)(void* parser);
    bool (*identifier)(void* parser);
    CsGreenNode* (*filter_expression)(void* parser);
    bool (*contains_error)(CsGreenNode* block);
    CsGreenNode* (*missing_handler)(void* parser, CsGreenNode* block);
    uint32_t (*enter)(void* parser, CsTryTerminator state);
    void (*restore)(void* parser, uint32_t state);
} CsTryParserOps;

CsGreenNode* cs_statement_try(void* parser, const CsUsingParserOps* tokens, const CsTryParserOps* ops,
                               CsSyntaxArena* arena, CsSyntaxBuilder* catches, CsGreenNode* attributes);
bool cs_statement_try_end(CsSyntaxKind kind, bool declaration);

typedef struct CsJumpStatementOps {
    CsGreenNode* (*ref_expression)(void* parser);
    CsGreenNode* (*empty_yield)(void* parser, CsGreenNode* keyword);
    CsGreenNode* (*statement)(void* parser);
} CsJumpStatementOps;

CsGreenNode* cs_statement_jump(void* parser, const CsUsingParserOps* tokens, const CsJumpStatementOps* ops,
                                CsGreenNode* attributes, CsSyntaxKind keyword);

typedef struct CsConditionStatementOps {
    CsGreenNode* (*parenthesized_expression)(void* parser);
    CsGreenNode* (*embedded_statement)(void* parser);
    CsGreenNode* (*missing_if)(void* parser);
    CsGreenNode* (*expression_statement)(void* parser);
} CsConditionStatementOps;

CsGreenNode* cs_statement_if(void* parser, const CsUsingParserOps* tokens, const CsConditionStatementOps* ops,
                              CsGreenNode* attributes, CsSyntaxBuilder* stack);
CsGreenNode* cs_statement_misplaced_else(void* parser, const CsUsingParserOps* tokens,
                                          const CsConditionStatementOps* ops, CsGreenNode* attributes);
CsGreenNode* cs_statement_lock(void* parser, const CsUsingParserOps* tokens,
                                const CsConditionStatementOps* ops, CsGreenNode* attributes);

typedef struct CsLoopParserOps {
    CsGreenNode* (*embedded)(void* parser);
    CsGreenNode* (*condition)(void* parser, bool do_while);
    CsGreenNode* (*foreach_keyword)(void* parser, CsGreenNode* incorrect);
    CsGreenNode* (*foreach_variable)(void* parser);
    CsGreenNode* (*in_keyword)(void* parser, CsGreenNode* variable);
    unsigned type_field;
    unsigned designation_field;
    unsigned identifier_field;
    unsigned underscore_field;
} CsLoopParserOps;

CsGreenNode* cs_statement_while(void* parser, const CsUsingParserOps* tokens, const CsLoopParserOps* ops,
                                 CsGreenNode* attributes, bool do_while);
bool cs_statement_for_looks_like_foreach(void* parser, const CsUsingParserOps* tokens, bool (*scan_type)(void*));
CsGreenNode* cs_statement_foreach(void* parser, const CsUsingParserOps* tokens, const CsLoopParserOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsGreenNode* await_token);

typedef struct CsForParserOps {
    bool (*scan_type)(void* parser);
    bool (*identifier)(void* parser);
    bool (*query)(void* parser);
    void (*rewind)(void* checkpoint);
    CsGreenNode* (*declaration)(void* parser);
    CsGreenNode* (*expressions)(void* parser, CsGreenNode** start, bool allow_semicolon);
    CsGreenNode* (*eat_as_semicolon)(void* parser);
    CsGreenNode* (*skip_separator)(void* parser);
    CsGreenNode* (*leading_skipped)(void* parser, CsGreenNode* node, CsGreenNode* skipped);
    CsGreenNode* (*embedded)(void* parser);
} CsForParserOps;

bool cs_statement_for_declaration(void* parser, const CsUsingParserOps* tokens, const CsForParserOps* ops,
                                   void* checkpoint);
CsGreenNode* cs_statement_for(void* parser, const CsUsingParserOps* tokens, const CsForParserOps* ops,
                               bool (*is_declaration)(void*), CsSyntaxArena* arena, CsSyntaxBuilder* skipped,
                               CsGreenNode* attributes);

CsGreenNode* cs_statement_keyword_block(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                         CsGreenNode* (*block)(void*), bool unsafe_statement);

typedef struct CsSwitchParserOps {
    CsGreenNode* (*missing_identifier)(void* parser, bool constant_expected);
    CsGreenNode* (*missing_parens)(void* parser, CsGreenNode* expression);
    CsGreenNode* (*section)(void* parser);
    CsGreenNode* (*case_value)(void* parser);
    CsGreenNode* (*discard_error)(void* parser, CsGreenNode* pattern);
    CsGreenNode* (*when_clause)(void* parser);
    void (*statements)(void* parser, CsGreenNode** previous, CsSyntaxBuilder* list);
    unsigned open_paren_field;
    unsigned expression_field;
    unsigned close_paren_field;
} CsSwitchParserOps;

bool cs_statement_switch_section_start(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_statement_switch(void* parser, const CsUsingParserOps* tokens, const CsSwitchParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* sections, CsGreenNode* attributes);
CsGreenNode* cs_statement_switch_section(void* parser, const CsUsingParserOps* tokens, const CsSwitchParserOps* ops,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* labels, CsSyntaxBuilder* statements);

typedef enum {
    CS_USING_NOT_TYPE, CS_USING_MUST_BE_TYPE, CS_USING_NON_GENERIC, CS_USING_NULLABLE, CS_USING_OTHER_TYPE
} CsUsingScan;

typedef struct {
    bool (*await_expression)(void* parser);
    bool (*query)(void* parser);
    CsGreenNode* (*scoped)(void* parser);
    CsUsingScan (*scan)(void* parser);
    void (*rewind)(void* checkpoint);
    CsGreenNode* (*declaration)(void* parser, CsGreenNode* scoped);
    unsigned type_field;
    unsigned element_type_field;
    unsigned variables_field;
} CsUsingResourceOps;

void cs_statement_using_resource(void* parser, const CsUsingParserOps* tokens, const CsUsingResourceOps* ops,
                                  void* checkpoint, CsGreenNode** declaration, CsGreenNode** expression);
CsGreenNode* cs_statement_using(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                 CsGreenNode* await_token,
                                 void (*resource)(void*, CsGreenNode**, CsGreenNode**),
                                 CsGreenNode* (*embedded)(void*));

typedef struct {
    bool (*await_using)(void* parser);
    void (*modifiers)(void* parser, CsSyntaxBuilder* list, bool using_declaration);
    CsGreenNode* (*scoped)(void* parser);
    void (*declaration)(void* parser, CsSyntaxBuilder* variables, bool allow_function, CsGreenNode* attributes,
                        CsGreenNode* modifiers, CsGreenNode** type, CsGreenNode** function);
    bool (*accessibility)(CsSyntaxKind kind);
    CsGreenNode* (*validate_modifier)(void* parser, CsGreenNode* modifier);
} CsLocalDeclarationOps;

bool cs_statement_local_declaration(void* parser, const CsUsingParserOps* tokens, const CsLocalDeclarationOps* ops,
                                     CsSyntaxArena* arena, CsSyntaxBuilder* modifiers, CsSyntaxBuilder* variables,
                                     CsGreenNode* attributes, CsGreenNode** result);

typedef struct {
    CsGreenNode* (*type)(void* parser, bool allow_function);
    void (*declarators)(void* context, CsGreenNode* type, bool constant, CsGreenNode** function);
    CsGreenNode* (*void_error)(void* parser, CsGreenNode* type);
    unsigned keyword_field;
} CsLocalDeclaratorsOps;

CsGreenNode* cs_statement_local_declarators(void* parser, const CsLocalDeclaratorsOps* ops, void* context,
                                            bool allow_function, CsGreenNode* scoped, CsGreenNode* modifiers,
                                            CsGreenNode** function);
bool cs_statement_declaration_clause_end(CsSyntaxKind kind);

typedef struct {
    CsGreenNode* (*bad_modifier)(void* parser, CsGreenNode* modifier);
    void (*enter_async_context)(void* context, bool asynchronous);
    CsGreenNode* (*type_parameters)(void* parser);
    CsGreenNode* (*parameters)(void* parser);
    CsGreenNode* (*constraints)(void* parser);
    void (*body)(void* parser, CsGreenNode** block, CsGreenNode** expression, CsGreenNode** semicolon);
    void (*rewind)(void* context);
    unsigned identifier_field;
    unsigned parameters_field;
} CsLocalFunctionOps;

bool cs_statement_local_function(void* parser, const CsUsingParserOps* tokens, const CsLocalFunctionOps* ops,
                                  void* context, CsSyntaxArena* arena, CsSyntaxBuilder* bad_modifiers,
                                  CsGreenNode* attributes, CsGreenNode* modifiers, CsGreenNode* type,
                                  CsGreenNode* identifier, CsGreenNode** result);

bool cs_statement_declaration_modifier(CsSyntaxKind kind);
bool cs_statement_function_modifier(CsSyntaxKind kind);
bool cs_statement_access_modifier(CsSyntaxKind kind);

typedef struct CsDeclarationLookaheadOps {
    bool (*scoped)(void* parser);
    bool (*contextual_modifier)(void* parser);
    bool (*typed_identifier)(void* parser, bool script_level);
} CsDeclarationLookaheadOps;

bool cs_statement_local_start(void* parser, const CsUsingParserOps* tokens, const CsDeclarationLookaheadOps* ops,
                               bool script_level);
bool cs_statement_using_local_start(void* parser, const CsUsingParserOps* tokens, const CsDeclarationLookaheadOps* ops);

typedef enum { CS_TYPED_UNKNOWN, CS_TYPED_NO, CS_TYPED_YES } CsTypedIdentifier;

CsTypedIdentifier cs_statement_typed_identifier(const CsGreenNode* next, bool current_identifier,
                                                bool current_var, bool next_identifier, bool allow_this);

typedef struct {
    CsTypedIdentifier (*typed_identifier)(void* parser);
    CsTypeScan (*scan)(void* parser);
    bool (*statement_or_type)(void* parser);
    bool (*nullable_declaration)(void* parser, bool script_level);
} CsTypedLookaheadOps;

bool cs_statement_typed_local(void* parser, const CsUsingParserOps* tokens, const CsTypedLookaheadOps* ops,
                               bool script_level);

CsGreenNode* cs_statement_fixed(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                 CsGreenNode* (*declaration)(void*), CsGreenNode* (*embedded)(void*));
bool cs_statement_fixed_end(CsSyntaxKind kind);
CsGreenNode* cs_statement_embedded(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*statement)(void*));

typedef struct {
    bool (*field)(void* parser, bool script_level);
    void (*initializer)(void* parser);
    bool (*member_name)(void* parser, CsGreenNode** identifier);
    CsGreenNode* (*parameters)(void* parser);
    unsigned parameters_field;
    unsigned close_paren_field;
    unsigned modifiers_field;
    unsigned type_field;
    unsigned identifier_field;
    unsigned attributes_field;
} CsNullableDeclarationOps;

bool cs_statement_nullable_declaration(void* parser, const CsUsingParserOps* tokens,
                                        const CsNullableDeclarationOps* ops, bool script_level);

typedef struct {
    CsTypeScan (*scan)(void* parser, CsTypeParseMode mode, CsGreenNode** last);
    bool (*designation)(void* parser, bool tuple);
    void (*rewind)(void* checkpoint);
} CsDeclarationExpressionOps;

bool cs_statement_declaration_expression(void* parser, const CsUsingParserOps* tokens,
                                          const CsDeclarationExpressionOps* ops, void* checkpoint,
                                          CsTypeParseMode mode, bool permit_tuple, bool asynchronous, bool* scoped);
bool cs_statement_foreach_variable(const CsGreenNode* variable, unsigned identifier_field);

bool cs_statement_anonymous_delegate(void* parser, const CsUsingParserOps* tokens, bool (*tuple_type)(void*));

typedef enum { CS_NEW_NO_MODIFIER, CS_NEW_PARTIAL, CS_NEW_OTHER_MODIFIER } CsNewModifier;

typedef struct {
    CsNewModifier (*modifier)(void* parser, CsGreenNode* token);
    bool (*type_modifier_or_keyword)(CsSyntaxKind kind);
    CsTypedIdentifier (*typed_identifier)(void* parser, CsGreenNode* current, CsGreenNode* next);
    bool (*typed_member)(void* parser);
} CsNewLookaheadOps;

bool cs_statement_new_expression(void* parser, const CsUsingParserOps* tokens, const CsNewLookaheadOps* ops);

typedef struct {
    bool (*async_modifier)(void* parser);
    CsGreenNode* (*modifier_error)(void* parser, CsGreenNode* modifier, bool using_declaration);
} CsLocalModifierOps;

bool cs_statement_probe_async_modifier(void* parser, const CsUsingParserOps* tokens, bool (*typed_name)(void*));
bool cs_statement_local_modifiers(void* parser, const CsUsingParserOps* tokens, const CsLocalModifierOps* ops,
                                   CsSyntaxBuilder* list, bool using_declaration);

typedef struct {
    void (*collection)(void* parser);
    void (*bracket_arguments)(void* parser);
    bool (*operator_suffix)(CsSyntaxKind kind);
    bool (*typed_function)(void* parser);
} CsStatementAttributeOps;

bool cs_statement_collection_prefix(void* parser, const CsUsingParserOps* tokens, const CsStatementAttributeOps* ops);

bool cs_statement_scoped_modifier(void* parser, const CsUsingParserOps* tokens, bool pointer_parameter,
                                  bool (*parameter_modifier)(void*), bool (*scan_type)(void*));
CsGreenNode* cs_statement_designation(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_statement_tuple_designation(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                             CsSyntaxBuilder* list, bool pattern,
                                             CsGreenNode* (*designation)(void*, bool));
CsGreenNode* cs_statement_when(void* parser, const CsUsingParserOps* tokens, int precedence,
                                CsGreenNode* (*expression)(void*, int));

typedef struct {
    bool (*local_start)(void* context, bool script_level);
    CsGreenNode* (*local)(void* context);
    CsGreenNode* (*expression)(void* context, bool force_async);
    bool (*asynchronous)(void* context);
    void (*rewind)(void* context);
} CsStatementRestOps;

CsGreenNode* cs_statement_rest(void* parser, const CsUsingParserOps* tokens, const CsStatementRestOps* ops,
                                void* context, bool script_level);
CsGreenNode* cs_statement_recover_parenthesized(void* parser, const CsUsingParserOps* tokens,
                                                CsGreenNode* expression, void* checkpoint,
                                                bool (*complete)(CsGreenNode*),
                                                CsGreenNode* (*unexpected)(void*, CsGreenNode*),
                                                void (*rewind)(void*));

CsGreenNode* cs_statement_entry(void* parser, CsGreenNode* (*statement)(void*), CsGreenNode* (*expression)(void*));
CsGreenNode* cs_statement_missing(CsSyntaxArena* arena);
CsGreenNode* cs_statement_checked(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                   CsGreenNode* (*block)(void*), CsGreenNode* (*expression)(void*, CsGreenNode*));
CsGreenNode* cs_statement_variable_declaration(CsSyntaxArena* arena, CsGreenNode* type, CsSyntaxBuilder* variables);

#ifdef __cplusplus
}
#endif

#endif
