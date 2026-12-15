#ifndef MEP_CRYSTAL_PARSE_OPERATOR_H
#define MEP_CRYSTAL_PARSE_OPERATOR_H

#include "crystal_ast_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CRYSTAL_PREC_OR, CRYSTAL_PREC_AND, CRYSTAL_PREC_ORDER, CRYSTAL_PREC_COMPARE,
    CRYSTAL_PREC_BIT_OR, CRYSTAL_PREC_BIT_AND, CRYSTAL_PREC_SHIFT, CRYSTAL_PREC_ADD,
    CRYSTAL_PREC_MULTIPLY, CRYSTAL_PREC_POWER, CRYSTAL_PREC_NONE
} CrystalPrecedence;
CrystalPrecedence crystal_operator_precedence(CrystalTokenKind token);
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*space)(void* context);
    void* (*operand)(void* context);
    char (*number_prefix)(const void* context);
    void* (*combine)(void* context, void* left, CrystalNodeKind kind, bool right_associative, char signed_prefix);
} CrystalParseBinaryOps;
void* crystal_parse_binary(CrystalPrecedence precedence, const CrystalParseBinaryOps* ops, void* context);

typedef struct {
    CrystalTokenKind kind;
    CrystalAstLocation location;
} CrystalParseToken;
typedef struct {
    CrystalParseToken (*token)(const void* context);
    void (*advance)(void* context);
    void* (*atomic)(void* context);
    void* (*wrap)(void* context, CrystalParseToken token, CrystalNodeKind kind, void* operand);
} CrystalParsePrefixOps;
void* crystal_parse_prefix(const CrystalParsePrefixOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void* (*start)(void* context, bool omitted);
    void* (*append)(void* context, void* lhs, bool exclusive);
} CrystalParseRangeOps;
void* crystal_parse_range(const CrystalParseRangeOps* ops, void* context);
bool crystal_parse_omits_range_end(CrystalTokenKind token, bool end_token);

typedef enum { CRYSTAL_NOT_END, CRYSTAL_IS_END, CRYSTAL_END_UNLESS_COLON } CrystalParseEnd;
CrystalParseEnd crystal_parse_end_token(CrystalTokenKind token, CrystalKeyword keyword);

typedef enum {
    CRYSTAL_TYPE_NEXT, CRYSTAL_TYPE_NEXT_SPACE, CRYSTAL_TYPE_NEXT_LINE, CRYSTAL_TYPE_SKIP_SPACE
} CrystalParseTypeMove;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    CrystalKeyword (*keyword)(const void* context);
    bool (*named_tuple)(void* context);
    bool (*nullable_self)(const void* context);
    void (*move)(void* context, CrystalParseTypeMove move);
} CrystalParseTypeOps;
bool crystal_parse_type_start(const CrystalParseTypeOps* ops, void* context);

typedef enum {
    CRYSTAL_ASSIGN_STOP, CRYSTAL_ASSIGN_SPACE, CRYSTAL_ASSIGN_SIMPLE,
    CRYSTAL_ASSIGN_COMPOUND, CRYSTAL_ASSIGN_UNEXPECTED
} CrystalParseAssignment;
CrystalParseAssignment crystal_parse_assignment(CrystalTokenKind token, bool allow_ops, bool allow_suffix);
bool crystal_parse_assignable(CrystalNodeKind kind, bool assignable_call);
bool crystal_parse_assignment_scope(CrystalNodeKind kind, bool inside_def);

typedef enum {
    CRYSTAL_SUFFIX_STOP, CRYSTAL_SUFFIX_SPACE, CRYSTAL_SUFFIX_IF, CRYSTAL_SUFFIX_UNLESS,
    CRYSTAL_SUFFIX_WHILE, CRYSTAL_SUFFIX_UNTIL, CRYSTAL_SUFFIX_RESCUE, CRYSTAL_SUFFIX_ENSURE,
    CRYSTAL_SUFFIX_CHECK_END
} CrystalParseSuffix;
CrystalParseSuffix crystal_parse_suffix(CrystalTokenKind token, CrystalKeyword keyword);

typedef struct {
    bool (*end)(void* context);
    void* (*empty)(void* context);
    void* (*parse)(void* context);
    void (*separator)(void* context, bool first);
    void (*append)(void* context, void* expression);
    void* (*finish)(void* context);
} CrystalParseExpressionListOps;
void* crystal_parse_expression_list(const CrystalParseExpressionListOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void* (*condition)(void* context);
    void (*before_true)(void* context, void* condition);
    void (*before_false)(void* context);
    void* (*combine)(void* context, void* condition, void* true_value, void* false_value);
} CrystalParseTernaryOps;
void* crystal_parse_ternary(const CrystalParseTernaryOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*advance)(void* context);
    void (*element)(void* context);
} CrystalPercentArrayParseOps;
bool crystal_parse_percent_array(const CrystalPercentArrayParseOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    void (*element)(void* context, bool splat);
    void (*skip)(void* context, bool newline);
} CrystalCollectionParseOps;
bool crystal_parse_collection_tail(CrystalTokenKind closing, const CrystalCollectionParseOps* ops, void* context);

typedef struct {
    CrystalKeyword (*keyword)(void* context);
    void (*clause)(void* context, bool exhaustive);
    void (*otherwise)(void* context);
    void (*finish)(void* context);
    void (*error)(void* context, const char* message, bool unexpected);
} CrystalBranchParseOps;
bool crystal_parse_branches(const CrystalBranchParseOps* ops, void* context, bool select, bool has_condition);

typedef struct {
    bool (*tuple_start)(void* context);
    void (*tuple)(void* context);
    void (*condition)(void* context, bool validate);
    bool (*end)(void* context);
} CrystalWhenParseOps;
void crystal_parse_when_conditions(const CrystalWhenParseOps* ops, void* context, bool tuple, bool exhaustive);
bool crystal_valid_exhaustive_expression(CrystalNodeKind kind, CrystalNodeKind receiver, StrView name,
                                         bool has_arguments);
bool crystal_valid_select_when(CrystalNodeKind kind, CrystalNodeKind value);

typedef struct {
    void (*element)(void* context);
    bool (*comma)(void* context);
    void (*advance)(void* context);
} CrystalWhenTupleOps;
void crystal_parse_when_tuple(const CrystalWhenTupleOps* ops, void* context);

typedef enum {
    CRYSTAL_WHEN_COMMA, CRYSTAL_WHEN_NEWLINE, CRYSTAL_WHEN_SEMICOLON, CRYSTAL_WHEN_THEN, CRYSTAL_WHEN_INVALID
} CrystalWhenSeparator;
CrystalWhenSeparator crystal_when_separator(CrystalTokenKind token, bool then_keyword);
const char* crystal_when_underscore_error(CrystalTokenKind token, bool single, bool exhaustive);

typedef struct {
    CrystalNodeKind kind;
    StrView text;
    unsigned detail;
    bool flag;
    size_t count;
    const void* left;
    const void* right;
} CrystalWhenNode;
typedef struct {
    CrystalWhenNode (*read)(const void* node);
    const void* (*element)(const void* node, size_t index);
    StrView (*name)(const void* node, size_t index);
} CrystalWhenNodeOps;
bool crystal_when_constant(const CrystalWhenNodeOps* ops, const void* node);
bool crystal_when_equal(const CrystalWhenNodeOps* ops, const void* a, const void* b);
void crystal_render_duplicate_when(Str* out, const CrystalWhenNodeOps* ops, const void* node);

typedef struct {
    void (*start_body)(void* context);
    void (*body)(void* context);
    CrystalKeyword (*keyword)(void* context);
    void (*otherwise)(void* context, bool elsif);
    void (*check_end)(void* context);
    void (*record_end)(void* context);
    void (*advance)(void* context);
} CrystalConditionalParseOps;
void crystal_parse_conditional(const CrystalConditionalParseOps* ops, void* context, CrystalNodeKind kind,
                               bool check_end);

typedef struct {
    CrystalKeyword (*keyword)(void* context);
    bool (*rescue)(void* context);
    void (*clause)(void* context, CrystalKeyword keyword);
    void (*finish)(void* context);
    void (*error)(void* context, const char* message, bool at_else);
} CrystalExceptionParseOps;
bool crystal_parse_exception_clauses(const CrystalExceptionParseOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*name)(void* context);
    void (*typed_name)(void* context);
    void (*type)(void* context);
    void (*next_type)(void* context);
    void (*finish_types)(void* context);
} CrystalRescueHeaderOps;
void crystal_parse_rescue_header(const CrystalRescueHeaderOps* ops, void* context);

typedef enum {
    CRYSTAL_TYPE_VARS_ABSENT, CRYSTAL_TYPE_VARS_PRESENT, CRYSTAL_TYPE_VARS_DUPLICATE_SPLAT,
    CRYSTAL_TYPE_VARS_DUPLICATE_NAME, CRYSTAL_TYPE_VARS_EMPTY
} CrystalTypeVarsResult;
typedef struct {
    CrystalTokenKind (*token)(void* context);
    StrView (*name)(void* context);
    void (*advance)(void* context);
    void (*advance_space)(void* context, bool newline);
    void (*check_close)(void* context);
} CrystalTypeVarsParseOps;
CrystalTypeVarsResult crystal_parse_type_vars(const CrystalTypeVarsParseOps* ops, void* context,
                                              StrList* names, int* splat_index);

typedef struct {
    void (*name)(void* context);
    bool (*space)(void* context);
    bool (*type_vars)(void* context);
    bool (*superclass)(void* context);
    void (*statement_end)(void* context, bool required);
    void (*body)(void* context);
    void (*finish)(void* context);
} CrystalTypeDeclarationParseOps;
void crystal_parse_type_declaration(const CrystalTypeDeclarationParseOps* ops, void* context, CrystalNodeKind kind);

typedef enum {
    CRYSTAL_MEMBER_INVALID, CRYSTAL_MEMBER_SEPARATOR, CRYSTAL_MEMBER_ANNOTATION,
    CRYSTAL_MEMBER_MACRO_EXPRESSION, CRYSTAL_MEMBER_MACRO_CONTROL, CRYSTAL_MEMBER_CONSTANT,
    CRYSTAL_MEMBER_EXTERNAL_VAR, CRYSTAL_MEMBER_CLASS_VAR, CRYSTAL_MEMBER_METHOD,
    CRYSTAL_MEMBER_ALIAS, CRYSTAL_MEMBER_FUN, CRYSTAL_MEMBER_TYPE, CRYSTAL_MEMBER_STRUCT,
    CRYSTAL_MEMBER_UNION, CRYSTAL_MEMBER_ENUM
} CrystalDeclarationMember;
CrystalDeclarationMember crystal_declaration_member(bool library, CrystalTokenKind token, CrystalKeyword keyword);

typedef struct {
    void (*skip)(void* context);
    bool (*end)(void* context);
    void (*member)(void* context);
} CrystalDeclarationBodyOps;
void crystal_parse_declaration_body(const CrystalDeclarationBodyOps* ops, void* context, bool library);

typedef struct {
    void (*name)(void* context);
    CrystalTokenKind (*after_name)(void* context);
    void (*base_type)(void* context);
    void (*statement_end)(void* context, bool library);
    void (*body)(void* context, bool library);
    void (*finish)(void* context);
} CrystalMemberDeclarationParseOps;
void crystal_parse_member_declaration(const CrystalMemberDeclarationParseOps* ops, void* context, bool library);

typedef enum {
    CRYSTAL_C_FIELD_GROUP, CRYSTAL_C_FIELD_INCLUDE, CRYSTAL_C_FIELD_MACRO_EXPRESSION,
    CRYSTAL_C_FIELD_MACRO_CONTROL, CRYSTAL_C_FIELD_SEPARATOR
} CrystalCFieldAction;
typedef struct {
    CrystalTokenKind (*token)(void* context);
    CrystalKeyword (*keyword)(void* context);
    void (*member)(void* context, CrystalCFieldAction action);
} CrystalCFieldsParseOps;
void crystal_parse_c_fields(const CrystalCFieldsParseOps* ops, void* context, bool inside_struct);

typedef struct {
    CrystalTokenKind (*advance)(void* context);
    void (*name)(void* context, bool first);
} CrystalCFieldNamesOps;
void crystal_parse_c_field_names(const CrystalCFieldNamesOps* ops, void* context);

typedef StrView (*CrystalArgumentNameAt)(void* context, size_t index);
typedef enum {
    CRYSTAL_ARGUMENT_NAME_OK, CRYSTAL_ARGUMENT_NAME_EMPTY, CRYSTAL_ARGUMENT_NAME_DUPLICATE
} CrystalArgumentNameResult;
CrystalArgumentNameResult crystal_check_argument_name(StrView name, size_t count, CrystalArgumentNameAt name_at,
                                                       void* context, bool require_nonempty);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    StrView (*parameter)(void* context, bool named);
    CrystalArgumentNameAt parameter_name;
    void (*accept_parameter)(void* context, bool named);
    void (*duplicate_parameter)(void* context);
    void (*missing_name)(void* context);
    void (*close)(void* context, bool skip_space);
    void (*finish)(void* context);
    void (*name)(void* context, bool top_level);
    void (*external_name)(void* context, bool quoted);
    void (*return_type)(void* context);
    void (*statement_end)(void* context);
    void (*invalid_external_name)(void* context);
} CrystalFunParseOps;
bool crystal_parse_fun_signature(const CrystalFunParseOps* ops, void* context, bool top_level);

typedef struct {
    CrystalTokenKind (*advance)(void* context, bool newline);
    void (*alias)(void* context);
    void (*type)(void* context);
    void (*invalid_name)(void* context);
    void (*finish)(void* context);
} CrystalExternalVarParseOps;
void crystal_parse_external_var(const CrystalExternalVarParseOps* ops, void* context, StrView name);
void crystal_render_external_var_error(Str* out, StrView name, StrView type);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    bool (*type_start)(void* context);
    void (*next_type)(void* context);
} CrystalTypeListParseOps;
bool crystal_parse_type_list_tail(const CrystalTypeListParseOps* ops, void* context, bool proc);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context, bool newline);
    void (*metaclass_end)(void* context);
    void (*array_size)(void* context);
    void (*array_end)(void* context);
    void (*apply)(void* context, CrystalTokenKind suffix);
} CrystalTypeSuffixParseOps;
void crystal_parse_type_suffixes(const CrystalTypeSuffixParseOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    CrystalNodeKind (*argument)(void* context);
} CrystalGenericArgsParseOps;
bool crystal_parse_generic_arguments(const CrystalGenericArgsParseOps* ops, void* context);

typedef enum {
    CRYSTAL_ATOMIC_TYPE_INVALID, CRYSTAL_ATOMIC_TYPE_SELF, CRYSTAL_ATOMIC_TYPE_NILABLE_SELF,
    CRYSTAL_ATOMIC_TYPE_TYPEOF, CRYSTAL_ATOMIC_TYPE_UNDERSCORE, CRYSTAL_ATOMIC_TYPE_GENERIC,
    CRYSTAL_ATOMIC_TYPE_TUPLE, CRYSTAL_ATOMIC_TYPE_PROC, CRYSTAL_ATOMIC_TYPE_GROUP
} CrystalAtomicType;
CrystalAtomicType crystal_atomic_type(CrystalTokenKind token, CrystalKeyword keyword, StrView identifier);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    void (*input)(void* context, bool first);
    void (*close)(void* context);
    void (*output)(void* context, bool arrow_inside);
    void (*group)(void* context);
} CrystalGroupedTypeParseOps;
void crystal_parse_grouped_type(const CrystalGroupedTypeParseOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*segment)(void* context);
    void (*separator)(void* context);
} CrystalPathParseOps;
void crystal_parse_path_segments(const CrystalPathParseOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    void (*element)(void* context);
} CrystalCommaListParseOps;
void crystal_parse_comma_list(const CrystalCommaListParseOps* ops, void* context, CrystalTokenKind closing,
                              bool allow_trailing);

typedef struct {
    CrystalTokenKind (*argument)(void* context, bool first);
    CrystalTokenKind (*comma)(void* context);
    void (*newline)(void* context);
} CrystalNamedCallParseOps;
void crystal_parse_named_call_args(const CrystalNamedCallParseOps* ops, void* context, bool allow_newline);

typedef struct {
    void (*advance)(void* context);
    void* (*out_argument)(void* context);
    void* (*expression)(void* context);
    void* (*splat)(void* context, void* node, CrystalNodeKind kind);
    void (*error)(void* context, const char* message, void* node);
} CrystalCallArgumentParseOps;
void* crystal_parse_call_argument(const CrystalCallArgumentParseOps* ops, void* context, CrystalTokenKind token,
                                  bool out, uint32_t next_char, bool after_double_splat);

typedef enum {
    CRYSTAL_CALL_POSITIONAL, CRYSTAL_CALL_DOUBLE_SPLAT, CRYSTAL_CALL_NAMED
} CrystalCallArgumentResult;
typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context, bool comma);
    bool (*command_end)(void* context, CrystalTokenKind token);
    bool (*block)(void* context);
    bool (*named)(void* context);
    CrystalCallArgumentResult (*argument)(void* context, bool after_double_splat);
    void (*skip_space)(void* context);
    void (*check_close)(void* context);
    void (*finish)(void* context);
} CrystalCallListParseOps;
void crystal_parse_call_list(const CrystalCallListParseOps* ops, void* context, bool parenthesized);

bool crystal_command_argument_start(CrystalTokenKind token, CrystalKeyword keyword, uint32_t next,
                                     bool check_sign, bool allow_curly, bool allow_beginless_range,
                                     bool stop_on_yield, bool (*colon_space)(void* context), void* context);

typedef enum {
    CRYSTAL_CALL_ENTRY_NONE, CRYSTAL_CALL_ENTRY_PAREN, CRYSTAL_CALL_ENTRY_COMMAND,
    CRYSTAL_CALL_ENTRY_STOPPED_DO, CRYSTAL_CALL_ENTRY_INVALID_DO
} CrystalCallEntry;
CrystalCallEntry crystal_call_entry(CrystalTokenKind token, bool stop_on_do, bool control,
                                    bool (*consume_space)(void* context), void* context);
bool crystal_call_block_arg_follows(CrystalTokenKind token, uint32_t next);

typedef struct {
    CrystalTokenKind (*advance)(void* context);
    uint32_t (*next_char)(void* context);
    void (*shorthand)(void* context, bool percent);
    void (*expression)(void* context);
    void (*finish)(void* context, bool parenthesized);
} CrystalBlockArgParseOps;
void crystal_parse_block_arg(const CrystalBlockArgParseOps* ops, void* context, bool parenthesized);

typedef enum {
    CRYSTAL_SPECIAL_METHOD_NONE, CRYSTAL_SPECIAL_METHOD_IS_A, CRYSTAL_SPECIAL_METHOD_AS,
    CRYSTAL_SPECIAL_METHOD_NILABLE_AS, CRYSTAL_SPECIAL_METHOD_RESPONDS_TO, CRYSTAL_SPECIAL_METHOD_NIL
} CrystalSpecialMethod;
CrystalSpecialMethod crystal_special_method(CrystalKeyword keyword, bool macro_expression);

typedef enum {
    CRYSTAL_RECEIVER_STOP, CRYSTAL_RECEIVER_SPACE, CRYSTAL_RECEIVER_NEWLINE, CRYSTAL_RECEIVER_DOT,
    CRYSTAL_RECEIVER_EMPTY_INDEX, CRYSTAL_RECEIVER_INDEX
} CrystalReceiverSuffix;
CrystalReceiverSuffix crystal_receiver_suffix(CrystalTokenKind token, CrystalNodeKind receiver, bool immediate);

typedef enum {
    CRYSTAL_METHOD_CALL, CRYSTAL_METHOD_SETTER, CRYSTAL_METHOD_COMPOUND_ASSIGN
} CrystalMethodAssignment;
CrystalMethodAssignment crystal_method_assignment(CrystalTokenKind token);

typedef struct {
    CrystalTokenKind (*advance)(void* context, bool skip_space);
    uint32_t (*next_char)(void* context);
    void (*skip_newlines)(void* context);
    void* (*argument)(void* context, bool allow_splat);
    void (*close)(void* context);
} CrystalSetterArgParseOps;
void* crystal_parse_setter_argument(const CrystalSetterArgParseOps* ops, void* context);

typedef struct {
    void (*empty)(void* context);
    void (*arguments)(void* context);
    CrystalTokenKind (*close)(void* context);
    void (*finish)(void* context, bool question);
} CrystalIndexSuffixParseOps;
bool crystal_parse_index_suffix(const CrystalIndexSuffixParseOps* ops, void* context, bool empty);

typedef struct {
    bool (*parameter)(void* context, bool found_splat, int index);
    CrystalTokenKind (*advance)(void* context);
    void (*invalid_separator)(void* context);
} CrystalBlockParamsParseOps;
void crystal_parse_block_parameters(const CrystalBlockParamsParseOps* ops, void* context, CrystalTokenKind closing);

typedef enum {
    CRYSTAL_BLOCK_NONE, CRYSTAL_BLOCK_DO, CRYSTAL_BLOCK_CURLY, CRYSTAL_BLOCK_DUPLICATE
} CrystalBlockStart;
CrystalBlockStart crystal_block_start(CrystalTokenKind token, bool do_keyword, bool stop_on_do, bool has_block);

bool crystal_invalid_parameter_keyword(CrystalKeyword keyword);
bool crystal_record_unique_parameter_name(StrList* names, StrView name);

typedef struct {
    StrView (*name)(void* context);
    CrystalTokenKind (*advance)(void* context);
    void (*duplicate)(void* context);
} CrystalFreeVarsParseOps;
void crystal_parse_free_vars(const CrystalFreeVarsParseOps* ops, void* context, StrList* names);

typedef enum {
    CRYSTAL_PARAM_PREFIX_PLAIN, CRYSTAL_PARAM_PREFIX_BLOCK, CRYSTAL_PARAM_PREFIX_SPLAT, CRYSTAL_PARAM_PREFIX_DOUBLE_SPLAT,
    CRYSTAL_PARAM_PREFIX_AFTER_DOUBLE_SPLAT, CRYSTAL_PARAM_PREFIX_DUPLICATE_SPLAT
} CrystalParameterPrefix;
CrystalParameterPrefix crystal_parameter_prefix(CrystalTokenKind token, bool found_splat, bool found_double_splat);
const char* crystal_parameter_default_error(CrystalParameterPrefix prefix, bool has_default,
                                            bool found_default, bool found_splat);

typedef struct {
    StrView internal;
    StrView external;
} CrystalParameterNames;
typedef enum {
    CRYSTAL_PARAM_NAMES_OK, CRYSTAL_PARAM_DUPLICATE_INTERNAL, CRYSTAL_PARAM_DUPLICATE_EXTERNAL
} CrystalParameterNameResult;
CrystalParameterNameResult crystal_check_parameter_names(CrystalParameterNames names, bool has_external,
    size_t count, CrystalParameterNames (*read)(void* context, size_t index), void* context);

typedef struct {
    bool default_value;
    bool splat;
    bool block;
} CrystalDeclaredParam;
typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*advance)(void* context);
    CrystalDeclaredParam (*parameter)(void* context, bool found_default, bool found_splat);
    void (*check_close)(void* context, bool skip_space);
} CrystalDeclaredParamsParseOps;
int crystal_parse_declared_parameters(const CrystalDeclaredParamsParseOps* ops, void* context);

typedef enum {
    CRYSTAL_DECLARED_PARAMS_OK, CRYSTAL_DECLARED_PARAMS_SETTER_ARITY,
    CRYSTAL_DECLARED_PARAMS_SETTER_BLOCK, CRYSTAL_DECLARED_PARAMS_BARE_SPLAT
} CrystalDeclaredParamsResult;
CrystalDeclaredParamsResult crystal_check_declared_parameters(StrView name, size_t count, int splat_index,
    bool last_unnamed, bool double_splat, bool block, bool method);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*return_type)(void* context);
    bool (*after_space_forall)(void* context);
    void (*free_vars)(void* context);
    bool (*start_body)(void* context);
    void (*body)(void* context, bool empty);
} CrystalMethodTailParseOps;
void crystal_parse_method_tail(const CrystalMethodTailParseOps* ops, void* context, bool abstract_method);

typedef struct {
    bool (*begin)(void* context);
    CrystalTokenKind (*advance)(void* context, bool trim);
    void (*literal)(void* context);
    bool (*expression)(void* context);
    bool (*control)(void* context, bool* trim);
    void (*variable)(void* context);
    void (*error)(void* context, bool eof);
} CrystalMacroBodyParseOps;
bool crystal_parse_macro_body(const CrystalMacroBodyParseOps* ops, void* context);

typedef enum {
    CRYSTAL_MACRO_CONTROL_FOR, CRYSTAL_MACRO_CONTROL_IF, CRYSTAL_MACRO_CONTROL_UNLESS,
    CRYSTAL_MACRO_CONTROL_BEGIN, CRYSTAL_MACRO_CONTROL_STOP, CRYSTAL_MACRO_CONTROL_VERBATIM,
    CRYSTAL_MACRO_CONTROL_EXPRESSION
} CrystalMacroControl;
CrystalMacroControl crystal_macro_control(CrystalKeyword keyword);

typedef struct {
    CrystalTokenKind (*condition)(void* context);
    void* (*inline_expression)(void* context);
    CrystalKeyword (*then_body)(void* context);
    void (*else_body)(void* context, bool elsif);
    void (*finish)(void* context, bool check_keyword);
    void* (*result)(void* context);
    void (*error)(void* context);
} CrystalMacroIfParseOps;
void* crystal_parse_macro_if(const CrystalMacroIfParseOps* ops, void* context, bool check_end, bool unless);

bool crystal_macro_trim_marker(uint32_t current, uint32_t next);
CrystalNodeKind crystal_macro_splat(CrystalTokenKind token);

typedef struct {
    StrView digits;
    int32_t value;
    bool question;
    bool valid;
} CrystalMatchIndex;
CrystalMatchIndex crystal_parse_match_index(StrView text);
StrView crystal_magic_directory(StrView filename);

CrystalNodeKind crystal_type_argument_kind(CrystalTokenKind token, CrystalKeyword keyword);
const char* crystal_offset_operand_error(CrystalTokenKind token, CrystalNumberKind number);

typedef struct {
    void (*advance)(void* context, bool newline);
    void (*check)(void* context, CrystalTokenKind token);
    void (*operand)(void* context, CrystalNodeKind kind);
    void (*offset)(void* context);
    void (*skip)(void* context, bool newline);
    void (*record_end)(void* context);
} CrystalIntrinsicParseOps;
void crystal_parse_intrinsic(const CrystalIntrinsicParseOps* ops, void* context, CrystalNodeKind kind);

typedef uint32_t (*CrystalLookaheadAdvance)(void* context);
bool crystal_lookahead_colon_space(uint32_t current, CrystalLookaheadAdvance advance, void* context);
bool crystal_lookahead_sign(uint32_t current, CrystalLookaheadAdvance advance, void* context);

typedef struct {
    void (*advance)(void* context);
    CrystalTokenKind (*type)(void* context);
    void (*initializer)(void* context);
} CrystalVariableDeclarationParseOps;
void crystal_parse_variable_declaration(const CrystalVariableDeclarationParseOps* ops, void* context);

typedef enum {
    CRYSTAL_BRACE_HASH, CRYSTAL_BRACE_TUPLE, CRYSTAL_BRACE_TUPLE_COMMA,
    CRYSTAL_BRACE_TUPLE_NEWLINE, CRYSTAL_BRACE_NAMED_TUPLE,
    CRYSTAL_BRACE_INVALID_SPLAT, CRYSTAL_BRACE_INVALID_SPACE,
    CRYSTAL_BRACE_INVALID_NAMED, CRYSTAL_BRACE_EMPTY_KEY
} CrystalBraceLiteral;
CrystalBraceLiteral crystal_brace_literal(CrystalTokenKind token, bool splat, bool adjacent,
                                          bool string_key, bool empty_key, bool allow_named);

typedef struct {
    void (*advance)(void* context);
    void (*type)(void* context, bool value);
    void (*arrow)(void* context);
} CrystalCollectionTypesParseOps;
const char* crystal_parse_collection_types(const CrystalCollectionTypesParseOps* ops, void* context,
                                           bool hash, bool allow_types, bool has_types, bool empty);

typedef struct {
    CrystalNodeKind (*body)(void* context);
    bool (*of_after_space)(void* context);
    void (*error)(void* context, bool has_of);
} CrystalTypedLiteralParseOps;
CrystalNodeKind crystal_typed_literal(const CrystalTypedLiteralParseOps* ops, void* context, CrystalTokenKind token);

typedef struct {
    CrystalTokenKind (*open)(void* context);
    void (*before_expression)(void* context);
    CrystalTokenKind (*expression)(void* context);
    CrystalTokenKind (*statement_end)(void* context);
    void (*close)(void* context, bool empty);
    void (*error)(void* context);
} CrystalParenExpressionParseOps;
void crystal_parse_paren_expression(const CrystalParenExpressionParseOps* ops, void* context);

typedef enum {
    CRYSTAL_CONTROL_NO_VALUE, CRYSTAL_CONTROL_SINGLE_VALUE, CRYSTAL_CONTROL_TUPLE_VALUE
} CrystalControlValue;
CrystalControlValue crystal_control_value(size_t count, CrystalNodeKind first);
int crystal_yield_arity(int previous, bool has_args, size_t count);

#ifdef __cplusplus
}
#endif

#endif
