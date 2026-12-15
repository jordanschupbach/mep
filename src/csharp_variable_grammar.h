#ifndef MEP_CSHARP_VARIABLE_GRAMMAR_H
#define MEP_CSHARP_VARIABLE_GRAMMAR_H

#include "csharp_parser_directives.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CsGreenNode* (*declarator)(void* context, bool first, bool allow_local, CsGreenNode** local);
    bool (*true_identifier)(void* context, CsGreenNode* token);
    bool (*skip)(void* context);
} CsVariableListOps;

bool cs_variable_field_expected(CsSyntaxKind parent);
bool cs_variable_declarators(void* parser, const CsUsingParserOps* tokens, const CsVariableListOps* ops,
                             void* context, CsSyntaxBuilder* variables, bool expected, bool allow_local,
                             bool stop_on_close, bool for_statement, CsGreenNode** local);

typedef struct CsDeclarationParserOps {
    CsGreenNode* (*constant_variables)(void* parser, CsGreenNode* type, CsSyntaxKind parent);
    CsGreenNode* (*return_type)(void* parser);
    uint32_t (*enter_signature)(void* parser);
    void (*restore_signature)(void* parser, uint32_t state);
    CsGreenNode* (*type_parameters)(void* parser);
    CsGreenNode* (*parameters)(void* parser);
    CsGreenNode* (*constraints)(void* parser);
    CsGreenNode* (*generic_enum_error)(void* parser, CsGreenNode* name);
    CsGreenNode* (*enum_members)(void* parser, CsGreenNode** open);
    CsGreenNode* (*attributes)(void* parser);
    CsGreenNode* (*missing_constant)(void* parser);
} CsDeclarationParserOps;

CsGreenNode* cs_variable_constant_field(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                                        CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers,
                                        CsSyntaxKind parent);
CsGreenNode* cs_variable_delegate(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                                  CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers);
CsGreenNode* cs_variable_enum(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops,
                              CsSyntaxArena* arena, CsGreenNode* attributes, CsSyntaxBuilder* modifiers);
CsGreenNode* cs_variable_enum_member(void* parser, const CsUsingParserOps* tokens, const CsDeclarationParserOps* ops);

typedef struct CsNameParserOps {
    bool (*partial_member)(void* parser);
    bool (*query_keyword)(void* parser, CsGreenNode* token);
    CsGreenNode* (*identifier_error)(void* parser, CsGreenNode* node, uint16_t code, const CsGreenNode* unexpected);
    CsGreenNode* (*type_parameter_attributes)(void* parser);
    CsGreenNode* (*type_parameters)(void* parser, CsGreenNode** open);
} CsNameParserOps;

bool cs_name_partial_keyword(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops);
bool cs_name_true_identifier(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops);
bool cs_name_identifier_token(void* parser, const CsNameParserOps* ops, CsGreenNode* token);
CsGreenNode* cs_name_parse_identifier(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops,
                                      CsSyntaxArena* arena, bool async, uint16_t error);
CsGreenNode* cs_name_missing_identifier(CsSyntaxArena* arena, bool name);
bool cs_name_type_parameter_start(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops);
CsGreenNode* cs_name_type_parameter(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops,
                                    CsSyntaxArena* arena);
CsGreenNode* cs_name_type_parameter_list(void* parser, const CsUsingParserOps* tokens, const CsNameParserOps* ops);

typedef struct CsQualifiedNameOps {
    bool (*generic)(void* parser, uint32_t options);
    CsGreenNode* (*type_arguments)(void* parser);
    CsGreenNode* (*invalid_alias)(void* parser, CsGreenNode* separator);
} CsQualifiedNameOps;

CsGreenNode* cs_name_simple(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                           uint32_t options);
CsGreenNode* cs_name_qualified_right(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                                    CsSyntaxArena* arena, uint32_t options, CsGreenNode* left, CsGreenNode* separator);
CsGreenNode* cs_name_qualified(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                              CsSyntaxArena* arena, uint32_t options, bool alias_only);

typedef enum {
    CS_SCAN_NOT_TYPE, CS_SCAN_MUST_BE_TYPE, CS_SCAN_GENERIC_OR_METHOD, CS_SCAN_GENERIC_OR_EXPRESSION,
    CS_SCAN_NONGENERIC_OR_EXPRESSION, CS_SCAN_ALIAS_QUALIFIED, CS_SCAN_NULLABLE,
    CS_SCAN_POINTER_OR_MULTIPLICATION, CS_SCAN_TUPLE
} CsTypeScan;

typedef enum { CS_ARGS_NO, CS_ARGS_POSSIBLE, CS_ARGS_DEFINITE } CsTypeArgumentScan;
typedef struct CsTypeArgumentScanOps {
    bool (*open_name)(void* parser);
    CsTypeScan (*type)(void* parser);
} CsTypeArgumentScanOps;

CsTypeScan cs_name_scan_possible_arguments(void* parser, const CsUsingParserOps* tokens,
                                            const CsTypeArgumentScanOps* ops, CsGreenNode** greater, bool* definite);
CsTypeArgumentScan cs_name_scan_arguments(void* parser, const CsUsingParserOps* tokens,
                                          const CsTypeArgumentScanOps* ops, uint32_t options);

typedef struct CsTypeArgumentParserOps {
    bool (*open_name)(void* parser);
    bool (*possible_type)(void* parser);
    bool (*skip)(void* parser, CsSyntaxBuilder* types);
    CsGreenNode* (*attributes)(void* parser);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code);
    CsGreenNode* (*leading_skipped)(void* parser, CsGreenNode* node, CsGreenNode* skipped);
} CsTypeArgumentParserOps;

bool cs_name_type_arguments(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentParserOps* ops,
                            CsSyntaxArena* arena, CsSyntaxBuilder* types, CsGreenNode** open, CsGreenNode** close);

typedef enum {
    CS_TYPE_NORMAL, CS_TYPE_PARAMETER, CS_TYPE_AFTER_IS, CS_TYPE_PATTERN, CS_TYPE_AFTER_OUT,
    CS_TYPE_AFTER_REF, CS_TYPE_AFTER_TUPLE_COMMA, CS_TYPE_AS_EXPRESSION, CS_TYPE_NEW_EXPRESSION,
    CS_TYPE_FIRST_TUPLE_ELEMENT
} CsTypeParseMode;

typedef struct CsTypeParserOps {
    bool (*true_identifier)(void* parser);
    CsGreenNode* (*qualified)(void* parser, uint32_t options);
    CsGreenNode* (*tuple)(void* parser);
    CsGreenNode* (*function_pointer)(void* parser);
    CsGreenNode* (*missing)(void* parser, uint16_t code);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code);
    bool (*progress)(void* parser, int* previous);
    CsGreenNode* (*nullable)(void* parser, CsGreenNode* type, CsTypeParseMode mode);
    bool (*pointer_array)(void* parser);
    CsGreenNode* (*array)(void* parser, CsGreenNode* type);
} CsTypeParserOps;

CsGreenNode* cs_name_type(void* parser, const CsUsingParserOps* tokens, const CsTypeParserOps* ops,
                          CsTypeParseMode mode);
CsGreenNode* cs_name_array(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                           CsSyntaxBuilder* ranks, CsGreenNode* type, CsGreenNode* (*rank)(void* parser));

typedef struct CsCompositeTypeOps {
    bool (*progress)(void* parser, int* previous);
    bool (*possible_expression)(void* parser);
    bool (*skip_rank)(void* parser, CsGreenNode** open, CsSyntaxBuilder* sizes);
    CsGreenNode* (*missing_size)(void* parser, CsGreenNode* omitted);
    bool (*true_identifier)(void* parser);
    CsGreenNode* (*tuple_error)(void* parser, CsGreenNode* missing);
} CsCompositeTypeOps;

CsGreenNode* cs_name_array_rank(void* parser, const CsUsingParserOps* tokens, const CsCompositeTypeOps* ops,
                                CsSyntaxArena* arena, CsSyntaxBuilder* sizes, bool* saw_size);
CsGreenNode* cs_name_tuple(void* parser, const CsUsingParserOps* tokens, const CsCompositeTypeOps* ops,
                           CsSyntaxArena* arena, CsSyntaxBuilder* elements);

typedef enum { CS_POINTER_CONVENTION, CS_POINTER_PARAMETERS, CS_POINTER_ERRORED_PARAMETERS } CsPointerTerminator;
typedef struct {
    CsGreenNode* (*eat_as)(void* parser, CsSyntaxKind kind);
    CsGreenNode* (*missing_open)(void* parser);
    CsGreenNode* (*modifier_list)(void* parser);
    CsGreenNode* (*type_or_void)(void* parser);
    bool (*skip)(void* parser, CsSyntaxBuilder* list);
    uint32_t (*enter)(void* parser, CsPointerTerminator terminator);
    void (*restore)(void* parser, uint32_t state);
    CsGreenNode* (*managed_error)(void* parser, CsGreenNode* list);
} CsFunctionPointerOps;

bool cs_name_function_pointer_start(void* parser, const CsUsingParserOps* tokens);
CsGreenNode* cs_name_function_pointer(void* parser, const CsUsingParserOps* tokens, const CsFunctionPointerOps* ops,
                                      CsSyntaxArena* arena, CsSyntaxBuilder* items);

typedef struct {
    bool (*array_without_colon)(void* parser);
    bool (*true_identifier)(void* parser, CsGreenNode* token);
    bool (*expression_start)(void* parser);
    void (*rewind)(void* checkpoint);
} CsNullableTypeOps;

CsGreenNode* cs_name_nullable_suffix(void* parser, const CsUsingParserOps* tokens, const CsNullableTypeOps* ops,
                                      void* checkpoint, const CsGreenNode* type, CsTypeParseMode mode);
bool cs_name_pointer_array(void* parser, const CsUsingParserOps* tokens);

typedef struct CsSpeculativeTypeOps {
    bool (*true_identifier)(void* parser);
    bool (*progress)(void* parser, int* previous);
    CsTypeScan (*function_pointer)(void* parser, CsGreenNode** last);
} CsSpeculativeTypeOps;

CsTypeScan cs_name_scan_type(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                             const CsSpeculativeTypeOps* ops, CsTypeParseMode mode, CsGreenNode** last);
CsTypeScan cs_name_scan_tuple(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                              const CsSpeculativeTypeOps* ops, CsGreenNode** last);
CsTypeScan cs_name_scan_named_part(void* parser, const CsUsingParserOps* tokens, const CsTypeArgumentScanOps* arguments,
                                   const CsSpeculativeTypeOps* ops, CsGreenNode** last);

typedef struct {
    bool (*skip)(void* parser);
    void (*parameter)(void* context);
    uint32_t (*enter)(void* parser, CsPointerTerminator terminator);
    void (*restore)(void* parser, uint32_t state);
    CsGreenNode* (*eat_as)(void* parser, CsSyntaxKind kind);
} CsPointerScanOps;

CsTypeScan cs_name_scan_pointer(void* parser, const CsUsingParserOps* tokens, const CsPointerScanOps* ops,
                                void* context, CsGreenNode** last);

typedef struct {
    CsGreenNode* token;
    int offset;
    int width;
} CsMissingVariableName;

typedef struct CsVariableRecoveryOps {
    CsMissingVariableName (*missing_name)(void* parser);
    bool (*local_function)(void* parser);
    CsGreenNode* (*name_error)(void* parser, CsMissingVariableName missing);
    bool (*contains_error)(void* parser, CsGreenNode* node);
    bool (*expression_start)(void* parser);
    CsGreenNode* (*probe_expression)(void* parser);
} CsVariableRecoveryOps;

CsGreenNode* cs_variable_newline_declarator(void* parser, const CsUsingParserOps* tokens,
                                            const CsVariableRecoveryOps* ops, const CsGreenNode* parent_type);
bool cs_variable_looks_like_initializer(void* parser, const CsUsingParserOps* tokens,
                                         const CsVariableRecoveryOps* ops, CsGreenNode* name);

typedef struct {
    CsGreenNode* open;
    CsGreenNode* sizes;
    CsGreenNode* close;
    bool sized;
} CsVariableRank;

typedef struct {
    bool first;
    bool allow_local;
    bool fixed;
    bool constant;
    bool local_or_field;
} CsVariableDeclaratorMode;

typedef struct {
    bool (*true_identifier)(void* parser);
    CsGreenNode* (*local_function)(void* context, CsGreenNode* type, CsGreenNode* name);
    CsGreenNode* (*error)(void* parser, CsGreenNode* node, uint16_t code);
    bool (*lambda)(void* parser);
    CsGreenNode* (*initializer)(void* parser);
    CsGreenNode* (*bracketed_arguments)(void* parser);
    CsVariableRank (*rank)(void* parser);
} CsVariableDeclaratorOps;

CsGreenNode* cs_variable_declarator(void* parser, const CsUsingParserOps* tokens, const CsVariableRecoveryOps* recovery,
                                    const CsVariableDeclaratorOps* ops, void* context, CsSyntaxArena* arena,
                                    CsSyntaxBuilder* arguments, CsGreenNode* type, CsVariableDeclaratorMode mode,
                                    CsGreenNode** local_function);

typedef struct CsInterfaceNameOps {
    bool (*scan_part)(void* parser, bool operator_context);
    void (*accumulate)(void* parser, CsGreenNode** name, CsGreenNode** separator);
    void (*mark)(void* checkpoint);
    void (*rewind)(void* checkpoint);
    CsGreenNode* (*alias_separator)(void* parser, CsGreenNode* separator);
    CsGreenNode* (*missing_separator)(void* parser, CsGreenNode* separator);
    CsGreenNode* (*event_separator)(void* parser, CsGreenNode* separator);
    CsGreenNode* (*type_parameters)(void* parser);
} CsInterfaceNameOps;

void cs_name_member(void* parser, const CsUsingParserOps* tokens, const CsInterfaceNameOps* ops,
                     void* checkpoint, CsGreenNode** qualifier, CsGreenNode** name,
                     CsGreenNode** type_parameters, bool event);
bool cs_name_operator_start(void* parser, const CsUsingParserOps* tokens, const CsInterfaceNameOps* ops,
                             void* checkpoint, CsGreenNode** qualifier, bool advance);

bool cs_variable_local_function(void* parser, const CsUsingParserOps* tokens,
                                CsGreenNode* (*type_parameters)(void*), CsGreenNode* (*parameters)(void*));
bool cs_variable_end(CsSyntaxKind kind);
CsGreenNode* cs_variable_initializer(void* parser, const CsUsingParserOps* tokens,
                                     CsGreenNode* (*array_initializer)(void*));
bool cs_name_open(void* parser, const CsUsingParserOps* tokens);
bool cs_name_separator(CsSyntaxKind kind);
bool cs_name_accumulate(void* parser, const CsUsingParserOps* tokens, const CsQualifiedNameOps* ops,
                        CsSyntaxArena* arena, uint32_t options, CsGreenNode** name, CsGreenNode** separator);

#ifdef __cplusplus
}
#endif

#endif
