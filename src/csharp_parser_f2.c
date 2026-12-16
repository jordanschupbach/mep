// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

const CsPatternConversion *cs_lang_pattern_conversion(void) {
    static const CsPatternConversion fields = {
        ((unsigned)CS_FIELD_Expression),    ((unsigned)CS_FIELD_Type),  ((unsigned)CS_FIELD_UnderscoreToken),
        ((unsigned)CS_FIELD_OperatorToken), ((unsigned)CS_FIELD_Name),  ((unsigned)CS_FIELD_Left),
        ((unsigned)CS_FIELD_DotToken),      ((unsigned)CS_FIELD_Right), cs_base_convert_to_identifier,
    };
    return &fields;
}

CsGreenNode *cs_lang_parse_type_or_pattern_for_is_operator(CsParser *self) {
    return cs_pattern_as_type(
        cs_lang_parse_pattern(self, cs_lang_get_precedence(CS_SYNTAX_KIND_IsPatternExpression), true, false),
        cs_lang_pattern_conversion());
}

bool cs_lang_convert_expression_to_type(CsParser *self, CsGreenNode *expression, CsGreenNode **type) {
    (void)self;
    return cs_pattern_expression_to_type(expression, cs_lang_pattern_conversion(), type);
}

static CsGreenNode *lang_parse_pattern_primary(void *data, CsExpressionPrecedence precedence, bool afterIs,
                                               bool switchArm) {
    return cs_lang_parse_primary_pattern(((CsParser *)data), ((CsPrecedence)precedence), afterIs, switchArm);
}

static CsGreenNode *lang_parse_pattern_invalid_operator(void *data, CsGreenNode *token, bool inequality) {
    return cs_base_add_error(((CsParser *)data), token,
                             inequality ? CS_ERROR_ERR_InequalityOperatorInPatternNotSupported
                                        : CS_ERROR_ERR_EqualityOperatorInPatternNotSupported);
}

static CsGreenNode *lang_parse_pattern_skip_leading(void *data, CsGreenNode *pattern, CsGreenNode *skipped) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)data), pattern, skipped);
}

CsGreenNode *cs_lang_parse_pattern(CsParser *self, CsPrecedence precedence, bool afterIs, bool inSwitchArmPattern) {
    static const CsPatternOps ops = {
        lang_parse_pattern_primary,
        lang_parse_pattern_invalid_operator,
        lang_parse_pattern_skip_leading,
    };
    return cs_pattern_parse(self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(),
                            ((CsExpressionPrecedence)precedence), afterIs, inSwitchArmPattern);
}

static bool lang_looks_like_type_of_pattern_looks_like_tuple_array_type(void *data) {
    return cs_lang_looks_like_tuple_array_type(((CsParser *)data));
}

static bool lang_looks_like_type_of_pattern_is_function_pointer_start(void *data) {
    return cs_lang_is_function_pointer_start(((CsParser *)data));
}

bool cs_lang_looks_like_type_of_pattern(CsParser *self) {
    return cs_pattern_type_start(self, cs_lang_using_parser_ops(),
                                 lang_looks_like_type_of_pattern_looks_like_tuple_array_type,
                                 lang_looks_like_type_of_pattern_is_function_pointer_start);
}

static bool lang_scan_designation_is_true_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

bool cs_lang_scan_designation(CsParser *self, bool permitTuple) {
    return cs_pattern_scan_designation(self, cs_lang_using_parser_ops(), permitTuple,
                                       lang_scan_designation_is_true_identifier);
}

typedef struct {
    CsParser *parser;
    CsDisposableResetPoint checkpoint;
} LangParsePrimaryPatternContext;

static CsGreenNode *lang_parse_primary_pattern_missing(void *data) {
    return cs_lang_parse_identifier_name(((CsParser *)data), CS_ERROR_ERR_MissingPattern);
}

static CsGreenNode *lang_parse_primary_pattern_list(void *data, bool switchArm) {
    return cs_lang_parse_list_pattern(((CsParser *)data), switchArm);
}

static CsGreenNode *lang_parse_primary_pattern_range(void *data) {
    return cs_lang_eat_dot_dot_token(((CsParser *)data));
}

static bool lang_parse_primary_pattern_subpattern(void *data) {
    return cs_lang_is_possible_subpattern_element(((CsParser *)data));
}

static CsGreenNode *lang_parse_primary_pattern_pattern(void *data, CsExpressionPrecedence precedence, bool switchArm) {
    return cs_lang_parse_pattern(((CsParser *)data), ((CsPrecedence)precedence), false, switchArm);
}

static CsGreenNode *lang_parse_primary_pattern_expression(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_parse_sub_expression(((CsParser *)data), ((CsPrecedence)precedence));
}

static void lang_parse_primary_pattern_mark(void *data) {
    LangParsePrimaryPatternContext *c = ((LangParsePrimaryPatternContext *)data);
    cs_checkpoint_free(&c->checkpoint);
    c->checkpoint = cs_checkpoint(c->parser, false);
}

static void lang_parse_primary_pattern_rewind(void *data) {
    cs_checkpoint_reset(&((LangParsePrimaryPatternContext *)data)->checkpoint);
}

static CsGreenNode *lang_parse_primary_pattern_type(void *data, bool afterIs) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_looks_like_type_of_pattern(p)
               ? cs_lang_parse_type(p, afterIs ? CS_PARSE_TYPE_MODE_AfterIs : CS_PARSE_TYPE_MODE_DefinitePattern)
               : NULL;
}

static bool lang_parse_primary_pattern_type_suffix(void *data, CsExpressionPrecedence precedence) {
    return cs_lang_can_token_follow_type_in_pattern(((CsParser *)data), ((CsPrecedence)precedence));
}

static CsGreenNode *lang_parse_primary_pattern_continued(void *data, CsGreenNode *type,
                                                         CsExpressionPrecedence precedence, bool switchArm) {
    return cs_lang_parse_pattern_continued(((CsParser *)data), type, ((CsPrecedence)precedence), switchArm);
}

CsGreenNode *cs_lang_parse_primary_pattern(CsParser *self, CsPrecedence precedence, bool afterIs,
                                           bool inSwitchArmPattern) {
    LangParsePrimaryPatternContext context = {.parser = self};
    static const CsPrimaryPatternOps ops = {
        lang_parse_primary_pattern_missing,   lang_parse_primary_pattern_list,
        lang_parse_primary_pattern_range,     lang_parse_primary_pattern_subpattern,
        lang_parse_primary_pattern_pattern,   lang_parse_primary_pattern_expression,
        lang_parse_primary_pattern_mark,      lang_parse_primary_pattern_rewind,
        lang_parse_primary_pattern_type,      lang_parse_primary_pattern_type_suffix,
        lang_parse_primary_pattern_continued,
    };
    CsGreenNode *result = cs_pattern_primary(self, cs_lang_using_parser_ops(), &ops, &context,
                                             ((CsExpressionPrecedence)precedence), afterIs, inSwitchArmPattern);
    cs_checkpoint_free(&context.checkpoint);
    return result;
}

bool cs_lang_can_token_follow_type_in_pattern(CsParser *self, CsPrecedence precedence) {
    return cs_pattern_type_suffix(cs_base_current_token(self)->kind, ((CsExpressionPrecedence)precedence));
}

static bool lang_parse_pattern_continued_identifier(void *data) {
    return cs_lang_is_true_identifier(((CsParser *)data));
}

static bool lang_parse_pattern_continued_valid_designation(void *data, bool switchArm) {
    return cs_lang_is_valid_pattern_designation(((CsParser *)data), switchArm);
}

static CsGreenNode *lang_parse_pattern_continued_designation(void *data, bool tuple) {
    CsParser *p = ((CsParser *)data);
    return tuple ? cs_lang_parse_designation(p, true) : cs_lang_parse_simple_designation(p);
}

static bool lang_parse_pattern_continued_cast(void *data, bool switchArm) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    {
        bool return_value = cs_lang_scan_cast(p, true, switchArm);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

static bool lang_parse_pattern_continued_is_possible_subpattern_element(CsParser *self) {
    return cs_lang_is_possible_subpattern_element(self);
}

static CsGreenNode *lang_parse_pattern_continued_parse_subpattern_element(CsParser *self) {
    return cs_lang_parse_subpattern_element(self);
}

static CsGreenNode *lang_parse_pattern_continued_subpatterns(void *data, CsGreenNode **open) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_parse_comma_separated_syntax_list(p, open, CS_SYNTAX_KIND_CloseParenToken,
                                                     lang_parse_pattern_continued_is_possible_subpattern_element,
                                                     lang_parse_pattern_continued_parse_subpattern_element,
                                                     cs_lang_skip_bad_pattern_list_tokens, false, false, false);
}

static CsGreenNode *lang_parse_pattern_continued_property(void *data) {
    return cs_lang_parse_property_pattern_clause(((CsParser *)data));
}

static CsGreenNode *lang_parse_pattern_continued_misplaced(void *data, CsGreenNode *id) {
    return cs_base_add_error(((CsParser *)data), id, CS_ERROR_ERR_DesignatorBeforePropertyPattern);
}

static CsGreenNode *lang_parse_pattern_continued_skip_leading(void *data, CsGreenNode *node, CsGreenNode *skipped) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)data), node, skipped);
}

static CsGreenNode *lang_parse_pattern_continued_as_expression(void *data, CsGreenNode *type) {
    CsGreenNode *expression = NULL;
    return cs_lang_convert_type_to_expression(((CsParser *)data), type, &expression, false) ? expression : NULL;
}

static CsGreenNode *lang_parse_pattern_continued_expression_tail(void *data, CsGreenNode *expression,
                                                                 CsExpressionPrecedence precedence) {
    return cs_lang_parse_expression_continued(((CsParser *)data), expression, ((CsPrecedence)precedence));
}

CsGreenNode *cs_lang_parse_pattern_continued(CsParser *self, CsGreenNode *type, CsPrecedence precedence,
                                             bool inSwitchArmPattern) {
    static const CsPatternContinuationOps ops = {
        lang_parse_pattern_continued_identifier,
        lang_parse_pattern_continued_valid_designation,
        lang_parse_pattern_continued_designation,
        lang_parse_pattern_continued_cast,
        lang_parse_pattern_continued_subpatterns,
        lang_parse_pattern_continued_property,
        lang_parse_pattern_continued_misplaced,
        lang_parse_pattern_continued_skip_leading,
        lang_parse_pattern_continued_as_expression,
        lang_parse_pattern_continued_expression_tail,
        ((unsigned)CS_FIELD_Identifier),
        ((unsigned)CS_FIELD_ExpressionColon),
        ((unsigned)CS_FIELD_Pattern),
        ((unsigned)CS_FIELD_Expression),
    };
    return cs_pattern_continue(self, cs_lang_using_parser_ops(), &ops, type, ((CsExpressionPrecedence)precedence),
                               inSwitchArmPattern);
}

CsGreenNode *cs_lang_try_parse_simple_designation(CsParser *self, bool whenIsKeyword) {
    return cs_lang_is_true_identifier(self) && cs_lang_is_valid_pattern_designation(self, whenIsKeyword)
               ? cs_lang_parse_simple_designation(self)
               : NULL;
}

static bool lang_is_valid_pattern_designation_eat_token(void *data) {
    CsParser *p = ((CsParser *)data);
    CsDisposableResetPoint checkpoint = cs_checkpoint(p, true);
    cs_base_eat_token(p);
    {
        bool return_value = cs_lang_can_start_expression(p);
        cs_checkpoint_free(&checkpoint);
        return return_value;
    }
}

bool cs_lang_is_valid_pattern_designation(CsParser *self, bool inSwitchArmPattern) {
    return cs_pattern_valid_designation(self, cs_lang_using_parser_ops(), inSwitchArmPattern,
                                        lang_is_valid_pattern_designation_eat_token);
}

CsGreenNode *cs_lang_parse_expression_or_pattern_for_switch_statement(CsParser *self) {
    CsTerminatorState savedState = self->_termState;
    self->_termState |= CS_TERMINATOR_STATE_IsExpressionOrPatternInCaseLabelOfSwitchStatement;
    CsGreenNode *pattern = cs_lang_parse_pattern(self, CS_PRECEDENCE_Conditional, false, true);
    self->_termState = savedState;
    return cs_lang_convert_pattern_to_expression_if_possible(self, pattern, false);
}

CsGreenNode *cs_lang_convert_pattern_to_expression_if_possible(CsParser *self, CsGreenNode *pattern,
                                                               bool permitTypeArguments) {
    (void)self;
    return cs_pattern_as_expression(pattern, cs_lang_pattern_conversion(), permitTypeArguments);
}

bool cs_lang_convert_type_to_expression(CsParser *self, CsGreenNode *type, CsGreenNode **expr,
                                        bool permitTypeArguments) {
    (void)self;
    return cs_pattern_type_to_expression(type, cs_lang_pattern_conversion(), permitTypeArguments, expr);
}

bool cs_lang_looks_like_tuple_array_type(CsParser *self) {
    if (cs_base_current_token(self)->kind != CS_SYNTAX_KIND_OpenParenToken) return false;
    CsDisposableResetPoint _ = cs_checkpoint(self, true);
    {
        bool return_value = cs_lang_scan_type(self, true) != CS_SCAN_TYPE_FLAGS_NotType;
        cs_checkpoint_free(&_);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_property_pattern_clause(CsParser *self) {
    return cs_lang_parse_delimited_pattern(self, false, false);
}

static bool lang_parse_delimited_pattern_is_possible_subpattern_element(CsParser *self) {
    return cs_lang_is_possible_subpattern_element(self);
}

static CsGreenNode *lang_parse_delimited_pattern_parse_pattern(CsParser *self) {
    return cs_lang_parse_pattern(self, CS_PRECEDENCE_Conditional, false, false);
}

static CsGreenNode *lang_parse_delimited_pattern_parse_subpattern_element(CsParser *self) {
    return cs_lang_parse_subpattern_element(self);
}

static CsGreenNode *lang_parse_delimited_pattern_parse_comma_separated_syntax_list(void *data, CsGreenNode **open,
                                                                                   bool list) {
    CsParser *p = ((CsParser *)data);
    return cs_lang_parse_comma_separated_syntax_list(
        p, open, list ? CS_SYNTAX_KIND_CloseBracketToken : CS_SYNTAX_KIND_CloseBraceToken,
        lang_parse_delimited_pattern_is_possible_subpattern_element,
        list ? lang_parse_delimited_pattern_parse_pattern : lang_parse_delimited_pattern_parse_subpattern_element,
        cs_lang_skip_bad_pattern_list_tokens, true, false, false);
}

static CsGreenNode *lang_parse_delimited_pattern_try_parse_simple_designation(void *data, bool switchArm) {
    return cs_lang_try_parse_simple_designation(((CsParser *)data), switchArm);
}

CsGreenNode *cs_lang_parse_delimited_pattern(CsParser *self, bool list, bool switchArm) {
    return cs_pattern_delimited(self, cs_lang_using_parser_ops(), list, switchArm,
                                lang_parse_delimited_pattern_parse_comma_separated_syntax_list,
                                lang_parse_delimited_pattern_try_parse_simple_designation);
}

static CsGreenNode *lang_parse_subpattern_element_parse_pattern(void *data) {
    return cs_lang_parse_pattern(((CsParser *)data), CS_PRECEDENCE_Conditional, false, false);
}

static CsGreenNode *lang_parse_subpattern_element_convert_pattern_to_expression_if_possible(void *data,
                                                                                            CsGreenNode *pattern) {
    return cs_lang_convert_pattern_to_expression_if_possible(((CsParser *)data), pattern, true);
}

CsGreenNode *cs_lang_parse_subpattern_element(CsParser *self) {
    return cs_pattern_subpattern(self, cs_lang_using_parser_ops(), lang_parse_subpattern_element_parse_pattern,
                                 lang_parse_subpattern_element_convert_pattern_to_expression_if_possible);
}

bool cs_lang_is_possible_subpattern_element(CsParser *self) {
    return cs_lang_can_start_expression(self) || cs_pattern_subpattern_start(cs_base_current_token(self)->kind);
}

static bool lang_skip_bad_pattern_list_tokens_current_token(CsParser *p) {
    return cs_base_current_token(p)->kind != CS_SYNTAX_KIND_CommaToken && !cs_lang_is_possible_subpattern_element(p);
}

static bool lang_skip_bad_pattern_list_tokens_current_token_2(CsParser *p, CsSyntaxKind closeKind_) {
    return cs_base_current_token(p)->kind == closeKind_ ||
           cs_base_current_token(p)->kind == CS_SYNTAX_KIND_SemicolonToken;
}

CsPostSkipAction cs_lang_skip_bad_pattern_list_tokens(CsParser *self, CsGreenNode **open, CsSyntaxBuilder *list,
                                                      CsSyntaxKind expectedKind, CsSyntaxKind closeKind) {
    if (cs_pattern_list_abort(
            cs_base_current_token(self)->kind,
            ((self->_termState & CS_TERMINATOR_STATE_IsExpressionOrPatternInCaseLabelOfSwitchStatement) != 0),
            ((self->_termState & CS_TERMINATOR_STATE_IsPatternInSwitchExpressionArm) != 0)))
        return CS_POST_SKIP_ACTION_Abort;
    return cs_lang_skip_bad_separated_list_tokens_with_expected_kind(
        self, open, list, lang_skip_bad_pattern_list_tokens_current_token,
        lang_skip_bad_pattern_list_tokens_current_token_2, expectedKind, closeKind);
}

static CsGreenNode *lang_parse_switch_expression_unexpected_case(void *data, CsGreenNode *token) {
    return cs_base_add_error(((CsParser *)data), token, CS_ERROR_ERR_BadCaseInSwitchArm);
}

static CsGreenNode *lang_parse_switch_expression_pattern(void *data) {
    CsParser *p = ((CsParser *)data);
    CsTerminatorState saved_terminator = p->_termState;
    p->_termState |= CS_TERMINATOR_STATE_IsPatternInSwitchExpressionArm;
    {
        CsGreenNode *return_value = cs_lang_parse_pattern(p, CS_PRECEDENCE_Coalescing, false, true);
        p->_termState = saved_terminator;
        return return_value;
    }
}

static CsGreenNode *lang_parse_switch_expression_guard(void *data) {
    return cs_lang_parse_when_clause(((CsParser *)data), CS_PRECEDENCE_Coalescing);
}

static CsGreenNode *lang_parse_switch_expression_eat_as(void *data, CsSyntaxKind kind) {
    return cs_base_eat_token_as_kind(((CsParser *)data), kind);
}

static CsGreenNode *lang_parse_switch_expression_skip_leading(void *data, CsGreenNode *arm, CsGreenNode *token) {
    return cs_base_add_leading_skipped_syntax(((CsParser *)data), arm, token);
}

CsGreenNode *cs_lang_parse_switch_expression(CsParser *self, CsGreenNode *governingExpression,
                                             CsGreenNode *switchKeyword) {
    static const CsSwitchExpressionOps ops = {
        lang_parse_switch_expression_unexpected_case, lang_parse_switch_expression_pattern,
        lang_parse_switch_expression_guard,           lang_parse_switch_expression_eat_as,
        lang_parse_switch_expression_skip_leading,
    };
    CsSyntaxBuilder *arms = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_pattern_switch_expression(
        self, cs_lang_using_parser_ops(), &ops, cs_syntax_current_arena(), arms, governingExpression, switchKeyword);
    if (!result) abort();
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, arms);
        return return_value;
    }
}

CsGreenNode *cs_lang_parse_list_pattern(CsParser *self, bool inSwitchArmPattern) {
    return cs_lang_parse_delimited_pattern(self, true, inSwitchArmPattern);
}

CsGreenNode *cs_lang_parse_raw_string_token(CsParser *self) {
    CsGreenNode *originalToken = cs_base_eat_token(self);
    CsGreenNode *parsed = cs_lang_parse_interpolated_or_raw_string_token(self, originalToken, false);
    CsGreenNode *literal =
        cs_interpolation_raw_literal(cs_syntax_current_arena(), originalToken, parsed, ((unsigned)CS_FIELD_Contents),
                                     ((unsigned)CS_FIELD_StringStartToken), ((unsigned)CS_FIELD_TextToken));
    if (!literal) abort();
    return literal;
}

CsGreenNode *cs_lang_parse_interpolated_string_token(CsParser *self) {
    // We don't want to make the scanner stateful (between tokens) if we can possibly avoid it.
    // The approach implemented here is
    //
    // (1) Scan the whole interpolated string literal as a single token. Now the statefulness of
    // the scanner (to match { }'s) is limited to its behavior while scanning a single token.
    //
    // (2) When the parser gets such a token, here, it spins up another scanner / parser on each of
    // the holes and builds a tree for the whole thing (resulting in an InterpolatedStringExpressionSyntax).
    //
    // (3) The parser discards the original token and replaces it with this tree. (In other words,
    // it replaces one token with a different set of tokens that have already been parsed)
    //
    // (4) On an incremental change, we widen the invalidated region to include any enclosing interpolated
    // string nonterminal so that we never reuse tokens inside a changed interpolated string.
    //
    // This has the secondary advantage that it can reasonably be specified.
    //
    // The substitution will end up being invisible to external APIs and clients such as the IDE, as
    // they have no way to ask for the stream of tokens before parsing.
    CsGreenNode *originalToken = cs_base_eat_token(self);
    return cs_lang_parse_interpolated_or_raw_string_token(self, originalToken, true);
}

typedef struct {
    CsParser *parser;
    const CsInterpolations *holes;
    CsGreenText original, indentation;
    CsInterpolatedStringKind kind;
    bool interpolated, dedent;
} InterpolationContext;
static CsGreenText text_range(CsGreenText text, CsTextRange range) {
    return cs_text_slice(text, (size_t)range.start, (size_t)(range.end - range.start));
}
static CsInterpolationRange interpolation_range(void *data, size_t index) {
    InterpolationContext *c = data;
    CsInterpolation hole = c->holes->items[index];
    return (CsInterpolationRange){(size_t)hole.OpenBraceRange.start, (size_t)hole.CloseBraceRange.end};
}
static CsGreenNode *interpolation_content(void *data, CsGreenText text, bool isFirst, bool isLast) {
    InterpolationContext *c = data;
    CsGreenText indentationWhitespace = c->indentation;
    if ((!text.size)) {
        // For the raw string case, always include an InterpolatedStringText token, even if empty. This
        // allows the caller to uniformly assume there is always at least one text token that it can
        // extract data from.
        return c->interpolated
                   ? NULL
                   : cs_factory_make_InterpolatedStringText(cs_literal_token(
                         NULL, CS_TEXT(u""), CS_SYNTAX_KIND_InterpolatedStringTextToken, CS_TEXT(u""), NULL));
    }
    // If we're not dedenting then just make a standard interpolated text token.  Also, we can short-circuit
    // if the indentation whitespace is empty (nothing to dedent in that case).
    if (!c->dedent || (!indentationWhitespace.size))
        return cs_factory_make_InterpolatedStringText(
            cs_lang_make_interpolated_string_text_token(c->parser, c->kind, text));
    CsGreenText value = {0};
    CsInterpolationIndentError error = {0};
    if (!cs_interpolation_dedent(cs_syntax_current_arena(), (CsGreenText){text.data, text.size},
                                 (CsGreenText){indentationWhitespace.data, indentationWhitespace.size}, isFirst, isLast,
                                 &value, &error))
        abort();
    CsGreenNode *node = cs_factory_make_InterpolatedStringText(
        cs_literal_token(NULL, text, CS_SYNTAX_KIND_InterpolatedStringTextToken, value, NULL));
    if (!error.invalid) return node;
    const int offset = ((int)error.offset);
    const int width = ((int)error.width);
    const CsGreenDiagnostic diagnostic =
        error.different_whitespace
            ? cs_base_make_error_span(offset, width, CS_ERROR_ERR_LineContainsDifferentWhitespace,
                                      (CsErrorArgs){.items = {cs_base_arg_text(cs_lang_char_to_string(error.actual)),
                                                              cs_base_arg_text(cs_lang_char_to_string(error.expected))},
                                                    .len = 2})
            : cs_base_make_error_span(offset, width, CS_ERROR_ERR_LineDoesNotStartWithSameWhitespace, (CsErrorArgs){0});
    return cs_node_diagnostics(node, &diagnostic, 1);
}
static CsGreenNode *interpolation_hole(void *data, size_t index) {
    InterpolationContext *c = data;
    CsInterpolation hole = c->holes->items[index];
    CsGreenNode *node = cs_lang_parse_interpolation(c->original, hole, c->kind, cs_lang_is_in_async(c->parser),
                                                    cs_lang_is_in_field_keyword_context(c->parser));
    // A hole starting its own line must respect the closing delimiter's indentation.
    int pos = hole.OpenBraceRange.start;
    if (c->dedent && c->indentation.size && pos > 0 && cs_fact_is_new_line(c->original.data[pos - 1])) {
        CsGreenDiagnostic diagnostic =
            cs_base_make_error_span(0, 1, CS_ERROR_ERR_LineDoesNotStartWithSameWhitespace, (CsErrorArgs){0});
        return cs_node_diagnostics(node, &diagnostic, 1);
    }
    return node;
}
CsGreenNode *cs_lang_parse_interpolated_or_raw_string_token(CsParser *self, CsGreenNode *originalToken,
                                                            bool isInterpolatedString) {
    // The token's text is a slice of the source (or of arena text): every substring of it outlives the parse.
    CsGreenText originalText = originalToken->text;
    // compute the positions of the interpolations in the original string literal, if there was an error or not,
    // and where the open and close quotes can be found.
    CsInterpolations interpolations = {0};
    CsInterpolatedStringKind kind = CS_INTERPOLATED_STRING_KIND_Normal;
    CsGreenDiagnostic error = {0};
    CsTextRange openQuoteRange = {0};
    CsTextRange closeQuoteRange = {0};
    // rescanInterpolation
    {
        CsLexer tempLexer;
        cs_lexer_init(&tempLexer, originalText, false, false);
        CsTokenInfo info = {0};
        cs_lex_scan_interpolated_or_raw_string_literal_top(&tempLexer, &info, isInterpolatedString, &error, &kind,
                                                           &openQuoteRange, &interpolations, &closeQuoteRange);
        cs_lexer_dispose(&tempLexer);
    }
    // Only bother trying to do dedentation if we have a multiline literal without errors.  There's no point
    // trying in the presence of errors as we may not even be able to determine what the dedentation should be.
    bool needsDedentation = kind == CS_INTERPOLATED_STRING_KIND_MultiLineRaw && !error.code;

    CsGreenText indent =
        needsDedentation ? cs_interpolation_indentation(text_range(originalText, closeQuoteRange)) : (CsGreenText){0};
    InterpolationContext context = {self, &interpolations,      originalText,    indent,
                                    kind, isInterpolatedString, needsDedentation};
    static const CsInterpolationAssemblyOps ops = {
        interpolation_range,
        interpolation_content,
        interpolation_hole,
    };
    CsInterpolationKind assemblyKind = CS_INTERPOLATION_NORMAL;
    switch (kind) {
        case CS_INTERPOLATED_STRING_KIND_Normal: break;
        case CS_INTERPOLATED_STRING_KIND_Verbatim: assemblyKind = CS_INTERPOLATION_VERBATIM; break;
        case CS_INTERPOLATED_STRING_KIND_SingleLineRaw: assemblyKind = CS_INTERPOLATION_RAW; break;
        case CS_INTERPOLATED_STRING_KIND_MultiLineRaw: assemblyKind = CS_INTERPOLATION_MULTILINE_RAW; break;
    }
    CsSyntaxBuilder *builder = cs_list_acquire(&self->_pool);
    CsGreenNode *result = cs_interpolation_assemble(
        cs_syntax_current_arena(), builder, originalToken, assemblyKind,
        (CsGreenText){originalText.data, originalText.size},
        (CsInterpolationRange){((size_t)openQuoteRange.start), ((size_t)openQuoteRange.end)},
        (CsInterpolationRange){((size_t)closeQuoteRange.start), ((size_t)closeQuoteRange.end)}, interpolations.len,
        &ops, &context);
    array_free(&interpolations);
    if (!result) abort();
    if (error.code) result = cs_node_diagnostics(result, &error, 1);
    {
        CsGreenNode *return_value = result;
        cs_syntax_pool_release(&self->_pool, builder);
        return return_value;
    }
}

CsGreenText cs_lang_char_to_string(char16_t ch) {
    switch (ch) {
        case u'\t': return CS_TEXT(u"\\t");
        case u'\v': return CS_TEXT(u"\\v");
        case u'\f': return CS_TEXT(u"\\f");
        default: {
            // @$"\u{(int)ch:x4}"
            static const char16_t hex[] = u"0123456789abcdef";
            char16_t buf[6] = {u'\\', u'u'};
            for (int i = 0; i < 4; ++i)
                buf[2 + i] = hex[(ch >> (12 - 4 * i)) & 15];
            return cs_text_copy((CsGreenText){buf, 6});
        }
    }
}

CsGreenNode *cs_lang_parse_interpolation(CsGreenText text, CsInterpolation interpolation, CsInterpolatedStringKind kind,
                                         bool isInAsyncContext, bool isInFieldKeywordContext) {
    // Grab the text from after the { all the way to the start of the } (or the start of the : if present). This
    // will be used to parse out the expression of the interpolation.
    //
    // The parsing of the open brace, close brace and colon is specially handled in ParseInterpolation below.
    CsTextRange followingRange = (interpolation.ColonRange.start != interpolation.ColonRange.end)
                                     ? interpolation.ColonRange
                                     : interpolation.CloseBraceRange;
    // A slice of `text` (itself a slice of the source): stable for the tokens the temporary lexer makes.
    CsGreenText expressionText =
        text_range(text, (CsTextRange){interpolation.OpenBraceRange.end, followingRange.start});
    CsLexer tempLexer;
    cs_lexer_init(&tempLexer, expressionText, false, (interpolation.ColonRange.start != interpolation.ColonRange.end));
    // First grab any trivia right after the {, it will be trailing trivia for the { token.
    CsGreenNode *openTokenTrailingTrivia = cs_lex_lex_syntax_trailing_trivia(&tempLexer);
    // Now create a parser to actually handle the expression portion of the interpolation
    CsParser tempParser;
    cs_parser_init(&tempParser, &tempLexer, CS_LEXER_MODE_Syntax, false);
    CsParserSyntaxContextResetter _ = cs_context_save(&tempParser, isInAsyncContext, -1, isInFieldKeywordContext, -1);
    CsGreenNode *result = cs_lang_parse_interpolation_body(
        &tempParser, text, interpolation, kind,
        cs_text_token(NULL, CS_SYNTAX_KIND_OpenBraceToken, text_range(text, interpolation.OpenBraceRange),
                      text_range(text, interpolation.OpenBraceRange), openTokenTrailingTrivia));
    {
        CsGreenNode *return_value = result;
        cs_context_restore(&_);
        cs_parser_dispose(&tempParser);
        cs_lexer_dispose(&tempLexer);
        return return_value;
    }
}

typedef struct {
    CsParser *parser;
    CsInterpolatedStringKind kind;
} LangParseInterpolationBodyContext;

static CsGreenNode *lang_parse_interpolation_body_consume_unexpected(void *data, CsGreenNode *expression) {
    return cs_lang_consume_unexpected_tokens(((CsParser *)data), expression);
}

static CsGreenNode *lang_parse_interpolation_body_format(void *context, CsGreenText text) {
    LangParseInterpolationBodyContext c = (*((LangParseInterpolationBodyContext *)context));
    return cs_lang_make_interpolated_string_text_token(c.parser, c.kind, text);
}

CsGreenNode *cs_lang_parse_interpolation_body(CsParser *self, CsGreenText text, CsInterpolation interpolation,
                                              CsInterpolatedStringKind kind, CsGreenNode *openBraceToken) {
    LangParseInterpolationBodyContext context = {self, kind};
    static const CsInterpolationOps ops = {
        lang_parse_interpolation_body_consume_unexpected,
        lang_parse_interpolation_body_format,
    };
    const CsGreenText closing = text_range(text, interpolation.CloseBraceRange);
    CsInterpolationText parts = {0};
    parts.closing = closing;
    parts.has_format = (interpolation.ColonRange.start != interpolation.ColonRange.end);
    if (parts.has_format) {
        const CsGreenText colon = text_range(text, interpolation.ColonRange);
        const CsGreenText format =
            text_range(text, (CsTextRange){interpolation.ColonRange.end, interpolation.CloseBraceRange.start});
        parts.colon = colon;
        parts.format = format;
    }
    return cs_interpolation_parse(self, cs_lang_using_parser_ops(), &ops, &context, cs_syntax_current_arena(),
                                  openBraceToken, parts);
}

static CsGreenNode *lang_make_interpolated_string_text_token_text(void *unused0, CsGreenText quoted) {
    (void)unused0;
    CsLexer tempLexer;
    cs_lexer_init(&tempLexer, quoted, false, false);
    CsLexerMode mode = CS_LEXER_MODE_Syntax;
    CsGreenNode *token = cs_lex_lex_ref(&tempLexer, &mode);
    cs_lexer_dispose(&tempLexer);
    return token;
}

CsGreenNode *cs_lang_make_interpolated_string_text_token(CsParser *self, CsInterpolatedStringKind kind,
                                                         CsGreenText text) {
    (void)self;
    CsGreenNode *token =
        cs_interpolation_text_token(cs_syntax_current_arena(), (CsGreenText){text.data, text.size},
                                    ((CsInterpolationKind)kind), NULL, lang_make_interpolated_string_text_token_text);
    if (!token) abort();
    return token;
}
