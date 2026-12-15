// C++ adapters for the C member declaration grammar and parser checkpoints.
// Based on Roslyn's LanguageParser.cs (MIT, .NET Foundation and Contributors).

#include "csharp_parser_internal.h"
#include "csharp_member_grammar.h"

namespace csharp {

namespace {

/** @brief Runs `f` at scope exit: the C# `finally` blocks. */
template <class F>
class Finally {
public:
    explicit Finally(F f) : f_(std::move(f)) {}
    ~Finally() { f_(); }
    Finally(const Finally &) = delete;
    Finally &operator=(const Finally &) = delete;

private:
    F f_;
};

}  // namespace

bool LanguageParser::CanStartMember(SyntaxKind kind) {
    return cs_member_can_start(static_cast<CsSyntaxKind>(kind));
}

bool LanguageParser::IsTypeDeclarationStart() {
    return cs_member_type_start(this, &UsingParserOps());
}

// CanReuseMemberDeclaration: incremental parsing only, not ported.

GreenNode *LanguageParser::ParseMemberDeclaration() {
    // Use a parent kind that causes inclusion of only member declarations that could appear in a struct
    // e.g. including fixed member declarations, but not statements.
    static constexpr SyntaxKind parentKind = SyntaxKind::StructDeclaration;
    return ParseWithStackGuard(
        [](LanguageParser *self) { return self->ParseMemberDeclaration(parentKind); },
        // Creates a dummy declaration node to which we can attach a stack overflow message
        [](LanguageParser *self) {
            return SyntaxFactory::IncompleteMember(nullptr, nullptr, self->CreateMissingIdentifierName());
        });
}

// Returns null if we can't parse anything (even partially).
GreenNode *LanguageParser::ParseMemberDeclarationOrStatement(SyntaxKind parentKind) {
    _recursionDepth++;
    EnsureSufficientExecutionStack(_recursionDepth);
    GreenNode *result = ParseMemberDeclarationOrStatementCore(parentKind);
    _recursionDepth--;
    return result;
}

/// Changes in this function around member parsing should be mirrored in ParseMemberDeclarationCore.
/// Returns null if we can't parse anything (even partially).
GreenNode *LanguageParser::ParseMemberDeclarationOrStatementCore(SyntaxKind parentKind) {
    // "top-level" expressions and statements should never occur inside an asynchronous context
    CS_ASSERT(!IsInAsync());
    CS_ASSERT(parentKind == SyntaxKind::CompilationUnit);

    // (IsIncrementalAndFactoryContextMatches && CanReuseMemberDeclaration(...): no incremental parsing.)

    TerminatorState saveTermState = _termState;

    SyntaxList attributes = ParseStatementAttributeDeclarations();
    bool haveAttributes = attributes.Count() > 0;

    ResetPoint afterAttributesPoint = GetResetPoint();

    SyntaxListBuilder modifiers = _pool.Allocate();

    // Local functions of the C# method. They are always called with this method's `attributes` and
    // `afterAttributesPoint`, which they use directly. Each returns the `out result` (nullptr for false).

    // bool tryParseLocalDeclarationStatement<DeclarationSyntax>(attributes, out result)
    auto tryParseLocalDeclarationStatement = [&](SyntaxKind declarationKind) -> GreenNode * {
        // We are implicitly in an async context
        ParserSyntaxContextResetter _(this, true);
        int lastTokenPosition = -1;
        IsMakingProgress(lastTokenPosition);

        GreenNode *topLevelStatement = ParseLocalDeclarationStatement(attributes);
        if (topLevelStatement != nullptr && topLevelStatement->kind == declarationKind &&
            IsMakingProgress(lastTokenPosition, false)) {
            return SyntaxFactory::GlobalStatement(nullptr, nullptr, topLevelStatement);
        }

        return nullptr;
    };

    // bool tryParseStatement(attributes, ref afterAttributesPoint, out result)
    auto tryParseStatement = [&]() -> GreenNode * {
        DisposableResetPoint resetOnFailurePoint(this, false);

        Reset(afterAttributesPoint);

        if (IsPossibleStatement()) {
            TerminatorState saveTerm = _termState;
            _termState |= TerminatorState::IsPossibleStatementStartOrStop;  // partial statements can abort if a new statement starts

            // We are implicitly in an async context
            ParserSyntaxContextResetter _(this, true);
            GreenNode *statement = ParseStatementCore(attributes, true);

            _termState = saveTerm;

            if (statement != nullptr) {
                return SyntaxFactory::GlobalStatement(nullptr, nullptr, statement);
            }
        }

        resetOnFailurePoint.Reset();

        return nullptr;
    };

    // bool tryParseLocalDeclarationStatementFromStartPoint<DeclarationSyntax>(attributes, ref startPoint, out result)
    auto tryParseLocalDeclarationStatementFromStartPoint = [&](SyntaxKind declarationKind,
                                                               ResetPoint &startPoint) -> GreenNode * {
        DisposableResetPoint resetOnFailurePoint(this, false);

        Reset(startPoint);

        if (GreenNode *res = tryParseLocalDeclarationStatement(declarationKind)) {
            return res;
        }

        resetOnFailurePoint.Reset();
        return nullptr;
    };

    auto isFollowedByPossibleUsingDirective = [&]() -> bool {
        switch (cs_member_using_start(this, &UsingParserOps())) {
        case CS_USING_PLAIN:
            return !IsPossibleTopLevelUsingLocalDeclarationStatement();
        case CS_USING_GLOBAL: {
            DisposableResetPoint reset(this, true);
            EatToken();
            return !IsPossibleTopLevelUsingLocalDeclarationStatement();
        }
        case CS_USING_NONE:
            return false;
        }
        return false;
    };

    // try { ... } finally { _pool.Free(modifiers); _termState = saveTermState; Release(ref afterAttributesPoint); }
    Finally outerFinally([&] {
        _pool.Free(modifiers);
        _termState = saveTermState;
        Release(afterAttributesPoint);
    });

    {
        ParserSyntaxContextResetter reset(this, true);
        struct Context {
            LanguageParser* parser;
            SyntaxList attributes;
        } context{this, attributes};
        static const CsTopStatementOps ops{
            [](void* data) { return static_cast<Context*>(data)->parser->IsAnonymousDelegateExpression(); },
            [](void* data) { return static_cast<Context*>(data)->parser->IsPossibleNewExpression(); },
            [](void* data, CsTopStatement production) -> GreenNode* {
                auto& c = *static_cast<Context*>(data);
                switch (production) {
                case CS_TOP_UNSAFE: return c.parser->ParseUnsafeStatement(c.attributes);
                case CS_TOP_FIXED: return c.parser->ParseFixedStatement(c.attributes);
                case CS_TOP_EXPRESSION: return c.parser->ParseExpressionStatement(c.attributes);
                }
                return nullptr;
            },
        };
        if (auto* statement = cs_member_top_statement(this, &UsingParserOps(), &ops, &context)) return statement;
    }

    // All modifiers that might start an expression are processed above.
    bool isPossibleTypeDeclaration = false;
    ParseModifiers(modifiers, false, true, isPossibleTypeDeclaration);
    bool haveModifiers = (modifiers.Count() > 0);
    GreenNode *result = nullptr;

    struct DeclarationContext {
        LanguageParser* parser;
        SyntaxList attributes;
        SyntaxListBuilder modifiers;
        SyntaxKind parent;
        ResetPoint& afterAttributes;
        decltype(tryParseLocalDeclarationStatementFromStartPoint)& tryLocal;
    } declarationContext{this, attributes, modifiers, parentKind, afterAttributesPoint,
                         tryParseLocalDeclarationStatementFromStartPoint};
    static const CsTopDeclarationOps declarationOps{
        [](void* data, CsSyntaxKind kind) {
            auto& c = *static_cast<DeclarationContext*>(data);
            return c.tryLocal(static_cast<SyntaxKind>(kind), c.afterAttributes);
        },
        [](void* data) {
            auto& c = *static_cast<DeclarationContext*>(data);
            return c.parser->TryParseConversionOperatorDeclaration(c.attributes, c.modifiers);
        },
        [](void* data, CsTopDeclaration production) -> GreenNode* {
            auto& c = *static_cast<DeclarationContext*>(data);
            auto& p = *c.parser;
            switch (production) {
            case CS_TOP_CONSTANT: return p.ParseConstantFieldDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_TOP_EVENT: return p.ParseEventDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_TOP_BUFFER: return p.ParseFixedSizeBufferDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_TOP_NAMESPACE: return p.ParseNamespaceDeclaration(c.attributes, c.modifiers);
            case CS_TOP_TYPE: return p.ParseTypeDeclaration(c.attributes, c.modifiers);
            }
            return nullptr;
        },
    };
    if (cs_member_top_declaration(this, &UsingParserOps(), &declarationOps, &declarationContext,
                                  haveAttributes || haveModifiers, isPossibleTypeDeclaration, &result))
        return result;

    GreenNode *type = ParseReturnType();

    ResetPoint afterTypeResetPoint = GetResetPoint();

    // try { ... } finally { Release(ref afterTypeResetPoint); }
    Finally innerFinally([&] { Release(afterTypeResetPoint); });

    struct TypedContext {
        DeclarationContext& declaration;
        ResetPoint& afterType;
        decltype(tryParseLocalDeclarationStatement)& tryLocal;
        decltype(tryParseStatement)& tryStatement;
        decltype(isFollowedByPossibleUsingDirective)& usingDirective;
    } typed{declarationContext, afterTypeResetPoint, tryParseLocalDeclarationStatement, tryParseStatement,
            isFollowedByPossibleUsingDirective};
    static const CsNestedMemberOps memberOps{
        nullptr,
        [](void* data, CsNestedProduction production, GreenNode* memberType, CsNestedName name) -> GreenNode* {
            auto& c = static_cast<TypedContext*>(data)->declaration;
            auto& p = *c.parser;
            switch (production) {
            case CS_NESTED_OPERATOR: return p.ParseOperatorDeclaration(c.attributes, c.modifiers, memberType, name.qualifier);
            case CS_NESTED_FIELD: return p.ParseNormalFieldDeclaration(c.attributes, c.modifiers, memberType, c.parent);
            case CS_NESTED_METHOD:
                return p.ParseMethodDeclaration(c.attributes, c.modifiers, memberType, name.qualifier, name.identifier,
                                                name.type_parameters);
            default: return nullptr;
            }
        },
        nullptr,
        nullptr,
        [](void* data, GreenNode* memberType, GreenNode** output) {
            auto& c = static_cast<TypedContext*>(data)->declaration;
            return c.parser->IsMisplacedModifier(c.modifiers, c.attributes, memberType, *output);
        },
        [](void* data, GreenNode** qualifier) {
            return static_cast<TypedContext*>(data)->declaration.parser->IsOperatorStart(*qualifier);
        },
        [](void* data, CsNestedName* name) {
            static_cast<TypedContext*>(data)->declaration.parser->ParseMemberName(
                name->qualifier, name->identifier, name->type_parameters, false);
        },
        [](void* data, GreenNode* memberType, CsNestedName name, GreenNode** output) {
            auto& c = static_cast<TypedContext*>(data)->declaration;
            return c.parser->IsNoneOrIncompleteMember(c.parent, c.attributes, c.modifiers, memberType, name.qualifier,
                                                       name.identifier, name.type_parameters, *output);
        },
        [](void* data, GreenNode** memberType, CsNestedName name) {
            auto& c = *static_cast<TypedContext*>(data);
            return c.declaration.parser->ReconsideredTypeAsAsyncModifier(
                c.declaration.modifiers, *memberType, c.afterType, name.qualifier, name.identifier, name.type_parameters);
        },
        [](void* data, GreenNode* memberType, CsNestedName name, GreenNode** output) {
            auto& c = static_cast<TypedContext*>(data)->declaration;
            CS_ASSERT(name.identifier || c.parser->IsStartOfPropertyBody(0));
            return c.parser->TryParseIndexerOrPropertyDeclaration(c.attributes, c.modifiers, memberType, name.qualifier,
                                                                   name.identifier, name.type_parameters, *output);
        },
    };
    static const CsTopTypedOps typedOps{
        [](void* data) {
            GreenNode* ignored = nullptr;
            return static_cast<TypedContext*>(data)->declaration.parser->IsOperatorStart(ignored, false);
        },
        [](void* data) -> GreenNode* {
            auto& c = *static_cast<TypedContext*>(data);
            auto& p = *c.declaration.parser;
            p.Reset(c.declaration.afterAttributes);
            const auto kind = p.CurrentToken()->kind;
            if (kind != SyntaxKind::CloseBraceToken && kind != SyntaxKind::EndOfFileToken && p.IsPossibleStatement()) {
                const auto saved = p._termState;
                p._termState |= TerminatorState::IsPossibleStatementStartOrStop;
                ParserSyntaxContextResetter reset(&p, true);
                auto* statement = p.ParseStatementCore(c.declaration.attributes, true);
                p._termState = saved;
                if (cs_member_accept_top_statement(statement, static_cast<unsigned>(Field::Expression),
                                                   static_cast<unsigned>(Field::SemicolonToken),
                                                   static_cast<unsigned>(Field::UsingKeyword)))
                    return SyntaxFactory::GlobalStatement(nullptr, nullptr, statement);
            }
            p.Reset(c.afterType);
            return nullptr;
        },
        [](void* data, bool refType) -> GreenNode* {
            auto& c = *static_cast<TypedContext*>(data);
            auto& p = *c.declaration.parser;
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsPossibleStatementStartOrStop;
            p.Reset(c.declaration.afterAttributes);
            if (auto* result = c.tryLocal(SyntaxKind::LocalDeclarationStatement)) return result;
            p.Reset(c.afterType);
            if (refType) p._termState = saved;
            return nullptr;
        },
        [](void* data) { return static_cast<TypedContext*>(data)->usingDirective(); },
        [](void* data, CsSyntaxKind kind) {
            auto& c = static_cast<TypedContext*>(data)->declaration;
            return c.tryLocal(static_cast<SyntaxKind>(kind), c.afterAttributes);
        },
        [](void* data) { return static_cast<TypedContext*>(data)->tryStatement(); },
    };
    return cs_member_top_typed(this, &UsingParserOps(), &memberOps, &typedOps, &typed, type, haveAttributes,
                               haveModifiers);
}

const CsIncompleteMemberOps& LanguageParser::IncompleteMemberOps() {
    static const CsIncompleteMemberOps ops{
        static_cast<unsigned>(Field::Type),
        static_cast<unsigned>(Field::Identifier),
        [](void* data, GreenNode* node) {
            return static_cast<IncompleteMemberContext*>(data)->parser->ContainsErrorDiagnostic(node);
        },
        [](void* data) { return static_cast<IncompleteMemberContext*>(data)->modifiers.ToList(); },
        [](void* data, GreenNode* node, const GreenNode* token, uint16_t code, int offset, int width) {
            return static_cast<IncompleteMemberContext*>(data)->parser->AddError(
                node, offset, width, static_cast<ErrorCode>(code), {token->Text_()});
        },
        [](void* data, GreenNode* node) {
            return static_cast<IncompleteMemberContext*>(data)->parser->AddErrorToLastToken(
                node, ErrorCode::ERR_NamespaceUnexpected);
        },
    };
    return ops;
}

bool LanguageParser::IsMisplacedModifier(SyntaxListBuilder modifiers, SyntaxList attributes, GreenNode *type,
                                         GreenNode *&result) {
    IncompleteMemberContext context{this, modifiers};
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, nullptr, nullptr, nullptr};
    return cs_member_misplaced_modifier(this, &UsingParserOps(), &IncompleteMemberOps(), &context, &header, &result);
}

bool LanguageParser::IsNoneOrIncompleteMember(SyntaxKind parentKind, SyntaxList attributes,
                                              SyntaxListBuilder modifiers, GreenNode *type,
                                              GreenNode *explicitInterfaceOpt, GreenNode *identifierOrThisOpt,
                                              GreenNode *typeParameterListOpt, GreenNode *&result) {
    IncompleteMemberContext context{this, modifiers};
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, explicitInterfaceOpt,
                                identifierOrThisOpt, typeParameterListOpt};
    return cs_member_incomplete(this, &UsingParserOps(), &IncompleteMemberOps(), &context, &header,
                                static_cast<CsSyntaxKind>(parentKind), &result);
}

template <class RP>
bool LanguageParser::ReconsideredTypeAsAsyncModifier(SyntaxListBuilder &modifiers, GreenNode *&type,
                                                     RP &afterTypeResetPoint, GreenNode *&explicitInterfaceOpt,
                                                     GreenNode *&identifierOrThisOpt,
                                                     GreenNode *&typeParameterListOpt) {
    auto* token = cs_member_async_token(type, identifierOrThisOpt, typeParameterListOpt,
                                        static_cast<CsSyntaxKind>(CurrentToken()->kind), modifiers.Storage(),
                                        static_cast<unsigned>(Field::Identifier));
    if (!token) return false;
    modifiers.Add(ConvertToKeyword(token));
    Reset(afterTypeResetPoint);
    explicitInterfaceOpt = nullptr;
    identifierOrThisOpt = nullptr;
    typeParameterListOpt = nullptr;
    Release(afterTypeResetPoint);
    type = ParseReturnType();
    afterTypeResetPoint = GetResetPoint();
    return true;
}

bool LanguageParser::TryParseIndexerOrPropertyDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                          GreenNode *type, GreenNode *explicitInterfaceOpt,
                                                          GreenNode *identifierOrThisOpt,
                                                          GreenNode *typeParameterListOpt, GreenNode *&result) {
    switch (cs_member_property_production(this, &UsingParserOps(), identifierOrThisOpt)) {
    case CS_PROPERTY_INDEXER:
        result = ParseIndexerDeclaration(attributes, modifiers, type, explicitInterfaceOpt, identifierOrThisOpt,
                                         typeParameterListOpt);
        return true;
    case CS_PROPERTY_DECLARATION:
        if (!identifierOrThisOpt)
            identifierOrThisOpt = AddError(CreateMissingIdentifierToken(), ErrorCode::ERR_IdentifierExpected);
        result = ParsePropertyDeclaration(attributes, modifiers, type, explicitInterfaceOpt, identifierOrThisOpt,
                                          typeParameterListOpt);
        return true;
    case CS_PROPERTY_NONE:
        result = nullptr;
        return false;
    }
    return false;
}

bool LanguageParser::IsStartOfPropertyBody(int index) {
    return cs_member_property_body(this, &UsingParserOps(), index);
}

// Returns null if we can't parse anything (even partially).
GreenNode *LanguageParser::ParseMemberDeclaration(SyntaxKind parentKind) {
    _recursionDepth++;
    EnsureSufficientExecutionStack(_recursionDepth);
    GreenNode *result = ParseMemberDeclarationCore(parentKind);
    _recursionDepth--;
    return result;
}

/// Changes in this function should be mirrored in ParseMemberDeclarationOrStatementCore.
/// Returns null if we can't parse anything (even partially).
GreenNode *LanguageParser::ParseMemberDeclarationCore(SyntaxKind parentKind) {
    CS_ASSERT(!IsInAsync());
    CS_ASSERT(parentKind != SyntaxKind::CompilationUnit);
    struct Context {
        LanguageParser* parser;
        SyntaxKind parent;
        SyntaxListBuilder modifiers;
        SyntaxList attributes;
        std::optional<ResetPoint> afterType;
    } context{this, parentKind, _pool.Allocate(), {}, {}};
    const auto saved = _termState;
    Finally cleanup([&] {
        if (context.afterType) Release(*context.afterType);
        _pool.Free(context.modifiers);
        _termState = saved;
    });
    static const CsNestedMemberOps ops{
        [](void* data, bool* possibleType) {
            auto& c = *static_cast<Context*>(data);
            c.attributes = c.parser->ParseAttributeDeclarations(false);
            c.parser->ParseModifiers(c.modifiers, false, false, *possibleType);
        },
        [](void* data, CsNestedProduction production, GreenNode* type, CsNestedName name) -> GreenNode* {
            auto& c = *static_cast<Context*>(data);
            auto& p = *c.parser;
            switch (production) {
            case CS_NESTED_EXTENSION: return p.ParseMainTypeDeclaration(c.attributes, c.modifiers);
            case CS_NESTED_CONSTRUCTOR: return p.ParseConstructorDeclaration(c.attributes, c.modifiers);
            case CS_NESTED_DESTRUCTOR: return p.ParseDestructorDeclaration(c.attributes, c.modifiers);
            case CS_NESTED_CONSTANT: return p.ParseConstantFieldDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_NESTED_EVENT: return p.ParseEventDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_NESTED_FIXED: return p.ParseFixedSizeBufferDeclaration(c.attributes, c.modifiers, c.parent);
            case CS_NESTED_TYPE: return p.ParseTypeDeclaration(c.attributes, c.modifiers);
            case CS_NESTED_OPERATOR: return p.ParseOperatorDeclaration(c.attributes, c.modifiers, type, name.qualifier);
            case CS_NESTED_FIELD: return p.ParseNormalFieldDeclaration(c.attributes, c.modifiers, type, c.parent);
            case CS_NESTED_METHOD:
                return p.ParseMethodDeclaration(c.attributes, c.modifiers, type, name.qualifier, name.identifier,
                                                name.type_parameters);
            }
            return nullptr;
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->TryParseConversionOperatorDeclaration(c.attributes, c.modifiers);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            auto* type = c.parser->ParseReturnType();
            c.afterType = c.parser->GetResetPoint();
            return type;
        },
        [](void* data, GreenNode* type, GreenNode** result) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->IsMisplacedModifier(c.modifiers, c.attributes, type, *result);
        },
        [](void* data, GreenNode** qualifier) { return static_cast<Context*>(data)->parser->IsOperatorStart(*qualifier); },
        [](void* data, CsNestedName* name) {
            static_cast<Context*>(data)->parser->ParseMemberName(name->qualifier, name->identifier, name->type_parameters,
                                                               false);
        },
        [](void* data, GreenNode* type, CsNestedName name, GreenNode** result) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->IsNoneOrIncompleteMember(c.parent, c.attributes, c.modifiers, type, name.qualifier,
                                                       name.identifier, name.type_parameters, *result);
        },
        [](void* data, GreenNode** type, CsNestedName name) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->ReconsideredTypeAsAsyncModifier(c.modifiers, *type, *c.afterType, name.qualifier,
                                                             name.identifier, name.type_parameters);
        },
        [](void* data, GreenNode* type, CsNestedName name, GreenNode** result) {
            auto& c = *static_cast<Context*>(data);
            CS_ASSERT(name.identifier || c.parser->IsStartOfPropertyBody(0));
            return c.parser->TryParseIndexerOrPropertyDeclaration(c.attributes, c.modifiers, type, name.qualifier,
                                                                   name.identifier, name.type_parameters, *result);
        },
    };
    return cs_member_nested(this, &UsingParserOps(), &ops, &context);
}

bool LanguageParser::IsExtensionContainerStart() {
    return cs_member_extension_start(CurrentToken());
}

// if the modifiers do not contain async or replace and the type is the identifier "async" or "replace", then
// add that identifier to the modifiers and assign a new type from the identifierOrThisOpt and the
// type parameter list
bool LanguageParser::IsFieldDeclaration(bool isEvent, bool isGlobalScriptLevel) {
    return cs_member_field_start(this, &UsingParserOps(), isEvent, isGlobalScriptLevel);
}

bool LanguageParser::IsOperatorKeyword() {
    return cs_member_operator_keyword(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

bool LanguageParser::IsComplete(GreenNode *node) {
    return cs_member_complete(node);
}

const CsMemberBodyOps& LanguageParser::MemberBodyOps() {
    static const CsMemberBodyOps ops{
        [](void* data) { static_cast<LanguageParser*>(data)->_termState |= TerminatorState::IsEndOfMethodSignature; },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedParameterList(false); },
        [](void* data, CsSyntaxKind kind) { return static_cast<LanguageParser*>(data)->EatTokenAsKind(static_cast<SyntaxKind>(kind)); },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatToken(SyntaxKind::ThisKeyword, ErrorCode::ERR_ThisOrBaseExpected);
        },
        [](void* data, CsSyntaxKind kind, bool report) {
            return static_cast<LanguageParser*>(data)->EatToken(static_cast<SyntaxKind>(kind), report);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedArgumentList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseMethodOrAccessorBodyBlock(nullptr, false); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseArrowExpressionClause(); },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatTokenWithPrejudice(ErrorCode::ERR_UnexpectedSemicolon);
        },
    };
    return ops;
}

GreenNode *LanguageParser::ParseConstructorDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    const auto saved = _termState;
    Finally restore([&] { _termState = saved; });
    auto* node = cs_member_constructor(this, &UsingParserOps(), &MemberBodyOps(), CurrentArena()->Storage(),
                                       attributes.Node(), modifiers.Storage());
    if (!node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::ParseConstructorInitializer() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::ColonToken || CurrentToken()->kind == SyntaxKind::EqualsGreaterThanToken);
    return cs_member_constructor_initializer(this, &UsingParserOps(), &MemberBodyOps());
}

GreenNode *LanguageParser::ParseDestructorDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::TildeToken);
    auto* node = cs_member_destructor(this, &UsingParserOps(), &MemberBodyOps(), CurrentArena()->Storage(),
                                      attributes.Node(), modifiers.Storage());
    if (!node) throw std::bad_alloc();
    return node;
}

void LanguageParser::ParseBlockAndExpressionBodiesWithSemicolon(GreenNode *&blockBody, GreenNode *&expressionBody,
                                                                GreenNode *&semicolon, bool parseSemicolonAfterBlock) {
    const auto body = cs_member_body(this, &UsingParserOps(), &MemberBodyOps(), parseSemicolonAfterBlock);
    blockBody = body.block;
    expressionBody = body.expression;
    semicolon = body.semicolon;
}

bool LanguageParser::IsEndOfTypeParameterList() {
    return cs_member_type_parameter_end(this, &UsingParserOps());
}

bool LanguageParser::IsEndOfMethodSignature() {
    return CurrentToken()->kind == SyntaxKind::SemicolonToken || CurrentToken()->kind == SyntaxKind::OpenBraceToken;
}

bool LanguageParser::IsEndOfTypeSignature() {
    return CurrentToken()->kind == SyntaxKind::SemicolonToken || CurrentToken()->kind == SyntaxKind::OpenBraceToken;
}

bool LanguageParser::IsEndOfNameInExplicitInterface() {
    return CurrentToken()->kind == SyntaxKind::DotToken || CurrentToken()->kind == SyntaxKind::ColonColonToken;
}

bool LanguageParser::IsEndOfFunctionPointerParameterList(bool errored) {
    return CurrentToken()->kind == (errored ? SyntaxKind::CloseParenToken : SyntaxKind::GreaterThanToken);
}

bool LanguageParser::IsEndOfFunctionPointerCallingConvention() {
    return CurrentToken()->kind == SyntaxKind::CloseBracketToken;
}

GreenNode *LanguageParser::ParseMethodDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers, GreenNode *type,
                                                  GreenNode *explicitInterfaceOpt, GreenNode *identifier,
                                                  GreenNode *typeParameterList) {
    const auto saved = _termState;
    Finally restore([&] { _termState = saved; });
    static const CsMethodParserOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto previous = p._termState;
            p._termState |= TerminatorState::IsEndOfMethodSignature;
            return static_cast<uint32_t>(previous);
        },
        [](void* data, uint32_t state) {
            static_cast<LanguageParser*>(data)->_termState = static_cast<TerminatorState>(state);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto constraints = p._pool.Allocate();
            Finally cleanup([&] { p._pool.Free(constraints); });
            p.ParseTypeParameterConstraintClauses(constraints);
            return constraints.ToList();
        },
        [](void* data, GreenNode* node, const GreenNode* colon) {
            return static_cast<LanguageParser*>(data)->AddErrorToFirstToken(node, ErrorCode::ERR_UnexpectedToken,
                                                                          {colon->Text_()});
        },
        [](void* data, bool async) {
            auto* p = static_cast<LanguageParser*>(data);
            CS_ASSERT(!p->IsInAsync());
            ParserSyntaxContextResetter reset(p, async);
            return cs_member_body(p, &UsingParserOps(), &MemberBodyOps(), true);
        },
    };
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, explicitInterfaceOpt,
                                identifier, typeParameterList};
    auto* method = cs_member_method(this, &UsingParserOps(), &MemberBodyOps(), &ops, CurrentArena()->Storage(),
                                    &header);
    if (!method) throw std::bad_alloc();
    return method;
}

GreenNode *LanguageParser::ParseReturnType() {
    const auto saved = _termState;
    _termState |= TerminatorState::IsEndOfReturnType;
    Finally restore([&] { _termState = saved; });
    return ParseTypeOrVoid();
}

bool LanguageParser::IsEndOfReturnType() {
    return cs_member_return_type_end(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

GreenNode *LanguageParser::TryParseConversionOperatorDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    ResetPoint point = GetResetPoint();
    Finally release([&] { Release(point); });
    struct Checkpoint {
        LanguageParser* parser;
        ResetPoint& point;
    } checkpoint{this, point};
    static const CsConversionParserOps ops{
        [](void* data) {
            auto& c = *static_cast<Checkpoint*>(data);
            c.parser->Reset(c.point);
        },
        [](void* data) {
            auto& c = *static_cast<Checkpoint*>(data);
            c.parser->Release(c.point);
            c.point = c.parser->GetResetPoint();
        },
        [](void* data, bool commit) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint reset(&p, !commit);
            int position = -1;
            p.IsMakingProgress(position, true);
            p.ScanNamedTypePart();
            const bool part = p.IsDotOrColonColon() ||
                (p.IsMakingProgress(position, false) && p.CurrentToken()->kind != SyntaxKind::OpenParenToken);
            if (commit && !part) reset.Reset();
            return part;
        },
        [](void* data, GreenNode** name, GreenNode** separator) {
            static_cast<LanguageParser*>(data)->AccumulateExplicitInterfaceName(*name, *separator);
        },
        [](void* data, GreenNode* separator) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ConvertToMissingWithTrailingTrivia(p.AddError(separator, ErrorCode::ERR_AliasQualAsExpression),
                                                          SyntaxKind::DotToken);
        },
        [](void* data, GreenNode* separator) {
            auto& p = *static_cast<LanguageParser*>(data);
            separator = p.WithAdditionalDiagnostics(separator, p.GetExpectedTokenError(
                SyntaxKind::DotToken, separator->kind, separator->GetLeadingTriviaWidth(), separator->Width()));
            return p.ConvertToMissingWithTrailingTrivia(separator, SyntaxKind::DotToken);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), ErrorCode::ERR_IdentifierExpected);
        },
        [](const GreenNode* type) {
            SeparatedSyntaxList elements(GetField(type, Field::Elements));
            return elements.Count() == 2 && elements.SeparatorCount() == 1 && elements.GetSeparator(0)->IsMissing() &&
                   elements[1]->IsMissing();
        },
        [](void* data, GreenNode** keyword) {
            return static_cast<LanguageParser*>(data)->TryEatCheckedOrHandleUnchecked(*keyword);
        },
    };
    bool recognized;
    auto* node = cs_member_conversion(this, &UsingParserOps(), &MemberBodyOps(), &ops, &checkpoint,
                                      CurrentArena()->Storage(), attributes.Node(), modifiers.Storage(), &recognized);
    if (recognized && !node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::TryEatCheckedOrHandleUnchecked(GreenNode *&operatorKeyword) {
    return cs_member_checked(this, &UsingParserOps(), &operatorKeyword, [](void* data, GreenNode* token) {
        return static_cast<LanguageParser*>(data)->AddError(token, ErrorCode::ERR_MisplacedUnchecked);
    });
}

GreenNode *LanguageParser::ParseOperatorDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                    GreenNode *type, GreenNode *explicitInterfaceOpt) {
    struct Context {
        LanguageParser* parser;
        SyntaxList attributes;
        SyntaxListBuilder modifiers;
        GreenNode* type;
    } context{this, attributes, modifiers, type};
    static const CsOperatorParserOps ops{
        [](void* data, const GreenNode* firstToken) -> GreenNode* {
            auto& c = *static_cast<Context*>(data);
            auto& p = *c.parser;
            GreenNode *conversionOperator = p.TryParseConversionOperatorDeclaration(c.attributes, c.modifiers);
            if (conversionOperator != nullptr) {
                // We need to ensure the type syntax the user provided gets an appropriate error and is placed as
                // leading skipped trivia for the explicit/implicit keyword.
                GreenNode *newImplicitOrExplicitKeyword =
                    p.AddLeadingSkippedSyntax(GetField(conversionOperator, Field::ImplicitOrExplicitKeyword),
                                            p.AddError(c.type, ErrorCode::ERR_BadOperatorSyntax, {firstToken->Text_()}));
                // conversionOperator.Update(...): a new node with the new keyword; the old node's own diagnostics kept.
                GreenNode *updated = SyntaxFactory::ConversionOperatorDeclaration(
                    GetField(conversionOperator, Field::AttributeLists), GetField(conversionOperator, Field::Modifiers),
                    newImplicitOrExplicitKeyword, GetField(conversionOperator, Field::ExplicitInterfaceSpecifier),
                    GetField(conversionOperator, Field::OperatorKeyword), GetField(conversionOperator, Field::CheckedKeyword),
                    GetField(conversionOperator, Field::Type), GetField(conversionOperator, Field::ParameterList),
                    GetField(conversionOperator, Field::Body), GetField(conversionOperator, Field::ExpressionBody),
                    GetField(conversionOperator, Field::SemicolonToken));
                if (conversionOperator->diag_count > 0) {
                    updated = WithDiagnosticsGreen(updated, conversionOperator->diags, conversionOperator->diag_count);
                }
                return updated;
            }
            return nullptr;
        },
        [](void* data, GreenNode** keyword) {
            return static_cast<LanguageParser*>(data)->TryEatCheckedOrHandleUnchecked(*keyword);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsAtDotDotToken() ? p.EatDotDotToken() : p.EatToken();
        },
        [](void* data, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->ConvertToMissingWithTrailingTrivia(token, SyntaxKind::PlusToken);
        },
        [](void* data, GreenNode* node, uint16_t code, int offset, int width, CsSyntaxKind argument) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto error = static_cast<ErrorCode>(code);
            const Text text = SyntaxFacts::GetText(static_cast<SyntaxKind>(argument));
            if (argument == CS_SYNTAX_KIND_None) {
                return offset < 0 ? p.AddError(node, error)
                                  : p.WithAdditionalDiagnostics(node, p.MakeError(offset, width, error));
            }
            return offset < 0 ? p.AddError(node, error, {text})
                              : p.WithAdditionalDiagnostics(node, p.MakeError(offset, width, error, {text}));
        },
        [](const GreenNode* parameters) { return SeparatedSyntaxList(GetField(parameters, Field::Parameters)).Count(); },
    };
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, explicitInterfaceOpt, nullptr, nullptr};
    auto* node = cs_member_operator(this, &UsingParserOps(), &MemberBodyOps(), &ops, &context,
                                    CurrentArena()->Storage(), &header);
    if (!node) throw std::bad_alloc();
    return node;
}

const CsPropertyParserOps& LanguageParser::PropertyParserOps() {
    static const CsPropertyParserOps ops{
        [](void* data, GreenNode* name) {
            return static_cast<LanguageParser*>(data)->AddError(name, ErrorCode::ERR_UnexpectedGenericName);
        },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatTokenEvenWithIncorrectKind(SyntaxKind::OpenBraceToken);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseBracketedParameterList(); },
        [](void* data, bool indexer) {
            return static_cast<LanguageParser*>(data)->ParseAccessorList(
                indexer ? AccessorDeclaringKind::Indexer : AccessorDeclaringKind::Property);
        },
        [](void* data) {
            auto* p = static_cast<LanguageParser*>(data);
            ParserSyntaxContextResetter reset(p, std::nullopt, std::nullopt, /*isInFieldKeywordContext:*/ true);
            return p->ParseArrowExpressionClause();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseVariableInitializer(); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseIndexerDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                   GreenNode *type, GreenNode *explicitInterfaceOpt,
                                                   GreenNode *thisKeyword, GreenNode *typeParameterList) {
    CS_ASSERT(thisKeyword->kind == SyntaxKind::ThisKeyword);
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, explicitInterfaceOpt,
                                thisKeyword, typeParameterList};
    auto* result = cs_member_property(this, &UsingParserOps(), &MemberBodyOps(), &PropertyParserOps(),
                                      CurrentArena()->Storage(), &header, true);
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParsePropertyDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                    GreenNode *type, GreenNode *explicitInterfaceOpt,
                                                    GreenNode *identifier, GreenNode *typeParameterList) {
    const CsMemberHeader header{attributes.Node(), modifiers.Storage(), type, explicitInterfaceOpt,
                                identifier, typeParameterList};
    auto* result = cs_member_property(this, &UsingParserOps(), &MemberBodyOps(), &PropertyParserOps(),
                                      CurrentArena()->Storage(), &header, false);
    if (!result) throw std::bad_alloc();
    return result;
}

const CsAccessorParserOps& LanguageParser::AccessorParserOps() {
    static const CsAccessorParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTerminator(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleAccessor(); },
        [](void* data) {
            auto& context = *static_cast<AccessorParseContext*>(data);
            return context.parser->ParseAccessorDeclaration(context.kind);
        },
        [](void* data, GreenNode** open, CsSyntaxBuilder* list, uint16_t code) {
            return static_cast<LanguageParser*>(data)->SkipBadAccessorListTokens(
                       *open, SyntaxListBuilder(list), static_cast<ErrorCode>(code)) == PostSkipAction::Abort;
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseAttributeDeclarations(false).Node(); },
        [](void* data, CsSyntaxBuilder* list) {
            bool possibleType = false;
            static_cast<LanguageParser*>(data)->ParseModifiers(SyntaxListBuilder(list), true, false, possibleType);
        },
        [](void* data, uint16_t code) {
            return static_cast<LanguageParser*>(data)->EatToken(SyntaxKind::IdentifierToken, static_cast<ErrorCode>(code));
        },
        [](void* data, GreenNode* name, uint16_t code) {
            return static_cast<LanguageParser*>(data)->AddError(name, static_cast<ErrorCode>(code));
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatAccessorSemicolon(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseMethodOrAccessorBodyBlock(nullptr, true); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseAccessorList(AccessorDeclaringKind declaringKind) {
    AccessorParseContext context{this, declaringKind};
    auto list = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(list); });
    auto* node = cs_member_accessor_list(this, &UsingParserOps(), &AccessorParserOps(), &context,
                                          CurrentArena()->Storage(), list.Storage(),
                                          declaringKind == AccessorDeclaringKind::Event);
    if (!node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::ParseArrowExpressionClause() {
    return cs_member_ref_expression(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(Precedence::Expression);
    }, true);
}

GreenNode *LanguageParser::ParsePossibleRefExpression() {
    return cs_member_ref_expression(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->IsPossibleLambdaExpression(Precedence::Expression);
    }, false);
}

LanguageParser::PostSkipAction LanguageParser::SkipBadAccessorListTokens(GreenNode *&openBrace, SyntaxListBuilder list,
                                                         ErrorCode error) {
    return SkipBadListTokensWithErrorCode(
        openBrace, list,
        [](LanguageParser *p) { return p->CurrentToken()->kind != SyntaxKind::CloseBraceToken && !p->IsPossibleAccessor(); },
        [](LanguageParser *p) { return p->IsTerminator(); }, error);
}

bool LanguageParser::IsPossibleAccessor() {
    return cs_member_possible_accessor(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->IsPossibleAttributeDeclaration();
    });
}

bool LanguageParser::IsPossibleAccessorModifier() {
    return cs_member_accessor_modifier(this, &UsingParserOps());
}

// (PostSkipAction: csharp_parser_types.inc.)

LanguageParser::PostSkipAction LanguageParser::SkipBadSeparatedListTokensWithExpectedKind(
    GreenNode *&startToken, SyntaxListBuilder list, const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *, SyntaxKind)> &abortFunction, SyntaxKind expected, SyntaxKind closeKind) {
    // We're going to cheat here and pass the underlying SyntaxListBuilder of "list" to the helper method so that
    // it can append skipped trivia to the last element, regardless of whether that element is a node or a token.
    GreenNode *trailingTrivia = nullptr;
    PostSkipAction action = SkipBadListTokensWithExpectedKindHelper(list, isNotExpectedFunction, abortFunction,
                                                                    expected, closeKind, trailingTrivia);
    if (trailingTrivia != nullptr) {
        startToken = AddTrailingSkippedSyntax(startToken, trailingTrivia);
    }
    return action;
}

LanguageParser::PostSkipAction LanguageParser::SkipBadListTokensWithErrorCode(
    GreenNode *&startToken, SyntaxListBuilder list, const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *)> &abortFunction, ErrorCode error) {
    GreenNode *trailingTrivia = nullptr;
    PostSkipAction action =
        SkipBadListTokensWithErrorCodeHelper(list, isNotExpectedFunction, abortFunction, error, trailingTrivia);
    if (trailingTrivia != nullptr) {
        startToken = AddTrailingSkippedSyntax(startToken, trailingTrivia);
    }
    return action;
}

/// WARNING: it is possible that "list" is really the underlying builder of a SeparateSyntaxListBuilder,
/// so it is important that we not add anything to the list.
LanguageParser::PostSkipAction LanguageParser::SkipBadListTokensWithExpectedKindHelper(
    SyntaxListBuilder list, const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *, SyntaxKind)> &abortFunction, SyntaxKind expected, SyntaxKind closeKind,
    GreenNode *&trailingTrivia) {
    GreenNode* skipped = nullptr;
    const auto action = SkipBadTokensWithExpectedKind(isNotExpectedFunction, abortFunction, expected, closeKind, skipped);
    cs_member_attach_list_trivia(this, &UsingParserOps(), list.Storage(), skipped, &trailingTrivia);
    return action;
}

LanguageParser::PostSkipAction LanguageParser::SkipBadListTokensWithErrorCodeHelper(
    SyntaxListBuilder list, const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *)> &abortFunction, ErrorCode error, GreenNode *&trailingTrivia) {
    GreenNode* skipped = nullptr;
    const auto action = SkipBadTokensWithErrorCode(isNotExpectedFunction, abortFunction, error, skipped);
    cs_member_attach_list_trivia(this, &UsingParserOps(), list.Storage(), skipped, &trailingTrivia);
    return action;
}

LanguageParser::PostSkipAction LanguageParser::SkipBadTokensWithExpectedKind(
    const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *, SyntaxKind)> &abortFunction, SyntaxKind expected, SyntaxKind closeKind,
    GreenNode *&trailingTrivia) {
    struct Context {
        LanguageParser* parser;
        const std::function<bool(LanguageParser*)>& unexpected;
        const std::function<bool(LanguageParser*, SyntaxKind)>& abort;
        SyntaxKind expected;
        SyntaxKind close;
    } context{this, isNotExpectedFunction, abortFunction, expected, closeKind};
    static const CsMemberSkipOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.unexpected(c.parser);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.abort(c.parser, c.close) || c.parser->IsTerminator();
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->EatTokenEvenWithIncorrectKind(c.expected);
        },
    };
    auto nodes = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(nodes); });
    bool aborted;
    if (!cs_member_skip_list(this, &UsingParserOps(), &ops, &context, CurrentArena()->Storage(), nodes.Storage(),
                             &trailingTrivia, &aborted)) throw std::bad_alloc();
    return aborted ? PostSkipAction::Abort : PostSkipAction::Continue;
}

LanguageParser::PostSkipAction LanguageParser::SkipBadTokensWithErrorCode(
    const std::function<bool(LanguageParser *)> &isNotExpectedFunction,
    const std::function<bool(LanguageParser *)> &abortFunction, ErrorCode errorCode, GreenNode *&trailingTrivia) {
    struct Context {
        LanguageParser* parser;
        const std::function<bool(LanguageParser*)>& unexpected;
        const std::function<bool(LanguageParser*)>& abort;
        ErrorCode error;
    } context{this, isNotExpectedFunction, abortFunction, errorCode};
    static const CsMemberSkipOps ops{
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.unexpected(c.parser);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.abort(c.parser);
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->EatTokenWithPrejudice(c.error);
        },
    };
    auto nodes = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(nodes); });
    bool aborted;
    if (!cs_member_skip_list(this, &UsingParserOps(), &ops, &context, CurrentArena()->Storage(), nodes.Storage(),
                             &trailingTrivia, &aborted)) throw std::bad_alloc();
    return aborted ? PostSkipAction::Abort : PostSkipAction::Continue;
}

GreenNode *LanguageParser::ParseAccessorDeclaration(AccessorDeclaringKind declaringKind) {
    ParserSyntaxContextResetter reset(this, std::nullopt, std::nullopt,
                                     /*isInFieldKeywordContext:*/ declaringKind == AccessorDeclaringKind::Property);
    auto modifiers = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(modifiers); });
    auto* node = cs_member_accessor(this, &UsingParserOps(), &MemberBodyOps(), &AccessorParserOps(),
                                     CurrentArena()->Storage(), modifiers.Storage(),
                                     declaringKind == AccessorDeclaringKind::Event);
    if (!node) throw std::bad_alloc();
    return node;
}

GreenNode *LanguageParser::EatAccessorSemicolon() {
    return EatToken(SyntaxKind::SemicolonToken, IsFeatureEnabled() /* IDS_FeatureExpressionBodiedAccessor */
                                                    ? ErrorCode::ERR_SemiOrLBraceOrArrowExpected
                                                    : ErrorCode::ERR_SemiOrLBraceExpected);
}

GreenNode *LanguageParser::ParseParenthesizedParameterList(bool forExtensionOrUnion) {
    return ParseParameterListNode(false, forExtensionOrUnion);
}

GreenNode *LanguageParser::ParseBracketedParameterList() {
    return ParseParameterListNode(true, false);
}

GreenNode *LanguageParser::ParseParameterListNode(bool bracketed, bool required) {
    const auto items = [](void* data, GreenNode** open, CsSyntaxKind close, bool requireOne) {
        auto& p = *static_cast<LanguageParser*>(data);
        const auto saved = p._termState;
        p._termState |= TerminatorState::IsEndOfParameterList;
        Finally restore([&] { p._termState = saved; });
        const ParseElementFn parameter = requireOne
            ? ParseElementFn([](LanguageParser* self) { return self->ParseParameter(true); })
            : ParseElementFn([](LanguageParser* self) { return self->ParseParameter(false); });
        const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& opener, SyntaxListBuilder list,
                                        SyntaxKind expected, SyntaxKind closer) {
            return self->SkipBadSeparatedListTokensWithExpectedKind(
                opener, list,
                [](LanguageParser* q) {
                    return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleParameter();
                },
                [](LanguageParser* q, SyntaxKind kind) { return q->CurrentToken()->kind == kind; },
                expected, closer);
        };
        return p.ParseCommaSeparatedSyntaxList(
                    *open, static_cast<SyntaxKind>(close), [](LanguageParser* self) { return self->IsPossibleParameter(); },
                    parameter, skip, false, requireOne, false).GetWithSeparators().Node();
    };
    return cs_member_parameter_list(this, &UsingParserOps(), items, bracketed, required);
}

bool LanguageParser::IsEndOfParameterList() {
    SyntaxKind kind = CurrentToken()->kind;
    return kind == SyntaxKind::CloseParenToken || kind == SyntaxKind::CloseBracketToken ||
           kind == SyntaxKind::SemicolonToken;
}

const CsParameterParserOps& LanguageParser::ParameterParserOps() {
    static const CsParameterParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, bool pointer, bool lambda) {
            return static_cast<LanguageParser*>(data)->IsDefiniteScopedModifier(pointer, lambda);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseAttributeDeclarations(false).Node(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseType(ParseTypeMode::Parameter); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierToken(), ErrorCode::ERR_IdentifierExpected);
        },
        [](void* data, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->AddError(token, ErrorCode::ERR_BadArraySyntax);
        },
    };
    return ops;
}

bool LanguageParser::IsPossibleParameter() {
    return cs_member_parameter_start(this, &UsingParserOps(), &ParameterParserOps());
}

GreenNode *LanguageParser::ParseParameter(bool identifierIsOptional) {
    auto modifiers = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(modifiers); });
    auto* node = cs_member_parameter(this, &UsingParserOps(), &ParameterParserOps(), CurrentArena()->Storage(),
                                      modifiers.Storage(), identifierIsOptional);
    if (!node) throw std::bad_alloc();
    return node;
}

bool LanguageParser::NoTriviaBetween(GreenNode *token1, GreenNode *token2) {
    return cs_member_adjacent(token1, token2);
}

bool LanguageParser::IsParameterModifierIncludingScoped(GreenNode *token) {
    return cs_member_parameter_modifier(token, true);
}

bool LanguageParser::IsParameterModifierExcludingScoped(GreenNode *token) {
    return cs_member_parameter_modifier(token, false);
}

void LanguageParser::ParseParameterModifiers(SyntaxListBuilder modifiers, bool isFunctionPointerParameter,
                                             bool isLambdaParameter) {
    CS_ASSERT(!(isFunctionPointerParameter && isLambdaParameter));
    if (!cs_member_parameter_modifiers(this, &UsingParserOps(), &ParameterParserOps(), modifiers.Storage(),
                                       isFunctionPointerParameter, isLambdaParameter)) throw std::bad_alloc();
}

const CsFieldParserOps& LanguageParser::FieldParserOps() {
    static const CsFieldParserOps ops{
        [](void* data, GreenNode* type, CsSyntaxKind parent, CsFieldProduction production) {
            const auto flags = production == CS_FIELD_FIXED ? VariableFlags::Fixed
                : production == CS_FIELD_EVENT ? VariableFlags::None : VariableFlags::LocalOrField;
            return static_cast<LanguageParser*>(data)->ParseFieldDeclarationVariableDeclarators(
                type, flags, static_cast<SyntaxKind>(parent)).GetWithSeparators().Node();
        },
        [](void* data, GreenNode* node, uint16_t code) {
            return static_cast<LanguageParser*>(data)->AddError(node, static_cast<ErrorCode>(code));
        },
        [](void* data) {
            CsEventName result{};
            static_cast<LanguageParser*>(data)->ParseMemberName(result.qualifier, result.name, result.type_parameters, true);
            return result;
        },
        [](void* data, GreenNode* original) {
            auto& p = *static_cast<LanguageParser*>(data);
            return original ? p.ConvertToMissingWithTrailingTrivia(original, SyntaxKind::IdentifierToken)
                            : p.CreateMissingIdentifierToken();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseAccessorList(AccessorDeclaringKind::Event); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseFixedSizeBufferDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                           SyntaxKind parentKind) {
    auto* field = cs_member_field(this, &UsingParserOps(), &FieldParserOps(), CurrentArena()->Storage(),
                                   attributes.Node(), modifiers.Storage(), nullptr, static_cast<CsSyntaxKind>(parentKind),
                                   CS_FIELD_FIXED);
    if (!field) throw std::bad_alloc();
    return field;
}

GreenNode *LanguageParser::ParseEventDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                 SyntaxKind parentKind) {
    auto* field = cs_member_field(this, &UsingParserOps(), &FieldParserOps(), CurrentArena()->Storage(),
                                   attributes.Node(), modifiers.Storage(), nullptr, static_cast<CsSyntaxKind>(parentKind),
                                   CS_FIELD_EVENT);
    if (!field) throw std::bad_alloc();
    return field;
}

GreenNode *LanguageParser::ParseNormalFieldDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                       GreenNode *type, SyntaxKind parentKind) {
    auto* field = cs_member_field(this, &UsingParserOps(), &FieldParserOps(), CurrentArena()->Storage(),
                                   attributes.Node(), modifiers.Storage(), type, static_cast<CsSyntaxKind>(parentKind),
                                   CS_FIELD_NORMAL);
    if (!field) throw std::bad_alloc();
    return field;
}

}  // namespace csharp
