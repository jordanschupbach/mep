#include "csharp_pattern_grammar.h"

#include "csharp_green_walk.h"

#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"

#define K(name) CS_SYNTAX_KIND_##name

static CsGreenNode* negated_pattern(void* parser, const CsUsingParserOps* tokens, const CsPatternOps* ops,
                                    CsSyntaxArena* arena, CsExpressionPrecedence precedence, bool after_is,
                                    bool switch_arm) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    if (current->contextual_kind == K(NotKeyword)) {
        CsGreenNode* op = tokens->convert_keyword(parser, tokens->eat_any(parser));
        return cs_factory_make_UnaryPattern(op, negated_pattern(parser, tokens, ops, arena, precedence,
                                                                after_is, switch_arm));
    }
    if (current->kind == K(EqualsEqualsToken)) {
        CsGreenNode* skipped = ops->invalid_operator(parser, tokens->eat_any(parser), false);
        CsGreenNode* pattern = negated_pattern(parser, tokens, ops, arena, precedence, after_is, switch_arm);
        return ops->skip_leading(parser, pattern, skipped);
    }
    if (current->kind == K(ExclamationEqualsToken)) {
        CsGreenNode* missing = cs_green_missing_token(arena, K(NotKeyword), NULL, NULL);
        CsGreenNode* skipped = ops->invalid_operator(parser, tokens->eat_any(parser), true);
        CsGreenNode* op = tokens->skip_trailing(parser, missing, skipped);
        return cs_factory_make_UnaryPattern(op, negated_pattern(parser, tokens, ops, arena, precedence,
                                                                after_is, switch_arm));
    }
    return ops->primary(parser, precedence, after_is, switch_arm);
}

static CsGreenNode* conjunctive_pattern(void* parser, const CsUsingParserOps* tokens, const CsPatternOps* ops,
                                        CsSyntaxArena* arena, CsExpressionPrecedence precedence, bool after_is,
                                        bool switch_arm) {
    CsGreenNode* left = negated_pattern(parser, tokens, ops, arena, precedence, after_is, switch_arm);
    while (tokens->peek(parser, 0)->contextual_kind == K(AndKeyword)) {
        CsGreenNode* op = tokens->convert_keyword(parser, tokens->eat_any(parser));
        CsGreenNode* right = negated_pattern(parser, tokens, ops, arena, precedence, after_is, switch_arm);
        left = cs_factory_make_BinaryPattern(K(AndPattern), left, op, right);
    }
    return left;
}

CsGreenNode* cs_pattern_parse(void* parser, const CsUsingParserOps* tokens, const CsPatternOps* ops,
                               CsSyntaxArena* arena, CsExpressionPrecedence precedence, bool after_is, bool switch_arm) {
    CsGreenNode* left = conjunctive_pattern(parser, tokens, ops, arena, precedence, after_is, switch_arm);
    while (tokens->peek(parser, 0)->contextual_kind == K(OrKeyword)) {
        CsGreenNode* op = tokens->convert_keyword(parser, tokens->eat_any(parser));
        CsGreenNode* right = conjunctive_pattern(parser, tokens, ops, arena, precedence, after_is, switch_arm);
        left = cs_factory_make_BinaryPattern(K(OrPattern), left, op, right);
    }
    return left;
}

CsGreenNode* cs_pattern_primary(void* parser, const CsUsingParserOps* tokens, const CsPrimaryPatternOps* ops,
                                 void* context, CsExpressionPrecedence precedence, bool after_is, bool switch_arm) {
    const CsGreenNode* current = tokens->peek(parser, 0);
    switch (current->kind) {
    case K(CommaToken):
    case K(SemicolonToken):
    case K(CloseBraceToken):
    case K(CloseParenToken):
    case K(CloseBracketToken):
    case K(EqualsGreaterThanToken):
        return cs_factory_make_ConstantPattern(ops->missing(parser));
    default:
        break;
    }

    if (current->contextual_kind == K(UnderscoreToken))
        return cs_factory_make_DiscardPattern(tokens->eat_contextual(parser, K(UnderscoreToken)));
    switch (current->kind) {
    case K(OpenBracketToken):
        return ops->list(parser, switch_arm);
    case K(DotToken):
        if (cs_expression_dot_pair(current, tokens->peek(parser, 1))) {
            CsGreenNode* range = ops->range(parser);
            CsGreenNode* pattern = ops->subpattern(parser) ? ops->pattern(parser, precedence, switch_arm) : NULL;
            return cs_factory_make_SlicePattern(range, pattern);
        }
        break;
    case K(LessThanToken):
    case K(LessThanEqualsToken):
    case K(GreaterThanToken):
    case K(GreaterThanEqualsToken):
    case K(EqualsEqualsToken):
    case K(ExclamationEqualsToken): {
        CsGreenNode* op = tokens->eat_any(parser);
        return cs_factory_make_RelationalPattern(op, ops->expression(parser, CS_EXPR_Relational));
    }
    default:
        break;
    }

    ops->mark(context);
    CsGreenNode* type = ops->type(parser, after_is);
    if (type && (!(type->flags & CS_GREEN_NOT_MISSING) || !ops->type_suffix(parser, precedence))) {
        ops->rewind(context);
        type = NULL;
    }

    CsGreenNode* pattern = ops->continued(parser, type, precedence, switch_arm);
    if (pattern) return pattern;
    ops->rewind(context);
    return cs_factory_make_ConstantPattern(ops->expression(parser, precedence));
}

bool cs_pattern_type_suffix(CsSyntaxKind kind, CsExpressionPrecedence precedence) {
    switch (kind) {
    case K(OpenParenToken):
    case K(OpenBraceToken):
    case K(IdentifierToken):
    case K(CloseBraceToken):
    case K(CloseBracketToken):
    case K(CloseParenToken):
    case K(CommaToken):
    case K(SemicolonToken):
        return true;
    case K(DotToken):
    case K(MinusGreaterThanToken):
    case K(ExclamationToken):
        return false;
    default:
        return !cs_fact_is_binary_expression_operator_token(kind) ||
               cs_expression_precedence(cs_fact_get_binary_expression(kind)) <= precedence;
    }
}

static CsGreenNode* pattern_field(const CsGreenNode* node, unsigned field) {
    const int slot = cs_factory_field_slot(node->kind, field);
    return slot >= 0 && slot < node->slot_count ? node->slots[slot] : NULL;
}

static CsGreenNode* property_clause(void* parser, const CsUsingParserOps* tokens, const CsPatternContinuationOps* ops,
                                     bool switch_arm) {
    CsGreenNode* misplaced = NULL;
    if (ops->identifier(parser) && ops->valid_designation(parser, switch_arm) &&
        tokens->peek(parser, 1)->kind == K(OpenBraceToken))
        misplaced = ops->misplaced(parser, tokens->eat_any(parser));
    if (tokens->peek(parser, 0)->kind != K(OpenBraceToken)) return NULL;
    return ops->skip_leading(parser, ops->property(parser), misplaced);
}

static CsGreenNode* simple_designation(void* parser, const CsPatternContinuationOps* ops, bool switch_arm) {
    return ops->identifier(parser) && ops->valid_designation(parser, switch_arm)
        ? ops->designation(parser, false) : NULL;
}

CsGreenNode* cs_pattern_continue(void* parser, const CsUsingParserOps* tokens, const CsPatternContinuationOps* ops,
                                   CsGreenNode* type, CsExpressionPrecedence precedence, bool switch_arm) {
    if (type && type->kind == K(IdentifierName)) {
        CsGreenNode* id = pattern_field(type, ops->identifier_field);
        if (id->contextual_kind == K(VarKeyword) &&
            (tokens->peek(parser, 0)->kind == K(OpenParenToken) || ops->valid_designation(parser, switch_arm))) {
            CsGreenNode* var = tokens->convert_keyword(parser, id);
            return cs_factory_make_VarPattern(var, ops->designation(parser, true));
        }
    }

    if (tokens->peek(parser, 0)->kind == K(OpenParenToken) && (type || !ops->cast(parser, switch_arm))) {
        CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
        CsGreenNode* subpatterns = ops->subpatterns(parser, &open);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        CsGreenNode* property = property_clause(parser, tokens, ops, switch_arm);
        CsGreenNode* designation = simple_designation(parser, ops, switch_arm);
        if (!type && !property && !designation && subpatterns) {
            CsGreenNode* single = subpatterns->type != CS_GREEN_LIST ? subpatterns :
                subpatterns->slot_count == 1 ? subpatterns->slots[0] : NULL;
            if (single && !pattern_field(single, ops->expression_colon_field)) {
                CsGreenNode* pattern = pattern_field(single, ops->pattern_field);
                if (pattern->kind != K(ConstantPattern))
                    return cs_factory_make_ParenthesizedPattern(open, pattern, close);
                CsGreenNode* expr = cs_factory_make_ParenthesizedExpression(
                    open, pattern_field(pattern, ops->expression_field), close);
                return cs_factory_make_ConstantPattern(ops->expression_tail(parser, expr, precedence));
            }
        }
        CsGreenNode* positional = cs_factory_make_PositionalPatternClause(open, subpatterns, close);
        return cs_factory_make_RecursivePattern(type, positional, property, designation);
    }

    CsGreenNode* property = property_clause(parser, tokens, ops, switch_arm);
    if (property) return cs_factory_make_RecursivePattern(type, NULL, property, simple_designation(parser, ops, switch_arm));
    if (!type) return NULL;

    CsGreenNode* designation = simple_designation(parser, ops, switch_arm);
    if (designation) return cs_factory_make_DeclarationPattern(type, designation);
    CsGreenNode* expr = ops->as_expression(parser, type);
    return expr ? cs_factory_make_ConstantPattern(ops->expression_tail(parser, expr, precedence))
                : cs_factory_make_TypePattern(type);
}

CsGreenNode* cs_pattern_delimited(void* parser, const CsUsingParserOps* tokens, bool list, bool switch_arm,
                                   CsGreenNode* (*items)(void*, CsGreenNode**, bool),
                                   CsGreenNode* (*designation)(void*, bool)) {
    CsGreenNode* open = tokens->eat(parser, list ? K(OpenBracketToken) : K(OpenBraceToken));
    CsGreenNode* elements = items(parser, &open, list);
    CsGreenNode* close = tokens->eat(parser, list ? K(CloseBracketToken) : K(CloseBraceToken));
    if (!list) return cs_factory_make_PropertyPatternClause(open, elements, close);
    return cs_factory_make_ListPattern(open, elements, close, designation(parser, switch_arm));
}

CsGreenNode* cs_pattern_subpattern(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*pattern)(void*),
                                    CsGreenNode* (*as_expression)(void*, CsGreenNode*)) {
    CsGreenNode* value = pattern(parser);
    CsGreenNode* label = NULL;
    if (tokens->peek(parser, 0)->kind == K(ColonToken)) {
        CsGreenNode* expression = as_expression(parser, value);
        // Leave a colon after an invalid label for the list's missing-comma recovery.
        if (cs_factory_kind_derives_from(expression->kind, "ExpressionSyntax")) {
            CsGreenNode* colon = tokens->eat_any(parser);
            label = expression->kind == K(IdentifierName) ? cs_factory_make_NameColon(expression, colon)
                                                          : cs_factory_make_ExpressionColon(expression, colon);
            value = pattern(parser);
        }
    }
    return cs_factory_make_Subpattern(label, value);
}

bool cs_pattern_subpattern_start(CsSyntaxKind kind) {
    return kind == K(OpenBraceToken) || kind == K(OpenBracketToken) || kind == K(LessThanToken) ||
           kind == K(LessThanEqualsToken) || kind == K(GreaterThanToken) || kind == K(GreaterThanEqualsToken);
}

bool cs_pattern_list_abort(CsSyntaxKind kind, bool case_label, bool switch_arm) {
    if (kind == K(CloseParenToken) || kind == K(CloseBraceToken) || kind == K(CloseBracketToken) ||
        kind == K(SemicolonToken)) return true;
    return (kind == K(ColonToken) && (case_label || switch_arm)) ||
           (kind == K(EqualsGreaterThanToken) && switch_arm);
}

CsGreenNode* cs_pattern_switch_expression(void* parser, const CsUsingParserOps* tokens, const CsSwitchExpressionOps* ops,
                                            CsSyntaxArena* arena, CsSyntaxBuilder* arms, CsGreenNode* governing,
                                            CsGreenNode* keyword) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBraceToken));
    while (tokens->peek(parser, 0)->kind != K(CloseBraceToken)) {
        CsGreenNode* errant_case = tokens->peek(parser, 0)->kind == K(CaseKeyword)
            ? ops->unexpected_case(parser, tokens->eat_any(parser)) : NULL;
        CsGreenNode* pattern = ops->pattern(parser);
        CsGreenNode* guard = ops->guard(parser);
        CsGreenNode* arrow = tokens->peek(parser, 0)->kind == K(ColonToken)
            ? ops->eat_as(parser, K(EqualsGreaterThanToken)) : tokens->eat(parser, K(EqualsGreaterThanToken));
        CsGreenNode* expression = tokens->expression(parser);
        CsGreenNode* arm = cs_factory_make_SwitchExpressionArm(pattern, guard, arrow, expression);
        if (!errant_case && arm->full_width == 0 && tokens->peek(parser, 0)->kind != K(CommaToken))
            break;

        if (errant_case) arm = ops->skip_leading(parser, arm, errant_case);
        if (!cs_green_builder_add(arms, arm)) return NULL;
        const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
        if (next != K(CloseBraceToken)) {
            CsGreenNode* comma = next == K(SemicolonToken)
                ? ops->eat_as(parser, K(CommaToken)) : tokens->eat(parser, K(CommaToken));
            if (!cs_green_builder_add(arms, comma)) return NULL;
        }
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, arms, &list)) return NULL;
    return cs_factory_make_SwitchExpression(governing, keyword, open, list, tokens->eat(parser, K(CloseBraceToken)));
}

bool cs_pattern_expression_to_type(CsGreenNode* expression, const CsPatternConversion* fields, CsGreenNode** type) {
    switch (expression->kind) {
    case K(IdentifierName):
    case K(GenericName):
    case K(AliasQualifiedName):
        *type = expression;
        return true;
    case K(SimpleMemberAccessExpression):
    case K(PointerMemberAccessExpression): {
        CsGreenNode* dot = pattern_field(expression, fields->operator_token);
        CsGreenNode* left;
        if (dot->kind == K(DotToken) &&
            cs_pattern_expression_to_type(pattern_field(expression, fields->expression), fields, &left)) {
            *type = cs_factory_make_QualifiedName(left, dot, pattern_field(expression, fields->name));
            return true;
        }
        break;
    }
    default:
        break;
    }
    *type = NULL;
    return false;
}

bool cs_pattern_type_to_expression(CsGreenNode* type, const CsPatternConversion* fields, bool permit_arguments,
                                    CsGreenNode** expression) {
    switch (type->kind) {
    case K(GenericName):
        *expression = type;
        return permit_arguments;
    case K(IdentifierName):
        *expression = type;
        return true;
    case K(QualifiedName): {
        CsGreenNode* right = pattern_field(type, fields->right);
        if (permit_arguments || right->kind != K(GenericName)) {
            CsGreenNode* left = pattern_field(type, fields->left);
            CsGreenNode* converted;
            if (cs_pattern_type_to_expression(left, fields, true, &converted)) left = converted;
            *expression = cs_factory_make_MemberAccessExpression(K(SimpleMemberAccessExpression), left,
                                                                  pattern_field(type, fields->dot), right);
            return true;
        }
        break;
    }
    default:
        break;
    }
    *expression = NULL;
    return false;
}

CsGreenNode* cs_pattern_as_type(CsGreenNode* pattern, const CsPatternConversion* fields) {
    switch (pattern->kind) {
    case K(ConstantPattern): {
        CsGreenNode* type;
        return cs_pattern_expression_to_type(pattern_field(pattern, fields->expression), fields, &type) ? type : pattern;
    }
    case K(TypePattern):
        return pattern_field(pattern, fields->type);
    case K(DiscardPattern):
        return cs_factory_make_IdentifierName(fields->identifier(pattern_field(pattern, fields->underscore)));
    default:
        return pattern;
    }
}

CsGreenNode* cs_pattern_as_expression(CsGreenNode* pattern, const CsPatternConversion* fields, bool permit_arguments) {
    switch (pattern->kind) {
    case K(ConstantPattern):
        return pattern_field(pattern, fields->expression);
    case K(TypePattern): {
        CsGreenNode* expression;
        return cs_pattern_type_to_expression(pattern_field(pattern, fields->type), fields, permit_arguments, &expression)
            ? expression : pattern;
    }
    case K(DiscardPattern):
        return cs_factory_make_IdentifierName(fields->identifier(pattern_field(pattern, fields->underscore)));
    default:
        return pattern;
    }
}

bool cs_pattern_scan_designation(void* parser, const CsUsingParserOps* tokens, bool tuple,
                                 bool (*identifier)(void*)) {
    const CsSyntaxKind first = tokens->peek(parser, 0)->kind;
    if (first == K(IdentifierToken)) {
        const bool match = identifier(parser);
        tokens->eat_any(parser);
        return match;
    }
    if (!tuple || first != K(OpenParenToken)) return false;

    bool comma = false;
    do {
        tokens->eat_any(parser);
        if (!cs_pattern_scan_designation(parser, tokens, true, identifier)) return false;
        const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
        if (next == K(CloseParenToken)) {
            tokens->eat_any(parser);
            return comma;
        }
        if (next != K(CommaToken)) return false;
        comma = true;
    } while (true);
}

bool cs_pattern_valid_designation(void* parser, const CsUsingParserOps* tokens, bool switch_arm,
                                   bool (*expression_after)(void*)) {
    const CsGreenNode* token = tokens->peek(parser, 0);
    if (token->kind != K(IdentifierToken)) return false;
    if (token->contextual_kind == K(WhenKeyword)) return !switch_arm;
    if (token->contextual_kind != K(AndKeyword) && token->contextual_kind != K(OrKeyword)) return true;

    const CsSyntaxKind next = tokens->peek(parser, 1)->kind;
    switch (next) {
    case K(CloseBraceToken):
    case K(CloseBracketToken):
    case K(CloseParenToken):
    case K(CommaToken):
    case K(SemicolonToken):
    case K(QuestionToken):
    case K(ColonToken):
        return true;
    case K(LessThanEqualsToken):
    case K(LessThanToken):
    case K(GreaterThanEqualsToken):
    case K(GreaterThanToken):
    case K(IdentifierToken):
    case K(OpenBraceToken):
    case K(OpenParenToken):
    case K(OpenBracketToken):
        return false;
    default:
        return cs_fact_is_binary_expression(next) || !expression_after(parser);
    }
}

bool cs_pattern_type_start(void* parser, const CsUsingParserOps* tokens, bool (*tuple)(void*),
                            bool (*pointer)(void*)) {
    const CsGreenNode* token = tokens->peek(parser, 0);
    if (cs_fact_is_predefined_type(token->kind)) return true;
    if (token->kind == K(IdentifierToken) && token->contextual_kind != K(UnderscoreToken) &&
        (token->contextual_kind != K(NameOfKeyword) || tokens->peek(parser, 1)->kind != K(OpenParenToken)))
        return true;
    return tuple(parser) || pointer(parser);
}

#undef K
