// mep's C# lexer, part 1: a translation of Roslyn's Lexer.cs from the top through LexDirectiveTrivia (everything
// before LexXmlDocComment), plus AbstractLexer's MakeError overloads and LexerCache's keyword lookup. The XML
// doc-comment / cref lexing, unicode escapes and string literals are csharp_lexer_xml.cpp and
// csharp_lexer_string.cpp. See csharp_parser_internal.h for the conventions and csharp_syntax.h for the license.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#include "csharp_parser_internal.h"

namespace csharp {

namespace {

/** @brief The builder's ASCII text (numeric literals only ever hold ASCII). */
std::string ToAscii(Text text) {
    std::string s;
    s.reserve(text.size());
    for (char16_t c : text) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}

std::u16string FromAscii(const std::string &s) { return std::u16string(s.begin(), s.end()); }

/**
 * @brief .NET's double.ToString() / float.ToString() (shortest round-trip digits, "G" layout: scientific when
 *        the decimal point position is beyond max(digits, 15 or 7) or below -3, "E+XX" exponent).
 */
std::u16string FormatRealNet(double value, bool isSingle) {
    if (std::isinf(value)) return value > 0 ? u"Infinity" : u"-Infinity";
    if (std::isnan(value)) return u"NaN";
    if (value == 0) return std::signbit(value) ? u"-0" : u"0";
    char buf[64];
    std::to_chars_result r = isSingle ? std::to_chars(buf, buf + sizeof buf, static_cast<float>(value),
                                                      std::chars_format::scientific)
                                      : std::to_chars(buf, buf + sizeof buf, value, std::chars_format::scientific);
    char output[CS_LEXER_NUMBER_TEXT_CAPACITY];
    const size_t size = cs_lexer_format_real(buf, static_cast<size_t>(r.ptr - buf), isSingle, output);
    return std::u16string(output, output + size);
}

std::u16string FormatDecimalNet(uint32_t hi, uint64_t lo, int scale) {
    char output[CS_LEXER_NUMBER_TEXT_CAPACITY];
    const size_t size = cs_lexer_format_decimal(hi, lo, scale, output);
    return std::u16string(output, output + size);
}

double DecimalToDouble(uint32_t hi, uint64_t lo, int scale) {
    double v = static_cast<double>(hi) * 18446744073709551616.0 + static_cast<double>(lo);
    return v / std::pow(10.0, scale);
}

std::u16string FormatLiteralEscapeNonPrintable(Text text) {
    std::u16string escaped;
    cs_lexer_escape_nonprintable(
        {text.data(), text.size()},
        [](void *context, char16_t ch) { static_cast<std::u16string *>(context)->push_back(ch); },
        &escaped);
    return escaped;
}

LiteralValue *NewValue(LiteralValue::Type type) {
    LiteralValue *v = CurrentArena()->NewArray<LiteralValue>(1);
    v->type = type;
    return v;
}

Text UnsignedText(uint64_t v) { return CurrentArena()->CopyText(FromAscii(std::to_string(v))); }
Text SignedText(int64_t v) { return CurrentArena()->CopyText(FromAscii(std::to_string(v))); }

}  // namespace

// --- AbstractLexer.cs ---------------------------------------------------------------------

SyntaxDiagnosticInfo Lexer::MakeError(int position, int width, ErrorCode code) const {
    int offset = GetLexemeOffsetFromPosition(position);
    SyntaxDiagnosticInfo d;
    d.offset = offset;
    d.width = width;
    d.code = code;
    return d;
}

SyntaxDiagnosticInfo Lexer::MakeError(int position, int width, ErrorCode code, std::initializer_list<Text> args) const {
    SyntaxDiagnosticInfo d = MakeError(position, width, code);
    for (Text a : args) {
        if (d.arg_count < 4) d.SetArg(d.arg_count++, a);
    }
    return d;
}

SyntaxDiagnosticInfo Lexer::MakeError(ErrorCode code) {
    SyntaxDiagnosticInfo d;
    d.code = code;
    return d;
}

SyntaxDiagnosticInfo Lexer::MakeError(ErrorCode code, std::initializer_list<Text> args) {
    SyntaxDiagnosticInfo d = MakeError(code);
    for (Text a : args) {
        if (d.arg_count < 4) d.SetArg(d.arg_count++, a);
    }
    return d;
}

// --- Lexer.cs -------------------------------------------------------------------------------

Lexer::Lexer(Text text, bool allowPreprocessorDirectives, bool interpolationFollowedByColon) {
    TextWindow.Initialize(text);
    _allowPreprocessorDirectives = allowPreprocessorDirectives;
    _interpolationFollowedByColon = interpolationFollowedByColon;
    // Obtain pooled items
    _leadingTriviaCache = SyntaxListBuilder::Create();
    _trailingTriviaCache = SyntaxListBuilder::Create();
}

Lexer::~Lexer() = default;

bool Lexer::InDocumentationComment() const {
    switch (ModeOf(_mode)) {
    case LexerMode::XmlDocComment:
    case LexerMode::XmlElementTag:
    case LexerMode::XmlAttributeTextQuote:
    case LexerMode::XmlAttributeTextDoubleQuote:
    case LexerMode::XmlCrefQuote:
    case LexerMode::XmlCrefDoubleQuote:
    case LexerMode::XmlNameQuote:
    case LexerMode::XmlNameDoubleQuote:
    case LexerMode::XmlCDataSectionText:
    case LexerMode::XmlCommentText:
    case LexerMode::XmlProcessingInstructionText:
    case LexerMode::XmlCharacter:
        return true;
    default:
        return false;
    }
}

GreenNode *Lexer::LexRef(LexerMode &mode) {
    GreenNode *result = Lex(mode);
    mode = _mode;
    return result;
}

GreenNode *Lexer::Lex(LexerMode mode) {
    _mode = mode;
    switch (_mode) {
    case LexerMode::Syntax:
    case LexerMode::DebuggerSyntax:
        // QuickScanSyntaxToken is an optimization that yields the same tokens: not ported.
        return LexTokenWithTrivia(false);
    case LexerMode::Directive:
        return LexTokenWithTrivia(true);
    default:
        break;
    }

    switch (ModeOf(_mode)) {
    case LexerMode::XmlDocComment:
        return LexXmlToken();
    case LexerMode::XmlElementTag:
        return LexXmlElementTagToken();
    case LexerMode::XmlAttributeTextQuote:
    case LexerMode::XmlAttributeTextDoubleQuote:
        return LexXmlAttributeTextToken();
    case LexerMode::XmlCDataSectionText:
        return LexXmlSectionTextToken(CS_LEXER_XML_CDATA);
    case LexerMode::XmlCommentText:
        return LexXmlSectionTextToken(CS_LEXER_XML_COMMENT);
    case LexerMode::XmlProcessingInstructionText:
        return LexXmlSectionTextToken(CS_LEXER_XML_INSTRUCTION);
    case LexerMode::XmlCrefQuote:
    case LexerMode::XmlCrefDoubleQuote:
        return LexXmlCrefOrNameToken();
    case LexerMode::XmlNameQuote:
    case LexerMode::XmlNameDoubleQuote:
        // Same lexing as a cref attribute, just treat the identifiers a little differently.
        return LexXmlCrefOrNameToken();
    case LexerMode::XmlCharacter:
        return LexXmlCharacter();
    default:
        // ExceptionUtilities.UnexpectedValue: unreachable for the modes the parsers use.
        CS_ASSERT(false);
        return LexTokenWithTrivia(false);
    }
}

GreenNode *Lexer::LexTokenWithTrivia(bool directive) {
    struct State {
        Lexer *lexer;
        TokenInfo token;
        SyntaxListBuilder leading;
        SyntaxListBuilder trailing;
        std::vector<SyntaxDiagnosticInfo> errors;
        bool directive;
    } frame{this, {}, {}, {}, {}, directive};
    static const CsLexerTokenOps ops{
        [](void *context, bool followingToken) {
            auto &state = *static_cast<State *>(context);
            auto *lexer = state.lexer;
            lexer->_leadingTriviaCache.Clear();
            lexer->LexSyntaxTrivia(followingToken, false, lexer->_leadingTriviaCache);
            state.leading = lexer->_leadingTriviaCache;
        },
        [](void *context, bool directiveMode) {
            auto &state = *static_cast<State *>(context);
            auto *lexer = state.lexer;
            lexer->Start();
            if (directiveMode) lexer->ScanDirectiveToken(state.token);
            else lexer->ScanSyntaxToken(state.token);
            state.errors = lexer->GetErrors();
            return static_cast<CsSyntaxKind>(state.token.Kind);
        },
        [](void *context, bool directiveMode, bool includeNewline) {
            auto &state = *static_cast<State *>(context);
            auto *lexer = state.lexer;
            if (directiveMode) {
                state.trailing = lexer->_directiveTriviaCache;
                if (!state.trailing.IsNull()) state.trailing.Clear();
                lexer->_directiveTriviaCache = SyntaxListBuilder();
                lexer->LexDirectiveTrailingTrivia(includeNewline, state.trailing);
            } else {
                lexer->_trailingTriviaCache.Clear();
                lexer->LexSyntaxTrivia(true, true, lexer->_trailingTriviaCache);
                state.trailing = lexer->_trailingTriviaCache;
            }
        },
        [](void *context) -> void * {
            auto &state = *static_cast<State *>(context);
            auto *lexer = state.lexer;
            GreenNode *leading = state.directive ? nullptr : state.leading.ToListNode();
            GreenNode *trailing = state.directive ? state.trailing.ToList() : state.trailing.ToListNode();
            GreenNode *result = lexer->Create(state.token, leading, trailing, state.errors);
            if (state.directive) lexer->_directiveTriviaCache = state.trailing;
            return result;
        },
    };
    return static_cast<GreenNode *>(cs_lexer_lex_token(&ops, &frame, directive, TextWindow.Position() > 0));
}

GreenNode *Lexer::LexSyntaxLeadingTrivia() {
    _leadingTriviaCache.Clear();
    LexSyntaxTrivia(/*isFollowingToken:*/ TextWindow.Position() > 0, /*isTrailing:*/ false, _leadingTriviaCache);
    return _leadingTriviaCache.ToListNode();
}

GreenNode *Lexer::LexSyntaxTrailingTrivia() {
    _trailingTriviaCache.Clear();
    LexSyntaxTrivia(/*isFollowingToken:*/ true, /*isTrailing:*/ true, _trailingTriviaCache);
    return _trailingTriviaCache.ToListNode();
}

// `leading` / `trailing` are the builders' list nodes (leading?.ToListNode()): callers pass a builder (it converts)
// or nullptr.
GreenNode *Lexer::Create(const TokenInfo &info, GreenNode *leadingNode, GreenNode *trailingNode,
                         const std::vector<SyntaxDiagnosticInfo> &errors) {
    CS_ASSERT(info.Kind != SyntaxKind::IdentifierToken || info.HasStringValue);

    GreenNode *token;
    switch (cs_lexer_token_form(static_cast<CsSyntaxKind>(info.Kind), info.RequiresTextForXmlEntity)) {
        case CS_LEXER_FORM_ENCODED:
            token = SyntaxFactory::Token(leadingNode, info.Kind, info.Text_, info.StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_IDENTIFIER:
            token = SyntaxFactory::Identifier(info.ContextualKind, leadingNode, info.Text_, info.StringValue,
                                              trailingNode);
            break;
        case CS_LEXER_FORM_NUMERIC: {
            // SyntaxFactory.Literal(leading, text, <value>, trailing): ValueText is the value's ToString().
            LiteralValue *value = nullptr;
            Text valueText;
            switch (info.ValueKind) {
            case SpecialType::System_Int32:
                value = NewValue(LiteralValue::Int32);
                value->bits = static_cast<uint64_t>(static_cast<int64_t>(info.IntValue));
                valueText = SignedText(info.IntValue);
                break;
            case SpecialType::System_UInt32:
                value = NewValue(LiteralValue::UInt32);
                value->bits = info.UintValue;
                valueText = UnsignedText(info.UintValue);
                break;
            case SpecialType::System_Int64:
                value = NewValue(LiteralValue::Int64);
                value->bits = static_cast<uint64_t>(info.LongValue);
                valueText = SignedText(info.LongValue);
                break;
            case SpecialType::System_UInt64:
                value = NewValue(LiteralValue::UInt64);
                value->bits = info.UlongValue;
                valueText = UnsignedText(info.UlongValue);
                break;
            case SpecialType::System_Single:
                value = NewValue(LiteralValue::Single);
                value->real = static_cast<double>(info.FloatValue);
                valueText = CurrentArena()->CopyText(FormatRealNet(static_cast<double>(info.FloatValue), true));
                break;
            case SpecialType::System_Double:
                value = NewValue(LiteralValue::Double);
                value->real = info.DoubleValue;
                valueText = CurrentArena()->CopyText(FormatRealNet(info.DoubleValue, false));
                break;
            case SpecialType::System_Decimal:
                value = NewValue(LiteralValue::Decimal);
                value->real = info.DecimalValue;
                valueText = _decimalValueText;
                break;
            default:
                // ExceptionUtilities.UnexpectedValue(info.ValueKind)
                CS_ASSERT(false);
                valueText = info.Text_;
                break;
            }
            token = SyntaxFactory::TokenWithValue(SyntaxKind::NumericLiteralToken, leadingNode, info.Text_, valueText,
                                                  value, trailingNode);
            break;
        }
        case CS_LEXER_FORM_INTERPOLATED:
            // we do not record a separate "value" for an interpolated string token, as it must be rescanned during parsing.
            token = SyntaxFactory::Literal(leadingNode, info.Text_, info.Kind, info.Text_, trailingNode);
            break;
        case CS_LEXER_FORM_STRING:
            token = SyntaxFactory::Literal(leadingNode, info.Text_, info.Kind, info.StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_CHARACTER: {
            LiteralValue *value = NewValue(LiteralValue::Char);
            value->bits = info.CharValue;
            Text valueText = CurrentArena()->CopyText(std::u16string(1, info.CharValue));
            token = SyntaxFactory::TokenWithValue(SyntaxKind::CharacterLiteralToken, leadingNode, info.Text_,
                                                  valueText, value, trailingNode);
            break;
        }
        case CS_LEXER_FORM_XML_NEWLINE:
            token = SyntaxFactory::XmlTextNewLine(leadingNode, info.Text_, info.StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_XML_TEXT:
            token = SyntaxFactory::XmlTextLiteral(leadingNode, info.Text_, info.StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_XML_ENTITY:
            token = SyntaxFactory::XmlEntity(leadingNode, info.Text_, info.StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_FIXED:
            token = SyntaxFactory::Token(leadingNode, info.Kind, trailingNode);
            break;
        case CS_LEXER_FORM_SOURCE:
            token = SyntaxFactory::Token(leadingNode, info.Kind, info.Text_, trailingNode);
            break;
        case CS_LEXER_FORM_BAD:
            token = SyntaxFactory::BadToken(leadingNode, info.Text_, trailingNode);
            break;
    }

    // DocumentationMode.Parse < Diagnose: errors are dropped inside documentation comments.
    if (!errors.empty() && !InDocumentationComment()) {
        token = WithDiagnosticsGreen(token, errors.data(), static_cast<int>(errors.size()));
    }

    return token;
}

void Lexer::ScanSyntaxToken(TokenInfo &info) {
    // Initialize for new token scan
    info.Kind = SyntaxKind::None;
    info.ContextualKind = SyntaxKind::None;
    info.Text_ = Text();
    info.HasText = false;

    const int start = TextWindow.Position();
    CsSyntaxKind fixed;
    const auto route = TextWindow.SyntaxToken(LexemeStartPosition, ModeIs(LexerMode::DebuggerSyntax), fixed);
    switch (route) {
        case CS_LEXER_TOKEN_FIXED:
            info.Kind = static_cast<SyntaxKind>(fixed);
            return;
        case CS_LEXER_TOKEN_LITERAL:
            ScanStringLiteral(info, /*inDirective:*/ false);
            return;
        case CS_LEXER_TOKEN_NUMBER:
            ScanNumericLiteral(info);
            return;
        case CS_LEXER_TOKEN_DOT:
            if (!ScanNumericLiteral(info)) {
                TextWindow.AdvanceChar();
                info.Kind = SyntaxKind::DotToken;
            }
            return;
        case CS_LEXER_TOKEN_AT:
            if (TryScanPrefixedString(info) || ScanIdentifierOrKeyword(info)) return;
            CS_ASSERT(TextWindow.PeekChar() == u'@');
            if (TextWindow.PeekChar(1) == u':') {
                // Consume a Razor HTML transition as a single token through the end of the line.
                info.Kind = SyntaxKind::RazorContentToken;
                AddError(TextWindow.Position() + 1, 1, ErrorCode::ERR_ExpectedVerbatimLiteral);
                ScanToEndOfLine();
                info.Text_ = GetNonInternedLexemeText();
            } else {
                ConsumeAtSignSequence();
                info.Text_ = GetInternedLexemeText();
                AddError(ErrorCode::ERR_ExpectedVerbatimLiteral);
            }
            info.HasText = true;
            return;
        case CS_LEXER_TOKEN_INTERPOLATED:
            ScanInterpolatedStringLiteral(info);
            return;
        case CS_LEXER_TOKEN_IDENTIFIER:
            ScanIdentifierOrKeyword(info);
            return;
        case CS_LEXER_TOKEN_END:
            if (_directives.HasUnfinishedIf()) AddError(ErrorCode::ERR_EndifDirectiveExpected);
            if (_directives.HasUnfinishedRegion()) AddError(ErrorCode::ERR_EndRegionDirectiveExpected);
            info.Kind = SyntaxKind::EndOfFileToken;
            return;
        case CS_LEXER_TOKEN_ESCAPE: {
            char16_t surrogate;
            if (SyntaxFacts::IsIdentifierStartCharacter(PeekCharOrUnicodeEscape(surrogate))) {
                ScanIdentifierOrKeyword(info);
                return;
            }
            std::optional<SyntaxDiagnosticInfo> error;
            NextCharOrUnicodeEscape(surrogate, error);
            AddError(error);
            break;
        }
        case CS_LEXER_TOKEN_INVALID:
            break;
    }

    const bool escaped = route == CS_LEXER_TOKEN_ESCAPE;
    const bool exhausted = TextWindow.RecoverUnexpected(escaped, _badTokenCount);
    info.Text_ = exhausted ? TextWindow.GetText(start) : GetInternedLexemeText();
    info.HasText = true;
    const Text message = escaped ? info.Text_ : Intern(FormatLiteralEscapeNonPrintable(info.Text_));
    AddError(ErrorCode::ERR_UnexpectedCharacter, {message});
}

bool Lexer::TryScanPrefixedString(TokenInfo &info) {
    switch (TextWindow.StringPrefix()) {
        case CS_LEXER_STRING_VERBATIM:
            ScanVerbatimStringLiteral(info);
            return true;
        case CS_LEXER_STRING_INTERPOLATED:
            ScanInterpolatedStringLiteral(info);
            return true;
        default:
            return false;
    }
}

// CheckFeatureAvailability(MessageID): every feature is available (LanguageVersion.Preview), so it never reports;
// its calls are dropped below.

bool Lexer::ScanNumericLiteral(TokenInfo &info) {
    int start = TextWindow.Position();
    info.Text_ = Text();
    info.HasText = false;
    info.ValueKind = SpecialType::None;
    _builder.clear();
    CsLexerNumber number;
    if (!TextWindow.ScanNumber(
            ModeIs(LexerMode::DebuggerSyntax), this,
            [](void *context, char16_t ch) { static_cast<Lexer *>(context)->_builder.push_back(ch); },
            [](void *context) {
                auto *lexer = static_cast<Lexer *>(context);
                lexer->AddError(lexer->MakeError(ErrorCode::ERR_InvalidReal));
            },
            number)) {
        return false;
    }

    if (number.debugger_identifier) {
        info.StringValue = info.Text_ = GetInternedLexemeText();
        info.HasStringValue = info.HasText = true;
        info.Kind = SyntaxKind::IdentifierToken;
        AddError(MakeError(ErrorCode::ERR_LegacyObjectIdSyntax));
        return true;
    }
    switch (number.kind) {
        case CS_LEXER_NUMBER_SINGLE: info.ValueKind = SpecialType::System_Single; break;
        case CS_LEXER_NUMBER_DOUBLE: info.ValueKind = SpecialType::System_Double; break;
        case CS_LEXER_NUMBER_DECIMAL: info.ValueKind = SpecialType::System_Decimal; break;
        default: break;
    }
    const bool isHex = number.hexadecimal;
    const bool isBinary = number.binary;
    const bool hasUSuffix = number.unsigned_suffix;
    const bool hasLSuffix = number.long_suffix;
    const bool underscoreInWrongPlace = number.misplaced_underscore;

    if (underscoreInWrongPlace) {
        int width = TextWindow.Position() - start;
        AddError(MakeError(start, width, ErrorCode::ERR_InvalidNumber));
    }

    info.Kind = SyntaxKind::NumericLiteralToken;
    info.Text_ = GetInternedLexemeText();
    info.HasText = true;
    std::u16string valueText = _builder;  // TextWindow.Intern(_builder)
    uint64_t val;
    switch (info.ValueKind) {
    case SpecialType::System_Single:
        info.FloatValue = GetValueSingle(valueText);
        break;
    case SpecialType::System_Double:
        info.DoubleValue = GetValueDouble(valueText);
        break;
    case SpecialType::System_Decimal: {
        int end = TextWindow.Position();
        info.DecimalValue = GetValueDecimal(valueText, start, end);
        break;
    }
    default:
        if (valueText.empty()) {
            if (!underscoreInWrongPlace) {
                AddError(MakeError(ErrorCode::ERR_InvalidNumber));
            }
            val = 0;  // safe default
        } else {
            val = GetValueUInt64(valueText, isHex, isBinary);
        }

        switch (cs_lexer_integer_kind(val, hasUSuffix, hasLSuffix)) {
            case CS_LEXER_INT32:
                info.ValueKind = SpecialType::System_Int32;
                info.IntValue = static_cast<int32_t>(val);
                break;
            case CS_LEXER_UINT32:
                info.ValueKind = SpecialType::System_UInt32;
                info.UintValue = static_cast<uint32_t>(val);
                break;
            case CS_LEXER_INT64:
                info.ValueKind = SpecialType::System_Int64;
                info.LongValue = static_cast<int64_t>(val);
                break;
            case CS_LEXER_UINT64:
                info.ValueKind = SpecialType::System_UInt64;
                info.UlongValue = val;
                break;
        }

        break;
    }

    return true;
}

// used in directives
int32_t Lexer::GetValueInt32(Text text, bool isHex) {
    // Int32.TryParse(text, isHex ? AllowHexSpecifier : None, Invariant): digits only here.
    int32_t result = 0;
    uint64_t wide = 0;
    bool ok = cs_lexer_parse_uint64({text.data(), text.size()}, isHex, false, &wide);
    if (ok) {
        if (isHex) {
            ok = wide <= std::numeric_limits<uint32_t>::max();
            if (ok) result = static_cast<int32_t>(static_cast<uint32_t>(wide));
        } else {
            ok = wide <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
            if (ok) result = static_cast<int32_t>(wide);
        }
    }
    if (!ok) {
        // we've already lexed the literal, so the error must be from overflow
        result = 0;
        AddError(MakeError(ErrorCode::ERR_IntOverflow));
    }

    return result;
}

// used for all non-directive integer literals (cast to desired type afterward)
uint64_t Lexer::GetValueUInt64(Text text, bool isHex, bool isBinary) {
    uint64_t result;
    if (!cs_lexer_parse_uint64({text.data(), text.size()}, isHex, isBinary, &result)) {
        AddError(MakeError(ErrorCode::ERR_IntOverflow));
    }

    return result;
}

// RealParser.TryParseDouble / TryParseFloat: correctly rounded (IEEE round-to-nearest-even); fail only on
// overflow (the result is then infinity). std::from_chars is locale-independent and correctly rounded too.
double Lexer::GetValueDouble(const std::u16string &text) {
    std::string s = ToAscii(text);
    double result = 0;
    std::from_chars_result r = std::from_chars(s.data(), s.data() + s.size(), result, std::chars_format::general);
    bool overflow = false;
    if (r.ec == std::errc::result_out_of_range) {
        if (cs_lexer_huge_magnitude(s.data(), s.size())) {
            overflow = true;
            result = std::numeric_limits<double>::infinity();
        } else {
            result = 0;
        }
    }
    if (overflow) {
        // we've already lexed the literal, so the error must be from overflow
        AddError(MakeError(ErrorCode::ERR_FloatOverflow, {u"double"}));
    }

    return result;
}

float Lexer::GetValueSingle(const std::u16string &text) {
    std::string s = ToAscii(text);
    float result = 0;
    std::from_chars_result r = std::from_chars(s.data(), s.data() + s.size(), result, std::chars_format::general);
    bool overflow = false;
    if (r.ec == std::errc::result_out_of_range) {
        if (cs_lexer_huge_magnitude(s.data(), s.size())) {
            overflow = true;
            result = std::numeric_limits<float>::infinity();
        } else {
            result = 0;
        }
    }
    if (overflow) {
        // we've already lexed the literal, so the error must be from overflow
        AddError(MakeError(ErrorCode::ERR_FloatOverflow, {u"float"}));
    }

    return result;
}

double Lexer::GetValueDecimal(const std::u16string &text, int start, int end) {
    // Use decimal.TryParse to parse value (see Lexer.cs for how it differs from Dev11).
    uint32_t hi = 0;
    uint64_t lo = 0;
    int scale = 0;
    const std::string ascii = ToAscii(text);
    if (!cs_lexer_parse_decimal(ascii.data(), ascii.size(), &hi, &lo, &scale)) {
        // we've already lexed the literal, so the error must be from overflow
        AddError(MakeError(start, end - start, ErrorCode::ERR_FloatOverflow, {u"decimal"}));
        hi = 0;
        lo = 0;
        scale = 0;
    }

    _decimalValueText = Intern(FormatDecimalNet(hi, lo, scale));
    return DecimalToDouble(hi, lo, scale);
}

void Lexer::ResetIdentBuffer() {
    _identLen = 0;
    _identBuffer.clear();
}

void Lexer::AddIdentChar(char16_t ch) {
    if (_identLen >= static_cast<int>(_identBuffer.size())) {
        GrowIdentBuffer();
    }

    _identBuffer[static_cast<size_t>(_identLen++)] = ch;
}

void Lexer::GrowIdentBuffer() { _identBuffer.resize(_identBuffer.empty() ? 32 : _identBuffer.size() * 2); }

bool Lexer::ScanIdentifier(TokenInfo &info) {
    return ScanIdentifier_FastPath(info) ||
           (InXmlCrefOrNameAttributeValue() ? ScanIdentifier_CrefSlowPath(info) : ScanIdentifier_SlowPath(info));
}

// Implements a faster identifier lexer for the common case in the language where:
//
//   a) identifiers are not verbatim
//   b) identifiers don't contain unicode characters
//   c) identifiers don't contain unicode escapes
//
// (Roslyn's window span ends where its character window does; here it is the rest of the text. Either way,
// running off its end falls back to the slow path, which scans the same identifier.)
//
// Note: it is critical that this method must only be called from a
// code path that checked for IsIdentifierStartChar or '@' first.
bool Lexer::ScanIdentifier_FastPath(TokenInfo &info) {
    if ((_mode & LexerMode::MaskLexMode) == LexerMode::DebuggerSyntax) {
        // Debugger syntax is wonky.  Can't use the fast path for it.
        return false;
    }

    const int start = TextWindow.Position();
    if (!TextWindow.ScanAsciiIdentifier(InXmlCrefOrNameAttributeValue())) return false;
    info.Text_ = info.StringValue = TextWindow.GetText(start);
    info.HasText = info.HasStringValue = true;
    info.IsVerbatim = false;
    return true;
}

bool Lexer::ScanIdentifier_SlowPath(TokenInfo &info) {
    int start = TextWindow.Position();
    ResetIdentBuffer();

    static const CsLexerIdentifierOps ops{
        [](void *context) { return static_cast<Lexer *>(context)->IsUnicodeEscape(); },
        [](void *context, char16_t *surrogate) { return static_cast<Lexer *>(context)->PeekUnicodeEscape(*surrogate); },
        [](void *context) {
            auto *lexer = static_cast<Lexer *>(context);
            char16_t surrogate;
            std::optional<SyntaxDiagnosticInfo> error;
            lexer->NextCharOrUnicodeEscape(surrogate, error);
            lexer->AddError(error);
        },
        [](void *context, char16_t ch) { static_cast<Lexer *>(context)->AddIdentChar(ch); },
    };
    CsLexerIdentifier identifier;
    TextWindow.ScanIdentifier(ModeIs(LexerMode::DebuggerSyntax), ops, this, identifier);
    info.IsVerbatim = identifier.at_count > 0;
    if (identifier.escaped) info.HasIdentifierEscapeSequence = true;

    const int width = CurrentLexemeWidth();
    if (_identLen > 0) {
        info.Text_ = GetInternedLexemeText();
        info.HasText = true;

        // id buffer is identical to width in input
        if (_identLen == width) {
            info.StringValue = info.Text_;
        } else {
            info.StringValue = Intern(_identBuffer.substr(0, static_cast<size_t>(_identLen)));
        }
        info.HasStringValue = true;

        if (identifier.object_address) {
            // @0x[hexdigit]+
            const int objectAddressOffset = 2;
            std::u16string valueText = _identBuffer.substr(static_cast<size_t>(objectAddressOffset),
                                                           static_cast<size_t>(_identLen - objectAddressOffset));
            if (!cs_lexer_valid_object_address({valueText.data(), valueText.size()})) goto Fail;
            // Parse hex value to check for overflow.
            GetValueUInt64(valueText, /*isHex:*/ true, /*isBinary:*/ false);
        }

        if (identifier.at_count >= 2) {
            AddError(start, identifier.at_count, ErrorCode::ERR_IllegalAtSequence);
        }

        return true;
    }

Fail:
    info.Text_ = Text();
    info.HasText = false;
    info.StringValue = Text();
    info.HasStringValue = false;
    TextWindow.Reset(start);
    return false;
}

/// This method is essentially the same as ScanIdentifier_SlowPath,
/// except that it can handle XML entities.  Since ScanIdentifier
/// is hot code and since this method does extra work, it seem
/// worthwhile to separate it from the common case.
bool Lexer::ScanIdentifier_CrefSlowPath(TokenInfo &info) {
    CS_ASSERT(InXmlCrefOrNameAttributeValue());

    int start = TextWindow.Position();
    ResetIdentBuffer();

    if (AdvanceIfMatches(u'@')) {
        // In xml name attribute values, the '@' is part of the value text of the identifier
        // (to match dev11).
        if (InXmlNameAttributeValue()) {
            AddIdentChar(u'@');
        } else {
            info.IsVerbatim = true;
        }
    }

    static const CsLexerCrefIdentifierOps ops{
        [](void *context, char16_t *ch, char16_t *surrogate) {
            return static_cast<Lexer *>(context)->TryScanXmlEntity(*ch, *surrogate);
        },
        [](void *context, char16_t *surrogate) {
            auto *lexer = static_cast<Lexer *>(context);
            std::optional<SyntaxDiagnosticInfo> error;
            const char16_t decoded = lexer->NextUnicodeEscape(*surrogate, error);
            lexer->AddCrefError(error);
            return decoded;
        },
        [](void *context, char16_t ch) { static_cast<Lexer *>(context)->AddIdentChar(ch); },
    };
    if (TextWindow.ScanCrefIdentifier(_identLen == 0, ops, this)) info.HasIdentifierEscapeSequence = true;

    if (_identLen > 0) {
        // NOTE: If we don't intern the string value, then we won't get a hit
        // in the keyword dictionary!  (It searches for a key using identity.)
        // The text does not have to be interned (and probably shouldn't be
        // if it contains entities (else-case).

        int width = CurrentLexemeWidth();  // exact size of input characters

        // id buffer is identical to width in input
        if (_identLen == width) {
            info.StringValue = GetInternedLexemeText();
            info.Text_ = info.StringValue;
        } else {
            info.StringValue = Intern(_identBuffer.substr(0, static_cast<size_t>(_identLen)));
            info.Text_ = GetNonInternedLexemeText();
        }
        info.HasStringValue = info.HasText = true;

        return true;
    } else {
        info.Text_ = Text();
        info.HasText = false;
        info.StringValue = Text();
        info.HasStringValue = false;
        TextWindow.Reset(start);
        return false;
    }
}

bool Lexer::ScanIdentifierOrKeyword(TokenInfo &info) {
    info.ContextualKind = SyntaxKind::None;
    if (!ScanIdentifier(info)) {
        info.Kind = SyntaxKind::None;
        return false;
    }

    CS_ASSERT(info.HasText);
    CsSyntaxKind contextual;
    const CsSyntaxKind kind = cs_lexer_identifier_kind(
        {info.Text_.data(), info.Text_.size()}, ModeIs(LexerMode::Directive),
        info.IsVerbatim || info.HasIdentifierEscapeSequence, &contextual);
    info.Kind = static_cast<SyntaxKind>(kind);
    info.ContextualKind = static_cast<SyntaxKind>(contextual);
    return true;
}

void Lexer::LexSyntaxTrivia(bool isFollowingToken, bool isTrailing, SyntaxListBuilder &triviaList) {
    struct State {
        Lexer *lexer;
        bool followingToken;
        SyntaxListBuilder &list;
    } frame{this, isFollowingToken, triviaList};
    static const CsLexerTriviaOps ops{
        [](void *context) { static_cast<State *>(context)->lexer->Start(); },
        [](void *context, CsLexerSyntaxTrivia trivia) {
            auto &state = *static_cast<State *>(context);
            auto *lexer = state.lexer;
            auto &list = state.list;
            switch (trivia) {
                case CS_LEXER_SYNTAX_SPACE:
                    lexer->AddTrivia(lexer->ScanWhitespace(), list);
                    break;
                case CS_LEXER_SYNTAX_NEWLINE: {
                    GreenNode *line = lexer->ScanEndOfLine();
                    CS_ASSERT(line != nullptr);
                    lexer->AddTrivia(line, list);
                    break;
                }
                case CS_LEXER_SYNTAX_LINE_COMMENT:
                    lexer->ScanToEndOfLine();
                    lexer->AddTrivia(SyntaxFactory::Comment(lexer->GetNonInternedLexemeText()), list);
                    break;
                case CS_LEXER_SYNTAX_RAZOR_COMMENT:
                case CS_LEXER_SYNTAX_BLOCK_COMMENT: {
                    const bool razor = trivia == CS_LEXER_SYNTAX_RAZOR_COMMENT;
                    if (razor) {
                        lexer->AddError(lexer->TextWindow.Position(), 1, ErrorCode::ERR_UnexpectedCharacter, {u"@"});
                    }
                    bool terminated;
                    lexer->ScanMultiLineComment(terminated, razor ? u'@' : u'/');
                    if (!terminated) lexer->AddError(ErrorCode::ERR_OpenEndedComment);
                    lexer->AddTrivia(SyntaxFactory::Comment(lexer->GetNonInternedLexemeText()), list);
                    break;
                }
                case CS_LEXER_SYNTAX_LINE_DOC:
                case CS_LEXER_SYNTAX_BLOCK_DOC: {
                    const auto style = trivia == CS_LEXER_SYNTAX_LINE_DOC ? XmlDocCommentStyle::SingleLine
                                                                       : XmlDocCommentStyle::Delimited;
                    lexer->AddTrivia(lexer->LexXmlDocComment(style), list);
                    break;
                }
                case CS_LEXER_SYNTAX_DIRECTIVE:
                    lexer->LexDirectiveAndExcludedTrivia(state.followingToken, list);
                    break;
                case CS_LEXER_SYNTAX_MISPLACED_DIRECTIVE: {
                    const int start = lexer->TextWindow.Position();
                    lexer->ParseDirective(false, false, false);
                    const Text text = lexer->TextWindow.GetText(start);
                    SyntaxDiagnosticInfo error;
                    error.offset = 0;
                    error.width = 1;
                    error.code = ErrorCode::ERR_BadDirectivePlacement;
                    GreenNode *token = WithDiagnosticsGreen(SyntaxFactory::BadToken(nullptr, text, nullptr), &error, 1);
                    lexer->AddTrivia(SyntaxFactory::SkippedTokensTrivia(token), list);
                    break;
                }
                case CS_LEXER_SYNTAX_CONFLICT:
                    lexer->LexConflictMarkerTrivia(list);
                    break;
            }
        },
    };
    TextWindow.ScanSyntaxTrivia(isTrailing, _allowPreprocessorDirectives, SuppressDocumentationCommentParse(), ops,
                                &frame);
}

void Lexer::LexConflictMarkerTrivia(SyntaxListBuilder &triviaList) {
    Start();

    AddError(TextWindow.Position(), CS_LEXER_CONFLICT_MARKER_WIDTH, ErrorCode::ERR_Merge_conflict_marker_encountered);

    char16_t startCh = TextWindow.PeekChar();

    // First create a trivia from the start of this merge conflict marker to the
    // end of line/file (whichever comes first).
    LexConflictMarkerHeader(triviaList);

    // Now add the newlines as the next trivia.
    LexConflictMarkerEndOfLine(triviaList);

    // Now, if it was an ||||||| or ======= marker, then also created a DisabledText trivia for
    // the contents of the file after it, up until the next >>>>>>> marker we see.
    if (startCh == u'|' || startCh == u'=') {
        LexConflictMarkerDisabledText(startCh == u'=', triviaList);
    }
}

SyntaxListBuilder Lexer::LexConflictMarkerDisabledText(bool atSecondMiddleMarker, SyntaxListBuilder &triviaList) {
    // Consume everything from the end of the current mid-conflict marker to the start of the next
    // end-conflict marker
    Start();

    const bool hitNextMarker = TextWindow.ScanConflictBody(atSecondMiddleMarker);

    if (CurrentLexemeWidth() > 0) {
        AddTrivia(SyntaxFactory::DisabledText(GetNonInternedLexemeText()), triviaList);
    }

    if (hitNextMarker) {
        LexConflictMarkerTrivia(triviaList);
    }

    return triviaList;
}

void Lexer::LexConflictMarkerEndOfLine(SyntaxListBuilder &triviaList) {
    Start();
    TextWindow.ScanNewLines();

    if (CurrentLexemeWidth() > 0) {
        AddTrivia(SyntaxFactory::EndOfLine(GetNonInternedLexemeText()), triviaList);
    }
}

void Lexer::LexConflictMarkerHeader(SyntaxListBuilder &triviaList) {
    TextWindow.ScanLine(true);

    AddTrivia(SyntaxFactory::ConflictMarker(GetNonInternedLexemeText()), triviaList);
}

void Lexer::AddTrivia(GreenNode *trivia, SyntaxListBuilder &list) {
    if (HasErrors()) {
        trivia = WithDiagnosticsGreen(trivia, _errors.data(), static_cast<int>(_errors.size()));
    }

    if (list.IsNull()) {
        list = SyntaxListBuilder::Create();
    }

    list.Add(trivia);
}

void Lexer::ScanMultiLineComment(bool &isTerminated, char16_t delimiter) {
    CS_ASSERT(delimiter == u'/' || delimiter == u'@');
    CS_ASSERT(TextWindow.PeekChar() == delimiter && TextWindow.PeekChar(1) == u'*');
    isTerminated = TextWindow.ScanBlockComment(delimiter);
}

void Lexer::ScanToEndOfLine() {
    TextWindow.ScanLine(false);
}

/// Scans a new-line sequence (either a single new-line character or a CR-LF combo).
GreenNode *Lexer::ScanEndOfLine() {
    const int start = TextWindow.Position();
    const char16_t ch = TextWindow.PeekChar();
    const int width = TextWindow.ScanNewLine();
    if (width == 0) return nullptr;
    if (ch == u'\r') return SyntaxFactory::EndOfLine(width == 2 ? u"\r\n" : u"\r");
    if (ch == u'\n') return SyntaxFactory::EndOfLine(u"\n");
    return SyntaxFactory::EndOfLine(TextWindow.GetText(start, width));
}

/// Scans all of the whitespace (not new-lines) into a trivia node until it runs out.
GreenNode *Lexer::ScanWhitespace() {
    CS_ASSERT(SyntaxFacts::IsWhitespace(TextWindow.PeekChar()));

    const bool onlySpaces = TextWindow.ScanWhitespace();

    CS_ASSERT(CurrentLexemeWidth() > 0);

    if (CurrentLexemeWidth() == 1 && onlySpaces) {
        return SyntaxFactory::Space;
    } else {
        // (LexerCache.LookupWhitespaceTrivia only shares identical trivia.)
        return SyntaxFactory::Whitespace(GetInternedLexemeText());
    }
}

void Lexer::LexDirectiveAndExcludedTrivia(bool isFollowingToken, SyntaxListBuilder &triviaList) {
    struct State {
        Lexer *lexer;
        SyntaxListBuilder &list;
    } frame{this, triviaList};
    static const CsDirectiveTriviaOps ops{
        [](void *context, bool active, bool endActive, bool followingToken, CsDirectiveRecord *result) {
            auto &state = *static_cast<State *>(context);
            GreenNode *directive = state.lexer->LexSingleDirective(active, endActive, followingToken, state.list);
            *result = {static_cast<CsSyntaxKind>(directive->kind), {}, BranchTaken(directive)};
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            bool hasDirective;
            GreenNode *text = state.lexer->LexDisabledText(hasDirective);
            if (text) state.lexer->AddTrivia(text, state.list);
            return hasDirective;
        },
    };
    cs_directive_lex_trivia(&ops, &frame, isFollowingToken);
}

GreenNode *Lexer::LexSingleDirective(bool isActive, bool endIsActive, bool isFollowingToken,
                                     SyntaxListBuilder &triviaList) {
    if (SyntaxFacts::IsWhitespace(TextWindow.PeekChar())) {
        Start();
        AddTrivia(ScanWhitespace(), triviaList);
    }

    GreenNode *directive = ParseDirective(isActive, endIsActive, isFollowingToken);

    AddTrivia(directive, triviaList);
    _directives = ApplyDirectives(directive, _directives);
    return directive;
}

GreenNode *Lexer::ParseDirective(bool isActive, bool endIsActive, bool isFollowingToken) {
    LexerMode saveMode = _mode;

    if (!_directiveParser) _directiveParser = std::make_unique<DirectiveParser>(this);
    _directiveParser->ReInitialize(_directives);

    GreenNode *directive = _directiveParser->ParseDirective(isActive, endIsActive, isFollowingToken);

    _mode = saveMode;
    return directive;
}

// consume text up to the next directive
GreenNode *Lexer::LexDisabledText(bool &followedByDirective) {
    Start();

    followedByDirective = TextWindow.ScanDisabled(_allowPreprocessorDirectives);
    return CurrentLexemeWidth() > 0 ? SyntaxFactory::DisabledText(GetNonInternedLexemeText()) : nullptr;
}

std::optional<Text> Lexer::LexOptionalPreprocessingMessage() {
    int start = TextWindow.Position();
    ScanToEndOfLine();
    if (TextWindow.Position() == start) return std::nullopt;
    return TextWindow.GetText(start);
}

GreenNode *Lexer::LexEndOfDirectiveAfterOptionalPreprocessingMessage(GreenNode *leading) {
    // now try to consume the EOL if there.
    SyntaxListBuilder directiveTriviaCache = _directiveTriviaCache;
    if (!directiveTriviaCache.IsNull()) directiveTriviaCache.Clear();
    _directiveTriviaCache = SyntaxListBuilder();

    LexDirectiveTrailingTrivia(/*includeEndOfLine:*/ true, directiveTriviaCache);
    GreenNode *trailing = directiveTriviaCache.ToList();
    _directiveTriviaCache = directiveTriviaCache;

    GreenNode *endOfDirective = SyntaxFactory::Token(leading, SyntaxKind::EndOfDirectiveToken, trailing);

    return endOfDirective;
}

GreenNode *Lexer::LexEndOfDirectiveWithOptionalPreprocessingMessage() {
    std::optional<Text> message = LexOptionalPreprocessingMessage();
    GreenNode *leading = message ? SyntaxFactory::PreprocessingMessage(*message) : nullptr;

    return LexEndOfDirectiveAfterOptionalPreprocessingMessage(leading);
}

GreenNode *Lexer::LexEndOfDirectiveWithOptionalContent(GreenNode *&content) {
    std::optional<Text> message = LexOptionalPreprocessingMessage();
    // SyntaxToken.StringLiteral(message): a StringLiteralToken whose text and value are the message.
    content = message ? SyntaxFactory::Literal(nullptr, *message, SyntaxKind::StringLiteralToken, *message, nullptr)
                      : nullptr;
    return LexEndOfDirectiveAfterOptionalPreprocessingMessage(nullptr);
}

bool Lexer::ScanDirectiveToken(TokenInfo &info) {
    const auto kind = static_cast<SyntaxKind>(TextWindow.ScanDirectiveToken());
    switch (kind) {
        case SyntaxKind::NumericLiteralToken:
            info.Kind = kind;
            info.Text_ = GetInternedLexemeText();
            info.HasText = true;
            info.ValueKind = SpecialType::System_Int32;
            info.IntValue = GetValueInt32(info.Text_, false);
            break;
        case SyntaxKind::StringLiteralToken:
            ScanStringLiteral(info, /*inDirective:*/ true);
            break;
        case SyntaxKind::None: {
            char16_t character = TextWindow.PeekChar();
            const bool escaped = character == u'\\';
            char16_t surrogate;
            if (escaped) character = PeekCharOrUnicodeEscape(surrogate);
            if (SyntaxFacts::IsIdentifierStartCharacter(character)) {
                ScanIdentifierOrKeyword(info);
                break;
            }
            if (escaped) {
                std::optional<SyntaxDiagnosticInfo> error;
                NextCharOrUnicodeEscape(surrogate, error);
                AddError(error);
            } else {
                TextWindow.AdvanceChar();
            }
            info.Kind = SyntaxKind::None;
            info.Text_ = GetInternedLexemeText();
            info.HasText = true;
            break;
        }
        default:
            info.Kind = kind;
            break;
    }

    CS_ASSERT(info.Kind != SyntaxKind::None || info.HasText);
    return info.Kind != SyntaxKind::None;
}

void Lexer::LexDirectiveTrailingTrivia(bool includeEndOfLine, SyntaxListBuilder &trivia) {
    struct State {
        Lexer *lexer;
        SyntaxListBuilder &list;
        GreenNode *node;
    } frame{this, trivia, nullptr};
    TextWindow.ScanDirectiveTrivia(
        includeEndOfLine, &frame,
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.node = state.lexer->LexDirectiveTrivia();
            if (!state.node) return CS_LEXER_TRIVIA_NONE;
            if (state.node->kind == SyntaxKind::EndOfLineTrivia) return CS_LEXER_TRIVIA_NEWLINE;
            return CS_LEXER_TRIVIA_COMMENT;
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.lexer->AddTrivia(state.node, state.list);
        });
}

GreenNode *Lexer::LexDirectiveTrivia() {
    Start();
    switch (TextWindow.DirectiveTrivia()) {
        case CS_LEXER_TRIVIA_COMMENT:
            ScanToEndOfLine();
            return SyntaxFactory::Comment(GetNonInternedLexemeText());
        case CS_LEXER_TRIVIA_NEWLINE:
            return ScanEndOfLine();
        case CS_LEXER_TRIVIA_SPACE:
            return ScanWhitespace();
        default:
            return nullptr;
    }
}

}  // namespace csharp
