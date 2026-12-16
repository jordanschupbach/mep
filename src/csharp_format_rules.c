// mep's C# formatter: the rules. A port of Roslyn's C# formatting rules
// (WrappingFormattingRule, SpacingFormattingRule, NewLineUserSettingFormattingRule,
// EndOfFileTokenFormattingRule, StructuredTriviaFormattingRule,
// IndentBlockFormattingRule, SuppressFormattingRule, AnchorIndentationFormattingRule,
// QueryExpressionFormattingRule, TokenBasedFormattingRule, DefaultOperationProvider)
// with the default options, plus FormattingHelpers and the syntax extensions
// they use. ElasticTriviaFormattingRule and IndentUserSettingsFormattingRule do
// nothing on parsed text with default options and are left out. See
// csharp_format_internal.h (Roslyn is MIT-licensed, Copyright (c) .NET
// Foundation and Contributors).

#include "csharp_format_internal.h"
#include "csharp_format_rule_facts.h"

// --- Navigation -----------------------------------------------------------------------------------

/** @brief Parent, ascending out of structured trivia (SyntaxNode.GetParent(ascendOutOfTrivia: true)). */
static const CsPositionedNode *fmt_parent_out(const CsPositionedNode *n) {
    if (!n) return NULL;
    if (n->parent) return n->parent;
    if (n->parent_trivia && n->parent_trivia->token) return n->parent_trivia->token->parent;
    return NULL;
}

/** @brief token.GetAncestor<T>(): the first ancestor (from the token's parent) of a class. */
static const CsPositionedNode *fmt_get_ancestor(CsFormatToken t, ClassBit b) {
    for (const CsPositionedNode *n = t ? t->parent : NULL; n; n = fmt_parent_out(n)) {
        if (fmt_is(n, b)) return n;
    }
    return NULL;
}

static const CsPositionedNode *fmt_get_ancestor_kind(CsFormatToken t, CsSyntaxKind k) {
    for (const CsPositionedNode *n = t ? t->parent : NULL; n; n = fmt_parent_out(n)) {
        if (cs_kind(n) == k) return n;
    }
    return NULL;
}

static bool fmt_is_last_token_of_node(CsFormatToken t, ClassBit b) {
    const CsPositionedNode *a = fmt_get_ancestor(t, b);
    return a && fmt_last_token(a, true) == t;
}

typedef struct {
    CsFormatToken open, close;
} Pair;

static bool fmt_is_valid_pair(Pair pair) {
    return !cs_is_missing(pair.open) && cs_format_delimiters_match(cs_kind(pair.open), cs_kind(pair.close));
}

static Pair fmt_get_brace_pair(const CsPositionedNode *node) {
    switch (cs_format_delimiter_source(cs_kind(node))) {
        case CS_FORMAT_INITIALIZER_BRACES: node = cs_field(node, CS_FIELD_Initializer); break;
        case CS_FORMAT_BRACES: break;
        default: return (Pair){0};
    }
    return (Pair){cs_field(node, CS_FIELD_OpenBraceToken), cs_field(node, CS_FIELD_CloseBraceToken)};
}

static Pair fmt_get_bracket_pair(const CsPositionedNode *node) {
    if (cs_format_delimiter_source(cs_kind(node)) != CS_FORMAT_BRACKETS) return (Pair){0};
    return (Pair){cs_field(node, CS_FIELD_OpenBracketToken), cs_field(node, CS_FIELD_CloseBracketToken)};
}

static bool fmt_is_embedded_statement_owner(const CsPositionedNode *n) {
    return cs_format_embedded_statement_owner(cs_kind(n));
}

static const CsPositionedNode *fmt_get_embedded_statement(const CsPositionedNode *n) {
    return fmt_is_embedded_statement_owner(n) ? cs_field(n, CS_FIELD_Statement) : NULL;
}

static bool fmt_is_lambda_body_block(const CsPositionedNode *n) {
    return cs_format_lambda_body(cs_kind(n), cs_kind(fmt_parent(n)));
}

static bool fmt_is_anonymous_method_block(const CsPositionedNode *n) {
    return cs_format_anonymous_method_body(cs_kind(n), cs_kind(fmt_parent(n)));
}

static bool fmt_is_any_argument_list(const CsPositionedNode *n) {
    return cs_format_argument_list(cs_kind(n));
}

static bool fmt_are_on_same_line(CsFormatToken prev, CsFormatToken cur) {
    {
        CsPositionedTriviaRange range_t = prev->trailing;
        for (size_t t_i = 0; t_i < range_t.count; ++t_i) {
            const CsPositionedTrivia *t = &range_t.items[t_i];
            {
                if (t->green->kind == CS_SYNTAX_KIND_EndOfLineTrivia) return false;
            }
        }
    }
    {
        CsPositionedTriviaRange range_t = cur->leading;
        for (size_t t_i = 0; t_i < range_t.count; ++t_i) {
            const CsPositionedTrivia *t = &range_t.items[t_i];
            {
                if (t->green->kind == CS_SYNTAX_KIND_EndOfLineTrivia) return false;
            }
        }
    }
    return true;
}

// --- FormattingHelpers -----------------------------------------------------------------------------

static bool fmt_is_open_paren_in_parameter_list(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_OpenParenToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParameterList);
}
static bool fmt_is_close_paren_in_parameter_list(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CloseParenToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParameterList);
}
static bool fmt_is_open_paren_in_parameter_list_of_a_conversion_operator_declaration(CsFormatToken t) {
    return fmt_is_open_paren_in_parameter_list(t) &&
           fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_ConversionOperatorDeclaration);
}
static bool fmt_is_open_paren_in_parameter_list_of_a_operation_declaration(CsFormatToken t) {
    return fmt_is_open_paren_in_parameter_list(t) &&
           fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_OperatorDeclaration);
}
static bool fmt_is_open_paren_in_parameter_list_of_parenthesized_lambda_expression(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_OpenParenToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParameterList) &&
           fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_ParenthesizedLambdaExpression);
}

static bool fmt_is_token_in_argument_list_or_positional_pattern(CsFormatToken t) {
    CsSyntaxKind pk = cs_kind(fmt_parent(t));
    if (pk == CS_SYNTAX_KIND_ArgumentList || pk == CS_SYNTAX_KIND_AttributeArgumentList) return true;
    if (pk == CS_SYNTAX_KIND_PositionalPatternClause &&
        fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_RecursivePattern)) {
        return fmt_first_token(fmt_parent(fmt_parent(t)), false) != t;
    }
    return false;
}
static bool fmt_is_open_paren_in_argument_list_or_positional_pattern(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_OpenParenToken && fmt_is_token_in_argument_list_or_positional_pattern(t);
}
static bool fmt_is_close_paren_in_argument_list_or_positional_pattern(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CloseParenToken && fmt_is_token_in_argument_list_or_positional_pattern(t);
}

static bool fmt_is_colon_in_type_base_list(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_ColonToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_BaseList);
}
static bool fmt_is_comma_in_argument_or_parameter_list(CsFormatToken t) {
    CsSyntaxKind pk = cs_kind(fmt_parent(t));
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken &&
           (fmt_is_any_argument_list(fmt_parent(t)) || pk == CS_SYNTAX_KIND_ParameterList ||
            pk == CS_SYNTAX_KIND_FunctionPointerParameterList);
}

static bool fmt_is_semicolon_in_for_statement(CsFormatToken t) {
    if (cs_kind(t) != CS_SYNTAX_KIND_SemicolonToken || !fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ForStatement))
        return false;
    return cs_field(fmt_parent(t), CS_FIELD_FirstSemicolonToken) == t ||
           cs_field(fmt_parent(t), CS_FIELD_SecondSemicolonToken) == t;
}

static bool fmt_is_close_brace_of_expression(CsFormatToken t) {
    if (cs_kind(t) != CS_SYNTAX_KIND_CloseBraceToken) return false;
    return fmt_is(fmt_parent(t), kExpression) || fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_PropertyPatternClause);
}

static bool fmt_is_comma_in_any_arguments_list(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken && fmt_is_any_argument_list(fmt_parent(t));
}
static bool fmt_is_comma_in_variable_declaration(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_VariableDeclaration);
}
static bool fmt_is_close_paren_of_parenthesized_expression(CsFormatToken t) {
    return fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParenthesizedExpression) &&
           cs_field(fmt_parent(t), CS_FIELD_CloseParenToken) == t;
}

static bool fmt_is_paren_in_argument_list(CsFormatToken t) {
    const CsPositionedNode *p = fmt_parent(t);
    switch (cs_kind(p)) {
        case CS_SYNTAX_KIND_SizeOfExpression:
        case CS_SYNTAX_KIND_TypeOfExpression:
        case CS_SYNTAX_KIND_CheckedExpression:
        case CS_SYNTAX_KIND_UncheckedExpression:
        case CS_SYNTAX_KIND_DefaultExpression:
        case CS_SYNTAX_KIND_MakeRefExpression:
        case CS_SYNTAX_KIND_RefTypeExpression:
        case CS_SYNTAX_KIND_RefValueExpression:
        case CS_SYNTAX_KIND_ArgumentList:
        case CS_SYNTAX_KIND_AttributeArgumentList:
            return cs_field(p, CS_FIELD_OpenParenToken) == t || cs_field(p, CS_FIELD_CloseParenToken) == t;
        default: return false;
    }
}

static bool fmt_is_equals_token_in_auto_property_initializers(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_EqualsToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_EqualsValueClause) &&
           fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_PropertyDeclaration);
}

static bool fmt_is_close_paren_in_statement(CsFormatToken t) {
    const CsPositionedNode *s = fmt_parent(t);
    if (!fmt_is(s, kStatement)) return false;
    switch (cs_kind(s)) {
        case CS_SYNTAX_KIND_IfStatement:
        case CS_SYNTAX_KIND_SwitchStatement:
        case CS_SYNTAX_KIND_WhileStatement:
        case CS_SYNTAX_KIND_DoStatement:
        case CS_SYNTAX_KIND_ForStatement:
        case CS_SYNTAX_KIND_ForEachStatement:
        case CS_SYNTAX_KIND_ForEachVariableStatement:
        case CS_SYNTAX_KIND_LockStatement:
        case CS_SYNTAX_KIND_UsingStatement:
        case CS_SYNTAX_KIND_FixedStatement: return cs_field(s, CS_FIELD_CloseParenToken) == t;
        default: return false;
    }
}

static bool fmt_is_dot_in_member_access(CsFormatToken t) {
    const CsPositionedNode *p = fmt_parent(t);
    if (!p || (cs_kind(p) != CS_SYNTAX_KIND_SimpleMemberAccessExpression &&
               cs_kind(p) != CS_SYNTAX_KIND_PointerMemberAccessExpression)) {
        return false;
    }
    return cs_kind(t) == CS_SYNTAX_KIND_DotToken && cs_field(p, CS_FIELD_OperatorToken) == t;
}

static bool fmt_is_dot_in_member_access_or_qualified_name(CsFormatToken t) {
    return fmt_is_dot_in_member_access(t) ||
           (cs_kind(t) == CS_SYNTAX_KIND_DotToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_QualifiedName));
}

static bool fmt_is_comma_in_initializer_expression(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken &&
           (fmt_is(fmt_parent(t), kInitializerExpression) ||
            fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_AnonymousObjectCreationExpression));
}
static bool fmt_is_colon_in_case_pattern_switch_label(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_ColonToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_CasePatternSwitchLabel);
}
static bool fmt_is_colon_in_switch_expression_arm(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_ColonToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_SwitchExpressionArm);
}
static bool fmt_is_nested_query_expression(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_InKeyword && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_FromClause) &&
           fmt_is_kind(cs_field(fmt_parent(t), CS_FIELD_Expression), CS_SYNTAX_KIND_QueryExpression);
}
static bool fmt_is_first_from_keyword_in_expression(CsFormatToken t) {
    if (cs_kind(t) != CS_SYNTAX_KIND_FromKeyword) return false;
    const CsPositionedNode *q = fmt_parent(fmt_parent(t));
    return fmt_is_kind(q, CS_SYNTAX_KIND_QueryExpression) && fmt_first_token(q, false) == t;
}

static bool fmt_is_initializer_for_object_or_anonymous_object_creation_expression(const CsPositionedNode *n) {
    if (fmt_is(n, kInitializerExpression)) {
        const CsPositionedNode *parent = fmt_parent(n);
        if (fmt_is_kind(parent, CS_SYNTAX_KIND_AnonymousObjectCreationExpression)) return true;
        if (fmt_is(parent, kBaseObjectCreationExpression)) {
            CsPositionedChildren exprs = fmt_items(n, CS_FIELD_Expressions);
            if ((!exprs.count)) return true;
            if (cs_kind(exprs.items[0]) == CS_SYNTAX_KIND_SimpleAssignmentExpression) return true;
        }
        return false;
    }
    if (fmt_is_kind(n, CS_SYNTAX_KIND_AnonymousObjectMemberDeclarator))
        return fmt_is_parent_kind(n, CS_SYNTAX_KIND_AnonymousObjectCreationExpression);
    return false;
}

static bool fmt_is_initializer_for_array_or_collection_creation_expression(const CsPositionedNode *n) {
    if (fmt_is(n, kInitializerExpression)) {
        const CsPositionedNode *parent = fmt_parent(n);
        CsSyntaxKind pk = cs_kind(parent);
        if (pk == CS_SYNTAX_KIND_ArrayCreationExpression || pk == CS_SYNTAX_KIND_ImplicitArrayCreationExpression ||
            pk == CS_SYNTAX_KIND_StackAllocArrayCreationExpression ||
            pk == CS_SYNTAX_KIND_ImplicitStackAllocArrayCreationExpression || pk == CS_SYNTAX_KIND_EqualsValueClause ||
            pk == CS_SYNTAX_KIND_SimpleAssignmentExpression) {
            return true;
        }
        if (fmt_is(parent, kBaseObjectCreationExpression))
            return !fmt_is_initializer_for_object_or_anonymous_object_creation_expression(n);
        return false;
    }
    if (fmt_is_kind(n, CS_SYNTAX_KIND_AnonymousObjectMemberDeclarator)) {
        const CsPositionedNode *parent = fmt_parent(n);
        CsSyntaxKind pk = cs_kind(parent);
        return pk == CS_SYNTAX_KIND_ArrayCreationExpression || pk == CS_SYNTAX_KIND_ImplicitArrayCreationExpression ||
               pk == CS_SYNTAX_KIND_EqualsValueClause || fmt_is(parent, kBaseObjectCreationExpression) ||
               pk == CS_SYNTAX_KIND_SimpleAssignmentExpression;
    }
    return false;
}

static CsPositionedChildren fmt_get_attributes(const CsPositionedNode *member) {
    return fmt_items(member, CS_FIELD_AttributeLists);
}

/** @brief GetFirstAndLastMemberDeclarationTokensAfterAttributes. */
static Pair fmt_first_and_last_member_tokens_after_attributes(const CsFormatTree *tree,
                                                              const CsPositionedNode *member) {
    CsPositionedChildren attrs = fmt_get_attributes(member);
    if ((!attrs.count)) return (Pair){fmt_first_token(member, true), fmt_last_token(member, true)};
    CsFormatToken last = fmt_last_token(member, true);
    CsFormatToken last_attr = fmt_last_token(attrs.items[attrs.count - 1], true);
    if (last_attr == last) return (Pair){0};
    return (Pair){fmt_step(tree, last_attr, 1, true), last};
}

static bool fmt_is_open_paren_in_var_deconstruction_declaration(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_OpenParenToken &&
           fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParenthesizedVariableDesignation) &&
           fmt_is_parent_kind(fmt_parent(t), CS_SYNTAX_KIND_DeclarationExpression);
}

static bool fmt_is_comma_in_tuple_expression(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_TupleExpression);
}
static bool fmt_is_comma_in_tuple_type(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_TupleType);
}
static bool fmt_is_comma_in_parenthesized_variable_designation(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken &&
           fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ParenthesizedVariableDesignation);
}
static bool fmt_is_comma_in_collection_expression(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_CommaToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_CollectionExpression);
}
static bool fmt_is_open_brace_or_comma_of_object_initializer(CsFormatToken t) {
    return (cs_kind(t) == CS_SYNTAX_KIND_OpenBraceToken || cs_kind(t) == CS_SYNTAX_KIND_CommaToken) &&
           fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_ObjectInitializerExpression);
}
static bool fmt_is_open_brace_of_accessor_list(CsFormatToken t) {
    return cs_kind(t) == CS_SYNTAX_KIND_OpenBraceToken && fmt_is_kind(fmt_parent(t), CS_SYNTAX_KIND_AccessorList);
}

static bool fmt_is_keyword(CsFormatToken t) {
    return cs_fact_is_keyword_kind(cs_kind(t));
}

// --- Operation factories -------------------------------------------------------------------------

/** @brief CommonFormattingHelpers.GetSpanIncludingTrailingAndLeadingTriviaOfAdjacentTokens. */
static CsTextSpan fmt_adjacent_span(const CsFormatTree *tree, CsFormatToken start, CsFormatToken end) {
    int s;
    CsFormatToken prev = fmt_step(tree, start, -1, false);
    if (prev) {
        s = cs_span(prev).end;
    } else {
        int forward = cs_full_span(start).start;
        if (forward <= 0) {
            s = 0;
        } else {
            CsFormatToken t = cs_find_token(tree->syntax, forward + 1, false);
            s = t ? cs_span(t).end : forward;
        }
    }
    int e;
    CsFormatToken next = fmt_step(tree, end, 1, false);
    e = next ? fmt_span_start(next) : cs_full_span(end).end;
    return fmt_from_bounds(s, e);
}

static void fmt_add_indent(const CsFormatTree *tree, CsIndents *list, CsFormatToken start, CsFormatToken end, int delta,
                           int option) {
    if (!start || !end) return;
    CsFormatIndent op = {0};
    op.span = fmt_adjacent_span(tree, start, end);
    op.option = option;
    op.start_token = start;
    op.end_token = end;
    op.delta = delta;
    array_push(list, op);
}

static void fmt_add_indent_span(CsIndents *list, CsFormatToken start, CsFormatToken end, CsTextSpan span, int delta,
                                int option) {
    if (!start || !end) return;
    CsFormatIndent op = {0};
    op.span = span;
    op.option = option;
    op.start_token = start;
    op.end_token = end;
    op.delta = delta;
    array_push(list, op);
}

static void fmt_add_relative(const CsFormatTree *tree, CsIndents *list, CsFormatToken base, CsFormatToken start,
                             CsFormatToken end, int delta, int option) {
    if (!start || !end || !base) return;
    CsFormatIndent op = {0};
    op.base_token = base;
    op.span = fmt_adjacent_span(tree, start, end);
    op.option = option;
    op.start_token = start;
    op.end_token = end;
    op.is_relative = true;
    op.delta = delta;
    if (cs_span(base).end > op.span.start) return; // Roslyn's contract would throw
    array_push(list, op);
}

static void fmt_add_suppress(CsSuppressions *list, CsFormatToken start, CsFormatToken end, int option) {
    if (!start || !end) return;
    array_push(list,
               ((CsFormatSuppress){fmt_from_bounds(fmt_span_start(start), cs_span(end).end), option, start, end}));
}

static void fmt_add_suppress_wrapping_if_on_single_line(CsSuppressions *list, CsFormatToken start, CsFormatToken end,
                                                        int extra) {
    fmt_add_suppress(list, start, end, CS_FORMAT_NO_WRAP_SINGLE | extra);
}

static void fmt_add_suppress_all_if_on_multiple_line(CsSuppressions *list, CsFormatToken start, CsFormatToken end) {
    fmt_add_suppress(list, start, end, CS_FORMAT_NO_SPACE_MULTIPLE | CS_FORMAT_NO_WRAP);
}

static void fmt_add_anchor(CsAnchors *list, CsFormatToken anchor, CsFormatToken end) {
    if (!anchor || !end) return;
    array_push(list, ((CsFormatAnchor){anchor, fmt_from_bounds(cs_span(anchor).end, cs_span(end).end), end}));
}

static void fmt_add_anchor_node(CsAnchors *list, const CsPositionedNode *n) {
    fmt_add_anchor(list, fmt_first_token(n, true), fmt_last_token(n, true));
}

/** @brief BaseFormattingRule.AddBraceSuppressOperations. */
static void fmt_add_brace_suppress_operations(const CsFormatTree *tree, CsSuppressions *list,
                                              const CsPositionedNode *node) {
    Pair braces = fmt_get_brace_pair(node);
    if (!fmt_is_valid_pair(braces)) return;
    CsFormatToken first = fmt_first_token(node, true);
    if (fmt_is(node, kMemberDeclaration)) first = fmt_first_and_last_member_tokens_after_attributes(tree, node).open;
    if (fmt_is_lambda_body_block(node)) {
        first = fmt_first_token(fmt_parent(node), true);
    } else if (fmt_is_kind(node, CS_SYNTAX_KIND_PropertyPatternClause)) {
        first = fmt_step(tree, first, -1, false);
    }
    fmt_add_suppress_wrapping_if_on_single_line(list, first, braces.close, 0);
    fmt_add_suppress_wrapping_if_on_single_line(list, braces.open, braces.close, 0);
}

static void fmt_add_statement_except_block_suppress_operations(CsSuppressions *list, const CsPositionedNode *node) {
    if (!fmt_is(node, kStatement) || cs_kind(node) == CS_SYNTAX_KIND_Block) return;
    fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, true), fmt_last_token(node, true), 0);
}

// --- QueryExpressionFormattingRule ---------------------------------------------------------------

static void fmt_query_suppress(CsSuppressions *list, const CsPositionedNode *node) {
    if (fmt_is_kind(node, CS_SYNTAX_KIND_QueryExpression)) {
        fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, true), fmt_last_token(node, true), 0);
    }
}

static void fmt_query_from_clause_indent(const CsFormatTree *tree, CsIndents *list, const CsPositionedNode *from) {
    if (cs_is_missing(cs_field(from, CS_FIELD_InKeyword))) return;
    const CsPositionedNode *expr = cs_field(from, CS_FIELD_Expression);
    fmt_add_relative(tree, list, cs_field(from, CS_FIELD_FromKeyword), fmt_first_token(expr, true),
                     fmt_last_token(expr, true), 1, 4);
}

static void fmt_query_indent(const CsFormatTree *tree, CsIndents *list, const CsPositionedNode *node) {
    if (!fmt_is_kind(node, CS_SYNTAX_KIND_QueryExpression)) return;
    const CsPositionedNode *from = cs_field(node, CS_FIELD_FromClause);
    fmt_query_from_clause_indent(tree, list, from);
    const CsPositionedNode *body = cs_field(node, CS_FIELD_Body);
    {
        CsPositionedChildren range_clause = fmt_items(body, CS_FIELD_Clauses);
        for (size_t clause_i = 0; clause_i < range_clause.count; ++clause_i) {
            CsFormatToken clause = range_clause.items[clause_i];
            {
                if (cs_kind(clause) == CS_SYNTAX_KIND_FromClause) fmt_query_from_clause_indent(tree, list, clause);
            }
        }
    }
    CsFormatToken base = fmt_first_token(node, true);
    CsFormatToken end = fmt_last_token(node, true);
    if (!cs_is_missing(base) && base != end) {
        CsFormatToken last = fmt_last_token(cs_field(from, CS_FIELD_Expression), true);
        CsFormatToken start = cs_is_missing(last) ? fmt_step(tree, base, 1, true) : fmt_first_token(body, true);
        fmt_add_relative(tree, list, base, start, end, 0, 4);
    }
}

static void fmt_query_anchor(CsAnchors *list, const CsPositionedNode *node) {
    if (fmt_is(node, kQueryClause) || fmt_is(node, kSelectOrGroupClause)) {
        fmt_add_anchor(list, fmt_first_token(node, true), fmt_last_token(node, true));
    } else if (fmt_is_kind(node, CS_SYNTAX_KIND_QueryContinuation)) {
        fmt_add_anchor(list, cs_field(node, CS_FIELD_IntoKeyword), fmt_last_token(node, true));
    }
}

// --- SuppressFormattingRule ----------------------------------------------------------------------

static bool fmt_is_format_directive(const CsFormatTree *tree, const CsPositionedNode *d,
                                    CsSyntaxKind disable_or_restore) {
    if (!fmt_is_kind(d, CS_SYNTAX_KIND_PragmaWarningDirectiveTrivia)) return false;
    if (cs_kind(cs_field(d, CS_FIELD_DisableOrRestoreKeyword)) != disable_or_restore) return false;
    {
        CsPositionedChildren range_code = fmt_items(d, CS_FIELD_ErrorCodes);
        for (size_t code_i = 0; code_i < range_code.count; ++code_i) {
            CsFormatToken code = range_code.items[code_i];
            {
                if (cs_kind(code) != CS_SYNTAX_KIND_IdentifierName) continue;
                CsFormatToken id = cs_field(code, CS_FIELD_Identifier);
                CsGreenText v = id ? id->green->value_text : (CsGreenText){0};
                (void)tree;
                if (cs_text_equal(v, CS_TEXT(u"format")) || cs_text_equal(v, CS_TEXT(u"IDE0055"))) return true;
            }
        }
    }
    return false;
}

static void fmt_process(const CsFormatTree *tree, CsSuppressions *list, CsPositionedTriviaRange trivia) {
    {
        CsPositionedTriviaRange range_t = trivia;
        for (size_t t_i = 0; t_i < range_t.count; ++t_i) {
            const CsPositionedTrivia *t = &range_t.items[t_i];
            {
                if (!t->structure || !fmt_is_format_directive(tree, t->structure, CS_SYNTAX_KIND_DisableKeyword))
                    continue;
                CsFormatToken start = fmt_last_token(t->structure, true);
                // GetNextDirective: the next directive in the file that restores formatting.
                CsFormatToken end = NULL;
                bool after = false;
                {
                    CsPositionedChildren range_tok = tree->tokens;
                    for (size_t tok_i = 0; tok_i < range_tok.count; ++tok_i) {
                        CsFormatToken tok = range_tok.items[tok_i];
                        {
                            {
                                CsPositionedTriviaRange range_x = tok->leading;
                                for (size_t x_i = 0; x_i < range_x.count; ++x_i) {
                                    const CsPositionedTrivia *x = &range_x.items[x_i];
                                    {
                                        if (x == t) {
                                            after = true;
                                            continue;
                                        }
                                        if (after && x->structure && cs_node_directive(x->green) &&
                                            fmt_is_format_directive(tree, x->structure,
                                                                    CS_SYNTAX_KIND_RestoreKeyword)) {
                                            end = fmt_first_token(x->structure, true);
                                            break;
                                        }
                                    }
                                }
                            }
                            if (end) break;
                            {
                                CsPositionedTriviaRange range_x = tok->trailing;
                                for (size_t x_i = 0; x_i < range_x.count; ++x_i) {
                                    const CsPositionedTrivia *x = &range_x.items[x_i];
                                    {
                                        if (x == t) after = true;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!end) end = tree->tokens.items[tree->tokens.count - 1];
                array_push(list, ((CsFormatSuppress){fmt_from_bounds(cs_span(start).end, fmt_span_start(end)),
                                                     CS_FORMAT_DISABLE, start, end}));
            }
        }
    }
}

static void fmt_add_format_suppress_operations(const CsFormatTree *tree, CsSuppressions *list,
                                               const CsPositionedNode *node) {
    if (!((node->green->flags & CS_GREEN_DIRECTIVES) != 0)) return;
    {
        CsPositionedChildren range_child = node->children;
        for (size_t child_i = 0; child_i < range_child.count; ++child_i) {
            CsFormatToken child = range_child.items[child_i];
            {
                if (!cs_is_token(child)) continue;

                fmt_process(tree, list, child->leading);
                fmt_process(tree, list, child->trailing);
            }
        }
    }
}

static void fmt_add_initializer_suppress_items(CsSuppressions *list, const CsPositionedNode *parent,
                                               CsPositionedChildren items) {
    fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(parent, true), fmt_last_token(parent, true), 0);
    {
        CsPositionedChildren range_item = items;
        for (size_t item_i = 0; item_i < range_item.count; ++item_i) {
            CsFormatToken item = range_item.items[item_i];
            {
                CsFormatToken first = fmt_first_token(item, true);
                CsFormatToken last = fmt_last_token(item, true);
                if (first != last) fmt_add_suppress_wrapping_if_on_single_line(list, first, last, 0);
            }
        }
    }
}

static void fmt_add_initializer_suppress_operations(const CsFormatTree *tree, CsSuppressions *list,
                                                    const CsPositionedNode *node) {
    if (fmt_is_initializer_for_array_or_collection_creation_expression(node)) {
        fmt_add_suppress_all_if_on_multiple_line(list,
                                                 fmt_step(tree, cs_field(node, CS_FIELD_OpenBraceToken), -1, true),
                                                 cs_field(node, CS_FIELD_CloseBraceToken));
        return;
    }
    if (fmt_is_kind(node, CS_SYNTAX_KIND_CollectionExpression)) {
        fmt_add_suppress_all_if_on_multiple_line(list, cs_field(node, CS_FIELD_OpenBracketToken),
                                                 cs_field(node, CS_FIELD_CloseBracketToken));
        return;
    }
    const CsPositionedNode *initializer = NULL;
    CsSyntaxKind k = cs_kind(node);
    if (k == CS_SYNTAX_KIND_ObjectCreationExpression || k == CS_SYNTAX_KIND_ArrayCreationExpression ||
        k == CS_SYNTAX_KIND_ImplicitArrayCreationExpression) {
        initializer = cs_field(node, CS_FIELD_Initializer);
    }
    if (initializer && fmt_parent(initializer)) {
        fmt_add_initializer_suppress_items(list, fmt_parent(initializer), fmt_items(initializer, CS_FIELD_Expressions));
        return;
    }
    if (k == CS_SYNTAX_KIND_AnonymousObjectCreationExpression) {
        fmt_add_initializer_suppress_items(list, node, fmt_items(node, CS_FIELD_Initializers));
    }
}

static void fmt_add_specific_nodes_suppress_operations(const CsFormatTree *tree, CsSuppressions *list,
                                                       const CsPositionedNode *node) {
    CsSyntaxKind k = cs_kind(node);
    if (k == CS_SYNTAX_KIND_IfStatement) {
        fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(node, CS_FIELD_IfKeyword),
                                                    fmt_last_token(cs_field(node, CS_FIELD_Statement), true), 0);
        const CsPositionedNode *els = cs_field(node, CS_FIELD_Else);
        if (els) {
            fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(els, CS_FIELD_ElseKeyword),
                                                        fmt_last_token(cs_field(els, CS_FIELD_Statement), true), 0);
        }
        return;
    }
    if (k == CS_SYNTAX_KIND_RecursivePattern) {
        const CsPositionedNode *positional = cs_field(node, CS_FIELD_PositionalPatternClause);
        const CsPositionedNode *property = cs_field(node, CS_FIELD_PropertyPatternClause);
        if (positional) {
            CsFormatToken open = cs_field(positional, CS_FIELD_OpenParenToken);
            CsFormatToken close = cs_field(positional, CS_FIELD_CloseParenToken);
            fmt_add_suppress_wrapping_if_on_single_line(list, open, close, 0);
            if (property) fmt_add_suppress_wrapping_if_on_single_line(list, open, fmt_last_token(property, false), 0);
        } else if (property) {
            fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(property, CS_FIELD_OpenBraceToken),
                                                        cs_field(property, CS_FIELD_CloseBraceToken), 0);
        }
        return;
    }
    if (k == CS_SYNTAX_KIND_SwitchExpressionArm || k == CS_SYNTAX_KIND_SwitchExpression ||
        k == CS_SYNTAX_KIND_CasePatternSwitchLabel) {
        fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, false), fmt_last_token(node, false), 0);
        return;
    }
    if (k == CS_SYNTAX_KIND_IsPatternExpression) {
        fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, false), fmt_last_token(node, false), 0);
        const CsPositionedNode *pattern = cs_field(node, CS_FIELD_Pattern);
        if (fmt_is_kind(pattern, CS_SYNTAX_KIND_RecursivePattern)) {
            const CsPositionedNode *ppc = cs_field(pattern, CS_FIELD_PropertyPatternClause);
            if (ppc)
                fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(node, CS_FIELD_IsKeyword),
                                                            fmt_last_token(ppc, false), 0);
        }
        return;
    }
    if (k == CS_SYNTAX_KIND_BaseConstructorInitializer || k == CS_SYNTAX_KIND_ThisConstructorInitializer) {
        const CsPositionedNode *ctor = fmt_parent(node);
        if (fmt_is_kind(ctor, CS_SYNTAX_KIND_ConstructorDeclaration)) {
            const CsPositionedNode *body = cs_field(ctor, CS_FIELD_Body);
            if (body)
                fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(node, CS_FIELD_ColonToken),
                                                            cs_field(body, CS_FIELD_CloseBraceToken), 0);
        }
        return;
    }
    if (k == CS_SYNTAX_KIND_DoStatement) {
        fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, true),
                                                    fmt_last_token(cs_field(node, CS_FIELD_Statement), true), 0);
        return;
    }
    if (fmt_is(node, kMemberDeclaration)) {
        Pair p = fmt_first_and_last_member_tokens_after_attributes(tree, node);
        fmt_add_suppress_wrapping_if_on_single_line(list, p.open, p.close, 0);
        CsPositionedChildren attributes = fmt_get_attributes(node);
        CsFormatToken end = fmt_last_token(node, true);
        {
            CsPositionedChildren range_a = attributes;
            for (size_t a_i = 0; a_i < range_a.count; ++a_i) {
                CsFormatToken a = range_a.items[a_i];
                fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(a, true), end, 0);
            }
        }
        if (k == CS_SYNTAX_KIND_PropertyDeclaration && cs_field(node, CS_FIELD_Initializer) &&
            cs_field(node, CS_FIELD_AccessorList)) {
            fmt_add_suppress_wrapping_if_on_single_line(
                list, p.open, fmt_last_token(cs_field(node, CS_FIELD_AccessorList), false), 0);
        }
        return;
    }
    if (fmt_is(node, kAccessorDeclaration)) {
        fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(node, CS_FIELD_Keyword), fmt_last_token(node, true),
                                                    0);
        return;
    }
    if (k == CS_SYNTAX_KIND_SwitchSection) {
        CsPositionedChildren labels = fmt_items(node, CS_FIELD_Labels);
        if (labels.count < 2) {
            fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, true), fmt_last_token(node, false),
                                                        0);
        } else {
            for (size_t i = 0; i + 1 < labels.count; i++) {
                fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(labels.items[i], true),
                                                            fmt_last_token(labels.items[i], false), 0);
            }
            fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(labels.items[labels.count - 1], true),
                                                        fmt_last_token(node, false), 0);
        }
        return;
    }
    if (fmt_is(node, kAnonymousFunctionExpression) || k == CS_SYNTAX_KIND_LocalFunctionStatement) {
        fmt_add_suppress_wrapping_if_on_single_line(list, fmt_first_token(node, true), fmt_last_token(node, true),
                                                    CS_FORMAT_IGNORE_ELASTIC_WRAP);
        return;
    }
    if (k == CS_SYNTAX_KIND_Parameter) {
        CsPositionedChildren attrs = fmt_items(node, CS_FIELD_AttributeLists);
        if (!(!attrs.count))
            fmt_add_suppress_all_if_on_multiple_line(list, cs_field(attrs.items[0], CS_FIELD_OpenBracketToken),
                                                     fmt_last_token(node, false));
    }
    if (k == CS_SYNTAX_KIND_TryStatement) {
        CsFormatToken try_kw = cs_field(node, CS_FIELD_TryKeyword);
        const CsPositionedNode *block = cs_field(node, CS_FIELD_Block);
        if (!cs_is_missing(try_kw) && block && !cs_is_missing(cs_field(block, CS_FIELD_CloseBraceToken))) {
            fmt_add_suppress_wrapping_if_on_single_line(list, try_kw, cs_field(block, CS_FIELD_CloseBraceToken), 0);
        }
    }
    if (k == CS_SYNTAX_KIND_CatchClause) {
        CsFormatToken kw = cs_field(node, CS_FIELD_CatchKeyword);
        const CsPositionedNode *block = cs_field(node, CS_FIELD_Block);
        if (!cs_is_missing(kw) && block && !cs_is_missing(cs_field(block, CS_FIELD_CloseBraceToken))) {
            fmt_add_suppress_wrapping_if_on_single_line(list, kw, cs_field(block, CS_FIELD_CloseBraceToken), 0);
        }
    }
    if (k == CS_SYNTAX_KIND_FinallyClause) {
        CsFormatToken kw = cs_field(node, CS_FIELD_FinallyKeyword);
        const CsPositionedNode *block = cs_field(node, CS_FIELD_Block);
        if (!cs_is_missing(kw) && block && !cs_is_missing(cs_field(block, CS_FIELD_CloseBraceToken))) {
            fmt_add_suppress_wrapping_if_on_single_line(list, kw, cs_field(block, CS_FIELD_CloseBraceToken), 0);
        }
    }
    if (k == CS_SYNTAX_KIND_InterpolatedStringExpression) {
        fmt_add_suppress_wrapping_if_on_single_line(list, cs_field(node, CS_FIELD_StringStartToken),
                                                    cs_field(node, CS_FIELD_StringEndToken), 0);
    }
}

static void fmt_suppress_formatting_rule_ops(const CsFormatTree *tree, CsSuppressions *list,
                                             const CsPositionedNode *node) {
    fmt_add_format_suppress_operations(tree, list, node);
    fmt_add_initializer_suppress_operations(tree, list, node);
    fmt_add_brace_suppress_operations(tree, list, node);
    fmt_add_statement_except_block_suppress_operations(list, node);
    fmt_add_specific_nodes_suppress_operations(tree, list, node);
}

// --- WrappingFormattingRule ----------------------------------------------------------------------

static void fmt_wrapping_rule_ops(const CsFormatTree *tree, CsSuppressions *list, const CsPositionedNode *node) {
    fmt_add_brace_suppress_operations(tree, list, node);
    fmt_add_statement_except_block_suppress_operations(list, node);
    // AddSpecificNodesSuppressOperations / GetSpecificNodeSuppressionTokenRange.
    CsFormatToken first = NULL;
    CsFormatToken last = NULL;
    const CsPositionedNode *embedded = fmt_get_embedded_statement(node);
    if (embedded) {
        CsFormatToken first_of_embedded = fmt_first_token(embedded, true);
        first = fmt_step(tree, first_of_embedded, -1, true);
        last = cs_kind(embedded) == CS_SYNTAX_KIND_Block ? fmt_last_token(embedded, true) : first_of_embedded;
    } else if (fmt_is_kind(node, CS_SYNTAX_KIND_SwitchSection)) {
        first = fmt_first_token(node, true);
        last = fmt_last_token(node, true);
    } else if (fmt_is_kind(node, CS_SYNTAX_KIND_AnonymousMethodExpression)) {
        first = cs_field(node, CS_FIELD_DelegateKeyword);
        last = fmt_last_token(node, true);
    }
    if (first || last) fmt_add_suppress_wrapping_if_on_single_line(list, first, last, 0);
}

// --- AnchorIndentationFormattingRule -------------------------------------------------------------

static void fmt_anchor_rule_ops(CsAnchors *list, const CsPositionedNode *node) {
    CsSyntaxKind k = cs_kind(node);
    if (k == CS_SYNTAX_KIND_SimpleLambdaExpression || k == CS_SYNTAX_KIND_ParenthesizedLambdaExpression ||
        k == CS_SYNTAX_KIND_AnonymousMethodExpression) {
        fmt_add_anchor_node(list, node);
        return;
    }
    if (k == CS_SYNTAX_KIND_Block) {
        const CsPositionedNode *parent = fmt_parent(node);
        if (!parent || cs_kind(parent) == CS_SYNTAX_KIND_Block) {
            fmt_add_anchor_node(list, node);
        } else {
            fmt_add_anchor(list, fmt_first_token(parent, true), fmt_last_token(node, true));
        }
        return;
    }
    if (fmt_is(node, kStatement) || k == CS_SYNTAX_KIND_UsingDirective || k == CS_SYNTAX_KIND_NamespaceDeclaration ||
        fmt_is(node, kBaseTypeDeclaration) || fmt_is(node, kMemberDeclaration) || fmt_is(node, kAccessorDeclaration) ||
        k == CS_SYNTAX_KIND_SwitchExpressionArm) {
        fmt_add_anchor_node(list, node);
    }
}

// --- IndentBlockFormattingRule -------------------------------------------------------------------

static void fmt_set_alignment_node(const CsFormatTree *tree, CsIndents *list, const CsPositionedNode *base_node,
                                   const CsPositionedNode *body) {
    if (!base_node || !body) return;
    fmt_add_relative(tree, list, fmt_first_token(base_node, true), fmt_first_token(body, true),
                     fmt_last_token(body, true), 0, CS_FORMAT_INDENT_FIRST_ON_LINE);
}

static void fmt_set(const CsFormatTree *tree, CsIndents *list, CsFormatToken base, const CsPositionedNode *init) {
    if (!init) return;
    fmt_add_relative(tree, list, base, cs_field(init, CS_FIELD_OpenBraceToken),
                     cs_field(init, CS_FIELD_CloseBraceToken), 0, CS_FORMAT_INDENT_FIRST_ON_LINE);
}

static void fmt_add_alignment_block_operation(const CsFormatTree *tree, CsIndents *list, const CsPositionedNode *node) {
    CsSyntaxKind k = cs_kind(node);

    switch (k) {
        case CS_SYNTAX_KIND_SimpleLambdaExpression:
        case CS_SYNTAX_KIND_ParenthesizedLambdaExpression: {
            // LambdaExpressionSyntax.Body: the block, else the expression body.
            const CsPositionedNode *body = cs_field(node, CS_FIELD_Block);
            fmt_set_alignment_node(tree, list, node, body ? body : cs_field(node, CS_FIELD_ExpressionBody));
            return;
        }
        case CS_SYNTAX_KIND_AnonymousMethodExpression:
            fmt_set_alignment_node(tree, list, node, cs_field(node, CS_FIELD_Block));
            return;
        default: break;
    }
    if (fmt_is(node, kBaseObjectCreationExpression)) {
        const CsPositionedNode *init = cs_field(node, CS_FIELD_Initializer);
        if (init) fmt_set_alignment_node(tree, list, node, init);
        return;
    }
    switch (k) {
        case CS_SYNTAX_KIND_AnonymousObjectCreationExpression:
            fmt_add_relative(tree, list, cs_field(node, CS_FIELD_NewKeyword), cs_field(node, CS_FIELD_OpenBraceToken),
                             cs_field(node, CS_FIELD_CloseBraceToken), 0, CS_FORMAT_INDENT_FIRST_ON_LINE);
            return;
        case CS_SYNTAX_KIND_ArrayCreationExpression:
        case CS_SYNTAX_KIND_ImplicitArrayCreationExpression:
            fmt_set(tree, list, cs_field(node, CS_FIELD_NewKeyword), cs_field(node, CS_FIELD_Initializer));
            return;
        case CS_SYNTAX_KIND_StackAllocArrayCreationExpression:
        case CS_SYNTAX_KIND_ImplicitStackAllocArrayCreationExpression:
            fmt_set(tree, list, cs_field(node, CS_FIELD_StackAllocKeyword), cs_field(node, CS_FIELD_Initializer));
            return;
        case CS_SYNTAX_KIND_SwitchExpression:
            fmt_add_relative(tree, list, fmt_first_token(node, false), cs_field(node, CS_FIELD_OpenBraceToken),
                             cs_field(node, CS_FIELD_CloseBraceToken), 0, CS_FORMAT_INDENT_FIRST_ON_LINE);
            return;
        case CS_SYNTAX_KIND_WithExpression:
            fmt_set(tree, list, fmt_first_token(node, false), cs_field(node, CS_FIELD_Initializer));
            return;
        case CS_SYNTAX_KIND_PropertyPatternClause: {
            const CsPositionedNode *rp = fmt_parent(node);
            if (fmt_is_kind(rp, CS_SYNTAX_KIND_RecursivePattern) && fmt_parent(rp)) {
                CsFormatToken base = fmt_first_token(fmt_parent(rp), false);
                if (base == cs_field(node, CS_FIELD_OpenBraceToken)) return;
                fmt_add_relative(tree, list, base, cs_field(node, CS_FIELD_OpenBraceToken),
                                 cs_field(node, CS_FIELD_CloseBraceToken), 0,
                                 CS_FORMAT_INDENT_FIRST_ON_LINE | CS_FORMAT_INDENT_CONDITION);
            }
            return;
        }
        default: return;
    }
}

static void fmt_relative_to_first(const CsFormatTree *tree, CsIndents *list, Pair braces) {
    fmt_add_relative(tree, list, braces.open, fmt_step(tree, braces.open, 1, true), braces.close, 0,
                     CS_FORMAT_INDENT_FIRST_ON_LINE);
}

static void fmt_add_block_indentation_operation(const CsFormatTree *tree, CsIndents *list,
                                                const CsPositionedNode *node) {
    Pair braces = fmt_get_brace_pair(node);
    if (!fmt_is_valid_pair(braces)) return;

    CsSyntaxKind k = cs_kind(node);
    if (fmt_is_lambda_body_block(node) || fmt_is_anonymous_method_block(node) ||
        k == CS_SYNTAX_KIND_PropertyPatternClause || k == CS_SYNTAX_KIND_SwitchExpression) {
        fmt_relative_to_first(tree, list, braces);
    }
    if (k == CS_SYNTAX_KIND_ArrayInitializerExpression &&
        fmt_is_parent_kind(node, CS_SYNTAX_KIND_ArrayCreationExpression))
        fmt_relative_to_first(tree, list, braces);
    fmt_add_indent(tree, list, fmt_step(tree, braces.open, 1, true), fmt_step(tree, braces.close, -1, true), 1, 4);
}

static bool fmt_is_within_switch_expression_arm_pattern(const CsPositionedNode *node) {
    for (const CsPositionedNode *cur = node; cur; cur = cur->parent) {
        if (fmt_is_kind(cur->parent, CS_SYNTAX_KIND_SwitchExpressionArm) &&
            cs_field(cur->parent, CS_FIELD_Pattern) == cur)
            return true;
        if (cs_kind(cur) == CS_SYNTAX_KIND_SwitchExpressionArm) return false;
    }
    return false;
}

static void fmt_add_bracket_indentation_operation(const CsFormatTree *tree, CsIndents *list,
                                                  const CsPositionedNode *node) {
    // (Roslyn checks the switch-arm pattern first; both checks only return early, and this order keeps a
    // deep tree from walking its ancestors at every node.)
    Pair brackets = fmt_get_bracket_pair(node);
    if (!fmt_is_valid_pair(brackets)) return;
    if (fmt_is_within_switch_expression_arm_pattern(node)) return;
    if (node->parent &&
        (cs_kind(node) == CS_SYNTAX_KIND_ListPattern || cs_kind(node) == CS_SYNTAX_KIND_CollectionExpression)) {
        fmt_add_indent(tree, list, fmt_step(tree, brackets.open, 1, true), fmt_step(tree, brackets.close, -1, true), 1,
                       4);
        CsFormatToken first = fmt_first_token(node, true);
        CsFormatToken last = fmt_last_token(node, true);
        CsFormatToken base = fmt_step(tree, first, -1, true);
        fmt_add_relative(tree, list, base, first, last, 0, CS_FORMAT_INDENT_FIRST_ON_LINE);
    }
}

static void fmt_add_parenthesized_pattern_indentation_operation(const CsFormatTree *tree, CsIndents *list,
                                                                const CsPositionedNode *node) {
    CsSyntaxKind k = cs_kind(node);
    if (k != CS_SYNTAX_KIND_ParenthesizedPattern && k != CS_SYNTAX_KIND_PositionalPatternClause) return;
    CsFormatToken open = cs_field(node, CS_FIELD_OpenParenToken);
    CsFormatToken close = cs_field(node, CS_FIELD_CloseParenToken);
    if (!open || !close) return;
    fmt_add_indent_span(list, fmt_step(tree, open, 1, true), fmt_step(tree, close, -1, true),
                        fmt_from_bounds(cs_span(open).end, fmt_span_start(close)), 1, 4);
}

static void fmt_add_label_indentation_operation(CsIndents *list, const CsPositionedNode *node) {
    if (!fmt_is_kind(node, CS_SYNTAX_KIND_LabeledStatement)) return;
    CsFormatToken id = cs_field(node, CS_FIELD_Identifier);
    CsFormatToken colon = cs_field(node, CS_FIELD_ColonToken);
    if (!id || !colon) return;
    fmt_add_indent_span(list, id, colon, fmt_from_bounds(fmt_span_start(id), cs_span(colon).end), -1, 4);
}

static void fmt_add_switch_indentation_operation(const CsFormatTree *tree, CsIndents *list,
                                                 const CsPositionedNode *node) {
    if (!fmt_is_kind(node, CS_SYNTAX_KIND_SwitchSection)) return;
    CsPositionedChildren labels = fmt_items(node, CS_FIELD_Labels);
    CsPositionedChildren statements = fmt_items(node, CS_FIELD_Statements);
    if ((!labels.count) && (!statements.count)) return;
    const CsPositionedNode *sw = fmt_parent(node);
    CsPositionedChildren sections = fmt_items(sw, CS_FIELD_Sections);
    bool last_section = !(!sections.count) && sections.items[sections.count - 1] == node;
    if ((!statements.count)) {
        CsFormatToken last_label = fmt_last_token(labels.items[labels.count - 1], true);
        CsFormatToken next = fmt_step(tree, last_label, 1, true);
        CsTextSpan span = last_section ? fmt_from_bounds(cs_full_span(last_label).end, fmt_span_start(next))
                                       : fmt_from_bounds(cs_full_span(last_label).end, cs_full_span(last_label).end);
        fmt_add_indent_span(list, last_label, last_label, span, 1, 4);
        return;
    }
    CsFormatToken start = fmt_first_token(statements.items[0], true);
    CsFormatToken end = fmt_last_token(statements.items[statements.count - 1], true);
    CsTextSpan span = fmt_adjacent_span(tree, start, end);
    if (!last_section) span = fmt_from_bounds(span.start, cs_full_span(end).end);
    fmt_add_indent_span(list, start, end, span, 1, 4);
}

static void fmt_add_embedded_statements_indentation_operation(const CsFormatTree *tree, CsIndents *list,
                                                              const CsPositionedNode *node) {
    CsSyntaxKind k = cs_kind(node);
    if (k == CS_SYNTAX_KIND_ElseClause) {
        const CsPositionedNode *stmt = cs_field(node, CS_FIELD_Statement);
        if (fmt_is_kind(stmt, CS_SYNTAX_KIND_IfStatement) &&
            fmt_are_on_same_line(cs_field(node, CS_FIELD_ElseKeyword), cs_field(stmt, CS_FIELD_IfKeyword))) {
            return;
        }
    }
    if ((k == CS_SYNTAX_KIND_UsingStatement &&
         fmt_is_kind(cs_field(node, CS_FIELD_Statement), CS_SYNTAX_KIND_UsingStatement)) ||
        (k == CS_SYNTAX_KIND_FixedStatement &&
         fmt_is_kind(cs_field(node, CS_FIELD_Statement), CS_SYNTAX_KIND_FixedStatement))) {
        return;
    }
    if (k == CS_SYNTAX_KIND_LabeledStatement) return;
    const CsPositionedNode *embedded = fmt_get_embedded_statement(node);
    if (!embedded || cs_kind(embedded) == CS_SYNTAX_KIND_Block) return;
    CsFormatToken first = fmt_first_token(embedded, true);
    CsFormatToken last = fmt_last_token(embedded, true);
    if (fmt_is_embedded_statement_owner(embedded)) {
        CsFormatToken before = fmt_step(tree, first, -1, true);
        if (before && fmt_are_on_same_line(before, first)) return;
    }
    if (cs_is_missing(last)) {
        fmt_add_indent(tree, list, first, last, 1, 4);
    } else {
        fmt_add_indent_span(list, first, last, fmt_from_bounds(cs_full_span(first).start, cs_full_span(last).end), 1,
                            4);
    }
}

static void fmt_add_type_parameter_constraint_clause_operation(const CsFormatTree *tree, CsIndents *list,
                                                               const CsPositionedNode *node) {
    if (!fmt_is_kind(node, CS_SYNTAX_KIND_TypeParameterConstraintClause) || !fmt_parent(node)) return;
    fmt_add_relative(tree, list, fmt_first_token(fmt_parent(node), false), fmt_first_token(node, false),
                     fmt_last_token(node, false), 1, 4);
}

// --- Token rules -------------------------------------------------------------------------------------

/** @brief TokenBasedFormattingRule.GetAdjustNewLinesOperation (its `next` is the default: none). */
static CsFormatLines fmt_token_based_new_lines(const CsFormatTree *tree, CsFormatToken prev, CsFormatToken cur) {
    const CsSyntaxKind previous = cs_kind(prev);
    const CsSyntaxKind current = cs_kind(cur);
    const CsPositionedNode *previous_parent = fmt_parent(prev);
    const CsSyntaxKind current_parent = cs_kind(fmt_parent(cur));
    CsFormatNewlineHints hints = {0};
    hints.open_paren_of_expression = current == CS_SYNTAX_KIND_OpenBraceToken &&
                                     fmt_is_kind(previous_parent, CS_SYNTAX_KIND_ParenthesizedExpression) &&
                                     cs_field(previous_parent, CS_FIELD_OpenParenToken) == prev;
    if (previous == CS_SYNTAX_KIND_CloseBraceToken && current != CS_SYNTAX_KIND_WhileKeyword) {
        hints.close_brace_expression = fmt_is_close_brace_of_expression(prev);
        if (!hints.close_brace_expression && current != CS_SYNTAX_KIND_SemicolonToken) {
            hints.after_brace_continuation =
                fmt_is_close_paren_of_parenthesized_expression(cur) || fmt_is_comma_in_initializer_expression(cur) ||
                fmt_is_comma_in_any_arguments_list(cur) || fmt_is_comma_in_variable_declaration(cur) ||
                fmt_is_comma_in_tuple_expression(cur) || fmt_is_comma_in_collection_expression(cur) ||
                fmt_is_paren_in_argument_list(cur) || fmt_is_dot_in_member_access(cur) ||
                fmt_is_close_paren_in_statement(cur) || fmt_is_equals_token_in_auto_property_initializers(cur) ||
                fmt_is_colon_in_case_pattern_switch_label(cur) || fmt_is_colon_in_switch_expression_arm(cur);
        }
    }
    hints.else_if_same_line = previous == CS_SYNTAX_KIND_ElseKeyword && current == CS_SYNTAX_KIND_IfKeyword &&
                              fmt_are_on_same_line(prev, cur);
    hints.label_colon =
        previous == CS_SYNTAX_KIND_ColonToken &&
        (fmt_is(previous_parent, kSwitchLabel) || fmt_is_kind(previous_parent, CS_SYNTAX_KIND_LabeledStatement)) &&
        cs_field(previous_parent, CS_FIELD_ColonToken) == prev;
    hints.for_semicolon = previous == CS_SYNTAX_KIND_SemicolonToken && fmt_is_semicolon_in_for_statement(prev);
    hints.empty_statement_at_boundary = current == CS_SYNTAX_KIND_SemicolonToken &&
                                        current_parent == CS_SYNTAX_KIND_EmptyStatement &&
                                        fmt_is_last_token_of_node(fmt_step(tree, cur, -1, false), kStatement);
    CsFormatLines result = {0};
    cs_format_token_based_newlines(previous, current, cs_kind(previous_parent), current_parent,
                                   cs_kind(fmt_parent(previous_parent)), hints, &result);
    return result;
}

/** @brief TokenBasedFormattingRule.GetAdjustSpacesOperation, then DefaultOperationProvider. */
static CsFormatSpaces fmt_token_based_spaces(CsFormatToken prev, CsFormatToken cur) {
    const CsSyntaxKind previous = cs_kind(prev);
    const CsSyntaxKind current = cs_kind(cur);
    const CsPositionedNode *parent = fmt_parent(prev);
    const CsSyntaxKind current_parent = cs_kind(fmt_parent(cur));
    const bool accessor_boundary =
        current == CS_SYNTAX_KIND_OpenBracketToken && current_parent != CS_SYNTAX_KIND_CollectionExpression &&
        current_parent != CS_SYNTAX_KIND_AttributeList && !fmt_is_open_brace_or_comma_of_object_initializer(prev) &&
        !fmt_is_open_brace_of_accessor_list(prev) && fmt_is_last_token_of_node(prev, kAccessorDeclaration);
    CsFormatSpaces result = {0};
    cs_format_token_based_spaces(previous, current, cs_kind(parent), current_parent, cs_kind(fmt_parent(parent)),
                                 current == CS_SYNTAX_KIND_OpenParenToken && fmt_is_paren_in_argument_list(cur),
                                 accessor_boundary, &result);
    return result;
}

static bool fmt_is_function_like_keyword_expression_kind(CsSyntaxKind k) {
    return k == CS_SYNTAX_KIND_TypeOfExpression || k == CS_SYNTAX_KIND_DefaultExpression ||
           k == CS_SYNTAX_KIND_SizeOfExpression;
}

static bool fmt_is_control_flow_like_keyword_statement_kind(CsSyntaxKind k) {
    switch (k) {
        case CS_SYNTAX_KIND_IfStatement:
        case CS_SYNTAX_KIND_WhileStatement:
        case CS_SYNTAX_KIND_SwitchStatement:
        case CS_SYNTAX_KIND_ForStatement:
        case CS_SYNTAX_KIND_ForEachStatement:
        case CS_SYNTAX_KIND_ForEachVariableStatement:
        case CS_SYNTAX_KIND_DoStatement:
        case CS_SYNTAX_KIND_CatchDeclaration:
        case CS_SYNTAX_KIND_UsingStatement:
        case CS_SYNTAX_KIND_LockStatement:
        case CS_SYNTAX_KIND_FixedStatement:
        case CS_SYNTAX_KIND_CatchFilterClause: return true;
        default: return false;
    }
}

static bool fmt_has_formattable_bracket_parent(CsFormatToken t) {
    switch (cs_kind(fmt_parent(t))) {
        case CS_SYNTAX_KIND_ArrayRankSpecifier:
        case CS_SYNTAX_KIND_BracketedArgumentList:
        case CS_SYNTAX_KIND_BracketedParameterList:
        case CS_SYNTAX_KIND_ImplicitArrayCreationExpression:
        case CS_SYNTAX_KIND_ListPattern:
        case CS_SYNTAX_KIND_CollectionExpression: return true;
        default: return false;
    }
}

static bool fmt_is_empty_for_statement(const CsPositionedNode *f) {
    return (!fmt_items(f, CS_FIELD_Initializers).count) && !cs_field(f, CS_FIELD_Declaration) &&
           !cs_field(f, CS_FIELD_Condition) && (!fmt_items(f, CS_FIELD_Incrementors).count);
}

/** @brief The space chain after SpacingFormattingRule: EOF, structured trivia, token based, default. */
static CsFormatSpaces fmt_spaces_after_spacing_rule(CsFormatToken prev, CsFormatToken cur) {

    // EndOfFileTokenFormattingRule.
    if (cs_kind(cur) == CS_SYNTAX_KIND_EndOfFileToken) return fmt_spaces(0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    // StructuredTriviaFormattingRule.
    if (fmt_is(fmt_parent(prev), kStructuredTrivia) || fmt_is(fmt_parent(cur), kStructuredTrivia)) {
        if (cs_kind(prev) == CS_SYNTAX_KIND_HashToken && cs_fact_is_preprocessor_keyword(cs_kind(cur))) {
            return fmt_spaces(0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
        }
        if (cs_kind(prev) == CS_SYNTAX_KIND_RegionKeyword && cs_kind(cur) == CS_SYNTAX_KIND_EndOfDirectiveToken)
            return fmt_spaces(0, CS_FORMAT_PRESERVE_SPACES);
        if (cs_kind(cur) == CS_SYNTAX_KIND_EndOfDirectiveToken) return fmt_spaces(0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    }
    return fmt_token_based_spaces(prev, cur);
}

/** @brief SpacingFormattingRule.GetAdjustSpacesOperation (default options). */
static bool fmt_comma_custom(CsFormatToken prev, CsFormatToken cur, CsSyntaxKind pk, CsSyntaxKind ck,
                             bool check_previous) {
    CsFormatToken token = check_previous ? prev : cur;
    CsSyntaxKind token_kind = check_previous ? pk : ck;
    CsSyntaxKind other = check_previous ? ck : pk;
    return (fmt_is_comma_in_argument_or_parameter_list(token) && other != CS_SYNTAX_KIND_OmittedTypeArgumentToken) ||
           fmt_is_comma_in_initializer_expression(token) || fmt_is_comma_in_collection_expression(token) ||
           fmt_is_comma_in_tuple_expression(token) || fmt_is_comma_in_tuple_type(token) ||
           fmt_is_comma_in_parenthesized_variable_designation(token) ||
           (token_kind == CS_SYNTAX_KIND_CommaToken && other != CS_SYNTAX_KIND_OmittedArraySizeExpressionToken &&
            fmt_has_formattable_bracket_parent(token));
}

static CsFormatSpaces fmt_spacing_rule(CsFormatToken prev, CsFormatToken cur) {

    const CsFormatSpaces zero = fmt_spaces(0, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    const CsFormatSpaces one = fmt_spaces(1, CS_FORMAT_FORCE_SPACES_IF_SINGLE);
    CsSyntaxKind pk = cs_kind(prev);
    CsSyntaxKind ck = cs_kind(cur);
    const CsPositionedNode *pp = fmt_parent(prev);
    const CsPositionedNode *cp = fmt_parent(cur);
    CsSyntaxKind ppk = cs_kind(pp);
    CsSyntaxKind cpk = cs_kind(cp);

    if (fmt_is_open_paren_in_parameter_list(cur) && pk == CS_SYNTAX_KIND_IdentifierToken) {
        if (fmt_is_open_paren_in_parameter_list_of_parenthesized_lambda_expression(cur)) return one;
        return zero;
    }
    if (fmt_is_open_paren_in_parameter_list(cur) && pk == CS_SYNTAX_KIND_GreaterThanToken) {
        if (fmt_is_open_paren_in_parameter_list_of_parenthesized_lambda_expression(cur) &&
            ppk == CS_SYNTAX_KIND_TypeArgumentList)
            return one;
        if (ppk == CS_SYNTAX_KIND_TypeParameterList) return zero;
    }
    if ((fmt_is_keyword(prev) || pk == CS_SYNTAX_KIND_QuestionToken || pk == CS_SYNTAX_KIND_AsteriskToken ||
         pk == CS_SYNTAX_KIND_CloseBracketToken || pk == CS_SYNTAX_KIND_CloseParenToken ||
         pk == CS_SYNTAX_KIND_GreaterThanToken) &&
        fmt_is_open_paren_in_parameter_list_of_a_conversion_operator_declaration(cur)) {
        return zero;
    }
    if (ppk == CS_SYNTAX_KIND_OperatorDeclaration &&
        fmt_is_open_paren_in_parameter_list_of_a_operation_declaration(cur))
        return zero;
    if (fmt_is_open_paren_in_parameter_list(prev) && fmt_is_close_paren_in_parameter_list(cur)) return zero;
    if (fmt_is_open_paren_in_parameter_list(prev)) return zero;
    if (fmt_is_close_paren_in_parameter_list(cur)) return zero;
    if (fmt_is_open_paren_in_argument_list_or_positional_pattern(cur)) return zero;
    if (fmt_is_open_paren_in_argument_list_or_positional_pattern(prev) &&
        fmt_is_close_paren_in_argument_list_or_positional_pattern(cur)) {
        return zero;
    }
    if (fmt_is_open_paren_in_argument_list_or_positional_pattern(prev)) return zero;
    if (fmt_is_close_paren_in_argument_list_or_positional_pattern(cur)) return zero;
    if (ck == CS_SYNTAX_KIND_OpenParenToken && fmt_is_function_like_keyword_expression_kind(cpk)) return zero;
    if (pk == CS_SYNTAX_KIND_OpenParenToken && fmt_is_function_like_keyword_expression_kind(ppk)) return zero;
    if (ck == CS_SYNTAX_KIND_CloseParenToken && fmt_is_function_like_keyword_expression_kind(cpk)) return zero;
    if (ck == CS_SYNTAX_KIND_OpenParenToken &&
        (pk == CS_SYNTAX_KIND_IfKeyword || pk == CS_SYNTAX_KIND_WhileKeyword || pk == CS_SYNTAX_KIND_SwitchKeyword ||
         pk == CS_SYNTAX_KIND_ForKeyword || pk == CS_SYNTAX_KIND_ForEachKeyword || pk == CS_SYNTAX_KIND_CatchKeyword ||
         pk == CS_SYNTAX_KIND_UsingKeyword || pk == CS_SYNTAX_KIND_WhenKeyword || pk == CS_SYNTAX_KIND_LockKeyword ||
         pk == CS_SYNTAX_KIND_FixedKeyword)) {
        return one;
    }
    if (((ppk == CS_SYNTAX_KIND_ParenthesizedExpression || ppk == CS_SYNTAX_KIND_ParenthesizedPattern) &&
         pk == CS_SYNTAX_KIND_OpenParenToken) ||
        ((cpk == CS_SYNTAX_KIND_ParenthesizedExpression || cpk == CS_SYNTAX_KIND_ParenthesizedPattern) &&
         ck == CS_SYNTAX_KIND_CloseParenToken)) {
        return zero;
    }
    if ((ppk == CS_SYNTAX_KIND_CastExpression && pk == CS_SYNTAX_KIND_OpenParenToken) ||
        (cpk == CS_SYNTAX_KIND_CastExpression && ck == CS_SYNTAX_KIND_CloseParenToken)) {
        return zero;
    }
    if (ppk == CS_SYNTAX_KIND_ForStatement && fmt_is_empty_for_statement(pp)) {
        if (ck == CS_SYNTAX_KIND_SemicolonToken && pk != CS_SYNTAX_KIND_SemicolonToken) return zero;
        return one;
    }
    if (pk == CS_SYNTAX_KIND_OpenParenToken && fmt_is_control_flow_like_keyword_statement_kind(ppk)) return zero;
    if (ck == CS_SYNTAX_KIND_CloseParenToken && fmt_is_control_flow_like_keyword_statement_kind(cpk)) return zero;
    if (ppk == CS_SYNTAX_KIND_CastExpression && pk == CS_SYNTAX_KIND_CloseParenToken) return zero;
    if (ck == CS_SYNTAX_KIND_OpenBracketToken &&
        (cpk == CS_SYNTAX_KIND_ListPattern || cpk == CS_SYNTAX_KIND_CollectionExpression)) {
        if (pk == CS_SYNTAX_KIND_CommaToken) return one;
        if (pk != CS_SYNTAX_KIND_OpenParenToken && pk != CS_SYNTAX_KIND_OpenBracketToken) return one;
    }
    if (ck == CS_SYNTAX_KIND_OpenBracketToken && fmt_has_formattable_bracket_parent(cur) &&
        !fmt_is_open_brace_or_comma_of_object_initializer(prev)) {
        return zero;
    }
    if (((ck == CS_SYNTAX_KIND_CloseBracketToken && pk == CS_SYNTAX_KIND_OpenBracketToken) ||
         ck == CS_SYNTAX_KIND_OmittedArraySizeExpressionToken) &&
        fmt_has_formattable_bracket_parent(prev)) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_OpenBracketToken && fmt_has_formattable_bracket_parent(prev)) return zero;
    if (ck == CS_SYNTAX_KIND_CloseBracketToken && pk != CS_SYNTAX_KIND_OmittedArraySizeExpressionToken &&
        fmt_has_formattable_bracket_parent(cur)) {
        return zero;
    }
    if (pk == CS_SYNTAX_KIND_CloseBracketToken && ppk == CS_SYNTAX_KIND_AttributeList) {
        if (ck == CS_SYNTAX_KIND_OpenBracketToken && cpk == CS_SYNTAX_KIND_AttributeList) return zero;
        if (ck == CS_SYNTAX_KIND_EndOfFileToken) return zero;
        return one;
    }
    if (fmt_is_colon_in_type_base_list(prev)) return one;
    if (fmt_is_colon_in_type_base_list(cur)) return one;

    if (fmt_comma_custom(prev, cur, pk, ck, true)) return one;
    if (fmt_comma_custom(prev, cur, pk, ck, false)) return zero;
    if (fmt_is_dot_in_member_access_or_qualified_name(prev)) return zero;
    if (fmt_is_dot_in_member_access_or_qualified_name(cur)) return zero;
    if (fmt_is_semicolon_in_for_statement(prev) && ck != CS_SYNTAX_KIND_CloseParenToken) return one;
    if (fmt_is_semicolon_in_for_statement(cur)) return zero;
    if (fmt_is(cp, kBinaryExpression) || fmt_is(pp, kBinaryExpression) || fmt_is(cp, kAssignmentExpression) ||
        fmt_is(pp, kAssignmentExpression) || cpk == CS_SYNTAX_KIND_AndPattern || cpk == CS_SYNTAX_KIND_OrPattern ||
        cpk == CS_SYNTAX_KIND_RelationalPattern || ppk == CS_SYNTAX_KIND_AndPattern ||
        ppk == CS_SYNTAX_KIND_OrPattern || ppk == CS_SYNTAX_KIND_RelationalPattern) {
        return one;
    }
    CsFormatSpaces trailing = {0};
    if (cs_format_special_spaces(pk, ck, ppk, cpk,
                                 ck == CS_SYNTAX_KIND_CloseBraceToken && cpk == CS_SYNTAX_KIND_Interpolation &&
                                     cs_field(cp, CS_FIELD_FormatClause),
                                 fmt_is_open_paren_in_var_deconstruction_declaration(cur),
                                 pk == CS_SYNTAX_KIND_DotDotToken && ppk == CS_SYNTAX_KIND_RangeExpression &&
                                     cs_field(pp, CS_FIELD_RightOperand),
                                 ck == CS_SYNTAX_KIND_DotDotToken && cpk == CS_SYNTAX_KIND_RangeExpression &&
                                     cs_field(cp, CS_FIELD_LeftOperand),
                                 &trailing))
        return trailing;
    return fmt_spaces_after_spacing_rule(prev, cur);
}

/** @brief The new-line chain under NewLineUserSettingFormattingRule: EOF, structured trivia, query, token based. */
static CsFormatLines fmt_new_lines_below_user_settings(const CsFormatTree *tree, CsFormatToken prev,
                                                       CsFormatToken cur) {

    if (cs_kind(cur) == CS_SYNTAX_KIND_EndOfFileToken) return fmt_lines(0, CS_FORMAT_PRESERVE_LINES);
    if (fmt_is(fmt_parent(prev), kStructuredTrivia) || fmt_is(fmt_parent(cur), kStructuredTrivia))
        return (CsFormatLines){0};
    // QueryExpressionFormattingRule.
    if (fmt_is_nested_query_expression(prev)) return fmt_lines(0, CS_FORMAT_PRESERVE_LINES);
    if (!fmt_is_first_from_keyword_in_expression(cur)) {
        switch (cs_kind(cur)) {
            case CS_SYNTAX_KIND_FromKeyword:
            case CS_SYNTAX_KIND_WhereKeyword:
            case CS_SYNTAX_KIND_LetKeyword:
            case CS_SYNTAX_KIND_JoinKeyword:
            case CS_SYNTAX_KIND_OrderByKeyword:
            case CS_SYNTAX_KIND_GroupKeyword:
            case CS_SYNTAX_KIND_SelectKeyword:
                if (fmt_get_ancestor_kind(cur, CS_SYNTAX_KIND_QueryExpression))
                    return fmt_lines(1, CS_FORMAT_PRESERVE_LINES);
                break;
            default: break;
        }
    }
    return fmt_token_based_new_lines(tree, prev, cur);
}

// --- Rules -------------------------------------------------------------------------------------------

void fmt_add_suppress_operations(const CsFormatTree *tree, CsSuppressions *list, const CsPositionedNode *node) {
    // Chain order: each rule runs the rest first, then adds its own.
    fmt_query_suppress(list, node);
    fmt_suppress_formatting_rule_ops(tree, list, node);
    fmt_wrapping_rule_ops(tree, list, node);
}

void fmt_add_anchor_indentation_operations(CsAnchors *list, const CsPositionedNode *node) {
    fmt_query_anchor(list, node);
    fmt_anchor_rule_ops(list, node);
}

void fmt_add_indent_block_operations(const CsFormatTree *tree, CsIndents *list, const CsPositionedNode *node) {
    fmt_query_indent(tree, list, node);
    fmt_add_alignment_block_operation(tree, list, node);
    fmt_add_block_indentation_operation(tree, list, node);
    fmt_add_bracket_indentation_operation(tree, list, node);
    fmt_add_parenthesized_pattern_indentation_operation(tree, list, node);
    fmt_add_label_indentation_operation(list, node);
    fmt_add_switch_indentation_operation(tree, list, node);
    fmt_add_embedded_statements_indentation_operation(tree, list, node);
    fmt_add_type_parameter_constraint_clause_operation(tree, list, node);
}

CsFormatLines fmt_get_adjust_new_lines_operation(const CsFormatTree *tree, CsFormatToken prev, CsFormatToken cur) {
    // NewLineUserSettingFormattingRule overrides the lower-priority rules.
    CsFormatLines op = fmt_new_lines_below_user_settings(tree, prev, cur);
    const CsPositionedNode *parent = fmt_parent(cur);
    cs_format_newline_override(cs_kind(prev), cs_kind(cur), cs_kind(fmt_parent(prev)), cs_kind(parent),
                               cs_kind(fmt_parent(parent)), &op);
    return op;
}

CsFormatSpaces fmt_get_adjust_spaces_operation(CsFormatToken prev, CsFormatToken cur) {
    return fmt_spacing_rule(prev, cur);
}

// --- CSharpHeaderFacts -----------------------------------------------------------------------------

const CsPositionedNode *fmt_condition_statement_for_header(const CsFormatTree *tree, int position) {
    // IsOnIfStatementHeader, then IsOnWhileStatementHeader (TryGetAncestorForLocation + IsOnHeader).
    for (int idx = 0; idx < 2; idx++) {
        CsSyntaxKind kind = idx ? CS_SYNTAX_KIND_WhileStatement : CS_SYNTAX_KIND_IfStatement;
        CsFormatToken right = cs_find_token(tree->syntax, position, false);
        const CsPositionedNode *node = fmt_get_ancestor_kind(right, kind);
        if (!node) {
            if (right && (cs_full_span(right).start == position || cs_kind(right) == CS_SYNTAX_KIND_EndOfFileToken)) {
                node = fmt_get_ancestor_kind(fmt_step(tree, right, -1, false), kind);
            }
        }
        if (!node) continue;
        // GetStartOfNodeExcludingAttributes.
        CsPositionedChildren attrs = fmt_items(node, CS_FIELD_AttributeLists);
        int start = cs_span(node).start;
        if (!(!attrs.count)) {
            CsFormatToken after = fmt_step(tree, fmt_last_token(attrs.items[attrs.count - 1], true), 1, false);
            start = after ? fmt_span_start(after) : start;
        }
        CsFormatToken close = cs_field(node, CS_FIELD_CloseParenToken);
        int end = cs_full_span(close).end;
        if (start > end) continue;
        if (position >= start && position <= end) return node;
    }
    return NULL;
}
