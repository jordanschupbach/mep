// LanguageParser, part D: statements, blocks, local declarations and local functions -- a translation of
// Roslyn's LanguageParser.cs lines 8197-11027 (ParseStatement .. TryParseLocalFunctionStatementBody), in the
// C# order. See csharp_parser_internal.h for the translation conventions.
//
// C# evaluates call arguments left to right; C++ does not, so wherever a factory call's arguments consume
// tokens (`_syntaxFactory.X(this.EatToken(..), this.ParseY())`) they are first evaluated into locals, in the
// C# order.

#include <cstdlib>

#include "csharp_parser_internal.h"
#include "csharp_statement_grammar.h"

namespace csharp {

namespace {

/** @brief Runs a callable at scope exit (a C# `finally`). */
template <class F>
struct Finally {
    F f;
    explicit Finally(F fn) : f(std::move(fn)) {}
    ~Finally() { f(); }
    Finally(const Finally &) = delete;
    Finally &operator=(const Finally &) = delete;
};
template <class F>
Finally(F) -> Finally<F>;

}  // namespace

GreenNode *LanguageParser::ParseStatement() {
    return ParseWithStackGuard(
        [](LanguageParser *self) -> GreenNode * {
            return cs_statement_entry(self,
                [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedStatement(); },
                [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionStatement(nullptr); });
        },
        [](LanguageParser *) -> GreenNode * {
            return cs_statement_missing(CurrentArena()->Storage());
        });
}

GreenNode *LanguageParser::ParsePossiblyAttributedStatement() {
    return ParseStatementCore(ParseStatementAttributeDeclarations(), /*isGlobal:*/ false);
}

SyntaxList LanguageParser::ParseStatementAttributeDeclarations() {
    if (CurrentToken()->kind != SyntaxKind::OpenBracketToken) return nullptr;

    static const CsStatementAttributeOps ops{
        [](void* data) { static_cast<LanguageParser*>(data)->ParseCollectionExpression(); },
        [](void* data) { static_cast<LanguageParser*>(data)->ParseBracketedArgumentList(); },
        [](CsSyntaxKind kind) {
            const auto syntaxKind = static_cast<SyntaxKind>(kind);
            return IsExpectedBinaryOperator(syntaxKind) || IsExpectedAssignmentOperator(syntaxKind);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* type = p.ParseReturnType();
            return !p.ContainsErrorDiagnostic(type) && p.IsTrueIdentifier();
        },
    };
    DisposableResetPoint checkpoint(this, false);
    const bool collection = cs_statement_collection_prefix(this, &UsingParserOps(), &ops);
    checkpoint.Reset();
    return collection ? SyntaxList() : ParseAttributeDeclarations(true);
}

GreenNode *LanguageParser::ParseStatementCore(SyntaxList attributes, bool isGlobal) {
    if (GreenNode *reused = TryReuseStatement(attributes, isGlobal)) {
        return reused;
    }

    ResetPoint resetPointBeforeStatement = GetResetPoint();
    Finally finally_([this, &resetPointBeforeStatement] {
        _recursionDepth--;
        Release(resetPointBeforeStatement);
    });
    _recursionDepth++;
    EnsureSufficientExecutionStack(_recursionDepth);

    struct Context {
        LanguageParser* parser;
        SyntaxList attributes;
        bool global;
        ResetPoint& checkpoint;
    } context{this, attributes, isGlobal, resetPointBeforeStatement};
    return cs_statement_dispatch(this, &UsingParserOps(), attributes.Node(), &context,
        [](void* data, CsStatementProduction production) -> GreenNode* {
            auto& c = *static_cast<Context*>(data);
            auto& p = *c.parser;
            const auto attrs = c.attributes;
            switch (production) {
            case CS_STMT_FIXED: return p.ParseFixedStatement(attrs);
            case CS_STMT_BREAK: return p.ParseBreakStatement(attrs);
            case CS_STMT_CONTINUE: return p.ParseContinueStatement(attrs);
            case CS_STMT_TRY: return p.ParseTryStatement(attrs);
            case CS_STMT_CHECKED: return p.ParseCheckedStatement(attrs);
            case CS_STMT_DO: return p.ParseDoStatement(attrs);
            case CS_STMT_FOR: return p.ParseForOrForEachStatement(attrs);
            case CS_STMT_FOREACH: return p.ParseForEachStatement(attrs, nullptr);
            case CS_STMT_GOTO: return p.ParseGotoStatement(attrs);
            case CS_STMT_IF: return p.ParseIfStatement(attrs);
            case CS_STMT_ELSE: return p.ParseMisplacedElse(attrs);
            case CS_STMT_LOCK: return p.ParseLockStatement(attrs);
            case CS_STMT_RETURN: return p.ParseReturnStatement(attrs);
            case CS_STMT_SWITCH: return p.ParseSwitchStatement(attrs);
            case CS_STMT_THROW: return p.ParseThrowStatement(attrs);
            case CS_STMT_UNSAFE: return p.TryParseStatementStartingWithUnsafe(attrs);
            case CS_STMT_USING: return p.ParseStatementStartingWithUsing(attrs);
            case CS_STMT_WHILE: return p.ParseWhileStatement(attrs);
            case CS_STMT_BLOCK: return p.ParseBlock(attrs);
            case CS_STMT_IDENTIFIER: return p.TryParseStatementStartingWithIdentifier(attrs, c.global);
            case CS_STMT_REST: return p.ParseStatementCoreRest(attrs, c.global, c.checkpoint);
            }
            return nullptr;
        });
}

GreenNode *LanguageParser::TryReuseStatement(SyntaxList /*attributes*/, bool /*isGlobal*/) {
    // Incremental reuse only (IsIncrementalAndFactoryContextMatches is always false).
    return nullptr;
}

template <class RP>
GreenNode *LanguageParser::ParseStatementCoreRest(SyntaxList attributes, bool isGlobal,
                                                  RP &resetPointBeforeStatement) {
    struct Context {
        LanguageParser* parser;
        SyntaxList attributes;
        RP& checkpoint;
    } context{this, attributes, resetPointBeforeStatement};
    static const CsStatementRestOps ops{
        [](void* data, bool scriptLevel) {
            return static_cast<Context*>(data)->parser->IsPossibleLocalDeclarationStatement(scriptLevel);
        },
        [](void* data) {
            const auto& c = *static_cast<Context*>(data);
            return c.parser->ParseLocalDeclarationStatement(c.attributes);
        },
        [](void* data, bool forceAsync) {
            const auto& c = *static_cast<Context*>(data);
            if (!forceAsync) return c.parser->ParseExpressionStatement(c.attributes);
            ParserSyntaxContextResetter restore(c.parser, true);
            return c.parser->ParseExpressionStatement(c.attributes);
        },
        [](void* data) { return static_cast<Context*>(data)->parser->IsInAsync(); },
        [](void* data) {
            const auto& c = *static_cast<Context*>(data);
            c.parser->Reset(c.checkpoint);
        },
    };
    return cs_statement_rest(this, &UsingParserOps(), &ops, &context, isGlobal && IsScript());
}

GreenNode *LanguageParser::TryParseStatementStartingWithIdentifier(SyntaxList attributes, bool isGlobal) {
    struct Context {
        LanguageParser* parser;
        SyntaxList attributes;
        bool global;
    } context{this, attributes, isGlobal};
    static const CsContextStatementOps ops{
        [](void* data) { return static_cast<Context*>(data)->parser->IsTrueIdentifier(); },
        [](void* data) { return static_cast<Context*>(data)->parser->IsPossibleAwaitExpressionStatement(); },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            return c.parser->IsQueryExpression(true, c.global && c.parser->IsScript());
        },
        [](void* data, CsContextStatement production, GreenNode* awaitToken) -> GreenNode* {
            auto& c = *static_cast<Context*>(data);
            auto& p = *c.parser;
            switch (production) {
            case CS_CONTEXT_FOREACH: return p.ParseForEachStatement(c.attributes, awaitToken);
            case CS_CONTEXT_USING: return p.ParseUsingStatement(c.attributes, awaitToken);
            case CS_CONTEXT_LABEL: return p.ParseLabeledStatement(c.attributes);
            case CS_CONTEXT_YIELD: return p.ParseYieldStatement(c.attributes);
            case CS_CONTEXT_EXPRESSION: return p.ParseExpressionStatement(c.attributes);
            case CS_CONTEXT_QUERY: return p.ParseExpressionStatement(c.attributes, p.ParseQueryExpression(static_cast<Precedence>(0)));
            }
            return nullptr;
        },
    };
    return cs_statement_contextual(this, &UsingParserOps(), &ops, &context);
}

GreenNode *LanguageParser::ParseStatementStartingWithUsing(SyntaxList attributes) {
    return cs_statement_using_block(this, &UsingParserOps()) ? ParseUsingStatement(attributes)
                                                            : ParseLocalDeclarationStatement(attributes);
}

GreenNode *LanguageParser::TryParseStatementStartingWithUnsafe(SyntaxList attributes) {
    return IsPossibleUnsafeStatement() ? ParseUnsafeStatement(attributes) : nullptr;
}

bool LanguageParser::IsPossibleAwaitUsing() {
    return cs_statement_await_using(this, &UsingParserOps());
}

bool LanguageParser::IsPossibleLabeledStatement() {
    return cs_statement_label(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); }, this);
}

bool LanguageParser::IsPossibleUnsafeStatement() {
    return cs_statement_unsafe(this, &UsingParserOps());
}

bool LanguageParser::IsPossibleYieldStatement() {
    return cs_statement_yield(this, &UsingParserOps());
}

const CsDeclarationLookaheadOps& LanguageParser::DeclarationLookaheadOps() {
    static const CsDeclarationLookaheadOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsDefiniteScopedModifier(false, false); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ShouldContextualKeywordBeTreatedAsModifier(true); },
        [](void* data, bool scriptLevel) {
            return static_cast<LanguageParser*>(data)->IsPossibleFirstTypedIdentifierInLocalDeclarationStatement(
                scriptLevel);
        },
    };
    return ops;
}

bool LanguageParser::IsPossibleLocalDeclarationStatement(bool isGlobalScriptLevel) {
    return cs_statement_local_start(this, &UsingParserOps(), &DeclarationLookaheadOps(), isGlobalScriptLevel);
}

bool LanguageParser::IsPossibleFirstTypedIdentifierInLocalDeclarationStatement(bool isGlobalScriptLevel) {
    static const CsTypedLookaheadOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto result = p.IsPossibleTypedIdentifierStart(p.CurrentToken(), p.PeekToken(1), false);
            return result ? (*result ? CS_TYPED_YES : CS_TYPED_NO) : CS_TYPED_UNKNOWN;
        },
        [](void* data) { return static_cast<CsTypeScan>(static_cast<LanguageParser*>(data)->ScanType()); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsDefiniteStatement() || p.IsTypeDeclarationStart();
        },
        [](void* data, bool scriptLevel) {
            return static_cast<LanguageParser*>(data)->IsPossibleDeclarationStatementFollowingNullableType(scriptLevel);
        },
    };
    DisposableResetPoint reset(this, true);
    return cs_statement_typed_local(this, &UsingParserOps(), &ops, isGlobalScriptLevel);
}

bool LanguageParser::IsPossibleTopLevelUsingLocalDeclarationStatement() {
    DisposableResetPoint reset(this, true);
    return cs_statement_using_local_start(this, &UsingParserOps(), &DeclarationLookaheadOps());
}

bool LanguageParser::IsPossibleDeclarationStatementFollowingNullableType(bool isGlobalScriptLevel) {
    static const CsNullableDeclarationOps ops{
        [](void* data, bool scriptLevel) {
            return static_cast<LanguageParser*>(data)->IsFieldDeclaration(false, scriptLevel);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfFieldDeclaration;
            Finally restore([&] { p._termState = saved; });
            p.EatToken();
            p.ParseVariableInitializer();
        },
        [](void* data, GreenNode** identifier) {
            GreenNode* qualifier = nullptr;
            GreenNode* typeParameters = nullptr;
            static_cast<LanguageParser*>(data)->ParseMemberName(qualifier, *identifier, typeParameters, false);
            return qualifier || *identifier || typeParameters;
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfMethodSignature;
            Finally restore([&] { p._termState = saved; });
            return p.ParseParenthesizedParameterList(false);
        },
        static_cast<unsigned>(Field::Parameters),
        static_cast<unsigned>(Field::CloseParenToken),
        static_cast<unsigned>(Field::Modifiers),
        static_cast<unsigned>(Field::Type),
        static_cast<unsigned>(Field::Identifier),
        static_cast<unsigned>(Field::AttributeLists),
    };
    return cs_statement_nullable_declaration(this, &UsingParserOps(), &ops, isGlobalScriptLevel);
}

/**
 * Determines if the current 'delegate' keyword starts an anonymous delegate expression rather than a delegate
 * type declaration: true for `delegate { }` / `delegate (params) { }`, false for `delegate Type Name(params);`.
 */
bool LanguageParser::IsAnonymousDelegateExpression() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::DelegateKeyword);

    DisposableResetPoint checkpoint(this, true);
    return cs_statement_anonymous_delegate(this, &UsingParserOps(), [](void* data) {
        GreenNode* last = nullptr;
        return static_cast<LanguageParser*>(data)->ScanTupleType(last) == ScanTypeFlags::TupleType;
    });
}

bool LanguageParser::IsPossibleNewExpression() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::NewKeyword);

    static const CsNewLookaheadOps ops{
        [](void* data, GreenNode* token) {
            const auto modifier = static_cast<LanguageParser*>(data)->GetModifierExcludingScoped(token);
            if (modifier == DeclarationModifiers::Partial) return CS_NEW_PARTIAL;
            return modifier == DeclarationModifiers::None ? CS_NEW_NO_MODIFIER : CS_NEW_OTHER_MODIFIER;
        },
        [](CsSyntaxKind kind) { return IsTypeModifierOrTypeKeyword(static_cast<SyntaxKind>(kind)); },
        [](void* data, GreenNode* current, GreenNode* next) {
            const auto typed = static_cast<LanguageParser*>(data)->IsPossibleTypedIdentifierStart(current, next, true);
            return typed ? (*typed ? CS_TYPED_YES : CS_TYPED_NO) : CS_TYPED_UNKNOWN;
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, true);
            p.EatToken();
            const auto type = p.ScanType();
            return p.IsPossibleMemberName() && type != ScanTypeFlags::NotType;
        },
    };
    return cs_statement_new_expression(this, &UsingParserOps(), &ops);
}

/**
 * @return true if the current token can be the first token of a typed identifier (a type name followed by an
 *         identifier), false if it definitely can't be, nullopt if we need to scan further to find out.
 */
std::optional<bool> LanguageParser::IsPossibleTypedIdentifierStart(GreenNode *current, GreenNode *next,
                                                                   bool allowThisKeyword) {
    const bool currentIdentifier = IsTrueIdentifier(current);
    const bool nextIdentifier = currentIdentifier && next->kind == SyntaxKind::IdentifierToken && IsTrueIdentifier(next);
    const auto result = cs_statement_typed_identifier(next, currentIdentifier, SyntaxFacts::IsIdentifierVar(current),
                                                       nextIdentifier, allowThisKeyword);
    if (result == CS_TYPED_UNKNOWN) return std::nullopt;
    return result == CS_TYPED_YES;
}

GreenNode *LanguageParser::ParsePossiblyAttributedBlock() {
    return ParseBlock(ParseAttributeDeclarations(/*inExpressionContext:*/ false));
}

/// Used to parse the block-body for a method or accessor.  For blocks that appear *inside*
/// method bodies, call ParseBlock.
/// isAccessorBody: if true, then we produce a special diagnostic if the open brace is missing.
GreenNode *LanguageParser::ParseMethodOrAccessorBodyBlock(SyntaxList attributes, bool isAccessorBody) {
    return ParseBlockCore(attributes, true, isAccessorBody);
}

GreenNode *LanguageParser::ParseBlock(SyntaxList attributes) {
    return ParseBlockCore(attributes, false, false);
}

GreenNode *LanguageParser::ParseBlockCore(SyntaxList attributes, bool methodBody, bool accessorBody) {
    static const CsBlockParserOps ops{
        [](void* data) {
            return static_cast<LanguageParser*>(data)->AddError(SyntaxFactory::MissingToken(SyntaxKind::OpenBraceToken),
                                                                 ErrorCode::ERR_SemiOrLBraceOrArrowExpected);
        },
        [](void* data, GreenNode** open, CsSyntaxBuilder* list) {
            static_cast<LanguageParser*>(data)->ParseStatements(*open, SyntaxListBuilder(list), false);
        },
    };
    auto statements = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(statements); });
    auto* block = cs_statement_block(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), statements.Storage(),
                                     attributes.Node(), methodBody, accessorBody);
    if (!block) throw std::bad_alloc();
    return block;
}

void LanguageParser::ParseStatements(GreenNode *&previousNode, SyntaxListBuilder statements,
                                     bool stopOnSwitchSections) {
    const auto saved = _termState;
    Finally restore([&] { _termState = saved; });
    _termState |= TerminatorState::IsPossibleStatementStartOrStop;
    if (stopOnSwitchSections) _termState |= TerminatorState::IsSwitchSectionStart;
    static const CsStatementListOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleSwitchSection(); },
        [](void* data, int* previous) { return static_cast<LanguageParser*>(data)->IsMakingProgress(*previous); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleStatement(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedStatement(); },
        [](void* data, CsSyntaxBuilder* list, GreenNode** trivia) {
            return static_cast<LanguageParser*>(data)->SkipBadStatementListTokens(
                SyntaxListBuilder(list), SyntaxKind::CloseBraceToken, *trivia) == PostSkipAction::Abort;
        },
    };
    if (!cs_statement_list(this, &UsingParserOps(), &ops, &previousNode, statements.Storage(), stopOnSwitchSections))
        throw std::bad_alloc();
}

bool LanguageParser::IsPossibleStatementStartOrStop() {
    return CurrentToken()->kind == SyntaxKind::SemicolonToken || IsPossibleStatement();
}

LanguageParser::PostSkipAction LanguageParser::SkipBadStatementListTokens(SyntaxListBuilder statements, SyntaxKind expected,
                                                          GreenNode *&trailingTrivia) {
    return SkipBadListTokensWithExpectedKindHelper(
        statements,
        // We know we have a bad statement, so it can't be a local
        // function, meaning we shouldn't consider accessibility
        // modifiers to be the start of a statement
        [](LanguageParser *p) { return !p->IsPossibleStatement(); },
        [](LanguageParser *p, SyntaxKind) { return p->CurrentToken()->kind == SyntaxKind::CloseBraceToken; },
        expected,
        /*closeKind:*/ SyntaxKind::None, trailingTrivia);
}

bool LanguageParser::IsDefiniteStatement() {
    return cs_statement_definite(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

bool LanguageParser::IsPossibleStatement() {
    return cs_statement_possible(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleExpression(); });
}

GreenNode *LanguageParser::ParseFixedStatement(SyntaxList attributes) {
    return cs_statement_fixed(this, &UsingParserOps(), attributes.Node(),
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfFixedStatement;
            Finally restore([&] { p._termState = saved; });
            return p.ParseParenthesizedVariableDeclaration(VariableFlags::None, nullptr);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseEmbeddedStatement(); });
}

bool LanguageParser::IsEndOfFixedStatement() {
    return cs_statement_fixed_end(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

GreenNode *LanguageParser::ParseEmbeddedStatement() {
    return cs_statement_embedded(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedStatement();
    });
}

GreenNode *LanguageParser::ParseJumpStatement(SyntaxList attributes, SyntaxKind keyword) {
    static const CsJumpStatementOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossibleRefExpression(); },
        [](void* data, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->AddError(token, ErrorCode::ERR_EmptyYield);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedStatement(); },
    };
    return cs_statement_jump(this, &UsingParserOps(), &ops, attributes.Node(), static_cast<CsSyntaxKind>(keyword));
}

GreenNode *LanguageParser::ParseBreakStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::BreakKeyword);
}

GreenNode *LanguageParser::ParseContinueStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::ContinueKeyword);
}

GreenNode *LanguageParser::ParseTryStatement(SyntaxList attributes) {
    static const CsTryParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedBlock(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionForParenthesizedConstruct(); },
        ContainsErrorDiagnostic,
        [](void* data, GreenNode* block) {
            return static_cast<LanguageParser*>(data)->AddErrorToLastToken(block, ErrorCode::ERR_ExpectedEndTry);
        },
        [](void* data, CsTryTerminator state) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            switch (state) {
            case CS_TRY_BLOCK: p._termState |= TerminatorState::IsEndOfTryBlock; break;
            case CS_CATCH_DECLARATION: p._termState |= TerminatorState::IsEndOfCatchClause; break;
            case CS_CATCH_FILTER: p._termState |= TerminatorState::IsEndOfFilterClause; break;
            case CS_CATCH_BLOCK: p._termState |= TerminatorState::IsEndOfCatchBlock; break;
            }
            return static_cast<uint32_t>(saved);
        },
        [](void* data, uint32_t state) { static_cast<LanguageParser*>(data)->_termState = static_cast<TerminatorState>(state); },
    };
    auto catches = _pool.Allocate();
    const auto saved = _termState;
    Finally cleanup([&] {
        _termState = saved;
        _pool.Free(catches);
    });
    auto* node = cs_statement_try(this, &UsingParserOps(), &ops, CurrentArena()->Storage(), catches.Storage(),
                                   attributes.Node());
    if (!node) throw std::bad_alloc();
    return node;
}

bool LanguageParser::IsEndOfTryBlock() {
    return cs_statement_try_end(static_cast<CsSyntaxKind>(CurrentToken()->kind), false);
}

bool LanguageParser::IsEndOfCatchClause() {
    return cs_statement_try_end(static_cast<CsSyntaxKind>(CurrentToken()->kind), true);
}

bool LanguageParser::IsEndOfFilterClause() {
    return cs_statement_try_end(static_cast<CsSyntaxKind>(CurrentToken()->kind), true);
}

bool LanguageParser::IsEndOfCatchBlock() {
    return cs_statement_try_end(static_cast<CsSyntaxKind>(CurrentToken()->kind), false);
}

GreenNode *LanguageParser::ParseCheckedStatement(SyntaxList attributes) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::CheckedKeyword ||
              CurrentToken()->kind == SyntaxKind::UncheckedKeyword);

    return cs_statement_checked(this, &UsingParserOps(), attributes.Node(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedBlock(); },
        [](void* data, GreenNode* attrs) {
            return static_cast<LanguageParser*>(data)->ParseExpressionStatement(SyntaxList(attrs));
        });
}

const CsLoopParserOps& LanguageParser::LoopParserOps() {
    static const CsLoopParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseEmbeddedStatement(); },
        [](void* data, bool doWhile) {
            auto& p = *static_cast<LanguageParser*>(data);
            const auto saved = p._termState;
            if (doWhile) p._termState |= TerminatorState::IsEndOfDoWhileExpression;
            Finally restore([&] { p._termState = saved; });
            return p.ParseExpressionForParenthesizedConstruct();
        },
        [](void* data, GreenNode* incorrect) {
            auto& p = *static_cast<LanguageParser*>(data);
            incorrect = p.AddError(incorrect, ErrorCode::ERR_SyntaxError, {SyntaxFacts::GetText(SyntaxKind::ForEachKeyword)});
            return p.ConvertToMissingWithTrailingTrivia(incorrect, SyntaxKind::ForEachKeyword);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionOrDeclaration(ParseTypeMode::Normal, true); },
        [](void* data, GreenNode* variable) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* token = p.EatToken(SyntaxKind::InKeyword, ErrorCode::ERR_InExpected);
            return p.IsValidForeachVariable(variable) ? token : p.AddError(token, ErrorCode::ERR_BadForeachDecl);
        },
        static_cast<unsigned>(Field::Type),
        static_cast<unsigned>(Field::Designation),
        static_cast<unsigned>(Field::Identifier),
        static_cast<unsigned>(Field::UnderscoreToken),
    };
    return ops;
}

GreenNode *LanguageParser::ParseDoStatement(SyntaxList attributes) {
    return cs_statement_while(this, &UsingParserOps(), &LoopParserOps(), attributes.Node(), true);
}

bool LanguageParser::IsEndOfDoWhileExpression() {
    return CurrentToken()->kind == SyntaxKind::CloseParenToken || CurrentToken()->kind == SyntaxKind::SemicolonToken;
}

GreenNode *LanguageParser::ParseForOrForEachStatement(SyntaxList attributes) {
    DisposableResetPoint reset(this, false);
    const bool foreach = cs_statement_for_looks_like_foreach(this, &UsingParserOps(), [](void* data) {
        return static_cast<LanguageParser*>(data)->ScanType() != ScanTypeFlags::NotType;
    });
    reset.Reset();
    return foreach ? ParseForEachStatement(attributes, nullptr) : ParseForStatement(attributes);
}

GreenNode *LanguageParser::ParseForStatement(SyntaxList attributes) {
    static const CsForParserOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ScanType() != ScanTypeFlags::NotType; },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsQueryExpression(true, false); },
        [](void* data) { static_cast<DisposableResetPoint*>(data)->Reset(); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto* scoped = p.ParsePossibleScopedKeyword(false, false);
            return p.ParseParenthesizedVariableDeclaration(VariableFlags::ForStatement, scoped);
        },
        [](void* data, GreenNode** start, bool allowSemicolon) {
            auto& p = *static_cast<LanguageParser*>(data);
            const SkipBadTokensFn skip = [](LanguageParser* self, GreenNode*& opener, SyntaxListBuilder list,
                                            SyntaxKind expected, SyntaxKind close) {
                const auto kind = self->CurrentToken()->kind;
                if (kind == SyntaxKind::CloseParenToken || kind == SyntaxKind::SemicolonToken)
                    return PostSkipAction::Abort;
                return self->SkipBadSeparatedListTokensWithExpectedKind(
                    opener, list,
                    [](LanguageParser* q) {
                        return q->CurrentToken()->kind != SyntaxKind::CommaToken && !q->IsPossibleExpression();
                    },
                    [](LanguageParser* q, SyntaxKind closer) {
                        return q->CurrentToken()->kind == closer || q->CurrentToken()->kind == SyntaxKind::SemicolonToken;
                    },
                    expected, close);
            };
            return p.ParseCommaSeparatedSyntaxList(
                        *start, SyntaxKind::CloseParenToken, [](LanguageParser* q) { return q->IsPossibleExpression(); },
                        [](LanguageParser* q) { return q->ParseExpressionCore(); }, skip, false, false, allowSemicolon)
                .GetWithSeparators().Node();
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenAsKind(SyntaxKind::SemicolonToken); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatTokenEvenWithIncorrectKind(SyntaxKind::CloseParenToken); },
        [](void* data, GreenNode* node, GreenNode* skipped) {
            return static_cast<LanguageParser*>(data)->AddLeadingSkippedSyntax(node, skipped);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseEmbeddedStatement(); },
    };
    auto skipped = _pool.Allocate();
    const auto saved = _termState;
    _termState |= TerminatorState::IsEndOfForStatementArgument;
    Finally cleanup([&] {
        _termState = saved;
        _pool.Free(skipped);
    });
    auto* statement = cs_statement_for(this, &UsingParserOps(), &ops, [](void* data) {
        auto& p = *static_cast<LanguageParser*>(data);
        DisposableResetPoint checkpoint(&p, false);
        return cs_statement_for_declaration(&p, &UsingParserOps(), &ops, &checkpoint);
    }, CurrentArena()->Storage(), skipped.Storage(), attributes.Node());
    if (!statement) throw std::bad_alloc();
    return statement;
}

bool LanguageParser::IsEndOfForStatementArgument() {
    SyntaxKind k = CurrentToken()->kind;
    return k == SyntaxKind::SemicolonToken || k == SyntaxKind::CloseParenToken || k == SyntaxKind::OpenBraceToken;
}

GreenNode *LanguageParser::ParseForEachStatement(SyntaxList attributes, GreenNode *awaitTokenOpt) {
    auto* statement = cs_statement_foreach(this, &UsingParserOps(), &LoopParserOps(), CurrentArena()->Storage(),
                                           attributes.Node(), awaitTokenOpt);
    if (!statement) throw std::bad_alloc();
    return statement;
}

//
// Parse an expression where a declaration expression would be permitted. This is suitable for use after
// the `out` keyword in an argument list, or in the elements of a tuple literal (because they may
// be on the left-hand-side of a positional subpattern). The first element of a tuple is handled slightly
// differently, as we check for the comma before concluding that the identifier should cause a
// disambiguation. (See the C# for the full comment, and ScanTypeArgumentList where these disambiguation rules
// are encoded.)
//
GreenNode *LanguageParser::ParseExpressionOrDeclaration(ParseTypeMode mode, bool permitTupleDesignation) {
    bool isScoped = false;
    return IsPossibleDeclarationExpression(mode, permitTupleDesignation, isScoped)
               ? ParseDeclarationExpression(mode, isScoped)
               : ParseSubExpression(Precedence::Expression);
}

bool LanguageParser::IsPossibleDeclarationExpression(ParseTypeMode mode, bool permitTupleDesignation,
                                                     bool &isScoped) {
    CS_ASSERT(mode == ParseTypeMode::Normal || mode == ParseTypeMode::FirstElementOfPossibleTupleLiteral ||
              mode == ParseTypeMode::AfterTupleComma);
    static const CsDeclarationExpressionOps ops{
        [](void* data, CsTypeParseMode mode, GreenNode** last) {
            return static_cast<CsTypeScan>(
                static_cast<LanguageParser*>(data)->ScanType(static_cast<ParseTypeMode>(mode), *last));
        },
        [](void* data, bool tuple) { return static_cast<LanguageParser*>(data)->ScanDesignation(tuple); },
        [](void* checkpoint) { static_cast<DisposableResetPoint*>(checkpoint)->Reset(); },
    };
    DisposableResetPoint checkpoint(this, true);
    return cs_statement_declaration_expression(this, &UsingParserOps(), &ops, &checkpoint,
                                               static_cast<CsTypeParseMode>(mode), permitTupleDesignation,
                                               IsInAsync(), &isScoped);
}

bool LanguageParser::IsValidForeachVariable(GreenNode *variable) {
    return cs_statement_foreach_variable(variable, static_cast<unsigned>(Field::Identifier));
}

GreenNode *LanguageParser::ParseGotoStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::GotoKeyword);
}

GreenNode *LanguageParser::ParseExpressionForParenthesizedConstruct() {
    return ParseErrantExpressionWhenNoCloseParenToken(ParseExpressionCore());
}

GreenNode *LanguageParser::ParseErrantExpressionWhenNoCloseParenToken(GreenNode *expression) {
    if (CurrentToken()->kind == SyntaxKind::CloseParenToken) return expression;

    DisposableResetPoint checkpoint(this, false);
    return cs_statement_recover_parenthesized(this, &UsingParserOps(), expression, &checkpoint,
        [](GreenNode* next) { return !next->GetLastToken()->IsMissing(); },
        [](void* data, GreenNode* next) {
            return static_cast<LanguageParser*>(data)->AddErrorToFirstToken(
                next, ErrorCode::ERR_UnexpectedToken, {next->GetFirstToken()->Text_()});
        },
        [](void* data) { static_cast<DisposableResetPoint*>(data)->Reset(); });
}

const CsConditionStatementOps& LanguageParser::ConditionStatementOps() {
    static const CsConditionStatementOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionForParenthesizedConstruct(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseEmbeddedStatement(); },
        [](void* data) {
            return static_cast<LanguageParser*>(data)->EatToken(SyntaxKind::IfKeyword, ErrorCode::ERR_ElseCannotStartStatement);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionStatement(nullptr); },
    };
    return ops;
}

GreenNode *LanguageParser::ParseIfStatement(SyntaxList attributes) {
    CsSyntaxBuilder stack{};
    Finally cleanup([&] { std::free(stack.data); });
    auto* statement = cs_statement_if(this, &UsingParserOps(), &ConditionStatementOps(), attributes.Node(), &stack);
    if (!statement) throw std::bad_alloc();
    return statement;
}

GreenNode *LanguageParser::ParseMisplacedElse(SyntaxList attributes) {
    return cs_statement_misplaced_else(this, &UsingParserOps(), &ConditionStatementOps(), attributes.Node());
}

GreenNode *LanguageParser::ParseLockStatement(SyntaxList attributes) {
    return cs_statement_lock(this, &UsingParserOps(), &ConditionStatementOps(), attributes.Node());
}

GreenNode *LanguageParser::ParseReturnStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::ReturnKeyword);
}

GreenNode *LanguageParser::ParseYieldStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::YieldKeyword);
}

const CsSwitchParserOps& LanguageParser::SwitchParserOps() {
    static const CsSwitchParserOps ops{
        [](void* data, bool constantExpected) {
            auto& p = *static_cast<LanguageParser*>(data);
            return constantExpected ? p.ParseIdentifierName(ErrorCode::ERR_ConstantExpected)
                                    : p.CreateMissingIdentifierName();
        },
        [](void* data, GreenNode* expression) {
            return static_cast<LanguageParser*>(data)->AddError(
                expression, ErrorCode::ERR_SwitchGoverningExpressionRequiresParens);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseSwitchSection(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseExpressionOrPatternForSwitchStatement(); },
        [](void* data, GreenNode* pattern) {
            return static_cast<LanguageParser*>(data)->AddError(pattern, ErrorCode::ERR_DiscardPatternInSwitchStatement);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseWhenClause(Precedence::Expression); },
        [](void* data, GreenNode** previous, CsSyntaxBuilder* list) {
            static_cast<LanguageParser*>(data)->ParseStatements(*previous, SyntaxListBuilder(list), true);
        },
        static_cast<unsigned>(Field::OpenParenToken),
        static_cast<unsigned>(Field::Expression),
        static_cast<unsigned>(Field::CloseParenToken),
    };
    return ops;
}

GreenNode *LanguageParser::ParseSwitchStatement(SyntaxList attributes) {
    auto sections = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(sections); });
    auto* result = cs_statement_switch(this, &UsingParserOps(), &SwitchParserOps(), CurrentArena()->Storage(),
                                       sections.Storage(), attributes.Node());
    if (!result) throw std::bad_alloc();
    return result;
}

bool LanguageParser::IsPossibleSwitchSection() {
    return cs_statement_switch_section_start(this, &UsingParserOps());
}

GreenNode *LanguageParser::ParseSwitchSection() {
    auto labels = _pool.Allocate();
    Finally freeLabels([&] { _pool.Free(labels); });
    auto statements = _pool.Allocate();
    Finally freeStatements([&] { _pool.Free(statements); });
    auto* result = cs_statement_switch_section(this, &UsingParserOps(), &SwitchParserOps(),
                                               CurrentArena()->Storage(), labels.Storage(), statements.Storage());
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParseThrowStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::ThrowKeyword);
}

GreenNode *LanguageParser::ParseUnsafeStatement(SyntaxList attributes) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::UnsafeKeyword);
    return cs_statement_keyword_block(this, &UsingParserOps(), attributes.Node(), [](void* data) {
        return static_cast<LanguageParser*>(data)->ParsePossiblyAttributedBlock();
    }, true);
}

GreenNode *LanguageParser::ParseUsingStatement(SyntaxList attributes, GreenNode *awaitTokenOpt) {
    static const CsUsingResourceOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsAwaitExpression(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsQueryExpression(true, false); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossibleScopedKeyword(false, false); },
        [](void* data) {
            switch (static_cast<LanguageParser*>(data)->ScanType()) {
            case ScanTypeFlags::NotType: return CS_USING_NOT_TYPE;
            case ScanTypeFlags::MustBeType: return CS_USING_MUST_BE_TYPE;
            case ScanTypeFlags::NonGenericTypeOrExpression: return CS_USING_NON_GENERIC;
            case ScanTypeFlags::NullableType: return CS_USING_NULLABLE;
            default: return CS_USING_OTHER_TYPE;
            }
        },
        [](void* checkpoint) { static_cast<DisposableResetPoint*>(checkpoint)->Reset(); },
        [](void* data, GreenNode* scoped) {
            return static_cast<LanguageParser*>(data)->ParseParenthesizedVariableDeclaration(VariableFlags::None, scoped);
        },
        static_cast<unsigned>(Field::Type),
        static_cast<unsigned>(Field::ElementType),
        static_cast<unsigned>(Field::Variables),
    };
    return cs_statement_using(this, &UsingParserOps(), attributes.Node(), awaitTokenOpt,
        [](void* data, GreenNode** declaration, GreenNode** expression) {
            DisposableResetPoint checkpoint(static_cast<LanguageParser*>(data), false);
            cs_statement_using_resource(data, &UsingParserOps(), &ops, &checkpoint, declaration, expression);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseEmbeddedStatement(); });
}

GreenNode *LanguageParser::ParseWhileStatement(SyntaxList attributes) {
    return cs_statement_while(this, &UsingParserOps(), &LoopParserOps(), attributes.Node(), false);
}

GreenNode *LanguageParser::ParseLabeledStatement(SyntaxList attributes) {
    return ParseJumpStatement(attributes, SyntaxKind::IdentifierToken);
}

/// Parses any kind of local declaration statement: local variable or local function.
GreenNode *LanguageParser::ParseLocalDeclarationStatement(SyntaxList attributes) {
    static const CsLocalDeclarationOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleAwaitUsing(); },
        [](void* data, CsSyntaxBuilder* list, bool usingDeclaration) {
            static_cast<LanguageParser*>(data)->ParseLocalDeclarationStatementModifiers(
                SyntaxListBuilder(list), usingDeclaration);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePossibleScopedKeyword(false, false); },
        [](void* data, CsSyntaxBuilder* variables, bool allowFunction, GreenNode* attrs, GreenNode* modifiers,
           GreenNode** type, GreenNode** function) {
            static_cast<LanguageParser*>(data)->ParseLocalDeclaration(
                SyntaxListBuilder(variables), allowFunction, false, SyntaxList(attrs), SyntaxList(modifiers),
                nullptr, VariableFlags::None, *type, *function);
        },
        [](CsSyntaxKind kind) { return IsAccessibilityModifier(static_cast<SyntaxKind>(kind)); },
        [](void* data, GreenNode* modifier) {
            if (!IsAdditionalLocalFunctionModifier(modifier->contextual_kind)) return modifier;
            return static_cast<LanguageParser*>(data)->AddError(
                modifier, ErrorCode::ERR_BadMemberFlag, {modifier->Text_()});
        },
    };
    auto modifiers = _pool.Allocate();
    Finally freeModifiers([&] { _pool.Free(modifiers); });
    auto variables = _pool.AllocateSeparated();
    Finally freeVariables([&] { _pool.Free(variables); });
    GreenNode* result = nullptr;
    if (!cs_statement_local_declaration(this, &UsingParserOps(), &ops, CurrentArena()->Storage(),
                                        modifiers.Storage(), variables.Storage(), attributes.Node(), &result))
        throw std::bad_alloc();
    return result;
}

bool LanguageParser::IsDefiniteScopedModifier(bool isFunctionPointerParameter, bool isLambdaParameter) {
    if (CurrentToken()->contextual_kind != SyntaxKind::ScopedKeyword) return false;

    if (isLambdaParameter) return true;

    DisposableResetPoint checkpoint(this, true);
    return cs_statement_scoped_modifier(this, &UsingParserOps(), isFunctionPointerParameter,
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.IsParameterModifierExcludingScoped(p.CurrentToken());
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ScanType() != ScanTypeFlags::NotType; });
}

GreenNode *LanguageParser::ParsePossibleScopedKeyword(bool isFunctionPointerParameter, bool isLambdaParameter) {
    return IsDefiniteScopedModifier(isFunctionPointerParameter, isLambdaParameter)
               ? EatContextualToken(SyntaxKind::ScopedKeyword)
               : nullptr;
}

GreenNode *LanguageParser::ParseDesignation(bool forPattern) {
    if (CurrentToken()->kind != SyntaxKind::OpenParenToken) return ParseSimpleDesignation();

    auto list = _pool.AllocateSeparated();
    Finally cleanup([&] { _pool.Free(list); });
    auto* result = cs_statement_tuple_designation(this, &UsingParserOps(), CurrentArena()->Storage(), list.Storage(),
        forPattern, [](void* data, bool forPattern) {
            return static_cast<LanguageParser*>(data)->ParseDesignation(forPattern);
        });
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParseSimpleDesignation() {
    return cs_statement_designation(this, &UsingParserOps());
}

GreenNode *LanguageParser::ParseWhenClause(Precedence precedence) {
    return cs_statement_when(this, &UsingParserOps(), static_cast<int>(precedence), [](void* data, int precedence) {
        return static_cast<LanguageParser*>(data)->ParseSubExpression(static_cast<Precedence>(precedence));
    });
}

/// Parse a local variable declaration for constructs where the variable declaration is enclosed in parentheses.
/// Specifically, only for the `fixed (...)` `for(...)` or `using (...)` statements.
GreenNode *LanguageParser::ParseParenthesizedVariableDeclaration(VariableFlags initialFlags,
                                                                 GreenNode *scopedKeyword) {
    auto variables = _pool.AllocateSeparated();
    Finally cleanup([&] { _pool.Free(variables); });
    GreenNode *type = nullptr;
    GreenNode *localFunction = nullptr;
    ParseLocalDeclaration(variables,
                          /*allowLocalFunctions:*/ false,
                          // Always stop on a close paren as the parent `fixed(...)/for(...)/using(...)` statement
                          // wants to consume it.
                          /*stopOnCloseParen:*/ true,
                          /*attributes:*/ nullptr,
                          /*mods:*/ nullptr, scopedKeyword, initialFlags, type, localFunction);
    CS_ASSERT(localFunction == nullptr);
    auto* result = cs_statement_variable_declaration(CurrentArena()->Storage(), type, variables.Storage());
    if (!result) throw std::bad_alloc();
    return result;
}

void LanguageParser::ParseLocalDeclaration(SyntaxListBuilder variables, bool allowLocalFunctions,
                                           bool stopOnCloseParen, SyntaxList attributes, SyntaxList mods,
                                           GreenNode *scopedKeyword, VariableFlags initialFlags, GreenNode *&type,
                                           GreenNode *&localFunction) {
    struct Context {
        LanguageParser* parser;
        SyntaxListBuilder variables;
        SyntaxList attributes;
        SyntaxList modifiers;
        VariableFlags initialFlags;
        bool allowLocalFunctions;
        bool stopOnCloseParen;
    } context{this, variables, attributes, mods, initialFlags, allowLocalFunctions, stopOnCloseParen};

    static const CsLocalDeclaratorsOps ops{
        [](void* data, bool allowFunction) {
            auto& p = *static_cast<LanguageParser*>(data);
            return allowFunction ? p.ParseReturnType() : p.ParseType();
        },
        [](void* data, GreenNode* type, bool constant, GreenNode** function) {
            const auto& c = *static_cast<Context*>(data);
            auto& p = *c.parser;
            auto flags = c.initialFlags | VariableFlags::LocalOrField;
            if (constant) flags = flags | VariableFlags::Const;
            const auto saved = p._termState;
            p._termState |= TerminatorState::IsEndOfDeclarationClause;
            Finally restore([&] { p._termState = saved; });
            p.ParseVariableDeclarators(type, flags, c.variables, true, c.allowLocalFunctions,
                                       c.stopOnCloseParen, c.attributes, c.modifiers, *function);
        },
        [](void* data, GreenNode* type) {
            return static_cast<LanguageParser*>(data)->AddError(type, ErrorCode::ERR_NoVoidHere);
        },
        static_cast<unsigned>(Field::Keyword),
    };
    type = cs_statement_local_declarators(this, &ops, &context, allowLocalFunctions, scopedKeyword, mods.Node(),
                                          &localFunction);
}

bool LanguageParser::IsEndOfDeclarationClause() {
    return cs_statement_declaration_clause_end(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

void LanguageParser::ParseLocalDeclarationStatementModifiers(SyntaxListBuilder list, bool isUsingDeclaration) {
    static const CsLocalModifierOps ops{
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, true);
            return cs_statement_probe_async_modifier(data, &UsingParserOps(), [](void* data) {
                auto& p = *static_cast<LanguageParser*>(data);
                DisposableResetPoint typeCheckpoint(&p, true);
                return p.ScanType() != ScanTypeFlags::NotType && p.CurrentToken()->kind == SyntaxKind::IdentifierToken;
            });
        },
        [](void* data, GreenNode* modifier, bool usingDeclaration) {
            auto& p = *static_cast<LanguageParser*>(data);
            return usingDeclaration ? p.AddError(modifier, ErrorCode::ERR_NoModifiersOnUsing)
                                    : p.AddError(modifier, ErrorCode::ERR_BadMemberFlag, {modifier->Text_()});
        },
    };
    if (!cs_statement_local_modifiers(this, &UsingParserOps(), &ops, list.Storage(), isUsingDeclaration))
        throw std::bad_alloc();
}

bool LanguageParser::IsDeclarationModifier(SyntaxKind kind) {
    return cs_statement_declaration_modifier(static_cast<CsSyntaxKind>(kind));
}

bool LanguageParser::IsAdditionalLocalFunctionModifier(SyntaxKind kind) {
    return cs_statement_function_modifier(static_cast<CsSyntaxKind>(kind));
}

bool LanguageParser::IsAccessibilityModifier(SyntaxKind kind) {
    return cs_statement_access_modifier(static_cast<CsSyntaxKind>(kind));
}

GreenNode *LanguageParser::TryParseLocalFunctionStatementBody(SyntaxList attributes, SyntaxList modifiers,
                                                              GreenNode *type, GreenNode *identifier) {
    struct Context {
        LanguageParser* parser;
        DisposableResetPoint checkpoint;
        std::optional<ParserSyntaxContextResetter> syntaxContext;
    } context{this, DisposableResetPoint(this, false), std::nullopt};
    static const CsLocalFunctionOps ops{
        [](void* data, GreenNode* modifier) {
            return static_cast<LanguageParser*>(data)->AddError(
                modifier, ErrorCode::ERR_BadMemberFlag, {modifier->Text_()});
        },
        [](void* data, bool asynchronous) {
            auto& c = *static_cast<Context*>(data);
            c.syntaxContext.emplace(c.parser, asynchronous);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseTypeParameterList(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseParenthesizedParameterList(false); },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            auto constraints = p._pool.Allocate();
            Finally cleanup([&] { p._pool.Free(constraints); });
            p.ParseTypeParameterConstraintClauses(constraints);
            return constraints.ToList();
        },
        [](void* data, GreenNode** block, GreenNode** expression, GreenNode** semicolon) {
            static_cast<LanguageParser*>(data)->ParseBlockAndExpressionBodiesWithSemicolon(
                *block, *expression, *semicolon, false);
        },
        [](void* data) { static_cast<Context*>(data)->checkpoint.Reset(); },
        static_cast<unsigned>(Field::Identifier),
        static_cast<unsigned>(Field::Parameters),
    };
    auto badModifiers = _pool.Allocate();
    Finally cleanup([&] { _pool.Free(badModifiers); });
    GreenNode* result = nullptr;
    if (!cs_statement_local_function(this, &UsingParserOps(), &ops, &context, CurrentArena()->Storage(),
                                     badModifiers.Storage(), attributes.Node(), modifiers.Node(), type,
                                     identifier, &result))
        throw std::bad_alloc();
    return result;
}

}  // namespace csharp
