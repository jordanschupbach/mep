// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

bool cs_lang_is_end_of_field_declaration(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

CsGreenNode *cs_lang_parse_field_declaration_variable_declarators(CsParser *self, CsGreenNode *type,
                                                                  CsVariableFlags flags, CsSyntaxKind parentKind) {
    const bool variableDeclarationsExpected = cs_variable_field_expected(parentKind);
    CsSyntaxBuilder *variables = cs_list_acquire(&self->_pool);
    CsTerminatorState saveTerm = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsEndOfFieldDeclaration;
    CsGreenNode *localFunction = NULL;
    cs_lang_parse_variable_declarators(self, type, flags, variables, variableDeclarationsExpected, false, false, NULL,
                                       NULL, &localFunction);
    self->_termState = saveTerm;
    return cs_list_release(&self->_pool, variables);
}

typedef struct {
    CsParser *parser;
    CsGreenNode *type;
    CsVariableFlags flags;
    CsSyntaxBuilder *variables;
    CsGreenNode *attributes;
    CsGreenNode *modifiers;
} LangParseVariableDeclaratorsContext;

static CsGreenNode *lang_parse_variable_declarators_declarator(void *data, bool first, bool allowLocal,
                                                               CsGreenNode **local) {
    LangParseVariableDeclaratorsContext *c = ((LangParseVariableDeclaratorsContext *)data);
    CsGreenNode *node = cs_lang_parse_variable_declarator(c->parser, c->type, c->flags, first, allowLocal,
                                                          c->attributes, c->modifiers, local, false);
    return node;
}

static bool lang_parse_variable_declarators_true_identifier(void *data, CsGreenNode *token) {
    return cs_lang_is_true_identifier_token(((LangParseVariableDeclaratorsContext *)data)->parser, token);
}

static bool lang_parse_variable_declarators_skip(void *data) {
    LangParseVariableDeclaratorsContext *c = ((LangParseVariableDeclaratorsContext *)data);
    return cs_lang_skip_bad_variable_list_tokens(c->parser, c->variables, CS_SYNTAX_KIND_CommaToken) ==
           CS_POST_SKIP_ACTION_Abort;
}

void cs_lang_parse_variable_declarators(CsParser *self, CsGreenNode *type, CsVariableFlags flags,
                                        CsSyntaxBuilder *variables, bool variableDeclarationsExpected,
                                        bool allowLocalFunctions, bool stopOnCloseParen, CsGreenNode *attributes,
                                        CsGreenNode *mods, CsGreenNode **localFunction) {
    LangParseVariableDeclaratorsContext context = {self, type, flags, variables, attributes, mods};
    static const CsVariableListOps ops = {
        lang_parse_variable_declarators_declarator,
        lang_parse_variable_declarators_true_identifier,
        lang_parse_variable_declarators_skip,
    };
    if (!cs_variable_declarators(self, cs_lang_using_parser_ops(), &ops, &context, variables,
                                 variableDeclarationsExpected, allowLocalFunctions, stopOnCloseParen,
                                 ((flags & CS_VARIABLE_FLAGS_ForStatement) != 0), localFunction))
        abort();
}

static bool lang_skip_bad_variable_list_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken;
}

static bool lang_skip_bad_variable_list_tokens_current_token_2(CsParser *p, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(p)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

CsPostSkipAction cs_lang_skip_bad_variable_list_tokens(CsParser *self, CsSyntaxBuilder *list, CsSyntaxKind expected) {
    CsGreenNode *tmp = NULL;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, &tmp, list, lang_skip_bad_variable_list_tokens_current_token,
        lang_skip_bad_variable_list_tokens_current_token_2, expected, CS_SYNTAX_KIND_None);
}

static CsMissingVariableName lang_variable_recovery_ops_missing_name(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *token = cs_lang_create_missing_identifier_token();
    CsSpanPair pair = cs_base_get_diagnostic_span_for_missing_node_or_token(p, token);
    int offset = pair.first, width = pair.second;
    return (CsMissingVariableName){token, offset, width};
}

static bool lang_variable_recovery_ops_local_function(void *data) {
    return cs_lang_is_local_function_after_identifier(((CsParser *)data));
}

static CsGreenNode *lang_variable_recovery_ops_name_error(void *data, CsMissingVariableName missing) {
    return cs_base_add_error_span(((CsParser *)data), missing.token, missing.offset, missing.width,
                                  CS_ERROR_ERR_IdentifierExpected, (CsErrorArgs){0});
}

static bool lang_variable_recovery_ops_contains_error(void *unused0, CsGreenNode *node) {
    (void)unused0;
    return cs_lang_contains_error_diagnostic(node);
}

static bool lang_variable_recovery_ops_expression_start(void *data) {
    return cs_lang_can_start_expression(((CsParser *)data));
}

static CsGreenNode *lang_variable_recovery_ops_probe_expression(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint reset = cs_checkpoint(p, true);
    {
        CsGreenNode *return_value = cs_lang_parse_expression_core(p);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

const CsVariableRecoveryOps *cs_lang_variable_recovery_ops(void) {
    static const CsVariableRecoveryOps ops = {
        lang_variable_recovery_ops_missing_name,     lang_variable_recovery_ops_local_function,
        lang_variable_recovery_ops_name_error,       lang_variable_recovery_ops_contains_error,
        lang_variable_recovery_ops_expression_start, lang_variable_recovery_ops_probe_expression,
    };
    return &ops;
}

typedef struct {
    CsParser *parser;
    CsGreenNode *attributes;
    CsGreenNode *modifiers;
} LangParseVariableDeclaratorContext;

static bool lang_parse_variable_declarator_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static CsGreenNode *lang_parse_variable_declarator_local_function(void *data, CsGreenNode *type, CsGreenNode *name) {
    LangParseVariableDeclaratorContext *c = ((LangParseVariableDeclaratorContext *)data);
    return cs_lang_try_parse_local_function_statement_body(c->parser, c->attributes, c->modifiers, type, name);
}

static CsGreenNode *lang_parse_variable_declarator_error(void *data, CsGreenNode *node, uint16_t code) {
    return cs_base_add_error(((CsParser *)data), node, ((CsErrorCode)code));
}

static bool lang_parse_variable_declarator_lambda(void *data) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), CS_PRECEDENCE_Expression);
}

static CsGreenNode *lang_parse_variable_declarator_initializer(void *data) {
    return cs_lang_parse_variable_initializer(((CsParser *)data));
}

static CsGreenNode *lang_parse_variable_declarator_bracketed_arguments(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsPossibleEndOfVariableDeclaration;
    {
        CsGreenNode *return_value = cs_lang_parse_bracketed_argument_list(p);
        p->_termState = saved;
        return return_value;
    }
}

static CsVariableRank lang_parse_variable_declarator_rank(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsPossibleEndOfVariableDeclaration;
    bool sized;
    CsGreenNode *rank = cs_lang_parse_array_rank_specifier(p, &sized);
    {
        CsVariableRank return_value =
            (CsVariableRank){cs_node_field(rank, CS_FIELD_OpenBracketToken), cs_node_field(rank, CS_FIELD_Sizes),
                             cs_node_field(rank, CS_FIELD_CloseBracketToken), sized};
        p->_termState = saved;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_variable_declarator(CsParser *self, CsGreenNode *parentType, CsVariableFlags flags,
                                               bool isFirst, bool allowLocalFunctions, CsGreenNode *attributes,
                                               CsGreenNode *mods, CsGreenNode **localFunction,
                                               bool isExpressionContext) {
    if (!isExpressionContext) {
        CsDisposableResetPoint reset = cs_checkpoint(self, true);
        {
            CsGreenNode *recovered = cs_variable_newline_declarator(self, cs_lang_using_parser_ops(),
                                                                    cs_lang_variable_recovery_ops(), parentType);
            if (recovered) {
                (*localFunction) = NULL;
                {
                    CsGreenNode *return_value = recovered;
                    cs_checkpoint_free(&reset);
                    return return_value;
                }
            }
        }
        cs_checkpoint_free(&reset);
    }
    LangParseVariableDeclaratorContext context = {self, attributes, mods};
    static const CsVariableDeclaratorOps ops = {
        lang_parse_variable_declarator_true_identifier,
        lang_parse_variable_declarator_local_function,
        lang_parse_variable_declarator_error,
        lang_parse_variable_declarator_lambda,
        lang_parse_variable_declarator_initializer,
        lang_parse_variable_declarator_bracketed_arguments,
        lang_parse_variable_declarator_rank,
    };
    CsSyntaxBuilder *arguments = cs_list_acquire(&self->_pool);
    const CsVariableDeclaratorMode mode = {isFirst, allowLocalFunctions, ((flags & CS_VARIABLE_FLAGS_Fixed) != 0),
                                           ((flags & CS_VARIABLE_FLAGS_Const) != 0),
                                           ((flags & CS_VARIABLE_FLAGS_LocalOrField) != 0)};
    CsGreenNode *node =
        cs_variable_declarator(self, cs_lang_using_parser_ops(), cs_lang_variable_recovery_ops(), &ops, &context,
                               cs_syntax_current_arena(), arguments, parentType, mode, localFunction);
    if (!node && !(*localFunction)) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, arguments);
        return return_value;
    }
}

static CsGreenNode *lang_is_local_function_after_identifier_parse_type_parameter_list(void *data) {
    return cs_lang_parse_type_parameter_list(((CsParser *)data));
}

static CsGreenNode *lang_is_local_function_after_identifier_parse_parenthesized_parameter_list(void *data) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)data), false);
}

bool cs_lang_is_local_function_after_identifier(CsParser *self) {
    CsDisposableResetPoint reset = cs_checkpoint(self, true);
    {
        bool return_value = cs_variable_local_function(
            self, cs_lang_using_parser_ops(), lang_is_local_function_after_identifier_parse_type_parameter_list,
            lang_is_local_function_after_identifier_parse_parenthesized_parameter_list);
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

bool cs_lang_is_possible_end_of_variable_declaration(CsParser *self) {
    return cs_variable_end(cs_base_current_token(self)->kind);
}

static CsGreenNode *lang_parse_variable_initializer_parse_array_initializer(void *data) {
    return cs_lang_parse_array_initializer(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_variable_initializer(CsParser *self) {
    return cs_variable_initializer(self, cs_lang_using_parser_ops(),
                                   lang_parse_variable_initializer_parse_array_initializer);
}

bool cs_lang_is_possible_variable_initializer(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBraceToken || cs_lang_is_possible_expression(self);
}

static CsGreenNode *lang_declaration_parser_ops_constant_variables(void *data, CsGreenNode *type, CsSyntaxKind parent) {
    return cs_lang_parse_field_declaration_variable_declarators(((CsParser *)data), type, CS_VARIABLE_FLAGS_Const,
                                                                parent);
}

static CsGreenNode *lang_declaration_parser_ops_return_type(void *data) {
    return cs_lang_parse_return_type(((CsParser *)data));
}

static uint32_t lang_declaration_parser_ops_enter_signature(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfMethodSignature;
    return ((uint32_t)saved);
}

static void lang_declaration_parser_ops_restore_signature(void *data, uint32_t state) {
    ((CsParser *)data)->_termState = ((CsTerminatorState)state);
}

static CsGreenNode *lang_declaration_parser_ops_type_parameters(void *data) {
    return cs_lang_parse_type_parameter_list(((CsParser *)data));
}

static CsGreenNode *lang_declaration_parser_ops_parameters(void *data) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)data), false);
}

static CsGreenNode *lang_declaration_parser_ops_constraints(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *list = cs_list_acquire(&p->_pool);
    cs_lang_parse_type_parameter_constraint_clauses(p, list);
    {
        CsGreenNode *return_value = cs_list_build(list);
        cs_syntax_pool_release(&p->_pool, list);
        return return_value;
    }
}

static CsGreenNode *lang_declaration_parser_ops_generic_enum_error(void *data, CsGreenNode *name) {
    return cs_base_add_error(((CsParser *)data), name, CS_ERROR_ERR_UnexpectedGenericName);
}

static bool lang_declaration_parser_ops_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken &&
           cs_base_current_token(q)->kind != CS_SYNTAX_KIND_SemicolonToken &&
           !cs_lang_is_possible_enum_member_declaration(q);
}

static bool lang_declaration_parser_ops_current_token_2(CsParser *q, CsSyntaxKind closer) {
    return cs_base_current_token(q)->kind == closer;
}

static CsPostSkipAction lang_declaration_parser_ops_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *self, CsGreenNode **opener, CsSyntaxBuilder *list, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, opener, list, lang_declaration_parser_ops_current_token, lang_declaration_parser_ops_current_token_2,
        expected, close);
}

static bool lang_declaration_parser_ops_is_possible_enum_member_declaration(CsParser *q) {
    return cs_lang_is_possible_enum_member_declaration(q);
}

static CsGreenNode *lang_declaration_parser_ops_parse_enum_member_declaration(CsParser *q) {
    return cs_lang_parse_enum_member_declaration(q);
}

static CsGreenNode *lang_declaration_parser_ops_enum_members(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    const CsSkipBadTokensFn skip = lang_declaration_parser_ops_skip_bad_separated_list_tokens_with_expected_kind;
    return cs_lang_parse_comma_separated_syntax_list(
        p, open, CS_SYNTAX_KIND_CloseBraceToken, lang_declaration_parser_ops_is_possible_enum_member_declaration,
        lang_declaration_parser_ops_parse_enum_member_declaration, skip, true, false, true);
}

static CsGreenNode *lang_declaration_parser_ops_attributes(void *data) {
    return cs_lang_parse_attribute_declarations(((CsParser *)data), false);
}

static CsGreenNode *lang_declaration_parser_ops_missing_constant(void *data) {
    return cs_lang_parse_identifier_name(((CsParser *)data), CS_ERROR_ERR_ConstantExpected);
}

const CsDeclarationParserOps *cs_lang_declaration_parser_ops(void) {
    static const CsDeclarationParserOps ops = {
        lang_declaration_parser_ops_constant_variables, lang_declaration_parser_ops_return_type,
        lang_declaration_parser_ops_enter_signature,    lang_declaration_parser_ops_restore_signature,
        lang_declaration_parser_ops_type_parameters,    lang_declaration_parser_ops_parameters,
        lang_declaration_parser_ops_constraints,        lang_declaration_parser_ops_generic_enum_error,
        lang_declaration_parser_ops_enum_members,       lang_declaration_parser_ops_attributes,
        lang_declaration_parser_ops_missing_constant,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_constant_field_declaration(CsParser *self, CsGreenNode *attributes,
                                                      CsSyntaxBuilder *modifiers, CsSyntaxKind parentKind) {
    CsGreenNode *declaration =
        cs_variable_constant_field(self, cs_lang_using_parser_ops(), cs_lang_declaration_parser_ops(),
                                   cs_syntax_current_arena(), attributes, modifiers, parentKind);
    if (!declaration) abort();
    return declaration;
}

CsGreenNode *cs_lang_parse_delegate_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers) {
    const CsTerminatorState saved = self->_termState;
    CsGreenNode *declaration = cs_variable_delegate(self, cs_lang_using_parser_ops(), cs_lang_declaration_parser_ops(),
                                                    cs_syntax_current_arena(), attributes, modifiers);
    if (!declaration) abort();
    {
        CsGreenNode *return_value = declaration;
        self->_termState = saved;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_enum_declaration(CsParser *self, CsGreenNode *attributes, CsSyntaxBuilder *modifiers) {
    CsGreenNode *declaration = cs_variable_enum(self, cs_lang_using_parser_ops(), cs_lang_declaration_parser_ops(),
                                                cs_syntax_current_arena(), attributes, modifiers);
    if (!declaration) abort();
    return declaration;
}

CsGreenNode *cs_lang_parse_enum_member_declaration(CsParser *self) {
    return cs_variable_enum_member(self, cs_lang_using_parser_ops(), cs_lang_declaration_parser_ops());
}

bool cs_lang_is_possible_enum_member_declaration(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBracketToken || cs_lang_is_true_identifier(self);
}

bool cs_lang_is_dot_or_colon_colon(CsParser *self) {
    return cs_name_separator(cs_base_current_token(self)->kind);
}

CsGreenNode *cs_lang_parse_name(CsParser *self) {
    return cs_lang_parse_qualified_name(self, CS_NAME_OPTIONS_None);
}

static bool lang_name_parser_ops_partial_member(void *data) {
    return cs_lang_is_partial_member(((CsParser *)data));
}

static bool lang_name_parser_ops_query_keyword(void *data, CsGreenNode *token) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_in_query(p) && cs_lang_is_token_query_contextual_keyword(token);
}

static CsGreenNode *lang_name_parser_ops_identifier_error(void *data, CsGreenNode *node, uint16_t code,
                                                          const CsGreenNode *unexpected) {
    CsParser *p = ((CsParser *)data);
    const CsErrorCode error = ((CsErrorCode)code);
    return unexpected ? cs_base_add_error_args(p, node, error, (CsErrorArgs){.items = {unexpected->text}, .len = 1})
                      : cs_base_add_error(p, node, error);
}

static CsGreenNode *lang_name_parser_ops_type_parameter_attributes(void *data) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState = CS_TERMINATOR_STATE_IsEndOfTypeArgumentList;
    {
        CsGreenNode *return_value = cs_lang_parse_attribute_declarations(p, false);
        p->_termState = saved;
        return return_value;
    }
}

static bool lang_name_parser_ops_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken;
}

static bool lang_name_parser_ops_current_token_2(CsParser *q, CsSyntaxKind kind) {
    return cs_base_current_token(q)->kind == kind;
}

static CsPostSkipAction lang_name_parser_ops_skip_bad_separated_list_tokens_with_expected_kind(
    CsParser *self, CsGreenNode **opener, CsSyntaxBuilder *items, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, opener, items, lang_name_parser_ops_current_token, lang_name_parser_ops_current_token_2, expected, close);
}

static bool lang_name_parser_ops_is_start_of_type_parameter(CsParser *q) {
    return cs_lang_is_start_of_type_parameter(q);
}

static CsGreenNode *lang_name_parser_ops_parse_type_parameter(CsParser *q) {
    return cs_lang_parse_type_parameter(q);
}

static CsGreenNode *lang_name_parser_ops_type_parameters(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState saved = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfTypeParameterList;
    const CsSkipBadTokensFn skip = lang_name_parser_ops_skip_bad_separated_list_tokens_with_expected_kind;
    {
        CsGreenNode *return_value = cs_lang_parse_comma_separated_syntax_list(
            p, open, CS_SYNTAX_KIND_GreaterThanToken, lang_name_parser_ops_is_start_of_type_parameter,
            lang_name_parser_ops_parse_type_parameter, skip, false, true, false);
        p->_termState = saved;
        return return_value;
    }
}

const CsNameParserOps *cs_lang_name_parser_ops(void) {
    static const CsNameParserOps ops = {
        lang_name_parser_ops_partial_member,   lang_name_parser_ops_query_keyword,
        lang_name_parser_ops_identifier_error, lang_name_parser_ops_type_parameter_attributes,
        lang_name_parser_ops_type_parameters,
    };
    return &ops;
}

CsGreenNode *cs_lang_create_missing_identifier_name(CsParser *self) {
    (void)self;
    CsGreenNode *node = cs_name_missing_identifier(cs_syntax_current_arena(), true);
    if (!node) abort();
    return node;
}

CsGreenNode *cs_lang_create_missing_identifier_token(void) {
    CsGreenNode *node = cs_name_missing_identifier(cs_syntax_current_arena(), false);
    if (!node) abort();
    return node;
}

bool cs_lang_is_true_identifier(CsParser *self) {
    return cs_name_true_identifier(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops());
}

bool cs_lang_is_true_identifier_token(CsParser *self, CsGreenNode *token) {
    return cs_name_identifier_token(self, cs_lang_name_parser_ops(), token);
}

CsGreenNode *cs_lang_parse_identifier_name(CsParser *self, CsErrorCode code) {
    return cs_factory_make_IdentifierName(cs_lang_parse_identifier_token(self, code));
}

CsGreenNode *cs_lang_parse_identifier_token(CsParser *self, CsErrorCode code) {
    CsGreenNode *token =
        cs_name_parse_identifier(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops(), cs_syntax_current_arena(),
                                 cs_lang_is_in_async(self), ((uint16_t)code));
    if (!token) abort();
    return token;
}

bool cs_lang_is_current_token_query_keyword_in_query(CsParser *self) {
    return cs_lang_is_in_query(self) && cs_lang_is_current_token_query_contextual_keyword(self);
}

bool cs_lang_is_current_token_partial_keyword_of_partial_member_or_type(CsParser *self) {
    return cs_name_partial_keyword(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops());
}

bool cs_lang_is_current_token_field_in_keyword_context(CsParser *self) {
    return cs_base_current_token(self)->contextual_kind == CS_SYNTAX_KIND_FieldKeyword &&
           cs_lang_is_in_field_keyword_context(self) && cs_base_is_feature_enabled(0);
}

CsGreenNode *cs_lang_parse_type_parameter_list(CsParser *self) {
    return cs_name_type_parameter_list(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops());
}

bool cs_lang_is_start_of_type_parameter(CsParser *self) {
    return cs_name_type_parameter_start(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops());
}

CsGreenNode *cs_lang_parse_type_parameter(CsParser *self) {
    CsGreenNode *node =
        cs_name_type_parameter(self, cs_lang_using_parser_ops(), cs_lang_name_parser_ops(), cs_syntax_current_arena());
    if (!node) abort();
    return node;
}

static bool lang_qualified_name_ops_generic(void *data, uint32_t rawOptions) {
    CsParser *p = ((CsParser *)data);
    const CsNameOptions options = ((CsNameOptions)rawOptions);
    CsDisposableResetPoint reset = cs_checkpoint(p, true);
    const CsScanTypeArgumentListKind kind = cs_lang_scan_type_argument_list(p, options);
    {
        bool return_value = kind == CS_SCAN_TYPE_ARGUMENT_LIST_KIND_DefiniteTypeArgumentList ||
                            (kind == CS_SCAN_TYPE_ARGUMENT_LIST_KIND_PossibleTypeArgumentList &&
                             ((options & CS_NAME_OPTIONS_InTypeList) != 0));
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static CsGreenNode *lang_qualified_name_ops_type_arguments(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *types = cs_list_acquire(&p->_pool);
    CsGreenNode *open;
    CsGreenNode *close;
    cs_lang_parse_type_argument_list(p, &open, types, &close);
    {
        CsGreenNode *return_value = cs_factory_make_TypeArgumentList(open, cs_list_build(types), close);
        cs_syntax_pool_release(&p->_pool, types);
        return return_value;
    }
}

static CsGreenNode *lang_qualified_name_ops_invalid_alias(void *data, CsGreenNode *separator) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_convert_to_missing_with_trailing_trivia(
        p, cs_base_add_error(p, separator, CS_ERROR_ERR_UnexpectedAliasedName), CS_SYNTAX_KIND_DotToken);
}

const CsQualifiedNameOps *cs_lang_qualified_name_ops(void) {
    static const CsQualifiedNameOps ops = {
        lang_qualified_name_ops_generic,
        lang_qualified_name_ops_type_arguments,
        lang_qualified_name_ops_invalid_alias,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_simple_name(CsParser *self, CsNameOptions options) {
    return cs_name_simple(self, cs_lang_using_parser_ops(), cs_lang_qualified_name_ops(), ((uint32_t)options));
}

static bool lang_type_argument_scan_ops_open_name(void *data) {
    return cs_lang_is_open_name(((CsParser *)data));
}

static CsTypeScan lang_type_argument_scan_ops_type(void *data) {
    CsGreenNode *ignored;
    return ((CsTypeScan)cs_lang_scan_type_last(((CsParser *)data), &ignored, false));
}

const CsTypeArgumentScanOps *cs_lang_type_argument_scan_ops(void) {
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_NotType) == CS_SCAN_NOT_TYPE, "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_MustBeType) == CS_SCAN_MUST_BE_TYPE, "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_GenericTypeOrMethod) == CS_SCAN_GENERIC_OR_METHOD, "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_GenericTypeOrExpression) == CS_SCAN_GENERIC_OR_EXPRESSION,
                   "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_NullableType) == CS_SCAN_NULLABLE, "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_FLAGS_TupleType) == CS_SCAN_TUPLE, "parser constants");
    static const CsTypeArgumentScanOps ops = {
        lang_type_argument_scan_ops_open_name,
        lang_type_argument_scan_ops_type,
    };
    return &ops;
}

CsScanTypeArgumentListKind cs_lang_scan_type_argument_list(CsParser *self, CsNameOptions options) {
    _Static_assert(((int)CS_SCAN_TYPE_ARGUMENT_LIST_KIND_NotTypeArgumentList) == CS_ARGS_NO, "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_ARGUMENT_LIST_KIND_PossibleTypeArgumentList) == CS_ARGS_POSSIBLE,
                   "parser constants");
    _Static_assert(((int)CS_SCAN_TYPE_ARGUMENT_LIST_KIND_DefiniteTypeArgumentList) == CS_ARGS_DEFINITE,
                   "parser constants");
    return ((CsScanTypeArgumentListKind)cs_name_scan_arguments(self, cs_lang_using_parser_ops(),
                                                               cs_lang_type_argument_scan_ops(), ((uint32_t)options)));
}

CsScanTypeFlags cs_lang_scan_possible_type_argument_list(CsParser *self, CsGreenNode **greaterThanToken,
                                                         bool *isDefinitelyTypeArgumentList) {
    return ((CsScanTypeFlags)cs_name_scan_possible_arguments(self, cs_lang_using_parser_ops(),
                                                             cs_lang_type_argument_scan_ops(), greaterThanToken,
                                                             isDefinitelyTypeArgumentList));
}

static bool lang_parse_type_argument_list_open_name(void *data) {
    return cs_lang_is_open_name(((CsParser *)data));
}

static bool lang_parse_type_argument_list_possible_type(void *data) {
    return cs_lang_is_possible_type(((CsParser *)data));
}

static bool lang_parse_type_argument_list_skip(void *data, CsSyntaxBuilder *list) {
    return cs_lang_skip_bad_type_argument_list_tokens(((CsParser *)data), list, CS_SYNTAX_KIND_CommaToken) ==
           CS_POST_SKIP_ACTION_Abort;
}

static CsGreenNode *lang_parse_type_argument_list_attributes(void *data) {
    return cs_lang_name_parser_ops()->type_parameter_attributes(data);
}

static CsGreenNode *lang_parse_type_argument_list_error(void *data, CsGreenNode *node, uint16_t code) {
    return cs_base_add_error(((CsParser *)data), node, ((CsErrorCode)code));
}

static CsGreenNode *lang_parse_type_argument_list_leading_skipped(void *data, CsGreenNode *node, CsGreenNode *skipped) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)data), node, skipped);
}

void cs_lang_parse_type_argument_list(CsParser *self, CsGreenNode **open, CsSyntaxBuilder *types, CsGreenNode **close) {
    static const CsTypeArgumentParserOps ops = {
        lang_parse_type_argument_list_open_name, lang_parse_type_argument_list_possible_type,
        lang_parse_type_argument_list_skip,      lang_parse_type_argument_list_attributes,
        lang_parse_type_argument_list_error,     lang_parse_type_argument_list_leading_skipped,
    };
    if (!cs_name_type_arguments(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), types, open, close))
        abort();
}

static bool lang_skip_bad_type_argument_list_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_type(p);
}

static bool lang_skip_bad_type_argument_list_tokens_current_token_2(CsParser *p, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(p)->kind == CS_SYNTAX_KIND_GreaterThanToken;
}

CsPostSkipAction cs_lang_skip_bad_type_argument_list_tokens(CsParser *self, CsSyntaxBuilder *list,
                                                            CsSyntaxKind expected) {
    CsGreenNode *tmp = NULL;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, &tmp, list, lang_skip_bad_type_argument_list_tokens_current_token,
        lang_skip_bad_type_argument_list_tokens_current_token_2, expected, CS_SYNTAX_KIND_None);
}

bool cs_lang_is_end_of_type_argument_list(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_GreaterThanToken;
}

bool cs_lang_is_open_name(CsParser *self) {
    return cs_name_open(self, cs_lang_using_parser_ops());
}

static bool lang_interface_name_ops_scan_part(void *data, bool operatorContext) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint reset = cs_checkpoint(p, true);
    if (operatorContext && cs_lang_is_operator_keyword(p)) {
        bool return_value = false;
        cs_checkpoint_free(&reset);
        return return_value;
    }
    cs_lang_scan_named_type_part(p);
    {
        bool return_value = cs_lang_is_dot_or_colon_colon(p) || (operatorContext && cs_lang_is_operator_keyword(p));
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static void lang_interface_name_ops_accumulate(void *data, CsGreenNode **name, CsGreenNode **separator) {
    cs_lang_accumulate_explicit_interface_name(((CsParser *)data), name, separator);
}

static void lang_interface_name_ops_mark(void *data) {
    CsInterfaceCheckpoint *c = ((CsInterfaceCheckpoint *)data);
    c->saved = true;
    c->point = cs_lang_get_reset_point(c->parser);
}

static void lang_interface_name_ops_rewind(void *data) {
    CsInterfaceCheckpoint *c = ((CsInterfaceCheckpoint *)data);
    cs_lang_reset(c->parser, &c->point);
}

static CsGreenNode *lang_interface_name_ops_alias_separator(void *data, CsGreenNode *separator) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_convert_to_missing_with_trailing_trivia(
        p, cs_base_add_error(p, separator, CS_ERROR_ERR_AliasQualAsExpression), CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_interface_name_ops_missing_separator(void *data, CsGreenNode *separator) {
    CsParser *p = ((CsParser *)data);
    separator = cs_base_with_additional_diagnostics(
        p, separator,
        cs_base_get_expected_token_error(p, CS_SYNTAX_KIND_DotToken, separator->kind,
                                         cs_green_trivia_width(separator, false), cs_node_width(separator)));
    return cs_lang_convert_to_missing_with_trailing_trivia(p, separator, CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_interface_name_ops_event_separator(void *data, CsGreenNode *separator) {
    return cs_base_add_error(((CsParser *)data), separator, CS_ERROR_ERR_ExplicitEventFieldImpl);
}

static CsGreenNode *lang_interface_name_ops_type_parameters(void *data) {
    return cs_lang_parse_type_parameter_list(((CsParser *)data));
}

const CsInterfaceNameOps *cs_lang_interface_name_ops(void) {
    static const CsInterfaceNameOps ops = {
        lang_interface_name_ops_scan_part,
        lang_interface_name_ops_accumulate,
        lang_interface_name_ops_mark,
        lang_interface_name_ops_rewind,
        lang_interface_name_ops_alias_separator,
        lang_interface_name_ops_missing_separator,
        lang_interface_name_ops_event_separator,
        lang_interface_name_ops_type_parameters,
    };
    return &ops;
}

void cs_lang_parse_member_name(CsParser *self, CsGreenNode **explicitInterfaceOpt, CsGreenNode **identifierOrThisOpt,
                               CsGreenNode **typeParameterListOpt, bool isEvent) {
    CsInterfaceCheckpoint checkpoint = {.parser = self};
    cs_name_member(self, cs_lang_using_parser_ops(), cs_lang_interface_name_ops(), &checkpoint, explicitInterfaceOpt,
                   identifierOrThisOpt, typeParameterListOpt, isEvent);

    if (checkpoint.saved) cs_lang_release(self, &checkpoint.point);
}

void cs_lang_accumulate_explicit_interface_name(CsParser *self, CsGreenNode **explicitInterfaceName,
                                                CsGreenNode **separator) {
    const CsTerminatorState saved = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsEndOfNameInExplicitInterface;
    if (!cs_name_accumulate(self, cs_lang_using_parser_ops(), cs_lang_qualified_name_ops(), cs_syntax_current_arena(),
                            ((uint32_t)CS_NAME_OPTIONS_InTypeList), explicitInterfaceName, separator))
        abort();

    self->_termState = saved;
}

bool cs_lang_is_operator_start(CsParser *self, CsGreenNode **explicitInterfaceOpt, bool advanceParser) {
    CsInterfaceCheckpoint checkpoint = {.parser = self};
    {
        bool return_value = cs_name_operator_start(self, cs_lang_using_parser_ops(), cs_lang_interface_name_ops(),
                                                   &checkpoint, explicitInterfaceOpt, advanceParser);
        if (checkpoint.saved) cs_lang_release(self, &checkpoint.point);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_alias_qualified_name(CsParser *self, CsNameOptions options) {
    CsGreenNode *name = cs_name_qualified(self, cs_lang_using_parser_ops(), cs_lang_qualified_name_ops(),
                                          cs_syntax_current_arena(), ((uint32_t)options), true);
    if (!name) abort();
    return name;
}

CsGreenNode *cs_lang_parse_qualified_name(CsParser *self, CsNameOptions options) {
    CsGreenNode *name = cs_name_qualified(self, cs_lang_using_parser_ops(), cs_lang_qualified_name_ops(),
                                          cs_syntax_current_arena(), ((uint32_t)options), false);
    if (!name) abort();
    return name;
}

CsGreenNode *cs_lang_parse_qualified_name_right(CsParser *self, CsNameOptions options, CsGreenNode *left,
                                                CsGreenNode *separator) {
    CsGreenNode *name = cs_name_qualified_right(self, cs_lang_using_parser_ops(), cs_lang_qualified_name_ops(),
                                                cs_syntax_current_arena(), ((uint32_t)options), left, separator);
    if (!name) abort();
    return name;
}

CsGreenNode *cs_lang_convert_to_missing_with_trailing_trivia(CsParser *self, CsGreenNode *token,
                                                             CsSyntaxKind expectedKind) {
    CsGreenNode *newToken = cs_missing_token(expectedKind);
    newToken = cs_base_add_trailing_skipped_syntax(self, newToken, token);
    return newToken;
}

bool cs_lang_is_possible_type(CsParser *self) {
    CsSyntaxKind tk = cs_base_current_token(self)->kind;
    return cs_lang_is_predefined_type(tk) || cs_lang_is_true_identifier(self);
}

CsScanTypeFlags cs_lang_scan_type(CsParser *self, bool forPattern) {
    CsGreenNode *ignored;
    return cs_lang_scan_type_last(self, &ignored, forPattern);
}

CsScanTypeFlags cs_lang_scan_type_last(CsParser *self, CsGreenNode **lastTokenOfType, bool forPattern) {
    return cs_lang_scan_type_mode(self, forPattern ? CS_PARSE_TYPE_MODE_DefinitePattern : CS_PARSE_TYPE_MODE_Normal,
                                  lastTokenOfType);
}

void cs_lang_scan_named_type_part(CsParser *self) {
    CsGreenNode *ignored;
    cs_lang_scan_named_type_part_last(self, &ignored);
}

static bool lang_speculative_type_ops_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_speculative_type_ops_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static CsTypeScan lang_speculative_type_ops_function_pointer(void *data, CsGreenNode **last) {
    return ((CsTypeScan)cs_lang_scan_function_pointer_type(((CsParser *)data), last));
}

const CsSpeculativeTypeOps *cs_lang_speculative_type_ops(void) {
    static const CsSpeculativeTypeOps ops = {
        lang_speculative_type_ops_true_identifier,
        lang_speculative_type_ops_progress,
        lang_speculative_type_ops_function_pointer,
    };
    return &ops;
}

CsScanTypeFlags cs_lang_scan_named_type_part_last(CsParser *self, CsGreenNode **lastTokenOfType) {
    return ((CsScanTypeFlags)cs_name_scan_named_part(self, cs_lang_using_parser_ops(), cs_lang_type_argument_scan_ops(),
                                                     cs_lang_speculative_type_ops(), lastTokenOfType));
}

CsScanTypeFlags cs_lang_scan_type_mode(CsParser *self, CsParseTypeMode mode, CsGreenNode **lastTokenOfType) {
    return ((CsScanTypeFlags)cs_name_scan_type(self, cs_lang_using_parser_ops(), cs_lang_type_argument_scan_ops(),
                                               cs_lang_speculative_type_ops(), ((CsTypeParseMode)mode),
                                               lastTokenOfType));
}

CsScanTypeFlags cs_lang_scan_tuple_type(CsParser *self, CsGreenNode **lastTokenOfType) {
    return ((CsScanTypeFlags)cs_name_scan_tuple(self, cs_lang_using_parser_ops(), cs_lang_type_argument_scan_ops(),
                                                cs_lang_speculative_type_ops(), lastTokenOfType));
}

typedef struct {
    CsParser *parser;
    CsSyntaxBuilder *ignoredModifiers;
} LangScanFunctionPointerTypeContext;

static bool lang_scan_function_pointer_type_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken;
}

static bool lang_scan_function_pointer_type_is_terminator(CsParser *q, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_lang_is_terminator(q);
}

static bool lang_scan_function_pointer_type_skip(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *trivia = NULL;
    return cs_lang_skip_bad_tokens_with_expected_kind(
               p, lang_scan_function_pointer_type_current_token, lang_scan_function_pointer_type_is_terminator,
               CS_SYNTAX_KIND_CommaToken, CS_SYNTAX_KIND_None, &trivia) == CS_POST_SKIP_ACTION_Abort;
}

static void lang_scan_function_pointer_type_parameter(void *data) {
    LangScanFunctionPointerTypeContext *c = ((LangScanFunctionPointerTypeContext *)data);
    if (c->ignoredModifiers == NULL) c->ignoredModifiers = cs_list_acquire(&c->parser->_pool);
    cs_lang_parse_parameter_modifiers(c->parser, c->ignoredModifiers, true, false);
    c->ignoredModifiers->count = 0;
    CsGreenNode *ignored;
    cs_lang_scan_type_last(c->parser, &ignored, false);
}

static uint32_t lang_scan_function_pointer_type_enter(void *data, CsPointerTerminator terminator) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState previous = p->_termState;
    switch (terminator) {
        case CS_POINTER_CONVENTION: p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerCallingConvention; break;
        case CS_POINTER_PARAMETERS: p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterList; break;
        case CS_POINTER_ERRORED_PARAMETERS:
            p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterListErrored;
            break;
    }
    return ((uint32_t)previous);
}

static void lang_scan_function_pointer_type_restore(void *data, uint32_t state) {
    ((CsParser *)data)->_termState = ((CsTerminatorState)state);
}

static CsGreenNode *lang_scan_function_pointer_type_eat_as(void *data, CsSyntaxKind kind) {
    return cs_base_eat_token_as_kind(((CsParser *)data), kind);
}

CsScanTypeFlags cs_lang_scan_function_pointer_type(CsParser *self, CsGreenNode **lastTokenOfType) {
    const CsTerminatorState saved = self->_termState;
    LangScanFunctionPointerTypeContext context = {self, NULL};
    static const CsPointerScanOps ops = {
        lang_scan_function_pointer_type_skip,   lang_scan_function_pointer_type_parameter,
        lang_scan_function_pointer_type_enter,  lang_scan_function_pointer_type_restore,
        lang_scan_function_pointer_type_eat_as,
    };
    {
        CsScanTypeFlags return_value =
            ((CsScanTypeFlags)cs_name_scan_pointer(self, cs_lang_using_parser_ops(), &ops, &context, lastTokenOfType));
        self->_termState = saved;
        if ((context.ignoredModifiers != NULL)) cs_syntax_pool_release(&self->_pool, context.ignoredModifiers);
        return return_value;
    }
}

bool cs_lang_is_predefined_type(CsSyntaxKind keyword) {
    return cs_fact_is_predefined_type(keyword);
}

CsGreenNode *cs_lang_parse_type_name(CsParser *self) {
    return cs_lang_parse_type(self, CS_PARSE_TYPE_MODE_Normal);
}

CsGreenNode *cs_lang_parse_type_or_void(CsParser *self) {
    if (cs_base_current_token(self)->kind == CS_SYNTAX_KIND_VoidKeyword &&
        cs_base_peek_token(self, 1)->kind != CS_SYNTAX_KIND_AsteriskToken) {
        // Must be 'void' type, so create such a type node and return it.
        return cs_factory_make_PredefinedType(cs_base_eat_token(self));
    }
    return cs_lang_parse_type(self, CS_PARSE_TYPE_MODE_Normal);
}

static bool lang_parse_type_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static CsGreenNode *lang_parse_type_qualified(void *data, uint32_t options) {
    return cs_lang_parse_qualified_name(((CsParser *)data), ((CsNameOptions)options));
}

static CsGreenNode *lang_parse_type_tuple(void *data) {
    return cs_lang_parse_tuple_type(((CsParser *)data));
}

static CsGreenNode *lang_parse_type_function_pointer(void *data) {
    return cs_lang_parse_function_pointer_type_syntax(((CsParser *)data));
}

static CsGreenNode *lang_parse_type_missing(void *data, uint16_t code) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_name(p), ((CsErrorCode)code));
}

static CsGreenNode *lang_parse_type_error(void *data, CsGreenNode *node, uint16_t code) {
    return cs_base_add_error(((CsParser *)data), node, ((CsErrorCode)code));
}

static bool lang_parse_type_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static CsGreenNode *lang_parse_type_nullable(void *data, CsGreenNode *type, CsTypeParseMode context) {
    return cs_lang_try_eat_nullable_qualifier_if_applicable(((CsParser *)data), type, ((CsParseTypeMode)context));
}

static bool lang_parse_type_pointer_array(void *data) {
    return cs_lang_pointer_type_mods_followed_by_rank_and_dimension_specifier(((CsParser *)data));
}

static CsGreenNode *lang_parse_type_parse_array_rank_specifier(void *parser) {
    bool ignored;
    return cs_lang_parse_array_rank_specifier(((CsParser *)parser), &ignored);
}

static CsGreenNode *lang_parse_type_array(void *data, CsGreenNode *type) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *ranks = cs_list_acquire(&p->_pool);
    CsGreenNode *array = cs_name_array(data, cs_lang_using_parser_ops(), cs_syntax_current_arena(), ranks, type,
                                       lang_parse_type_parse_array_rank_specifier);
    if (!array) abort();
    {
        CsGreenNode *return_value = array;
        cs_syntax_pool_release(&p->_pool, ranks);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_type(CsParser *self, CsParseTypeMode mode) {
    _Static_assert(((int)CS_PARSE_TYPE_MODE_Normal) == CS_TYPE_NORMAL, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_Parameter) == CS_TYPE_PARAMETER, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_AfterIs) == CS_TYPE_AFTER_IS, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_DefinitePattern) == CS_TYPE_PATTERN, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_AfterOut) == CS_TYPE_AFTER_OUT, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_AfterRef) == CS_TYPE_AFTER_REF, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_AfterTupleComma) == CS_TYPE_AFTER_TUPLE_COMMA, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_AsExpression) == CS_TYPE_AS_EXPRESSION, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_NewExpression) == CS_TYPE_NEW_EXPRESSION, "parser constants");
    _Static_assert(((int)CS_PARSE_TYPE_MODE_FirstElementOfPossibleTupleLiteral) == CS_TYPE_FIRST_TUPLE_ELEMENT,
                   "parser constants");
    static const CsTypeParserOps ops = {
        lang_parse_type_true_identifier, lang_parse_type_qualified,
        lang_parse_type_tuple,           lang_parse_type_function_pointer,
        lang_parse_type_missing,         lang_parse_type_error,
        lang_parse_type_progress,        lang_parse_type_nullable,
        lang_parse_type_pointer_array,   lang_parse_type_array,
    };
    return cs_name_type(self, cs_lang_using_parser_ops(), &ops, ((CsTypeParseMode)mode));
}

static bool lang_try_eat_nullable_qualifier_if_applicable_array_without_colon(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint reset = cs_checkpoint(p, true);
    cs_lang_parse_possible_ref_expression(p);
    {
        bool return_value = cs_base_current_token(p)->kind != CS_SYNTAX_KIND_ColonToken;
        cs_checkpoint_free(&reset);
        return return_value;
    }
}

static bool lang_try_eat_nullable_qualifier_if_applicable_true_identifier(void *data, CsGreenNode *token) {
    return cs_lang_is_true_identifier_token(((CsParser *)data), token);
}

static bool lang_try_eat_nullable_qualifier_if_applicable_expression_start(void *data) {
    return cs_lang_can_start_expression(((CsParser *)data));
}

static void lang_try_eat_nullable_qualifier_if_applicable_rewind(void *data) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)data));
}

CsGreenNode *cs_lang_try_eat_nullable_qualifier_if_applicable(CsParser *self, CsGreenNode *typeParsedSoFar,
                                                              CsParseTypeMode mode) {
    if (typeParsedSoFar->kind == CS_SYNTAX_KIND_NullableType || typeParsedSoFar->kind == CS_SYNTAX_KIND_PointerType)
        return NULL;
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, false);
    static const CsNullableTypeOps ops = {
        lang_try_eat_nullable_qualifier_if_applicable_array_without_colon,
        lang_try_eat_nullable_qualifier_if_applicable_true_identifier,
        lang_try_eat_nullable_qualifier_if_applicable_expression_start,
        lang_try_eat_nullable_qualifier_if_applicable_rewind,
    };
    {
        CsGreenNode *return_value = cs_name_nullable_suffix(self, cs_lang_using_parser_ops(), &ops, &checkpoint,
                                                            typeParsedSoFar, ((CsTypeParseMode)mode));
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_pointer_type_mods_followed_by_rank_and_dimension_specifier(CsParser *self) {
    return cs_name_pointer_array(self, cs_lang_using_parser_ops());
}

static bool lang_composite_type_ops_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static bool lang_composite_type_ops_possible_expression(void *data) {
    return cs_lang_is_possible_expression(((CsParser *)data));
}

static bool lang_composite_type_ops_skip_rank(void *data, CsGreenNode **open, CsSyntaxBuilder *sizes) {
    return cs_lang_skip_bad_array_rank_specifier_tokens(((CsParser *)data), open, sizes, CS_SYNTAX_KIND_CommaToken) ==
           CS_POST_SKIP_ACTION_Abort;
}

static CsGreenNode *lang_composite_type_ops_missing_size(void *data, CsGreenNode *omitted) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error_span(p, cs_lang_create_missing_identifier_name(p), 0, cs_node_width(omitted),
                                  CS_ERROR_ERR_ValueExpected, (CsErrorArgs){0});
}

static bool lang_composite_type_ops_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static CsGreenNode *lang_composite_type_ops_tuple_error(void *data, CsGreenNode *missing) {
    return cs_base_add_error(((CsParser *)data), missing, CS_ERROR_ERR_TupleTooFewElements);
}

const CsCompositeTypeOps *cs_lang_composite_type_ops(void) {
    static const CsCompositeTypeOps ops = {
        lang_composite_type_ops_progress,        lang_composite_type_ops_possible_expression,
        lang_composite_type_ops_skip_rank,       lang_composite_type_ops_missing_size,
        lang_composite_type_ops_true_identifier, lang_composite_type_ops_tuple_error,
    };
    return &ops;
}

CsGreenNode *cs_lang_parse_array_rank_specifier(CsParser *self, bool *sawNonOmittedSize) {
    CsSyntaxBuilder *sizes = cs_list_acquire(&self->_pool);
    CsGreenNode *node = cs_name_array_rank(self, cs_lang_using_parser_ops(), cs_lang_composite_type_ops(),
                                           cs_syntax_current_arena(), sizes, sawNonOmittedSize);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, sizes);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_tuple_type(CsParser *self) {
    CsSyntaxBuilder *elements = cs_list_acquire(&self->_pool);
    CsGreenNode *node = cs_name_tuple(self, cs_lang_using_parser_ops(), cs_lang_composite_type_ops(),
                                      cs_syntax_current_arena(), elements);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        cs_syntax_pool_release(&self->_pool, elements);
        return return_value;
    }
}

static bool lang_skip_bad_array_rank_specifier_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_expression(p);
}

static bool lang_skip_bad_array_rank_specifier_tokens_current_token_2(CsParser *p, CsSyntaxKind unused1) {
    (void)unused1;
    return cs_base_current_token(p)->kind == CS_SYNTAX_KIND_CloseBracketToken;
}

CsPostSkipAction cs_lang_skip_bad_array_rank_specifier_tokens(CsParser *self, CsGreenNode **openBracket,
                                                              CsSyntaxBuilder *list, CsSyntaxKind expected) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, openBracket, list, lang_skip_bad_array_rank_specifier_tokens_current_token,
        lang_skip_bad_array_rank_specifier_tokens_current_token_2, expected, CS_SYNTAX_KIND_None);
}

static CsGreenNode *lang_parse_function_pointer_type_syntax_eat_as(void *data, CsSyntaxKind kind) {
    return cs_base_eat_token_as_kind(((CsParser *)data), kind);
}

static CsGreenNode *lang_parse_function_pointer_type_syntax_missing_open(void *data) {
    return cs_base_create_missing_token(((CsParser *)data), CS_SYNTAX_KIND_LessThanToken, CS_SYNTAX_KIND_None);
}

static CsGreenNode *lang_parse_function_pointer_type_syntax_modifier_list(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&p->_pool);
    cs_lang_parse_parameter_modifiers(p, modifiers, true, false);
    {
        CsGreenNode *return_value = cs_list_build(modifiers);
        cs_syntax_pool_release(&p->_pool, modifiers);
        return return_value;
    }
}

static CsGreenNode *lang_parse_function_pointer_type_syntax_type_or_void(void *data) {
    return cs_lang_parse_type_or_void(((CsParser *)data));
}

static bool lang_parse_function_pointer_type_syntax_current_token(CsParser *q) {
    return cs_base_current_token(q)->kind != CS_SYNTAX_KIND_CommaToken;
}

static bool lang_parse_function_pointer_type_syntax(CsParser *unused0, CsSyntaxKind unused1) {
    (void)unused1;
    (void)unused0;
    return false;
}

static bool lang_parse_function_pointer_type_syntax_skip(void *data, CsSyntaxBuilder *list) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *opener = NULL;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
               p, &opener, list, lang_parse_function_pointer_type_syntax_current_token,
               lang_parse_function_pointer_type_syntax, CS_SYNTAX_KIND_CommaToken,
               CS_SYNTAX_KIND_None) == CS_POST_SKIP_ACTION_Abort;
}

static uint32_t lang_parse_function_pointer_type_syntax_enter(void *data, CsPointerTerminator terminator) {
    CsParser *p = ((CsParser *)data);
    const CsTerminatorState previous = p->_termState;
    switch (terminator) {
        case CS_POINTER_CONVENTION: p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerCallingConvention; break;
        case CS_POINTER_PARAMETERS: p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterList; break;
        case CS_POINTER_ERRORED_PARAMETERS:
            p->_termState |= CS_TERMINATOR_STATE_IsEndOfFunctionPointerParameterListErrored;
            break;
    }
    return ((uint32_t)previous);
}

static void lang_parse_function_pointer_type_syntax_restore(void *data, uint32_t state) {
    ((CsParser *)data)->_termState = ((CsTerminatorState)state);
}

static CsGreenNode *lang_parse_function_pointer_type_syntax_managed_error(void *data, CsGreenNode *list) {
    return cs_base_add_error(((CsParser *)data), list, CS_ERROR_ERR_CannotSpecifyManagedWithUnmanagedSpecifiers);
}

CsGreenNode *cs_lang_parse_function_pointer_type_syntax(CsParser *self) {
    const CsTerminatorState saved = self->_termState;
    CsSyntaxBuilder *items = cs_list_acquire(&self->_pool);
    static const CsFunctionPointerOps ops = {
        lang_parse_function_pointer_type_syntax_eat_as,        lang_parse_function_pointer_type_syntax_missing_open,
        lang_parse_function_pointer_type_syntax_modifier_list, lang_parse_function_pointer_type_syntax_type_or_void,
        lang_parse_function_pointer_type_syntax_skip,          lang_parse_function_pointer_type_syntax_enter,
        lang_parse_function_pointer_type_syntax_restore,       lang_parse_function_pointer_type_syntax_managed_error,
    };
    CsGreenNode *node =
        cs_name_function_pointer(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), items);
    if (!node) abort();
    {
        CsGreenNode *return_value = node;
        self->_termState = saved;
        cs_syntax_pool_release(&self->_pool, items);
        return return_value;
    }
}

bool cs_lang_is_function_pointer_start(CsParser *self) {
    return cs_name_function_pointer_start(self, cs_lang_using_parser_ops());
}

bool cs_lang_is_possible_function_pointer_parameter_list_start(CsGreenNode *token) {
    return token->kind == CS_SYNTAX_KIND_LessThanToken || token->kind == CS_SYNTAX_KIND_OpenParenToken;
}
