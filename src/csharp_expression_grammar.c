#include "csharp_expression_grammar.h"

#include "csharp_member_grammar.h"

#include "csharp_syntax_constructors.h"
#include "csharp_syntax_kind_facts.h"
#include "csharp_syntax_metadata.h"

#define K(name) CS_SYNTAX_KIND_##name

bool cs_expression_possible(void* parser, const CsUsingParserOps* tokens, const CsExpressionStartOps* ops,
                             bool allow_binary, bool allow_assignment) {
    const CsGreenNode* token = tokens->peek(parser, 0);
    const CsSyntaxKind tk = token->kind;
    // case SyntaxKind.DotToken when ops->dot_dot(parser): (otherwise a dot goes to the default section)
    if (tk == K(DotToken) && ops->dot_dot(parser)) return true;
    switch (tk) {
        case K(TypeOfKeyword):
        case K(DefaultKeyword):
        case K(SizeOfKeyword):
        case K(MakeRefKeyword):
        case K(RefTypeKeyword):
        case K(CheckedKeyword):
        case K(UncheckedKeyword):
        case K(RefValueKeyword):
        case K(ArgListKeyword):
        case K(BaseKeyword):
        case K(FalseKeyword):
        case K(ThisKeyword):
        case K(TrueKeyword):
        case K(NullKeyword):
        case K(OpenParenToken):
        case K(NumericLiteralToken):
        case K(StringLiteralToken):
        case K(Utf8StringLiteralToken):
        case K(SingleLineRawStringLiteralToken):
        case K(Utf8SingleLineRawStringLiteralToken):
        case K(MultiLineRawStringLiteralToken):
        case K(Utf8MultiLineRawStringLiteralToken):
        case K(InterpolatedStringToken):
        case K(InterpolatedStringStartToken):
        case K(InterpolatedVerbatimStringStartToken):
        case K(InterpolatedSingleLineRawStringStartToken):
        case K(InterpolatedMultiLineRawStringStartToken):
        case K(CharacterLiteralToken):
        case K(NewKeyword):
        case K(DelegateKeyword):
        case K(ColonColonToken):  // bad aliased name
        case K(ThrowKeyword):
        case K(StackAllocKeyword):
        case K(RefKeyword):
        case K(OpenBracketToken):  // attributes on a lambda, or a collection expression.
            return true;
        case K(StaticKeyword):
            return ops->anonymous_or_lambda(parser);
        case K(IdentifierToken):
            // Specifically allow the from contextual keyword, because it can always be the start of an
            // expression (whether it is used as an identifier or a keyword).
            return ops->identifier(parser) || token->contextual_kind == K(FromKeyword);
        default:
            return cs_fact_is_predefined_type(tk) || cs_fact_is_any_unary_expression(tk) ||
                   (allow_binary && cs_fact_is_binary_expression(tk)) ||
                   (allow_assignment && cs_fact_is_assignment_expression_operator_token(tk));
    }
}

bool cs_expression_invalid_subexpression(CsSyntaxKind kind) {
    switch (kind) {
        case K(BreakKeyword):
        case K(CaseKeyword):
        case K(CatchKeyword):
        case K(ConstKeyword):
        case K(ContinueKeyword):
        case K(DoKeyword):
        case K(FinallyKeyword):
        case K(ForKeyword):
        case K(ForEachKeyword):
        case K(GotoKeyword):
        case K(IfKeyword):
        case K(ElseKeyword):
        case K(LockKeyword):
        case K(ReturnKeyword):
        case K(SwitchKeyword):
        case K(TryKeyword):
        case K(UsingKeyword):
        case K(WhileKeyword):
            return true;
        default:
            return false;
    }
}

bool cs_expression_right_associative(CsSyntaxKind op) {
    switch (op) {
        case K(SimpleAssignmentExpression):
        case K(AddAssignmentExpression):
        case K(SubtractAssignmentExpression):
        case K(MultiplyAssignmentExpression):
        case K(DivideAssignmentExpression):
        case K(ModuloAssignmentExpression):
        case K(AndAssignmentExpression):
        case K(ExclusiveOrAssignmentExpression):
        case K(OrAssignmentExpression):
        case K(LeftShiftAssignmentExpression):
        case K(RightShiftAssignmentExpression):
        case K(UnsignedRightShiftAssignmentExpression):
        case K(CoalesceAssignmentExpression):
        case K(CoalesceExpression):
            return true;
        default:
            return false;
    }
}

CsExpressionPrecedence cs_expression_precedence(CsSyntaxKind op) {
    switch (op) {
        case K(QueryExpression):
            return CS_EXPR_Expression;
        case K(ParenthesizedLambdaExpression):
        case K(SimpleLambdaExpression):
        case K(AnonymousMethodExpression):
            return CS_EXPR_Lambda;
        case K(SimpleAssignmentExpression):
        case K(AddAssignmentExpression):
        case K(SubtractAssignmentExpression):
        case K(MultiplyAssignmentExpression):
        case K(DivideAssignmentExpression):
        case K(ModuloAssignmentExpression):
        case K(AndAssignmentExpression):
        case K(ExclusiveOrAssignmentExpression):
        case K(OrAssignmentExpression):
        case K(LeftShiftAssignmentExpression):
        case K(RightShiftAssignmentExpression):
        case K(UnsignedRightShiftAssignmentExpression):
        case K(CoalesceAssignmentExpression):
            return CS_EXPR_Assignment;
        case K(CoalesceExpression):
        case K(ThrowExpression):
            return CS_EXPR_Coalescing;
        case K(LogicalOrExpression):
            return CS_EXPR_ConditionalOr;
        case K(LogicalAndExpression):
            return CS_EXPR_ConditionalAnd;
        case K(BitwiseOrExpression):
            return CS_EXPR_LogicalOr;
        case K(ExclusiveOrExpression):
            return CS_EXPR_LogicalXor;
        case K(BitwiseAndExpression):
            return CS_EXPR_LogicalAnd;
        case K(EqualsExpression):
        case K(NotEqualsExpression):
            return CS_EXPR_Equality;
        case K(LessThanExpression):
        case K(LessThanOrEqualExpression):
        case K(GreaterThanExpression):
        case K(GreaterThanOrEqualExpression):
        case K(IsExpression):
        case K(AsExpression):
        case K(IsPatternExpression):
            return CS_EXPR_Relational;
        case K(SwitchExpression):
        case K(WithExpression):
            return CS_EXPR_Switch;
        case K(LeftShiftExpression):
        case K(RightShiftExpression):
        case K(UnsignedRightShiftExpression):
            return CS_EXPR_Shift;
        case K(AddExpression):
        case K(SubtractExpression):
            return CS_EXPR_Additive;
        case K(MultiplyExpression):
        case K(DivideExpression):
        case K(ModuloExpression):
            return CS_EXPR_Multiplicative;
        case K(UnaryPlusExpression):
        case K(UnaryMinusExpression):
        case K(BitwiseNotExpression):
        case K(LogicalNotExpression):
        case K(PreIncrementExpression):
        case K(PreDecrementExpression):
        case K(TypeOfExpression):
        case K(SizeOfExpression):
        case K(CheckedExpression):
        case K(UncheckedExpression):
        case K(MakeRefExpression):
        case K(RefValueExpression):
        case K(RefTypeExpression):
        case K(AwaitExpression):
        case K(IndexExpression):
            return CS_EXPR_Unary;
        case K(CastExpression):
            return CS_EXPR_Cast;
        case K(PointerIndirectionExpression):
            return CS_EXPR_PointerIndirection;
        case K(AddressOfExpression):
            return CS_EXPR_AddressOf;
        case K(RangeExpression):
            return CS_EXPR_Range;
        case K(ConditionalExpression):
            return CS_EXPR_Expression;
        case K(AliasQualifiedName):
        case K(AnonymousObjectCreationExpression):
        case K(ArgListExpression):
        case K(ArrayCreationExpression):
        case K(BaseExpression):
        case K(CharacterLiteralExpression):
        case K(CollectionExpression):
        case K(ConditionalAccessExpression):
        case K(DeclarationExpression):
        case K(DefaultExpression):
        case K(DefaultLiteralExpression):
        case K(ElementAccessExpression):
        case K(FalseLiteralExpression):
        case K(FieldExpression):
        case K(GenericName):
        case K(IdentifierName):
        case K(ImplicitArrayCreationExpression):
        case K(ImplicitStackAllocArrayCreationExpression):
        case K(ImplicitObjectCreationExpression):
        case K(InterpolatedStringExpression):
        case K(InvocationExpression):
        case K(NullLiteralExpression):
        case K(NumericLiteralExpression):
        case K(ObjectCreationExpression):
        case K(ParenthesizedExpression):
        case K(PointerMemberAccessExpression):
        case K(PostDecrementExpression):
        case K(PostIncrementExpression):
        case K(PredefinedType):
        case K(RefExpression):
        case K(SimpleMemberAccessExpression):
        case K(StackAllocArrayCreationExpression):
        case K(StringLiteralExpression):
        case K(Utf8StringLiteralExpression):
        case K(SuppressNullableWarningExpression):
        case K(ThisExpression):
        case K(TrueLiteralExpression):
        case K(TupleExpression):
            return CS_EXPR_Primary;
        default:
            return CS_EXPR_Primary;
    }
}

CsGreenNode* cs_expression_statement(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                      CsGreenNode* attributes, CsGreenNode* expression, bool script) {
    CsGreenNode* semicolon = script && tokens->peek(parser, 0)->kind == K(EndOfFileToken)
        ? cs_green_missing_token(arena, K(SemicolonToken), NULL, NULL)
        : tokens->eat(parser, K(SemicolonToken));
    return cs_factory_make_ExpressionStatement(attributes, expression, semicolon);
}

static CsGreenNode* expression_expand(void* parser, const CsExpressionContinueOps* ops,
                                       CsGreenNode* left, CsExpressionPrecedence minimum) {
    const CsExpressionOperator op = ops->get_operator(parser);
    if (op.token == K(None)) return NULL;
    const CsExpressionPrecedence precedence = cs_expression_precedence(op.expression);
    if (precedence < minimum || (precedence == minimum && !cs_expression_right_associative(op.expression)))
        return NULL;

    CsGreenNode* token = ops->eat_operator(parser, op.token);
    // A pattern or block-bodied lambda may leave a tighter operator for this level.
    if (precedence > cs_expression_precedence(left->kind))
        token = ops->precedence_error(parser, token, left->kind == K(IsPatternExpression));

    switch (op.expression) {
    case K(AsExpression):
        return cs_factory_make_BinaryExpression(op.expression, left, token, ops->as_type(parser));
    case K(IsExpression):
    case K(SwitchExpression):
    case K(WithExpression):
        return ops->special(parser, op.expression, left, token);
    case K(RangeExpression): {
        CsGreenNode* right = ops->can_start(parser) ? ops->subexpression(parser, CS_EXPR_Range) : NULL;
        return cs_factory_make_RangeExpression(left, token, right);
    }
    default:
        break;
    }
    if (cs_fact_is_assignment_expression_operator_token(token->kind))
        return ops->special(parser, op.expression, left, token);
    if (cs_fact_is_binary_expression(token->kind))
        return cs_factory_make_BinaryExpression(op.expression, left, token, ops->subexpression(parser, precedence));
    return NULL;
}

CsGreenNode* cs_expression_continue(void* parser, const CsUsingParserOps* tokens, const CsExpressionContinueOps* ops,
                                     CsGreenNode* left, CsExpressionPrecedence precedence) {
    CsGreenNode* expanded;
    while ((expanded = expression_expand(parser, ops, left, precedence)) != NULL)
        left = expanded;

    if (tokens->peek(parser, 0)->kind == K(QuestionToken) && precedence <= CS_EXPR_Conditional)
        return ops->conditional(parser, left);
    return left;
}

bool cs_expression_dot_pair(const CsGreenNode* first, const CsGreenNode* second) {
    return first->kind == K(DotToken) && second->kind == K(DotToken) && cs_member_adjacent(first, second);
}

static CsSyntaxKind right_shift_operator(void* parser, const CsUsingParserOps* tokens, const CsGreenNode* first) {
    const CsGreenNode* second = tokens->peek(parser, 1);
    if ((second->kind != K(GreaterThanToken) && second->kind != K(GreaterThanEqualsToken)) ||
        !cs_member_adjacent(first, second)) return K(GreaterThanToken);
    if (second->kind == K(GreaterThanEqualsToken)) return K(GreaterThanGreaterThanEqualsToken);

    const CsGreenNode* third = tokens->peek(parser, 2);
    if (cs_member_adjacent(second, third)) {
        if (third->kind == K(GreaterThanToken)) return K(GreaterThanGreaterThanGreaterThanToken);
        if (third->kind == K(GreaterThanEqualsToken)) return K(GreaterThanGreaterThanGreaterThanEqualsToken);
    }
    return K(GreaterThanGreaterThanToken);
}

CsExpressionOperator cs_expression_operator(void* parser, const CsUsingParserOps* tokens) {
    const CsGreenNode* first = tokens->peek(parser, 0);
    if (first->kind == K(DotToken) && cs_expression_dot_pair(first, tokens->peek(parser, 1)))
        return (CsExpressionOperator){K(DotDotToken), K(RangeExpression)};
    CsSyntaxKind kind = first->contextual_kind;
    if (kind == K(GreaterThanToken)) kind = right_shift_operator(parser, tokens, first);
    if (cs_fact_is_binary_expression(kind))
        return (CsExpressionOperator){kind, cs_fact_get_binary_expression(kind)};
    if (cs_fact_is_assignment_expression_operator_token(kind))
        return (CsExpressionOperator){kind, cs_fact_get_assignment_expression(kind)};

    if ((kind == K(SwitchKeyword) || kind == K(WithKeyword)) && tokens->peek(parser, 1)->kind == K(OpenBraceToken))
        return (CsExpressionOperator){kind, kind == K(SwitchKeyword) ? K(SwitchExpression) : K(WithExpression)};
    return (CsExpressionOperator){K(None), K(None)};
}

CsGreenNode* cs_expression_eat_operator(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                        CsSyntaxKind kind, CsGreenNode* (*triple_dot_error)(void*, CsGreenNode*)) {
    switch (kind) {
    case K(DotDotToken):
    case K(GreaterThanGreaterThanToken):
    case K(GreaterThanGreaterThanEqualsToken):
    case K(GreaterThanGreaterThanGreaterThanToken):
    case K(GreaterThanGreaterThanGreaterThanEqualsToken):
        break;
    default:
        return tokens->eat_contextual(parser, kind);
    }

    CsGreenNode* first = tokens->eat_any(parser);
    if (kind == K(GreaterThanGreaterThanGreaterThanToken) || kind == K(GreaterThanGreaterThanGreaterThanEqualsToken))
        tokens->eat_any(parser);
    CsGreenNode* last = tokens->eat_any(parser);
    CsGreenNode* merged = cs_green_default_token(arena, kind, first->leading, last->trailing);
    if (kind != K(DotDotToken)) return merged;

    const CsGreenNode* third = tokens->peek(parser, 0);
    if (!cs_expression_dot_pair(last, third)) return merged;
    merged = triple_dot_error(parser, merged);
    // Skip a stray third dot, leaving four dots available as two range operators.
    if (!cs_expression_dot_pair(third, tokens->peek(parser, 1)))
        merged = tokens->skip_trailing(parser, merged, tokens->eat_any(parser));
    return merged;
}

static bool expression_collection_branch(CsSyntaxBuilder* pending, CsGreenNode* expression, unsigned field,
                                         bool* found) {
    *found = false;
    if (!cs_green_builder_add(pending, expression)) return false;
    while (pending->count) {
        const CsGreenNode* node = ((CsGreenNode**)pending->data)[--pending->count];
        if (node->kind == K(ConditionalExpression)) {
            const int slot = cs_factory_field_slot(K(ConditionalExpression), field);
            const CsGreenNode* branch = node->slots[slot];
            const CsGreenNode* first = branch ? cs_green_terminal(branch, false, false) : NULL;
            if (first && first->kind == K(OpenBracketToken)) {
                *found = true;
                return true;
            }
        }
        if (node->type == CS_GREEN_TOKEN || node->type == CS_GREEN_TRIVIA) continue;
        for (int i = 0; i < node->slot_count; ++i) {
            if (node->slots[i] && !cs_green_builder_add(pending, node->slots[i])) return false;
        }
    }
    return true;
}

CsGreenNode* cs_expression_conditional(void* parser, const CsUsingParserOps* tokens,
                                        const CsConditionalExpressionOps* ops, void* context, CsSyntaxArena* arena,
                                        CsSyntaxBuilder* pending, CsGreenNode* left) {
    CsGreenNode* question = tokens->eat_any(parser);
    ops->mark(context, false);
    CsGreenNode* when_true = ops->branch(parser, false);

    // Reinterpret a nested ?[ as conditional access if that restores the outer colon.
    if (tokens->peek(parser, 0)->kind != K(ColonToken) && !ops->forced_access(parser)) {
        bool collection;
        if (!expression_collection_branch(pending, when_true, ops->when_true_field, &collection)) return NULL;
        if (collection) {
            ops->mark(context, true);
            ops->rewind(context, false);
            CsGreenNode* retry = ops->branch(parser, true);
            if (tokens->peek(parser, 0)->kind == K(ColonToken)) when_true = retry;
            else ops->rewind(context, true);
            ops->release_retry(context);
        }
    }

    if (tokens->peek(parser, 0)->kind == K(EndOfFileToken) && ops->interpolation_colon(parser)) {
        CsGreenNode* colon = cs_green_missing_token(arena, K(ColonToken), NULL, NULL);
        CsGreenNode* identifier = cs_green_missing_token(arena, K(IdentifierToken), NULL, NULL);
        CsGreenNode* when_false = cs_factory_make_IdentifierName(identifier);
        CsGreenNode* expression = cs_factory_make_ConditionalExpression(left, question, when_true, colon, when_false);
        return ops->interpolation_error(parser, expression);
    }
    CsGreenNode* colon = tokens->eat(parser, K(ColonToken));
    CsGreenNode* when_false = ops->branch(parser, false);
    return cs_factory_make_ConditionalExpression(left, question, when_true, colon, when_false);
}

static CsGreenNode* expression_unary_or_primary(void* parser, const CsUsingParserOps* tokens,
                                                const CsUnaryExpressionOps* ops, CsExpressionPrecedence precedence,
                                                CsSyntaxKind kind) {
    if (kind != K(RefKeyword) && kind != K(OutKeyword) && cs_fact_is_prefix_unary_expression(kind)) {
        const CsSyntaxKind op = cs_fact_get_prefix_unary_expression(kind);
        CsGreenNode* token = tokens->eat_any(parser);
        CsGreenNode* operand = ops->subexpression(parser, cs_expression_precedence(op));
        return cs_factory_make_PrefixUnaryExpression(op, token, operand);
    }

    if (kind == K(DotToken) && cs_expression_dot_pair(tokens->peek(parser, 0), tokens->peek(parser, 1))) {
        CsGreenNode* range = ops->eat_range(parser);
        CsGreenNode* right = ops->can_start(parser) ? ops->subexpression(parser, CS_EXPR_Range) : NULL;
        return cs_factory_make_RangeExpression(NULL, range, right);
    }
    if (ops->await_expression(parser)) {
        CsGreenNode* keyword = tokens->eat_contextual(parser, K(AwaitKeyword));
        CsGreenNode* operand = ops->subexpression(parser, CS_EXPR_Unary);
        return cs_factory_make_AwaitExpression(keyword, operand);
    }
    if (ops->query(parser)) return ops->query_expression(parser, precedence);
    if (tokens->peek(parser, 0)->contextual_kind == K(FromKeyword) && ops->in_query(parser))
        return ops->invalid_from(parser);

    if (kind == K(ThrowKeyword)) {
        CsGreenNode* result = ops->throw_expression(parser);
        return precedence <= CS_EXPR_Coalescing ? result : ops->invalid(parser, result, kind);
    }

    if (ops->deconstruction(parser, precedence)) return ops->declaration(parser);
    return ops->primary(parser, precedence);
}

CsGreenNode* cs_expression_subexpression(void* parser, const CsUsingParserOps* tokens,
                                          const CsUnaryExpressionOps* ops, CsExpressionPrecedence precedence) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    if (cs_expression_invalid_subexpression(kind)) return ops->invalid(parser, ops->missing_name(parser), kind);

    CsGreenNode* left = expression_unary_or_primary(parser, tokens, ops, precedence, kind);
    return ops->continued(parser, left, precedence);
}

static CsGreenNode* builtin_expression(void* parser, const CsUsingParserOps* tokens,
                                        const CsPrimaryExpressionOps* ops, CsSyntaxKind kind) {
    CsGreenNode* keyword = kind == K(RefValueKeyword) ? tokens->eat(parser, kind) : tokens->eat_any(parser);
    if (kind == K(DefaultKeyword) && tokens->peek(parser, 0)->kind != K(OpenParenToken))
        return cs_factory_make_LiteralExpression(K(DefaultLiteralExpression), keyword);

    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    if (kind == K(RefValueKeyword)) {
        CsGreenNode* operand = ops->parse(parser, CS_PRIMARY_EXPRESSION);
        CsGreenNode* comma = tokens->eat(parser, K(CommaToken));
        CsGreenNode* type = ops->type(parser, false);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        return cs_factory_make_RefValueExpression(keyword, open, operand, comma, type, close);
    }

    const bool type_operand = kind == K(TypeOfKeyword) || kind == K(DefaultKeyword) || kind == K(SizeOfKeyword);
    CsGreenNode* operand = type_operand ? ops->type(parser, kind == K(TypeOfKeyword))
                                       : ops->parenthesized_expression(parser);
    CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
    switch (kind) {
    case K(TypeOfKeyword): return cs_factory_make_TypeOfExpression(keyword, open, operand, close);
    case K(DefaultKeyword): return cs_factory_make_DefaultExpression(keyword, open, operand, close);
    case K(SizeOfKeyword): return cs_factory_make_SizeOfExpression(keyword, open, operand, close);
    case K(MakeRefKeyword): return cs_factory_make_MakeRefExpression(keyword, open, operand, close);
    case K(RefTypeKeyword): return cs_factory_make_RefTypeExpression(keyword, open, operand, close);
    default:
        return cs_factory_make_CheckedExpression(kind == K(CheckedKeyword) ? K(CheckedExpression) :
                                                  K(UncheckedExpression), keyword, open, operand, close);
    }
}

CsGreenNode* cs_expression_primary(void* parser, const CsUsingParserOps* tokens, const CsPrimaryExpressionOps* ops,
                                    CsExpressionPrecedence precedence) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    switch (kind) {
    case K(TypeOfKeyword):
    case K(DefaultKeyword):
    case K(SizeOfKeyword):
    case K(MakeRefKeyword):
    case K(RefTypeKeyword):
    case K(RefValueKeyword):
    case K(CheckedKeyword):
    case K(UncheckedKeyword):
        return builtin_expression(parser, tokens, ops, kind);
    case K(NewKeyword): return ops->parse(parser, CS_PRIMARY_NEW);
    case K(StackAllocKeyword): return ops->parse(parser, CS_PRIMARY_STACKALLOC);
    case K(ColonColonToken):
        return ops->parse(parser, CS_PRIMARY_NAME);
    case K(EqualsGreaterThanToken):
        return ops->parse(parser, CS_PRIMARY_LAMBDA);
    case K(StaticKeyword):
        if (ops->anonymous(parser)) return ops->parse(parser, CS_PRIMARY_ANONYMOUS);
        if (ops->lambda(parser, precedence)) return ops->parse(parser, CS_PRIMARY_LAMBDA);
        return ops->error(parser, NULL, CS_PRIMARY_CURRENT_TEXT, kind);
    case K(IdentifierToken): {
        if (!ops->identifier(parser)) return ops->error(parser, NULL, CS_PRIMARY_CURRENT_TEXT, kind);
        if (ops->anonymous(parser)) return ops->parse(parser, CS_PRIMARY_ANONYMOUS);
        if (ops->lambda(parser, precedence)) {
            CsGreenNode* lambda = ops->parse(parser, CS_PRIMARY_TRY_LAMBDA);
            if (lambda) return lambda;
        }
        if (ops->deconstruction(parser, precedence)) return ops->parse(parser, CS_PRIMARY_DECLARATION);
        if (ops->field(parser) && tokens->peek(parser, 1)->kind != K(ColonColonToken))
            return cs_factory_make_FieldExpression(tokens->eat_contextual(parser, K(FieldKeyword)));
        return ops->parse(parser, CS_PRIMARY_NAME);
    }
    case K(OpenBracketToken):
        return ops->parse(parser, ops->lambda(parser, precedence) ? CS_PRIMARY_LAMBDA : CS_PRIMARY_COLLECTION);
    case K(ThisKeyword):
        return cs_factory_make_ThisExpression(tokens->eat_any(parser));
    case K(BaseKeyword):
        return cs_factory_make_BaseExpression(tokens->eat_any(parser));
    case K(ArgListKeyword):
    case K(FalseKeyword):
    case K(TrueKeyword):
    case K(NullKeyword):
    case K(NumericLiteralToken):
    case K(StringLiteralToken):
    case K(Utf8StringLiteralToken):
    case K(CharacterLiteralToken):
        return cs_factory_make_LiteralExpression(cs_fact_get_literal_expression(kind), tokens->eat_any(parser));
    case K(InterpolatedStringStartToken):
    case K(InterpolatedVerbatimStringStartToken):
    case K(InterpolatedSingleLineRawStringStartToken):
    case K(InterpolatedMultiLineRawStringStartToken):
        return ops->error(parser, NULL, CS_PRIMARY_CURRENT_TEXT, kind);
    case K(InterpolatedStringToken):
        return ops->parse(parser, CS_PRIMARY_INTERPOLATED);
    case K(SingleLineRawStringLiteralToken):
    case K(Utf8SingleLineRawStringLiteralToken):
    case K(MultiLineRawStringLiteralToken):
    case K(Utf8MultiLineRawStringLiteralToken):
        return ops->parse(parser, CS_PRIMARY_RAW);
    case K(OpenParenToken):
        if (ops->lambda(parser, precedence)) {
            CsGreenNode* lambda = ops->parse(parser, CS_PRIMARY_TRY_LAMBDA);
            if (lambda) return lambda;
        }
        return ops->parse(parser, CS_PRIMARY_PAREN);
    case K(DelegateKeyword):
        return ops->parse(parser, ops->lambda(parser, precedence) ? CS_PRIMARY_LAMBDA : CS_PRIMARY_ANONYMOUS);
    case K(RefKeyword): {
        if (ops->lambda(parser, precedence)) return ops->parse(parser, CS_PRIMARY_LAMBDA);
        CsGreenNode* keyword = tokens->eat_any(parser);
        CsGreenNode* operand = ops->parse(parser, CS_PRIMARY_EXPRESSION);
        return ops->error(parser, cs_factory_make_RefExpression(keyword, operand), CS_PRIMARY_FIXED_TEXT, kind);
    }
    default:
        break;
    }

    if (cs_fact_is_predefined_type(kind)) {
        if (ops->lambda(parser, precedence)) return ops->parse(parser, CS_PRIMARY_LAMBDA);
        CsGreenNode* type = cs_factory_make_PredefinedType(tokens->eat_any(parser));
        if (tokens->peek(parser, 0)->kind == K(DotToken) && kind != K(VoidKeyword)) return type;
        return ops->error(parser, type, CS_PRIMARY_FIXED_TEXT, kind);
    }
    if (kind == K(EndOfFileToken)) return ops->error(parser, NULL, CS_PRIMARY_EXPECTED, kind);
    if (cs_fact_is_binary_expression(kind) || cs_fact_is_assignment_expression_operator_token(kind))
        return ops->error(parser, NULL, CS_PRIMARY_OPERATOR, kind);
    return ops->error(parser, NULL, CS_PRIMARY_FIXED_TEXT, kind);
}

CsGreenNode* cs_expression_postfix(void* parser, const CsUsingParserOps* tokens, const CsPostfixExpressionOps* ops,
                                    CsGreenNode* expression) {
    for (;;) {
        const CsGreenNode* next = tokens->peek(parser, 0);
        const CsSyntaxKind kind = next->kind;
        switch (kind) {
        case K(OpenParenToken):
            expression = cs_factory_make_InvocationExpression(expression, ops->arguments(parser, false));
            break;
        case K(OpenBracketToken):
            expression = cs_factory_make_ElementAccessExpression(expression, ops->arguments(parser, true));
            break;
        case K(PlusPlusToken):
        case K(MinusMinusToken):
            expression = cs_factory_make_PostfixUnaryExpression(cs_fact_get_postfix_unary_expression(kind), expression,
                                                                 tokens->eat_any(parser));
            break;
        case K(ColonColonToken):
            if (tokens->peek(parser, 1)->kind == K(IdentifierToken)) {
                CsGreenNode* dot = ops->alias_dot(parser);
                CsGreenNode* name = ops->name(parser);
                expression = cs_factory_make_MemberAccessExpression(K(SimpleMemberAccessExpression), expression,
                                                                     dot, name);
            } else {
                expression = tokens->skip_trailing(parser, expression, ops->stray_alias(parser));
            }
            break;
        case K(MinusGreaterThanToken): {
            CsGreenNode* arrow = tokens->eat_any(parser);
            CsGreenNode* name = ops->name(parser);
            expression = cs_factory_make_MemberAccessExpression(K(PointerMemberAccessExpression), expression,
                                                                 arrow, name);
            break;
        }
        case K(DotToken): {
            const CsGreenNode* after_dot = tokens->peek(parser, 1);
            if (cs_expression_dot_pair(next, after_dot)) return expression;

            // A declaration after a line break can follow an incomplete member access.
            const bool split_declaration = cs_green_list_any(next->trailing, K(EndOfLineTrivia)) &&
                after_dot->kind == K(IdentifierToken) && tokens->peek(parser, 2)->contextual_kind == K(IdentifierToken);
            CsGreenNode* dot = tokens->eat_any(parser);
            CsGreenNode* name = split_declaration ? ops->missing_name(parser) : ops->name(parser);
            expression = cs_factory_make_MemberAccessExpression(K(SimpleMemberAccessExpression), expression, dot, name);
            if (split_declaration) return expression;
            break;
        }
        case K(QuestionToken): {
            CsGreenNode* access = ops->conditional_access(parser, expression);
            if (!access) return expression;
            expression = access;
            break;
        }
        case K(ExclamationToken):
            expression = cs_factory_make_PostfixUnaryExpression(K(SuppressNullableWarningExpression), expression,
                                                                 tokens->eat_any(parser));
            break;
        default:
            return expression;
        }
    }
}

static CsGreenNode* dependent_access(void* parser, const CsUsingParserOps* tokens,
                                     const CsConditionalAccessOps* ops, CsGreenNode* expression) {
    switch (tokens->peek(parser, 0)->kind) {
    case K(OpenParenToken):
        return cs_factory_make_InvocationExpression(expression, ops->arguments(parser, false));
    case K(OpenBracketToken):
        return cs_factory_make_ElementAccessExpression(expression, ops->arguments(parser, true));
    case K(DotToken): {
        CsGreenNode* dot = tokens->eat_any(parser);
        return cs_factory_make_MemberAccessExpression(K(SimpleMemberAccessExpression), expression, dot,
                                                       ops->name(parser));
    }
    default:
        return NULL;
    }
}

static CsGreenNode* conditional_access_body(void* parser, const CsUsingParserOps* tokens,
                                            const CsConditionalAccessOps* ops, void* context,
                                            CsGreenNode* expression) {
    for (;;) {
        ops->mark(context);
        CsGreenNode* before = expression;
        while (tokens->peek(parser, 0)->kind == K(ExclamationToken))
            expression = cs_factory_make_PostfixUnaryExpression(K(SuppressNullableWarningExpression), expression,
                                                                 tokens->eat_any(parser));
        CsGreenNode* expanded = dependent_access(parser, tokens, ops, expression);
        if (expanded) {
            ops->release(context);
            expression = expanded;
            continue;
        }

        CsGreenNode* nested = ops->nested(parser, expression);
        if (nested) {
            ops->release(context);
            return nested;
        }
        const CsExpressionOperator op = cs_expression_operator(parser, tokens);
        if (cs_fact_is_assignment_expression_operator_token(op.token)) {
            CsGreenNode* assignment = ops->assignment(parser, op, expression);
            ops->release(context);
            return assignment;
        }

        // Trailing suppressions wrap the entire conditional access.
        ops->rewind(context);
        ops->release(context);
        return before;
    }
}

CsGreenNode* cs_expression_conditional_access(void* parser, const CsUsingParserOps* tokens,
                                               const CsConditionalAccessOps* ops, void* context, CsGreenNode* primary) {
    if (tokens->peek(parser, 0)->kind != K(QuestionToken)) return NULL;
    const CsGreenNode* next = tokens->peek(parser, 1);
    const bool member = next->kind == K(DotToken) && !cs_expression_dot_pair(next, tokens->peek(parser, 2));
    if (!member && (next->kind != K(OpenBracketToken) || !ops->element_binding(parser))) return NULL;

    CsGreenNode* question = tokens->eat_any(parser);
    CsGreenNode* binding;
    if (member) {
        CsGreenNode* dot = tokens->eat_any(parser);
        binding = cs_factory_make_MemberBindingExpression(dot, ops->name(parser));
    } else {
        binding = cs_factory_make_ElementBindingExpression(ops->arguments(parser, true));
    }
    CsGreenNode* body = conditional_access_body(parser, tokens, ops, context, binding);
    return cs_factory_make_ConditionalAccessExpression(primary, question, body);
}

bool cs_expression_argument_list_end(CsSyntaxKind kind) {
    return kind == K(CloseParenToken) || kind == K(CloseBracketToken);
}

bool cs_expression_argument_ref_kind(CsSyntaxKind kind) {
    return kind == K(RefKeyword) || kind == K(OutKeyword) || kind == K(InKeyword);
}

CsGreenNode* cs_expression_argument_list(void* parser, const CsUsingParserOps* tokens, const CsArgumentListOps* ops,
                                          bool indexer) {
    const CsSyntaxKind opening = indexer ? K(OpenBracketToken) : K(OpenParenToken);
    const CsSyntaxKind closing = indexer ? K(CloseBracketToken) : K(CloseParenToken);
    const CsSyntaxKind first = tokens->peek(parser, 0)->kind;
    CsGreenNode* open = first == K(OpenParenToken) || first == K(OpenBracketToken)
        ? ops->eat_as(parser, opening) : tokens->eat(parser, opening);

    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    CsGreenNode* arguments = NULL;
    if (next != K(SemicolonToken) && (next != closing || indexer))
        arguments = ops->items(parser, &open, indexer, next == closing);

    CsGreenNode* close = cs_expression_argument_list_end(tokens->peek(parser, 0)->kind)
        ? ops->eat_as(parser, closing) : tokens->eat(parser, closing);
    return indexer ? cs_factory_make_BracketedArgumentList(open, arguments, close)
                   : cs_factory_make_ArgumentList(open, arguments, close);
}

CsGreenNode* cs_expression_argument(void* parser, const CsUsingParserOps* tokens, const CsArgumentExpressionOps* ops,
                                     bool indexer) {
    CsGreenNode* name = NULL;
    if (tokens->peek(parser, 0)->kind == K(IdentifierToken) && tokens->peek(parser, 1)->kind == K(ColonToken)) {
        CsGreenNode* identifier = tokens->identifier_name(parser);
        name = cs_factory_make_NameColon(identifier, tokens->eat(parser, K(ColonToken)));
    }

    CsGreenNode* ref = NULL;
    const CsSyntaxKind modifier = tokens->peek(parser, 0)->kind;
    if (cs_expression_argument_ref_kind(modifier) && (modifier != K(RefKeyword) || !ops->ref_lambda(parser)))
        ref = tokens->eat_any(parser);

    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    CsGreenNode* expression = (next == K(CommaToken) || (indexer && next == K(CloseBracketToken)))
        ? ops->missing(parser, indexer) : ops->expression(parser, ref && ref->kind == K(OutKeyword));
    return cs_factory_make_Argument(name, ref, expression);
}

bool cs_expression_scan_simple_lambda(void* parser, const CsUsingParserOps* tokens,
                                       bool (*identifier)(void*, CsGreenNode*), CsExpressionPrecedence precedence) {
    if (precedence > CS_EXPR_Lambda) return false;
    int index = 1;
    for (;;) {
        CsGreenNode* token = tokens->peek(parser, index++);
        if (identifier(parser, token) || token->kind == K(CommaToken) || cs_member_parameter_modifier(token, true))
            continue;
        return token->kind == K(CloseParenToken) &&
               tokens->peek(parser, index)->kind == K(EqualsGreaterThanToken);
    }
}

bool cs_expression_scan_typed_lambda(void* parser, const CsUsingParserOps* tokens, const CsLambdaScanOps* ops) {
    for (;;) {
        // Advance past the opening parenthesis or comma.
        tokens->eat_any(parser);
        ops->attributes(parser);
        if (cs_member_parameter_modifier(tokens->peek(parser, 0), true)) ops->modifiers(parser);
        if (!ops->type(parser)) return false;
        ops->identifier(parser);

        if (tokens->try_eat(parser, K(EqualsToken))) {
            // Skip speculative default values except bracketed syntax, which can nest pathologically.
            if (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) return false;
            tokens->expression(parser);
        }

        const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
        if (next == K(CommaToken)) continue;
        return next == K(CloseParenToken) && tokens->peek(parser, 1)->kind == K(EqualsGreaterThanToken);
    }
}

static CsGreenNode* tuple_argument(void* parser, const CsUsingParserOps* tokens, const CsParenExpressionOps* ops,
                                    CsGreenNode* expression, bool first) {
    CsGreenNode* name = NULL;
    if (expression->kind == K(IdentifierName) && tokens->peek(parser, 0)->kind == K(ColonToken)) {
        name = cs_factory_make_NameColon(expression, tokens->eat_any(parser));
        expression = ops->element(parser, first);
    }
    return cs_factory_make_Argument(name, NULL, expression);
}

CsGreenNode* cs_expression_parenthesized(void* parser, const CsUsingParserOps* tokens, const CsParenExpressionOps* ops,
                                          void* checkpoint, CsSyntaxArena* arena, CsSyntaxBuilder* tuple) {
    const bool cast = ops->cast(parser);
    ops->rewind(checkpoint);
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    if (cast) {
        CsGreenNode* type = ops->type(parser);
        CsGreenNode* close = tokens->eat(parser, K(CloseParenToken));
        return cs_factory_make_CastExpression(open, type, close, ops->cast_operand(parser));
    }

    CsGreenNode* expression = ops->element(parser, true);
    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    if (next != K(CommaToken) && (next != K(ColonToken) || expression->kind != K(IdentifierName))) {
        expression = ops->recover(parser, expression);
        return cs_factory_make_ParenthesizedExpression(open, expression, tokens->eat(parser, K(CloseParenToken)));
    }

    if (!cs_green_builder_add(tuple, tuple_argument(parser, tokens, ops, expression, true))) return NULL;
    while (tokens->peek(parser, 0)->kind == K(CommaToken)) {
        if (!cs_green_builder_add(tuple, tokens->eat(parser, K(CommaToken)))) return NULL;
        CsGreenNode* element = ops->element(parser, false);
        if (!cs_green_builder_add(tuple, tuple_argument(parser, tokens, ops, element, false))) return NULL;
    }
    if (tuple->count == 1) {
        if (!cs_green_builder_add(tuple, cs_green_missing_token(arena, K(CommaToken), NULL, NULL)) ||
            !cs_green_builder_add(tuple, cs_factory_make_Argument(NULL, NULL, ops->missing_element(parser))))
            return NULL;
    }
    CsGreenNode* arguments;
    if (!cs_green_builder_list(arena, tuple, &arguments)) return NULL;
    return cs_factory_make_TupleExpression(open, arguments, tokens->eat(parser, K(CloseParenToken)));
}

bool cs_expression_await(void* parser, const CsUsingParserOps* tokens, bool asynchronous) {
    if (tokens->peek(parser, 0)->contextual_kind != K(AwaitKeyword)) return false;
    if (asynchronous) return true;

    const CsGreenNode* next = tokens->peek(parser, 1);
    switch (next->kind) {
    case K(IdentifierToken): return next->contextual_kind != K(WithKeyword);
    case K(NewKeyword):
    case K(ThisKeyword):
    case K(BaseKeyword):
    case K(DelegateKeyword):
    case K(TypeOfKeyword):
    case K(CheckedKeyword):
    case K(UncheckedKeyword):
    case K(DefaultKeyword):
    case K(TrueKeyword):
    case K(FalseKeyword):
    case K(StringLiteralToken):
    case K(SingleLineRawStringLiteralToken):
    case K(Utf8SingleLineRawStringLiteralToken):
    case K(MultiLineRawStringLiteralToken):
    case K(Utf8MultiLineRawStringLiteralToken):
    case K(InterpolatedStringToken):
    case K(Utf8StringLiteralToken):
    case K(InterpolatedStringStartToken):
    case K(InterpolatedVerbatimStringStartToken):
    case K(InterpolatedSingleLineRawStringStartToken):
    case K(InterpolatedMultiLineRawStringStartToken):
    case K(NumericLiteralToken):
    case K(NullKeyword):
    case K(CharacterLiteralToken):
        return true;
    default:
        return false;
    }
}

bool cs_expression_anonymous_method(void* parser, const CsUsingParserOps* tokens) {
    int index = 0;
    const CsGreenNode* token = tokens->peek(parser, index);
    while (token->kind == K(StaticKeyword) || token->contextual_kind == K(AsyncKeyword))
        token = tokens->peek(parser, ++index);
    return token->kind == K(DelegateKeyword) && tokens->peek(parser, index + 1)->kind != K(AsteriskToken);
}

bool cs_expression_deconstruction_start(const CsGreenNode* token, CsExpressionPrecedence precedence) {
    return precedence <= CS_EXPR_Assignment &&
           cs_fact_is_identifier_var_or_predefined_type(token->contextual_kind, token->kind);
}

bool cs_expression_scan_deconstruction(void* parser, const CsUsingParserOps* tokens, bool (*identifier)(void*)) {
    tokens->eat_any(parser);
    if (tokens->peek(parser, 0)->kind != K(OpenParenToken)) return false;

    size_t depth = 0;
    do {
        if (tokens->peek(parser, 0)->kind == K(OpenParenToken)) {
            ++depth;
            tokens->eat_any(parser);
            continue;
        }
        if (tokens->peek(parser, 0)->kind != K(IdentifierToken) || !identifier(parser)) return false;
        tokens->eat_any(parser);
        while (depth && tokens->try_eat(parser, K(CloseParenToken))) --depth;
        if (!depth) break;
        if (!tokens->try_eat(parser, K(CommaToken))) return false;
    } while (depth);
    return tokens->peek(parser, 0)->kind == K(EqualsToken);
}

CsGreenNode* cs_expression_assignment(void* parser, const CsUsingParserOps* tokens, CsSyntaxKind kind,
                                       CsGreenNode* left, CsGreenNode* op, bool (*lambda)(void*),
                                       CsGreenNode* (*rhs)(void*)) {
    CsGreenNode* right;
    if (kind == K(SimpleAssignmentExpression) && tokens->peek(parser, 0)->kind == K(RefKeyword) && !lambda(parser)) {
        CsGreenNode* ref = tokens->eat_any(parser);
        right = cs_factory_make_RefExpression(ref, tokens->expression(parser));
    } else {
        right = rhs(parser);
    }
    return cs_factory_make_AssignmentExpression(kind, left, op, right);
}

CsGreenNode* cs_expression_declaration(void* parser, const CsUsingParserOps* tokens, CsTypeParseMode mode,
                                        bool scoped, CsGreenNode* (*type)(void*, CsTypeParseMode),
                                        CsGreenNode* (*designation)(void*)) {
    CsGreenNode* keyword = scoped ? tokens->eat_contextual(parser, K(ScopedKeyword)) : NULL;
    CsGreenNode* declared_type = type(parser, mode);
    if (keyword) declared_type = cs_factory_make_ScopedType(keyword, declared_type);
    return cs_factory_make_DeclarationExpression(declared_type, designation(parser));
}

CsGreenNode* cs_expression_throw(void* parser, const CsUsingParserOps* tokens, CsGreenNode* (*operand)(void*)) {
    CsGreenNode* keyword = tokens->eat(parser, K(ThrowKeyword));
    return cs_factory_make_ThrowExpression(keyword, operand(parser));
}

CsGreenNode* cs_expression_is(CsGreenNode* left, CsGreenNode* op, CsGreenNode* right) {
    if (cs_factory_kind_derives_from(right->kind, "PatternSyntax"))
        return cs_factory_make_IsPatternExpression(left, op, right);
    return cs_factory_make_BinaryExpression(K(IsExpression), left, op, right);
}

CsGreenNode* cs_expression_collection(void* parser, const CsUsingParserOps* tokens,
                                       CsGreenNode* (*elements)(void*, CsGreenNode**)) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
    CsGreenNode* list = elements(parser, &open);
    return cs_factory_make_CollectionExpression(open, list, tokens->eat(parser, K(CloseBracketToken)));
}

CsGreenNode* cs_expression_collection_element(void* parser, const CsUsingParserOps* tokens,
                                               CsGreenNode* (*arguments)(void*), CsGreenNode* (*range)(void*)) {
    const CsGreenNode* first = tokens->peek(parser, 0);
    if (first->contextual_kind == K(WithKeyword) && tokens->peek(parser, 1)->kind == K(OpenParenToken)) {
        CsGreenNode* keyword = tokens->eat_contextual(parser, K(WithKeyword));
        return cs_factory_make_WithElement(keyword, arguments(parser));
    }
    if (first->kind == K(DotToken) && cs_expression_dot_pair(first, tokens->peek(parser, 1))) {
        CsGreenNode* spread = range(parser);
        return cs_factory_make_SpreadElement(spread, tokens->expression(parser));
    }
    return cs_factory_make_ExpressionElement(tokens->expression(parser));
}

bool cs_expression_implicit_object(void* parser, const CsUsingParserOps* tokens, bool (*tuple)(void*)) {
    tokens->eat_any(parser);
    if (!tuple(parser)) return true;
    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    return next != K(QuestionToken) && next != K(OpenBracketToken) && next != K(OpenParenToken);
}

CsGreenNode* cs_expression_anonymous_member(void* parser, const CsUsingParserOps* tokens,
                                             CsGreenNode* (*name)(void*)) {
    CsGreenNode* assignment = tokens->is_assignment(parser) ? name(parser) : NULL;
    return cs_factory_make_AnonymousObjectMemberDeclarator(assignment, tokens->expression(parser));
}

static CsGreenNode* implicit_array(void* parser, const CsUsingParserOps* tokens, const CsCreationExpressionOps* ops,
                                   CsSyntaxArena* arena, CsSyntaxBuilder* commas, CsGreenNode* keyword) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
    int previous = -1;
    while (ops->progress(parser, &previous)) {
        CsGreenNode* invalid = ops->invalid_size(parser);
        if (invalid) {
            CsGreenNode** last = commas->count ? &((CsGreenNode**)commas->data)[commas->count - 1] : &open;
            *last = tokens->skip_trailing(parser, *last, invalid);
        }
        if (tokens->peek(parser, 0)->kind != K(CommaToken)) break;
        if (!cs_green_builder_add(commas, tokens->eat_any(parser))) return NULL;
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, commas, &list)) return NULL;
    CsGreenNode* close = tokens->eat(parser, K(CloseBracketToken));
    return cs_factory_make_ImplicitArrayCreationExpression(keyword, open, list, close, ops->initializer(parser, true));
}

CsGreenNode* cs_expression_new(void* parser, const CsUsingParserOps* tokens, const CsCreationExpressionOps* ops,
                                CsSyntaxArena* arena, CsSyntaxBuilder* commas) {
    CsGreenNode* keyword = tokens->eat(parser, K(NewKeyword));
    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    if (next == K(OpenBraceToken)) {
        CsGreenNode* open = tokens->eat(parser, K(OpenBraceToken));
        CsGreenNode* members = ops->anonymous_members(parser, &open);
        return cs_factory_make_AnonymousObjectCreationExpression(keyword, open, members,
                                                                 tokens->eat(parser, K(CloseBraceToken)));
    }
    if (next == K(OpenBracketToken)) return implicit_array(parser, tokens, ops, arena, commas, keyword);

    CsGreenNode* type = ops->implicit_object(parser) ? NULL : ops->type(parser);
    if (type && type->kind == K(ArrayType)) {
        CsGreenNode* initializer = tokens->peek(parser, 0)->kind == K(OpenBraceToken)
            ? ops->initializer(parser, true) : NULL;
        return cs_factory_make_ArrayCreationExpression(keyword, type, initializer);
    }
    CsGreenNode* arguments = tokens->peek(parser, 0)->kind == K(OpenParenToken) ? ops->arguments(parser) : NULL;
    CsGreenNode* initializer = tokens->peek(parser, 0)->kind == K(OpenBraceToken)
        ? ops->initializer(parser, false) : NULL;
    if (!arguments && !initializer) {
        CsGreenNode* open = ops->missing_arguments(parser, type && !(type->flags & CS_GREEN_DIAGNOSTICS));
        CsGreenNode* close = cs_green_missing_token(arena, K(CloseParenToken), NULL, NULL);
        arguments = cs_factory_make_ArgumentList(open, NULL, close);
    }
    if (!type) return cs_factory_make_ImplicitObjectCreationExpression(keyword, arguments, initializer);
    return cs_factory_make_ObjectCreationExpression(keyword, type, arguments, initializer);
}

static CsSyntaxKind object_or_collection_initializer(CsGreenNode* elements, unsigned left_field) {
    const int count = !elements ? 0 : elements->type == CS_GREEN_LIST ? elements->slot_count : 1;
    if (!count) return K(ObjectInitializerExpression);
    for (int i = 0; i < count; i += 2) {
        const CsGreenNode* element = elements->type == CS_GREEN_LIST ? elements->slots[i] : elements;
        if (!element || element->kind != K(SimpleAssignmentExpression)) continue;
        const int slot = cs_factory_field_slot(K(SimpleAssignmentExpression), left_field);
        const CsGreenNode* left = element->slots[slot];
        if (left && (left->kind == K(IdentifierName) || left->kind == K(ImplicitElementAccess)))
            return K(ObjectInitializerExpression);
    }
    return K(CollectionInitializerExpression);
}

CsGreenNode* cs_expression_initializer(void* parser, const CsUsingParserOps* tokens, CsInitializerMode mode,
                                        CsGreenNode* (*items)(void*, CsGreenNode**, CsInitializerMode),
                                        unsigned left_field) {
    CsGreenNode* open = tokens->eat(parser, K(OpenBraceToken));
    CsGreenNode* elements = items(parser, &open, mode);
    CsSyntaxKind kind;
    switch (mode) {
    case CS_INITIALIZER_WITH: kind = K(WithInitializerExpression); break;
    case CS_INITIALIZER_COMPLEX: kind = K(ComplexElementInitializerExpression); break;
    case CS_INITIALIZER_ARRAY: kind = K(ArrayInitializerExpression); break;
    default: kind = object_or_collection_initializer(elements, left_field); break;
    }
    CsGreenNode* close = tokens->eat(parser, K(CloseBraceToken));
    return cs_factory_make_InitializerExpression(kind, open, elements, close);
}

CsGreenNode* cs_expression_with(CsGreenNode* receiver, CsGreenNode* keyword, CsGreenNode* initializer) {
    return cs_factory_make_WithExpression(receiver, keyword, initializer);
}

CsGreenNode* cs_expression_initializer_member(void* parser, const CsUsingParserOps* tokens,
                                                const CsInitializerMemberOps* ops) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    if (kind == K(OpenBraceToken)) return ops->initializer(parser, CS_INITIALIZER_COMPLEX);
    const bool indexed = kind == K(OpenBracketToken);
    CsGreenNode* left;
    if (indexed) left = cs_factory_make_ImplicitElementAccess(ops->bracket_arguments(parser));
    else if (ops->named(parser)) left = tokens->identifier_name(parser);
    else return ops->ref_expression(parser);

    CsGreenNode* equals = !indexed && tokens->peek(parser, 0)->kind == K(ColonToken)
        ? ops->colon_as_equals(parser) : tokens->eat(parser, K(EqualsToken));
    CsGreenNode* right = tokens->peek(parser, 0)->kind == K(OpenBraceToken)
        ? ops->initializer(parser, CS_INITIALIZER_OBJECT_OR_COLLECTION) : ops->ref_expression(parser);
    return cs_factory_make_AssignmentExpression(K(SimpleAssignmentExpression), left, equals, right);
}

CsGreenNode* cs_expression_stackalloc(void* parser, const CsUsingParserOps* tokens, const CsStackAllocOps* ops) {
    CsGreenNode* keyword = tokens->eat(parser, K(StackAllocKeyword));
    if (tokens->peek(parser, 0)->kind != K(OpenBracketToken)) {
        CsGreenNode* type = ops->type(parser);
        CsGreenNode* initializer = tokens->peek(parser, 0)->kind == K(OpenBraceToken) ? ops->initializer(parser) : NULL;
        return cs_factory_make_StackAllocArrayCreationExpression(keyword, type, initializer);
    }

    CsGreenNode* open = tokens->eat(parser, K(OpenBracketToken));
    int previous = -1;
    while (ops->progress(parser, &previous)) {
        CsGreenNode* invalid = ops->invalid_size(parser);
        if (invalid) open = tokens->skip_trailing(parser, open, invalid);
        if (tokens->peek(parser, 0)->kind != K(CommaToken)) break;
        CsGreenNode* comma = ops->invalid_comma(parser, tokens->eat_any(parser));
        open = tokens->skip_trailing(parser, open, comma);
    }
    CsGreenNode* close = tokens->eat(parser, K(CloseBracketToken));
    return cs_factory_make_ImplicitStackAllocArrayCreationExpression(keyword, open, close, ops->initializer(parser));
}

bool cs_expression_anonymous_async_modifier(CsSyntaxKind next) {
    switch (next) {
    case K(OpenParenToken):
    case K(IdentifierToken):
    case K(StaticKeyword):
    case K(RefKeyword):
    case K(DelegateKeyword):
        return true;
    default:
        return cs_fact_is_predefined_type(next);
    }
}

bool cs_expression_anonymous_modifiers(void* parser, const CsUsingParserOps* tokens, CsSyntaxBuilder* modifiers) {
    for (;;) {
        const CsGreenNode* current = tokens->peek(parser, 0);
        CsGreenNode* modifier;
        if (current->kind == K(StaticKeyword)) {
            modifier = tokens->eat(parser, K(StaticKeyword));
        } else if (current->contextual_kind == K(AsyncKeyword) &&
                   cs_expression_anonymous_async_modifier(tokens->peek(parser, 1)->kind)) {
            modifier = tokens->eat_contextual(parser, K(AsyncKeyword));
        } else {
            return true;
        }
        if (!cs_green_builder_add(modifiers, modifier)) return false;
    }
}

CsGreenNode* cs_expression_anonymous_body(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                           CsGreenNode* modifiers, CsGreenNode* (*parameters)(void*),
                                           CsGreenNode* (*block)(void*)) {
    CsGreenNode* keyword = tokens->eat(parser, K(DelegateKeyword));
    CsGreenNode* parameter_list = tokens->peek(parser, 0)->kind == K(OpenParenToken) ? parameters(parser) : NULL;
    CsGreenNode* body;
    if (tokens->peek(parser, 0)->kind == K(OpenBraceToken)) {
        body = block(parser);
    } else {
        // Avoid recursing into more declarations when an anonymous method is missing its body.
        CsGreenNode* open = tokens->eat(parser, K(OpenBraceToken));
        CsGreenNode* close = cs_green_missing_token(arena, K(CloseBraceToken), NULL, NULL);
        body = cs_factory_make_Block(NULL, open, NULL, close);
    }
    return cs_factory_make_AnonymousMethodExpression(modifiers, keyword, parameter_list, body, NULL);
}

bool cs_expression_retry_nullable_lambda(const CsGreenNode* lambda, CsSyntaxKind next, unsigned return_type_field) {
    if (next != K(ColonToken) || lambda->kind != K(ParenthesizedLambdaExpression)) return false;
    const int slot = cs_factory_field_slot(K(ParenthesizedLambdaExpression), return_type_field);
    const CsGreenNode* type = lambda->slots[slot];
    return type && type->kind == K(NullableType);
}

CsGreenNode* cs_expression_lambda(void* parser, const CsUsingParserOps* tokens, const CsLambdaExpressionOps* ops,
                                    CsGreenNode* attributes, CsGreenNode* modifiers) {
    CsGreenNode* type = ops->return_type(parser);
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    const bool parenthesized = kind == K(OpenParenToken);
    CsGreenNode* parameter;
    if (parenthesized) {
        parameter = ops->parameters(parser);
    } else {
        parameter = kind != K(IdentifierToken) && tokens->peek(parser, 1)->kind == K(EqualsGreaterThanToken)
            ? ops->converted_name(parser) : tokens->identifier(parser);
    }
    CsGreenNode* arrow = tokens->eat(parser, K(EqualsGreaterThanToken));
    if (!parenthesized) parameter = cs_factory_make_Parameter(NULL, NULL, NULL, parameter, NULL);

    CsGreenNode* block = NULL;
    CsGreenNode* expression = NULL;
    if (tokens->peek(parser, 0)->kind == K(OpenBraceToken)) block = ops->block(parser);
    else expression = ops->ref_expression(parser);
    if (parenthesized)
        return cs_factory_make_ParenthesizedLambdaExpression(attributes, modifiers, type, parameter, arrow,
                                                             block, expression);
    return cs_factory_make_SimpleLambdaExpression(attributes, modifiers, parameter, arrow, block, expression);
}

CsGreenNode* cs_expression_lambda_parameters(void* parser, const CsUsingParserOps* tokens,
                                               CsGreenNode* (*items)(void*, CsGreenNode**)) {
    CsGreenNode* open = tokens->eat(parser, K(OpenParenToken));
    CsGreenNode* parameters = items(parser, &open);
    return cs_factory_make_ParameterList(open, parameters, tokens->eat(parser, K(CloseParenToken)));
}

bool cs_expression_lambda_parameter_start(void* parser, const CsUsingParserOps* tokens,
                                           const CsLambdaParameterLookahead* ops) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    switch (kind) {
    case K(ParamsKeyword):
    case K(ReadOnlyKeyword):
    case K(RefKeyword):
    case K(OutKeyword):
    case K(InKeyword):
    case K(OpenParenToken):
    case K(OpenBracketToken):
        return true;
    case K(IdentifierToken):
        return ops->identifier(parser);
    case K(DelegateKeyword):
        return ops->function_pointer(parser);
    default:
        return cs_fact_is_predefined_type(kind);
    }
}

bool cs_expression_lambda_parameter_type(void* parser, const CsUsingParserOps* tokens,
                                          const CsLambdaParameterLookahead* ops) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    if (cs_fact_is_predefined_type(kind) || kind == K(OpenParenToken) || ops->function_pointer(parser)) return true;
    if (!ops->identifier(parser)) return false;
    switch (tokens->peek(parser, 1)->kind) {
    case K(CommaToken):
    case K(CloseParenToken):
    case K(EqualsGreaterThanToken):
    case K(OpenBraceToken):
    case K(EqualsToken):
        return false;
    default:
        return true;
    }
}

CsGreenNode* cs_expression_lambda_parameter(void* parser, const CsUsingParserOps* tokens, CsGreenNode* attributes,
                                              CsGreenNode* (*modifiers)(void*), CsGreenNode* (*type)(void*)) {
    CsGreenNode* modifier_list = cs_member_parameter_modifier(tokens->peek(parser, 0), true)
        ? modifiers(parser) : NULL;
    CsGreenNode* parameter_type = type(parser);
    CsGreenNode* name = tokens->identifier(parser);
    CsGreenNode* equals = tokens->try_eat(parser, K(EqualsToken));
    CsGreenNode* value = equals ? cs_factory_make_EqualsValueClause(equals, tokens->expression(parser)) : NULL;
    return cs_factory_make_Parameter(attributes, modifier_list, parameter_type, name, value);
}

bool cs_expression_query_clause(CsSyntaxKind kind) {
    switch (kind) {
    case K(FromKeyword):
    case K(JoinKeyword):
    case K(IntoKeyword):
    case K(WhereKeyword):
    case K(OrderByKeyword):
    case K(GroupKeyword):
    case K(SelectKeyword):
    case K(LetKeyword):
        return true;
    default:
        return false;
    }
}

bool cs_expression_query_keyword(CsSyntaxKind kind) {
    return cs_expression_query_clause(kind) || kind == K(OnKeyword) || kind == K(EqualsKeyword) ||
           kind == K(AscendingKeyword) || kind == K(DescendingKeyword) || kind == K(ByKeyword);
}

bool cs_expression_query_after_from(void* parser, const CsUsingParserOps* tokens, bool variable, bool member,
                                     bool (*typed_from)(void*)) {
    const CsSyntaxKind first = tokens->peek(parser, 1)->kind;
    if (cs_fact_is_predefined_type(first)) return true;
    if (first == K(IdentifierToken)) {
        const CsSyntaxKind second = tokens->peek(parser, 2)->kind;
        if (second == K(InKeyword)) return true;
        if (variable && (second == K(SemicolonToken) || second == K(CommaToken) || second == K(EqualsToken)))
            return false;
        if (!member) return true;
        if (second == K(OpenParenToken) || second == K(OpenBraceToken)) return false;
    }
    return typed_from(parser);
}

CsGreenNode* cs_expression_query(void* parser, CsExpressionPrecedence precedence,
                                   CsGreenNode* (*from)(void*), CsGreenNode* (*body)(void*),
                                   CsGreenNode* (*precedence_error)(void*, CsGreenNode*)) {
    CsGreenNode* source = from(parser);
    if (precedence > CS_EXPR_Assignment) source = precedence_error(parser, source);
    return cs_factory_make_QueryExpression(source, body(parser));
}

CsGreenNode* cs_expression_query_body(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                        CsSyntaxBuilder* clauses, CsGreenNode* (*clause)(void*, CsSyntaxKind)) {
    for (;;) {
        const CsSyntaxKind kind = tokens->peek(parser, 0)->contextual_kind;
        if (kind != K(FromKeyword) && kind != K(JoinKeyword) && kind != K(LetKeyword) &&
            kind != K(WhereKeyword) && kind != K(OrderByKeyword)) break;
        if (!cs_green_builder_add(clauses, clause(parser, kind))) return NULL;
    }
    const CsSyntaxKind last = tokens->peek(parser, 0)->contextual_kind;
    CsGreenNode* select_or_group = clause(parser, last == K(SelectKeyword) || last == K(GroupKeyword) ? last : K(None));
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, clauses, &list)) return NULL;
    CsGreenNode* continuation = tokens->peek(parser, 0)->contextual_kind == K(IntoKeyword)
        ? clause(parser, K(IntoKeyword)) : NULL;
    return cs_factory_make_QueryBody(list, select_or_group, continuation);
}

static CsGreenNode* query_from_or_join(void* parser, const CsUsingParserOps* tokens,
                                        const CsQueryClauseOps* ops, CsSyntaxKind kind) {
    CsGreenNode* keyword = tokens->eat_contextual(parser, kind);
    const bool from = kind == K(FromKeyword);
    CsGreenNode* type = tokens->peek(parser, 1)->kind != K(InKeyword) ? tokens->type(parser) : NULL;
    const CsGreenNode* current = tokens->peek(parser, 0);
    CsGreenNode* name;
    if (from && tokens->peek(parser, 1)->contextual_kind == K(InKeyword) &&
        (current->kind != K(IdentifierToken) || cs_fact_is_query_contextual_keyword(current->contextual_kind)))
        name = ops->invalid_from_name(parser, tokens->eat_any(parser));
    else
        name = tokens->identifier(parser);

    CsGreenNode* in = tokens->eat(parser, K(InKeyword));
    CsGreenNode* source = tokens->expression(parser);
    if (from) return cs_factory_make_FromClause(keyword, type, name, in, source);

    CsGreenNode* on = ops->expected_contextual(parser, K(OnKeyword));
    CsGreenNode* left = tokens->expression(parser);
    CsGreenNode* equals = ops->expected_contextual(parser, K(EqualsKeyword));
    CsGreenNode* right = tokens->expression(parser);
    CsGreenNode* into = NULL;
    if (tokens->peek(parser, 0)->contextual_kind == K(IntoKeyword)) {
        CsGreenNode* into_keyword = tokens->convert_keyword(parser, tokens->eat_any(parser));
        into = cs_factory_make_JoinIntoClause(into_keyword, tokens->identifier(parser));
    }
    return cs_factory_make_JoinClause(keyword, type, name, in, source, on, left, equals, right, into);
}

CsGreenNode* cs_expression_query_clause_parse(void* parser, const CsUsingParserOps* tokens,
                                               const CsQueryClauseOps* ops, CsSyntaxKind kind) {
    if (kind == K(FromKeyword) || kind == K(JoinKeyword)) return query_from_or_join(parser, tokens, ops, kind);
    if (kind == K(OrderByKeyword)) return ops->order_by(parser);
    if (kind == K(None)) {
        CsGreenNode* select = ops->missing_select(parser);
        return cs_factory_make_SelectClause(select, ops->missing_name(parser));
    }

    CsGreenNode* keyword = tokens->eat_contextual(parser, kind);
    switch (kind) {
    case K(LetKeyword): {
        const bool reserved = cs_fact_is_reserved_keyword(tokens->peek(parser, 0)->kind) &&
                              tokens->peek(parser, 1)->kind == K(EqualsToken);
        CsGreenNode* name = reserved ? ops->reserved_name(parser) : tokens->identifier(parser);
        CsGreenNode* equals = tokens->eat(parser, K(EqualsToken));
        return cs_factory_make_LetClause(keyword, name, equals, tokens->expression(parser));
    }
    case K(WhereKeyword):
        return cs_factory_make_WhereClause(keyword, tokens->expression(parser));
    case K(SelectKeyword):
        return cs_factory_make_SelectClause(keyword, tokens->expression(parser));
    case K(GroupKeyword): {
        CsGreenNode* value = tokens->expression(parser);
        CsGreenNode* by = ops->expected_contextual(parser, K(ByKeyword));
        return cs_factory_make_GroupClause(keyword, value, by, tokens->expression(parser));
    }
    case K(IntoKeyword): {
        CsGreenNode* name = tokens->identifier(parser);
        return cs_factory_make_QueryContinuation(keyword, name, ops->body(parser));
    }
    default:
        return NULL;
    }
}

static CsGreenNode* query_ordering(void* parser, const CsUsingParserOps* tokens) {
    CsGreenNode* expression = tokens->expression(parser);
    const CsSyntaxKind next = tokens->peek(parser, 0)->contextual_kind;
    CsGreenNode* direction = NULL;
    if (next == K(AscendingKeyword) || next == K(DescendingKeyword))
        direction = tokens->convert_keyword(parser, tokens->eat_any(parser));
    const CsSyntaxKind kind = direction && direction->kind == K(DescendingKeyword) ? K(DescendingOrdering) :
                                                                                   K(AscendingOrdering);
    return cs_factory_make_Ordering(kind, expression, direction);
}

CsGreenNode* cs_expression_query_order_by(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                         CsSyntaxBuilder* orderings) {
    CsGreenNode* keyword = tokens->eat_contextual(parser, K(OrderByKeyword));
    if (!cs_green_builder_add(orderings, query_ordering(parser, tokens))) return NULL;
    while (tokens->peek(parser, 0)->kind == K(CommaToken)) {
        if (!cs_green_builder_add(orderings, tokens->eat(parser, K(CommaToken))) ||
            !cs_green_builder_add(orderings, query_ordering(parser, tokens))) return NULL;
    }
    CsGreenNode* list;
    if (!cs_green_builder_list(arena, orderings, &list)) return NULL;
    return cs_factory_make_OrderByClause(keyword, list);
}

static bool separated_element_or_separator(void* parser, const CsUsingParserOps* tokens, const CsSeparatedListOps* ops,
                                           void* context, bool semicolons) {
    const CsSyntaxKind kind = tokens->peek(parser, 0)->kind;
    return kind == K(CommaToken) || (semicolons && kind == K(SemicolonToken)) || ops->possible(context);
}

bool cs_expression_separated_list(void* parser, const CsUsingParserOps* tokens, const CsSeparatedListOps* ops,
                                   void* context, CsSyntaxBuilder* list, CsGreenNode** open, CsSyntaxKind close,
                                   bool trailing, bool require_element, bool semicolons) {
retry:
    if (!require_element && tokens->peek(parser, 0)->kind == close) return true;
    if (!require_element && !separated_element_or_separator(parser, tokens, ops, context, semicolons)) {
        if (!ops->skip(context, open, list, K(IdentifierToken), close)) goto retry;
        return true;
    }

    CsGreenNode* node = ops->element(context);
    if (!cs_green_builder_add(list, node)) return false;
    require_element = false;
    int previous = -1;
    while (!ops->abort(context, node) && ops->progress(parser, &previous)) {
        if (tokens->peek(parser, 0)->kind == close) break;
        if (!separated_element_or_separator(parser, tokens, ops, context, semicolons)) {
            if (ops->skip(context, open, list, K(CommaToken), close)) break;
            continue;
        }

        // Preserve the original semicolon token, with a diagnostic, when it stands in for a comma.
        CsGreenNode* separator = tokens->peek(parser, 0)->kind == K(SemicolonToken)
            ? ops->semicolon(parser) : tokens->eat(parser, K(CommaToken));
        if (!cs_green_builder_add(list, separator)) return false;
        if (trailing) {
            if (tokens->peek(parser, 0)->kind == close) break;
            if (!ops->possible(context)) goto retry;
        }
        node = ops->element(context);
        if (!cs_green_builder_add(list, node)) return false;
    }
    return true;
}

static bool can_follow_cast(CsSyntaxKind kind) {
    switch (kind) {
        case K(AsKeyword):
        case K(IsKeyword):
        case K(SemicolonToken):
        case K(CloseParenToken):
        case K(CloseBracketToken):
        case K(OpenBraceToken):
        case K(CloseBraceToken):
        case K(CommaToken):
        case K(EqualsToken):
        case K(PlusEqualsToken):
        case K(MinusEqualsToken):
        case K(AsteriskEqualsToken):
        case K(SlashEqualsToken):
        case K(PercentEqualsToken):
        case K(AmpersandEqualsToken):
        case K(CaretEqualsToken):
        case K(BarEqualsToken):
        case K(LessThanLessThanEqualsToken):
        case K(GreaterThanGreaterThanEqualsToken):
        case K(GreaterThanGreaterThanGreaterThanEqualsToken):
        case K(QuestionToken):
        case K(ColonToken):
        case K(BarBarToken):
        case K(AmpersandAmpersandToken):
        case K(BarToken):
        case K(CaretToken):
        case K(AmpersandToken):
        case K(EqualsEqualsToken):
        case K(ExclamationEqualsToken):
        case K(LessThanToken):
        case K(LessThanEqualsToken):
        case K(GreaterThanToken):
        case K(GreaterThanEqualsToken):
        case K(QuestionQuestionEqualsToken):
        case K(LessThanLessThanToken):
        case K(GreaterThanGreaterThanToken):
        case K(GreaterThanGreaterThanGreaterThanToken):
        case K(PlusToken):
        case K(MinusToken):
        case K(AsteriskToken):
        case K(SlashToken):
        case K(PercentToken):
        case K(PlusPlusToken):
        case K(MinusMinusToken):
        case K(OpenBracketToken):
        case K(DotToken):
        case K(MinusGreaterThanToken):
        case K(QuestionQuestionToken):
        case K(EndOfFileToken):
        case K(SwitchKeyword):
        case K(EqualsGreaterThanToken):
            return false;
        default:
            return true;
    }
}

static bool binary_pattern_keyword(const CsGreenNode* token) {
    return token->contextual_kind == K(OrKeyword) || token->contextual_kind == K(AndKeyword);
}

bool cs_expression_scan_cast(void* parser, const CsUsingParserOps* tokens, bool pattern, bool switch_arm,
                               CsTypeScan (*scan_type)(void*, bool), bool (*subpattern)(void*)) {
    if (tokens->peek(parser, 0)->kind != K(OpenParenToken)) return false;
    tokens->eat_any(parser);
    const CsTypeScan type = scan_type(parser, pattern);
    if (type == CS_SCAN_NOT_TYPE || tokens->peek(parser, 0)->kind != K(CloseParenToken)) return false;
    tokens->eat_any(parser);

    const CsGreenNode* next = tokens->peek(parser, 0);
    if (pattern && next->kind == K(IdentifierToken)) {
        if (binary_pattern_keyword(next)) {
            bool binary = false;
            do {
                binary = !binary;
                tokens->eat_any(parser);
                next = tokens->peek(parser, 0);
            } while (binary_pattern_keyword(next));
            // A combinator used as a constant reverses which token is the pattern operator.
            if (binary == subpattern(parser)) return false;
            next = tokens->peek(parser, 0);
        }
        return !switch_arm || next->contextual_kind != K(WhenKeyword);
    }

    const CsSyntaxKind kind = next->kind;
    switch (type) {
    case CS_SCAN_POINTER_OR_MULTIPLICATION:
    case CS_SCAN_NULLABLE:
    case CS_SCAN_MUST_BE_TYPE:
    case CS_SCAN_ALIAS_QUALIFIED:
        if (!pattern) return true;
        if (kind == K(PlusToken) || kind == K(MinusToken) || kind == K(AmpersandToken) ||
            kind == K(AsteriskToken)) return true;
        if (kind == K(DotToken) && cs_expression_dot_pair(next, tokens->peek(parser, 1))) return true;
        return can_follow_cast(kind);

    case CS_SCAN_GENERIC_OR_METHOD:
    case CS_SCAN_TUPLE:
        return kind == K(OpenBracketToken) || can_follow_cast(kind);

    case CS_SCAN_GENERIC_OR_EXPRESSION:
    case CS_SCAN_NONGENERIC_OR_EXPRESSION:
        // An empty bracket pair cannot index a parenthesized expression.
        return (kind == K(OpenBracketToken) && tokens->peek(parser, 1)->kind == K(CloseBracketToken)) ||
               can_follow_cast(kind);

    default:
        return false;
    }
}

static bool simple_lambda_start(void* parser, const CsUsingParserOps* tokens) {
    return tokens->peek(parser, 0)->kind == K(IdentifierToken) &&
           tokens->peek(parser, 1)->kind == K(EqualsGreaterThanToken);
}

bool cs_expression_lambda_lookahead(void* parser, const CsUsingParserOps* tokens, const CsLambdaLookaheadOps* ops,
                                      CsExpressionPrecedence precedence) {
    if (tokens->peek(parser, 0)->kind == K(OpenBracketToken)) {
        const CsGreenNode* attributes = ops->attributes(parser);
        if (attributes && (attributes->type != CS_GREEN_LIST || attributes->slot_count)) {
            const CsGreenNode* last = attributes->type == CS_GREEN_LIST
                ? attributes->slots[attributes->slot_count - 1] : attributes;
            const int slot = cs_factory_field_slot(last->kind, ops->close_bracket_field);
            const CsGreenNode* close = slot >= 0 && slot < last->slot_count ? last->slots[slot] : NULL;
            // An incomplete attribute list can be a collection with a lambda element.
            if (close && !(close->flags & CS_GREEN_NOT_MISSING)) return false;
        }
    }

    const CsGreenNode* token = tokens->peek(parser, 0);
    bool static_lambda = token->kind == K(StaticKeyword);
    if (static_lambda) {
        tokens->eat_any(parser);
    } else if (token->contextual_kind == K(AsyncKeyword) && tokens->peek(parser, 1)->kind == K(StaticKeyword)) {
        tokens->eat_any(parser);
        tokens->eat_any(parser);
        static_lambda = true;
    }
    const CsSyntaxKind next = tokens->peek(parser, 0)->kind;
    if (static_lambda && (next == K(EqualsGreaterThanToken) || next == K(OpenParenToken))) return true;
    if (simple_lambda_start(parser, tokens)) return true;
    if (tokens->peek(parser, 0)->contextual_kind == K(AsyncKeyword) &&
        cs_expression_anonymous_async_modifier(tokens->peek(parser, 1)->kind)) tokens->eat_any(parser);

    ops->return_type(parser);
    if (simple_lambda_start(parser, tokens)) return true;
    return tokens->peek(parser, 0)->kind == K(OpenParenToken) && ops->parameters(parser, precedence);
}

CsGreenNode* cs_expression_consume_unexpected(void* parser, const CsUsingParserOps* tokens, CsSyntaxArena* arena,
                                               CsSyntaxBuilder* trailing, CsGreenNode* node,
                                               CsGreenNode* (*error)(void*, CsGreenNode*, CsGreenNode*)) {
    while (tokens->peek(parser, 0)->kind != K(EndOfFileToken)) {
        if (!cs_green_builder_add(trailing, tokens->eat_any(parser))) return NULL;
    }
    if (!trailing->count) return node;
    CsGreenNode* skipped;
    if (!cs_green_builder_list(arena, trailing, &skipped)) return NULL;
    node = error(parser, node, ((CsGreenNode**)trailing->data)[0]);
    return tokens->skip_trailing(parser, node, skipped);
}

bool cs_expression_contains_error(CsGreenNode* node, CsSyntaxBuilder* pending, bool (*is_error)(uint16_t),
                                   bool* found) {
    *found = false;
    if (!cs_green_builder_add(pending, node)) return false;
    while (pending->count) {
        const CsGreenNode* current = ((CsGreenNode**)pending->data)[--pending->count];
        if (!(current->flags & CS_GREEN_DIAGNOSTICS)) continue;
        for (int i = 0; i < current->diag_count; ++i) {
            if (is_error(current->diags[i].code)) {
                *found = true;
                return true;
            }
        }
        if (current->type == CS_GREEN_TOKEN) continue;
        for (int i = 0; i < current->slot_count; ++i) {
            CsGreenNode* child = current->slots[i];
            if (!child) continue;
            if (child->type == CS_GREEN_LIST) {
                for (int j = 0; j < child->slot_count; ++j) {
                    if (child->slots[j] && !cs_green_builder_add(pending, child->slots[j])) return false;
                }
            } else if (!cs_green_builder_add(pending, child)) {
                return false;
            }
        }
    }
    return true;
}

#undef K
