// SyntaxParser, the base of mep's C# parsers: a translation of Roslyn's
// src/Compilers/CSharp/Portable/Parser/SyntaxParser.cs (MIT, (c) .NET
// Foundation and Contributors), see csharp_parser_internal.h.
//
// Two token streams, as in Roslyn: a plain array of lexed tokens (the
// language and directive parsers, which never change the lexer mode), and,
// for a parser that may (the doc-comment parser), the "blended" stream --
// with no old tree to reuse, Roslyn's Blender just lexes, but each token
// remembers where the lexer stood after it, so a mode change re-lexes from
// there.
#include <algorithm>
#include <string>

#include "csharp_parser_internal.h"

namespace csharp {

// --- Stack guard -------------------------------------------------------------------------

void EnsureSufficientExecutionStack(int recursionDepth) {
    // Roslyn checks the real stack once recursion passes a small depth and throws
    // InsufficientExecutionStackException when little is left. The parser runs on a thread with a large
    // stack (csharp_parser.cpp); this bound keeps it well inside it.
    if (cs_parser_stack_limit(recursionDepth)) throw InsufficientExecutionStack();
}

// --- Construction ------------------------------------------------------------------------------

SyntaxParser::SyntaxParser(Lexer *lexer_, LexerMode mode, bool allowModeReset)
    : lexer(lexer_), _allowModeReset(allowModeReset), _mode(mode) {
    if (_allowModeReset) _firstBlender = BlenderState{lexer->TextWindow.Position(), DirectiveStack(), LexerMode::None};
    // Roslyn pre-lexes up to 4096 tokens here for the language parser; lexing is the same whenever it happens.
}

SyntaxParser::~SyntaxParser() = default;

void SyntaxParser::ReInitialize() {
    _cursor = {};
    _currentToken = nullptr;
    _prevTokenTrailingTrivia = nullptr;
    _lexedTokens.clear();
    _blendedTokens.clear();
    if (_allowModeReset) _firstBlender = BlenderState{lexer->TextWindow.Position(), DirectiveStack(), LexerMode::None};
}

// --- Reset points ----------------------------------------------------------------------------------

SyntaxParser::ResetPoint SyntaxParser::GetResetPoint() {
    const int count = cs_parser_save(&_cursor);
    return ResetPoint{count, _mode, CurrentTokenPosition(), _prevTokenTrailingTrivia};
}

void SyntaxParser::Reset(ResetPoint &point) {
    CS_ASSERT(point.Position >= _cursor.first);
    cs_parser_restore(&_cursor, point.Position,
                      [](void *context) { static_cast<SyntaxParser *>(context)->AddNewToken(); }, this);
    _mode = point.Mode;
    _currentToken = nullptr;
    _prevTokenTrailingTrivia = point.PrevTokenTrailingTrivia;
    // (Roslyn then drops blended slots holding nodes rather than tokens; without an old tree there are none.)
}

void SyntaxParser::Release(ResetPoint &point) {
    CS_ASSERT(_cursor.checkpoint_count == point.ResetCount);
    (void)point;
    cs_parser_release(&_cursor);
}

void SyntaxParser::SetMode(LexerMode value) {
    if (_mode != value) {
        CS_ASSERT(_allowModeReset);
        _mode = value;
        _currentToken = nullptr;
        cs_parser_invalidate_lookahead(&_cursor);
    }
}

// --- The token stream ------------------------------------------------------------------------------

GreenNode *SyntaxParser::CurrentToken() {
    if (_currentToken == nullptr) _currentToken = FetchCurrentToken();
    return _currentToken;
}

GreenNode *SyntaxParser::FetchCurrentToken() {
    return PeekToken(0);
}

SyntaxParser::BlendedToken SyntaxParser::ReadBlendedToken(const BlenderState &from, LexerMode mode) {
    // Blender.Reader.LexNewToken with no old tree.
    if (lexer->TextWindow.Position() != from.NewPosition) lexer->Reset(from.NewPosition, from.NewDirectives);
    if (mode >= LexerMode::XmlDocComment) mode = mode | from.NewLexerDrivenMode;
    GreenNode *token = lexer->LexRef(mode);
    BlendedToken result;
    result.Token = token;
    result.NewDirectives = lexer->Directives();
    result.NewLexerDrivenMode = mode & (LexerMode::MaskXmlDocCommentLocation | LexerMode::MaskXmlDocCommentStyle);
    result.NewPosition = from.NewPosition + token->full_width;
    return result;
}

void SyntaxParser::AddNewToken() {
    static const CsParserBufferOps ops{
        [](void *context, int index) {
            auto *parser = static_cast<SyntaxParser *>(context);
            GreenNode *token = parser->lexer->Lex(parser->_mode);
            auto &tokens = parser->_lexedTokens;
            const auto slot = static_cast<size_t>(index);
            if (slot >= tokens.size()) tokens.resize(slot + 1);
            tokens[slot] = token;
        },
        [](void *context, int index, int previous) {
            auto *parser = static_cast<SyntaxParser *>(context);
            auto &tokens = parser->_blendedTokens;
            BlenderState from;
            if (previous < 0) {
                from = parser->_firstBlender;
            } else {
                const BlendedToken &token = tokens[static_cast<size_t>(previous)];
                from = BlenderState{token.NewPosition, token.NewDirectives, token.NewLexerDrivenMode};
            }
            BlendedToken token = parser->ReadBlendedToken(from, parser->_mode);
            const auto slot = static_cast<size_t>(index);
            if (slot >= tokens.size()) tokens.resize(slot + 1);
            tokens[slot] = token;
        },
    };
    cs_parser_buffer_token(&_cursor, _allowModeReset, &ops, this);
}

GreenNode *SyntaxParser::PeekToken(int n) {
    CS_ASSERT(n >= 0);
    const size_t index = static_cast<size_t>(cs_parser_lookahead(
        &_cursor, n, [](void *context) { static_cast<SyntaxParser *>(context)->AddNewToken(); }, this));
    return _allowModeReset ? _blendedTokens[index].Token : _lexedTokens[index];
}

GreenNode *SyntaxParser::EatToken() {
    GreenNode *ct = CurrentToken();
    MoveToNextToken();
    return ct;
}

GreenNode *SyntaxParser::TryEatToken(SyntaxKind kind) {
    return EatTokenWithPolicy(kind, CS_PARSER_EAT_TRY);
}

void SyntaxParser::MoveToNextToken() {
    _prevTokenTrailingTrivia = _currentToken->GetTrailingTrivia();
    _currentToken = nullptr;
    cs_parser_advance(&_cursor);
}

void SyntaxParser::ForceEndOfFile() { _currentToken = SyntaxFactory::Token(SyntaxKind::EndOfFileToken); }

GreenNode *SyntaxParser::EatTokenWithPolicy(SyntaxKind kind, CsParserEatPolicy policy, bool contextual, ErrorCode code) {
    struct State {
        SyntaxParser *parser;
        ErrorCode code;
    } frame{this, code};
    static const CsParserEatOps ops{
        [](void *context) -> void * { return static_cast<State *>(context)->parser->CurrentToken(); },
        [](void *token, bool contextualKind) {
            auto *node = static_cast<GreenNode *>(token);
            return static_cast<CsSyntaxKind>(contextualKind ? node->contextual_kind : node->kind);
        },
        [](void *context) { static_cast<State *>(context)->parser->MoveToNextToken(); },
        [](void *context, CsSyntaxKind expected, CsSyntaxKind actual, CsParserEatPolicy action) -> void * {
            auto &state = *static_cast<State *>(context);
            const auto wanted = static_cast<SyntaxKind>(expected);
            if (action == CS_PARSER_EAT_QUIET) return SyntaxFactory::MissingToken(wanted);
            if (action == CS_PARSER_EAT_EXPLICIT) return state.parser->CreateMissingToken(wanted, state.code, true);
            return state.parser->CreateMissingToken(wanted, static_cast<SyntaxKind>(actual));
        },
        [](void *context, void *replacement, void *token) -> void * {
            return static_cast<State *>(context)->parser->AddTrailingSkippedSyntax(
                static_cast<GreenNode *>(replacement), static_cast<GreenNode *>(token));
        },
        [](void *context, void *token, CsSyntaxKind expected) -> void * {
            auto *parser = static_cast<State *>(context)->parser;
            auto *node = static_cast<GreenNode *>(token);
            auto *previous = parser->_prevTokenTrailingTrivia;
            const bool previousEndsLine = SyntaxList(previous).Any(SyntaxKind::EndOfLineTrivia);
            const CsParserSpan span = cs_parser_missing_span(
                node->GetLeadingTriviaWidth(), 0, 0, previousEndsLine, previous ? previous->full_width : 0,
                0, node->Width());
            return parser->WithAdditionalDiagnostics(node, parser->GetExpectedTokenError(
                static_cast<SyntaxKind>(expected), node->kind, span.offset, span.width));
        },
        [](void *token) -> void * { return ConvertToKeyword(static_cast<GreenNode *>(token)); },
    };
    return static_cast<GreenNode *>(cs_parser_eat(&ops, &frame, static_cast<CsSyntaxKind>(kind), policy, contextual));
}

GreenNode *SyntaxParser::EatToken(SyntaxKind kind) {
    return EatTokenWithPolicy(kind, CS_PARSER_EAT_EXPECTED);
}

GreenNode *SyntaxParser::EatTokenAsKind(SyntaxKind expected) {
    return EatTokenWithPolicy(expected, CS_PARSER_EAT_AS_KIND);
}

GreenNode *SyntaxParser::CreateMissingToken(SyntaxKind expected, SyntaxKind actual) {
    GreenNode *token = SyntaxFactory::MissingToken(expected);
    return WithAdditionalDiagnostics(token, GetExpectedMissingNodeOrTokenError(token, expected, actual));
}

GreenNode *SyntaxParser::CreateMissingToken(SyntaxKind expected, ErrorCode code, bool reportError) {
    GreenNode *token = SyntaxFactory::MissingToken(expected);
    if (reportError) token = AddError(token, code);
    return token;
}

GreenNode *SyntaxParser::EatToken(SyntaxKind kind, bool reportError) {
    return EatTokenWithPolicy(kind, reportError ? CS_PARSER_EAT_EXPECTED : CS_PARSER_EAT_QUIET);
}

GreenNode *SyntaxParser::EatToken(SyntaxKind kind, ErrorCode code, bool reportError) {
    return EatTokenWithPolicy(kind, reportError ? CS_PARSER_EAT_EXPLICIT : CS_PARSER_EAT_QUIET, false, code);
}

GreenNode *SyntaxParser::EatTokenEvenWithIncorrectKind(SyntaxKind kind) {
    return EatTokenWithPolicy(kind, CS_PARSER_EAT_INCORRECT);
}

GreenNode *SyntaxParser::EatTokenWithPrejudice(ErrorCode errorCode, std::initializer_list<Text> args) {
    GreenNode *token = EatToken();
    return WithAdditionalDiagnostics(token, MakeError(0, token->Width(), errorCode, args));
}

GreenNode *SyntaxParser::EatContextualToken(SyntaxKind kind, ErrorCode code) {
    return EatTokenWithPolicy(kind, CS_PARSER_EAT_EXPLICIT, true, code);
}

GreenNode *SyntaxParser::EatContextualToken(SyntaxKind kind) {
    return EatTokenWithPolicy(kind, CS_PARSER_EAT_EXPECTED, true);
}

SyntaxDiagnosticInfo SyntaxParser::GetExpectedTokenError(SyntaxKind expected, SyntaxKind actual, int offset, int width) {
    ErrorCode code = GetExpectedTokenErrorCode(expected, actual);
    if (code == ErrorCode::ERR_SyntaxError) return MakeError(offset, width, code, {SyntaxFacts::GetText(expected)});
    if (code == ErrorCode::ERR_IdentifierExpectedKW) {
        return MakeError(offset, width, code, {Text(), SyntaxFacts::GetText(actual)});
    }
    return MakeError(offset, width, code);
}

SyntaxDiagnosticInfo SyntaxParser::GetExpectedMissingNodeOrTokenError(GreenNode *missingNodeOrToken, SyntaxKind expected,
                                                                    SyntaxKind actual) {
    auto [offset, width] = GetDiagnosticSpanForMissingNodeOrToken(missingNodeOrToken);
    return GetExpectedTokenError(expected, actual, offset, width);
}

ErrorCode SyntaxParser::GetExpectedTokenErrorCode(SyntaxKind expected, SyntaxKind actual) {
    return static_cast<ErrorCode>(cs_parser_expected_error(static_cast<CsSyntaxKind>(expected),
                                                          static_cast<CsSyntaxKind>(actual)));
}

// --- Diagnostics ------------------------------------------------------------------------------------

GreenNode *SyntaxParser::WithAdditionalDiagnostics(GreenNode *node, const SyntaxDiagnosticInfo &diagnostic) {
    return csharp::WithAdditionalDiagnostics(node, diagnostic);
}

GreenNode *SyntaxParser::AddError(GreenNode *node, ErrorCode code) { return AddError(node, code, {}); }

GreenNode *SyntaxParser::AddErrorAsWarning(GreenNode *node, ErrorCode code, std::initializer_list<Text> args) {
    // WRN_ErrorOverride: "{0}. See also error CS{1}." with the inner message and number.
    SyntaxDiagnosticInfo inner = MakeError(node, code, args);
    std::u16string message = ToUtf16(FormatDiagnosticMessage(inner));
    return AddError(node, ErrorCode::WRN_ErrorOverride,
                    {ArgText(message), ArgInt(static_cast<int>(code))});
}

GreenNode *SyntaxParser::AddError(GreenNode *nodeOrToken, ErrorCode code, std::initializer_list<Text> args) {
    if (!nodeOrToken->IsMissing()) {
        // A real node or token (or the EOF token): the diagnostic covers its width, from its start.
        return WithAdditionalDiagnostics(nodeOrToken, MakeError(nodeOrToken, code, args));
    }
    auto [offset, width] = GetDiagnosticSpanForMissingNodeOrToken(nodeOrToken);
    return WithAdditionalDiagnostics(nodeOrToken, MakeError(offset, width, code, args));
}

std::pair<int, int> SyntaxParser::GetDiagnosticSpanForMissingNodeOrToken(GreenNode *missingNodeOrToken) {
    CS_ASSERT(missingNodeOrToken->IsMissing());
    if (!missingNodeOrToken->ContainsSkippedText()) {
        // No skipped text: on the token that follows, or, when the previous token ends its line, a zero-width
        // diagnostic at the end of that line.
        GreenNode *trivia = _prevTokenTrailingTrivia;
        const bool previousEndsLine = SyntaxList(trivia).Any(SyntaxKind::EndOfLineTrivia);
        GreenNode *next = previousEndsLine ? nullptr : CurrentToken();
        const CsParserSpan span = cs_parser_missing_span(
            missingNodeOrToken->GetLeadingTriviaWidth(), missingNodeOrToken->Width(),
            missingNodeOrToken->GetTrailingTriviaWidth(), previousEndsLine, trivia ? trivia->full_width : 0,
            next ? next->GetLeadingTriviaWidth() : 0, next ? next->Width() : 0);
        return {span.offset, span.width};
    }
    struct State {
        std::vector<GreenNode *> nodes;
        size_t index;
    } frame{EnumerateNodes(missingNodeOrToken), 0};
    static const CsParserDiagnosticOps ops{
        [](void *context) -> const void * {
            auto &state = *static_cast<State *>(context);
            if (state.index == state.nodes.size()) return nullptr;
            return state.nodes[state.index++];
        },
        [](const void *data) {
            auto *node = static_cast<const GreenNode *>(data);
            if (!node->IsToken()) {
                const bool skipped = node->IsSkippedTokensTrivia();
                return CsParserDiagnosticNode{false, skipped, node->full_width,
                                              skipped ? node->Width() : 0, nullptr, nullptr};
            }
            const bool skipped = node->ContainsSkippedText();
            return CsParserDiagnosticNode{true, skipped, node->full_width, 0,
                                          skipped ? node->GetLeadingTrivia() : nullptr,
                                          skipped ? node->GetTrailingTrivia() : nullptr};
        },
        [](const void *list) { return SyntaxList(const_cast<GreenNode *>(static_cast<const GreenNode *>(list))).Count(); },
        [](const void *list, int index) -> const void * {
            return SyntaxList(const_cast<GreenNode *>(static_cast<const GreenNode *>(list)))[index];
        },
    };
    const CsParserSpan span = cs_parser_skipped_span(&ops, &frame);
    return {span.offset, span.width};
}

GreenNode *SyntaxParser::AddError(GreenNode *node, int offset, int length, ErrorCode code,
                                  std::initializer_list<Text> args) {
    return WithAdditionalDiagnostics(node, MakeError(offset, length, code, args));
}

GreenNode *SyntaxParser::AddErrorToFirstToken(GreenNode *node, ErrorCode code, std::initializer_list<Text> args) {
    GreenNode *firstToken = node->GetFirstToken();
    return WithAdditionalDiagnostics(node, MakeError(0, firstToken->Width(), code, args));
}

GreenNode *SyntaxParser::AddErrorToLastToken(GreenNode *node, ErrorCode code) {
    int offset = 0, width = 0;
    GetOffsetAndWidthForLastToken(node, offset, width);
    return WithAdditionalDiagnostics(node, MakeError(offset, width, code));
}

void SyntaxParser::GetOffsetAndWidthForLastToken(GreenNode *node, int &offset, int &width) {
    GreenNode *lastToken = node->GetLastNonmissingToken();
    const CsParserSpan span = cs_parser_last_span(
        node->Width(), node->GetTrailingTriviaWidth(), lastToken != nullptr, lastToken ? lastToken->full_width : 0,
        lastToken ? lastToken->GetLeadingTriviaWidth() : 0, lastToken ? lastToken->Width() : 0);
    offset = span.offset;
    width = span.width;
}

SyntaxDiagnosticInfo SyntaxParser::MakeError(int offset, int width, ErrorCode code, std::initializer_list<Text> args) {
    SyntaxDiagnosticInfo d;
    d.offset = offset;
    d.width = width;
    d.code = code;
    for (Text a : args) {
        if (d.arg_count < 4) d.SetArg(d.arg_count++, a);
    }
    return d;
}

SyntaxDiagnosticInfo SyntaxParser::MakeError(GreenNode *node, ErrorCode code, std::initializer_list<Text> args) {
    return MakeError(0, node->Width(), code, args);
}

SyntaxDiagnosticInfo SyntaxParser::MakeError(ErrorCode code, std::initializer_list<Text> args) {
    return MakeError(0, 0, code, args);
}

Text SyntaxParser::ArgInt(int64_t value) { return CurrentArena()->CopyText(ToUtf16(std::to_string(value))); }

Text SyntaxParser::ArgKind(SyntaxKind kind) { return CurrentArena()->CopyText(ToUtf16(KindName(kind))); }

// --- Skipped syntax ------------------------------------------------------------------------------

namespace {

const CsParserReplaceOps tokenReplacer{
    [](const void *node) { return static_cast<const GreenNode *>(node)->IsToken(); },
    [](const void *node) { return static_cast<const GreenNode *>(node)->IsList(); },
    [](const void *node) -> int { return static_cast<const GreenNode *>(node)->slot_count; },
    [](const void *node, int slot) -> void * { return static_cast<const GreenNode *>(node)->slots[slot]; },
    [](void *node, int slot, void *child) -> void * {
        return WithSlot(static_cast<GreenNode *>(node), slot, static_cast<GreenNode *>(child));
    },
    [](void *node, int delta) -> void * {
        auto *syntax = static_cast<GreenNode *>(node);
        if (syntax->diag_count == 0) return syntax;
        std::vector<SyntaxDiagnosticInfo> diagnostics(syntax->diags, syntax->diags + syntax->diag_count);
        for (auto &diagnostic : diagnostics) diagnostic.offset += delta;
        return WithDiagnosticsGreen(syntax, diagnostics.data(), static_cast<int>(diagnostics.size()));
    },
};

}  // namespace

GreenNode *SyntaxParser::AddLeadingSkippedSyntax(GreenNode *node, GreenNode *skippedSyntax) {
    if (skippedSyntax == nullptr) return node;
    GreenNode *oldToken = node->IsToken() ? node : node->GetFirstToken();
    GreenNode *newToken = AddSkippedSyntax(oldToken, skippedSyntax, false);
    return static_cast<GreenNode *>(cs_parser_replace_first(&tokenReplacer, node, newToken, skippedSyntax->full_width));
}

void SyntaxParser::AddTrailingSkippedSyntax(SyntaxListBuilder list, GreenNode *skippedSyntax) {
    list[list.Count() - 1] = AddTrailingSkippedSyntax(list[list.Count() - 1], skippedSyntax);
}

GreenNode *SyntaxParser::AddTrailingSkippedSyntax(GreenNode *node, GreenNode *skippedSyntax) {
    if (node->IsToken()) return AddSkippedSyntax(node, skippedSyntax, true);
    GreenNode *lastToken = node->GetLastToken();
    GreenNode *newToken = AddSkippedSyntax(lastToken, skippedSyntax, true);
    return static_cast<GreenNode *>(cs_parser_replace_last(&tokenReplacer, node, newToken));
}

GreenNode *SyntaxParser::AddSkippedSyntax(GreenNode *target, GreenNode *skippedSyntax, bool trailing) {
    struct State {
        SyntaxParser *parser;
        std::vector<GreenNode *> nodes;
        size_t index;
        SyntaxListBuilder builder;
    } frame{this, EnumerateNodes(skippedSyntax), 0, SyntaxListBuilder::Create()};
    static const CsParserSkippedOps ops{
        [](void *context) -> const void * {
            auto &state = *static_cast<State *>(context);
            return state.index < state.nodes.size() ? state.nodes[state.index++] : nullptr;
        },
        [](const void *data) {
            auto *node = static_cast<const GreenNode *>(data);
            CsParserSkippedNode result{};
            const bool token = node->IsToken();
            result.token = token;
            if (token) {
                result.leading = node->GetLeadingTrivia();
                result.trailing = node->GetTrailingTrivia();
                result.leading_width = node->GetLeadingTriviaWidth();
                result.trailing_width = node->GetTrailingTriviaWidth();
                result.width = node->Width();
                result.full_width = node->full_width;
            }
            if (node->diag_count > 0 && (token || node->ContainsDiagnostics())) {
                result.diagnostic = &node->diags[0];
                result.diagnostic_offset = node->diags[0].offset;
                if (!token) result.leading_width = node->GetLeadingTriviaWidth();
            }
            return result;
        },
        [](void *context, const void *trivia) {
            static_cast<State *>(context)->builder.Add(const_cast<GreenNode *>(static_cast<const GreenNode *>(trivia)));
        },
        [](void *context, const void *token) {
            auto *node = const_cast<GreenNode *>(static_cast<const GreenNode *>(token));
            GreenNode *bare = TokenWithTrailingTrivia(TokenWithLeadingTrivia(node, nullptr), nullptr);
            static_cast<State *>(context)->builder.Add(SyntaxFactory::SkippedTokensTrivia(bare));
        },
        [](void *context, void *targetNode, bool trailingTrivia, const void *diagnostic, int offset) -> void * {
            auto &state = *static_cast<State *>(context);
            auto *node = static_cast<GreenNode *>(targetNode);
            if (diagnostic) {
                auto moved = *static_cast<const SyntaxDiagnosticInfo *>(diagnostic);
                moved.offset = offset;
                node = state.parser->WithAdditionalDiagnostics(node, moved);
            }
            if (trailingTrivia) return TokenWithTrailingTrivia(node, state.builder.ToListNode());
            state.builder.AddRange(SyntaxList(node->GetLeadingTrivia()));
            return TokenWithLeadingTrivia(node, state.builder.ToListNode());
        },
    };
    return static_cast<GreenNode *>(cs_parser_add_skipped(&ops, &frame, target, skippedSyntax->full_width, trailing));
}

GreenNode *SyntaxParser::ConvertToKeyword(GreenNode *token) {
    if (token->kind != token->contextual_kind) {
        GreenNode *kw = token->IsMissing()
                            ? SyntaxFactory::MissingToken(token->leading, token->contextual_kind, token->trailing)
                            : SyntaxFactory::Token(token->leading, token->contextual_kind, token->trailing);
        if (token->diag_count > 0) kw = WithDiagnosticsGreen(kw, token->diags, token->diag_count);
        return kw;
    }
    return token;
}

GreenNode *SyntaxParser::ConvertToIdentifier(GreenNode *token) {
    CS_ASSERT(!token->IsMissing());
    GreenNode *identifier =
        SyntaxFactory::Identifier(token->kind, token->leading, token->Text_(), token->ValueText_(), token->trailing);
    if (token->ContainsDiagnostics()) identifier = WithDiagnosticsGreen(identifier, token->diags, token->diag_count);
    return identifier;
}

bool SyntaxParser::IsMakingProgress(int &lastTokenPosition, bool assertIfFalse) {
    (void)assertIfFalse;
    return cs_parser_making_progress(&_cursor, &lastTokenPosition);
}

}  // namespace csharp
