// mep's C# lexer, part 2: XML documentation comments, cref / name attribute values and unicode escapes.
// A translation of Roslyn's src/Compilers/CSharp/Portable/Parser/Lexer.cs from LexXmlDocComment to the end
// (MIT, (c) .NET Foundation and Contributors; see csharp_syntax.h for the commit). Same method order as the C#.

#include <algorithm>
#include <string>

#include "csharp_parser_internal.h"

namespace csharp {

namespace {

using XmlParseErrorCode = DocumentationCommentParser::XmlParseErrorCode;

int Xml(XmlParseErrorCode code) { return static_cast<int>(code); }

const char16_t *XmlParseErrorCodeName(int code) {
    static const char16_t *const kNames[] = {
        u"XML_RefUndefinedEntity_1", u"XML_InvalidCharEntity",       u"XML_InvalidUnicodeChar",
        u"XML_InvalidWhitespace",    u"XML_MissingEqualsAttribute",  u"XML_StringLiteralNoStartQuote",
        u"XML_StringLiteralNoEndQuote", u"XML_StringLiteralNonAsciiQuote", u"XML_LessThanInAttributeValue",
        u"XML_IncorrectComment",     u"XML_ElementTypeMatch",        u"XML_DuplicateAttribute",
        u"XML_WhitespaceMissing",    u"XML_EndTagNotExpected",       u"XML_CDataEndTagNotAllowed",
        u"XML_ExpectedIdentifier",   u"XML_ExpectedEndOfTag",        u"XML_InvalidToken",
        u"XML_ExpectedEndOfXml",     u"XML_EndTagExpected",
    };
    return code >= 0 && code < static_cast<int>(sizeof(kNames) / sizeof(kNames[0])) ? kNames[code] : u"XML_?";
}

/** @brief A one-character string in the arena (C# `ch.ToString()`). */
Text CharText(char16_t ch) { return CurrentArena()->CopyText(std::u16string(1, ch)); }

}  // namespace

// AbstractLexer.AddError(XmlParseErrorCode code, params object[] args): Roslyn makes an XmlSyntaxDiagnosticInfo(0, 0,
// code, args), reported as WRN_XMLParseError with the XML message. These are only ever produced while lexing a
// documentation comment, where Create() drops the token's errors (DocumentationMode.Parse), so they never reach a
// tree. They are still recorded (as WRN_XMLParseError, offset 0 width 0, the XmlParseErrorCode's name as the first
// argument) so that HasErrors / GetErrors behave as in Roslyn.
void Lexer::AddXmlError(int xmlParseErrorCode, std::initializer_list<Text> args) {
    SyntaxDiagnosticInfo d;
    d.offset = 0;
    d.width = 0;
    d.code = ErrorCode::WRN_XMLParseError;
    d.SetArg(d.arg_count++, Text(XmlParseErrorCodeName(xmlParseErrorCode)));
    for (Text a : args) {
        if (d.arg_count < 4) d.SetArg(d.arg_count++, a);
    }
    AddError(d);
}

GreenNode *Lexer::LexXmlDocComment(XmlDocCommentStyle style) {
    LexerMode saveMode = _mode;

    if (!_xmlParser) _xmlParser = std::make_unique<DocumentationCommentParser>(this);
    _xmlParser->ReInitialize(style == XmlDocCommentStyle::SingleLine ? LexerMode::XmlDocCommentStyleSingleLine
                                                                     : LexerMode::XmlDocCommentStyleDelimited);

    bool isTerminated = false;
    GreenNode *docComment = _xmlParser->ParseDocumentationComment(isTerminated);

    // We better have finished with the whole comment. There should be error
    // code in the implementation of ParseXmlDocComment that ensures this.
    CS_ASSERT(LocationIs(XmlDocCommentLocation::End) || TextWindow.PeekChar() == SlidingTextWindow::InvalidCharacter);

    _mode = saveMode;

    if (!isTerminated) {
        // The comment didn't end.  Report an error at the start point.
        // NOTE: report this error even if the DocumentationMode is less than diagnose - the comment
        // would be malformed as a non-doc comment as well.
        AddError(LexemeStartPosition, CurrentLexemeWidth(), ErrorCode::ERR_OpenEndedComment);
    }

    return docComment;
}

/// Lexer entry point for LexMode.XmlDocComment
GreenNode *Lexer::LexXmlToken() {
    TokenInfo xmlTokenInfo{};

    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTrivia(leading);

    Start();
    ScanXmlToken(xmlTokenInfo);
    std::vector<SyntaxDiagnosticInfo> errors = GetErrors();

    return Create(xmlTokenInfo, leading.ToList(), nullptr, errors);
}

void Lexer::ScanXmlToken(TokenInfo &info, CsLexerXmlTextMode mode, char16_t quote) {
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Start));
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Exterior));
    const int start = TextWindow.Position();
    CsLexerXmlToken token;
    TextWindow.ScanXmlToken(mode, LocationIs(XmlDocCommentLocation::End), StyleIs(XmlDocCommentStyle::Delimited),
                            quote, token);
    info.Kind = static_cast<SyntaxKind>(token.kind);

    if (info.Kind == SyntaxKind::XmlEntityLiteralToken) {
        ScanXmlEntity(info);
    } else if (info.Kind == SyntaxKind::XmlTextLiteralNewLineToken) {
        ScanXmlTextLiteralNewLineToken(info);
    } else if (info.Kind == SyntaxKind::IdentifierToken) {
        info.StringValue = info.Text_ = TextWindow.GetText(start);
        info.HasStringValue = info.HasText = true;
    } else if (info.Kind == SyntaxKind::XmlTextLiteralToken || token.invalid_text) {
        info.StringValue = info.Text_ = GetNonInternedLexemeText();
        info.HasStringValue = info.HasText = true;
        if (token.unexpected_cdata_end) AddXmlError(Xml(XmlParseErrorCode::XML_CDataEndTagNotAllowed));
    }
    CS_ASSERT(info.Kind != SyntaxKind::None || info.HasText);
}

void Lexer::ScanXmlTextLiteralNewLineToken(TokenInfo &info) {
    ScanEndOfLine();
    info.StringValue = info.Text_ = GetNonInternedLexemeText();
    info.HasStringValue = info.HasText = true;
    info.Kind = SyntaxKind::XmlTextLiteralNewLineToken;
    MutateLocation(XmlDocCommentLocation::Exterior);
}

void Lexer::ScanXmlEntity(TokenInfo &info) {
    CS_ASSERT(TextWindow.PeekChar() == u'&');
    _builder.clear();
    CsLexerXmlEntity entity;
    TextWindow.ScanXmlEntity(entity);

    info.Text_ = GetInternedLexemeText();
    info.HasText = true;
    info.StringValue = entity.length ? Intern(std::u16string(entity.decoded, entity.length)) : info.Text_;
    info.HasStringValue = true;

    switch (entity.issue) {
        case CS_LEXER_ENTITY_UNKNOWN:
            AddXmlError(Xml(XmlParseErrorCode::XML_RefUndefinedEntity_1), {Intern(std::u16string(entity.name.data, entity.name.length))});
            break;
        case CS_LEXER_ENTITY_INVALID_NUMERIC: AddXmlError(Xml(XmlParseErrorCode::XML_InvalidCharEntity)); break;
        case CS_LEXER_ENTITY_INVALID_UNICODE: AddXmlError(Xml(XmlParseErrorCode::XML_InvalidUnicodeChar)); break;
        case CS_LEXER_ENTITY_SPACE: AddXmlError(Xml(XmlParseErrorCode::XML_InvalidWhitespace)); break;
        case CS_LEXER_ENTITY_INVALID_TOKEN:
            AddXmlError(Xml(XmlParseErrorCode::XML_InvalidToken), {CharText(entity.argument)});
            break;
        case CS_LEXER_ENTITY_OK: break;
    }
}

/// Lexer entry point for LexMode.XmlElementTag
GreenNode *Lexer::LexXmlElementTagToken() {
    TokenInfo tagInfo{};

    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTriviaWithWhitespace(leading);

    Start();
    ScanXmlToken(tagInfo, CS_LEXER_XML_TAG);
    std::vector<SyntaxDiagnosticInfo> errors = GetErrors();

    // PERF: De-dupe common XML element tags
    if (errors.empty() && tagInfo.ContextualKind == SyntaxKind::None && tagInfo.Kind == SyntaxKind::IdentifierToken) {
        GreenNode *token = DocumentationCommentParser::DocumentationCommentXmlTokens::LookupToken(tagInfo.Text_, leading);
        if (token != nullptr) {
            return token;
        }
    }

    return Create(tagInfo, leading.ToList(), nullptr, errors);
}

/// Lexer entry point for LexMode.XmlAttributeText
GreenNode *Lexer::LexXmlAttributeTextToken() {
    TokenInfo info{};

    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTrivia(leading);

    Start();
    ScanXmlToken(info, CS_LEXER_XML_ATTRIBUTE, ModeIs(LexerMode::XmlAttributeTextDoubleQuote) ? u'"' : u'\'');
    std::vector<SyntaxDiagnosticInfo> errors = GetErrors();

    return Create(info, leading.ToList(), nullptr, errors);
}

GreenNode *Lexer::LexXmlCharacter() {
    TokenInfo info{};

    // TODO: Dev11 allows C# comments and newlines in cref trivia (DevDiv #530523).
    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTriviaWithWhitespace(leading);

    Start();
    ScanXmlCharacter(info);
    std::vector<SyntaxDiagnosticInfo> errors = GetErrors();

    return Create(info, leading.ToList(), nullptr, errors);
}

/// Scan a single XML character (or entity).  Assumes that leading trivia has already
/// been consumed.
bool Lexer::ScanXmlCharacter(TokenInfo &info) {
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Start));
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Exterior));

    char16_t character;
    info.Kind = static_cast<SyntaxKind>(TextWindow.ScanXmlCharacter(LocationIs(XmlDocCommentLocation::End), character));
    if (info.Kind == SyntaxKind::XmlEntityLiteralToken) {
        ScanXmlEntity(info);
    } else if (info.Kind == SyntaxKind::XmlTextLiteralToken) {
        info.Text_ = info.StringValue = CharText(character);
        info.HasText = info.HasStringValue = true;
    }

    return true;
}

/// Lexer entry point for LexerMode.XmlCrefQuote, LexerMode.XmlCrefDoubleQuote,
/// LexerMode.XmlNameQuote, and LexerMode.XmlNameDoubleQuote.
GreenNode *Lexer::LexXmlCrefOrNameToken() {
    TokenInfo info{};

    // TODO: Dev11 allows C# comments and newlines in cref trivia (DevDiv #530523).
    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTriviaWithWhitespace(leading);

    Start();
    ScanXmlCrefToken(info);
    std::vector<SyntaxDiagnosticInfo> errors = GetErrors();

    return Create(info, leading.ToList(), nullptr, errors);
}

/// Scan a single cref attribute token.  Assumes that leading trivia has already
/// been consumed.
///
/// Within this method, characters that are not XML meta-characters can be seamlessly
/// replaced with the corresponding XML entities.
bool Lexer::ScanXmlCrefToken(TokenInfo &info) {
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Start));
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Exterior));

    const char16_t quote = ModeIs(LexerMode::XmlCrefDoubleQuote) || ModeIs(LexerMode::XmlNameDoubleQuote)
                               ? u'"' : u'\'';
    CsLexerCrefToken token;
    TextWindow.ScanCrefToken(LocationIs(XmlDocCommentLocation::End), quote, token);
    info.Kind = static_cast<SyntaxKind>(token.kind);

    if (token.literal_less_than) {
        info.Text_ = GetNonInternedLexemeText();
        info.HasText = true;
        AddXmlError(Xml(XmlParseErrorCode::XML_LessThanInAttributeValue), {info.Text_});
        return true;
    }
    if (info.Kind == SyntaxKind::XmlEntityLiteralToken) {
        ScanXmlEntity(info);
        return true;
    }
    if (info.Kind == SyntaxKind::XmlTextLiteralNewLineToken) {
        ScanXmlTextLiteralNewLineToken(info);
        return true;
    }
    if (token.extra_dot) AddCrefError(ErrorCode::ERR_UnexpectedCharacter, {u"."});
    if (info.Kind != SyntaxKind::None && !token.punctuation) return true;

    if (token.punctuation) {
        CS_ASSERT(!info.HasText);         // "Haven't tried to set it yet."
        CS_ASSERT(!info.HasStringValue);  // "Haven't tried to set it yet."

        Text valueText = SyntaxFacts::GetText(info.Kind);
        Text actualText = GetNonInternedLexemeText();
        if (!valueText.empty() && actualText != valueText) {
            info.RequiresTextForXmlEntity = true;
            info.Text_ = actualText;
            info.HasText = true;
            info.StringValue = valueText;
            info.HasStringValue = true;
        }
    } else {
        // If we didn't match any of the above cases, then we either have an
        // identifier or an unexpected character.

        if (ScanIdentifier(info) && info.Text_.size() > 0) {
            CsSyntaxKind contextual;
            const auto kind = cs_lexer_identifier_kind(
                {info.StringValue.data(), info.StringValue.size()}, false,
                InXmlNameAttributeValue() || info.IsVerbatim || info.HasIdentifierEscapeSequence, &contextual);
            info.Kind = static_cast<SyntaxKind>(kind);
            info.ContextualKind = static_cast<SyntaxKind>(contextual);
            if (info.Kind != SyntaxKind::IdentifierToken) info.RequiresTextForXmlEntity = info.Text_ != info.StringValue;
        } else {
            const auto recovery = TextWindow.RecoverCrefToken(token.decoded);
            switch (recovery) {
                case CS_LEXER_CREF_AT:
                    info.Text_ = GetInternedLexemeText();
                    info.HasText = true;
                    info.StringValue = u"";
                    info.HasStringValue = true;
                    info.Kind = SyntaxKind::IdentifierToken;
                    AddError(ErrorCode::ERR_ExpectedVerbatimLiteral);
                    break;
                case CS_LEXER_CREF_AT_ENTITY:
                    ScanXmlEntity(info);
                    info.Kind = SyntaxKind::IdentifierToken;
                    AddError(ErrorCode::ERR_ExpectedVerbatimLiteral);
                    break;
                case CS_LEXER_CREF_ENTITY:
                    ScanXmlEntity(info);
                    info.Kind = SyntaxKind::XmlEntityLiteralToken;
                    AddCrefError(ErrorCode::ERR_UnexpectedCharacter, {info.Text_});
                    break;
                default:
                    info.Text_ = GetNonInternedLexemeText();
                    info.HasText = true;
                    if (recovery == CS_LEXER_CREF_UNEXPECTED) {
                        AddCrefError(ErrorCode::ERR_UnexpectedCharacter, {info.Text_});
                    } else {
                        AddXmlError(Xml(XmlParseErrorCode::XML_InvalidUnicodeChar));
                    }
                    break;
            }
        }
    }

    CS_ASSERT(info.Kind != SyntaxKind::None || info.HasText);
    return info.Kind != SyntaxKind::None;
}

/// Given a character, advance the input if either the character or the
/// corresponding XML entity appears next in the text window.
bool Lexer::AdvanceIfMatches(char16_t ch) {
    return TextWindow.MatchXml(ch);
}

/// Convenience property for determining whether we are currently lexing the
/// value of a cref or name attribute.
bool Lexer::InXmlCrefOrNameAttributeValue() const {
    switch (_mode & LexerMode::MaskLexMode) {
        case LexerMode::XmlCrefQuote:
        case LexerMode::XmlCrefDoubleQuote:
        case LexerMode::XmlNameQuote:
        case LexerMode::XmlNameDoubleQuote:
            return true;
        default:
            return false;
    }
}

/// Convenience property for determining whether we are currently lexing the
/// value of a name attribute.
bool Lexer::InXmlNameAttributeValue() const {
    switch (_mode & LexerMode::MaskLexMode) {
        case LexerMode::XmlNameQuote:
        case LexerMode::XmlNameDoubleQuote:
            return true;
        default:
            return false;
    }
}

/// Diagnostics that occur within cref attributes need to be
/// wrapped with ErrorCode.WRN_ErrorOverride.
void Lexer::AddCrefError(ErrorCode code, std::initializer_list<Text> args) {
    AddCrefError(std::optional<SyntaxDiagnosticInfo>(MakeError(code, args)));
}

/// Diagnostics that occur within cref attributes need to be
/// wrapped with ErrorCode.WRN_ErrorOverride.
void Lexer::AddCrefError(const std::optional<SyntaxDiagnosticInfo> &info) {
    if (info) {
        // AddError(ErrorCode.WRN_ErrorOverride, info, info.Code): {0} is the wrapped diagnostic (formatted as its
        // message), {1} its error number. (Only ever produced inside documentation comments, where Create() drops
        // the token's errors.)
        Text message = Intern(ToUtf16(FormatDiagnosticMessage(*info)));
        Text number = Intern(ToUtf16(std::to_string(static_cast<int>(info->code))));
        AddError(ErrorCode::WRN_ErrorOverride, {message, number});
    }
}

GreenNode *Lexer::LexXmlSectionTextToken(CsLexerXmlTextMode mode) {
    TokenInfo info{};
    SyntaxListBuilder leading;
    LexXmlDocCommentLeadingTrivia(leading);
    Start();

    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Start));
    CS_ASSERT(!LocationIs(XmlDocCommentLocation::Exterior));
    info.Kind = static_cast<SyntaxKind>(TextWindow.ScanXmlSection(
        mode, LocationIs(XmlDocCommentLocation::End), StyleIs(XmlDocCommentStyle::Delimited)));
    if (info.Kind == SyntaxKind::XmlTextLiteralNewLineToken) {
        ScanXmlTextLiteralNewLineToken(info);
    } else if (info.Kind == SyntaxKind::XmlTextLiteralToken) {
        info.StringValue = info.Text_ = GetNonInternedLexemeText();
        info.HasStringValue = info.HasText = true;
    }
    return Create(info, leading.ToList(), nullptr, GetErrors());
}

/// Collects XML doc comment exterior trivia, and therefore is a no op unless we are in the Start or Exterior of an
/// XML doc comment.
void Lexer::LexXmlDocCommentLeadingTrivia(SyntaxListBuilder &trivia) {
    int start = TextWindow.Position();
    Start();

    const auto original = LocationIs(XmlDocCommentLocation::Start) ? CS_LEXER_XML_START
                          : LocationIs(XmlDocCommentLocation::Exterior) ? CS_LEXER_XML_EXTERIOR
                          : LocationIs(XmlDocCommentLocation::End) ? CS_LEXER_XML_END : CS_LEXER_XML_INTERIOR;
    CsLexerXmlExterior exterior;
    TextWindow.ScanXmlExterior(original, StyleIs(XmlDocCommentStyle::Delimited), exterior);
    if (exterior.exterior_end > start) {
        const Text text = Intern(std::u16string(TextWindow.GetText(start, exterior.exterior_end - start)));
        AddTrivia(SyntaxFactory::DocumentationCommentExteriorTrivia(text), trivia);
    }
    if (exterior.separate_closing) {
        AddTrivia(SyntaxFactory::DocumentationCommentExteriorTrivia(u"*/"), trivia);
    }
    if (exterior.location != original) {
        MutateLocation(exterior.location == CS_LEXER_XML_END ? XmlDocCommentLocation::End
                                                            : XmlDocCommentLocation::Interior);
    }
}

void Lexer::LexXmlDocCommentLeadingTriviaWithWhitespace(SyntaxListBuilder &trivia) {
    struct State {
        Lexer *lexer;
        SyntaxListBuilder &trivia;
    } frame{this, trivia};

    TextWindow.ScanXmlLeading(
        &frame,
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.lexer->LexXmlDocCommentLeadingTrivia(state.trivia);
            return state.lexer->LocationIs(XmlDocCommentLocation::Interior);
        },
        [](void *context, bool newline) {
            auto &state = *static_cast<State *>(context);
            state.lexer->Start();
            if (newline) {
                GreenNode *line = state.lexer->ScanEndOfLine();
                CS_ASSERT(line != nullptr);
                state.lexer->AddTrivia(line, state.trivia);
                state.lexer->MutateLocation(XmlDocCommentLocation::Exterior);
            } else {
                state.lexer->AddTrivia(state.lexer->ScanWhitespace(), state.trivia);
            }
        });
}

bool Lexer::IsUnicodeEscape() {
    return TextWindow.IsUnicodeEscape();
}

char16_t Lexer::PeekCharOrUnicodeEscape(char16_t &surrogateCharacter) {
    if (IsUnicodeEscape()) {
        return PeekUnicodeEscape(surrogateCharacter);
    } else {
        surrogateCharacter = SlidingTextWindow::InvalidCharacter;
        return TextWindow.PeekChar();
    }
}

char16_t Lexer::PeekUnicodeEscape(char16_t &surrogateCharacter) {
    bool invalid;
    return TextWindow.ScanUnicodeEscape(true, surrogateCharacter, invalid);
}

char16_t Lexer::NextCharOrUnicodeEscape(char16_t &surrogateCharacter, std::optional<SyntaxDiagnosticInfo> &info) {
    char16_t ch = TextWindow.PeekChar();
    CS_ASSERT(ch != SlidingTextWindow::InvalidCharacter);
    if (TextWindow.IsUnicodeEscape()) return ScanUnicodeEscape(false, surrogateCharacter, info);

    surrogateCharacter = SlidingTextWindow::InvalidCharacter;
    info.reset();
    TextWindow.AdvanceChar();
    return ch;
}

char16_t Lexer::NextUnicodeEscape(char16_t &surrogateCharacter, std::optional<SyntaxDiagnosticInfo> &info) {
    return ScanUnicodeEscape(/*peek:*/ false, surrogateCharacter, info);
}

char16_t Lexer::ScanUnicodeEscape(bool peek, char16_t &surrogateCharacter, std::optional<SyntaxDiagnosticInfo> &info) {
    const int start = TextWindow.Position();
    bool invalid;
    const char16_t decoded = TextWindow.ScanUnicodeEscape(peek, surrogateCharacter, invalid);
    info.reset();
    if (invalid) info = CreateIllegalEscapeDiagnostic(start);
    return decoded;
}

/// Given that the next character is an ampersand ('&amp;'), attempt to interpret the
/// following characters as an XML entity.  On success, populate the out parameters
/// with the low and high UTF-16 surrogates for the character represented by the
/// entity.
/// NOTE: Always advances, even on failure.
bool Lexer::TryScanXmlEntity(char16_t &ch, char16_t &surrogate) {
    CS_ASSERT(TextWindow.PeekChar() == u'&');

    return TextWindow.TryXmlEntity(ch, surrogate);
}

SyntaxDiagnosticInfo Lexer::CreateIllegalEscapeDiagnostic(int start) const {
    SyntaxDiagnosticInfo d;
    d.offset = start - LexemeStartPosition;
    d.width = TextWindow.Position() - start;
    d.code = ErrorCode::ERR_IllegalEscape;
    return d;
}

char16_t Lexer::GetCharsFromUtf32(uint32_t codepoint, char16_t &lowSurrogate) {
    return cs_lexer_utf32_to_chars(codepoint, &lowSurrogate);
}

}  // namespace csharp
