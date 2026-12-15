// LanguageParser, translation unit E: LanguageParser.cs lines 11028-12893 (ParseExpressionStatement ..
// ParseTupleExpressionTail) -- the expression core: precedence parsing, assignment / conditional expressions,
// primary and postfix expressions, conditional access, argument lists, typeof/default/sizeof/..., the
// parenthesized-lambda scans and parenthesized expressions / tuples.
//
// Translated from Roslyn (MIT, (c) .NET Foundation and Contributors); see csharp_syntax.h for the commit.
//
// C# evaluates call arguments left to right and C++ does not, so every factory call whose arguments consume
// tokens is written with the arguments in locals, in the C# order.

#include "csharp_parser_internal.h"

namespace csharp {

GreenNode *LanguageParser::ParseExpressionStatement(SyntaxList attributes) {
    GreenNode *expression = this->ParseExpressionCore();
    return ParseExpressionStatement(attributes, expression);
}

GreenNode *LanguageParser::ParseExpressionStatement(SyntaxList attributes, GreenNode *expression) {
    return cs_expression_statement(this, &UsingParserOps(), CurrentArena()->Storage(), attributes.Node(),
                                   expression, IsScript());
}

GreenNode *LanguageParser::ParseExpression() {
    return ParseWithStackGuard([](LanguageParser *p) { return p->ParseExpressionCore(); },
                               [](LanguageParser *p) { return p->CreateMissingIdentifierName(); });
}

GreenNode *LanguageParser::ParseExpressionCore() { return this->ParseSubExpression(Precedence::Expression); }

/// Is the current token one that could start an expression?
bool LanguageParser::CanStartExpression() {
    return IsPossibleExpression(/*allowBinaryExpressions:*/ false, /*allowAssignmentExpressions:*/ false);
}

/// Is the current token one that could be in an expression?
bool LanguageParser::IsPossibleExpression() {
    return IsPossibleExpression(/*allowBinaryExpressions:*/ true, /*allowAssignmentExpressions:*/ true);
}

bool LanguageParser::IsPossibleExpression(bool allowBinaryExpressions, bool allowAssignmentExpressions) {
    static const CsExpressionStartOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsAtDotDotToken(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsPossibleAnonymousMethodExpression() || p.IsPossibleLambdaExpression(Precedence::Expression);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
    };
    return cs_expression_possible(this, &UsingParserOps(), &ops, allowBinaryExpressions, allowAssignmentExpressions);
}

LanguageParser::Precedence LanguageParser::GetPrecedence(SyntaxKind op) {
    return static_cast<Precedence>(cs_expression_precedence(static_cast<CsSyntaxKind>(op)));
}

bool LanguageParser::IsExpectedBinaryOperator(SyntaxKind kind) { return SyntaxFacts::IsBinaryExpression(kind); }

bool LanguageParser::IsExpectedAssignmentOperator(SyntaxKind kind) {
    return SyntaxFacts::IsAssignmentExpressionOperatorToken(kind);
}

bool LanguageParser::IsPossibleAwaitExpressionStatement() {
    return (this->IsScript() || this->IsInAsync()) && this->CurrentToken()->contextual_kind == SyntaxKind::AwaitKeyword;
}

bool LanguageParser::IsAwaitExpression() {
    return cs_expression_await(this, &UsingParserOps(), IsInAsync());
}

/// Parse a subexpression of the enclosing operator of the given precedence.
GreenNode *LanguageParser::ParseSubExpression(Precedence precedence) {
    _recursionDepth++;

    EnsureSufficientExecutionStack(_recursionDepth);

    GreenNode *result = ParseSubExpressionCore(precedence);
    _recursionDepth--;
    return result;
}

GreenNode *LanguageParser::ParseSubExpressionCore(Precedence precedence) {
    static const CsUnaryExpressionOps ops{
        [](void* data, GreenNode* expression, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->AddError(
                expression, ErrorCode::ERR_InvalidExprTerm, {SyntaxFacts::GetText(static_cast<SyntaxKind>(kind))});
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->CreateMissingIdentifierName(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatDotDotToken(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->CanStartExpression(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsAwaitExpression(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsQueryExpression(false, false); },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseQueryExpression(static_cast<Precedence>(precedence));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsInQuery(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* missing = p.CreateMissingIdentifierName();
            auto* from = p.EatToken();
            const auto nextText = p.CurrentToken()->Text_();
            return p.AddTrailingSkippedSyntax(missing, p.AddError(from, ErrorCode::ERR_InvalidExprTerm, {nextText}));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseThrowExpression(); },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->IsPossibleDeconstructionLeft(static_cast<Precedence>(precedence));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseDeclarationExpression(ParseTypeMode::Normal, false); },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParsePrimaryExpression(static_cast<Precedence>(precedence));
        },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseSubExpression(static_cast<Precedence>(precedence));
        },
        [](void* data, GreenNode* left, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseExpressionContinued(left, static_cast<Precedence>(precedence));
        },
    };
    return cs_expression_subexpression(this, &UsingParserOps(), &ops, static_cast<CsExpressionPrecedence>(precedence));
}

GreenNode *LanguageParser::ParseExpressionContinued(GreenNode *unaryOrPrimaryExpression, Precedence precedence) {
    static const CsExpressionContinueOps ops{
        [](void* data) {
            const auto [token, expression] = static_cast<LanguageParser*>(data)->GetExpressionOperatorTokenKindAndExpressionKind();
            return CsExpressionOperator{static_cast<CsSyntaxKind>(token), static_cast<CsSyntaxKind>(expression)};
        },
        [](void* data, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->EatExpressionOperatorToken(static_cast<SyntaxKind>(kind));
        },
        [](void* data, GreenNode* token, bool pattern) {
            return static_cast<LanguageParser*>(data)->AddError(
                token, pattern ? ErrorCode::ERR_UnexpectedToken : ErrorCode::WRN_PrecedenceInversion, {token->Text_()});
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseType(ParseTypeMode::AsExpression); },
        [](void* data, CsSyntaxKind kind, GreenNode* left, GreenNode* token) {
            auto& p = *static_cast<LanguageParser*>(data);
            switch (kind) {
            case CS_SYNTAX_KIND_IsExpression: return p.ParseIsExpression(left, token);
            case CS_SYNTAX_KIND_SwitchExpression: return p.ParseSwitchExpression(left, token);
            case CS_SYNTAX_KIND_WithExpression: return p.ParseWithExpression(left, token);
            default: return p.ParseAssignmentExpression(static_cast<SyntaxKind>(kind), left, token);
            }
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->CanStartExpression(); },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseSubExpression(static_cast<Precedence>(precedence));
        },
        [](void* data, GreenNode* left) {
            return static_cast<LanguageParser*>(data)->ParseConditionalExpressionTail(left);
        },
    };
    return cs_expression_continue(this, &UsingParserOps(), &ops, unaryOrPrimaryExpression,
                                   static_cast<CsExpressionPrecedence>(precedence));
}

GreenNode *LanguageParser::ParseConditionalExpressionTail(GreenNode* leftOperand) {
    struct Context {
        LanguageParser* parser;
        std::optional<DisposableResetPoint> afterQuestion;
        std::optional<DisposableResetPoint> originalBranch;
    } context{this, std::nullopt, std::nullopt};
    static const CsConditionalExpressionOps ops{
        [](void* data, bool originalBranch) {
            auto& c = *static_cast<Context*>(data);
            (originalBranch ? c.originalBranch : c.afterQuestion).emplace(c.parser, false);
        },
        [](void* data, bool originalBranch) {
            auto& c = *static_cast<Context*>(data);
            (originalBranch ? c.originalBranch : c.afterQuestion)->Reset();
        },
        [](void* data) { static_cast<Context*>(data)->originalBranch.reset(); },
        [](void* data, bool forceAccess) {
            auto& p = *static_cast<LanguageParser*>(data);
            if (!forceAccess) return p.ParsePossibleRefExpression();
            ParserSyntaxContextResetter restore(&p, std::nullopt, std::nullopt, std::nullopt, true);
            return p.ParsePossibleRefExpression();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ForceConditionalAccessExpression(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->lexer->InterpolationFollowedByColon(); },
        [](void* data, GreenNode* expression) {
            return static_cast<LanguageParser*>(data)->AddError(expression, ErrorCode::ERR_ConditionalInInterpolation);
        },
        static_cast<unsigned>(Field::WhenTrue),
    };
    auto pending = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, pending};
    auto* result = cs_expression_conditional(this, &UsingParserOps(), &ops, &context, CurrentArena()->Storage(),
                                              pending.Storage(), leftOperand);
    if (!result) throw std::bad_alloc();
    return result;
}

std::pair<SyntaxKind, SyntaxKind> LanguageParser::GetExpressionOperatorTokenKindAndExpressionKind() {
    const auto op = cs_expression_operator(this, &UsingParserOps());
    return {static_cast<SyntaxKind>(op.token), static_cast<SyntaxKind>(op.expression)};
}

GreenNode *LanguageParser::EatExpressionOperatorToken(SyntaxKind operatorTokenKind) {
    return cs_expression_eat_operator(this, &UsingParserOps(), CurrentArena()->Storage(),
        static_cast<CsSyntaxKind>(operatorTokenKind), [](void* data, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->AddError(
                token, token->GetLeadingTriviaWidth(), 0, ErrorCode::ERR_TripleDotNotAllowed);
        });
}

GreenNode *LanguageParser::ParseAssignmentExpression(SyntaxKind operatorExpressionKind, GreenNode *leftOperand,
                                                     GreenNode *operatorToken) {
    return cs_expression_assignment(this, &UsingParserOps(), static_cast<CsSyntaxKind>(operatorExpressionKind),
        leftOperand, operatorToken,
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(Precedence::Assignment); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseSubExpression(Precedence::Assignment); });
}

/// Check if we're currently at a .. sequence that can then be parsed out as a DotDotToken.
bool LanguageParser::IsAtDotDotToken() {
    return CurrentToken()->kind == SyntaxKind::DotToken && cs_expression_dot_pair(CurrentToken(), PeekToken(1));
}

GreenNode *LanguageParser::EatDotDotToken() {
    return EatExpressionOperatorToken(SyntaxKind::DotDotToken);
}

GreenNode *LanguageParser::ParseDeclarationExpression(ParseTypeMode mode, bool isScoped) {
    return cs_expression_declaration(this, &UsingParserOps(), static_cast<CsTypeParseMode>(mode), isScoped,
        [](void* data, CsTypeParseMode mode) {
            return static_cast<LanguageParser*>(data)->ParseType(static_cast<ParseTypeMode>(mode));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseDesignation(false); });
}

GreenNode *LanguageParser::ParseThrowExpression() {
    return cs_expression_throw(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->ParseSubExpression(Precedence::Coalescing);
    });
}

GreenNode *LanguageParser::ParseIsExpression(GreenNode *leftOperand, GreenNode *opToken) {
    return cs_expression_is(leftOperand, opToken, ParseTypeOrPatternForIsOperator());
}

GreenNode *LanguageParser::ParsePrimaryExpression(Precedence precedence) {
    // Primary expressions:
    // x.y, f(x), a[i], x?.y, x?[y], x++, x--, x!, new, typeof, checked, unchecked, default, nameof, delegate, sizeof, stackalloc, x->y
    //
    // Note that postfix operators (like ++) are still primary expressions, even though their prefix equivalents (`++x`) are unary.

    // (The C# local function takes `precedence` as a parameter; it is only ever called with this method's.)
    static const CsPrimaryExpressionOps primaryOps{
        [](void* data, CsPrimaryProduction production) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            switch (production) {
            case CS_PRIMARY_NAME: return p.ParseAliasQualifiedName(NameOptions::InExpression);
            case CS_PRIMARY_LAMBDA: return p.ParseLambdaExpression();
            case CS_PRIMARY_ANONYMOUS: return p.ParseAnonymousMethodExpression();
            case CS_PRIMARY_DECLARATION: return p.ParseDeclarationExpression(ParseTypeMode::Normal, false);
            case CS_PRIMARY_COLLECTION: return p.ParseCollectionExpression();
            case CS_PRIMARY_INTERPOLATED: return p.ParseInterpolatedStringToken();
            case CS_PRIMARY_RAW: return p.ParseRawStringToken();
            case CS_PRIMARY_PAREN: return p.ParseCastOrParenExpressionOrTuple();
            case CS_PRIMARY_NEW: return p.ParseNewExpression();
            case CS_PRIMARY_STACKALLOC: return p.ParseStackAllocExpression();
            case CS_PRIMARY_TRY_LAMBDA: return p.TryParseLambdaExpression();
            case CS_PRIMARY_EXPRESSION: return p.ParseExpressionCore();
            }
            return nullptr;
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleAnonymousMethodExpression(); },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(static_cast<Precedence>(precedence));
        },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->IsPossibleDeconstructionLeft(static_cast<Precedence>(precedence));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsCurrentTokenFieldInKeywordContext(); },
        [](void* data, bool allowVoid) {
            auto& p = *static_cast<LanguageParser*>(data);
            return allowVoid ? p.ParseTypeOrVoid() : p.ParseType();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionForParenthesizedConstruct(); },
        [](void* data, GreenNode* expression, CsPrimaryError error, CsSyntaxKind kind) {
            auto& p = *static_cast<LanguageParser*>(data);
            if (!expression) expression = p.CreateMissingIdentifierName();
            switch (error) {
            case CS_PRIMARY_CURRENT_TEXT:
                return p.AddError(expression, ErrorCode::ERR_InvalidExprTerm, {p.CurrentToken()->Text_()});
            case CS_PRIMARY_EXPECTED:
                return p.AddError(expression, ErrorCode::ERR_ExpressionExpected);
            case CS_PRIMARY_OPERATOR:
                return p.WithAdditionalDiagnostics(expression,
                    p.MakeError(p.CurrentToken()->GetLeadingTriviaWidth(), p.CurrentToken()->Width(),
                                ErrorCode::ERR_InvalidExprTerm, {SyntaxFacts::GetText(p.CurrentToken()->kind)}));
            default:
                return p.AddError(expression, ErrorCode::ERR_InvalidExprTerm,
                                  {SyntaxFacts::GetText(static_cast<SyntaxKind>(kind))});
            }
        },
    };

    static const CsPostfixExpressionOps postfixOps{
        [](void* data, bool bracketed) {
            auto& p = *static_cast<LanguageParser*>(data);
            return bracketed ? p.ParseBracketedArgumentList() : p.ParseParenthesizedArgumentList();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseSimpleName(NameOptions::InExpression); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), ErrorCode::ERR_IdentifierExpected);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* alias = p.AddError(p.EatToken(), ErrorCode::ERR_UnexpectedAliasedName);
            return p.ConvertToMissingWithTrailingTrivia(alias, SyntaxKind::DotToken);
        },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatTokenEvenWithIncorrectKind(SyntaxKind::DotToken);
        },
        [](void* data, GreenNode* expression) {
            GreenNode* access = nullptr;
            return static_cast<LanguageParser*>(data)->TryParseConditionalAccessExpression(expression, access)
                ? access : nullptr;
        },
    };
    auto* primary = cs_expression_primary(this, &UsingParserOps(), &primaryOps,
                                          static_cast<CsExpressionPrecedence>(precedence));
    return cs_expression_postfix(this, &UsingParserOps(), &postfixOps, primary);
}

bool LanguageParser::IsPossibleDeconstructionLeft(Precedence precedence) {
    if (!cs_expression_deconstruction_start(CurrentToken(), static_cast<CsExpressionPrecedence>(precedence)))
        return false;

    DisposableResetPoint checkpoint(this, true);
    return cs_expression_scan_deconstruction(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->IsTrueIdentifier();
    });
}

bool LanguageParser::IsPossibleAnonymousMethodExpression() {
    return cs_expression_anonymous_method(this, &UsingParserOps());
}

/// Called when we could be at a `?` that could start a ConditionalAccessExpressionSyntax or a
/// ConditionalExpressionSyntax.  Returns true if this succeeds at parsing the former, and false if we're not at
/// the start of a conditional access expression.
bool LanguageParser::TryParseConditionalAccessExpression(GreenNode *primaryExpression,
                                                         GreenNode *&conditionalAccessExpression) {
    struct Context {
        LanguageParser* parser;
        std::optional<DisposableResetPoint> checkpoint;
    } context{this, std::nullopt};
    static const CsConditionalAccessOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            if (p.ForceConditionalAccessExpression()) return true;
            DisposableResetPoint checkpoint(&p, true);
            p.EatToken();
            p.ParsePossibleRefExpression();
            return p.CurrentToken()->kind != SyntaxKind::ColonToken;
        },
        [](void* data, bool bracketed) {
            auto& p = *static_cast<LanguageParser*>(data);
            return bracketed ? p.ParseBracketedArgumentList() : p.ParseParenthesizedArgumentList();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseSimpleName(NameOptions::InExpression); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.checkpoint.emplace(c.parser, false);
        },
        [](void* data) { static_cast<Context*>(data)->checkpoint->Reset(); },
        [](void* data) { static_cast<Context*>(data)->checkpoint.reset(); },
        [](void* data, GreenNode* expression) {
            GreenNode* nested = nullptr;
            static_cast<LanguageParser*>(data)->TryParseConditionalAccessExpression(expression, nested);
            return nested;
        },
        [](void* data, CsExpressionOperator op, GreenNode* expression) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* token = p.EatExpressionOperatorToken(static_cast<SyntaxKind>(op.token));
            return p.ParseAssignmentExpression(static_cast<SyntaxKind>(op.expression), expression, token);
        },
    };
    conditionalAccessExpression = cs_expression_conditional_access(this, &UsingParserOps(), &ops, &context,
                                                                    primaryExpression);
    return conditionalAccessExpression != nullptr;
}

GreenNode *LanguageParser::ParseParenthesizedArgumentList() {
    return ParseArgumentList(false);
}

GreenNode *LanguageParser::ParseBracketedArgumentList() {
    return ParseArgumentList(true);
}

GreenNode *LanguageParser::ParseArgumentList(bool indexer) {
    static const CsArgumentListOps ops{
        [](void* data, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->EatTokenAsKind(static_cast<SyntaxKind>(kind));
        },
        [](void* data, GreenNode** open, bool indexer, bool emptyIndexer) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            struct RestoreTerminator {
                LanguageParser& parser;
                TerminatorState saved;
                ~RestoreTerminator() { parser._termState = saved; }
            } restore{p, p._termState};
            p._termState |= TerminatorState::IsEndOfArgumentList;
            if (emptyIndexer) return p.ParseArgumentExpression(true);

            static const SkipBadTokensFn skip =
                [](LanguageParser* self, GreenNode*& open, SyntaxListBuilder list, SyntaxKind expected,
                   SyntaxKind close) {
                    const auto kind = self->CurrentToken()->kind;
                    if (cs_expression_argument_list_end(static_cast<CsSyntaxKind>(kind)) ||
                        kind == SyntaxKind::SemicolonToken) return PostSkipAction::Abort;
                    return self->SkipBadSeparatedListTokensWithExpectedKind(open, list,
                        [](LanguageParser* p) {
                            return p->CurrentToken()->kind != SyntaxKind::CommaToken && !p->IsPossibleArgumentExpression();
                        },
                        [](LanguageParser* p, SyntaxKind closer) {
                            return p->CurrentToken()->kind == closer || p->CurrentToken()->kind == SyntaxKind::SemicolonToken;
                        }, expected, close);
                };
            const auto close = indexer ? SyntaxKind::CloseBracketToken : SyntaxKind::CloseParenToken;
            return p.ParseCommaSeparatedSyntaxList(*open, close,
                [](LanguageParser* p) { return p->IsPossibleArgumentExpression(); },
                indexer ? +[](LanguageParser* p) { return p->ParseArgumentExpression(true); }
                        : +[](LanguageParser* p) { return p->ParseArgumentExpression(false); },
                skip, false, false, false);
        },
    };
    return cs_expression_argument_list(this, &UsingParserOps(), &ops, indexer);
}

bool LanguageParser::IsEndOfArgumentList() {
    return cs_expression_argument_list_end(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

bool LanguageParser::IsPossibleArgumentExpression() {
    return cs_expression_argument_ref_kind(static_cast<CsSyntaxKind>(CurrentToken()->kind)) || IsPossibleExpression();
}

GreenNode *LanguageParser::ParseArgumentExpression(bool isIndexer) {
    static const CsArgumentExpressionOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(Precedence::Expression); },
        [](void* data, bool indexer) {
            return static_cast<LanguageParser*>(data)->ParseIdentifierName(
                indexer ? ErrorCode::ERR_ValueExpected : ErrorCode::ERR_MissingArgument);
        },
        [](void* data, bool declarationAllowed) {
            auto& p = *static_cast<LanguageParser*>(data);
            return declarationAllowed ? p.ParseExpressionOrDeclaration(ParseTypeMode::Normal, false)
                                      : p.ParseSubExpression(Precedence::Expression);
        },
    };
    return cs_expression_argument(this, &UsingParserOps(), &ops, isIndexer);
}

bool LanguageParser::ScanParenthesizedLambda(Precedence precedence) {
    return ScanImplicitlyTypedLambdaOrSimpleExplicitlyTypedParenthesizedLambda(precedence) ||
           ScanExplicitlyTypedLambda(precedence);
}

/// Scans implicitly typed  lambdas (like `(a, b) =>`) as well as basic explicitly typed lambdas (like
/// `(A a, B b) =>`).  More complex scanning of parenthesized lambdas happens in ScanExplicitlyTypedLambda.
bool LanguageParser::ScanImplicitlyTypedLambdaOrSimpleExplicitlyTypedParenthesizedLambda(Precedence precedence) {
    return cs_expression_scan_simple_lambda(this, &UsingParserOps(), [](void* data, GreenNode* token) {
        return static_cast<LanguageParser*>(data)->IsTrueIdentifier(token);
    }, static_cast<CsExpressionPrecedence>(precedence));
}

bool LanguageParser::ScanExplicitlyTypedLambda(Precedence precedence) {
    if (precedence > Precedence::Lambda) return false;

    static const CsLambdaScanOps ops{
        [](void* data) { static_cast<LanguageParser*>(data)->ParseAttributeDeclarations(true); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto modifiers = p._pool.Allocate();
            p.ParseParameterModifiers(modifiers, false, true);
            p._pool.Free(modifiers);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return !p.ShouldParseLambdaParameterType() || p.ScanType() != ScanTypeFlags::NotType;
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            if (p.IsTrueIdentifier()) p.EatToken();
            else p.CreateMissingIdentifierToken();
        },
    };
    DisposableResetPoint checkpoint(this, true);
    return cs_expression_scan_typed_lambda(this, &UsingParserOps(), &ops);
}

GreenNode *LanguageParser::ParseCastOrParenExpressionOrTuple() {
    static const CsParenExpressionOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ScanCast(false, false) && !p.IsCurrentTokenQueryKeywordInQuery();
        },
        [](void* data) { static_cast<DisposableResetPoint*>(data)->Reset(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseType(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseSubExpression(Precedence::Cast); },
        [](void* data, bool first) {
            return static_cast<LanguageParser*>(data)->ParseExpressionOrDeclaration(
                first ? ParseTypeMode::FirstElementOfPossibleTupleLiteral : ParseTypeMode::AfterTupleComma, true);
        },
        [](void* data, GreenNode* expression) {
            return static_cast<LanguageParser*>(data)->ParseErrantExpressionWhenNoCloseParenToken(expression);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), ErrorCode::ERR_TupleTooFewElements);
        },
    };
    DisposableResetPoint checkpoint(this, false);
    auto tuple = _pool.AllocateSeparated();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, tuple};
    auto* result = cs_expression_parenthesized(this, &UsingParserOps(), &ops, &checkpoint, CurrentArena()->Storage(),
                                                tuple.Storage());
    if (!result) throw std::bad_alloc();
    return result;
}

}  // namespace csharp
