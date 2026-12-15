// mep's C# lexer, part 3: string and character literals, interpolated and raw string literals.
// A translation of Roslyn's src/Compilers/CSharp/Portable/Parser/Lexer_StringLiteral.cs, Lexer_RawStringLiteral.cs
// and Lexer.Interpolation.cs (MIT, (c) .NET Foundation and Contributors; see csharp_syntax.h for the commit).
// Same method order as the C#.

#include <string>

#include "csharp_parser_internal.h"

namespace csharp {

namespace {

/** @brief A one-character string in the arena (C# `ch.ToString()` as a diagnostic argument). */
Text CharText(char16_t ch) { return CurrentArena()->CopyText(std::u16string(1, ch)); }

/** @brief Appends a green node's full text (trivia included) to `out`. */
void AppendFullText(const GreenNode *node, std::u16string &out) {
    if (node == nullptr) return;
    if (node->IsToken()) {
        AppendFullText(node->leading, out);
        out.append(node->Text_());
        AppendFullText(node->trailing, out);
        return;
    }
    if (node->IsTrivia()) {
        out.append(node->Text_());
        return;
    }
    for (int i = 0; i < node->slot_count; i++) AppendFullText(node->slots[i], out);
}

}  // namespace

// --- Lexer_StringLiteral.cs ---------------------------------------------------------------------------------

void Lexer::ScanStringLiteral(TokenInfo &info, bool inDirective) {
    CS_ASSERT(TextWindow.PeekChar() == u'\'' || TextWindow.PeekChar() == u'"');

    if (TextWindow.PeekChar() == u'"' && TextWindow.PeekChar(1) == u'"' && TextWindow.PeekChar(2) == u'"') {
        ScanRawStringLiteral(info, inDirective);
        if (inDirective) {
            // Reinterpret this as just a string literal so that the directive parser can consume this.
            // But report this is illegal so that the user knows to fix this up to be a normal string.
            info.Kind = SyntaxKind::StringLiteralToken;
            info.StringValue = u"";
            info.HasStringValue = true;
            AddError(ErrorCode::ERR_RawStringNotInDirectives);
        }
        return;
    }

    static const CsLexerLiteralOps ops{
        [](void *context, char16_t *surrogate) {
            return static_cast<Lexer *>(context)->ScanEscapeSequence(*surrogate);
        },
        [](void *context, char16_t ch) { static_cast<Lexer *>(context)->_builder.push_back(ch); },
    };
    _builder.clear();
    CsLexerLiteral literal;
    TextWindow.ScanLiteral(inDirective, ops, this, literal);
    if (!literal.terminated) AddError(ErrorCode::ERR_NewlineInConst);

    info.Kind = static_cast<SyntaxKind>(literal.kind);
    info.Text_ = GetInternedLexemeText();
    info.HasText = true;
    if (info.Kind == SyntaxKind::CharacterLiteralToken && literal.decoded_length != 1) {
        AddError(literal.decoded_length ? ErrorCode::ERR_TooManyCharsInConst : ErrorCode::ERR_EmptyCharConst);
    }
    info.StringValue = _builder.empty() ? Text(u"") : Intern(_builder);
    info.HasStringValue = true;
    if (info.Kind == SyntaxKind::CharacterLiteralToken) {
        info.CharValue = _builder.empty() ? SlidingTextWindow::InvalidCharacter : info.StringValue[0];
    }
}

char16_t Lexer::ScanEscapeSequence(char16_t &surrogateCharacter) {
    const int start = TextWindow.Position();
    CS_ASSERT(TextWindow.PeekChar() == u'\\');
    surrogateCharacter = SlidingTextWindow::InvalidCharacter;
    char16_t decoded;
    const auto kind = TextWindow.ScanEscape(decoded);
    if (kind == CS_LEXER_ESCAPE_UNICODE) {
        std::optional<SyntaxDiagnosticInfo> error;
        decoded = NextUnicodeEscape(surrogateCharacter, error);
        AddError(error);
    } else if (kind == CS_LEXER_ESCAPE_INVALID) {
        AddError(start, TextWindow.Position() - start, ErrorCode::ERR_IllegalEscape);
    }
    return decoded;
}

void Lexer::ScanVerbatimStringLiteral(TokenInfo &info) {
    CS_ASSERT(TextWindow.PeekChar() == u'@');
    _builder.clear();

    const int start = TextWindow.Position();
    int prefixWidth;
    CsLexerLiteral literal;
    TextWindow.ScanVerbatim(
        [](void *context, char16_t ch) { static_cast<Lexer *>(context)->_builder.push_back(ch); },
        this, prefixWidth, literal);
    if (prefixWidth >= 2) AddError(start, prefixWidth, ErrorCode::ERR_IllegalAtSequence);
    if (!literal.terminated) AddError(ErrorCode::ERR_UnterminatedStringLit);

    info.Kind = static_cast<SyntaxKind>(literal.kind);
    info.Text_ = GetNonInternedLexemeText();
    info.HasText = true;
    info.StringValue = Intern(_builder);
    info.HasStringValue = true;
}

void Lexer::ScanInterpolatedStringLiteral(TokenInfo &info) {
    // We have a string of one of the forms
    //                $" ... "
    //                $@" ... "
    //                @$" ... "
    // Where the contents contains zero or more sequences
    //                { STUFF }
    // where these curly braces delimit STUFF in expression "holes".
    // In order to properly find the closing quote of the whole string,
    // we need to locate the closing brace of each hole, as strings
    // may appear in expressions in the holes. So we
    // need to match up any braces that appear between them.
    // But in order to do that, we also need to match up any
    // /**/ comments, ' characters quotes, () parens
    // [] brackets, and "" strings, including interpolated holes in the latter.

    std::optional<SyntaxDiagnosticInfo> error;
    InterpolatedStringKind kind;
    TextRange openQuoteRange;
    TextRange closeQuoteRange;
    ScanInterpolatedOrRawStringLiteralTop(info, /*isInterpolatedString:*/ true, error, kind, openQuoteRange,
                                          /*interpolations:*/ nullptr, closeQuoteRange);
    AddError(error);
}

void Lexer::ScanInterpolatedOrRawStringLiteralTop(TokenInfo &info, bool isInterpolatedString,
                                                  std::optional<SyntaxDiagnosticInfo> &error,
                                                  InterpolatedStringKind &kind, TextRange &openQuoteRange,
                                                  std::vector<Interpolation> *interpolations,
                                                  TextRange &closeQuoteRange) {
    InterpolatedOrRawStringScanner subScanner(this, isInterpolatedString);
    subScanner.ScanStringLiteralTop(kind, openQuoteRange, interpolations, closeQuoteRange);
    error = subScanner.Error;
    info.Kind = SyntaxKind::InterpolatedStringToken;
    info.Text_ = GetNonInternedLexemeText();
    info.HasText = true;
}

/// Turn a (parsed) interpolated string nonterminal into an interpolated string token.
/// (Only the Blender calls this, i.e. incremental parsing, which mep does not do.)
GreenNode *Lexer::RescanInterpolatedString(GreenNode *interpolatedString) {
    // interpolatedString.ToString(): the text without the first token's leading and the last token's trailing trivia.
    std::u16string full;
    AppendFullText(interpolatedString, full);
    int leadingWidth = interpolatedString->GetLeadingTriviaWidth();
    Text text = CurrentArena()->CopyText(
        Text(full).substr(static_cast<size_t>(leadingWidth), static_cast<size_t>(interpolatedString->Width())));
    SyntaxKind kind = SyntaxKind::InterpolatedStringToken;
    // TODO: scan the contents (perhaps using ScanInterpolatedStringLiteralContents) to reconstruct any lexical
    // errors such as // inside an expression hole
    GreenNode *firstToken = interpolatedString->GetFirstToken();
    GreenNode *lastToken = interpolatedString->GetLastToken();
    return SyntaxFactory::Literal(firstToken ? firstToken->GetLeadingTrivia() : nullptr, text, kind, text,
                                  lastToken ? lastToken->GetTrailingTrivia() : nullptr);
}

// --- InterpolatedOrRawStringScanner ---------------------------------------------------------------------------

void Lexer::InterpolatedOrRawStringScanner::TrySetError(const SyntaxDiagnosticInfo &error) {
    // only need to record the first error we hit
    if (!Error) Error = error;
}

void Lexer::InterpolatedOrRawStringScanner::ScanStringLiteralTop(InterpolatedStringKind &kind,
                                                                 TextRange &openQuoteRange,
                                                                 std::vector<Interpolation> *interpolations,
                                                                 TextRange &closeQuoteRange) {
    struct State {
        InterpolatedOrRawStringScanner *scanner;
        std::vector<Interpolation> *interpolations;
    } frame{this, interpolations};
    static const CsLexerInterpolatedOps ops{
        [](void *context, const CsLexerInterpolatedOpen *opener) {
            auto *scanner = static_cast<State *>(context)->scanner;
            ErrorCode diagnostic;
            switch (opener->issue) {
                case CS_LEXER_OPEN_MISSING: diagnostic = ErrorCode::ERR_StringMustStartWithQuoteCharacter; break;
                case CS_LEXER_OPEN_AT_SEQUENCE: diagnostic = ErrorCode::ERR_IllegalAtSequence; break;
                case CS_LEXER_OPEN_TOO_FEW_QUOTES: diagnostic = ErrorCode::ERR_NotEnoughQuotesForRawString; break;
                default: return;
            }
            scanner->TrySetError(scanner->_lexer->MakeError(opener->error_start, opener->error_width, diagnostic));
        },
        [](void *context, CsLexerInterpolatedKind literal, int dollars, int quotes) {
            auto &state = *static_cast<State *>(context);
            state.scanner->ScanInterpolatedStringLiteralContents(static_cast<InterpolatedStringKind>(literal),
                                                                 dollars, quotes, state.interpolations);
        },
        [](void *context, const CsLexerInterpolatedClose *closer) {
            auto *scanner = static_cast<State *>(context)->scanner;
            ErrorCode diagnostic;
            switch (closer->issue) {
                case CS_LEXER_CLOSE_UNTERMINATED: diagnostic = ErrorCode::ERR_UnterminatedStringLit; break;
                case CS_LEXER_CLOSE_RAW_UNTERMINATED: diagnostic = ErrorCode::ERR_UnterminatedRawString; break;
                case CS_LEXER_CLOSE_EXCESS_QUOTES: diagnostic = ErrorCode::ERR_TooManyQuotesForRawString; break;
                case CS_LEXER_CLOSE_OWN_LINE: diagnostic = ErrorCode::ERR_RawStringDelimiterOnOwnLine; break;
                default: return;
            }
            scanner->TrySetError(scanner->_lexer->MakeError(closer->error_start, closer->error_width, diagnostic));
        },
    };
    CsLexerInterpolatedRanges result;
    _lexer->TextWindow.ScanInterpolated(_isInterpolatedString, ops, &frame, result);
    kind = static_cast<InterpolatedStringKind>(result.kind);
    openQuoteRange = TextRange{result.open_start, result.open_end};
    closeQuoteRange = TextRange{result.close_start, result.close_end};
}

void Lexer::InterpolatedOrRawStringScanner::ScanInterpolatedStringLiteralContents(
    InterpolatedStringKind kind, int startingDollarSignCount, int startingQuoteCount,
    std::vector<Interpolation> *interpolations) {
    struct State {
        InterpolatedOrRawStringScanner *scanner;
        InterpolatedStringKind kind;
        int dollars;
        std::vector<Interpolation> *interpolations;
    } frame{this, kind, startingDollarSignCount, interpolations};
    static const CsLexerInterpolatedContentOps ops{
        [](void *context) { return static_cast<State *>(context)->scanner->RecoveringFromRunawayLexing(); },
        [](void *context, bool opening) {
            auto &state = *static_cast<State *>(context);
            state.scanner->ScanBraceInContent(state.kind, state.dollars, opening, state.interpolations);
        },
        [](void *context) {
            char16_t surrogate;
            return static_cast<State *>(context)->scanner->_lexer->ScanEscapeSequence(surrogate);
        },
        [](void *context, int start, int width, char16_t brace) {
            auto *scanner = static_cast<State *>(context)->scanner;
            if (brace) {
                scanner->TrySetError(scanner->_lexer->MakeError(start, width, ErrorCode::ERR_EscapedCurly,
                                                               {CharText(brace)}));
            } else {
                scanner->TrySetError(scanner->_lexer->MakeError(start, width, ErrorCode::ERR_RawStringMustContainContent));
            }
        },
    };
    _lexer->TextWindow.ScanInterpolatedContent(static_cast<CsLexerInterpolatedKind>(kind), startingQuoteCount,
                                              _isInterpolatedString, ops, &frame);
}

void Lexer::InterpolatedOrRawStringScanner::ScanBraceInContent(InterpolatedStringKind kind, int dollars,
                                                               bool opening, std::vector<Interpolation> *interpolations) {
    struct State {
        InterpolatedOrRawStringScanner *scanner;
        InterpolatedStringKind kind;
        std::vector<Interpolation> *interpolations;
    } frame{this, kind, interpolations};
    static const CsLexerBraceOps ops{
        [](void *context, int *colonStart, int *colonEnd) {
            auto &state = *static_cast<State *>(context);
            TextRange colon;
            state.scanner->ScanInterpolatedStringLiteralHoleBalancedText(state.kind, u'}', true, colon);
            *colonStart = colon.start;
            *colonEnd = colon.end;
        },
        [](void *context, CsLexerBraceIssue issue, int start, int width) {
            auto *scanner = static_cast<State *>(context)->scanner;
            if (issue == CS_LEXER_BRACE_UNESCAPED) {
                scanner->TrySetError(scanner->_lexer->MakeError(start, width, ErrorCode::ERR_UnescapedCurly, {u"}"}));
                return;
            }
            ErrorCode diagnostic;
            switch (issue) {
                case CS_LEXER_BRACE_RAW_CLOSE_EXCESS: diagnostic = ErrorCode::ERR_TooManyCloseBracesForRawString; break;
                case CS_LEXER_BRACE_RAW_OPEN_EXCESS: diagnostic = ErrorCode::ERR_TooManyOpenBracesForRawString; break;
                case CS_LEXER_BRACE_RAW_CLOSE_SHORT: diagnostic = ErrorCode::ERR_NotEnoughCloseBracesForRawString; break;
                default: diagnostic = ErrorCode::ERR_UnclosedExpressionHole; break;
            }
            scanner->TrySetError(scanner->_lexer->MakeError(start, width, diagnostic));
        },
        [](void *context, int openStart, int openEnd, int colonStart, int colonEnd, int closeStart, int closeEnd) {
            auto *items = static_cast<State *>(context)->interpolations;
            if (items) items->push_back(Interpolation{{openStart, openEnd}, {colonStart, colonEnd},
                                                      {closeStart, closeEnd}});
        },
    };
    _lexer->TextWindow.ScanInterpolatedBrace(static_cast<CsLexerInterpolatedKind>(kind), dollars, opening, ops, &frame);
}

void Lexer::InterpolatedOrRawStringScanner::ScanInterpolatedStringLiteralHoleBalancedText(
    InterpolatedStringKind kind, char16_t endingChar, bool isHole, TextRange &colonRange) {
    static const CsLexerHoleOps ops{
        [](void *context) { return static_cast<InterpolatedOrRawStringScanner *>(context)->RecoveringFromRunawayLexing(); },
        [](void *context, bool prefixed) {
            auto *lexer = static_cast<InterpolatedOrRawStringScanner *>(context)->_lexer;
            TokenInfo discard{};
            if (prefixed) lexer->TryScanPrefixedString(discard);
            else lexer->ScanStringLiteral(discard, false);
        },
        [](void *context) {
            char16_t surrogate;
            return static_cast<InterpolatedOrRawStringScanner *>(context)->_lexer->ScanEscapeSequence(surrogate);
        },
        [](void *context, CsLexerHoleIssue issue, int start, char16_t argument) {
            auto *scanner = static_cast<InterpolatedOrRawStringScanner *>(context);
            ErrorCode diagnostic;
            switch (issue) {
                case CS_LEXER_HOLE_ESCAPED: diagnostic = ErrorCode::ERR_EscapedCurly; break;
                case CS_LEXER_HOLE_UNEXPECTED: diagnostic = ErrorCode::ERR_UnexpectedCharacter; break;
                default: diagnostic = ErrorCode::ERR_SyntaxError; break;
            }
            scanner->TrySetError(scanner->_lexer->MakeError(start, 1, diagnostic, {CharText(argument)}));
        },
    };
    _lexer->TextWindow.ScanInterpolatedHole(static_cast<CsLexerInterpolatedKind>(kind), endingChar, isHole,
                                          ops, this, colonRange.start, colonRange.end);
}

// --- Lexer_RawStringLiteral.cs ------------------------------------------------------------------------------------

void Lexer::ScanRawStringLiteral(TokenInfo &info, bool inDirective) {
    _builder.clear();
    info.Kind = static_cast<SyntaxKind>(TextWindow.ScanRawLiteral(inDirective));

    // The parser validates raw-string delimiters and computes the value.
    CS_ASSERT(!info.HasStringValue);
    CS_ASSERT(!HasErrors());
    info.Text_ = GetInternedLexemeText();
    info.HasText = true;
}

}  // namespace csharp
