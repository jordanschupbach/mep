#ifndef MEP_CSHARP_PARSER_DIRECTIVES_H
#define MEP_CSHARP_PARSER_DIRECTIVES_H

#include "csharp_syntax.h"
#include "csharp_syntax_kind_facts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsUsingParserOps {
    CsGreenNode* (*peek)(void* parser, int offset);
    CsGreenNode* (*eat)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*eat_contextual)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*try_eat)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*eat_any)(void* parser);
    CsGreenNode* (*convert_keyword)(void* parser, CsGreenNode* token);
    CsGreenNode* (*identifier)(void* parser);
    bool (*is_assignment)(void* parser);
    bool (*namespace_member)(void* parser);
    CsGreenNode* (*qualified_name)(void* parser);
    CsGreenNode* (*type)(void* parser);
    CsGreenNode* (*missing)(void* parser, CsSyntaxKind kind, CsSyntaxKind actual);
    CsGreenNode* (*skip_trailing)(void* parser, CsGreenNode* node, CsGreenNode* skipped);
    CsGreenNode* (*bad_static)(void* parser, CsGreenNode* token);
    CsGreenNode* (*identifier_name)(void* parser);
    CsGreenNode* (*expression)(void* parser);
} CsUsingParserOps;

bool cs_parser_scan_extern_alias(void* parser, const CsUsingParserOps* ops);
CsGreenNode* cs_parser_extern_alias(void* parser, const CsUsingParserOps* ops);
CsGreenNode* cs_parser_name_equals(void* parser, const CsUsingParserOps* ops);
CsGreenNode* cs_parser_using(void* parser, const CsUsingParserOps* ops, CsSyntaxArena* arena);
CsGreenNode* cs_parser_attribute_argument(void* parser, const CsUsingParserOps* ops);

typedef struct {
    CsGreenNode* externs;
    CsGreenNode* usings;
    CsGreenNode* attributes;
    CsGreenNode* members;
    CsGreenNode* initial_bad;
} CsNamespaceLists;

typedef struct {
    void (*body)(void* context, CsGreenNode** opener, CsSyntaxKind kind);
    CsNamespaceLists (*lists)(void* context);
    CsGreenNode* (*modifiers)(void* context);
    CsGreenNode* (*recover_brace)(void* parser);
    CsGreenNode* (*leading_skipped)(void* parser, CsGreenNode* node, CsGreenNode* skipped);
} CsNamespaceParserOps;

CsGreenNode* cs_parser_namespace(void* parser, const CsUsingParserOps* tokens, const CsNamespaceParserOps* ops,
                                  void* context, CsGreenNode* attributes);
CsGreenNode* cs_parser_compilation_unit(void* parser, const CsUsingParserOps* tokens,
                                         const CsNamespaceParserOps* ops, void* context);

typedef enum {
    CS_NS_EXTERN, CS_NS_USING, CS_NS_ATTRIBUTE, CS_NS_MEMBER, CS_NS_PENDING, CS_NS_SKIPPED
} CsNamespaceDestination;

typedef struct {
    void (*flush_pending)(void* context, bool skip);
    void (*add)(void* context, CsNamespaceDestination destination, CsGreenNode* node);
    CsGreenNode* (*namespace_decl)(void* context);
    CsGreenNode* (*using_decl)(void* parser);
    bool (*top_level_using)(void* parser);
    CsGreenNode* (*global_attribute)(void* parser, bool expression_context);
    CsGreenNode* (*misplaced_attribute)(void* parser, CsGreenNode* attribute);
    CsGreenNode* (*member)(void* parser, CsSyntaxKind parent, bool global);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code, bool first_token);
} CsNamespaceBodyOps;

bool cs_parser_namespace_body(void* parser, const CsUsingParserOps* tokens, const CsNamespaceBodyOps* ops,
                              void* context, CsSyntaxKind parent, bool global);

typedef struct {
    unsigned members_field;
    unsigned close_brace_field;
    unsigned semicolon_field;
    CsGreenNode* (*move_brace)(void* parser, CsGreenNode* member, CsGreenNode* brace);
    CsGreenNode* (*close_brace)(void* parser, bool last);
} CsNamespaceRecoveryOps;

bool cs_parser_recover_namespace_members(void* parser, CsSyntaxArena* arena, const CsNamespaceRecoveryOps* ops,
                                         const CsSyntaxBuilder* members, CsSyntaxBuilder* output,
                                         CsSyntaxBuilder* type_members);

typedef bool (*CsTerminatorPredicate)(void* parser);
bool cs_parser_is_terminator(void* parser, CsSyntaxKind current, uint32_t state,
                              const CsTerminatorPredicate* predicates, size_t count);
bool cs_parser_type_modifier_or_keyword(CsSyntaxKind kind);
uint32_t cs_parser_declaration_modifier(CsSyntaxKind kind, CsSyntaxKind contextual_kind);

typedef struct CsAttributeParserOps {
    bool (*identifier)(void* parser);
    void (*rewind)(void* checkpoint);
    CsGreenNode* (*items)(void* parser, CsGreenNode** open);
    CsGreenNode* (*arguments)(void* parser, CsGreenNode** open);
    bool (*possible_list)(void* parser);
    CsGreenNode* (*try_list)(void* parser, bool expression_context);
} CsAttributeParserOps;

bool cs_parser_global_attribute(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_attribute_start(void* parser, const CsUsingParserOps* tokens, const CsAttributeParserOps* ops);
CsGreenNode* cs_parser_attribute_list(void* parser, const CsUsingParserOps* tokens,
                                      const CsAttributeParserOps* ops, void* checkpoint, bool expression_context);

CsGreenNode* cs_parser_attribute(void* parser, const CsUsingParserOps* tokens, const CsAttributeParserOps* ops);
bool cs_parser_attribute_lists(void* parser, const CsAttributeParserOps* ops, bool expression_context,
                                CsSyntaxBuilder* output);
bool cs_parser_attribute_argument_aborts(const CsGreenNode* argument, unsigned expression_field,
                                          unsigned token_field, unsigned start_field, unsigned end_field);

typedef struct CsModifierParserOps {
    CsGreenNode* (*scoped)(void* parser);
    bool (*partial_type)(void* parser);
    bool (*partial_member)(void* parser);
    bool (*accessor_modifier)(void* parser);
    bool (*contextual_modifier)(void* parser);
    bool (*scan_type)(void* parser);
    bool (*member_name)(void* parser);
    bool (*type_declaration)(void* parser);
} CsModifierParserOps;

bool cs_parser_modifiers(void* parser, const CsUsingParserOps* tokens, const CsModifierParserOps* ops,
                          CsSyntaxBuilder* output, bool accessors, bool top_level, bool* possible_type);
bool cs_parser_noncontextual_modifier(const CsGreenNode* token);
bool cs_parser_contextual_modifier(void* parser, const CsUsingParserOps* tokens,
                                    const CsModifierParserOps* ops, bool statement);

typedef struct CsConstraintParserOps {
    bool (*possible_type)(void* parser);
    bool (*skip_base)(void* parser, CsGreenNode** colon, CsSyntaxBuilder* list);
    CsGreenNode* (*arguments)(void* parser);
    CsGreenNode* (*missing_name)(void* parser, uint16_t code);
    CsGreenNode* (*unexpected)(void* parser, CsGreenNode* node, CsSyntaxKind expected);
    CsGreenNode* (*allows)(void* parser);
    bool (*true_identifier)(void* parser);
    bool (*skip_constraint)(void* parser, CsSyntaxBuilder* bounds);
    void (*skip_after_constraint)(void* parser, CsSyntaxBuilder* bounds, CsGreenNode* skipped);
} CsConstraintParserOps;

bool cs_parser_where_clause(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_parser_base_list(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* list);
CsGreenNode* cs_parser_constraint(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops);
CsGreenNode* cs_parser_allows_constraint(void* parser, const CsUsingParserOps* tokens,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* bounds);

bool cs_parser_possible_constraint(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops);
bool cs_parser_constraint_clauses(void* parser, const CsUsingParserOps* tokens, const CsConstraintParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* output, CsSyntaxBuilder* bounds,
                                  bool end_of_type_signature);

typedef struct {
    CsGreenNode* keyword;
    CsGreenNode* record_modifier;
    CsGreenNode* name;
    CsGreenNode* type_parameters;
    CsGreenNode* parameters;
    CsGreenNode* bases;
} CsTypeHeader;

typedef struct {
    CsGreenNode* (*misplaced_record)(void* parser, CsGreenNode* keyword, CsGreenNode* misplaced);
    CsGreenNode* (*extension_name)(void* parser, CsGreenNode* keyword, CsGreenNode* name);
    CsGreenNode* (*type_parameters)(void* parser);
    CsGreenNode* (*parameters)(void* parser, bool extension_or_union);
    CsGreenNode* (*bases)(void* parser);
} CsTypeHeaderOps;

bool cs_parser_type_keyword(void* parser, const CsUsingParserOps* tokens, const CsTypeHeaderOps* ops,
                            CsSyntaxArena* arena, CsTypeHeader* header);
void cs_parser_type_header(void* parser, const CsUsingParserOps* tokens, const CsTypeHeaderOps* ops,
                           CsTypeHeader* header);
CsGreenNode* cs_parser_construct_type(const CsTypeHeader* header, CsGreenNode* attributes,
                                      CsGreenNode* modifiers, CsGreenNode* constraints, CsGreenNode* open,
                                      CsGreenNode* members, CsGreenNode* close, CsGreenNode* semicolon);

typedef struct {
    CsGreenNode* open;
    CsGreenNode* close;
    CsGreenNode* semicolon;
} CsTypeBody;

typedef struct CsTypeBodyOps {
    bool (*can_start)(void* parser, CsSyntaxKind kind);
    bool (*terminator)(void* parser);
    uint32_t (*enter_member)(void* parser);
    void (*restore_terminator)(void* parser, uint32_t state);
    CsGreenNode* (*member)(void* parser, CsSyntaxKind kind);
    void (*skip_members)(void* parser, CsGreenNode** previous);
    CsGreenNode* (*invalid_member)(void* parser, CsGreenNode* node);
} CsTypeBodyOps;

bool cs_parser_type_body(void* parser, const CsUsingParserOps* tokens, const CsTypeBodyOps* ops,
                          CsSyntaxKind type_keyword, CsSyntaxBuilder* members, CsTypeBody* body);
CsGreenNode* cs_parser_skip_member_tokens(void* parser, const CsUsingParserOps* tokens, const CsTypeBodyOps* ops,
                                          CsSyntaxArena* arena, CsSyntaxBuilder* skipped, CsGreenNode* previous);

bool cs_parser_partial_type(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_partial_member_start(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_partial_member_type(void* parser, const CsUsingParserOps* tokens, const CsModifierParserOps* ops);
bool cs_parser_member_name(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_namespace_member(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_namespace_terminator(void* parser, const CsUsingParserOps* tokens);
bool cs_parser_aggregate_terminator(void* parser, const CsUsingParserOps* tokens);

typedef enum { CS_TYPE_MAIN, CS_TYPE_DELEGATE, CS_TYPE_ENUM, CS_TYPE_INVALID } CsTypeProduction;
CsTypeProduction cs_parser_type_production(const CsGreenNode* current);
bool cs_parser_some_word(CsSyntaxKind kind);

CsGreenNode** cs_parser_namespace_skipped_target(CsGreenNode** opener, CsSyntaxBuilder* members,
                                                 CsSyntaxBuilder* attributes, CsSyntaxBuilder* usings,
                                                 CsSyntaxBuilder* externs);
bool cs_parser_flush_namespace_pending(CsSyntaxBuilder* pending, CsSyntaxBuilder* members, void* context,
                                        void (*skip)(void* context, CsGreenNode* node));
CsGreenNode* cs_parser_empty_compilation_unit(CsSyntaxArena* arena);
CsGreenNode* cs_parser_stack_skipped_text(CsSyntaxArena* arena, CsGreenText text);

#ifdef __cplusplus
}
#endif

#endif
