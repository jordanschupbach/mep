// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

static CsTypeScan lang_scan_cast(void *data, bool pattern) {
    return ((CsTypeScan)cs_lang_scan_type(((CsParser *)data), pattern));
}

static bool lang_scan_cast_is_possible_subpattern_element(void *data) {
    return cs_lang_is_possible_subpattern_element(((CsParser *)data));
}

bool cs_lang_scan_cast(CsParser *self, bool forPattern, bool inSwitchArmPattern) {
    return cs_expression_scan_cast(self, cs_lang_using_parser_ops(), forPattern, inSwitchArmPattern, lang_scan_cast,
                                   lang_scan_cast_is_possible_subpattern_element);
}

static CsGreenNode *lang_is_possible_lambda_expression_attributes(void *data) {
    return cs_lang_parse_attribute_declarations(((CsParser *)data), true);
}

static void lang_is_possible_lambda_expression_return_type(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, false);
    if (cs_lang_scan_type(p, false) == CS_SCAN_TYPE_FLAGS_NotType ||
        cs_base_current_token(p)->kind != CS_SYNTAX_KIND_OpenParenToken)
        cs_checkpoint_reset(&checkpoint);
    cs_checkpoint_free(&checkpoint);
}

static bool lang_is_possible_lambda_expression_parameters(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_scan_parenthesized_lambda(((CsParser *)data), ((CsPrecedence)precedence));
}

bool cs_lang_is_possible_lambda_expression(CsParser *self, CsPrecedence precedence) {
    if (precedence > CS_PRECEDENCE_Lambda) return false;
    if (cs_base_peek_token(self, 1)->kind == CS_SYNTAX_KIND_EqualsGreaterThanToken) return true;
    static const CsLambdaLookaheadOps ops = {
        lang_is_possible_lambda_expression_attributes,
        lang_is_possible_lambda_expression_return_type,
        lang_is_possible_lambda_expression_parameters,
        ((unsigned)CS_FIELD_CloseBracketToken),
    };
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_expression_lambda_lookahead(self, cs_lang_using_parser_ops(), &ops,
                                                           ((CsExpressionPrecedence)precedence));
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static bool lang_parse_new_expression_is_possible_expression(CsParser *self) {
    return cs_lang_is_possible_expression(self);
}

static CsGreenNode *lang_parse_new_expression_parse_anonymous_type_member_initializer(CsParser *self) {
    return cs_lang_parse_anonymous_type_member_initializer(self);
}

static CsGreenNode *lang_parse_new_expression_anonymous_members(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_parse_comma_separated_syntax_list(p, open, CS_SYNTAX_KIND_CloseBraceToken,
                                                     lang_parse_new_expression_is_possible_expression,
                                                     lang_parse_new_expression_parse_anonymous_type_member_initializer,
                                                     cs_lang_skip_bad_initializer_list_tokens, true, false, false);
}

static bool lang_parse_new_expression_implicit_object(void *data) {
    return cs_lang_is_implicit_object_creation(((CsParser *)data));
}

static CsGreenNode *lang_parse_new_expression_type(void *data) {
    return cs_lang_parse_type(((CsParser *)data), CS_PARSE_TYPE_MODE_NewExpression);
}

static CsGreenNode *lang_parse_new_expression_initializer(void *data, bool array) {
    CsParser *p = ((CsParser *)data);
    return array ? cs_lang_parse_array_initializer(p) : cs_lang_parse_object_or_collection_initializer(p);
}

static CsGreenNode *lang_parse_new_expression_arguments(void *data) {
    return cs_lang_parse_parenthesized_argument_list(((CsParser *)data));
}

static CsGreenNode *lang_parse_new_expression_missing_arguments(void *data, bool report) {
    return cs_base_eat_token_error(((CsParser *)data), CS_SYNTAX_KIND_OpenParenToken, CS_ERROR_ERR_BadNewExpr, report);
}

static bool lang_parse_new_expression_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static CsGreenNode *lang_parse_new_expression_invalid_size(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_possible_expression(p)
               ? cs_base_add_error(p, cs_lang_parse_expression_core(p), CS_ERROR_ERR_InvalidArray)
               : NULL;
}

CsGreenNode *cs_lang_parse_new_expression(CsParser *self) {
    static const CsCreationExpressionOps ops = {
        lang_parse_new_expression_anonymous_members,
        lang_parse_new_expression_implicit_object,
        lang_parse_new_expression_type,
        lang_parse_new_expression_initializer,
        lang_parse_new_expression_arguments,
        lang_parse_new_expression_missing_arguments,
        lang_parse_new_expression_progress,
        lang_parse_new_expression_invalid_size,
    };
    CsSyntaxBuilder *commas = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_expression_new(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), commas);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, commas);
        return return_value;
    }
}

static bool lang_parse_collection_expression_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_collection_element(p);
}

static bool lang_parse_collection_expression_current_token_2(CsParser *p, CsSyntaxKind closer) {
    return cs_base_current_token(p)->kind == closer;
}

static CsPostSkipAction lang_parse_collection_expression_skip_bad_separated_list_tokens_with_expected_kind_2(
    CsParser *self, CsGreenNode **openBracket, CsSyntaxBuilder *list, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, openBracket, list, lang_parse_collection_expression_current_token,
        lang_parse_collection_expression_current_token_2, expected, close);
}

static bool lang_parse_collection_expression_is_possible_collection_element(CsParser *self) {
    return cs_lang_is_possible_collection_element(self);
}

static CsGreenNode *lang_parse_collection_expression_parse_collection_element(CsParser *self) {
    return cs_lang_parse_collection_element(self);
}

static CsGreenNode *
lang_parse_collection_expression_skip_bad_separated_list_tokens_with_expected_kind(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    static const CsSkipBadTokensFn skip =
        lang_parse_collection_expression_skip_bad_separated_list_tokens_with_expected_kind_2;
    return cs_lang_parse_comma_separated_syntax_list(
        p, open, CS_SYNTAX_KIND_CloseBracketToken, lang_parse_collection_expression_is_possible_collection_element,
        lang_parse_collection_expression_parse_collection_element, skip, true, false, false);
}

CsGreenNode *cs_lang_parse_collection_expression(CsParser *self) {
    return cs_expression_collection(self, cs_lang_using_parser_ops(),
                                    lang_parse_collection_expression_skip_bad_separated_list_tokens_with_expected_kind);
}

bool cs_lang_is_possible_collection_element(CsParser *self) {
    return cs_lang_is_possible_expression(self);
}

static CsGreenNode *lang_parse_collection_element_parse_parenthesized_argument_list(void *data) {
    return cs_lang_parse_parenthesized_argument_list(((CsParser *)data));
}

static CsGreenNode *lang_parse_collection_element_eat_dot_dot_token(void *data) {
    return cs_lang_eat_dot_dot_token(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_collection_element(CsParser *self) {
    return cs_expression_collection_element(self, cs_lang_using_parser_ops(),
                                            lang_parse_collection_element_parse_parenthesized_argument_list,
                                            lang_parse_collection_element_eat_dot_dot_token);
}

static CsGreenNode *lang_parse_anonymous_type_member_initializer_parse_name_equals(void *data) {
    return cs_lang_parse_name_equals(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_anonymous_type_member_initializer(CsParser *self) {
    return cs_expression_anonymous_member(self, cs_lang_using_parser_ops(),
                                          lang_parse_anonymous_type_member_initializer_parse_name_equals);
}

bool cs_lang_is_initializer_member(CsParser *self) {
    return cs_lang_is_complex_element_initializer(self) || cs_lang_is_named_assignment(self) ||
           cs_lang_is_dictionary_initializer(self) || cs_lang_is_possible_expression(self);
}

bool cs_lang_is_complex_element_initializer(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBraceToken;
}

bool cs_lang_is_named_assignment(CsParser *self) {
    return cs_lang_is_true_identifier(self) && cs_base_peek_token(self, 1)->kind == CS_SYNTAX_KIND_EqualsToken;
}

bool cs_lang_is_named_member_initializer(CsParser *self) {
    return cs_lang_is_true_identifier(self) && (cs_base_peek_token(self, 1)->kind == CS_SYNTAX_KIND_EqualsToken ||
                                                cs_base_peek_token(self, 1)->kind == CS_SYNTAX_KIND_ColonToken);
}

bool cs_lang_is_dictionary_initializer(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_OpenBracketToken;
}

static bool lang_is_implicit_object_creation_scan_tuple_type(void *data) {
    CsGreenNode *last = NULL;
    return cs_lang_scan_tuple_type(((CsParser *)data), &last) != CS_SCAN_TYPE_FLAGS_NotType;
}

bool cs_lang_is_implicit_object_creation(CsParser *self) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_OpenParenToken) return false;
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_expression_implicit_object(self, cs_lang_using_parser_ops(),
                                                          lang_is_implicit_object_creation_scan_tuple_type);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_with_expression(CsParser *self, CsGreenNode *receiverExpression, CsGreenNode *withKeyword) {
    return cs_expression_with(receiverExpression, withKeyword, cs_lang_parse_initializer(self, CS_INITIALIZER_WITH));
}

CsGreenNode *cs_lang_parse_object_or_collection_initializer(CsParser *self) {
    return cs_lang_parse_initializer(self, CS_INITIALIZER_OBJECT_OR_COLLECTION);
}

static bool lang_parse_initializer_current_token(CsParser *parser) {
    return cs_base_current_token(parser)->kind != CS_SYNTAX_KIND_CommaToken &&
           !cs_lang_is_possible_variable_initializer(parser);
}

static bool lang_parse_initializer_current_token_2(CsParser *parser, CsSyntaxKind closer) {
    return cs_base_current_token(parser)->kind == closer;
}

static CsPostSkipAction lang_parse_initializer_skip_bad_separated_list_tokens_with_expected_kind_2(
    CsParser *self, CsGreenNode **start, CsSyntaxBuilder *list, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, start, list, lang_parse_initializer_current_token, lang_parse_initializer_current_token_2, expected,
        close);
}

static bool lang_parse_initializer_is_possible_variable_initializer(CsParser *self) {
    return cs_lang_is_possible_variable_initializer(self);
}

static CsGreenNode *lang_parse_initializer_parse_variable_initializer(CsParser *self) {
    return cs_lang_parse_variable_initializer(self);
}

static bool lang_parse_initializer_is_initializer_member(CsParser *self) {
    return cs_lang_is_initializer_member(self);
}

static bool lang_parse_initializer_is_possible_expression(CsParser *self) {
    return cs_lang_is_possible_expression(self);
}

static CsGreenNode *lang_parse_initializer_parse_object_or_collection_initializer_member(CsParser *self) {
    return cs_lang_parse_object_or_collection_initializer_member(self);
}

static CsGreenNode *lang_parse_initializer_parse_expression_core(CsParser *self) {
    return cs_lang_parse_expression_core(self);
}

static CsGreenNode *lang_parse_initializer_skip_bad_separated_list_tokens_with_expected_kind(void *data,
                                                                                             CsGreenNode **open,
                                                                                             CsInitializerMode mode) {
    CsParser *p = ((CsParser *)data);
    const bool object = mode == CS_INITIALIZER_OBJECT_OR_COLLECTION;
    if (mode == CS_INITIALIZER_ARRAY) {
        static const CsSkipBadTokensFn skip =
            lang_parse_initializer_skip_bad_separated_list_tokens_with_expected_kind_2;
        return cs_lang_parse_comma_separated_syntax_list(
            p, open, CS_SYNTAX_KIND_CloseBraceToken, lang_parse_initializer_is_possible_variable_initializer,
            lang_parse_initializer_parse_variable_initializer, skip, true, false, false);
    }
    return cs_lang_parse_comma_separated_syntax_list(
        p, open, CS_SYNTAX_KIND_CloseBraceToken,
        object ? lang_parse_initializer_is_initializer_member : lang_parse_initializer_is_possible_expression,
        object ? lang_parse_initializer_parse_object_or_collection_initializer_member
               : lang_parse_initializer_parse_expression_core,
        cs_lang_skip_bad_initializer_list_tokens, mode != CS_INITIALIZER_COMPLEX, false, object);
}

CsGreenNode *cs_lang_parse_initializer(CsParser *self, CsInitializerMode mode) {
    return cs_expression_initializer(self, cs_lang_using_parser_ops(), mode,
                                     lang_parse_initializer_skip_bad_separated_list_tokens_with_expected_kind,
                                     ((unsigned)CS_FIELD_Left));
}

static CsGreenNode *lang_parse_object_or_collection_initializer_member_initializer(void *data, CsInitializerMode mode) {
    return cs_lang_parse_initializer(((CsParser *)data), mode);
}

static CsGreenNode *lang_parse_object_or_collection_initializer_member_bracket_arguments(void *data) {
    return cs_lang_parse_bracketed_argument_list(((CsParser *)data));
}

static bool lang_parse_object_or_collection_initializer_member_named(void *data) {
    return cs_lang_is_named_member_initializer(((CsParser *)data));
}

static CsGreenNode *lang_parse_object_or_collection_initializer_member_colon_as_equals(void *data) {
    return cs_base_eat_token_as_kind(((CsParser *)data), CS_SYNTAX_KIND_EqualsToken);
}

static CsGreenNode *lang_parse_object_or_collection_initializer_member_ref_expression(void *data) {
    return cs_lang_parse_possible_ref_expression(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_object_or_collection_initializer_member(CsParser *self) {
    static const CsInitializerMemberOps ops = {
        lang_parse_object_or_collection_initializer_member_initializer,
        lang_parse_object_or_collection_initializer_member_bracket_arguments,
        lang_parse_object_or_collection_initializer_member_named,
        lang_parse_object_or_collection_initializer_member_colon_as_equals,
        lang_parse_object_or_collection_initializer_member_ref_expression,
    };
    return cs_expression_initializer_member(self, cs_lang_using_parser_ops(), &ops);
}

static bool lang_skip_bad_initializer_list_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_expression(p);
}

static bool lang_skip_bad_initializer_list_tokens_current_token_2(CsParser *p, CsSyntaxKind closeKind_) {
    return cs_base_current_token(p)->kind == closeKind_;
}

CsPostSkipAction cs_lang_skip_bad_initializer_list_tokens(CsParser *self, CsGreenNode **startToken,
                                                          CsSyntaxBuilder *list, CsSyntaxKind expectedKind,
                                                          CsSyntaxKind closeKind) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, startToken, list, lang_skip_bad_initializer_list_tokens_current_token,
        lang_skip_bad_initializer_list_tokens_current_token_2, expectedKind, closeKind);
}

CsGreenNode *cs_lang_parse_array_initializer(CsParser *self) {
    return cs_lang_parse_initializer(self, CS_INITIALIZER_ARRAY);
}

static CsGreenNode *lang_parse_stack_alloc_expression_type(void *data) {
    return cs_lang_parse_type(((CsParser *)data), CS_PARSE_TYPE_MODE_Normal);
}

static CsGreenNode *lang_parse_stack_alloc_expression_initializer(void *data) {
    return cs_lang_parse_array_initializer(((CsParser *)data));
}

static bool lang_parse_stack_alloc_expression_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static CsGreenNode *lang_parse_stack_alloc_expression_invalid_size(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_possible_expression(p)
               ? cs_base_add_error(p, cs_lang_parse_expression_core(p), CS_ERROR_ERR_InvalidStackAllocArray)
               : NULL;
}

static CsGreenNode *lang_parse_stack_alloc_expression_invalid_comma(void *data, CsGreenNode *comma) {
    return cs_base_add_error(((CsParser *)data), comma, CS_ERROR_ERR_InvalidStackAllocArray);
}

CsGreenNode *cs_lang_parse_stack_alloc_expression(CsParser *self) {
    static const CsStackAllocOps ops = {
        lang_parse_stack_alloc_expression_type,          lang_parse_stack_alloc_expression_initializer,
        lang_parse_stack_alloc_expression_progress,      lang_parse_stack_alloc_expression_invalid_size,
        lang_parse_stack_alloc_expression_invalid_comma,
    };
    return cs_expression_stackalloc(self, cs_lang_using_parser_ops(), &ops);
}

static CsGreenNode *lang_parse_anonymous_method_expression_parse_parenthesized_parameter_list(void *data) {
    return cs_lang_parse_parenthesized_parameter_list(((CsParser *)data), false);
}

static CsGreenNode *lang_parse_anonymous_method_expression_parse_block(void *data) {
    return cs_lang_parse_block(((CsParser *)data), NULL);
}

CsGreenNode *cs_lang_parse_anonymous_method_expression(CsParser *self) {
    CsGreenNode *modifiers = cs_lang_parse_anonymous_function_modifiers(self);
    CsParserSyntaxContextResetter _ = cs_context_save(
        self, cs_lang_is_in_async(self) || cs_green_list_any(modifiers, CS_SYNTAX_KIND_AsyncKeyword), -1, -1, false);
    {
        CsGreenNode *return_value =
            cs_expression_anonymous_body(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(), modifiers,
                                         lang_parse_anonymous_method_expression_parse_parenthesized_parameter_list,
                                         lang_parse_anonymous_method_expression_parse_block);
        cs_context_restore(&_);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_anonymous_function_modifiers(CsParser *self) {
    CsSyntaxBuilder *modifiers = cs_list_acquire(&self->_pool);
    if (!cs_expression_anonymous_modifiers(self, cs_lang_using_parser_ops(), modifiers)) abort();
    {
        CsGreenNode *return_value = cs_list_build(modifiers);
        cs_syntax_pool_release(&self->_pool, modifiers);
        return return_value;
    }
}

bool cs_lang_is_anonymous_function_async_modifier(CsParser *self) {
    return cs_expression_anonymous_async_modifier(cs_base_peek_token(self, 1)->kind);
}

CsGreenNode *cs_lang_try_parse_lambda_expression(CsParser *self) {
    CsDisposableResetPoint resetPoint = cs_checkpoint(self, false);
    CsGreenNode *result = cs_lang_parse_lambda_expression(self);
    if (cs_expression_retry_nullable_lambda(result, cs_base_current_token(self)->kind,
                                            ((unsigned)CS_FIELD_ReturnType))) {
        cs_checkpoint_reset(&resetPoint);
        {
            CsGreenNode *return_value = NULL;
            cs_checkpoint_free(&resetPoint);
            return return_value;
        }
    }
    {
        CsGreenNode *return_value = result;
        cs_checkpoint_free(&resetPoint);
        return return_value;
    }
}

static CsGreenNode *lang_parse_lambda_expression_return_type(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, false);
    CsGreenNode *type = cs_lang_parse_return_type(p);
    if (cs_base_current_token(p)->kind == CS_SYNTAX_KIND_OpenParenToken) {
        CsGreenNode *return_value = type;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
    cs_checkpoint_reset(&checkpoint);
    {
        CsGreenNode *return_value = NULL;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static CsGreenNode *lang_parse_lambda_expression_parameters(void *data) {
    return cs_lang_parse_lambda_parameter_list(((CsParser *)data));
}

static CsGreenNode *lang_parse_lambda_expression_converted_name(void *data) {
    return cs_base_eat_token_as_kind(((CsParser *)data), CS_SYNTAX_KIND_IdentifierToken);
}

static CsGreenNode *lang_parse_lambda_expression_block(void *data) {
    return cs_lang_parse_block(((CsParser *)data), NULL);
}

static CsGreenNode *lang_parse_lambda_expression_ref_expression(void *data) {
    return cs_lang_parse_possible_ref_expression(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_lambda_expression(CsParser *self) {
    CsGreenNode *attributes = cs_lang_parse_attribute_declarations(self, true);
    CsGreenNode *modifiers = cs_lang_parse_anonymous_function_modifiers(self);
    CsParserSyntaxContextResetter _ = cs_context_save(
        self, cs_lang_is_in_async(self) || cs_green_list_any(modifiers, CS_SYNTAX_KIND_AsyncKeyword), -1, -1, false);
    static const CsLambdaExpressionOps ops = {
        lang_parse_lambda_expression_return_type,    lang_parse_lambda_expression_parameters,
        lang_parse_lambda_expression_converted_name, lang_parse_lambda_expression_block,
        lang_parse_lambda_expression_ref_expression,
    };
    {
        CsGreenNode *return_value = cs_expression_lambda(self, cs_lang_using_parser_ops(), &ops, attributes, modifiers);
        cs_context_restore(&_);
        return return_value;
    }
}

static bool lang_parse_lambda_parameter_list_current_token(CsParser *parser) {
    return cs_base_current_token(parser)->kind != CS_SYNTAX_KIND_CommaToken &&
           !cs_lang_is_possible_lambda_parameter(parser);
}

static bool lang_parse_lambda_parameter_list_current_token_2(CsParser *parser, CsSyntaxKind closer) {
    return cs_base_current_token(parser)->kind == closer;
}

static CsPostSkipAction lang_parse_lambda_parameter_list_skip_bad_separated_list_tokens_with_expected_kind_2(
    CsParser *self, CsGreenNode **start, CsSyntaxBuilder *list, CsSyntaxKind expected, CsSyntaxKind close) {
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, start, list, lang_parse_lambda_parameter_list_current_token,
        lang_parse_lambda_parameter_list_current_token_2, expected, close);
}

static bool lang_parse_lambda_parameter_list_is_possible_lambda_parameter(CsParser *self) {
    return cs_lang_is_possible_lambda_parameter(self);
}

static CsGreenNode *lang_parse_lambda_parameter_list_parse_lambda_parameter(CsParser *self) {
    return cs_lang_parse_lambda_parameter(self);
}

static CsGreenNode *
lang_parse_lambda_parameter_list_skip_bad_separated_list_tokens_with_expected_kind(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    CsTerminatorState saved_terminator = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfParameterList;
    static const CsSkipBadTokensFn skip =
        lang_parse_lambda_parameter_list_skip_bad_separated_list_tokens_with_expected_kind_2;
    {
        CsGreenNode *return_value = cs_lang_parse_comma_separated_syntax_list(
            p, open, CS_SYNTAX_KIND_CloseParenToken, lang_parse_lambda_parameter_list_is_possible_lambda_parameter,
            lang_parse_lambda_parameter_list_parse_lambda_parameter, skip, false, false, false);
        p->_termState = saved_terminator;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_lambda_parameter_list(CsParser *self) {
    return cs_expression_lambda_parameters(
        self, cs_lang_using_parser_ops(),
        lang_parse_lambda_parameter_list_skip_bad_separated_list_tokens_with_expected_kind);
}

static bool lang_lambda_parameter_lookahead_identifier(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_true_identifier_token(p, cs_base_current_token(p));
}

static bool lang_lambda_parameter_lookahead_function_pointer(void *data) {
    return cs_lang_is_function_pointer_start(((CsParser *)data));
}

const CsLambdaParameterLookahead *cs_lang_lambda_parameter_lookahead(void) {
    static const CsLambdaParameterLookahead ops = {
        lang_lambda_parameter_lookahead_identifier,
        lang_lambda_parameter_lookahead_function_pointer,
    };
    return &ops;
}

bool cs_lang_is_possible_lambda_parameter(CsParser *self) {
    return cs_expression_lambda_parameter_start(self, cs_lang_using_parser_ops(), cs_lang_lambda_parameter_lookahead());
}

static CsGreenNode *lang_parse_lambda_parameter_allocate(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&p->_pool);
    cs_lang_parse_parameter_modifiers(p, modifiers, false, true);
    {
        CsGreenNode *return_value = cs_list_build(modifiers);
        cs_syntax_pool_release(&p->_pool, modifiers);
        return return_value;
    }
}

static CsGreenNode *lang_parse_lambda_parameter_should_parse_lambda_parameter_type(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_should_parse_lambda_parameter_type(p) ? cs_lang_parse_type(p, CS_PARSE_TYPE_MODE_Parameter) : NULL;
}

CsGreenNode *cs_lang_parse_lambda_parameter(CsParser *self) {
    CsGreenNode *attributes = cs_lang_parse_attribute_declarations(self, false);
    return cs_expression_lambda_parameter(self, cs_lang_using_parser_ops(), attributes,
                                          lang_parse_lambda_parameter_allocate,
                                          lang_parse_lambda_parameter_should_parse_lambda_parameter_type);
}

bool cs_lang_should_parse_lambda_parameter_type(CsParser *self) {
    return cs_expression_lambda_parameter_type(self, cs_lang_using_parser_ops(), cs_lang_lambda_parameter_lookahead());
}

bool cs_lang_is_current_token_query_contextual_keyword(CsParser *self) {
    return cs_lang_is_token_query_contextual_keyword(cs_base_current_token(self));
}

bool cs_lang_is_token_query_contextual_keyword(CsGreenNode *token) {
    return cs_expression_query_keyword(token->contextual_kind);
}

bool cs_lang_is_token_start_of_new_query_clause(CsGreenNode *token) {
    return cs_expression_query_clause(token->contextual_kind);
}

bool cs_lang_is_query_expression(CsParser *self, bool mayBeVariableDeclaration, bool mayBeMemberDeclaration) {
    return cs_base_current_token(self)->contextual_kind == CS_SYNTAX_KIND_FromKeyword &&
           cs_lang_is_query_expression_after_from(self, mayBeVariableDeclaration, mayBeMemberDeclaration);
}

static bool lang_is_query_expression_after_from_eat_token(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    cs_base_eat_token(p);
    if (cs_lang_scan_type(p, false) == CS_SCAN_TYPE_FLAGS_NotType) {
        bool return_value = false;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
    const CsSyntaxKind kind = cs_base_current_token(p)->kind;
    {
        bool return_value = kind == CS_SYNTAX_KIND_IdentifierToken || kind == CS_SYNTAX_KIND_InKeyword;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_is_query_expression_after_from(CsParser *self, bool mayBeVariableDeclaration,
                                            bool mayBeMemberDeclaration) {
    return cs_expression_query_after_from(self, cs_lang_using_parser_ops(), mayBeVariableDeclaration,
                                          mayBeMemberDeclaration, lang_is_query_expression_after_from_eat_token);
}

static CsGreenNode *lang_parse_query_expression_parse_query_clause(void *data) {
    return cs_lang_parse_query_clause(((CsParser *)data), CS_SYNTAX_KIND_FromKeyword);
}

static CsGreenNode *lang_parse_query_expression_parse_query_body(void *data) {
    return cs_lang_parse_query_body(((CsParser *)data));
}

static CsGreenNode *lang_parse_query_expression_add_error(void *data, CsGreenNode *from) {
    return cs_base_add_error_args(((CsParser *)data), from, CS_ERROR_WRN_PrecedenceInversion,
                                  (CsErrorArgs){.items = {cs_kind_text(CS_SYNTAX_KIND_FromKeyword)}, .len = 1});
}

CsGreenNode *cs_lang_parse_query_expression(CsParser *self, CsPrecedence precedence) {
    CsParserSyntaxContextResetter restore = cs_context_save(self, -1, true, -1, -1);
    {
        CsGreenNode *return_value = cs_expression_query(
            self, ((CsExpressionPrecedence)precedence), lang_parse_query_expression_parse_query_clause,
            lang_parse_query_expression_parse_query_body, lang_parse_query_expression_add_error);
        cs_context_restore(&restore);
        return return_value;
    }
}

static CsGreenNode *lang_parse_query_body_parse_query_clause(void *data, CsSyntaxKind kind) {
    return cs_lang_parse_query_clause(((CsParser *)data), kind);
}

CsGreenNode *cs_lang_parse_query_body(CsParser *self) {
    CsSyntaxBuilder *clauses = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_expression_query_body(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(), clauses,
                                                   lang_parse_query_body_parse_query_clause);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, clauses);
        return return_value;
    }
}

static CsGreenNode *lang_parse_query_clause_invalid_from_name(void *data, CsGreenNode *name) {
    CsParser *p = ((CsParser *)data);
    name = cs_base_with_additional_diagnostics(
        p, name,
        cs_base_get_expected_token_error(p, CS_SYNTAX_KIND_IdentifierToken, name->contextual_kind,
                                         cs_green_trivia_width(name, false), cs_node_width(name)));
    return cs_lang_convert_to_missing_with_trailing_trivia(p, name, CS_SYNTAX_KIND_IdentifierToken);
}

static CsGreenNode *lang_parse_query_clause_reserved_name(void *data) {
    return cs_base_eat_token_as_kind(((CsParser *)data), CS_SYNTAX_KIND_IdentifierToken);
}

static CsGreenNode *lang_parse_query_clause_expected_contextual(void *data, CsSyntaxKind kind) {
    const CsErrorCode error = kind == CS_SYNTAX_KIND_OnKeyword       ? CS_ERROR_ERR_ExpectedContextualKeywordOn
                              : kind == CS_SYNTAX_KIND_EqualsKeyword ? CS_ERROR_ERR_ExpectedContextualKeywordEquals
                                                                     : CS_ERROR_ERR_ExpectedContextualKeywordBy;
    return cs_base_eat_contextual_token_error(((CsParser *)data), kind, error);
}

static CsGreenNode *lang_parse_query_clause_missing_select(void *data) {
    return cs_base_eat_token_error(((CsParser *)data), CS_SYNTAX_KIND_SelectKeyword, CS_ERROR_ERR_ExpectedSelectOrGroup,
                                   true);
}

static CsGreenNode *lang_parse_query_clause_missing_name(void *data) {
    return cs_lang_create_missing_identifier_name(((CsParser *)data));
}

static CsGreenNode *lang_parse_query_clause_order_by(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *orderings = cs_list_acquire(&p->_pool);
    CsGreenNode *result =
        cs_expression_query_order_by(data, cs_lang_using_parser_ops(), cs_syntax_current_arena(), orderings);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&p->_pool, orderings);
        return return_value;
    }
}

static CsGreenNode *lang_parse_query_clause_body(void *data) {
    return cs_lang_parse_query_body(((CsParser *)data));
}

CsGreenNode *cs_lang_parse_query_clause(CsParser *self, CsSyntaxKind kind) {
    static const CsQueryClauseOps ops = {
        lang_parse_query_clause_invalid_from_name,
        lang_parse_query_clause_reserved_name,
        lang_parse_query_clause_expected_contextual,
        lang_parse_query_clause_missing_select,
        lang_parse_query_clause_missing_name,
        lang_parse_query_clause_order_by,
        lang_parse_query_clause_body,
    };
    return cs_expression_query_clause_parse(self, cs_lang_using_parser_ops(), &ops, kind);
}

CsGreenNode *cs_lang_parse_comma_separated_syntax_list(CsParser *self, CsGreenNode **openToken,
                                                       CsSyntaxKind closeTokenKind,
                                                       CsIsPossibleElementFn isPossibleElement,
                                                       CsParseElementFn parseElement, CsSkipBadTokensFn skipBadTokens,
                                                       bool allowTrailingSeparator, bool requireOneElement,
                                                       bool allowSemicolonAsSeparator) {
    return cs_lang_parse_comma_separated_syntax_list_until(self, openToken, closeTokenKind, isPossibleElement,
                                                           parseElement, NULL, skipBadTokens, allowTrailingSeparator,
                                                           requireOneElement, allowSemicolonAsSeparator);
}

typedef struct {
    CsParser *parser;
    CsIsPossibleElementFn possible;
    CsParseElementFn element;
    CsImmediatelyAbortFn abort;
    CsSkipBadTokensFn skip;
} LangParseCommaSeparatedSyntaxListUntilContext;

static bool lang_parse_comma_separated_syntax_list_until_possible(void *data) {
    LangParseCommaSeparatedSyntaxListUntilContext c = (*((LangParseCommaSeparatedSyntaxListUntilContext *)data));
    return c.possible(c.parser);
}

static CsGreenNode *lang_parse_comma_separated_syntax_list_until_element(void *data) {
    LangParseCommaSeparatedSyntaxListUntilContext c = (*((LangParseCommaSeparatedSyntaxListUntilContext *)data));
    return c.element(c.parser);
}

static bool lang_parse_comma_separated_syntax_list_until_abort(void *data, CsGreenNode *node) {
    LangParseCommaSeparatedSyntaxListUntilContext c = (*((LangParseCommaSeparatedSyntaxListUntilContext *)data));
    return c.abort && c.abort(node);
}

static bool lang_parse_comma_separated_syntax_list_until_skip(void *data, CsGreenNode **open, CsSyntaxBuilder *list,
                                                              CsSyntaxKind expected, CsSyntaxKind close) {
    LangParseCommaSeparatedSyntaxListUntilContext c = (*((LangParseCommaSeparatedSyntaxListUntilContext *)data));
    return c.skip(c.parser, open, list, expected, close) == CS_POST_SKIP_ACTION_Abort;
}

static bool lang_parse_comma_separated_syntax_list_until_progress(void *data, int *previous) {
    return cs_base_is_making_progress(((CsParser *)data), previous, true);
}

static CsGreenNode *lang_parse_comma_separated_syntax_list_until_semicolon(void *data) {
    return cs_base_eat_token_even_with_incorrect_kind(((CsParser *)data), CS_SYNTAX_KIND_CommaToken);
}

CsGreenNode *cs_lang_parse_comma_separated_syntax_list_until(
    CsParser *self, CsGreenNode **openToken, CsSyntaxKind closeTokenKind, CsIsPossibleElementFn isPossibleElement,
    CsParseElementFn parseElement, CsImmediatelyAbortFn immediatelyAbort, CsSkipBadTokensFn skipBadTokens,
    bool allowTrailingSeparator, bool requireOneElement, bool allowSemicolonAsSeparator) {
    LangParseCommaSeparatedSyntaxListUntilContext context = {self, isPossibleElement, parseElement, immediatelyAbort,
                                                             skipBadTokens};
    static const CsSeparatedListOps ops = {
        lang_parse_comma_separated_syntax_list_until_possible, lang_parse_comma_separated_syntax_list_until_element,
        lang_parse_comma_separated_syntax_list_until_abort,    lang_parse_comma_separated_syntax_list_until_skip,
        lang_parse_comma_separated_syntax_list_until_progress, lang_parse_comma_separated_syntax_list_until_semicolon,
    };
    CsSyntaxBuilder *nodes = cs_list_acquire(&self->_pool);
    if (!cs_expression_separated_list(self, cs_lang_using_parser_ops(), &ops, &context, nodes, openToken,
                                      closeTokenKind, allowTrailingSeparator, requireOneElement,
                                      allowSemicolonAsSeparator))
        abort();
    {
        CsGreenNode *return_value = cs_list_build(nodes);
        cs_syntax_pool_release(&self->_pool, nodes);
        return return_value;
    }
}

CsResetPoint cs_lang_get_reset_point(CsParser *self) {
    CsResetPoint point = {0};
    point.BaseResetPoint = cs_base_get_reset_point(self);
    point.TerminatorState_ = self->_termState;
    point.IsInAsync = cs_lang_is_in_async(self);
    point.IsInQuery = cs_lang_is_in_query(self);
    point.IsInFieldKeywordContext = cs_lang_is_in_field_keyword_context(self);
    return point;
}

void cs_lang_reset(CsParser *self, CsResetPoint *state) {
    self->_termState = state->TerminatorState_;
    cs_lang_set_is_in_async(self, state->IsInAsync);
    cs_lang_set_is_in_query(self, state->IsInQuery);
    cs_lang_set_is_in_field_keyword_context(self, state->IsInFieldKeywordContext);
    cs_base_reset(self, &state->BaseResetPoint);
}

void cs_lang_release(CsParser *self, CsResetPoint *state) {
    cs_base_release(self, &state->BaseResetPoint);
}

static CsGreenNode *lang_consume_unexpected_tokens_add_error(void *data, CsGreenNode *root, CsGreenNode *first) {
    return cs_base_add_error_args(((CsParser *)data), root, CS_ERROR_ERR_UnexpectedToken,
                                  (CsErrorArgs){.items = {first->text}, .len = 1});
}

CsGreenNode *cs_lang_consume_unexpected_tokens(CsParser *self, CsGreenNode *node) {
    if (cs_base_current_token(self)->kind == CS_SYNTAX_KIND_EndOfFileToken) return node;
    CsSyntaxBuilder *trailing = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_expression_consume_unexpected(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(),
                                                           trailing, node, lang_consume_unexpected_tokens_add_error);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, trailing);
        return return_value;
    }
}

static bool lang_contains_error_diagnostic_error_severity(uint16_t code) {
    return cs_syntax_error(code).severity == CS_SYNTAX_Error;
}

bool cs_lang_contains_error_diagnostic(CsGreenNode *node) {
    if (!((node->flags & CS_GREEN_DIAGNOSTICS) != 0)) return false;
    CsSyntaxBuilder pending = {0};
    bool found = false;
    const bool scanned =
        cs_expression_contains_error(node, &pending, lang_contains_error_diagnostic_error_severity, &found);
    free(pending.data);
    if (!scanned) abort();
    return found;
}
