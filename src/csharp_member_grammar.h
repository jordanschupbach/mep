#ifndef MEP_CSHARP_MEMBER_GRAMMAR_H
#define MEP_CSHARP_MEMBER_GRAMMAR_H

#include "csharp_parser_directives.h"

#ifdef __cplusplus
extern "C" {
#endif

bool cs_member_can_start(CsSyntaxKind kind);
bool cs_member_type_start(void* parser, const CsUsingParserOps* tokens);
bool cs_member_extension_start(const CsGreenNode* token);
bool cs_member_property_body(void* parser, const CsUsingParserOps* tokens, int offset);
bool cs_member_field_start(void* parser, const CsUsingParserOps* tokens, bool event, bool script);
bool cs_member_operator_keyword(CsSyntaxKind kind);
bool cs_member_complete(const CsGreenNode* node);
bool cs_member_type_parameter_end(void* parser, const CsUsingParserOps* tokens);

typedef struct CsMemberBodyOps {
    void (*constructor_signature)(void* parser);
    CsGreenNode* (*parameters)(void* parser);
    CsGreenNode* (*eat_as)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*expected_this)(void* parser);
    CsGreenNode* (*eat_with_diagnostic)(void* parser, CsSyntaxKind kind, bool report);
    CsGreenNode* (*arguments)(void* parser);
    CsGreenNode* (*block)(void* parser);
    CsGreenNode* (*arrow)(void* parser);
    CsGreenNode* (*unexpected_semicolon)(void* parser);
} CsMemberBodyOps;

typedef struct {
    CsGreenNode* block;
    CsGreenNode* expression;
    CsGreenNode* semicolon;
} CsMemberBody;

CsMemberBody cs_member_body(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                            bool semicolon_after_block);
CsGreenNode* cs_member_constructor_initializer(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops);
CsGreenNode* cs_member_constructor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                                   CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers);
CsGreenNode* cs_member_destructor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers);

typedef struct {
    CsGreenNode* attributes;
    CsSyntaxBuilder* modifiers;
    CsGreenNode* return_type;
    CsGreenNode* explicit_interface;
    CsGreenNode* name;
    CsGreenNode* type_parameters;
} CsMemberHeader;

typedef struct CsMethodParserOps {
    uint32_t (*signature_state)(void* parser);
    void (*restore_state)(void* parser, uint32_t state);
    CsGreenNode* (*constraints)(void* parser);
    CsGreenNode* (*unexpected_initializer)(void* parser, CsGreenNode* initializer, const CsGreenNode* colon);
    CsMemberBody (*body)(void* parser, bool async);
} CsMethodParserOps;

CsGreenNode* cs_member_method(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                              const CsMethodParserOps* ops, CsSyntaxArena* arena, const CsMemberHeader* header);
bool cs_member_return_type_end(CsSyntaxKind kind);

typedef struct CsPropertyParserOps {
    CsGreenNode* (*unexpected_generic)(void* parser, CsGreenNode* name);
    CsGreenNode* (*misplaced_semicolon)(void* parser);
    CsGreenNode* (*indexer_parameters)(void* parser);
    CsGreenNode* (*accessors)(void* parser, bool indexer);
    CsGreenNode* (*property_expression)(void* parser);
    CsGreenNode* (*initializer)(void* parser);
} CsPropertyParserOps;

CsGreenNode* cs_member_property(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsPropertyParserOps* ops, CsSyntaxArena* arena, const CsMemberHeader* header,
                                bool indexer);

typedef struct CsAccessorParserOps {
    bool (*terminator)(void* parser);
    bool (*possible)(void* parser);
    CsGreenNode* (*accessor)(void* context);
    bool (*skip)(void* parser, CsGreenNode** open, CsSyntaxBuilder* list, uint16_t code);
    CsGreenNode* (*attributes)(void* parser);
    void (*modifiers)(void* parser, CsSyntaxBuilder* list);
    CsGreenNode* (*name)(void* parser, uint16_t code);
    CsGreenNode* (*incorrect_name)(void* parser, CsGreenNode* name, uint16_t code);
    CsGreenNode* (*semicolon)(void* parser);
    CsGreenNode* (*recover_block)(void* parser);
} CsAccessorParserOps;

CsGreenNode* cs_member_accessor_list(void* parser, const CsUsingParserOps* tokens, const CsAccessorParserOps* ops,
                                     void* context, CsSyntaxArena* arena, CsSyntaxBuilder* list, bool event);
CsGreenNode* cs_member_accessor(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsAccessorParserOps* ops, CsSyntaxArena* arena,
                                CsSyntaxBuilder* modifiers, bool event);

typedef struct CsParameterParserOps {
    bool (*true_identifier)(void* parser);
    bool (*scoped)(void* parser, bool pointer, bool lambda);
    CsGreenNode* (*attributes)(void* parser);
    CsGreenNode* (*type)(void* parser);
    CsGreenNode* (*missing_identifier)(void* parser);
    CsGreenNode* (*bad_array)(void* parser, CsGreenNode* open);
} CsParameterParserOps;

bool cs_member_parameter_modifier(const CsGreenNode* token, bool include_scoped);
bool cs_member_parameter_start(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops);
bool cs_member_parameter_modifiers(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops,
                                   CsSyntaxBuilder* modifiers, bool pointer, bool lambda);
CsGreenNode* cs_member_parameter(void* parser, const CsUsingParserOps* tokens, const CsParameterParserOps* ops,
                                  CsSyntaxArena* arena, CsSyntaxBuilder* modifiers, bool optional_name);

typedef CsGreenNode* (*CsParameterItems)(void* parser, CsGreenNode** open, CsSyntaxKind close, bool required);
CsGreenNode* cs_member_parameter_list(void* parser, const CsUsingParserOps* tokens, CsParameterItems items,
                                      bool bracketed, bool required);

typedef enum { CS_FIELD_NORMAL, CS_FIELD_FIXED, CS_FIELD_EVENT } CsFieldProduction;
typedef struct {
    CsGreenNode* qualifier;
    CsGreenNode* name;
    CsGreenNode* type_parameters;
} CsEventName;

typedef struct CsFieldParserOps {
    CsGreenNode* (*variables)(void* parser, CsGreenNode* type, CsSyntaxKind parent, CsFieldProduction production);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code);
    CsEventName (*event_name)(void* parser);
    CsGreenNode* (*missing_name)(void* parser, CsGreenNode* original);
    CsGreenNode* (*event_accessors)(void* parser);
} CsFieldParserOps;

CsGreenNode* cs_member_field(void* parser, const CsUsingParserOps* tokens, const CsFieldParserOps* ops,
                              CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers,
                              CsGreenNode* type, CsSyntaxKind parent, CsFieldProduction production);

typedef struct {
    bool (*unexpected)(void* context);
    bool (*abort)(void* context);
    CsGreenNode* (*diagnose)(void* context);
} CsMemberSkipOps;

bool cs_member_skip_list(void* parser, const CsUsingParserOps* tokens, const CsMemberSkipOps* ops,
                          void* context, CsSyntaxArena* arena, CsSyntaxBuilder* nodes,
                          CsGreenNode** trivia, bool* aborted);

typedef struct CsOperatorParserOps {
    CsGreenNode* (*conversion_with_type)(void* context, const CsGreenNode* token);
    CsGreenNode* (*checked_token)(void* parser, CsGreenNode** keyword);
    CsGreenNode* (*invalid_token)(void* parser);
    CsGreenNode* (*missing)(void* parser, CsGreenNode* token);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code, int offset, int width, CsSyntaxKind argument);
    int (*parameter_count)(const CsGreenNode* list);
} CsOperatorParserOps;

CsGreenNode* cs_member_operator(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                const CsOperatorParserOps* ops, void* context, CsSyntaxArena* arena,
                                const CsMemberHeader* header);

typedef struct {
    void (*rewind)(void* checkpoint);
    void (*replace_checkpoint)(void* checkpoint);
    bool (*scan_name_part)(void* parser, bool commit);
    void (*accumulate_name)(void* parser, CsGreenNode** name, CsGreenNode** separator);
    CsGreenNode* (*alias_separator)(void* parser, CsGreenNode* separator);
    CsGreenNode* (*missing_dot)(void* parser, CsGreenNode* separator);
    CsGreenNode* (*missing_type)(void* parser);
    bool (*missing_conversion_type)(const CsGreenNode* type);
    CsGreenNode* (*checked_token)(void* parser, CsGreenNode** keyword);
} CsConversionParserOps;

CsGreenNode* cs_member_conversion(void* parser, const CsUsingParserOps* tokens, const CsMemberBodyOps* bodies,
                                   const CsConversionParserOps* ops, void* checkpoint, CsSyntaxArena* arena,
                                   CsGreenNode* attributes, CsSyntaxBuilder* modifiers, bool* recognized);

typedef enum {
    CS_NESTED_EXTENSION, CS_NESTED_CONSTRUCTOR, CS_NESTED_DESTRUCTOR, CS_NESTED_CONSTANT,
    CS_NESTED_EVENT, CS_NESTED_FIXED, CS_NESTED_TYPE, CS_NESTED_OPERATOR, CS_NESTED_FIELD, CS_NESTED_METHOD
} CsNestedProduction;

typedef struct {
    CsGreenNode* qualifier;
    CsGreenNode* identifier;
    CsGreenNode* type_parameters;
} CsNestedName;

typedef struct {
    void (*attributes_and_modifiers)(void* context, bool* possible_type);
    CsGreenNode* (*parse)(void* context, CsNestedProduction production, CsGreenNode* type, CsNestedName name);
    CsGreenNode* (*conversion)(void* context);
    CsGreenNode* (*return_type)(void* context);
    bool (*misplaced_modifier)(void* context, CsGreenNode* type, CsGreenNode** result);
    bool (*operator_start)(void* context, CsGreenNode** qualifier);
    void (*member_name)(void* context, CsNestedName* name);
    bool (*incomplete)(void* context, CsGreenNode* type, CsNestedName name, CsGreenNode** result);
    bool (*reconsider_async)(void* context, CsGreenNode** type, CsNestedName name);
    bool (*property_or_indexer)(void* context, CsGreenNode* type, CsNestedName name, CsGreenNode** result);
} CsNestedMemberOps;

CsGreenNode* cs_member_nested(void* parser, const CsUsingParserOps* tokens, const CsNestedMemberOps* ops, void* context);

typedef enum { CS_TOP_UNSAFE, CS_TOP_FIXED, CS_TOP_EXPRESSION } CsTopStatement;
typedef struct {
    bool (*anonymous_delegate)(void* context);
    bool (*new_expression)(void* context);
    CsGreenNode* (*statement)(void* context, CsTopStatement production);
} CsTopStatementOps;

CsGreenNode* cs_member_top_statement(void* parser, const CsUsingParserOps* tokens,
                                     const CsTopStatementOps* ops, void* context);
bool cs_member_accept_top_statement(const CsGreenNode* statement, unsigned expression_field,
                                    unsigned semicolon_field, unsigned using_field);

typedef enum { CS_TOP_CONSTANT, CS_TOP_EVENT, CS_TOP_BUFFER, CS_TOP_NAMESPACE, CS_TOP_TYPE } CsTopDeclaration;
typedef struct {
    CsGreenNode* (*local)(void* context, CsSyntaxKind kind);
    CsGreenNode* (*conversion)(void* context);
    CsGreenNode* (*declaration)(void* context, CsTopDeclaration production);
} CsTopDeclarationOps;

bool cs_member_top_declaration(void* parser, const CsUsingParserOps* tokens, const CsTopDeclarationOps* ops,
                                void* context, bool prefixed, bool possible_type, CsGreenNode** result);

typedef struct {
    bool (*operator_probe)(void* context);
    CsGreenNode* (*regular_statement)(void* context);
    CsGreenNode* (*field_local)(void* context, bool ref_type);
    bool (*using_directive)(void* context);
    CsGreenNode* (*local)(void* context, CsSyntaxKind kind);
    CsGreenNode* (*statement_retry)(void* context);
} CsTopTypedOps;

CsGreenNode* cs_member_top_typed(void* parser, const CsUsingParserOps* tokens, const CsNestedMemberOps* members,
                                 const CsTopTypedOps* ops, void* context, CsGreenNode* type, bool attributes,
                                 bool modifiers);

typedef struct CsIncompleteMemberOps {
    unsigned type_field;
    unsigned identifier_field;
    bool (*contains_error)(void* context, CsGreenNode* node);
    CsGreenNode* (*modifiers)(void* context);
    CsGreenNode* (*diagnose)(void* context, CsGreenNode* node, const CsGreenNode* token,
                             uint16_t code, int offset, int width);
    CsGreenNode* (*namespace_error)(void* context, CsGreenNode* node);
} CsIncompleteMemberOps;

bool cs_member_misplaced_modifier(void* parser, const CsUsingParserOps* tokens, const CsIncompleteMemberOps* ops,
                                   void* context, const CsMemberHeader* header, CsGreenNode** result);
bool cs_member_incomplete(void* parser, const CsUsingParserOps* tokens, const CsIncompleteMemberOps* ops,
                           void* context, const CsMemberHeader* header, CsSyntaxKind parent, CsGreenNode** result);

CsGreenNode* cs_member_async_token(const CsGreenNode* type, const CsGreenNode* identifier,
                                   const CsGreenNode* type_parameters, CsSyntaxKind next,
                                   const CsSyntaxBuilder* modifiers, unsigned identifier_field);
typedef enum { CS_PROPERTY_NONE, CS_PROPERTY_DECLARATION, CS_PROPERTY_INDEXER } CsPropertyProduction;
CsPropertyProduction cs_member_property_production(void* parser, const CsUsingParserOps* tokens,
                                                    const CsGreenNode* identifier);
bool cs_member_accessor_modifier(void* parser, const CsUsingParserOps* tokens);
bool cs_member_possible_accessor(void* parser, const CsUsingParserOps* tokens, bool (*possible_attribute)(void*));
CsGreenNode* cs_member_ref_expression(void* parser, const CsUsingParserOps* tokens, bool (*possible_lambda)(void*),
                                       bool arrow);

typedef enum { CS_USING_NONE, CS_USING_PLAIN, CS_USING_GLOBAL } CsUsingStart;
CsUsingStart cs_member_using_start(void* parser, const CsUsingParserOps* tokens);
bool cs_member_adjacent(const CsGreenNode* left, const CsGreenNode* right);
void cs_member_attach_list_trivia(void* parser, const CsUsingParserOps* tokens, CsSyntaxBuilder* list,
                                  CsGreenNode* skipped, CsGreenNode** remainder);
CsGreenNode* cs_member_checked(void* parser, const CsUsingParserOps* tokens, CsGreenNode** keyword,
                               CsGreenNode* (*report)(void* parser, CsGreenNode* token));

#ifdef __cplusplus
}
#endif

#endif
