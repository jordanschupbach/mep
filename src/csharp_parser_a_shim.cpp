// C++ parser adapters for compilation units, namespaces, attributes, and type declarations.
// Grammar and recovery decisions are implemented in csharp_parser_directives.c.

#include "csharp_parser_internal.h"
#include "csharp_parser_directives.h"

namespace csharp {

namespace {

/** @brief A C# `finally` block: runs the callable when the scope is left (returns and exceptions alike). */
template <class F>
struct Finally {
    F f;
    ~Finally() { f(); }
};
template <class F>
Finally(F) -> Finally<F>;

}  // namespace

// The C# constructor also takes oldTree / changes / cancellationToken (incremental parsing, not ported) and
// passes preLexIfNotIncremental: true to the base (the base's business here).
LanguageParser::LanguageParser(Lexer *lexer_, LexerMode lexerMode) : SyntaxParser(lexer_, lexerMode, false) {}

LanguageParser::~LanguageParser() = default;

bool LanguageParser::IsSomeWord(SyntaxKind kind) {
    return cs_parser_some_word(static_cast<CsSyntaxKind>(kind));
}

// Parsing rule terminating conditions.  This is how we know if it is
// okay to abort the current parsing rule when unexpected tokens occur.

bool LanguageParser::IsTerminator() {
    static const CsTerminatorPredicate predicates[] = {
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsNamespaceMemberStartOrStop(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsAttributeDeclarationTerminator(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleAggregateClauseStartOrStop(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleMemberStartOrStop(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfReturnType(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfParameterList(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFieldDeclaration(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleEndOfVariableDeclaration(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfTypeArgumentList(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleStatementStartOrStop(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFixedStatement(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfTryBlock(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfCatchClause(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFilterClause(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfCatchBlock(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfDoWhileExpression(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfForStatementArgument(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfDeclarationClause(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfArgumentList(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleSwitchSection(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfTypeParameterList(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfMethodSignature(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfNameInExplicitInterface(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFunctionPointerParameterList(/*errored:*/ false); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFunctionPointerParameterList(/*errored:*/ true); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfFunctionPointerCallingConvention(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsEndOfTypeSignature(); },
    };
    return cs_parser_is_terminator(this, static_cast<CsSyntaxKind>(CurrentToken()->kind),
                                    static_cast<uint32_t>(_termState), predicates, std::size(predicates));
}

// GetOldParent (incremental parsing only): not ported. NamespaceBodyBuilder: csharp_parser_types.inc.

GreenNode *LanguageParser::ParseCompilationUnit() {
    return ParseWithStackGuard(
        [](LanguageParser *p) { return p->ParseCompilationUnitCore(); },
        [](LanguageParser *) {
            auto* empty = cs_parser_empty_compilation_unit(CurrentArena()->Storage());
            if (!empty) throw std::bad_alloc();
            return empty;
        });
}

GreenNode *LanguageParser::ParseCompilationUnitCore() {
    return ParseNamespaceContainer({}, {}, true);
}

GreenNode *LanguageParser::ParseWithStackGuard(const ParseElementFn &parseFunc,
                                               const ParseElementFn &createEmptyNodeFunc) {
    // If this value is non-zero then we are nesting calls to ParseWithStackGuard which should not be
    // happening.  It's not a bug but it's inefficient and should be changed.
    CS_ASSERT(_recursionDepth == 0);

    try {
        return parseFunc(this);
    } catch (const InsufficientExecutionStack &) {
        return CreateForGlobalFailure(lexer->TextWindow.Position(), createEmptyNodeFunc(this));
    }
}

GreenNode *LanguageParser::CreateForGlobalFailure(int position, GreenNode *node) {
    // Turn the complete input into a single skipped token. This avoids running the lexer, and therefore
    // the preprocessor directive parser, which may itself run into the same problem that caused the
    // original failure.
    // (A one-element list is the element itself.)
    const Text text = lexer->TextWindow.Text_();
    auto* fileAsTrivia = cs_parser_stack_skipped_text(CurrentArena()->Storage(), {text.data(), text.size()});
    if (!fileAsTrivia) throw std::bad_alloc();
    node = AddLeadingSkippedSyntax(node, fileAsTrivia);
    ForceEndOfFile();  // force the scanner to report that it is at the end of the input.
    return AddError(node, position, 0, ErrorCode::ERR_InsufficientStack);
}

GreenNode *LanguageParser::ParseNamespaceDeclaration(SyntaxList attributeLists, SyntaxListBuilder modifiers) {
    _recursionDepth++;
    EnsureSufficientExecutionStack(_recursionDepth);
    GreenNode *result = ParseNamespaceDeclarationCore(attributeLists, modifiers);
    _recursionDepth--;
    return result;
}

GreenNode *LanguageParser::ParseNamespaceDeclarationCore(SyntaxList attributeLists, SyntaxListBuilder modifiers) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::NamespaceKeyword);
    return ParseNamespaceContainer(attributeLists, modifiers, false);
}

GreenNode *LanguageParser::ParseNamespaceContainer(SyntaxList attributes, SyntaxListBuilder modifiers,
                                                    bool compilationUnit) {
    struct Context {
        LanguageParser* parser;
        NamespaceBodyBuilder body;
        SyntaxListBuilder modifiers;
        SyntaxListBuilder initialBad;
    } context{this, NamespaceBodyBuilder(_pool), modifiers, {}};
    Finally cleanup{[&] {
        context.body.Free(_pool);
        if (!context.initialBad.IsNull()) _pool.Free(context.initialBad);
    }};
    static const CsNamespaceParserOps ops{
        [](void* data, GreenNode** opener, CsSyntaxKind kind) {
            auto& c = *static_cast<Context*>(data);
            c.parser->ParseNamespaceBody(*opener, c.body, c.initialBad, static_cast<SyntaxKind>(kind));
            CS_ASSERT(kind == CS_SYNTAX_KIND_CompilationUnit || c.initialBad.IsNull());
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return CsNamespaceLists{c.body.Externs.ToList(), c.body.Usings.ToList(), c.body.Attributes.ToList(),
                                    c.body.Members.ToList(), c.initialBad.ToList()};
        },
        [](void* data) { return static_cast<Context*>(data)->modifiers.ToList(); },
        [](void* parser) {
            auto* p = static_cast<LanguageParser*>(parser);
            const auto brace = SyntaxKind::OpenBraceToken;
            return p->ConvertToMissingWithTrailingTrivia(p->EatTokenEvenWithIncorrectKind(brace), brace);
        },
        [](void* parser, GreenNode* node, GreenNode* skipped) {
            return static_cast<LanguageParser*>(parser)->AddLeadingSkippedSyntax(node, skipped);
        },
    };
    return compilationUnit ? cs_parser_compilation_unit(this, &UsingParserOps(), &ops, &context)
                           : cs_parser_namespace(this, &UsingParserOps(), &ops, &context, attributes.Node());
}

/// Are we at a modifier which is valid on a type declaration or at a type keyword?
bool LanguageParser::IsTypeModifierOrTypeKeyword(SyntaxKind kind) {
    return cs_parser_type_modifier_or_keyword(static_cast<CsSyntaxKind>(kind));
}

void LanguageParser::AddSkippedNamespaceText(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                                             SyntaxListBuilder &initialBadNodes, GreenNode *skippedSyntax) {
    auto** target = cs_parser_namespace_skipped_target(&openBraceOrSemicolon, body.Members.Storage(),
                                                       body.Attributes.Storage(), body.Usings.Storage(),
                                                       body.Externs.Storage());
    if (target) {
        *target = AddTrailingSkippedSyntax(*target, skippedSyntax);
    } else {
        if (initialBadNodes.IsNull()) initialBadNodes = _pool.Allocate();
        initialBadNodes.AddRange(SyntaxList(skippedSyntax));
    }
}


void LanguageParser::ParseNamespaceBody(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                                        SyntaxListBuilder &initialBadNodes, SyntaxKind parentKind) {
    bool sawMemberDeclarationOnlyValidWithinTypeDeclaration = false;
    ParseNamespaceBodyWorker(openBraceOrSemicolon, body, initialBadNodes, parentKind,
                             sawMemberDeclarationOnlyValidWithinTypeDeclaration);

    if (!sawMemberDeclarationOnlyValidWithinTypeDeclaration) return;

    static const CsNamespaceRecoveryOps ops{
        static_cast<unsigned>(Field::Members),
        static_cast<unsigned>(Field::CloseBraceToken),
        static_cast<unsigned>(Field::SemicolonToken),
        [](void* parser, GreenNode* member, GreenNode* brace) {
            auto& p = *static_cast<LanguageParser*>(parser);
            return p.AddLeadingSkippedSyntax(member, p.AddError(brace, ErrorCode::ERR_InvalidMemberDecl, {u"}"}));
        },
        [](void* parser, bool last) {
            auto& p = *static_cast<LanguageParser*>(parser);
            const auto kind = SyntaxKind::CloseBraceToken;
            return last ? p.EatToken(kind)
                        : p.AddError(SyntaxFactory::MissingToken(kind), ErrorCode::ERR_RbraceExpected);
        },
    };
    SyntaxListBuilder output = _pool.Allocate();
    SyntaxListBuilder typeMembers = _pool.Allocate();
    Finally release{[&] {
        _pool.Free(typeMembers);
        _pool.Free(output);
    }};
    if (!cs_parser_recover_namespace_members(this, CurrentArena()->Storage(), &ops, body.Members.Storage(),
                                             output.Storage(), typeMembers.Storage())) throw std::bad_alloc();
    std::swap(body.Members, output);
}

void LanguageParser::ParseNamespaceBodyWorker(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                                              SyntaxListBuilder &initialBadNodes, SyntaxKind parentKind,
                                              bool &sawMemberDeclarationOnlyValidWithinTypeDeclaration) {
    CS_ASSERT(!IsInAsync());
    const bool isGlobal = openBraceOrSemicolon == nullptr;
    const TerminatorState saveTerm = _termState;
    _termState |= TerminatorState::IsNamespaceMemberStartOrStop;
    struct Context {
        LanguageParser* parser;
        GreenNode*& opener;
        NamespaceBodyBuilder& body;
        SyntaxListBuilder& initialBad;
        SyntaxListBuilder pending;
    } context{this, openBraceOrSemicolon, body, initialBadNodes, _pool.Allocate()};
    Finally cleanup{[&] {
        _termState = saveTerm;
        AddIncompleteMembers(context.pending, body);
        _pool.Free(context.pending);
    }};

    static const CsNamespaceBodyOps ops{
        [](void* data, bool skip) {
            auto& c = *static_cast<Context*>(data);
            if (skip) c.parser->ReduceIncompleteMembers(c.pending, c.opener, c.body, c.initialBad);
            else AddIncompleteMembers(c.pending, c.body);
        },
        [](void* data, CsNamespaceDestination destination, GreenNode* node) {
            auto& c = *static_cast<Context*>(data);
            switch (destination) {
            case CS_NS_EXTERN: c.body.Externs.Add(node); break;
            case CS_NS_USING: c.body.Usings.Add(node); break;
            case CS_NS_ATTRIBUTE: c.body.Attributes.Add(node); break;
            case CS_NS_MEMBER: c.body.Members.Add(node); break;
            case CS_NS_PENDING: c.pending.Add(node); break;
            case CS_NS_SKIPPED: c.parser->AddSkippedNamespaceText(c.opener, c.body, c.initialBad, node); break;
            }
        },
        [](void* data) {
            auto& p = *static_cast<Context*>(data)->parser;
            SyntaxListBuilder attributes = p._pool.Allocate();
            SyntaxListBuilder modifiers = p._pool.Allocate();
            Finally release{[&] {
                p._pool.Free(attributes);
                p._pool.Free(modifiers);
            }};
            return p.ParseNamespaceDeclaration(attributes, modifiers);
        },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseUsingDirective(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->IsPossibleTopLevelUsingLocalDeclarationStatement(); },
        [](void* data, bool expressionContext) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsPossibleGlobalAttributeDeclaration() ? p.TryParseAttributeDeclaration(expressionContext) : nullptr;
        },
        [](void* data, GreenNode* attribute) {
            auto& p = *static_cast<LanguageParser*>(data);
            GreenNode* target = GetField(attribute, Field::Target);
            GreenNode* identifier = p.AddError(GetField(target, Field::Identifier), ErrorCode::ERR_GlobalAttributesNotFirst);
            GreenNode* updated = WithSlot(target, FieldSlot(target->kind, Field::Identifier), identifier);
            return WithSlot(attribute, FieldSlot(attribute->kind, Field::Target), updated);
        },
        [](void* data, CsSyntaxKind parent, bool global) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto kind = static_cast<SyntaxKind>(parent);
            return global ? p.ParseMemberDeclarationOrStatement(kind) : p.ParseMemberDeclaration(kind);
        },
        [](void* data, GreenNode* node, uint16_t code, bool firstToken) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto error = static_cast<ErrorCode>(code);
            return firstToken ? p.AddErrorToFirstToken(node, error) : p.AddError(node, error);
        },
    };
    sawMemberDeclarationOnlyValidWithinTypeDeclaration =
        cs_parser_namespace_body(this, &UsingParserOps(), &ops, &context, static_cast<CsSyntaxKind>(parentKind), isGlobal);
}

void LanguageParser::AddIncompleteMembers(SyntaxListBuilder &incompleteMembers, NamespaceBodyBuilder &body) {
    if (!cs_parser_flush_namespace_pending(incompleteMembers.Storage(), body.Members.Storage(), nullptr, nullptr))
        throw std::bad_alloc();
}

void LanguageParser::ReduceIncompleteMembers(SyntaxListBuilder &incompleteMembers, GreenNode *&openBraceOrSemicolon,
                                             NamespaceBodyBuilder &body, SyntaxListBuilder &initialBadNodes) {
    struct Context {
        LanguageParser* parser;
        GreenNode*& opener;
        NamespaceBodyBuilder& body;
        SyntaxListBuilder& initialBad;
    } context{this, openBraceOrSemicolon, body, initialBadNodes};
    cs_parser_flush_namespace_pending(incompleteMembers.Storage(), body.Members.Storage(), &context,
        [](void* data, GreenNode* node) {
            auto& c = *static_cast<Context*>(data);
            c.parser->AddSkippedNamespaceText(c.opener, c.body, c.initialBad, node);
        });
}

bool LanguageParser::IsPossibleNamespaceMemberDeclaration() {
    return cs_parser_namespace_member(this, &UsingParserOps());
}


bool LanguageParser::IsNamespaceMemberStartOrStop() {
    return cs_parser_namespace_terminator(this, &UsingParserOps());
}

const CsUsingParserOps& LanguageParser::UsingParserOps() {
    static const CsUsingParserOps ops{
        [](void* p, int offset) { return static_cast<LanguageParser*>(p)->PeekToken(offset); },
        [](void* p, CsSyntaxKind kind) { return static_cast<LanguageParser*>(p)->EatToken(static_cast<SyntaxKind>(kind)); },
        [](void* p, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(p)->EatContextualToken(static_cast<SyntaxKind>(kind));
        },
        [](void* p, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(p)->TryEatToken(static_cast<SyntaxKind>(kind));
        },
        [](void* p) { return static_cast<LanguageParser*>(p)->EatToken(); },
        [](void* p, GreenNode* token) { return static_cast<LanguageParser*>(p)->ConvertToKeyword(token); },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseIdentifierToken(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->IsNamedAssignment(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->IsPossibleNamespaceMemberDeclaration(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseQualifiedName(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseType(); },
        [](void* p, CsSyntaxKind kind, CsSyntaxKind actual) {
            return static_cast<LanguageParser*>(p)->CreateMissingToken(static_cast<SyntaxKind>(kind),
                                                                       static_cast<SyntaxKind>(actual));
        },
        [](void* p, GreenNode* node, GreenNode* skipped) {
            return static_cast<LanguageParser*>(p)->AddTrailingSkippedSyntax(node, skipped);
        },
        [](void* p, GreenNode* token) {
            return static_cast<LanguageParser*>(p)->AddError(token, ErrorCode::ERR_BadStaticAfterUnsafe);
        },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseIdentifierName(); },
        [](void* p) { return static_cast<LanguageParser*>(p)->ParseExpressionCore(); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseNameEquals() {
    CS_ASSERT(IsNamedAssignment());
    return cs_parser_name_equals(this, &UsingParserOps());
}

GreenNode *LanguageParser::ParseUsingDirective() {
    auto* directive = cs_parser_using(this, &UsingParserOps(), CurrentArena()->Storage());
    if (!directive) throw std::bad_alloc();
    return directive;
}

bool LanguageParser::IsPossibleGlobalAttributeDeclaration() {
    return cs_parser_global_attribute(this, &UsingParserOps());
}

bool LanguageParser::IsPossibleAttributeDeclaration() {
    if (CurrentToken()->kind != SyntaxKind::OpenBracketToken) return false;
    DisposableResetPoint reset(this, /*resetOnDispose:*/ true);
    return cs_parser_attribute_start(this, &UsingParserOps(), &AttributeParserOps());
}

SyntaxList LanguageParser::ParseAttributeDeclarations(bool inExpressionContext) {
    TerminatorState saveTerm = _termState;
    _termState |= TerminatorState::IsAttributeDeclarationTerminator;

    // An attribute can never appear *inside* an attribute argument (since a lambda expression cannot be used as
    // a constant argument value).  However, during parsing we can end up in a state where we're trying to
    // exactly that, through a path of Attribute->Argument->Expression->Attribute (since attributes can not be
    // on lambda expressions).
    //
    // Worse, when we are in a deeply ambiguous (or gibberish) scenario, where we see lots of code with `... [
    // ... [ ... ] ... ] ...`, we can get into exponential speculative parsing where we try `[ ... ]` both as an
    // attribute *and* a collection expression.
    //
    // Since we cannot ever legally have an attribute within an attribute, we bail out here immediately
    // syntactically.  This does mean we won't parse something like: `[X([Y]() => {})]` without errors, but that
    // is not semantically legal anyway.
    if (saveTerm == _termState) return SyntaxList();

    SyntaxListBuilder attributes = _pool.Allocate();
    Finally cleanup{[&] {
        _termState = saveTerm;
        _pool.Free(attributes);
    }};
    if (!cs_parser_attribute_lists(this, &AttributeParserOps(), inExpressionContext, attributes.Storage()))
        throw std::bad_alloc();
    return SyntaxList(attributes.ToListNode());
}

bool LanguageParser::IsAttributeDeclarationTerminator() {
    return CurrentToken()->kind == SyntaxKind::CloseBracketToken || IsPossibleAttributeDeclaration();  // start of a new one...
}

const CsAttributeParserOps& LanguageParser::AttributeParserOps() {
    static const CsAttributeParserOps ops{
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsTrueIdentifier(); },
        [](void* checkpoint) { static_cast<DisposableResetPoint*>(checkpoint)->Reset(); },
        [](void* data, GreenNode** open) {
            auto& parser = *static_cast<LanguageParser*>(data);
            const SkipBadTokensFn skip = [](LanguageParser* p, GreenNode*& opener, SyntaxListBuilder items,
                                             SyntaxKind expected, SyntaxKind close) {
                return p->SkipBadSeparatedListTokensWithExpectedKind(
                    opener, items,
                    [](LanguageParser* q) {
                        return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleAttribute();
                    },
                    [](LanguageParser* q, SyntaxKind closer) { return q->CurrentToken()->kind == closer; },
                    expected, close);
            };
            auto attributes = parser.ParseCommaSeparatedSyntaxList(
                *open, SyntaxKind::CloseBracketToken,
                IsPossibleElementFn([](LanguageParser* p) { return p->IsPossibleAttribute(); }),
                ParseElementFn([](LanguageParser* p) { return p->ParseAttribute(); }), skip,
                /*allowTrailingSeparator:*/ true, /*requireOneElement:*/ true, /*allowSemicolonAsSeparator:*/ false);
            return attributes.GetWithSeparators().Node();
        },
        [](void* data, GreenNode** open) {
            auto& parser = *static_cast<LanguageParser*>(data);
            const SkipBadTokensFn skip = [](LanguageParser* p, GreenNode*& opener, SyntaxListBuilder items,
                                             SyntaxKind expected, SyntaxKind close) {
                return p->SkipBadSeparatedListTokensWithExpectedKind(
                    opener, items,
                    [](LanguageParser* q) {
                        return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleAttributeArgument();
                    },
                    [](LanguageParser* q, SyntaxKind closer) { return q->CurrentToken()->kind == closer; },
                    expected, close);
            };
            const ImmediatelyAbortFn abort = [](GreenNode* argument) {
                return cs_parser_attribute_argument_aborts(argument, static_cast<unsigned>(Field::Expression),
                    static_cast<unsigned>(Field::Token), static_cast<unsigned>(Field::StringStartToken),
                    static_cast<unsigned>(Field::StringEndToken));
            };
            auto arguments = parser.ParseCommaSeparatedSyntaxList(
                *open, SyntaxKind::CloseParenToken,
                IsPossibleElementFn([](LanguageParser* p) { return p->IsPossibleAttributeArgument(); }),
                ParseElementFn([](LanguageParser* p) { return p->ParseAttributeArgument(); }), abort, skip,
                /*allowTrailingSeparator:*/ false, /*requireOneElement:*/ false, /*allowSemicolonAsSeparator:*/ false);
            return arguments.GetWithSeparators().Node();
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleAttributeDeclaration(); },
        [](void* parser, bool expressionContext) {
            return static_cast<LanguageParser*>(parser)->TryParseAttributeDeclaration(expressionContext);
        },
    };
    return ops;
}

GreenNode *LanguageParser::TryParseAttributeDeclaration(bool inExpressionContext) {
    DisposableResetPoint reset(this, /*resetOnDispose:*/ false);
    return cs_parser_attribute_list(this, &UsingParserOps(), &AttributeParserOps(), &reset, inExpressionContext);
}

bool LanguageParser::IsPossibleAttribute() { return IsTrueIdentifier(); }

GreenNode *LanguageParser::ParseAttribute() {
    return cs_parser_attribute(this, &UsingParserOps(), &AttributeParserOps());
}

bool LanguageParser::IsPossibleAttributeArgument() { return IsPossibleExpression(); }

GreenNode *LanguageParser::ParseAttributeArgument() {
    return cs_parser_attribute_argument(this, &UsingParserOps());
}

DeclarationModifiers LanguageParser::GetModifierExcludingScoped(GreenNode *token) {
    return GetModifierExcludingScoped(token->kind, token->contextual_kind);
}

DeclarationModifiers LanguageParser::GetModifierExcludingScoped(SyntaxKind kind, SyntaxKind contextualKind) {
    return static_cast<DeclarationModifiers>(
        cs_parser_declaration_modifier(static_cast<CsSyntaxKind>(kind), static_cast<CsSyntaxKind>(contextualKind)));
}

const CsModifierParserOps& LanguageParser::ModifierParserOps() {
    static const CsModifierParserOps ops{
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ParsePossibleScopedKeyword(false, false); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPartialType(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPartialMember(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleAccessorModifier(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ShouldContextualKeywordBeTreatedAsModifier(false); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ScanType() != ScanTypeFlags::NotType; },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleMemberName(); },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsTypeDeclarationStart(); },
    };
    return ops;
}

void LanguageParser::ParseModifiers(SyntaxListBuilder tokens, bool forAccessors, bool forTopLevelStatements,
                                    bool &isPossibleTypeDeclaration) {
    CS_ASSERT(!(forAccessors && forTopLevelStatements));
    if (!cs_parser_modifiers(this, &UsingParserOps(), &ModifierParserOps(), tokens.Storage(), forAccessors,
                             forTopLevelStatements, &isPossibleTypeDeclaration)) throw std::bad_alloc();
}

bool LanguageParser::ShouldContextualKeywordBeTreatedAsModifier(bool parsingStatementNotDeclaration) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::IdentifierToken &&
              GetModifierExcludingScoped(CurrentToken()) != DeclarationModifiers::None);
    if (cs_parser_noncontextual_modifier(PeekToken(1))) return true;
    DisposableResetPoint reset(this, /*resetOnDispose:*/ true);
    return cs_parser_contextual_modifier(this, &UsingParserOps(), &ModifierParserOps(), parsingStatementNotDeclaration);
}

bool LanguageParser::IsPartialType() {
    CS_ASSERT(CurrentToken()->contextual_kind == SyntaxKind::PartialKeyword);
    return cs_parser_partial_type(this, &UsingParserOps());
}

bool LanguageParser::IsPartialMember() {
    CS_ASSERT(CurrentToken()->contextual_kind == SyntaxKind::PartialKeyword);
    if (cs_parser_partial_member_start(this, &UsingParserOps())) return true;
    DisposableResetPoint reset(this, /*resetOnDispose:*/ true);
    return cs_parser_partial_member_type(this, &UsingParserOps(), &ModifierParserOps());
}

bool LanguageParser::IsPossibleMemberName() {
    return cs_parser_member_name(this, &UsingParserOps());
}

GreenNode *LanguageParser::ParseTypeDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    CS_ASSERT(!IsInAsync());
    switch (cs_parser_type_production(CurrentToken())) {
    case CS_TYPE_MAIN: return ParseMainTypeDeclaration(attributes, modifiers);
    case CS_TYPE_DELEGATE: return ParseDelegateDeclaration(attributes, modifiers);
    case CS_TYPE_ENUM: return ParseEnumDeclaration(attributes, modifiers);
    case CS_TYPE_INVALID:
        CS_ASSERT(false);
        return nullptr;
    }
    return nullptr;
}

GreenNode *LanguageParser::ParseMainTypeDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::ClassKeyword || CurrentToken()->kind == SyntaxKind::StructKeyword ||
              CurrentToken()->kind == SyntaxKind::InterfaceKeyword ||
              CurrentToken()->contextual_kind == SyntaxKind::RecordKeyword ||
              CurrentToken()->contextual_kind == SyntaxKind::ExtensionKeyword ||
              CurrentToken()->contextual_kind == SyntaxKind::UnionKeyword);

    // "top-level" expressions and statements should never occur inside an asynchronous context
    CS_ASSERT(!IsInAsync());

    static const CsTypeHeaderOps ops{
        [](void* data, GreenNode* keyword, GreenNode* misplaced) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddLeadingSkippedSyntax(p.AddError(keyword, ErrorCode::ERR_MisplacedRecord), misplaced);
        },
        [](void* data, GreenNode* keyword, GreenNode* name) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddTrailingSkippedSyntax(keyword, p.AddError(name, ErrorCode::ERR_ExtensionDisallowsName));
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ParseTypeParameterList(); },
        [](void* parser, bool extensionOrUnion) {
            return static_cast<LanguageParser*>(parser)->ParseParenthesizedParameterList(extensionOrUnion);
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ParseBaseList(); },
    };
    CsTypeHeader header{};
    if (!cs_parser_type_keyword(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), &header))
        throw std::bad_alloc();

    TerminatorState outerSaveTerm = _termState;
    _termState |= TerminatorState::IsEndOfTypeSignature;

    TerminatorState saveTerm = _termState;
    _termState |= TerminatorState::IsPossibleAggregateClauseStartOrStop;
    cs_parser_type_header(this, &UsingParserOps(), &ops, &header);
    _termState = saveTerm;

    SyntaxListBuilder members = _pool.Allocate();
    SyntaxListBuilder constraints;
    Finally cleanup{[&] {
        _termState = outerSaveTerm;
        _pool.Free(members);
        if (!constraints.IsNull()) _pool.Free(constraints);
    }};
    if (CurrentToken()->contextual_kind == SyntaxKind::WhereKeyword) {
        constraints = _pool.Allocate();
        ParseTypeParameterConstraintClauses(constraints);
    }
    _termState = outerSaveTerm;

    CsTypeBody body{};
    if (!cs_parser_type_body(this, &UsingParserOps(), &TypeBodyOps(), static_cast<CsSyntaxKind>(header.keyword->kind),
                             members.Storage(), &body)) throw std::bad_alloc();
    return cs_parser_construct_type(&header, attributes.Node(), modifiers.ToList(), constraints.ToList(),
                                    body.open, members.ToList(), body.close, body.semicolon);
}

const CsTypeBodyOps& LanguageParser::TypeBodyOps() {
    static const CsTypeBodyOps ops{
        [](void* parser, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(parser)->CanStartMember(static_cast<SyntaxKind>(kind));
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsTerminator(); },
        [](void* parser) {
            auto& p = *static_cast<LanguageParser*>(parser);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsPossibleMemberStartOrStop;
            return static_cast<uint32_t>(saved);
        },
        [](void* parser, uint32_t state) {
            static_cast<LanguageParser*>(parser)->_termState = static_cast<TerminatorState>(state);
        },
        [](void* parser, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(parser)->ParseMemberDeclaration(static_cast<SyntaxKind>(kind));
        },
        [](void* parser, GreenNode** previous) {
            static_cast<LanguageParser*>(parser)->SkipBadMemberListTokens(*previous);
        },
        [](void* parser, GreenNode* token) {
            return static_cast<LanguageParser*>(parser)->AddError(token, ErrorCode::ERR_InvalidMemberDecl,
                                                                  {token->Text_()});
        },
    };
    return ops;
}

void LanguageParser::SkipBadMemberListTokens(GreenNode *&previousNode) {
    auto tokens = _pool.Allocate();
    Finally cleanup{[&] { _pool.Free(tokens); }};
    auto* result = cs_parser_skip_member_tokens(this, &UsingParserOps(), &TypeBodyOps(), CurrentArena()->Storage(),
                                                 tokens.Storage(), previousNode);
    if (!result) throw std::bad_alloc();
    previousNode = result;
}

bool LanguageParser::IsPossibleMemberStartOrStop() {
    return IsPossibleMemberStart() || CurrentToken()->kind == SyntaxKind::CloseBraceToken;
}

bool LanguageParser::IsPossibleAggregateClauseStartOrStop() {
    return cs_parser_aggregate_terminator(this, &UsingParserOps());
}

const CsConstraintParserOps& LanguageParser::ConstraintParserOps() {
    static const CsConstraintParserOps ops{
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsPossibleType(); },
        [](void* data, GreenNode** colon, CsSyntaxBuilder* storage) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.SkipBadSeparatedListTokensWithExpectedKind(
                *colon, SyntaxListBuilder(storage),
                [](LanguageParser* q) {
                    return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleAttribute();
                },
                [](LanguageParser* q, SyntaxKind) {
                    return q->CurrentToken()->kind == SyntaxKind::OpenBraceToken || q->IsCurrentTokenWhereOfConstraintClause();
                },
                SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->ParseParenthesizedArgumentList(); },
        [](void* data, uint16_t code) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.AddError(p.CreateMissingIdentifierName(), static_cast<ErrorCode>(code));
        },
        [](void* data, GreenNode* node, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->AddError(node, ErrorCode::ERR_UnexpectedToken,
                                                               {SyntaxFacts::GetText(static_cast<SyntaxKind>(kind))});
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto bounds = p._pool.AllocateSeparated();
            Finally cleanup{[&] { p._pool.Free(bounds); }};
            auto* result = cs_parser_allows_constraint(&p, &UsingParserOps(), CurrentArena()->Storage(), bounds.Storage());
            if (!result) throw std::bad_alloc();
            return result;
        },
        [](void* parser) { return static_cast<LanguageParser*>(parser)->IsTrueIdentifier(); },
        [](void* data, CsSyntaxBuilder* bounds) {
            auto& p = *static_cast<LanguageParser*>(data);
            GreenNode* opener = nullptr;
            return p.SkipBadSeparatedListTokensWithExpectedKind(
                opener, SyntaxListBuilder(bounds),
                [](LanguageParser* q) {
                    return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleTypeParameterConstraint();
                },
                [](LanguageParser* q, SyntaxKind) {
                    return q->CurrentToken()->kind == SyntaxKind::OpenBraceToken ||
                           q->IsCurrentTokenWhereOfConstraintClause();
                },
                SyntaxKind::CommaToken) == PostSkipAction::Abort;
        },
        [](void* data, CsSyntaxBuilder* bounds, GreenNode* skipped) {
            static_cast<LanguageParser*>(data)->AddTrailingSkippedSyntax(SyntaxListBuilder(bounds), skipped);
        },
    };
    return ops;
}

GreenNode *LanguageParser::ParseBaseList() {
    CS_ASSERT(Any(_termState & TerminatorState::IsEndOfTypeSignature));
    if (CurrentToken()->kind != SyntaxKind::ColonToken) return nullptr;
    auto list = _pool.AllocateSeparated();
    Finally cleanup{[&] { _pool.Free(list); }};
    auto* result = cs_parser_base_list(this, &UsingParserOps(), &ConstraintParserOps(), CurrentArena()->Storage(),
                                       list.Storage());
    if (!result) throw std::bad_alloc();
    return result;
}

bool LanguageParser::IsCurrentTokenWhereOfConstraintClause() {
    return cs_parser_where_clause(this, &UsingParserOps());
}

void LanguageParser::ParseTypeParameterConstraintClauses(SyntaxListBuilder list) {
    if (CurrentToken()->contextual_kind != SyntaxKind::WhereKeyword) return;
    auto bounds = _pool.AllocateSeparated();
    Finally cleanup{[&] { _pool.Free(bounds); }};
    if (!cs_parser_constraint_clauses(this, &UsingParserOps(), &ConstraintParserOps(), CurrentArena()->Storage(),
                                      list.Storage(), bounds.Storage(),
                                      Any(_termState & TerminatorState::IsEndOfTypeSignature))) throw std::bad_alloc();
}

bool LanguageParser::IsPossibleTypeParameterConstraint() {
    return cs_parser_possible_constraint(this, &UsingParserOps(), &ConstraintParserOps());
}

bool LanguageParser::IsPossibleMemberStart() { return CanStartMember(CurrentToken()->kind); }

}  // namespace csharp
