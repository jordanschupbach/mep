// DocumentationCommentParser.cs and DocumentationCommentXmlTokens.cs (Roslyn, MIT, (c) .NET Foundation and
// Contributors): the XML doc-comment parser, with the cref and name-attribute grammars. Method for method, in
// the C# file's order.
//
// DocumentationMode is Parse (< Diagnose), so the WithAdditionalDiagnostics override drops every diagnostic
// this parser makes -- including the ones the base SyntaxParser makes through it (AddError, missing tokens).
// The error-creating paths are still ported as written (their side effects and the shapes they decide stay),
// but the diagnostics themselves are represented minimally:
//   - XmlSyntaxDiagnosticInfo(offset, width, XmlParseErrorCode, args) is a SyntaxDiagnosticInfo with code
//     WRN_XMLParseError whose first argument is the XmlParseErrorCode's name and whose remaining arguments are
//     the C# arguments (not the formatted XML-error message Roslyn would show);
//   - SyntaxDiagnosticInfo(offset, width, WRN_ErrorOverride, rawInfo, rawInfo.Code) gets the raw diagnostic's
//     formatted message and its code number as arguments (what CS1658's message prints).

#include "csharp_parser_internal.h"

namespace csharp {

namespace {

/** @brief GreenNode.WriteTo(writer, leading, trailing). */
void WriteTo(std::u16string &out, const GreenNode *node, bool leading, bool trailing) {
    if (node == nullptr) return;
    if (node->IsTrivia()) {
        out.append(node->Text_());
        return;
    }
    if (node->IsToken()) {
        if (leading && node->leading) WriteTo(out, node->leading, true, true);
        out.append(node->Text_());
        if (trailing && node->trailing) WriteTo(out, node->trailing, true, true);
        return;
    }
    int firstIndex = -1, lastIndex = -1;
    for (int i = 0; i < node->SlotCount(); i++) {
        if (node->GetSlot(i) != nullptr) {
            if (firstIndex < 0) firstIndex = i;
            lastIndex = i;
        }
    }
    for (int i = firstIndex; i >= 0 && i <= lastIndex; i++) {
        GreenNode *child = node->GetSlot(i);
        if (child != nullptr) {
            WriteTo(out, child, leading || i != firstIndex, trailing || i != lastIndex);
        }
    }
}

/** @brief node.ToString(): the text without the outer leading and trailing trivia. */
std::u16string ToString(const GreenNode *node) {
    std::u16string s;
    WriteTo(s, node, false, false);
    return s;
}

std::u16string ToFullString(const GreenNode *node) {
    std::u16string s;
    WriteTo(s, node, true, true);
    return s;
}

/** @brief LanguageParser.NoTriviaBetween. */
bool NoTriviaBetween(const GreenNode *token1, const GreenNode *token2) {
    return token1->GetTrailingTriviaWidth() == 0 && token2->GetLeadingTriviaWidth() == 0;
}

Text XmlParseErrorCodeName(DocumentationCommentParser::XmlParseErrorCode code) {
    using C = DocumentationCommentParser::XmlParseErrorCode;
    switch (code) {
        case C::XML_RefUndefinedEntity_1: return u"XML_RefUndefinedEntity_1";
        case C::XML_InvalidCharEntity: return u"XML_InvalidCharEntity";
        case C::XML_InvalidUnicodeChar: return u"XML_InvalidUnicodeChar";
        case C::XML_InvalidWhitespace: return u"XML_InvalidWhitespace";
        case C::XML_MissingEqualsAttribute: return u"XML_MissingEqualsAttribute";
        case C::XML_StringLiteralNoStartQuote: return u"XML_StringLiteralNoStartQuote";
        case C::XML_StringLiteralNoEndQuote: return u"XML_StringLiteralNoEndQuote";
        case C::XML_StringLiteralNonAsciiQuote: return u"XML_StringLiteralNonAsciiQuote";
        case C::XML_LessThanInAttributeValue: return u"XML_LessThanInAttributeValue";
        case C::XML_IncorrectComment: return u"XML_IncorrectComment";
        case C::XML_ElementTypeMatch: return u"XML_ElementTypeMatch";
        case C::XML_DuplicateAttribute: return u"XML_DuplicateAttribute";
        case C::XML_WhitespaceMissing: return u"XML_WhitespaceMissing";
        case C::XML_EndTagNotExpected: return u"XML_EndTagNotExpected";
        case C::XML_CDataEndTagNotAllowed: return u"XML_CDataEndTagNotAllowed";
        case C::XML_ExpectedIdentifier: return u"XML_ExpectedIdentifier";
        case C::XML_ExpectedEndOfTag: return u"XML_ExpectedEndOfTag";
        case C::XML_InvalidToken: return u"XML_InvalidToken";
        case C::XML_ExpectedEndOfXml: return u"XML_ExpectedEndOfXml";
        case C::XML_EndTagExpected: return u"XML_EndTagExpected";
    }
    return u"";
}

/** @brief new XmlSyntaxDiagnosticInfo(offset, width, code, args) -- minimal form, see the file comment. */
SyntaxDiagnosticInfo XmlSyntaxDiagnosticInfo(int offset, int width, DocumentationCommentParser::XmlParseErrorCode code,
                                             std::initializer_list<Text> args = {}) {
    SyntaxDiagnosticInfo d;
    d.offset = offset;
    d.width = width;
    d.code = ErrorCode::WRN_XMLParseError;
    d.SetArg(d.arg_count++, XmlParseErrorCodeName(code));
    for (Text a : args) {
        if (d.arg_count < 4) d.SetArg(d.arg_count++, CurrentArena()->CopyText(a));
    }
    return d;
}

/** @brief new SyntaxDiagnosticInfo(offset, width, ErrorCode.WRN_ErrorOverride, rawInfo, rawInfo.Code). */
SyntaxDiagnosticInfo ErrorOverride(int offset, int width, const SyntaxDiagnosticInfo &rawInfo, Text codeArg) {
    SyntaxDiagnosticInfo d;
    d.offset = offset;
    d.width = width;
    d.code = ErrorCode::WRN_ErrorOverride;
    d.arg_count = 2;
    d.SetArg(0, CurrentArena()->CopyText(ToUtf16(FormatDiagnosticMessage(rawInfo))));
    d.SetArg(1, codeArg);
    return d;
}

Text CodeNumber(ErrorCode code) { return CurrentArena()->CopyText(ToUtf16(std::to_string(static_cast<int>(code)))); }

}  // namespace

// --- DocumentationCommentXmlTokens.cs ---------------------------------------------------------------

namespace {

struct WellKnownXmlTokens {
    Arena arena;  // the tokens are shared by every parse (static in Roslyn), so they live here, forever
    GreenNode *tokens[CS_DOC_KNOWN_TOKEN_COUNT];

    WellKnownXmlTokens() {
        ArenaScope scope(&arena);
        for (int index = 0; index < CS_DOC_KNOWN_TOKEN_COUNT; ++index) {
            bool leadingSpace;
            const CsFactText spelling = cs_doc_known_spelling(index, &leadingSpace);
            const Text text(spelling.data, spelling.length);
            GreenNode *leading = leadingSpace ? SyntaxFactory::Space : nullptr;
            tokens[index] = SyntaxFactory::Identifier(SyntaxKind::None, leading, text, text, nullptr);
        }
    }
};

const WellKnownXmlTokens &XmlTokens() {
    static const WellKnownXmlTokens tokens;
    return tokens;
}

bool IsSingleSpaceTrivia(const SyntaxListBuilder &syntax) {
    // SyntaxFactory.Space.IsEquivalentTo(syntax[0])
    return syntax.Count() == 1 && syntax[0]->IsTrivia() && syntax[0]->kind == SyntaxKind::WhitespaceTrivia &&
           syntax[0]->Text_() == u" ";
}

}  // namespace

GreenNode *DocumentationCommentParser::DocumentationCommentXmlTokens::LookupToken(Text text,
                                                                                const SyntaxListBuilder &leading) {
    const bool space = !leading.IsNull();
    if (space && !IsSingleSpaceTrivia(leading)) return nullptr;
    const int index = cs_doc_known_token({text.data(), text.size()}, space);
    return index < 0 ? nullptr : XmlTokens().tokens[index];
}

// --- DocumentationCommentParser.cs --------------------------------------------------------------------

DocumentationCommentParser::DocumentationCommentParser(Lexer *lexer_)
    : SyntaxParser(lexer_, LexerMode::None, /*allowModeReset*/ true) {}

void DocumentationCommentParser::ReInitialize(LexerMode modeflags) {
    SyntaxParser::ReInitialize();
    this->SetMode(LexerMode::XmlDocComment | LexerMode::XmlDocCommentLocationStart | modeflags);
    _isDelimited = (modeflags & LexerMode::XmlDocCommentStyleDelimited) != LexerMode::None;
}

LexerMode DocumentationCommentParser::SwapMode(LexerMode mode) {
    LexerMode tmp = this->Mode();
    this->SetMode(mode | (tmp & (LexerMode::MaskXmlDocCommentLocation | LexerMode::MaskXmlDocCommentStyle)));
    return tmp;
}

void DocumentationCommentParser::ResetMode(LexerMode mode) { this->SetMode(mode); }

GreenNode *DocumentationCommentParser::ParseDocumentationComment(bool &isTerminated) {
    struct State {
        DocumentationCommentParser *parser;
        SyntaxListBuilder nodes;
        std::u16string ending;
    } frame{this, _pool.Allocate(), {}};
    static const CsDocCommentOps ops{
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.parser->ParseXmlNodes(state.nodes);
        },
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, bool endTag) {
            auto &state = *static_cast<State *>(context);
            state.parser->ParseRemainder(state.nodes, endTag);
        },
        [](void *context) -> void * {
            return static_cast<State *>(context)->parser->EatToken(SyntaxKind::EndOfDocumentationCommentToken);
        },
        [](void *context, void *end) {
            auto &state = *static_cast<State *>(context);
            const SyntaxList trivia(static_cast<GreenNode *>(end)->GetLeadingTrivia());
            if (trivia.Count() > 0) state.ending = ToString(trivia[trivia.Count() - 1]);
            return CsFactText{state.ending.data(), state.ending.size()};
        },
    };
    auto *eoc = static_cast<GreenNode *>(cs_doc_parse_comment(&ops, &frame, _isDelimited, &isTerminated));
    SyntaxKind kind =
        _isDelimited ? SyntaxKind::MultiLineDocumentationCommentTrivia : SyntaxKind::SingleLineDocumentationCommentTrivia;

    GreenNode *result = SyntaxFactory::DocumentationCommentTrivia(kind, frame.nodes.ToList(), eoc);
    _pool.Free(frame.nodes);
    return result;
}

void DocumentationCommentParser::ParseTextRun(CsDocTextRun run, SyntaxListBuilder tokens) {
    struct State {
        DocumentationCommentParser *parser;
        SyntaxListBuilder tokens;
    } runState{this, tokens};
    cs_doc_parse_text(
        run,
        [](void *context) {
            auto *parser = static_cast<State *>(context)->parser;
            return static_cast<CsSyntaxKind>(parser->CurrentToken()->kind);
        },
        [](void *context, CsDocTextIssue issue) {
            auto &state = *static_cast<State *>(context);
            GreenNode *token = state.parser->EatToken();
            if (issue == CS_DOC_TEXT_LESS_THAN) {
                token = state.parser->WithXmlParseError(token, XmlParseErrorCode::XML_LessThanInAttributeValue);
            } else if (issue == CS_DOC_TEXT_DOUBLE_HYPHEN) {
                token = state.parser->WithXmlParseError(token, XmlParseErrorCode::XML_IncorrectComment);
            }
            state.tokens.Add(token);
        },
        &runState);
}

void DocumentationCommentParser::ParseRemainder(SyntaxListBuilder nodes, bool endTag) {
    LexerMode saveMode = this->SwapMode(LexerMode::XmlCDataSectionText);

    SyntaxListBuilder textTokens = _pool.Allocate();
    ParseTextRun(CS_DOC_RUN_REMAINDER, textTokens);

    GreenNode *allRemainderText = SyntaxFactory::XmlText(textTokens.ToList());

    XmlParseErrorCode code = endTag ? XmlParseErrorCode::XML_EndTagNotExpected : XmlParseErrorCode::XML_ExpectedEndOfXml;
    allRemainderText = WithAdditionalDiagnostics(allRemainderText, XmlSyntaxDiagnosticInfo(0, 1, code));

    nodes.Add(allRemainderText);
    _pool.Free(textTokens);

    this->ResetMode(saveMode);
}

void DocumentationCommentParser::ParseXmlNodes(SyntaxListBuilder nodes) {
    static const CsDocNodeOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](void *context, CsDocNodeKind kind) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            switch (kind) {
                case CS_DOC_TEXT: return parser->ParseXmlText();
                case CS_DOC_ELEMENT: return parser->ParseXmlElement();
                case CS_DOC_COMMENT: return parser->ParseXmlSection(kind);
                case CS_DOC_CDATA: return parser->ParseXmlSection(kind);
                case CS_DOC_INSTRUCTION: return parser->ParseXmlSection(kind);
                case CS_DOC_STOP: return nullptr;
            }
            return nullptr;
        },
        [](void *list, void *node) {
            static_cast<SyntaxListBuilder *>(list)->Add(static_cast<GreenNode *>(node));
        },
    };
    cs_doc_parse_nodes(&ops, this, &nodes);
}

bool DocumentationCommentParser::IsXmlNodeStartOrStop() {
    return cs_doc_node_boundary(static_cast<CsSyntaxKind>(this->CurrentToken()->kind));
}

GreenNode *DocumentationCommentParser::ParseXmlText() {
    SyntaxListBuilder textTokens = _pool.Allocate();
    ParseTextRun(CS_DOC_RUN_TEXT, textTokens);

    GreenNode *list = textTokens.ToList();
    _pool.Free(textTokens);
    return SyntaxFactory::XmlText(list);
}

GreenNode *DocumentationCommentParser::ParseXmlElement() {
    struct State {
        DocumentationCommentParser *parser;
        LexerMode savedMode;
        SyntaxListBuilder attributes;
        SyntaxListBuilder children;
    } frame{this, LexerMode::None, {}, {}};
    static const CsDocElementOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind expected, bool report) -> void * {
            auto &state = *static_cast<State *>(context);
            auto *parser = state.parser;
            if (expected == CS_SYNTAX_KIND_None) return parser->EatToken();
            GreenNode *token = parser->EatToken(static_cast<SyntaxKind>(expected), report);
            if (expected == CS_SYNTAX_KIND_LessThanToken) state.savedMode = parser->Mode();
            return token;
        },
        [](void *context) -> void * { return static_cast<State *>(context)->parser->ParseXmlName(); },
        [](void *context, void **name) {
            auto &state = *static_cast<State *>(context);
            auto *elementName = static_cast<GreenNode *>(*name);
            state.attributes = state.parser->_pool.Allocate();
            state.parser->ParseXmlAttributes(elementName, state.attributes);
            *name = elementName;
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.children = state.parser->_pool.Allocate();
            state.parser->ParseXmlNodes(state.children);
        },
        [](void *context, bool tag) {
            static_cast<State *>(context)->parser->SwapMode(tag ? LexerMode::XmlElementTag : LexerMode::XmlDocComment);
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.parser->ResetMode(state.savedMode);
        },
        [](const void *node) { return static_cast<const GreenNode *>(node)->IsMissing(); },
        [](const void *left, const void *right) {
            return static_cast<const GreenNode *>(left)->GetTrailingTriviaWidth() > 0 ||
                   static_cast<const GreenNode *>(right)->GetLeadingTriviaWidth() > 0;
        },
        [](void *start, void *end) {
            return MatchingXmlNames(static_cast<GreenNode *>(start), static_cast<GreenNode *>(end));
        },
        [](void *context, void *node, CsDocTagIssue issue, void *start) -> void * {
            auto *parser = static_cast<State *>(context)->parser;
            auto *syntax = static_cast<GreenNode *>(node);
            auto *startName = static_cast<GreenNode *>(start);
            switch (issue) {
                case CS_DOC_TAG_SPACE:
                    return parser->WithXmlParseError(syntax, XmlParseErrorCode::XML_InvalidWhitespace);
                case CS_DOC_TAG_MISMATCH:
                    return parser->WithXmlParseError(syntax, XmlParseErrorCode::XML_ElementTypeMatch,
                                                     {CurrentArena()->CopyText(ToString(syntax)),
                                                      CurrentArena()->CopyText(ToString(startName))});
                case CS_DOC_TAG_MISSING_END:
                    return parser->WithXmlParseError(syntax, XmlParseErrorCode::XML_EndTagExpected,
                                                     {CurrentArena()->CopyText(ToString(startName))});
                case CS_DOC_TAG_MISSING_CLOSE:
                    return parser->WithXmlParseError(syntax, XmlParseErrorCode::XML_ExpectedEndOfTag,
                                                     {CurrentArena()->CopyText(ToString(startName))});
            }
            return syntax;
        },
        [](void *context, void **node) {
            auto *parser = static_cast<State *>(context)->parser;
            auto *name = static_cast<GreenNode *>(*node);
            parser->SkipBadTokens(
                name, SyntaxListBuilder(),
                [](DocumentationCommentParser *p) { return p->CurrentToken()->kind != SyntaxKind::GreaterThanToken; },
                [](DocumentationCommentParser *p) { return p->IsXmlNodeStartOrStop(); },
                XmlParseErrorCode::XML_InvalidToken);
            *node = name;
        },
        [](CsSyntaxKind kind) -> void * { return SyntaxFactory::MissingToken(static_cast<SyntaxKind>(kind)); },
        []() -> void * {
            return SyntaxFactory::XmlName(nullptr, SyntaxFactory::MissingToken(SyntaxKind::IdentifierToken));
        },
    };
    CsDocElement element;
    cs_doc_parse_element(&ops, &frame, &element);

    auto *open = static_cast<GreenNode *>(element.open);
    auto *name = static_cast<GreenNode *>(element.name);
    auto *close = static_cast<GreenNode *>(element.close);
    GreenNode *result;
    if (element.end_open) {
        GreenNode *startTag = SyntaxFactory::XmlElementStartTag(open, name, frame.attributes, close);
        GreenNode *endTag = SyntaxFactory::XmlElementEndTag(static_cast<GreenNode *>(element.end_open),
                                                           static_cast<GreenNode *>(element.end_name),
                                                           static_cast<GreenNode *>(element.end_close));
        result = SyntaxFactory::XmlElement(startTag, frame.children.ToList(), endTag);
        _pool.Free(frame.children);
    } else {
        result = SyntaxFactory::XmlEmptyElement(open, name, frame.attributes, close);
    }
    _pool.Free(frame.attributes);
    return result;
}

bool DocumentationCommentParser::MatchingXmlNames(GreenNode *name, GreenNode *endName) {
    // PERF: because of deduplication we often get the same name for name and endName,
    //       so we will check for such case first before materializing text for entire nodes
    //       and comparing that.
    if (name == endName) {
        return true;
    }

    // (The C# then tries `!name.HasLeadingTrivia && !endName.HasTrailingTrivia && name.IsEquivalentTo(endName)`,
    // a shortcut whose `true` implies equal ToString()s; the ToString comparison alone decides the same.)
    const std::u16string start = ToString(name);
    const std::u16string end = ToString(endName);
    return cs_doc_name_equal({start.data(), start.size()}, {end.data(), end.size()});
}

void DocumentationCommentParser::ParseXmlAttributes(GreenNode *&elementName, SyntaxListBuilder attrs) {
    struct State {
        DocumentationCommentParser *parser;
        SyntaxListBuilder attributes;
        std::u16string name;
    } frame{this, attrs, {}};
    static const CsDocAttributeOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, void *element) -> void * {
            return static_cast<State *>(context)->parser->ParseXmlAttribute(static_cast<GreenNode *>(element));
        },
        [](void *context, void *attribute) {
            auto &state = *static_cast<State *>(context);
            state.name = ToString(GetField(static_cast<GreenNode *>(attribute), Field::Name));
            return CsFactText{state.name.data(), state.name.size()};
        },
        [](void *context) { return static_cast<State *>(context)->parser->_attributesSeen.size(); },
        [](void *context, size_t index) {
            const auto &name = static_cast<State *>(context)->parser->_attributesSeen[index];
            return CsFactText{name.data(), name.size()};
        },
        [](void *context, void *attribute, bool duplicate) {
            auto &state = *static_cast<State *>(context);
            auto *node = static_cast<GreenNode *>(attribute);
            if (duplicate) {
                node = state.parser->WithXmlParseError(node, XmlParseErrorCode::XML_DuplicateAttribute,
                                                       {CurrentArena()->CopyText(state.name)});
            } else {
                state.parser->_attributesSeen.push_back(std::move(state.name));
            }
            state.attributes.Add(node);
        },
        [](void *context, void **element) {
            auto &state = *static_cast<State *>(context);
            auto *name = static_cast<GreenNode *>(*element);
            const SkipResult skip = state.parser->SkipBadTokens(
                name, state.attributes,
                // IdentifierName is a node kind, so recovery consumes until an XML boundary.
                [](DocumentationCommentParser *p) { return p->CurrentToken()->kind != SyntaxKind::IdentifierName; },
                [](DocumentationCommentParser *p) {
                    return cs_doc_attribute_recovery_stop(static_cast<CsSyntaxKind>(p->CurrentToken()->kind));
                },
                XmlParseErrorCode::XML_InvalidToken);
            *element = name;
            return skip == SkipResult::Continue;
        },
    };
    _attributesSeen.clear();
    void *element = elementName;
    cs_doc_parse_attributes(&ops, &frame, &element);
    elementName = static_cast<GreenNode *>(element);
}

DocumentationCommentParser::SkipResult DocumentationCommentParser::SkipBadTokens(
    GreenNode *&startNode, SyntaxListBuilder list, ParserPredicate isNotExpectedFunction, ParserPredicate abortFunction,
    XmlParseErrorCode error) {
    struct Recovery {
        DocumentationCommentParser *parser;
        ParserPredicate unexpected;
        ParserPredicate abort;
        XmlParseErrorCode error;
        SyntaxListBuilder tokens;
    } recovery{this, isNotExpectedFunction, abortFunction, error, {}};
    const bool resume = cs_doc_skip_tokens(
        [](void *context) {
            auto &state = *static_cast<Recovery *>(context);
            return state.unexpected(state.parser);
        },
        [](void *context) {
            auto &state = *static_cast<Recovery *>(context);
            return state.abort(state.parser);
        },
        [](void *context, bool first) {
            auto &state = *static_cast<Recovery *>(context);
            if (first) state.tokens = state.parser->_pool.Allocate();
            GreenNode *token = state.parser->EatToken();
            if (first) token = state.parser->WithXmlParseError(token, state.error, {token->Text_()});
            state.tokens.Add(token);
        },
        &recovery);

    if (!recovery.tokens.IsNull()) {
        // Structured XML trivia can only carry skipped text, not nested structured trivia.
        GreenNode *skipped = recovery.tokens.ToListNode();
        if (list.IsNull() || list.Count() == 0) {
            startNode = AddTrailingSkippedSyntax(startNode, skipped);
        } else {
            list[list.Count() - 1] = AddTrailingSkippedSyntax(list[list.Count() - 1], skipped);
        }
        _pool.Free(recovery.tokens);
    }
    return resume ? SkipResult::Continue : SkipResult::Abort;
}

GreenNode *DocumentationCommentParser::ParseXmlAttribute(GreenNode *elementName) {
    GreenNode *attrName = this->ParseXmlName();
    if (attrName->GetLeadingTriviaWidth() == 0) {
        // The Xml spec requires whitespace here: STag ::= '<' Name (S Attribute)* S? '>'
        attrName = this->WithXmlParseError(attrName, XmlParseErrorCode::XML_WhitespaceMissing);
    }

    GreenNode *equals = this->EatToken(SyntaxKind::EqualsToken, false);
    if (equals->IsMissing()) {
        equals = this->WithXmlParseError(equals, XmlParseErrorCode::XML_MissingEqualsAttribute);

        if (!cs_doc_attribute_has_value(true, static_cast<CsSyntaxKind>(this->CurrentToken()->kind))) {
            return SyntaxFactory::XmlTextAttribute(attrName, equals,
                                                   SyntaxFactory::MissingToken(SyntaxKind::DoubleQuoteToken), nullptr,
                                                   SyntaxFactory::MissingToken(SyntaxKind::DoubleQuoteToken));
        }
    }

    const Text attrNameText = GetField(attrName, Field::LocalName)->ValueText_();
    const Text elementText = GetField(elementName, Field::LocalName)->ValueText_();
    CsDocAttributeKind attrKind = cs_doc_attribute_kind(
        {attrNameText.data(), attrNameText.size()}, GetField(attrName, Field::Prefix) != nullptr,
        {elementText.data(), elementText.size()}, GetField(elementName, Field::Prefix) != nullptr);
    if (attrKind == CS_DOC_ATTR_CREF && IsVerbatimCref()) attrKind = CS_DOC_ATTR_TEXT;

    struct State {
        DocumentationCommentParser *parser;
        LexerMode savedMode;
        SyntaxListBuilder tokens;
    } frame{this, LexerMode::None, {}};
    if (attrKind == CS_DOC_ATTR_TEXT) frame.tokens = _pool.Allocate();
    static const CsDocAttributeValueOps ops{
        [](void *context) -> void * {
            return static_cast<State *>(context)->parser->ParseXmlAttributeStartQuote();
        },
        [](const void *node) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(node)->kind); },
        [](const void *node) {
            auto *quote = static_cast<const GreenNode *>(node);
            return quote->IsMissing() && quote->full_width == 0;
        },
        [](void *context, CsDocAttributeKind kind, bool single) {
            auto &state = *static_cast<State *>(context);
            LexerMode mode;
            switch (kind) {
                case CS_DOC_ATTR_CREF:
                    mode = single ? LexerMode::XmlCrefQuote : LexerMode::XmlCrefDoubleQuote;
                    break;
                case CS_DOC_ATTR_NAME:
                    mode = single ? LexerMode::XmlNameQuote : LexerMode::XmlNameDoubleQuote;
                    break;
                default:
                    mode = single ? LexerMode::XmlAttributeTextQuote : LexerMode::XmlAttributeTextDoubleQuote;
                    break;
            }
            state.savedMode = state.parser->SwapMode(mode);
        },
        [](void *context, CsDocAttributeKind kind) -> void * {
            auto &state = *static_cast<State *>(context);
            switch (kind) {
                case CS_DOC_ATTR_CREF: return state.parser->ParseCrefAttributeValue();
                case CS_DOC_ATTR_NAME: return state.parser->ParseNameAttributeValue();
                default:
                    state.parser->ParseTextRun(CS_DOC_RUN_ATTRIBUTE, state.tokens);
                    return nullptr;
            }
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.parser->ResetMode(state.savedMode);
        },
        [](void *context, CsSyntaxKind kind) -> void * {
            return static_cast<State *>(context)->parser->ParseXmlAttributeEndQuote(static_cast<SyntaxKind>(kind));
        },
        [](CsSyntaxKind kind) -> void * { return SyntaxFactory::MissingToken(static_cast<SyntaxKind>(kind)); },
    };
    CsDocAttributeValue parsed;
    cs_doc_parse_attribute_value(&ops, &frame, attrKind, &parsed);
    auto *start = static_cast<GreenNode *>(parsed.start);
    auto *value = static_cast<GreenNode *>(parsed.value);
    auto *end = static_cast<GreenNode *>(parsed.end);
    switch (attrKind) {
        case CS_DOC_ATTR_CREF:
            return SyntaxFactory::XmlCrefAttribute(attrName, equals, start, value, end);
        case CS_DOC_ATTR_NAME:
            return SyntaxFactory::XmlNameAttribute(attrName, equals, start, value, end);
        default: {
            GreenNode *node = SyntaxFactory::XmlTextAttribute(attrName, equals, start, frame.tokens, end);
            _pool.Free(frame.tokens);
            return node;
        }
    }
}

bool DocumentationCommentParser::IsVerbatimCref() {
    // As in XMLDocWriter::ReplaceReferences, if the first character of the value is not colon and the second character
    // is, then don't process the cref - just emit it as-is.
    bool isVerbatim = false;

    ResetPoint resetPoint = this->GetResetPoint();

    GreenNode *openQuote = EatToken(static_cast<SyntaxKind>(
        cs_doc_quote_kind(static_cast<CsSyntaxKind>(this->CurrentToken()->kind))));

    // NOTE: Don't need to save mode, since we're already using a reset point.
    this->SwapMode(LexerMode::XmlCharacter);

    GreenNode *current = this->CurrentToken();
    if (cs_doc_cref_prefix(static_cast<CsSyntaxKind>(current->kind),
                           {current->ValueText_().data(), current->ValueText_().size()},
                           static_cast<CsSyntaxKind>(openQuote->kind))) {
        EatToken();
        current = this->CurrentToken();
        isVerbatim = cs_doc_cref_colon(static_cast<CsSyntaxKind>(current->kind),
                                      {current->ValueText_().data(), current->ValueText_().size()});
    }

    this->Reset(resetPoint);
    this->Release(resetPoint);

    return isVerbatim;
}

GreenNode *DocumentationCommentParser::ParseXmlAttributeStartQuote() {
    if (IsNonAsciiQuotationMark(this->CurrentToken())) {
        return SkipNonAsciiQuotationMark();
    }

    const auto quoteKind = static_cast<SyntaxKind>(
        cs_doc_quote_kind(static_cast<CsSyntaxKind>(this->CurrentToken()->kind)));

    GreenNode *startQuote = this->EatToken(quoteKind, /*reportError*/ false);
    if (startQuote->IsMissing()) {
        startQuote = this->WithXmlParseError(startQuote, XmlParseErrorCode::XML_StringLiteralNoStartQuote);
    }
    return startQuote;
}

GreenNode *DocumentationCommentParser::ParseXmlAttributeEndQuote(SyntaxKind quoteKind) {
    if (IsNonAsciiQuotationMark(this->CurrentToken())) {
        return SkipNonAsciiQuotationMark();
    }

    GreenNode *endQuote = this->EatToken(quoteKind, /*reportError*/ false);
    if (endQuote->IsMissing()) {
        endQuote = this->WithXmlParseError(endQuote, XmlParseErrorCode::XML_StringLiteralNoEndQuote);
    }
    return endQuote;
}

GreenNode *DocumentationCommentParser::SkipNonAsciiQuotationMark() {
    GreenNode *quote = SyntaxFactory::MissingToken(SyntaxKind::DoubleQuoteToken);
    quote = AddTrailingSkippedSyntax(quote, EatToken());
    quote = this->WithXmlParseError(quote, XmlParseErrorCode::XML_StringLiteralNonAsciiQuote);
    return quote;
}

/// These aren't acceptable in place of ASCII quotation marks in XML,
/// but we want to consume them (and produce an appropriate error) if
/// they occur in a place where a quotation mark is legal.
bool DocumentationCommentParser::IsNonAsciiQuotationMark(GreenNode *token) {
    return cs_doc_non_ascii_quote({token->Text_().data(), token->Text_().size()});
}

GreenNode *DocumentationCommentParser::ParseXmlName() {
    static const CsDocNameOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind expected) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            return expected == CS_SYNTAX_KIND_None ? parser->EatToken()
                                                   : parser->EatToken(static_cast<SyntaxKind>(expected));
        },
        [](const void *token, bool trailing) {
            auto *node = static_cast<const GreenNode *>(token);
            return trailing ? node->GetTrailingTriviaWidth() : node->GetLeadingTriviaWidth();
        },
        [](void *context, void *token, int width) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->WithAdditionalDiagnostics(
                static_cast<GreenNode *>(token),
                XmlSyntaxDiagnosticInfo(-width, width, XmlParseErrorCode::XML_InvalidWhitespace));
        },
        [](void *identifier, void *colon) -> void * {
            return SyntaxFactory::XmlPrefix(static_cast<GreenNode *>(identifier), static_cast<GreenNode *>(colon));
        },
        [](void *prefix, void *identifier) -> void * {
            return SyntaxFactory::XmlName(static_cast<GreenNode *>(prefix), static_cast<GreenNode *>(identifier));
        },
    };
    return static_cast<GreenNode *>(cs_doc_parse_name(&ops, this));
}

GreenNode *DocumentationCommentParser::ParseXmlSection(CsDocNodeKind section) {
    struct State {
        DocumentationCommentParser *parser;
        LexerMode savedMode;
        bool entered;
    } frame{this, LexerMode::None, false};
    static const CsDocSectionOps ops{
        [](void *context, CsSyntaxKind kind) -> void * {
            return static_cast<State *>(context)->parser->EatToken(static_cast<SyntaxKind>(kind));
        },
        [](void *context, CsDocNodeKind kind, bool name) {
            auto &state = *static_cast<State *>(context);
            LexerMode mode;
            if (name) mode = LexerMode::XmlElementTag;
            else if (kind == CS_DOC_COMMENT) mode = LexerMode::XmlCommentText;
            else if (kind == CS_DOC_CDATA) mode = LexerMode::XmlCDataSectionText;
            else mode = LexerMode::XmlProcessingInstructionText;
            const LexerMode previous = state.parser->SwapMode(mode);
            if (!state.entered) state.savedMode = previous;
            state.entered = true;
        },
        [](void *context) -> void * { return static_cast<State *>(context)->parser->ParseXmlName(); },
        [](void *context, CsDocTextRun run) -> void * {
            auto *parser = static_cast<State *>(context)->parser;
            SyntaxListBuilder tokens = parser->_pool.Allocate();
            parser->ParseTextRun(run, tokens);
            GreenNode *list = tokens.ToList();
            parser->_pool.Free(tokens);
            return list;
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.parser->ResetMode(state.savedMode);
        },
    };
    CsDocSection result;
    cs_doc_parse_section(&ops, &frame, section, &result);
    auto *start = static_cast<GreenNode *>(result.start);
    auto *body = static_cast<GreenNode *>(result.text);
    auto *end = static_cast<GreenNode *>(result.end);
    if (section == CS_DOC_COMMENT) return SyntaxFactory::XmlComment(start, body, end);
    if (section == CS_DOC_CDATA) return SyntaxFactory::XmlCDataSection(start, body, end);
    return SyntaxFactory::XmlProcessingInstruction(start, static_cast<GreenNode *>(result.name), body, end);
}

SyntaxDiagnosticInfo DocumentationCommentParser::GetExpectedTokenError(SyntaxKind expected, SyntaxKind actual,
                                                                       int offset, int width) {
    // NOTE: There are no errors in crefs - only warnings.  We accomplish this by wrapping every diagnostic in ErrorCode.WRN_ErrorOverride.
    if (InCref()) {
        SyntaxDiagnosticInfo rawInfo = SyntaxParser::GetExpectedTokenError(expected, actual, offset, width);
        SyntaxDiagnosticInfo crefInfo = ErrorOverride(rawInfo.offset, rawInfo.width, rawInfo, CodeNumber(rawInfo.code));
        return crefInfo;
    }

    switch (expected) {
        case SyntaxKind::IdentifierToken:
            return XmlSyntaxDiagnosticInfo(offset, width, XmlParseErrorCode::XML_ExpectedIdentifier);

        default:
            return XmlSyntaxDiagnosticInfo(offset, width, XmlParseErrorCode::XML_InvalidToken,
                                           {SyntaxFacts::GetText(actual)});
    }
}

SyntaxDiagnosticInfo DocumentationCommentParser::GetExpectedMissingNodeOrTokenError(GreenNode *missingNodeOrToken,
                                                                                    SyntaxKind expected,
                                                                                    SyntaxKind actual) {
    CS_ASSERT(missingNodeOrToken->IsMissing());

    // NOTE: There are no errors in crefs - only warnings.  We accomplish this by wrapping every diagnostic in ErrorCode.WRN_ErrorOverride.
    if (InCref()) {
        return SyntaxParser::GetExpectedMissingNodeOrTokenError(missingNodeOrToken, expected, actual);
    }

    switch (expected) {
        case SyntaxKind::IdentifierToken:
            return XmlSyntaxDiagnosticInfo(0, 0, XmlParseErrorCode::XML_ExpectedIdentifier);

        default:
            return XmlSyntaxDiagnosticInfo(0, 0, XmlParseErrorCode::XML_InvalidToken, {SyntaxFacts::GetText(actual)});
    }
}

// WithXmlParseError<TNode>(node, code[, args]) (all three C# overloads).
GreenNode *DocumentationCommentParser::WithXmlParseError(GreenNode *node, XmlParseErrorCode code,
                                                         std::initializer_list<Text> args) {
    return WithAdditionalDiagnostics(node, XmlSyntaxDiagnosticInfo(0, node->Width(), code, args));
}

GreenNode *DocumentationCommentParser::WithAdditionalDiagnostics(GreenNode *node, const SyntaxDiagnosticInfo &diagnostic) {
    // Don't attach any diagnostics to syntax nodes within a documentation comment if the DocumentationMode
    // is not at least Diagnose. (It is Parse here, so: never.)
    (void)diagnostic;
    return node;
}

// --- Cref ---------------------------------------------------------------------------------------------

/// ACASEY: This grammar is derived from the behavior and sources of the native compiler.
/// Tokens start with underscores (I've cheated for _PredefinedTypeToken, which is not actually a
/// SyntaxKind), "*" indicates "0 or more", "?" indicates "0 or 1", and parentheses are for grouping.
///
/// Cref                = CrefType _DotToken CrefMember
///                     | CrefType
///                     | CrefMember
///                     | CrefFirstType _OpenParenToken CrefParameterList? _CloseParenToken
/// CrefName            = _IdentifierToken (_LessThanToken _IdentifierToken (_CommaToken _IdentifierToken)* _GreaterThanToken)?
/// CrefFirstType       = ((_IdentifierToken _ColonColonToken)? CrefName)
///                     | _PredefinedTypeToken
/// CrefType            = CrefFirstType (_DotToken CrefName)*
/// CrefMember          = CrefName (_OpenParenToken CrefParameterList? _CloseParenToken)?
///                     | _ThisKeyword (_OpenBracketToken CrefParameterList _CloseBracketToken)?
///                     | _OperatorKeyword _OperatorToken (_OpenParenToken CrefParameterList? _CloseParenToken)?
///                     | (_ImplicitKeyword | _ExplicitKeyword) _OperatorKeyword CrefParameterType (_OpenParenToken CrefParameterList? _CloseParenToken)?
/// CrefParameterList   = CrefParameter (_CommaToken CrefParameter)*
/// CrefParameter       = (_RefKeyword | _OutKeyword)? CrefParameterType
/// CrefParameterType   = CrefParameterType2 _QuestionToken? _AsteriskToken* (_OpenBracketToken _CommaToken* _CloseBracketToken)*
/// CrefParameterType2  = (((_IdentifierToken _ColonColonToken)? CrefParameterType3) | _PredefinedTypeToken) (_DotToken CrefParameterType3)*
/// CrefParameterType3  = _IdentifierToken (_LessThanToken CrefParameterType (_CommaToken CrefParameterType)* _GreaterThanToken)?
GreenNode *DocumentationCommentParser::ParseCrefAttributeValue() {
    static const CsDocCrefOps ops{
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseCrefType(true, true);
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseMemberCref();
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseCrefParameterList();
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->EatToken(SyntaxKind::DotToken);
        },
        [](void *context) { return static_cast<DocumentationCommentParser *>(context)->IsEndOfCrefAttribute(); },
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](const void *node) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(node)->kind); },
        [](const void *node) { return static_cast<const GreenNode *>(node)->ContainsDiagnostics(); },
        [](CsSyntaxKind kind, void *type, void *token, void *member) -> void * {
            auto *prefix = static_cast<GreenNode *>(type);
            auto *child = static_cast<GreenNode *>(member);
            if (kind == CS_SYNTAX_KIND_TypeCref) return SyntaxFactory::TypeCref(prefix);
            if (kind == CS_SYNTAX_KIND_NameMemberCref) return SyntaxFactory::NameMemberCref(prefix, child);
            return SyntaxFactory::QualifiedCref(prefix, static_cast<GreenNode *>(token), child);
        },
        [](void *context, void *node) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->RecoverAttributeValue(
                static_cast<GreenNode *>(node), true);
        },
        [](void *context, void *node) -> void * {
            auto *result = static_cast<GreenNode *>(node);
            return static_cast<DocumentationCommentParser *>(context)->AddError(
                result, ErrorCode::WRN_BadXMLRefSyntax, {ArgText(ToFullString(result))});
        },
    };
    return static_cast<GreenNode *>(cs_doc_parse_cref(&ops, this));
}

/// Parse the custom cref syntax for a named member, indexer, operator, or user-defined conversion.
GreenNode *DocumentationCommentParser::ParseMemberCref() {
    const GreenNode *token = CurrentToken();
    switch (cs_doc_cref_member_kind(static_cast<CsSyntaxKind>(token->kind),
                                    static_cast<CsSyntaxKind>(token->contextual_kind))) {
        case CS_SYNTAX_KIND_IndexerMemberCref:
            return ParseIndexerMemberCref();
        case CS_SYNTAX_KIND_OperatorMemberCref:
            return ParseOperatorMemberCref();
        case CS_SYNTAX_KIND_ConversionOperatorMemberCref:
            return ParseConversionOperatorMemberCref();
        case CS_SYNTAX_KIND_ExtensionMemberCref:
            return ParsePossibleExtensionMemberCref();
        default:
            return ParseNameMemberCref();
    }
}

/// Parse a named member (method, property, etc), with optional type
/// parameters and regular parameters.
GreenNode *DocumentationCommentParser::ParseNameMemberCref() {
    GreenNode *name = ParseCrefName(/*typeArgumentsMustBeIdentifiers*/ true);
    GreenNode *parameters = ParseCrefParameterList();

    return SyntaxFactory::NameMemberCref(name, parameters);
}

/// Parse an indexer member, with optional parameters.
GreenNode *DocumentationCommentParser::ParseIndexerMemberCref() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::ThisKeyword);
    GreenNode *thisKeyword = EatToken();
    GreenNode *parameters = ParseBracketedCrefParameterList();

    return SyntaxFactory::IndexerMemberCref(thisKeyword, parameters);
}

/// If we have `extension` (with optional type arguments) and parameter list and a dot, then we have an extension member cref.
/// Otherwise, we fall back to producing the same result as ParseNameMemberCref
GreenNode *DocumentationCommentParser::ParsePossibleExtensionMemberCref() {
    CS_ASSERT(CurrentToken()->contextual_kind == SyntaxKind::ExtensionKeyword);

    static const CsDocExtensionOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](void *context) -> void * { return static_cast<DocumentationCommentParser *>(context)->EatToken(); },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseTypeArguments(true);
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseCrefParameterList();
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseMemberCref();
        },
        [](const void *node) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(node)->kind); },
        [](void *context, void *member) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->AddErrorAsWarning(
                static_cast<GreenNode *>(member), ErrorCode::ERR_MisplacedExtension);
        },
    };
    CsDocExtension result;
    cs_doc_parse_extension(&ops, this, &result);
    auto *identifier = static_cast<GreenNode *>(result.identifier);
    auto *arguments = static_cast<GreenNode *>(result.arguments);
    auto *parameters = static_cast<GreenNode *>(result.parameters);
    if (!result.dot) {
        GreenNode *name = arguments ? SyntaxFactory::GenericName(identifier, arguments)
                                    : SyntaxFactory::IdentifierName(identifier);
        return SyntaxFactory::NameMemberCref(name, parameters);
    }
    return SyntaxFactory::ExtensionMemberCref(ConvertToKeyword(identifier), arguments, parameters,
                                               static_cast<GreenNode *>(result.dot),
                                               static_cast<GreenNode *>(result.member));
}

/// Parse an overloadable operator, with optional parameters.
GreenNode *DocumentationCommentParser::ParseOperatorMemberCref() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::OperatorKeyword);
    GreenNode *operatorKeyword = EatToken();
    GreenNode *checkedKeyword = TryEatCheckedKeyword(operatorKeyword);

    static const CsDocOperatorOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](const void *token) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(token)->kind); },
        [](void *context, const void *left) {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            return NoTriviaBetween(static_cast<const GreenNode *>(left), parser->CurrentToken());
        },
        [](void *context) -> void * { return static_cast<DocumentationCommentParser *>(context)->EatToken(); },
        [](void *context, bool skip) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            GreenNode *token = SyntaxFactory::MissingToken(SyntaxKind::PlusToken);
            auto [offset, width] = parser->GetDiagnosticSpanForMissingNodeOrToken(token);
            if (skip) token = parser->AddTrailingSkippedSyntax(token, parser->EatToken());
            const SyntaxDiagnosticInfo raw = MakeError(offset, width, ErrorCode::ERR_OvlOperatorExpected);
            return parser->WithAdditionalDiagnostics(token, ErrorOverride(offset, width, raw, CodeNumber(raw.code)));
        },
        [](CsSyntaxKind kind, void *first, void *second, void *third) -> void * {
            auto *head = static_cast<GreenNode *>(first);
            auto *last = static_cast<GreenNode *>(third ? third : second);
            std::u16string text;
            std::u16string value;
            for (void *item : {first, second, third}) {
                if (!item) break;
                auto *token = static_cast<GreenNode *>(item);
                text.append(token->Text_());
                value.append(token->ValueText_());
            }
            return SyntaxFactory::Token(head->GetLeadingTrivia(), static_cast<SyntaxKind>(kind),
                                        CurrentArena()->CopyText(text), CurrentArena()->CopyText(value),
                                        last->GetTrailingTrivia());
        },
    };
    auto *operatorToken = static_cast<GreenNode *>(cs_doc_parse_operator(&ops, this));

    CS_ASSERT(SyntaxFacts::IsAnyOverloadableOperator(operatorToken->kind));

    GreenNode *parameters = ParseCrefParameterList();

    return SyntaxFactory::OperatorMemberCref(operatorKeyword, checkedKeyword, operatorToken, parameters);
}

const CsDocConversionOps &DocumentationCommentParser::ConversionOps() {
    static const CsDocConversionOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind expected) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            return expected == CS_SYNTAX_KIND_None ? parser->EatToken()
                                                   : parser->EatToken(static_cast<SyntaxKind>(expected));
        },
        [](void *context, void *keyword, void *modifier) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            GreenNode *misplaced = parser->AddErrorAsWarning(static_cast<GreenNode *>(modifier),
                                                              ErrorCode::ERR_MisplacedUnchecked);
            return parser->AddTrailingSkippedSyntax(static_cast<GreenNode *>(keyword), misplaced);
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseCrefType(false);
        },
        [](void *context) -> void * {
            return static_cast<DocumentationCommentParser *>(context)->ParseCrefParameterList();
        },
    };
    return ops;
}

GreenNode *DocumentationCommentParser::TryEatCheckedKeyword(GreenNode *&operatorKeyword) {
    void *keyword = operatorKeyword;
    auto *checked = static_cast<GreenNode *>(cs_doc_parse_checked(&ConversionOps(), this, &keyword));
    operatorKeyword = static_cast<GreenNode *>(keyword);
    return checked;
}

/// Parse a user-defined conversion, with optional parameters.
GreenNode *DocumentationCommentParser::ParseConversionOperatorMemberCref() {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::ExplicitKeyword || CurrentToken()->kind == SyntaxKind::ImplicitKeyword);
    CsDocConversion conversion;
    cs_doc_parse_conversion(&ConversionOps(), this, &conversion);
    return SyntaxFactory::ConversionOperatorMemberCref(static_cast<GreenNode *>(conversion.direction),
                                                       static_cast<GreenNode *>(conversion.keyword),
                                                       static_cast<GreenNode *>(conversion.checked_token),
                                                       static_cast<GreenNode *>(conversion.type),
                                                       static_cast<GreenNode *>(conversion.parameters));
}

/// Parse a parenthesized parameter list.
GreenNode *DocumentationCommentParser::ParseCrefParameterList() {
    return ParseBaseCrefParameterList(/*useSquareBrackets*/ false);
}

/// Parse a bracketed parameter list.
GreenNode *DocumentationCommentParser::ParseBracketedCrefParameterList() {
    return ParseBaseCrefParameterList(/*useSquareBrackets*/ true);
}

/// Parse the parameter list (if any) of a cref member (name, indexer, operator, or conversion).
GreenNode *DocumentationCommentParser::ParseBaseCrefParameterList(bool useSquareBrackets) {
    struct State {
        DocumentationCommentParser *parser;
        SeparatedSyntaxListBuilder list;
    } frame{this, {}};
    static const CsDocCrefListOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind kind) -> void * {
            auto &state = *static_cast<State *>(context);
            auto *token = state.parser->EatToken(static_cast<SyntaxKind>(kind));
            if (kind == CS_SYNTAX_KIND_OpenBracketToken || kind == CS_SYNTAX_KIND_OpenParenToken) {
                state.list = state.parser->_pool.AllocateSeparated();
            }
            return token;
        },
        [](const void *token) { return static_cast<const GreenNode *>(token)->IsMissing(); },
        [](void *context) -> void * { return static_cast<State *>(context)->parser->ParseCrefParameter(); },
        [](void *context, void *node, bool separator) {
            auto &list = static_cast<State *>(context)->list;
            auto *item = static_cast<GreenNode *>(node);
            if (separator) list.AddSeparator(item);
            else list.Add(item);
        },
    };

    void *open;
    void *close;
    if (!cs_doc_parse_cref_parameters(&ops, &frame, useSquareBrackets, &open, &close)) return nullptr;

    auto *startToken = static_cast<GreenNode *>(open);
    auto *endToken = static_cast<GreenNode *>(close);
    GreenNode *result = useSquareBrackets ? SyntaxFactory::CrefBracketedParameterList(startToken, frame.list, endToken)
                                          : SyntaxFactory::CrefParameterList(startToken, frame.list, endToken);
    _pool.Free(frame.list);
    return result;
}

/// Parse an element of a cref parameter list.
/// "ref", "ref readonly", "in", "out" work, but "params", "this", and "__arglist" don't.
GreenNode *DocumentationCommentParser::ParseCrefParameter() {
    static const CsDocCrefParameterOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DocumentationCommentParser *>(context)->CurrentToken()->kind);
        },
        [](void *context) -> void * { return static_cast<DocumentationCommentParser *>(context)->EatToken(); },
        [](void *context, void *refKind, void *modifier) -> void * {
            auto *parser = static_cast<DocumentationCommentParser *>(context);
            GreenNode *misplaced = parser->AddErrorAsWarning(static_cast<GreenNode *>(modifier),
                                                              ErrorCode::ERR_RefReadOnlyWrongOrdering);
            return parser->AddTrailingSkippedSyntax(static_cast<GreenNode *>(refKind), misplaced);
        },
        [](void *context) -> void * { return static_cast<DocumentationCommentParser *>(context)->ParseCrefType(false); },
    };
    CsDocCrefParameter result;
    cs_doc_parse_cref_parameter(&ops, this, &result);
    return SyntaxFactory::CrefParameter(static_cast<GreenNode *>(result.ref_kind),
                                        static_cast<GreenNode *>(result.readonly_token),
                                        static_cast<GreenNode *>(result.type));
}

/// Parse an identifier, optionally followed by an angle-bracketed list of type parameters.
GreenNode *DocumentationCommentParser::ParseCrefName(bool typeArgumentsMustBeIdentifiers) {
    GreenNode *identifierToken = EatToken(SyntaxKind::IdentifierToken);

    if (CurrentToken()->kind != SyntaxKind::LessThanToken) {
        return SyntaxFactory::IdentifierName(identifierToken);
    }

    return SyntaxFactory::GenericName(identifierToken, ParseTypeArguments(typeArgumentsMustBeIdentifiers));
}

GreenNode *DocumentationCommentParser::ParseTypeArguments(bool typeArgumentsMustBeIdentifiers) {
    CS_ASSERT(CurrentToken()->kind == SyntaxKind::LessThanToken);
    struct State {
        DocumentationCommentParser *parser;
        SeparatedSyntaxListBuilder list;
    } frame{this, {}};
    static const CsDocCrefArgumentOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind kind) -> void * {
            auto &state = *static_cast<State *>(context);
            if (kind != CS_SYNTAX_KIND_None) return state.parser->EatToken(static_cast<SyntaxKind>(kind));
            GreenNode *open = state.parser->EatToken();
            state.list = state.parser->_pool.AllocateSeparated();
            return open;
        },
        [](void *context, bool identifiersOnly) -> void * {
            return static_cast<State *>(context)->parser->ParseCrefType(identifiersOnly);
        },
        [](const void *node) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(node)->kind); },
        [](void *context, void *node) -> void * {
            SyntaxDiagnosticInfo inner;
            inner.code = ErrorCode::ERR_TypeParamMustBeIdentifier;
            std::string number = std::to_string(static_cast<int>(inner.code));
            while (number.size() < 4) number.insert(number.begin(), '0');
            return static_cast<State *>(context)->parser->AddError(
                static_cast<GreenNode *>(node), ErrorCode::WRN_ErrorOverride,
                {ArgText(ToUtf16(FormatDiagnosticMessage(inner))), ArgText(ToUtf16(number))});
        },
        [](void *context, void *node, bool separator) {
            auto &list = static_cast<State *>(context)->list;
            auto *item = static_cast<GreenNode *>(node);
            if (separator) list.AddSeparator(item);
            else list.Add(item);
        },
    };
    void *open;
    void *close;
    cs_doc_parse_cref_arguments(&ops, &frame, typeArgumentsMustBeIdentifiers, &open, &close);
    GreenNode *openToken = CheckFeatureAvailability(static_cast<GreenNode *>(open));  // IDS_FeatureGenerics
    GreenNode *result = SyntaxFactory::TypeArgumentList(openToken, frame.list, static_cast<GreenNode *>(close));
    _pool.Free(frame.list);
    return result;
}

/// Parse a type.  May include an alias, a predefined type, and/or a qualified name.
/// Pointer, nullable, or array types are only allowed if typeArgumentsMustBeIdentifiers is false.
/// Leaves a dot and a name unconsumed if the name is not followed by another dot
/// and checkForMember is true.
GreenNode *DocumentationCommentParser::ParseCrefType(bool typeArgumentsMustBeIdentifiers, bool checkForMember) {
    GreenNode *typeWithoutSuffix = ParseCrefTypeHelper(typeArgumentsMustBeIdentifiers, checkForMember);
    return typeArgumentsMustBeIdentifiers ? typeWithoutSuffix : ParseCrefTypeSuffix(typeWithoutSuffix);
}

/// Parse a type.  May include an alias, a predefined type, and/or a qualified name.
/// No pointer, nullable, or array types.
/// Leaves a dot and a name unconsumed if the name is not followed by another dot
/// and checkForMember is true.
GreenNode *DocumentationCommentParser::ParseCrefTypeHelper(bool typeArgumentsMustBeIdentifiers, bool checkForMember) {
    struct State {
        DocumentationCommentParser *parser;
        ResetPoint reset;
    } frame{this, {}};
    static const CsDocCrefTypeOps ops{
        [](void *context, int offset) {
            auto *parser = static_cast<State *>(context)->parser;
            auto *token = offset == 0 ? parser->CurrentToken() : parser->PeekToken(offset);
            return static_cast<CsSyntaxKind>(token->kind);
        },
        [](void *context) -> void * { return static_cast<State *>(context)->parser->EatToken(); },
        [](void *context, bool identifiersOnly) -> void * {
            return static_cast<State *>(context)->parser->ParseCrefName(identifiersOnly);
        },
        [](const void *node) { return static_cast<const GreenNode *>(node)->IsMissing(); },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.reset = state.parser->GetResetPoint();
        },
        [](void *context, bool rewind) {
            auto &state = *static_cast<State *>(context);
            if (rewind) state.parser->Reset(state.reset);
            state.parser->Release(state.reset);
        },
        [](void *token) -> void * { return SyntaxFactory::PredefinedType(static_cast<GreenNode *>(token)); },
        [](void *token) -> void * {
            auto *alias = static_cast<GreenNode *>(token);
            if (alias->contextual_kind == SyntaxKind::GlobalKeyword) alias = ConvertToKeyword(alias);
            return SyntaxFactory::IdentifierName(CheckFeatureAvailability(alias));  // IDS_FeatureGlobalNamespace
        },
        [](void *left, void *delimiter, void *right, bool alias) -> void * {
            auto *prefix = static_cast<GreenNode *>(left);
            auto *separator = static_cast<GreenNode *>(delimiter);
            auto *name = static_cast<GreenNode *>(right);
            return alias ? SyntaxFactory::AliasQualifiedName(prefix, separator, name)
                         : SyntaxFactory::QualifiedName(prefix, separator, name);
        },
    };
    return static_cast<GreenNode *>(cs_doc_parse_cref_type(&ops, &frame, typeArgumentsMustBeIdentifiers, checkForMember));
}

/// Once the name part of a type (including type parameter/argument lists) is parsed,
/// we need to consume ?, *, and rank specifiers.
GreenNode *DocumentationCommentParser::ParseCrefTypeSuffix(GreenNode *type) {
    struct State {
        DocumentationCommentParser *parser;
        GreenNode *omitted;
        SyntaxListBuilder ranks;
        SeparatedSyntaxListBuilder dimensions;
    } frame{this, nullptr, {}, {}};
    static const CsDocCrefSuffixOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<State *>(context)->parser->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind expected) -> void * {
            auto *parser = static_cast<State *>(context)->parser;
            return expected == CS_SYNTAX_KIND_None ? parser->EatToken()
                                                   : parser->EatToken(static_cast<SyntaxKind>(expected));
        },
        [](void *kind, void *token, CsSyntaxKind suffix) -> void * {
            auto *element = static_cast<GreenNode *>(kind);
            auto *symbol = static_cast<GreenNode *>(token);
            return suffix == CS_SYNTAX_KIND_QuestionToken ? SyntaxFactory::NullableType(element, symbol)
                                                         : SyntaxFactory::PointerType(element, symbol);
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.omitted = SyntaxFactory::OmittedArraySizeExpression(
                SyntaxFactory::Token(SyntaxKind::OmittedArraySizeExpressionToken));
            state.ranks = state.parser->_pool.Allocate();
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            state.dimensions = state.parser->_pool.AllocateSeparated();
        },
        [](void *context, void *comma) {
            auto &state = *static_cast<State *>(context);
            state.dimensions.Add(state.omitted);
            if (comma) state.dimensions.AddSeparator(static_cast<GreenNode *>(comma));
        },
        [](void *context, void *open, void *close) {
            auto &state = *static_cast<State *>(context);
            state.ranks.Add(SyntaxFactory::ArrayRankSpecifier(static_cast<GreenNode *>(open),
                                                             state.dimensions, static_cast<GreenNode *>(close)));
            state.parser->_pool.Free(state.dimensions);
        },
        [](void *context, void *element) -> void * {
            auto &state = *static_cast<State *>(context);
            GreenNode *array = SyntaxFactory::ArrayType(static_cast<GreenNode *>(element), state.ranks);
            state.parser->_pool.Free(state.ranks);
            return array;
        },
    };
    return static_cast<GreenNode *>(cs_doc_parse_cref_suffix(&ops, &frame, type));
}

/// Ends at appropriate quotation mark, EOF, or EndOfDocumentationComment.
bool DocumentationCommentParser::IsEndOfCrefAttribute() {
    const GreenNode *token = CurrentToken();
    const LexerMode mode = this->Mode();
    return cs_doc_attribute_end(static_cast<CsSyntaxKind>(token->kind), {token->Text_().data(), token->Text_().size()},
                                (mode & LexerMode::XmlCrefQuote) == LexerMode::XmlCrefQuote,
                                (mode & LexerMode::XmlCrefDoubleQuote) == LexerMode::XmlCrefDoubleQuote);
}

/// Convenience method for checking the mode.
bool DocumentationCommentParser::InCref() const {
    LexerMode m = this->Mode() & (LexerMode::XmlCrefDoubleQuote | LexerMode::XmlCrefQuote);
    return m == LexerMode::XmlCrefQuote || m == LexerMode::XmlCrefDoubleQuote;
}

// --- Name attribute values ----------------------------------------------------------------------------

GreenNode *DocumentationCommentParser::ParseNameAttributeValue() {
    // Never report a parse error - just fail to bind the name later on.
    GreenNode *identifierToken = this->EatToken(SyntaxKind::IdentifierToken, /*reportError*/ false);

    return SyntaxFactory::IdentifierName(RecoverAttributeValue(identifierToken, false));
}

GreenNode *DocumentationCommentParser::RecoverAttributeValue(GreenNode *node, bool cref) {
    struct State {
        DocumentationCommentParser *parser;
        bool cref;
        SyntaxListBuilder skipped;
    } frame{this, cref, {}};
    static const CsDocValueRecoveryOps ops{
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            return state.cref ? state.parser->IsEndOfCrefAttribute() : state.parser->IsEndOfNameAttribute();
        },
        [](void *context) {
            auto &state = *static_cast<State *>(context);
            if (state.skipped.IsNull()) state.skipped = state.parser->_pool.Allocate();
            state.skipped.Add(state.parser->EatToken());
        },
        [](void *context, void *original) -> void * {
            auto &state = *static_cast<State *>(context);
            GreenNode *result = state.parser->AddTrailingSkippedSyntax(static_cast<GreenNode *>(original),
                                                                       state.skipped.ToListNode());
            state.parser->_pool.Free(state.skipped);
            return result;
        },
    };
    return static_cast<GreenNode *>(cs_doc_recover_value(&ops, &frame, node));
}

/// Ends at appropriate quotation mark, EOF, or EndOfDocumentationComment.
bool DocumentationCommentParser::IsEndOfNameAttribute() {
    const GreenNode *token = CurrentToken();
    const LexerMode mode = this->Mode();
    return cs_doc_attribute_end(static_cast<CsSyntaxKind>(token->kind), {token->Text_().data(), token->Text_().size()},
                                (mode & LexerMode::XmlNameQuote) == LexerMode::XmlNameQuote,
                                (mode & LexerMode::XmlNameDoubleQuote) == LexerMode::XmlNameDoubleQuote);
}

}  // namespace csharp
