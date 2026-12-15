// LanguageParser, unit F (part 2): a translation of Roslyn's
// src/Compilers/CSharp/Portable/Parser/LanguageParser_Patterns.cs and
// LanguageParser_InterpolatedString.cs (MIT, (c) .NET Foundation and
// Contributors). See csharp_parser_internal.h for the translation conventions.
//
// C# evaluates call arguments left to right and C++ does not, so every
// factory call whose arguments consume tokens takes them from locals computed
// in the C# order.
#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "csharp_parser_internal.h"
#include "csharp_pattern_grammar.h"
#include "csharp_interpolation_grammar.h"

namespace csharp {

using K = SyntaxKind;

namespace {

/** @brief text[range] (System.Range over a string). */
Text Slice(Text text, TextRange range) {
    return text.substr(static_cast<size_t>(range.start), static_cast<size_t>(range.Length()));
}

/** @brief text[start..end]. */
Text Slice(Text text, int start, int end) {
    return text.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
}

}  // namespace

// ==== LanguageParser_Patterns.cs ===================================================================

/// Parses the type, or pattern, right-hand operand of an is expression.
/// Priority is the TypeSyntax. It may return a TypeSyntax which turns out in binding to
/// be a constant pattern such as enum 'Days.Sunday'. We handle such cases in the binder of the is operator.
/// Note that the syntax `_` will be parsed as a type.
const CsPatternConversion& LanguageParser::PatternConversion() {
    static const CsPatternConversion fields{
        static_cast<unsigned>(Field::Expression),
        static_cast<unsigned>(Field::Type),
        static_cast<unsigned>(Field::UnderscoreToken),
        static_cast<unsigned>(Field::OperatorToken),
        static_cast<unsigned>(Field::Name),
        static_cast<unsigned>(Field::Left),
        static_cast<unsigned>(Field::DotToken),
        static_cast<unsigned>(Field::Right),
        ConvertToIdentifier,
    };
    return fields;
}

GreenNode *LanguageParser::ParseTypeOrPatternForIsOperator() {
    return cs_pattern_as_type(ParsePattern(GetPrecedence(K::IsPatternExpression), true), &PatternConversion());
}

bool LanguageParser::ConvertExpressionToType(GreenNode *expression, GreenNode *&type) {
    return cs_pattern_expression_to_type(expression, &PatternConversion(), &type);
}

GreenNode *LanguageParser::ParsePattern(Precedence precedence, bool afterIs, bool inSwitchArmPattern) {
    static const CsPatternOps ops{
        [](void* data, CsExpressionPrecedence precedence, bool afterIs, bool switchArm) {
            return static_cast<LanguageParser*>(data)->ParsePrimaryPattern(
                static_cast<Precedence>(precedence), afterIs, switchArm);
        },
        [](void* data, GreenNode* token, bool inequality) {
            return static_cast<LanguageParser*>(data)->AddError(token, inequality
                ? ErrorCode::ERR_InequalityOperatorInPatternNotSupported
                : ErrorCode::ERR_EqualityOperatorInPatternNotSupported);
        },
        [](void* data, GreenNode* pattern, GreenNode* skipped) {
            return static_cast<LanguageParser*>(data)->AddLeadingSkippedSyntax(pattern, skipped);
        },
    };
    return cs_pattern_parse(this, &UsingParserOps(), &ops, CurrentArena()->Storage(),
                            static_cast<CsExpressionPrecedence>(precedence), afterIs, inSwitchArmPattern);
}

/// Given tk, the type of the current token, does this look like the type of a pattern?
bool LanguageParser::LooksLikeTypeOfPattern() {
    return cs_pattern_type_start(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->LooksLikeTupleArrayType(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsFunctionPointerStart(); });
}

bool LanguageParser::ScanDesignation(bool permitTuple) {
    return cs_pattern_scan_designation(this, &UsingParserOps(), permitTuple, [](void* data) {
        return static_cast<LanguageParser*>(data)->IsTrueIdentifier();
    });
}

GreenNode *LanguageParser::ParsePrimaryPattern(Precedence precedence, bool afterIs, bool inSwitchArmPattern) {
    struct Context {
        LanguageParser* parser;
        std::optional<DisposableResetPoint> checkpoint;
    } context{this, std::nullopt};
    static const CsPrimaryPatternOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseIdentifierName(ErrorCode::ERR_MissingPattern); },
        [](void* data, bool switchArm) { return static_cast<LanguageParser*>(data)->ParseListPattern(switchArm); },
        [](void* data) { return static_cast<LanguageParser*>(data)->EatDotDotToken(); },
        [](void* data) { return static_cast<LanguageParser*>(data)->IsPossibleSubpatternElement(); },
        [](void* data, CsExpressionPrecedence precedence, bool switchArm) {
            return static_cast<LanguageParser*>(data)->ParsePattern(static_cast<Precedence>(precedence), false, switchArm);
        },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseSubExpression(static_cast<Precedence>(precedence));
        },
        [](void* data) {
            auto& c = *static_cast<Context*>(data);
            c.checkpoint.emplace(c.parser, false);
        },
        [](void* data) { static_cast<Context*>(data)->checkpoint->Reset(); },
        [](void* data, bool afterIs) {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.LooksLikeTypeOfPattern()
                ? p.ParseType(afterIs ? ParseTypeMode::AfterIs : ParseTypeMode::DefinitePattern) : nullptr;
        },
        [](void* data, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->CanTokenFollowTypeInPattern(static_cast<Precedence>(precedence));
        },
        [](void* data, GreenNode* type, CsExpressionPrecedence precedence, bool switchArm) {
            return static_cast<LanguageParser*>(data)->ParsePatternContinued(type, static_cast<Precedence>(precedence),
                                                                            switchArm);
        },
    };
    return cs_pattern_primary(this, &UsingParserOps(), &ops, &context, static_cast<CsExpressionPrecedence>(precedence),
                              afterIs, inSwitchArmPattern);
}

/// Is the current token something that could follow a type in a pattern?
bool LanguageParser::CanTokenFollowTypeInPattern(Precedence precedence) {
    return cs_pattern_type_suffix(static_cast<CsSyntaxKind>(CurrentToken()->kind),
                                  static_cast<CsExpressionPrecedence>(precedence));
}

GreenNode *LanguageParser::ParsePatternContinued(GreenNode *type, Precedence precedence, bool inSwitchArmPattern) {
    static const CsPatternContinuationOps ops{
        [](void* data) { return static_cast<LanguageParser*>(data)->IsTrueIdentifier(); },
        [](void* data, bool switchArm) { return static_cast<LanguageParser*>(data)->IsValidPatternDesignation(switchArm); },
        [](void* data, bool tuple) {
            auto& p = *static_cast<LanguageParser*>(data);
            return tuple ? p.ParseDesignation(true) : p.ParseSimpleDesignation();
        },
        [](void* data, bool switchArm) {
            auto& p = *static_cast<LanguageParser*>(data);
            DisposableResetPoint checkpoint(&p, true);
            return p.ScanCast(true, switchArm);
        },
        [](void* data, GreenNode** open) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ParseCommaSeparatedSyntaxList(*open, K::CloseParenToken,
                [](LanguageParser* self) { return self->IsPossibleSubpatternElement(); },
                [](LanguageParser* self) { return self->ParseSubpatternElement(); },
                SkipBadPatternListTokens, false, false, false);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePropertyPatternClause(); },
        [](void* data, GreenNode* id) {
            return static_cast<LanguageParser*>(data)->AddError(id, ErrorCode::ERR_DesignatorBeforePropertyPattern);
        },
        [](void* data, GreenNode* node, GreenNode* skipped) {
            return static_cast<LanguageParser*>(data)->AddLeadingSkippedSyntax(node, skipped);
        },
        [](void* data, GreenNode* type) -> GreenNode* {
            GreenNode* expression = nullptr;
            return static_cast<LanguageParser*>(data)->ConvertTypeToExpression(type, expression) ? expression : nullptr;
        },
        [](void* data, GreenNode* expression, CsExpressionPrecedence precedence) {
            return static_cast<LanguageParser*>(data)->ParseExpressionContinued(expression, static_cast<Precedence>(precedence));
        },
        static_cast<unsigned>(Field::Identifier),
        static_cast<unsigned>(Field::ExpressionColon),
        static_cast<unsigned>(Field::Pattern),
        static_cast<unsigned>(Field::Expression),
    };
    return cs_pattern_continue(this, &UsingParserOps(), &ops, type, static_cast<CsExpressionPrecedence>(precedence),
                               inSwitchArmPattern);
}

GreenNode *LanguageParser::TryParseSimpleDesignation(bool whenIsKeyword) {
    return this->IsTrueIdentifier() && this->IsValidPatternDesignation(whenIsKeyword) ? ParseSimpleDesignation()
                                                                                       : nullptr;
}

bool LanguageParser::IsValidPatternDesignation(bool inSwitchArmPattern) {
    return cs_pattern_valid_designation(this, &UsingParserOps(), inSwitchArmPattern, [](void* data) {
        auto& p = *static_cast<LanguageParser*>(data);
        DisposableResetPoint checkpoint(&p, true);
        p.EatToken();
        return p.CanStartExpression();
    });
}

GreenNode *LanguageParser::ParseExpressionOrPatternForSwitchStatement() {
    auto savedState = _termState;
    _termState |= TerminatorState::IsExpressionOrPatternInCaseLabelOfSwitchStatement;
    auto pattern = ParsePattern(Precedence::Conditional, /*afterIs*/ false, /*inSwitchArmPattern*/ true);
    _termState = savedState;
    return ConvertPatternToExpressionIfPossible(pattern);
}

GreenNode *LanguageParser::ConvertPatternToExpressionIfPossible(GreenNode *pattern, bool permitTypeArguments) {
    return cs_pattern_as_expression(pattern, &PatternConversion(), permitTypeArguments);
}

bool LanguageParser::ConvertTypeToExpression(GreenNode *type, GreenNode *&expr, bool permitTypeArguments) {
    return cs_pattern_type_to_expression(type, &PatternConversion(), permitTypeArguments, &expr);
}

bool LanguageParser::LooksLikeTupleArrayType() {
    if (this->CurrentToken()->kind != K::OpenParenToken) return false;

    DisposableResetPoint _(this, /*resetOnDispose*/ true);
    return ScanType(/*forPattern*/ true) != ScanTypeFlags::NotType;
}

GreenNode *LanguageParser::ParsePropertyPatternClause() {
    return ParseDelimitedPattern(false, false);
}

GreenNode *LanguageParser::ParseDelimitedPattern(bool list, bool switchArm) {
    return cs_pattern_delimited(this, &UsingParserOps(), list, switchArm,
        [](void* data, GreenNode** open, bool list) -> GreenNode* {
            auto& p = *static_cast<LanguageParser*>(data);
            return p.ParseCommaSeparatedSyntaxList(*open, list ? K::CloseBracketToken : K::CloseBraceToken,
                [](LanguageParser* self) { return self->IsPossibleSubpatternElement(); },
                list ? +[](LanguageParser* self) { return self->ParsePattern(Precedence::Conditional); }
                     : +[](LanguageParser* self) { return self->ParseSubpatternElement(); },
                SkipBadPatternListTokens, true, false, false);
        },
        [](void* data, bool switchArm) { return static_cast<LanguageParser*>(data)->TryParseSimpleDesignation(switchArm); });
}

GreenNode *LanguageParser::ParseSubpatternElement() {
    return cs_pattern_subpattern(this, &UsingParserOps(),
        [](void* data) { return static_cast<LanguageParser*>(data)->ParsePattern(Precedence::Conditional); },
        [](void* data, GreenNode* pattern) {
            return static_cast<LanguageParser*>(data)->ConvertPatternToExpressionIfPossible(pattern, true);
        });
}

bool LanguageParser::IsPossibleSubpatternElement() {
    return CanStartExpression() || cs_pattern_subpattern_start(static_cast<CsSyntaxKind>(CurrentToken()->kind));
}

LanguageParser::PostSkipAction LanguageParser::SkipBadPatternListTokens(LanguageParser *self, GreenNode *&open,
                                                                        SyntaxListBuilder list, SyntaxKind expectedKind,
                                                                        SyntaxKind closeKind) {
    if (cs_pattern_list_abort(static_cast<CsSyntaxKind>(self->CurrentToken()->kind),
                              Any(self->_termState & TerminatorState::IsExpressionOrPatternInCaseLabelOfSwitchStatement),
                              Any(self->_termState & TerminatorState::IsPatternInSwitchExpressionArm)))
        return PostSkipAction::Abort;

    return self->SkipBadSeparatedListTokensWithExpectedKind(
        open, list,
        [](LanguageParser *p) {
            return p->CurrentToken()->kind != K::CommaToken && !p->IsPossibleSubpatternElement();
        },
        [](LanguageParser *p, SyntaxKind closeKind_) {
            return p->CurrentToken()->kind == closeKind_ || p->CurrentToken()->kind == K::SemicolonToken;
        },
        expectedKind, closeKind);
}

GreenNode *LanguageParser::ParseSwitchExpression(GreenNode *governingExpression, GreenNode *switchKeyword) {
    static const CsSwitchExpressionOps ops{
        [](void* data, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->AddError(token, ErrorCode::ERR_BadCaseInSwitchArm);
        },
        [](void* data) {
            auto& p = *static_cast<LanguageParser*>(data);
            struct RestoreTerminator {
                LanguageParser& parser;
                TerminatorState saved;
                ~RestoreTerminator() { parser._termState = saved; }
            } restore{p, p._termState};
            p._termState |= TerminatorState::IsPatternInSwitchExpressionArm;
            return p.ParsePattern(Precedence::Coalescing, false, true);
        },
        [](void* data) { return static_cast<LanguageParser*>(data)->ParseWhenClause(Precedence::Coalescing); },
        [](void* data, CsSyntaxKind kind) {
            return static_cast<LanguageParser*>(data)->EatTokenAsKind(static_cast<K>(kind));
        },
        [](void* data, GreenNode* arm, GreenNode* token) {
            return static_cast<LanguageParser*>(data)->AddLeadingSkippedSyntax(arm, token);
        },
    };
    auto arms = _pool.AllocateSeparated();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, arms};
    auto* result = cs_pattern_switch_expression(this, &UsingParserOps(), &ops, CurrentArena()->Storage(),
                                               arms.Storage(), governingExpression, switchKeyword);
    if (!result) throw std::bad_alloc();
    return result;
}

GreenNode *LanguageParser::ParseListPattern(bool inSwitchArmPattern) {
    return ParseDelimitedPattern(true, inSwitchArmPattern);
}

// ==== LanguageParser_InterpolatedString.cs =========================================================

GreenNode *LanguageParser::ParseRawStringToken() {
    auto* originalToken = EatToken();
    auto* parsed = ParseInterpolatedOrRawStringToken(originalToken, false);
    auto* literal = cs_interpolation_raw_literal(CurrentArena()->Storage(), originalToken, parsed,
        static_cast<unsigned>(Field::Contents), static_cast<unsigned>(Field::StringStartToken),
        static_cast<unsigned>(Field::TextToken));
    if (!literal) throw std::bad_alloc();
    return literal;
}

GreenNode *LanguageParser::ParseInterpolatedStringToken() {
    // We don't want to make the scanner stateful (between tokens) if we can possibly avoid it.
    // The approach implemented here is
    //
    // (1) Scan the whole interpolated string literal as a single token. Now the statefulness of
    // the scanner (to match { }'s) is limited to its behavior while scanning a single token.
    //
    // (2) When the parser gets such a token, here, it spins up another scanner / parser on each of
    // the holes and builds a tree for the whole thing (resulting in an InterpolatedStringExpressionSyntax).
    //
    // (3) The parser discards the original token and replaces it with this tree. (In other words,
    // it replaces one token with a different set of tokens that have already been parsed)
    //
    // (4) On an incremental change, we widen the invalidated region to include any enclosing interpolated
    // string nonterminal so that we never reuse tokens inside a changed interpolated string.
    //
    // This has the secondary advantage that it can reasonably be specified.
    //
    // The substitution will end up being invisible to external APIs and clients such as the IDE, as
    // they have no way to ask for the stream of tokens before parsing.

    CS_ASSERT(this->CurrentToken()->kind == K::InterpolatedStringToken);
    auto originalToken = this->EatToken();

    return ParseInterpolatedOrRawStringToken(originalToken, /*isInterpolatedString*/ true);
}

/// Takes the token produced by the lexer for an (raw or regular) interpolated string or non-interpolated raw
/// string literal and creates an actual parsed InterpolatedStringExpressionSyntax for the syntax
/// tree.  For an interpolated string, this will now contain all the holes parsed out as well.  For a raw string
/// this will contain a single InterpolatedStringTextSyntax for the contents of the raw string.
GreenNode *LanguageParser::ParseInterpolatedOrRawStringToken(GreenNode *originalToken, bool isInterpolatedString) {
    // The token's text is a slice of the source (or of arena text): every substring of it outlives the parse.
    Text originalText = originalToken->Text_();

    // compute the positions of the interpolations in the original string literal, if there was an error or not,
    // and where the open and close quotes can be found.
    std::vector<Lexer::Interpolation> interpolations;

    Lexer::InterpolatedStringKind kind = Lexer::InterpolatedStringKind::Normal;
    std::optional<SyntaxDiagnosticInfo> error;
    TextRange openQuoteRange;
    TextRange closeQuoteRange;
    // rescanInterpolation
    {
        Lexer tempLexer(originalText, /*allowPreprocessorDirectives*/ false);
        Lexer::TokenInfo info;
        tempLexer.ScanInterpolatedOrRawStringLiteralTop(info, isInterpolatedString, error, kind, openQuoteRange,
                                                        &interpolations, closeQuoteRange);

        CS_ASSERT(isInterpolatedString || interpolations.empty());
    }

    // Only bother trying to do dedentation if we have a multiline literal without errors.  There's no point
    // trying in the presence of errors as we may not even be able to determine what the dedentation should be.
    auto needsDedentation = kind == Lexer::InterpolatedStringKind::MultiLineRaw && !error.has_value();

    auto makeContent = [&](Text indentationWhitespace, bool isFirst, bool isLast,
                           Text text) -> GreenNode * {
        if (text.empty()) {
            // For the raw string case, always include an InterpolatedStringText token, even if empty. This
            // allows the caller to uniformly assume there is always at least one text token that it can
            // extract data from.
            return isInterpolatedString
                       ? nullptr
                       : SyntaxFactory::InterpolatedStringText(SyntaxFactory::Literal(
                             /*leading*/ nullptr, u"", K::InterpolatedStringTextToken, u"", /*trailing*/ nullptr));
        }

        // If we're not dedenting then just make a standard interpolated text token.  Also, we can short-circuit
        // if the indentation whitespace is empty (nothing to dedent in that case).
        if (!needsDedentation || indentationWhitespace.empty())
            return SyntaxFactory::InterpolatedStringText(MakeInterpolatedStringTextToken(kind, text));

        CsGreenText value{};
        CsInterpolationIndentError error{};
        if (!cs_interpolation_dedent(CurrentArena()->Storage(), {text.data(), text.size()},
                                     {indentationWhitespace.data(), indentationWhitespace.size()}, isFirst, isLast,
                                     &value, &error)) throw std::bad_alloc();
        auto* node = SyntaxFactory::InterpolatedStringText(
            SyntaxFactory::Literal(nullptr, text, K::InterpolatedStringTextToken, Text(value.data, value.size), nullptr));
        if (!error.invalid) return node;

        const int offset = static_cast<int>(error.offset);
        const int width = static_cast<int>(error.width);
        const auto diagnostic = error.different_whitespace
            ? MakeError(offset, width, ErrorCode::ERR_LineContainsDifferentWhitespace,
                        {ArgText(CharToString(error.actual)), ArgText(CharToString(error.expected))})
            : MakeError(offset, width, ErrorCode::ERR_LineDoesNotStartWithSameWhitespace);
        return WithDiagnosticsGreen(node, &diagnostic, 1);
    };

    // if the interpolation starts on its own line, then it has to have correct indentation whitespace
    // before it.  e.g.:
    //
    //      var x = """
    //          {1 + 1}
    //          """
    //
    // Not:
    //
    //      var x = """
    // {1 + 1}
    //          """
    //
    // Note: We don't need to check
    //
    //      var x = """
    // <space>{1 + 1}
    //          """
    //
    // as initial whitespace in text will already be checked in makeContent.  This is only for the case where
    // the interpolation is at the start of a line.
    auto getInterpolationIndentationError = [&](Text indentationWhitespace,
                                                const Lexer::Interpolation &interpolation)
        -> std::optional<SyntaxDiagnosticInfo> {
        if (needsDedentation && !indentationWhitespace.empty()) {
            auto openBracePosition = interpolation.OpenBraceRange.start;
            if (openBracePosition > 0 &&
                SyntaxFacts::IsNewLine(originalText[static_cast<size_t>(openBracePosition - 1)]))
                // Pass 0 as the offset to give the error on the interpolation brace.
                return MakeError(/*offset*/ 0, /*width*/ 1, ErrorCode::ERR_LineDoesNotStartWithSameWhitespace);
        }

        return std::nullopt;
    };

    const Text closingText = Slice(originalText, closeQuoteRange);
    const auto indent = needsDedentation ? cs_interpolation_indentation({closingText.data(), closingText.size()})
                                         : CsGreenText{};
    const Text indentation = needsDedentation ? Text(indent.data, indent.size) : Text();
    auto parseHole = [&](size_t index) -> GreenNode* {
        const auto& interpolation = interpolations[index];
        auto* node = ParseInterpolation(originalText, interpolation, kind, IsInAsync(), IsInFieldKeywordContext());
        const auto diagnostic = getInterpolationIndentationError(indentation, interpolation);
        return diagnostic ? WithDiagnosticsGreen(node, &*diagnostic, 1) : node;
    };
    struct Context {
        const std::vector<Lexer::Interpolation>& holes;
        decltype(makeContent)& content;
        decltype(parseHole)& hole;
        Text indentation;
    } context{interpolations, makeContent, parseHole, indentation};
    static const CsInterpolationAssemblyOps ops{
        [](void* data, size_t index) {
            const auto& hole = static_cast<Context*>(data)->holes[index];
            return CsInterpolationRange{static_cast<size_t>(hole.OpenBraceRange.start),
                                        static_cast<size_t>(hole.CloseBraceRange.end)};
        },
        [](void* data, CsGreenText text, bool first, bool last) {
            auto& c = *static_cast<Context*>(data);
            return c.content(c.indentation, first, last, Text(text.data, text.size));
        },
        [](void* data, size_t index) { return static_cast<Context*>(data)->hole(index); },
    };
    CsInterpolationKind assemblyKind = CS_INTERPOLATION_NORMAL;
    switch (kind) {
    case Lexer::InterpolatedStringKind::Normal: break;
    case Lexer::InterpolatedStringKind::Verbatim: assemblyKind = CS_INTERPOLATION_VERBATIM; break;
    case Lexer::InterpolatedStringKind::SingleLineRaw: assemblyKind = CS_INTERPOLATION_RAW; break;
    case Lexer::InterpolatedStringKind::MultiLineRaw: assemblyKind = CS_INTERPOLATION_MULTILINE_RAW; break;
    }
    auto builder = _pool.Allocate();
    struct ReleaseBuilder {
        SyntaxListPool& pool;
        SyntaxListBuilder builder;
        ~ReleaseBuilder() { pool.Free(builder); }
    } release{_pool, builder};
    auto* result = cs_interpolation_assemble(CurrentArena()->Storage(), builder.Storage(), originalToken, assemblyKind,
        {originalText.data(), originalText.size()},
        {static_cast<size_t>(openQuoteRange.start), static_cast<size_t>(openQuoteRange.end)},
        {static_cast<size_t>(closeQuoteRange.start), static_cast<size_t>(closeQuoteRange.end)},
        interpolations.size(), &ops, &context);
    if (!result) throw std::bad_alloc();

    if (error.has_value()) result = WithDiagnosticsGreen(result, &*error, 1);

    return result;
}

/// Converts a whitespace character to its string representation for error messages.
std::u16string LanguageParser::CharToString(char16_t ch) {
    switch (ch) {
        case u'\t':
            return u"\\t";
        case u'\v':
            return u"\\v";
        case u'\f':
            return u"\\f";
        default: {
            // @$"\u{(int)ch:x4}"
            static const char16_t kHex[] = u"0123456789abcdef";
            std::u16string s = u"\\u";
            for (int shift = 12; shift >= 0; shift -= 4) s += kHex[(ch >> shift) & 0xF];
            return s;
        }
    }
}

GreenNode *LanguageParser::ParseInterpolation(Text text, Lexer::Interpolation interpolation,
                                              Lexer::InterpolatedStringKind kind, bool isInAsyncContext,
                                              bool isInFieldKeywordContext) {
    // Grab the text from after the { all the way to the start of the } (or the start of the : if present). This
    // will be used to parse out the expression of the interpolation.
    //
    // The parsing of the open brace, close brace and colon is specially handled in ParseInterpolation below.
    auto followingRange = interpolation.HasColon() ? interpolation.ColonRange : interpolation.CloseBraceRange;
    // A slice of `text` (itself a slice of the source): stable for the tokens the temporary lexer makes.
    auto expressionText = Slice(text, interpolation.OpenBraceRange.end, followingRange.start);

    Lexer tempLexer(expressionText, /*allowPreprocessorDirectives*/ false,
                    /*interpolationFollowedByColon*/ interpolation.HasColon());

    // First grab any trivia right after the {, it will be trailing trivia for the { token.
    auto openTokenTrailingTrivia = tempLexer.LexSyntaxTrailingTrivia();

    // Now create a parser to actually handle the expression portion of the interpolation
    LanguageParser tempParser(&tempLexer);
    ParserSyntaxContextResetter _(&tempParser, /*isInAsyncContext*/ isInAsyncContext, /*isInQueryContext*/ std::nullopt,
                                  /*isInFieldKeywordContext*/ isInFieldKeywordContext);

    auto result = tempParser.ParseInterpolation(
        text, interpolation, kind,
        SyntaxFactory::Token(/*leading*/ nullptr, K::OpenBraceToken, Slice(text, interpolation.OpenBraceRange),
                             openTokenTrailingTrivia));

    return result;
}

GreenNode *LanguageParser::ParseInterpolation(Text text, Lexer::Interpolation interpolation,
                                              Lexer::InterpolatedStringKind kind, GreenNode *openBraceToken) {
    struct Context {
        LanguageParser* parser;
        Lexer::InterpolatedStringKind kind;
    } context{this, kind};
    static const CsInterpolationOps ops{
        [](void* data, GreenNode* expression) {
            return static_cast<LanguageParser*>(data)->ConsumeUnexpectedTokens(expression);
        },
        [](void* context, CsGreenText text) {
            const auto& c = *static_cast<Context*>(context);
            return c.parser->MakeInterpolatedStringTextToken(c.kind, Text(text.data, text.size));
        },
    };
    const auto closing = Slice(text, interpolation.CloseBraceRange);
    CsInterpolationText parts{};
    parts.closing = {closing.data(), closing.size()};
    parts.has_format = interpolation.HasColon();
    if (parts.has_format) {
        const auto colon = Slice(text, interpolation.ColonRange);
        const auto format = Slice(text, interpolation.ColonRange.end, interpolation.CloseBraceRange.start);
        parts.colon = {colon.data(), colon.size()};
        parts.format = {format.data(), format.size()};
    }
    return cs_interpolation_parse(this, &UsingParserOps(), &ops, &context, CurrentArena()->Storage(), openBraceToken, parts);
}

/// Interpret the given raw text from source as an InterpolatedStringTextToken.
/// `text`: the text for the full string literal, including the quotes and contents
/// `kind`: the kind of the interpolated string we were processing
GreenNode *LanguageParser::MakeInterpolatedStringTextToken(Lexer::InterpolatedStringKind kind, Text text) {
    auto* token = cs_interpolation_text_token(CurrentArena()->Storage(), {text.data(), text.size()},
        static_cast<CsInterpolationKind>(kind), nullptr, [](void*, CsGreenText quoted) {
            Lexer tempLexer(Text(quoted.data, quoted.size), false);
            auto mode = LexerMode::Syntax;
            return tempLexer.LexRef(mode);
        });
    if (!token) throw std::bad_alloc();
    return token;
}

}  // namespace csharp
