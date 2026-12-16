// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

CsGreenNode *cs_lang_parse_expression_statement(CsParser *self, CsGreenNode *attributes) {
    CsGreenNode *expression = cs_lang_parse_expression_core(self);
    return cs_lang_parse_expression_statement_expression(self, attributes, expression);
}

CsGreenNode *cs_lang_parse_expression_statement_expression(CsParser *self, CsGreenNode *attributes,
                                                           CsGreenNode *expression) {
    return cs_expression_statement(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(), attributes, expression,
                                   cs_base_is_script(self));
}

static CsGreenNode *lang_parse_expression_parse_expression_core(CsParser *p) {
    return cs_lang_parse_expression_core(p);
}

static CsGreenNode *lang_parse_expression_create_missing_identifier_name(CsParser *p) {
    return cs_lang_create_missing_identifier_name(p);
}

CsGreenNode *cs_lang_parse_expression(CsParser *self) {
    return cs_lang_parse_with_stack_guard(self, lang_parse_expression_parse_expression_core,
                                          lang_parse_expression_create_missing_identifier_name);
}

CsGreenNode *cs_lang_parse_expression_core(CsParser *self) {
    return cs_lang_parse_sub_expression(self, CS_PRECEDENCE_Expression);
}

bool cs_lang_can_start_expression(CsParser *self) {
    return cs_lang_is_possible_expression_options(self, false, false);
}

bool cs_lang_is_possible_expression(CsParser *self) {
    return cs_lang_is_possible_expression_options(self, true, true);
}

static bool lang_is_possible_expression_options_dot_dot(void *data) {
    return cs_lang_is_at_dot_dot_token(((CsParser *)data));
}

static bool lang_is_possible_expression_options_anonymous_or_lambda(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_is_possible_anonymous_method_expression(p) ||
           cs_lang_is_possible_lambda_expression(p, CS_PRECEDENCE_Expression);
}

static bool lang_is_possible_expression_options_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

bool cs_lang_is_possible_expression_options(CsParser *self, bool allowBinaryExpressions,
                                            bool allowAssignmentExpressions) {
    static const CsExpressionStartOps ops = {
        lang_is_possible_expression_options_dot_dot,
        lang_is_possible_expression_options_anonymous_or_lambda,
        lang_is_possible_expression_options_identifier,
    };
    return cs_expression_possible(self, cs_lang_using_parser_ops(), &ops, allowBinaryExpressions,
                                  allowAssignmentExpressions);
}

CsPrecedence cs_lang_get_precedence(CsSyntaxKind op) {
    return ((CsPrecedence)cs_expression_precedence(op));
}

bool cs_lang_is_expected_binary_operator(CsSyntaxKind kind) {
    return cs_fact_is_binary_expression(kind);
}

bool cs_lang_is_expected_assignment_operator(CsSyntaxKind kind) {
    return cs_fact_is_assignment_expression_operator_token(kind);
}

bool cs_lang_is_possible_await_expression_statement(CsParser *self) {
    return (cs_base_is_script(self) || cs_lang_is_in_async(self)) &&
           cs_base_current_token(self)->contextual_kind == CS_SYNTAX_KIND_AwaitKeyword;
}

bool cs_lang_is_await_expression(CsParser *self) {
    return cs_expression_await(self, cs_lang_using_parser_ops(), cs_lang_is_in_async(self));
}

CsGreenNode *cs_lang_parse_sub_expression(CsParser *self, CsPrecedence precedence) {
    self->_recursionDepth++;
    if (!cs_check_depth(self)) return cs_missing_token(CS_SYNTAX_KIND_IdentifierToken);
    CsGreenNode *result = cs_lang_parse_sub_expression_core(self, precedence);
    self->_recursionDepth--;
    return result;
}

static CsGreenNode *lang_parse_sub_expression_core_invalid(void *data, CsGreenNode *expression, CsSyntaxKind kind) {
    return cs_base_add_error_args(((CsParser *)data), expression, CS_ERROR_ERR_InvalidExprTerm,
                                  (CsErrorArgs){.items = {cs_kind_text(kind)}, .len = 1});
}

static CsGreenNode *lang_parse_sub_expression_core_missing_name(void *data) {
    return cs_lang_create_missing_identifier_name(((CsParser *)data));
}

static CsGreenNode *lang_parse_sub_expression_core_eat_range(void *data) {
    return cs_lang_eat_dot_dot_token(((CsParser *)data));
}

static bool lang_parse_sub_expression_core_can_start(void *data) {
    return cs_lang_can_start_expression(((CsParser *)data));
}

static bool lang_parse_sub_expression_core_await_expression(void *data) {
    return cs_lang_is_await_expression(((CsParser *)data));
}

static bool lang_parse_sub_expression_core_query(void *data) {
    return cs_lang_is_query_expression(((CsParser *)data), false, false);
}

static CsGreenNode *lang_parse_sub_expression_core_query_expression(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_parse_query_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static bool lang_parse_sub_expression_core_in_query(void *data) {
    return cs_lang_is_in_query(((CsParser *)data));
}

static CsGreenNode *lang_parse_sub_expression_core_invalid_from(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *missing = cs_lang_create_missing_identifier_name(p);
    CsGreenNode *from = cs_base_eat_token(p);
    const CsGreenText nextText = cs_base_current_token(p)->text;
    return cs_base_add_trailing_skipped_syntax(
        p, missing,
        cs_base_add_error_args(p, from, CS_ERROR_ERR_InvalidExprTerm, (CsErrorArgs){.items = {nextText}, .len = 1}));
}

static CsGreenNode *lang_parse_sub_expression_core_throw_expression(void *data) {
    return cs_lang_parse_throw_expression(((CsParser *)data));
}

static bool lang_parse_sub_expression_core_deconstruction(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_is_possible_deconstruction_left(((CsParser *)data), ((CsPrecedence)precedence));
}

static CsGreenNode *lang_parse_sub_expression_core_declaration(void *data) {
    return cs_lang_parse_declaration_expression(((CsParser *)data), CS_PARSE_TYPE_MODE_Normal, false);
}

static CsGreenNode *lang_parse_sub_expression_core_primary(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_parse_primary_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static CsGreenNode *lang_parse_sub_expression_core_subexpression(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_parse_sub_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static CsGreenNode *lang_parse_sub_expression_core_continued(void *data, CsGreenNode *left,
                                                             CsExpressionPrecedence precedence) {
    return cs_lang_parse_expression_continued(((CsParser *)data), left, ((CsPrecedence)precedence));
}

CsGreenNode *cs_lang_parse_sub_expression_core(CsParser *self, CsPrecedence precedence) {
    static const CsUnaryExpressionOps ops = {
        lang_parse_sub_expression_core_invalid,          lang_parse_sub_expression_core_missing_name,
        lang_parse_sub_expression_core_eat_range,        lang_parse_sub_expression_core_can_start,
        lang_parse_sub_expression_core_await_expression, lang_parse_sub_expression_core_query,
        lang_parse_sub_expression_core_query_expression, lang_parse_sub_expression_core_in_query,
        lang_parse_sub_expression_core_invalid_from,     lang_parse_sub_expression_core_throw_expression,
        lang_parse_sub_expression_core_deconstruction,   lang_parse_sub_expression_core_declaration,
        lang_parse_sub_expression_core_primary,          lang_parse_sub_expression_core_subexpression,
        lang_parse_sub_expression_core_continued,
    };
    return cs_expression_subexpression(self, cs_lang_using_parser_ops(), &ops, ((CsExpressionPrecedence)precedence));
}

static CsExpressionOperator lang_parse_expression_continued_get_operator(void *data) {
    CsKindPair pair = cs_lang_get_expression_operator_token_kind_and_expression_kind(((CsParser *)data));
    CsSyntaxKind token = pair.first, expression = pair.second;
    return (CsExpressionOperator){((CsSyntaxKind)token), ((CsSyntaxKind)expression)};
}

static CsGreenNode *lang_parse_expression_continued_eat_operator(void *data, CsSyntaxKind kind) {
    return cs_lang_eat_expression_operator_token(((CsParser *)data), kind);
}

static CsGreenNode *lang_parse_expression_continued_precedence_error(void *data, CsGreenNode *token, bool pattern) {
    return cs_base_add_error_args(((CsParser *)data), token,
                                  pattern ? CS_ERROR_ERR_UnexpectedToken : CS_ERROR_WRN_PrecedenceInversion,
                                  (CsErrorArgs){.items = {token->text}, .len = 1});
}

static CsGreenNode *lang_parse_expression_continued_as_type(void *data) {
    return cs_lang_parse_type(((CsParser *)data), CS_PARSE_TYPE_MODE_AsExpression);
}

static CsGreenNode *lang_parse_expression_continued_special(void *data, CsSyntaxKind kind, CsGreenNode *left,
                                                            CsGreenNode *token) {
    CsParser *p = ((CsParser *)data);
    switch (kind) {
        case CS_SYNTAX_KIND_IsExpression: return cs_lang_parse_is_expression(p, left, token);
        case CS_SYNTAX_KIND_SwitchExpression: return cs_lang_parse_switch_expression(p, left, token);
        case CS_SYNTAX_KIND_WithExpression: return cs_lang_parse_with_expression(p, left, token);
        default: return cs_lang_parse_assignment_expression(p, kind, left, token);
    }
}

static bool lang_parse_expression_continued_can_start(void *data) {
    return cs_lang_can_start_expression(((CsParser *)data));
}

static CsGreenNode *lang_parse_expression_continued_subexpression(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_parse_sub_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static CsGreenNode *lang_parse_expression_continued_conditional(void *data, CsGreenNode *left) {
    return cs_lang_parse_conditional_expression_tail(((CsParser *)data), left);
}

CsGreenNode *cs_lang_parse_expression_continued(CsParser *self, CsGreenNode *unaryOrPrimaryExpression,
                                                CsPrecedence precedence) {
    static const CsExpressionContinueOps ops = {
        lang_parse_expression_continued_get_operator,     lang_parse_expression_continued_eat_operator,
        lang_parse_expression_continued_precedence_error, lang_parse_expression_continued_as_type,
        lang_parse_expression_continued_special,          lang_parse_expression_continued_can_start,
        lang_parse_expression_continued_subexpression,    lang_parse_expression_continued_conditional,
    };
    return cs_expression_continue(self, cs_lang_using_parser_ops(), &ops, unaryOrPrimaryExpression,
                                  ((CsExpressionPrecedence)precedence));
}

typedef struct {
    CsParser *parser;
    CsDisposableResetPoint afterQuestion;
    CsDisposableResetPoint originalBranch;
} LangParseConditionalExpressionTailContext;

static void lang_parse_conditional_expression_tail_mark(void *data, bool originalBranch) {
    LangParseConditionalExpressionTailContext *c = ((LangParseConditionalExpressionTailContext *)data);
    CsDisposableResetPoint *slot = (originalBranch ? &c->originalBranch : &c->afterQuestion);
    cs_checkpoint_free(slot);
    *slot = cs_checkpoint(c->parser, false);
}

static void lang_parse_conditional_expression_tail_rewind(void *data, bool originalBranch) {
    LangParseConditionalExpressionTailContext *c = ((LangParseConditionalExpressionTailContext *)data);
    cs_checkpoint_reset((originalBranch ? &c->originalBranch : &c->afterQuestion));
}

static void lang_parse_conditional_expression_tail_release_retry(void *data) {
    cs_checkpoint_free(&((LangParseConditionalExpressionTailContext *)data)->originalBranch);
}

static CsGreenNode *lang_parse_conditional_expression_tail_branch(void *data, bool forceAccess) {
    CsParser *p = ((CsParser *)data);
    if (!forceAccess) return cs_lang_parse_possible_ref_expression(p);
    CsParserSyntaxContextResetter restore = cs_context_save(p, -1, -1, -1, true);
    {
        CsGreenNode *return_value = cs_lang_parse_possible_ref_expression(p);
        cs_context_restore(&restore);
        return return_value;
    }
}

static bool lang_parse_conditional_expression_tail_forced_access(void *data) {
    return cs_lang_force_conditional_access_expression(((CsParser *)data));
}

static bool lang_parse_conditional_expression_tail_interpolation_colon(void *data) {
    return cs_lex_interpolation_followed_by_colon(((CsParser *)data)->lexer);
}

static CsGreenNode *lang_parse_conditional_expression_tail_interpolation_error(void *data, CsGreenNode *expression) {
    return cs_base_add_error(((CsParser *)data), expression, CS_ERROR_ERR_ConditionalInInterpolation);
}

CsGreenNode *cs_lang_parse_conditional_expression_tail(CsParser *self, CsGreenNode *leftOperand) {
    LangParseConditionalExpressionTailContext context = {.parser = self};
    static const CsConditionalExpressionOps ops = {
        lang_parse_conditional_expression_tail_mark,
        lang_parse_conditional_expression_tail_rewind,
        lang_parse_conditional_expression_tail_release_retry,
        lang_parse_conditional_expression_tail_branch,
        lang_parse_conditional_expression_tail_forced_access,
        lang_parse_conditional_expression_tail_interpolation_colon,
        lang_parse_conditional_expression_tail_interpolation_error,
        ((unsigned)CS_FIELD_WhenTrue),
    };
    CsSyntaxBuilder *pending = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_expression_conditional(self, cs_lang_using_parser_ops(), &ops, &context,
                                                    cs_syntax_current_arena(), pending, leftOperand);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, pending);
        cs_checkpoint_free(&context.originalBranch);
        cs_checkpoint_free(&context.afterQuestion);
        return return_value;
    }
}

CsKindPair cs_lang_get_expression_operator_token_kind_and_expression_kind(CsParser *self) {
    const CsExpressionOperator op = cs_expression_operator(self, cs_lang_using_parser_ops());
    return (CsKindPair){((CsSyntaxKind)op.token), ((CsSyntaxKind)op.expression)};
}

static CsGreenNode *lang_eat_expression_operator_token_add_error(void *data, CsGreenNode *token) {
    return cs_base_add_error_span(((CsParser *)data), token, cs_green_trivia_width(token, false), 0,
                                  CS_ERROR_ERR_TripleDotNotAllowed, (CsErrorArgs){0});
}

CsGreenNode *cs_lang_eat_expression_operator_token(CsParser *self, CsSyntaxKind operatorTokenKind) {
    return cs_expression_eat_operator(self, cs_lang_using_parser_ops(), cs_syntax_current_arena(), operatorTokenKind,
                                      lang_eat_expression_operator_token_add_error);
}

static bool lang_parse_assignment_expression_is_possible_lambda_expression(void *data) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), CS_PRECEDENCE_Assignment);
}

static CsGreenNode *lang_parse_assignment_expression_parse_sub_expression(void *data) {
    return cs_lang_parse_sub_expression(((CsParser *)data), CS_PRECEDENCE_Assignment);
}

CsGreenNode *cs_lang_parse_assignment_expression(CsParser *self, CsSyntaxKind operatorExpressionKind,
                                                 CsGreenNode *leftOperand, CsGreenNode *operatorToken) {
    return cs_expression_assignment(self, cs_lang_using_parser_ops(), operatorExpressionKind, leftOperand,
                                    operatorToken, lang_parse_assignment_expression_is_possible_lambda_expression,
                                    lang_parse_assignment_expression_parse_sub_expression);
}

bool cs_lang_is_at_dot_dot_token(CsParser *self) {
    return cs_base_current_token(self)->kind == CS_SYNTAX_KIND_DotToken &&
           cs_expression_dot_pair(cs_base_current_token(self), cs_base_peek_token(self, 1));
}

CsGreenNode *cs_lang_eat_dot_dot_token(CsParser *self) {
    return cs_lang_eat_expression_operator_token(self, CS_SYNTAX_KIND_DotDotToken);
}

static CsGreenNode *lang_parse_declaration_expression_parse_type(void *data, CsTypeParseMode mode) {
    return cs_lang_parse_type(((CsParser *)data), ((CsParseTypeMode)mode));
}

static CsGreenNode *lang_parse_declaration_expression_parse_designation(void *data) {
    return cs_lang_parse_designation(((CsParser *)data), false);
}

CsGreenNode *cs_lang_parse_declaration_expression(CsParser *self, CsParseTypeMode mode, bool isScoped) {
    return cs_expression_declaration(self, cs_lang_using_parser_ops(), ((CsTypeParseMode)mode), isScoped,
                                     lang_parse_declaration_expression_parse_type,
                                     lang_parse_declaration_expression_parse_designation);
}

static CsGreenNode *lang_parse_throw_expression_parse_sub_expression(void *data) {
    return cs_lang_parse_sub_expression(((CsParser *)data), CS_PRECEDENCE_Coalescing);
}

CsGreenNode *cs_lang_parse_throw_expression(CsParser *self) {
    return cs_expression_throw(self, cs_lang_using_parser_ops(), lang_parse_throw_expression_parse_sub_expression);
}

CsGreenNode *cs_lang_parse_is_expression(CsParser *self, CsGreenNode *leftOperand, CsGreenNode *opToken) {
    return cs_expression_is(leftOperand, opToken, cs_lang_parse_type_or_pattern_for_is_operator(self));
}

static CsGreenNode *lang_parse_primary_expression_parse(void *data, CsPrimaryProduction production) {
    CsParser *p = ((CsParser *)data);
    switch (production) {
        case CS_PRIMARY_NAME: return cs_lang_parse_alias_qualified_name(p, CS_NAME_OPTIONS_InExpression);
        case CS_PRIMARY_LAMBDA: return cs_lang_parse_lambda_expression(p);
        case CS_PRIMARY_ANONYMOUS: return cs_lang_parse_anonymous_method_expression(p);
        case CS_PRIMARY_DECLARATION: return cs_lang_parse_declaration_expression(p, CS_PARSE_TYPE_MODE_Normal, false);
        case CS_PRIMARY_COLLECTION: return cs_lang_parse_collection_expression(p);
        case CS_PRIMARY_INTERPOLATED: return cs_lang_parse_interpolated_string_token(p);
        case CS_PRIMARY_RAW: return cs_lang_parse_raw_string_token(p);
        case CS_PRIMARY_PAREN: return cs_lang_parse_cast_or_paren_expression_or_tuple(p);
        case CS_PRIMARY_NEW: return cs_lang_parse_new_expression(p);
        case CS_PRIMARY_STACKALLOC: return cs_lang_parse_stack_alloc_expression(p);
        case CS_PRIMARY_TRY_LAMBDA: return cs_lang_try_parse_lambda_expression(p);
        case CS_PRIMARY_EXPRESSION: return cs_lang_parse_expression_core(p);
    }
    return NULL;
}

static bool lang_parse_primary_expression_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_parse_primary_expression_anonymous(void *data) {
    return cs_lang_is_possible_anonymous_method_expression(((CsParser *)data));
}

static bool lang_parse_primary_expression_lambda(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static bool lang_parse_primary_expression_deconstruction(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_is_possible_deconstruction_left(((CsParser *)data), ((CsPrecedence)precedence));
}

static bool lang_parse_primary_expression_field(void *data) {
    return cs_lang_is_current_token_field_in_keyword_context(((CsParser *)data));
}

static CsGreenNode *lang_parse_primary_expression_type(void *data, bool allowVoid) {
    CsParser *p = ((CsParser *)data);
    return allowVoid ? cs_lang_parse_type_or_void(p) : cs_lang_parse_type(p, CS_PARSE_TYPE_MODE_Normal);
}

static CsGreenNode *lang_parse_primary_expression_parenthesized_expression(void *data) {
    return cs_lang_parse_expression_for_parenthesized_construct(((CsParser *)data));
}

static CsGreenNode *lang_parse_primary_expression_error(void *data, CsGreenNode *expression, CsPrimaryError error,
                                                        CsSyntaxKind kind) {
    CsParser *p = ((CsParser *)data);
    if (!expression) expression = cs_lang_create_missing_identifier_name(p);
    switch (error) {
        case CS_PRIMARY_CURRENT_TEXT:
            return cs_base_add_error_args(p, expression, CS_ERROR_ERR_InvalidExprTerm,
                                          (CsErrorArgs){.items = {cs_base_current_token(p)->text}, .len = 1});
        case CS_PRIMARY_EXPECTED: return cs_base_add_error(p, expression, CS_ERROR_ERR_ExpressionExpected);
        case CS_PRIMARY_OPERATOR:
            return cs_base_with_additional_diagnostics(
                p, expression,
                cs_base_make_error_span(
                    cs_green_trivia_width(cs_base_current_token(p), false), cs_node_width(cs_base_current_token(p)),
                    CS_ERROR_ERR_InvalidExprTerm,
                    (CsErrorArgs){.items = {cs_kind_text(cs_base_current_token(p)->kind)}, .len = 1}));
        default:
            return cs_base_add_error_args(p, expression, CS_ERROR_ERR_InvalidExprTerm,
                                          (CsErrorArgs){.items = {cs_kind_text(kind)}, .len = 1});
    }
}

static CsGreenNode *lang_parse_primary_expression_arguments(void *data, bool bracketed) {
    CsParser *p = ((CsParser *)data);
    return bracketed ? cs_lang_parse_bracketed_argument_list(p) : cs_lang_parse_parenthesized_argument_list(p);
}

static CsGreenNode *lang_parse_primary_expression_name(void *data) {
    return cs_lang_parse_simple_name(((CsParser *)data), CS_NAME_OPTIONS_InExpression);
}

static CsGreenNode *lang_parse_primary_expression_missing_name(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_name(p), CS_ERROR_ERR_IdentifierExpected);
}

static CsGreenNode *lang_parse_primary_expression_alias_dot(void *data) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *alias = cs_base_add_error(p, cs_base_eat_token(p), CS_ERROR_ERR_UnexpectedAliasedName);
    return cs_lang_convert_to_missing_with_trailing_trivia(p, alias, CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_parse_primary_expression_stray_alias(void *data) {
    return cs_base_eat_token_even_with_incorrect_kind(((CsParser *)data), CS_SYNTAX_KIND_DotToken);
}

static CsGreenNode *lang_parse_primary_expression_conditional_access(void *data, CsGreenNode *expression) {
    CsGreenNode *access = NULL;
    return cs_lang_try_parse_conditional_access_expression(((CsParser *)data), expression, &access) ? access : NULL;
}

CsGreenNode *cs_lang_parse_primary_expression(CsParser *self, CsPrecedence precedence) {
    // Primary expressions:
    // x.y, f(x), a[i], x?.y, x?[y], x++, x--, x!, new, typeof, checked, unchecked, default, nameof, delegate, sizeof,
    // stackalloc, x->y
    //
    // Note that postfix operators (like ++) are still primary expressions, even though their prefix equivalents (`++x`)
    // are unary. (The C# local function takes `precedence` as a parameter; it is only ever called with this method's.)
    static const CsPrimaryExpressionOps primaryOps = {
        lang_parse_primary_expression_parse,          lang_parse_primary_expression_identifier,
        lang_parse_primary_expression_anonymous,      lang_parse_primary_expression_lambda,
        lang_parse_primary_expression_deconstruction, lang_parse_primary_expression_field,
        lang_parse_primary_expression_type,           lang_parse_primary_expression_parenthesized_expression,
        lang_parse_primary_expression_error,
    };
    static const CsPostfixExpressionOps postfixOps = {
        lang_parse_primary_expression_arguments,    lang_parse_primary_expression_name,
        lang_parse_primary_expression_missing_name, lang_parse_primary_expression_alias_dot,
        lang_parse_primary_expression_stray_alias,  lang_parse_primary_expression_conditional_access,
    };
    CsGreenNode *primary =
        cs_expression_primary(self, cs_lang_using_parser_ops(), &primaryOps, ((CsExpressionPrecedence)precedence));
    return cs_expression_postfix(self, cs_lang_using_parser_ops(), &postfixOps, primary);
}

static bool lang_is_possible_deconstruction_left_is_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

bool cs_lang_is_possible_deconstruction_left(CsParser *self, CsPrecedence precedence) {
    if (!cs_expression_deconstruction_start(cs_base_current_token(self), ((CsExpressionPrecedence)precedence)))
        return false;
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_expression_scan_deconstruction(self, cs_lang_using_parser_ops(),
                                                              lang_is_possible_deconstruction_left_is_true_identifier);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_is_possible_anonymous_method_expression(CsParser *self) {
    return cs_expression_anonymous_method(self, cs_lang_using_parser_ops());
}

typedef struct {
    CsParser *parser;
    CsDisposableResetPoint checkpoint;
} LangTryParseConditionalAccessExpressionContext;

static bool lang_try_parse_conditional_access_expression_element_binding(void *data) {
    CsParser *p = ((CsParser *)data);
    if (cs_lang_force_conditional_access_expression(p)) return true;
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    cs_base_eat_token(p);
    cs_lang_parse_possible_ref_expression(p);
    {
        bool return_value = cs_base_current_token(p)->kind != CS_SYNTAX_KIND_ColonToken;
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static CsGreenNode *lang_try_parse_conditional_access_expression_arguments(void *data, bool bracketed) {
    CsParser *p = ((CsParser *)data);
    return bracketed ? cs_lang_parse_bracketed_argument_list(p) : cs_lang_parse_parenthesized_argument_list(p);
}

static CsGreenNode *lang_try_parse_conditional_access_expression_name(void *data) {
    return cs_lang_parse_simple_name(((CsParser *)data), CS_NAME_OPTIONS_InExpression);
}

static void lang_try_parse_conditional_access_expression_mark(void *data) {
    LangTryParseConditionalAccessExpressionContext *c = ((LangTryParseConditionalAccessExpressionContext *)data);
    cs_checkpoint_free(&c->checkpoint);
    c->checkpoint = cs_checkpoint(c->parser, false);
}

static void lang_try_parse_conditional_access_expression_rewind(void *data) {
    cs_checkpoint_reset(&((LangTryParseConditionalAccessExpressionContext *)data)->checkpoint);
}

static void lang_try_parse_conditional_access_expression_release(void *data) {
    cs_checkpoint_free(&((LangTryParseConditionalAccessExpressionContext *)data)->checkpoint);
}

static CsGreenNode *lang_try_parse_conditional_access_expression_nested(void *data, CsGreenNode *expression) {
    CsGreenNode *nested = NULL;
    cs_lang_try_parse_conditional_access_expression(((CsParser *)data), expression, &nested);
    return nested;
}

static CsGreenNode *lang_try_parse_conditional_access_expression_assignment(void *data, CsExpressionOperator op,
                                                                            CsGreenNode *expression) {
    CsParser *p = ((CsParser *)data);
    CsGreenNode *token = cs_lang_eat_expression_operator_token(p, op.token);
    return cs_lang_parse_assignment_expression(p, op.expression, expression, token);
}

bool cs_lang_try_parse_conditional_access_expression(CsParser *self, CsGreenNode *primaryExpression,
                                                     CsGreenNode **conditionalAccessExpression) {
    LangTryParseConditionalAccessExpressionContext context = {.parser = self};
    static const CsConditionalAccessOps ops = {
        lang_try_parse_conditional_access_expression_element_binding,
        lang_try_parse_conditional_access_expression_arguments,
        lang_try_parse_conditional_access_expression_name,
        lang_try_parse_conditional_access_expression_mark,
        lang_try_parse_conditional_access_expression_rewind,
        lang_try_parse_conditional_access_expression_release,
        lang_try_parse_conditional_access_expression_nested,
        lang_try_parse_conditional_access_expression_assignment,
    };
    (*conditionalAccessExpression) =
        cs_expression_conditional_access(self, cs_lang_using_parser_ops(), &ops, &context, primaryExpression);
    cs_checkpoint_free(&context.checkpoint);
    return (*conditionalAccessExpression) != NULL;
}

CsGreenNode *cs_lang_parse_parenthesized_argument_list(CsParser *self) {
    return cs_lang_parse_argument_list(self, false);
}

CsGreenNode *cs_lang_parse_bracketed_argument_list(CsParser *self) {
    return cs_lang_parse_argument_list(self, true);
}

static CsGreenNode *lang_parse_argument_list_eat_as(void *data, CsSyntaxKind kind) {
    return cs_base_eat_token_as_kind(((CsParser *)data), kind);
}

static bool lang_parse_argument_list_current_token_2(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_argument_expression(p);
}

static bool lang_parse_argument_list_current_token_3(CsParser *p, CsSyntaxKind closer) {
    return cs_base_current_token(p)->kind == closer || cs_base_current_token(p)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

static CsPostSkipAction lang_parse_argument_list_current_token(CsParser *self, CsGreenNode **open,
                                                               CsSyntaxBuilder *list, CsSyntaxKind expected,
                                                               CsSyntaxKind close) {
    const CsSyntaxKind kind = cs_base_current_token(self)->kind;
    if (cs_expression_argument_list_end(((CsSyntaxKind)kind)) || kind == CS_SYNTAX_KIND_SemicolonToken)
        return CS_POST_SKIP_ACTION_Abort;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, open, list, lang_parse_argument_list_current_token_2, lang_parse_argument_list_current_token_3, expected,
        close);
}

static bool lang_parse_argument_list_is_possible_argument_expression(CsParser *p) {
    return cs_lang_is_possible_argument_expression(p);
}

static CsGreenNode *lang_parse_argument_list_parse_argument_expression(CsParser *p) {
    return cs_lang_parse_argument_expression(p, true);
}

static CsGreenNode *lang_parse_argument_list_parse_argument_expression_2(CsParser *p) {
    return cs_lang_parse_argument_expression(p, false);
}

static CsGreenNode *lang_parse_argument_list_items(void *data, CsGreenNode **open, bool indexer, bool emptyIndexer) {
    CsParser *p = ((CsParser *)data);
    CsTerminatorState saved_terminator = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsEndOfArgumentList;
    if (emptyIndexer) {
        CsGreenNode *return_value = cs_lang_parse_argument_expression(p, true);
        p->_termState = saved_terminator;
        return return_value;
    }
    static const CsSkipBadTokensFn skip = lang_parse_argument_list_current_token;
    const CsSyntaxKind close = indexer ? CS_SYNTAX_KIND_CloseBracketToken : CS_SYNTAX_KIND_CloseParenToken;
    {
        CsGreenNode *return_value = cs_lang_parse_comma_separated_syntax_list(
            p, open, close, lang_parse_argument_list_is_possible_argument_expression,
            indexer ? lang_parse_argument_list_parse_argument_expression
                    : lang_parse_argument_list_parse_argument_expression_2,
            skip, false, false, false);
        p->_termState = saved_terminator;
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_argument_list(CsParser *self, bool indexer) {
    static const CsArgumentListOps ops = {
        lang_parse_argument_list_eat_as,
        lang_parse_argument_list_items,
    };
    return cs_expression_argument_list(self, cs_lang_using_parser_ops(), &ops, indexer);
}

bool cs_lang_is_end_of_argument_list(CsParser *self) {
    return cs_expression_argument_list_end(cs_base_current_token(self)->kind);
}

bool cs_lang_is_possible_argument_expression(CsParser *self) {
    return cs_expression_argument_ref_kind(cs_base_current_token(self)->kind) || cs_lang_is_possible_expression(self);
}

static bool lang_parse_argument_expression_ref_lambda(void *data) {
    return cs_lang_is_possible_lambda_expression(((CsParser *)data), CS_PRECEDENCE_Expression);
}

static CsGreenNode *lang_parse_argument_expression_missing(void *data, bool indexer) {
    return cs_lang_parse_identifier_name(((CsParser *)data),
                                         indexer ? CS_ERROR_ERR_ValueExpected : CS_ERROR_ERR_MissingArgument);
}

static CsGreenNode *lang_parse_argument_expression_expression(void *data, bool declarationAllowed) {
    CsParser *p = ((CsParser *)data);
    return declarationAllowed ? cs_lang_parse_expression_or_declaration(p, CS_PARSE_TYPE_MODE_Normal, false)
                              : cs_lang_parse_sub_expression(p, CS_PRECEDENCE_Expression);
}

CsGreenNode *cs_lang_parse_argument_expression(CsParser *self, bool isIndexer) {
    static const CsArgumentExpressionOps ops = {
        lang_parse_argument_expression_ref_lambda,
        lang_parse_argument_expression_missing,
        lang_parse_argument_expression_expression,
    };
    return cs_expression_argument(self, cs_lang_using_parser_ops(), &ops, isIndexer);
}

bool cs_lang_scan_parenthesized_lambda(CsParser *self, CsPrecedence precedence) {
    return cs_lang_scan_implicitly_typed_lambda_or_simple_explicitly_typed_parenthesized_lambda(self, precedence) ||
           cs_lang_scan_explicitly_typed_lambda(self, precedence);
}

static bool lang_scan_implicitly_typed_lambda_or_simple_explicitly_typed_parenthesized_lambda_is_true_identifier(
    void *data, CsGreenNode *token) {
    return cs_lang_is_true_identifier_token(((CsParser *)data), token);
}

bool cs_lang_scan_implicitly_typed_lambda_or_simple_explicitly_typed_parenthesized_lambda(CsParser *self,
                                                                                          CsPrecedence precedence) {
    return cs_expression_scan_simple_lambda(
        self, cs_lang_using_parser_ops(),
        lang_scan_implicitly_typed_lambda_or_simple_explicitly_typed_parenthesized_lambda_is_true_identifier,
        ((CsExpressionPrecedence)precedence));
}

static void lang_scan_explicitly_typed_lambda_attributes(void *data) {
    cs_lang_parse_attribute_declarations(((CsParser *)data), true);
}

static void lang_scan_explicitly_typed_lambda_modifiers(void *data) {
    CsParser *p = ((CsParser *)data);
    CsSyntaxBuilder *modifiers = cs_list_acquire(&p->_pool);
    cs_lang_parse_parameter_modifiers(p, modifiers, false, true);
    cs_syntax_pool_release(&p->_pool, modifiers);
}

static bool lang_scan_explicitly_typed_lambda_type(void *data) {
    CsParser *p = ((CsParser *)data);
    return !cs_lang_should_parse_lambda_parameter_type(p) || cs_lang_scan_type(p, false) != CS_SCAN_TYPE_FLAGS_NotType;
}

static void lang_scan_explicitly_typed_lambda_identifier(void *data) {
    CsParser *p = ((CsParser *)data);
    if (cs_lang_is_true_identifier(p))
        cs_base_eat_token(p);
    else
        cs_lang_create_missing_identifier_token();
}

bool cs_lang_scan_explicitly_typed_lambda(CsParser *self, CsPrecedence precedence) {
    if (precedence > CS_PRECEDENCE_Lambda) return false;
    static const CsLambdaScanOps ops = {
        lang_scan_explicitly_typed_lambda_attributes,
        lang_scan_explicitly_typed_lambda_modifiers,
        lang_scan_explicitly_typed_lambda_type,
        lang_scan_explicitly_typed_lambda_identifier,
    };
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, true);
    {
        bool return_value = cs_expression_scan_typed_lambda(self, cs_lang_using_parser_ops(), &ops);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static bool lang_parse_cast_or_paren_expression_or_tuple_cast(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_scan_cast(p, false, false) && !cs_lang_is_current_token_query_keyword_in_query(p);
}

static void lang_parse_cast_or_paren_expression_or_tuple_rewind(void *data) {
    cs_checkpoint_reset(((CsDisposableResetPoint *)data));
}

static CsGreenNode *lang_parse_cast_or_paren_expression_or_tuple_type(void *data) {
    return cs_lang_parse_type(((CsParser *)data), CS_PARSE_TYPE_MODE_Normal);
}

static CsGreenNode *lang_parse_cast_or_paren_expression_or_tuple_cast_operand(void *data) {
    return cs_lang_parse_sub_expression(((CsParser *)data), CS_PRECEDENCE_Cast);
}

static CsGreenNode *lang_parse_cast_or_paren_expression_or_tuple_element(void *data, bool first) {
    return cs_lang_parse_expression_or_declaration(
        ((CsParser *)data),
        first ? CS_PARSE_TYPE_MODE_FirstElementOfPossibleTupleLiteral : CS_PARSE_TYPE_MODE_AfterTupleComma, true);
}

static CsGreenNode *lang_parse_cast_or_paren_expression_or_tuple_recover(void *data, CsGreenNode *expression) {
    return cs_lang_parse_errant_expression_when_no_close_paren_token(((CsParser *)data), expression);
}

static CsGreenNode *lang_parse_cast_or_paren_expression_or_tuple_missing_element(void *data) {
    CsParser *p = ((CsParser *)data);
    return cs_base_add_error(p, cs_lang_create_missing_identifier_name(p), CS_ERROR_ERR_TupleTooFewElements);
}

CsGreenNode *cs_lang_parse_cast_or_paren_expression_or_tuple(CsParser *self) {
    static const CsParenExpressionOps ops = {
        lang_parse_cast_or_paren_expression_or_tuple_cast,
        lang_parse_cast_or_paren_expression_or_tuple_rewind,
        lang_parse_cast_or_paren_expression_or_tuple_type,
        lang_parse_cast_or_paren_expression_or_tuple_cast_operand,
        lang_parse_cast_or_paren_expression_or_tuple_element,
        lang_parse_cast_or_paren_expression_or_tuple_recover,
        lang_parse_cast_or_paren_expression_or_tuple_missing_element,
    };
    CsDisposableResetPoint checkpoint = cs_checkpoint(self, false);
    CsSyntaxBuilder *tuple = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_expression_parenthesized(self, cs_lang_using_parser_ops(), &ops, &checkpoint,
                                                      cs_syntax_current_arena(), tuple);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, tuple);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}
