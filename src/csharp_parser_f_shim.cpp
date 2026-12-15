// LanguageParser, unit F (part 1): a translation of Roslyn's
// src/Compilers/CSharp/Portable/Parser/LanguageParser.cs (MIT, (c) .NET
// Foundation and Contributors) from ScanCast to the end of the file: casts,
// `new` expressions, collection expressions, initializers, stackalloc,
// anonymous methods, lambdas, query expressions, ParseCommaSeparatedSyntaxList,
// the reset points, ConsumeUnexpectedTokens and ContainsErrorDiagnostic.
// See csharp_parser_internal.h for the translation conventions.
//
// C# evaluates call arguments left to right and C++ does not, so every
// factory call whose arguments consume tokens takes them from locals computed
// in the C# order.
#include <cstdlib>

#include <utility>

#include "csharp_parser_internal.h"

namespace csharp {

using K = SyntaxKind;

bool LanguageParser::ScanCast(bool forPattern, bool inSwitchArmPattern) {
    CS_ASSERT(!inSwitchArmPattern || forPattern);
    return cs_expression_scan_cast(this, &UsingParserOps(), forPattern, inSwitchArmPattern,
        [](void* data, bool pattern) {
            return static_cast<CsTypeScan>(static_cast<LanguageParser*>(data)->ScanType(pattern));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleSubpatternElement(); });
}

/// Tokens that match the following are considered a possible lambda expression:
/// <code>attribute-list* ('async' | 'static')* type? ('(' | identifier) ...</code>
/// For better error recovery 'static =>' is also considered a possible lambda expression.
bool LanguageParser::IsPossibleLambdaExpression(Precedence precedence) {
    if (precedence > Precedence::Lambda) return false;
    if (PeekToken(1)->kind == K::EqualsGreaterThanToken) return true;

    static const CsLambdaLookaheadOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseAttributeDeclarations(true).Node(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, false);
            if (p.ScanType() == ScanTypeFlags::NotType || p.CurrentToken()->kind != K::OpenParenToken)
                checkpoint.Reset();
        },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ScanParenthesizedLambda(static_cast<Precedence>(precedence));
        },
        static_cast<unsigned>(Field::CloseBracketToken),
    };
    DisposableResetPoint checkpoint(this, true);
    return cs_expression_lambda_lookahead(this, &UsingParserOps(), &ops,
                                          static_cast<CsExpressionPrecedence>(precedence));
}

GreenNode *LanguageParser::ParseNewExpression() {
    static const CsCreationExpressionOps ops{
        [](void* data, GreenNode** open) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ParseCommaSeparatedSyntaxList(*open, K::CloseBraceToken,
                [](LanguageParser* self) { return self->IsPossibleExpression(); },
                [](LanguageParser* self) { return self->ParseAnonymousTypeMemberInitializer(); },
                SkipBadInitializerListTokens, true, false, false);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsImplicitObjectCreation(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseType(ParseTypeMode::NewExpression); },
        [](void* data, bool array) {
            auto& p = *static_cast<LanguageParser*>(data);
            return array ? p.ParseArrayInitializer() : p.ParseObjectOrCollectionInitializer();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedArgumentList(); },
        [](void* data, bool report) {
            return static_cast<LanguageParser*>(data)->EatToken(K::OpenParenToken, ErrorCode::ERR_BadNewExpr, report);
        },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsPossibleExpression() ? p.AddError(p.ParseExpressionCore(), ErrorCode::ERR_InvalidArray) : nullptr;
        },
    };
    auto commas = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, commas};
    auto* result = cs_expression_new(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), commas.Storage());
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParseCollectionExpression() {
    return cs_expression_collection(this, &UsingParserOps(), [](void* data, GreenNode** open) -> GreenNode* {
        auto& p = *static_cast<LanguageParser*>(data);
        static const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& openBracket, SyntaxListBuilder list,
                                              SyntaxKind expected, SyntaxKind close) {
            return self->SkipBadSeparatedListTokensWithExpectedKind(openBracket, list,
                [](LanguageParser* p) { return p->CurrentToken()->kind != K::CommaToken && !p->IsPossibleCollectionElement(); },
                [](LanguageParser* p, SyntaxKind closer) { return p->CurrentToken()->kind == closer; }, expected, close);
        };
        return p.ParseCommaSeparatedSyntaxList(*open, K::CloseBracketToken,
            [](LanguageParser* self) { return self->IsPossibleCollectionElement(); },
            [](LanguageParser* self) { return self->ParseCollectionElement(); }, skip, true, false, false);
    });
}

bool LanguageParser::IsPossibleCollectionElement() { return this->IsPossibleExpression(); }

GreenNode *LanguageParser::ParseCollectionElement() {
    return cs_expression_collection_element(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedArgumentList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatDotDotToken(); });
}

GreenNode *LanguageParser::ParseAnonymousTypeMemberInitializer() {
    return cs_expression_anonymous_member(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->ParseNameEquals();
    });
}

bool LanguageParser::IsInitializerMember() {
    return this->IsComplexElementInitializer() || this->IsNamedAssignment() || this->IsDictionaryInitializer() ||
           this->IsPossibleExpression();
}

bool LanguageParser::IsComplexElementInitializer() { return this->CurrentToken()->kind == K::OpenBraceToken; }

bool LanguageParser::IsNamedAssignment() { return IsTrueIdentifier() && this->PeekToken(1)->kind == K::EqualsToken; }

bool LanguageParser::IsNamedMemberInitializer() {
    return IsTrueIdentifier() && (this->PeekToken(1)->kind == K::EqualsToken || this->PeekToken(1)->kind == K::ColonToken);
}

bool LanguageParser::IsDictionaryInitializer() { return this->CurrentToken()->kind == K::OpenBracketToken; }

bool LanguageParser::IsImplicitObjectCreation() {
    if (CurrentToken()->kind != K::OpenParenToken) return false;
    DisposableResetPoint checkpoint(this, true);
    return cs_expression_implicit_object(this, &UsingParserOps(), [](void* data) {
        GreenNode* last = nullptr;
        return static_cast<LanguageParser*>(data)->ScanTupleType(last) != ScanTypeFlags::NotType;
    });
}

GreenNode *LanguageParser::ParseWithExpression(GreenNode *receiverExpression, GreenNode *withKeyword) {
    return cs_expression_with(receiverExpression, withKeyword, ParseInitializer(CS_INITIALIZER_WITH));
}

GreenNode *LanguageParser::ParseObjectOrCollectionInitializer() {
    return ParseInitializer(CS_INITIALIZER_OBJECT_OR_COLLECTION);
}

GreenNode *LanguageParser::ParseInitializer(CsInitializerMode mode) {
    return cs_expression_initializer(this, &UsingParserOps(), mode,
        [](void* data, GreenNode** open, CsInitializerMode mode) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            const bool object = mode == CS_INITIALIZER_OBJECT_OR_COLLECTION;
            if (mode == CS_INITIALIZER_ARRAY) {
                static const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& start, SyntaxListBuilder list,
                                                      SyntaxKind expected, SyntaxKind close) {
                    return self->SkipBadSeparatedListTokensWithExpectedKind(start, list,
                        [](LanguageParser* parser) {
                            return parser->CurrentToken()->kind != K::CommaToken && !parser->IsPossibleVariableInitializer();
                        },
                        [](LanguageParser* parser, SyntaxKind closer) { return parser->CurrentToken()->kind == closer; },
                        expected, close);
                };
                return p.ParseCommaSeparatedSyntaxList(*open, K::CloseBraceToken,
                    [](LanguageParser* self) { return self->IsPossibleVariableInitializer(); },
                    [](LanguageParser* self) { return self->ParseVariableInitializer(); }, skip, true, false, false);
            }
            return p.ParseCommaSeparatedSyntaxList(*open, K::CloseBraceToken,
                object ? +[](LanguageParser* self) { return self->IsInitializerMember(); }
                       : +[](LanguageParser* self) { return self->IsPossibleExpression(); },
                object ? +[](LanguageParser* self) { return self->ParseObjectOrCollectionInitializerMember(); }
                       : +[](LanguageParser* self) { return self->ParseExpressionCore(); },
                SkipBadInitializerListTokens, mode != CS_INITIALIZER_COMPLEX, false, object);
        }, static_cast<unsigned>(Field::Left));
}

GreenNode *LanguageParser::ParseObjectOrCollectionInitializerMember() {
    static const CsInitializerMemberOps ops{
        [](void* data, CsInitializerMode mode) { return static_cast<LanguageParser*>(data)->ParseInitializer(mode); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseBracketedArgumentList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsNamedMemberInitializer(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenAsKind(K::EqualsToken); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossibleRefExpression(); },
    };
    return cs_expression_initializer_member(this, &UsingParserOps(), &ops);
}

LanguageParser::PostSkipAction LanguageParser::SkipBadInitializerListTokens(LanguageParser *self, GreenNode *&startToken,
                                                            SyntaxListBuilder list, SyntaxKind expectedKind,
                                                            SyntaxKind closeKind) {
    return self->SkipBadSeparatedListTokensWithExpectedKind(
        startToken, list,
        [](LanguageParser *p) { return p->CurrentToken()->kind != K::CommaToken && !p->IsPossibleExpression(); },
        [](LanguageParser *p, SyntaxKind closeKind_) { return p->CurrentToken()->kind == closeKind_; }, expectedKind,
        closeKind);
}

GreenNode *LanguageParser::ParseArrayInitializer() {
    return ParseInitializer(CS_INITIALIZER_ARRAY);
}

GreenNode *LanguageParser::ParseStackAllocExpression() {
    static const CsStackAllocOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseType(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseArrayInitializer(); },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsPossibleExpression()
                ? p.AddError(p.ParseExpressionCore(), ErrorCode::ERR_InvalidStackAllocArray) : nullptr;
        },
        [](void* data, GreenNode* comma) {
            return static_cast<LanguageParser*>(data)->AddError(comma, ErrorCode::ERR_InvalidStackAllocArray);
        },
    };
    return cs_expression_stackalloc(this, &UsingParserOps(), &ops);
}

GreenNode *LanguageParser::ParseAnonymousMethodExpression() {
    auto modifiers = ParseAnonymousFunctionModifiers();
    ParserSyntaxContextResetter _(this, /*isInAsyncContext*/ this->IsInAsync() || modifiers.Any(K::AsyncKeyword),
                                  /*isInQueryContext*/ std::nullopt, /*isInFieldKeywordContext*/ std::nullopt,
                                  /*forceConditionalAccessExpression*/ false);

    return cs_expression_anonymous_body(this, &UsingParserOps(), CurrentArena()->Storage(), modifiers.Node(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedParameterList(false); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseBlock(nullptr); });
}

SyntaxList LanguageParser::ParseAnonymousFunctionModifiers() {
    auto modifiers = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, modifiers};
    if (!cs_expression_anonymous_modifiers(this, &UsingParserOps(), modifiers.Storage())) throw std::bad_alloc();
    return modifiers.ToList();
}

bool LanguageParser::IsAnonymousFunctionAsyncModifier() {
    return cs_expression_anonymous_async_modifier(static_cast<CsSyntaxKind>(PeekToken(1)->kind));
}

/// Parse expected lambda expression but assume `x ? () => y :` is a conditional
/// expression rather than a lambda expression with an explicit return type and
/// return null in that case only.
GreenNode *LanguageParser::TryParseLambdaExpression() {
    DisposableResetPoint resetPoint(this, /*resetOnDispose*/ false);
    auto result = ParseLambdaExpression();

    if (cs_expression_retry_nullable_lambda(result, static_cast<CsSyntaxKind>(CurrentToken()->kind),
                                            static_cast<unsigned>(Field::ReturnType))) {
        resetPoint.Reset();
        return nullptr;
    }

    return result;
}

GreenNode *LanguageParser::ParseLambdaExpression() {
    SyntaxList attributes = ParseAttributeDeclarations(/*inExpressionContext*/ true);

    auto modifiers = ParseAnonymousFunctionModifiers();

    ParserSyntaxContextResetter _(this, /*isInAsyncContext*/ this->IsInAsync() || modifiers.Any(K::AsyncKeyword),
                                  /*isInQueryContext*/ std::nullopt, /*isInFieldKeywordContext*/ std::nullopt,
                                  /*forceConditionalAccessExpression*/ false);

    static const CsLambdaExpressionOps ops{
        [](void* data) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, false);
            auto* type = p.ParseReturnType();
            if (p.CurrentToken()->kind == K::OpenParenToken) return type;
            checkpoint.Reset();
            return nullptr;
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseLambdaParameterList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenAsKind(K::IdentifierToken); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseBlock(nullptr); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossibleRefExpression(); },
    };
    return cs_expression_lambda(this, &UsingParserOps(), &ops, attributes.Node(), modifiers.Node());
}

GreenNode *LanguageParser::ParseLambdaParameterList() {
    return cs_expression_lambda_parameters(this, &UsingParserOps(), [](void* data, GreenNode** open) -> GreenNode* {
        auto& p = *static_cast<LanguageParser*>(data);
        struct RestoreTerminator {
            LanguageParser& parser;
            TerminatorState saved;
            ~RestoreTerminator() { parser._termState = saved; }
        } restore{p, p._termState};
        p._termState |= TerminatorState::IsEndOfParameterList;
        static const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& start, SyntaxListBuilder list,
                                              SyntaxKind expected, SyntaxKind close) {
            return self->SkipBadSeparatedListTokensWithExpectedKind(start, list,
                [](LanguageParser* parser) {
                    return parser->CurrentToken()->kind != K::CommaToken && !parser->IsPossibleLambdaParameter();
                },
                [](LanguageParser* parser, SyntaxKind closer) { return parser->CurrentToken()->kind == closer; },
                expected, close);
        };
        return p.ParseCommaSeparatedSyntaxList(*open, K::CloseParenToken,
            [](LanguageParser* self) { return self->IsPossibleLambdaParameter(); },
            [](LanguageParser* self) { return self->ParseLambdaParameter(); }, skip, false, false, false);
    });
}

const CsLambdaParameterLookahead& LanguageParser::LambdaParameterLookahead() {
    static const CsLambdaParameterLookahead ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsTrueIdentifier(p.CurrentToken());
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsFunctionPointerStart(); },
    };
    return ops;
}

bool LanguageParser::IsPossibleLambdaParameter() {
    return cs_expression_lambda_parameter_start(this, &UsingParserOps(), &LambdaParameterLookahead());
}

GreenNode *LanguageParser::ParseLambdaParameter() {
    const SyntaxList attributes = ParseAttributeDeclarations(false);
    return cs_expression_lambda_parameter(this, &UsingParserOps(), attributes.Node(),
        [](void* data) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            auto modifiers = p._pool.Allocate();
            struct ReleaseBuilder {
                SyntaxListPool& pool;
                SyntaxListBuilder builder;
                ~ReleaseBuilder() { pool.Free(builder); }
            } release{p._pool, modifiers};
            p.ParseParameterModifiers(modifiers, false, true);
            return modifiers.ToList();
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ShouldParseLambdaParameterType() ? p.ParseType(ParseTypeMode::Parameter) : nullptr;
        });
}

bool LanguageParser::ShouldParseLambdaParameterType() {
    return cs_expression_lambda_parameter_type(this, &UsingParserOps(), &LambdaParameterLookahead());
}

bool LanguageParser::IsCurrentTokenQueryContextualKeyword() { return IsTokenQueryContextualKeyword(this->CurrentToken()); }

bool LanguageParser::IsTokenQueryContextualKeyword(GreenNode *token) {
    return cs_expression_query_keyword(static_cast<CsSyntaxKind>(token->contextual_kind));
}

bool LanguageParser::IsTokenStartOfNewQueryClause(GreenNode *token) {
    return cs_expression_query_clause(static_cast<CsSyntaxKind>(token->contextual_kind));
}

bool LanguageParser::IsQueryExpression(bool mayBeVariableDeclaration, bool mayBeMemberDeclaration) {
    return this->CurrentToken()->contextual_kind == K::FromKeyword &&
           this->IsQueryExpressionAfterFrom(mayBeVariableDeclaration, mayBeMemberDeclaration);
}

// from_clause ::= from <type>? <identifier> in expression
bool LanguageParser::IsQueryExpressionAfterFrom(bool mayBeVariableDeclaration, bool mayBeMemberDeclaration) {
    return cs_expression_query_after_from(this, &UsingParserOps(), mayBeVariableDeclaration, mayBeMemberDeclaration,
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, true);
            p.EatToken();
            if (p.ScanType() == ScanTypeFlags::NotType) return false;
            const auto kind = p.CurrentToken()->kind;
            return kind == K::IdentifierToken || kind == K::InKeyword;
        });
}

GreenNode *LanguageParser::ParseQueryExpression(Precedence precedence) {
    ParserSyntaxContextResetter restore(this, std::nullopt, true);
    return cs_expression_query(this, static_cast<CsExpressionPrecedence>(precedence),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseQueryClause(CS_SYNTAX_KIND_FromKeyword); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseQueryBody(); },
        [](void* data, GreenNode* from) {
            return static_cast<LanguageParser*>(data)->AddError(
                from, ErrorCode::WRN_PrecedenceInversion, {SyntaxFacts::GetText(K::FromKeyword)});
        });
}

GreenNode *LanguageParser::ParseQueryBody() {
    auto clauses = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, clauses};
    auto* result = cs_expression_query_body(this, &UsingParserOps(), CurrentArena()->Storage(), clauses.Storage(),
        [](void* data, CsSyntaxKind kind) -> GreenNode* {
            return static_cast<LanguageParser*>(data)->ParseQueryClause(kind);
        });
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParseQueryClause(CsSyntaxKind kind) {
    static const CsQueryClauseOps ops{
        [](void* data, GreenNode* name) {
            auto& p = *static_cast<LanguageParser*>(data);
            name = p.WithAdditionalDiagnostics(name, p.GetExpectedTokenError(K::IdentifierToken, name->contextual_kind,
                                                                              name->GetLeadingTriviaWidth(), name->Width()));
            return p.ConvertToMissingWithTrailingTrivia(name, K::IdentifierToken);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenAsKind(K::IdentifierToken); },
        [](void* data, CsSyntaxKind kind) {
            const auto error = kind == CS_SYNTAX_KIND_OnKeyword ? ErrorCode::ERR_ExpectedContextualKeywordOn :
                               kind == CS_SYNTAX_KIND_EqualsKeyword ? ErrorCode::ERR_ExpectedContextualKeywordEquals :
                               ErrorCode::ERR_ExpectedContextualKeywordBy;
            return static_cast<LanguageParser*>(data)->EatContextualToken(static_cast<K>(kind), error);
        },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatToken(K::SelectKeyword, ErrorCode::ERR_ExpectedSelectOrGroup);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->CreateMissingIdentifierName(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto orderings = p._pool.AllocateSeparated();
            struct ReleaseBuilder {
                SyntaxListPool& pool;
                SyntaxListBuilder builder;
                ~ReleaseBuilder() { pool.Free(builder); }
            } release{p._pool, orderings};
            auto* result = cs_expression_query_order_by(data, &UsingParserOps(), CurrentArena()->Storage(),
                                                         orderings.Storage());
            if (!result) throw std::bad_alloc();
            return result;
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseQueryBody(); },
    };
    return cs_expression_query_clause_parse(this, &UsingParserOps(), &ops, kind);
}

// IsIncremental / IsIncrementalAndFactoryContextMatches / MatchesFactoryContext: incremental parsing does not
// exist here (IsIncrementalAndFactoryContextMatches is always false, see csharp_parser_members_f.inc).
// The IsInAsync / ForceConditionalAccessExpression / IsInQuery / IsInFieldKeywordContext properties are in
// csharp_parser_internal.h.

/// Parses a comma separated list of nodes. (See the C# for the parameter documentation.)
SeparatedSyntaxList LanguageParser::ParseCommaSeparatedSyntaxList(GreenNode *&openToken, SyntaxKind closeTokenKind,
                                                                  const IsPossibleElementFn &isPossibleElement,
                                                                  const ParseElementFn &parseElement,
                                                                  const SkipBadTokensFn &skipBadTokens,
                                                                  bool allowTrailingSeparator, bool requireOneElement,
                                                                  bool allowSemicolonAsSeparator) {
    return ParseCommaSeparatedSyntaxList(openToken, closeTokenKind, isPossibleElement, parseElement,
                                         /*immediatelyAbort*/ nullptr, skipBadTokens, allowTrailingSeparator,
                                         requireOneElement, allowSemicolonAsSeparator);
}

SeparatedSyntaxList LanguageParser::ParseCommaSeparatedSyntaxList(GreenNode *&openToken, SyntaxKind closeTokenKind,
                                                                  const IsPossibleElementFn &isPossibleElement,
                                                                  const ParseElementFn &parseElement,
                                                                  const ImmediatelyAbortFn &immediatelyAbort,
                                                                  const SkipBadTokensFn &skipBadTokens,
                                                                  bool allowTrailingSeparator, bool requireOneElement,
                                                                  bool allowSemicolonAsSeparator) {
    struct Context {
        LanguageParser* parser;
        const IsPossibleElementFn& possible;
        const ParseElementFn& element;
        const ImmediatelyAbortFn& abort;
        const SkipBadTokensFn& skip;
    } context{this, isPossibleElement, parseElement, immediatelyAbort, skipBadTokens};
    static const CsSeparatedListOps ops{
        [](void* data) {
            const auto& c = *static_cast<Context*>(data);
            return c.possible(c.parser);
        },
        [](void* data) {
            const auto& c = *static_cast<Context*>(data);
            return c.element(c.parser);
        },
        [](void* data, GreenNode* node) {
            const auto& c = *static_cast<Context*>(data);
            return c.abort && c.abort(node);
        },
        [](void* data, GreenNode** open, CsSyntaxBuilder* list, CsSyntaxKind expected, CsSyntaxKind close) {
            const auto& c = *static_cast<Context*>(data);
            return c.skip(c.parser, *open, SyntaxListBuilder(list), static_cast<K>(expected),
                          static_cast<K>(close)) == PostSkipAction::Abort;
        },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenEvenWithIncorrectKind(K::CommaToken); },
    };
    auto nodes = _pool.AllocateSeparated();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, nodes};
    if (!cs_expression_separated_list(this, &UsingParserOps(), &ops, &context, nodes.Storage(), &openToken,
                                      static_cast<CsSyntaxKind>(closeTokenKind), allowTrailingSeparator,
                                      requireOneElement, allowSemicolonAsSeparator))
        throw std::bad_alloc();
    return nodes.ToList();
}

// GetDisposableResetPoint(resetOnDispose): `DisposableResetPoint x(this, resetOnDispose)` (csharp_parser_internal.h).

LanguageParser::ResetPoint LanguageParser::GetResetPoint() {
    ResetPoint point;
    point.BaseResetPoint = SyntaxParser::GetResetPoint();
    point.TerminatorState_ = _termState;
    point.IsInAsync = IsInAsync();
    point.IsInQuery = IsInQuery();
    point.IsInFieldKeywordContext = IsInFieldKeywordContext();
    return point;
}

void LanguageParser::Reset(ResetPoint &state) {
    _termState = state.TerminatorState_;
    SetIsInAsync(state.IsInAsync);
    SetIsInQuery(state.IsInQuery);
    SetIsInFieldKeywordContext(state.IsInFieldKeywordContext);
    SyntaxParser::Reset(state.BaseResetPoint);
}

void LanguageParser::Release(ResetPoint &state) { SyntaxParser::Release(state.BaseResetPoint); }

// DisposableResetPoint and ResetPoint: csharp_parser_internal.h.

GreenNode *LanguageParser::ConsumeUnexpectedTokens(GreenNode *node) {
    if (CurrentToken()->kind == K::EndOfFileToken) return node;
    auto trailing = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, trailing};
    auto* result = cs_expression_consume_unexpected(this, &UsingParserOps(), CurrentArena()->Storage(),
        trailing.Storage(), node, [](void* data, GreenNode* root, GreenNode* first) {
            return static_cast<LanguageParser*>(data)->AddError(root, ErrorCode::ERR_UnexpectedToken, {first->Text_()});
        });
    if (!result) throw std::bad_alloc();
    return result;
}

bool LanguageParser::ContainsErrorDiagnostic(GreenNode *node) {
    if (!node->ContainsDiagnostics()) return false;
    CsSyntaxBuilder pending{};
    bool found = false;
    const bool scanned = cs_expression_contains_error(node, &pending, [](uint16_t code) {
        return ErrorSeverity(static_cast<ErrorCode>(code)) == DiagnosticSeverity::Error;
    }, &found);
    std::free(pending.data);
    if (!scanned) throw std::bad_alloc();
    return found;
}

}  // namespace csharp
