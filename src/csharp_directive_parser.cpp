// DirectiveParser.cs (Roslyn, MIT, (c) .NET Foundation and Contributors): the preprocessor directive parser.
// Method for method, in the C# file's order. The options are fixed (csharp_parser_internal.h): Regular source
// (so #r / #load always report "only allowed in scripts"), no FileBasedProgram feature (#! and #: always
// report), LanguageVersion.Preview (#nullable / #pragma feature checks pass), no predefined symbols.

#include "csharp_parser_internal.h"

namespace csharp {

namespace {

/** @brief GreenNode.WriteTo(writer, leading, trailing): the text of a node, optionally without the first
 *         token's leading / the last token's trailing trivia. */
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

std::u16string ToFullString(const GreenNode *node) {
    std::u16string s;
    WriteTo(s, node, true, true);
    return s;
}

/** @brief SyntaxList.Concat(left, right) (the internal green-list concatenation). */
GreenNode *Concat(GreenNode *left, GreenNode *right) {
    if (left == nullptr) return right;
    if (right == nullptr) return left;
    SyntaxListBuilder b = SyntaxListBuilder::Create();
    b.Add(left);   // a list is added item by item
    b.Add(right);
    return b.ToListNode();
}

/** @brief `(int)token.Value` of a directive numeric literal (always lexed as System.Int32 in directives). */
int Int32Value(const GreenNode *token) {
    if (token->value == nullptr) return 0;
    return static_cast<int32_t>(static_cast<uint32_t>(token->value->bits));
}

GreenNode *WithoutDiagnosticsGreen(GreenNode *node) { return WithDiagnosticsGreen(node, nullptr, 0); }

}  // namespace

DirectiveParser::DirectiveParser(Lexer *lexer_) : SyntaxParser(lexer_, LexerMode::Directive, /*allowModeReset*/ false) {}

void DirectiveParser::ReInitialize(DirectiveStack context) {
    SyntaxParser::ReInitialize();
    _context = std::move(context);
}

GreenNode *DirectiveParser::ParseDirective(bool isActive, bool endIsActive, bool isFollowingToken) {
    int hashPosition = lexer->TextWindow.Position();
    GreenNode *hash = this->EatToken(SyntaxKind::HashToken, false);

    // The behavior of these directives when isActive is false is somewhat complicated.
    // The key functions in the native compiler are ScanPreprocessorIfSection and
    // ScanAndIgnoreDirective in CSourceData::CPreprocessor.
    // Key points:
    //   1) #error, #warning, #line, and #pragma have no effect and produce no diagnostics.
    //   2) #if, #else, #elif, #endif, #region, and #endregion must still nest correctly.
    //   3) #define and #undef produce diagnostics but have no effect.
    // #reference, #load and #! are new, but they do not require nesting behavior, so we'll
    // ignore their diagnostics (as in (1) above).

    GreenNode *result;
    SyntaxKind contextualKind = this->CurrentToken()->contextual_kind;
    switch (cs_directive_parse_kind(static_cast<CsSyntaxKind>(contextualKind),
                                    hash->GetTrailingTrivia() != nullptr)) {
        case CS_SYNTAX_KIND_IfKeyword:
        case CS_SYNTAX_KIND_ElifKeyword:
        case CS_SYNTAX_KIND_ElseKeyword:
        case CS_SYNTAX_KIND_EndIfKeyword:
        case CS_SYNTAX_KIND_RegionKeyword:
        case CS_SYNTAX_KIND_EndRegionKeyword:
            result = this->ParseConditionalDirective(hash, this->EatContextualToken(contextualKind),
                                                     isActive, endIsActive);
            break;

        case CS_SYNTAX_KIND_DefineKeyword:
            result = this->ParseDefineOrUndefDirective(hash, this->EatContextualToken(contextualKind), isActive,
                                                       isFollowingToken);
            break;

        case CS_SYNTAX_KIND_ErrorKeyword:
            result = this->ParseErrorOrWarningDirective(hash, this->EatContextualToken(contextualKind), isActive);
            break;

        case CS_SYNTAX_KIND_LineKeyword: {
            GreenNode *lineKeyword = this->EatContextualToken(contextualKind);
            result = this->ParseLineDirective(hash, lineKeyword, isActive);
            break;
        }

        case CS_SYNTAX_KIND_PragmaKeyword:
            result = this->ParsePragmaDirective(hash, this->EatContextualToken(contextualKind), isActive);
            break;

        case CS_SYNTAX_KIND_ReferenceKeyword:
        case CS_SYNTAX_KIND_LoadKeyword:
            result = this->ParseScriptFileDirective(hash, this->EatContextualToken(contextualKind), isActive);
            break;

        case CS_SYNTAX_KIND_NullableKeyword:
            result = this->ParseNullableDirective(hash, this->EatContextualToken(contextualKind), isActive);
            break;

        case CS_SYNTAX_KIND_ExclamationToken:
            if (hashPosition != 0 || hash->GetTrailingTrivia() != nullptr) {
                hash = this->AddError(hash, ErrorCode::ERR_BadDirectivePlacement);
            }
            result = this->ParseShebangDirective(hash, this->EatToken(SyntaxKind::ExclamationToken), isActive);
            break;

        case CS_SYNTAX_KIND_ColonToken:
            result = this->ParseIgnoredDirective(hash, this->EatToken(SyntaxKind::ColonToken), isActive,
                                                 isFollowingToken);
            break;

        default: {
            CsDirectiveSymbol unknown;
            cs_directive_parse_unknown(&TokenOps(), this, hash, &unknown);
            result = SyntaxFactory::BadDirectiveTrivia(static_cast<GreenNode *>(unknown.prefix),
                                                        static_cast<GreenNode *>(unknown.name),
                                                        static_cast<GreenNode *>(unknown.end), isActive);
            break;
        }
    }

    return result;
}

GreenNode *DirectiveParser::ParseConditionalDirective(GreenNode *hash, GreenNode *keyword, bool isActive,
                                                       bool endIsActive) {
    static const CsDirectiveConditionalOps ops{
        [](void *context) -> void * { return static_cast<DirectiveParser *>(context)->ParseExpression(); },
        [](void *context, bool optionalMessage) -> void * {
            auto *parser = static_cast<DirectiveParser *>(context);
            return optionalMessage ? parser->ParseEndOfDirectiveWithOptionalPreprocessingMessage()
                                   : parser->ParseEndOfDirective(false);
        },
        [](void *context, void *expression) {
            return static_cast<DirectiveParser *>(context)->EvaluateBool(static_cast<GreenNode *>(expression));
        },
        [](void *end, void *expression) -> void * {
            auto *eod = static_cast<GreenNode *>(end);
            auto *expr = static_cast<GreenNode *>(expression);
            return TokenWithLeadingTrivia(
                eod, Concat(SyntaxFactory::DisabledText(CurrentArena()->CopyText(ToFullString(expr))),
                            eod->GetLeadingTrivia()));
        },
    };
    CsDirectiveConditional parsed;
    cs_directive_parse_conditional(&ops, this, _context.state_, static_cast<CsSyntaxKind>(keyword->kind),
                                   isActive, endIsActive, &parsed);

    auto *end = static_cast<GreenNode *>(parsed.end);
    auto *expr = static_cast<GreenNode *>(parsed.expression);
    if (parsed.diagnostic != 0) {
        return this->AddError(SyntaxFactory::BadDirectiveTrivia(hash, keyword, end, parsed.active),
                              static_cast<ErrorCode>(parsed.diagnostic));
    }
    switch (keyword->kind) {
        case SyntaxKind::IfKeyword:
            return SyntaxFactory::IfDirectiveTrivia(hash, keyword, expr, end, parsed.active, parsed.taken,
                                                    parsed.condition);
        case SyntaxKind::ElifKeyword:
            return SyntaxFactory::ElifDirectiveTrivia(hash, keyword, expr, end, parsed.active, parsed.taken,
                                                      parsed.condition);
        case SyntaxKind::ElseKeyword:
            return SyntaxFactory::ElseDirectiveTrivia(hash, keyword, end, parsed.active, parsed.taken);
        case SyntaxKind::EndIfKeyword:
            return SyntaxFactory::EndIfDirectiveTrivia(hash, keyword, end, parsed.active);
        case SyntaxKind::RegionKeyword:
            return SyntaxFactory::RegionDirectiveTrivia(hash, keyword, end, parsed.active);
        default:
            return SyntaxFactory::EndRegionDirectiveTrivia(hash, keyword, end, parsed.active);
    }
}

GreenNode *DirectiveParser::ParseDefineOrUndefDirective(GreenNode *hash, GreenNode *keyword, bool isActive,
                                                        bool isFollowingToken) {
    CsDirectiveSymbol symbol;
    cs_directive_parse_symbol(
        &TokenOps(), this, keyword, isFollowingToken,
        [](void *token) -> void * { return TruncateIdentifier(static_cast<GreenNode *>(token)); }, &symbol);
    keyword = static_cast<GreenNode *>(symbol.prefix);
    auto *name = static_cast<GreenNode *>(symbol.name);
    auto *end = static_cast<GreenNode *>(symbol.end);
    if (keyword->kind == SyntaxKind::DefineKeyword) {
        return SyntaxFactory::DefineDirectiveTrivia(hash, keyword, name, end, isActive);
    } else {
        return SyntaxFactory::UndefDirectiveTrivia(hash, keyword, name, end, isActive);
    }
}

/// An error/warning directive tells the compiler to indicate a syntactic error/warning
/// at the current location.
///
/// Format: #error Error message string
/// Resulting message: from the first non-whitespace character after the directive
/// keyword until the end of the directive (aka EOD) at the line break or EOF.
/// Resulting span: [first non-whitespace char, EOD)
GreenNode *DirectiveParser::ParseErrorOrWarningDirective(GreenNode *hash, GreenNode *keyword, bool isActive) {
    GreenNode *eod = this->ParseEndOfDirectiveWithOptionalPreprocessingMessage();
    bool isError = keyword->kind == SyntaxKind::ErrorKeyword;
    if (isActive) {
        static const CsDirectiveMessageOps ops{
            [](const void *list) { return static_cast<const SyntaxList *>(list)->Count(); },
            [](const void *list, int index) -> const void * { return (*static_cast<const SyntaxList *>(list))[index]; },
            [](const void *node) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode *>(node)->kind); },
            [](void *buffer, const void *node) {
                auto *trivia = static_cast<const GreenNode *>(node);
                WriteTo(*static_cast<std::u16string *>(buffer), trivia, true, true);
                return trivia->full_width;
            },
        };
        std::u16string text;
        const SyntaxList trailing(keyword->GetTrailingTrivia());
        const SyntaxList leading(eod->GetLeadingTrivia());
        const int width = cs_directive_message(&ops, &trailing, &leading, &text);
        const auto kind = static_cast<CsSyntaxKind>(keyword->kind);
        const auto error = static_cast<ErrorCode>(cs_directive_message_error(kind));

        // The diagnostic is relative to the end token's start and can include keyword trivia.
        eod = this->AddError(eod, -width, width, error, {ArgText(text)});
        if (cs_directive_message_is_version(kind, {text.data(), text.size()})) {
            // Report the version this port follows and the selected Preview language version.
            eod = this->AddError(eod, -width, width, ErrorCode::ERR_CompilerAndLanguageVersion,
                                 {u"5.6.0-2.26329.109 (35b593be)", u"preview", u""});
        }
    }

    if (isError) {
        return SyntaxFactory::ErrorDirectiveTrivia(hash, keyword, eod, isActive);
    } else {
        return SyntaxFactory::WarningDirectiveTrivia(hash, keyword, eod, isActive);
    }
}

const CsDirectiveTokenOps &DirectiveParser::TokenOps() {
    static const CsDirectiveTokenOps ops{
        [](void *context) -> void * {
            return static_cast<DirectiveParser *>(context)->CurrentToken();
        },
        [](void *context, CsSyntaxKind expected, unsigned diagnostic, bool report) -> void * {
            auto *parser = static_cast<DirectiveParser *>(context);
            if (expected == CS_SYNTAX_KIND_None) return parser->EatToken();
            auto kind = static_cast<SyntaxKind>(expected);
            if (diagnostic == 0) return parser->EatToken(kind, report);
            return parser->EatToken(kind, static_cast<ErrorCode>(diagnostic), report);
        },
        [](const void *data) {
            auto *token = static_cast<const GreenNode *>(data);
            return CsDirectiveToken{static_cast<CsSyntaxKind>(token->kind), token->IsMissing(),
                                    token->GetLeadingTriviaWidth() > 0, token->GetTrailingTriviaWidth() > 0,
                                    token->kind == SyntaxKind::NumericLiteralToken ? Int32Value(token) : 0,
                                    static_cast<CsSyntaxKind>(token->contextual_kind), token->ContainsDiagnostics(),
                                    {token->ValueText_().data(), token->ValueText_().size()}};
        },
        [](void *context, void *node, unsigned diagnostic) -> void * {
            return static_cast<DirectiveParser *>(context)->AddError(static_cast<GreenNode *>(node),
                                                                     static_cast<ErrorCode>(diagnostic));
        },
        [](void *open, void *line, void *comma, void *character, void *close) -> void * {
            return SyntaxFactory::LineDirectivePosition(static_cast<GreenNode *>(open), static_cast<GreenNode *>(line),
                                                        static_cast<GreenNode *>(comma), static_cast<GreenNode *>(character),
                                                        static_cast<GreenNode *>(close));
        },
        [](void *context, bool ignoreErrors, bool afterPragma, bool afterLineNumber) -> void * {
            return static_cast<DirectiveParser *>(context)->ParseEndOfDirective(ignoreErrors, afterPragma,
                                                                                afterLineNumber);
        },
        [](void *context, CsSyntaxKind expected) -> void * {
            return static_cast<DirectiveParser *>(context)->EatContextualToken(static_cast<SyntaxKind>(expected));
        },
    };
    return ops;
}

GreenNode *DirectiveParser::ParseLineDirective(GreenNode *hash, GreenNode *keyword, bool isActive) {
    CsDirectiveLine result;
    const bool span = cs_directive_parse_line(&TokenOps(), this, keyword, isActive, &result);
    auto *file = static_cast<GreenNode *>(result.file);
    auto *end = static_cast<GreenNode *>(result.end);
    if (!span) {
        return SyntaxFactory::LineDirectiveTrivia(hash, keyword, static_cast<GreenNode *>(result.line), file, end,
                                                  isActive);
    }
    return SyntaxFactory::LineSpanDirectiveTrivia(hash, keyword, static_cast<GreenNode *>(result.start),
                                                  static_cast<GreenNode *>(result.minus),
                                                  static_cast<GreenNode *>(result.end_position),
                                                  static_cast<GreenNode *>(result.offset), file, end, isActive);
}

GreenNode *DirectiveParser::ParseScriptFileDirective(GreenNode *hash, GreenNode *keyword, bool isActive) {
    CsDirectiveScriptFile result;
    const bool load = cs_directive_parse_script_file(&TokenOps(), this, keyword, isActive, &result);
    auto *file = static_cast<GreenNode *>(result.file);
    auto *end = static_cast<GreenNode *>(result.end);
    keyword = static_cast<GreenNode *>(result.keyword);
    return load ? SyntaxFactory::LoadDirectiveTrivia(hash, keyword, file, end, isActive)
                : SyntaxFactory::ReferenceDirectiveTrivia(hash, keyword, file, end, isActive);
}

GreenNode *DirectiveParser::ParseNullableDirective(GreenNode *hash, GreenNode *token, bool isActive) {
    if (isActive) {
        token = CheckFeatureAvailability(token);  // MessageID.IDS_FeatureNullableReferenceTypes
    }

    CsDirectiveNullable result;
    cs_directive_parse_nullable(&TokenOps(), this, isActive, &result);
    return SyntaxFactory::NullableDirectiveTrivia(hash, token, static_cast<GreenNode *>(result.setting),
                                                  static_cast<GreenNode *>(result.target),
                                                  static_cast<GreenNode *>(result.end), isActive);
}

GreenNode *DirectiveParser::ParsePragmaDirective(GreenNode *hash, GreenNode *pragma, bool isActive) {
    if (isActive) {
        pragma = CheckFeatureAvailability(pragma);  // MessageID.IDS_FeaturePragma
    }

    SeparatedSyntaxListBuilder ids;
    auto addId = [](void *data, void *value, CsSyntaxKind kind) {
        auto &list = *static_cast<SeparatedSyntaxListBuilder *>(data);
        auto *token = static_cast<GreenNode *>(value);
        if (list.IsNull()) list = SyntaxListBuilder::Create();
        if (kind == CS_SYNTAX_KIND_CommaToken) {
            list.AddSeparator(token);
        } else if (kind == CS_SYNTAX_KIND_IdentifierToken) {
            list.Add(SyntaxFactory::IdentifierName(token));
        } else {
            list.Add(SyntaxFactory::LiteralExpression(SyntaxKind::NumericLiteralExpression, token));
        }
    };

    CsDirectivePragma result;
    const bool checksum = cs_directive_parse_pragma(&TokenOps(), this, isActive, addId, &ids, &result);
    auto *keyword = static_cast<GreenNode *>(result.keyword);
    auto *end = static_cast<GreenNode *>(result.end);
    if (checksum) {
        return SyntaxFactory::PragmaChecksumDirectiveTrivia(hash, pragma, keyword,
                                                            static_cast<GreenNode *>(result.file),
                                                            static_cast<GreenNode *>(result.guid),
                                                            static_cast<GreenNode *>(result.bytes), end, isActive);
    }
    return SyntaxFactory::PragmaWarningDirectiveTrivia(hash, pragma, keyword, static_cast<GreenNode *>(result.style),
                                                       ids.ToList(), end, isActive);
}

GreenNode *DirectiveParser::ParseShebangDirective(GreenNode *hash, GreenNode *exclamation, bool isActive) {
    exclamation = static_cast<GreenNode *>(
        cs_directive_keyword_placement(&TokenOps(), this, exclamation, isActive, false, false));

    return SyntaxFactory::ShebangDirectiveTrivia(hash, exclamation, this->ParseEndOfDirectiveWithOptionalPreprocessingMessage(),
                                                 isActive);
}

GreenNode *DirectiveParser::ParseIgnoredDirective(GreenNode *hash, GreenNode *colon, bool isActive,
                                                  bool isFollowingToken) {
    colon = static_cast<GreenNode *>(cs_directive_keyword_placement(
        &TokenOps(), this, colon, isActive, isFollowingToken, _context.SeenAnyIfDirectives()));

    GreenNode *content = nullptr;
    GreenNode *endOfDirective = this->lexer->LexEndOfDirectiveWithOptionalContent(content);
    return SyntaxFactory::IgnoredDirectiveTrivia(hash, colon, content, endOfDirective, isActive);
}

GreenNode *DirectiveParser::ParseEndOfDirectiveWithOptionalPreprocessingMessage() {
    return this->lexer->LexEndOfDirectiveWithOptionalPreprocessingMessage();
}

GreenNode *DirectiveParser::ParseEndOfDirective(bool ignoreErrors, bool afterPragma, bool afterLineNumber) {
    struct Recovery {
        DirectiveParser *parser;
        SyntaxListBuilder skippedTokens;
    } recovery{this, {}};
    static const CsDirectiveEndOps ops{
        [](void *context) {
            auto &state = *static_cast<Recovery *>(context);
            return static_cast<CsSyntaxKind>(state.parser->CurrentToken()->kind);
        },
        [](void *context, unsigned diagnostic) {
            auto &state = *static_cast<Recovery *>(context);
            if (state.skippedTokens.IsNull()) state.skippedTokens = SyntaxListBuilder::Create();
            GreenNode *token = WithoutDiagnosticsGreen(state.parser->EatToken());
            if (diagnostic != 0) token = state.parser->AddError(token, static_cast<ErrorCode>(diagnostic));
            state.skippedTokens.Add(token);
        },
        [](void *context, bool consumeEnd) -> void * {
            auto &state = *static_cast<Recovery *>(context);
            GreenNode *end = consumeEnd ? state.parser->EatToken() : SyntaxFactory::Token(SyntaxKind::EndOfDirectiveToken);
            if (!state.skippedTokens.IsNull()) {
                end = TokenWithLeadingTrivia(end, SyntaxFactory::SkippedTokensTrivia(state.skippedTokens.ToList()));
            }
            return end;
        },
    };
    return static_cast<GreenNode *>(cs_directive_parse_end(&ops, &recovery, ignoreErrors, afterPragma, afterLineNumber));
}

GreenNode *DirectiveParser::ParseExpression() {
    static const CsDirectiveParseOps ops{
        [](void *context) {
            return static_cast<CsSyntaxKind>(static_cast<DirectiveParser *>(context)->CurrentToken()->kind);
        },
        [](void *context, CsSyntaxKind expected) -> void * {
            auto *parser = static_cast<DirectiveParser *>(context);
            return expected == CS_SYNTAX_KIND_None
                       ? parser->EatToken()
                       : parser->EatToken(static_cast<SyntaxKind>(expected));
        },
        [](void *context, bool valid) -> void * {
            auto *parser = static_cast<DirectiveParser *>(context);
            GreenNode *identifier = valid
                                        ? TruncateIdentifier(parser->EatToken())
                                        : parser->EatToken(SyntaxKind::IdentifierToken, ErrorCode::ERR_InvalidPreprocExpr);
            return SyntaxFactory::IdentifierName(identifier);
        },
        [](CsSyntaxKind rawKind, void *first, void *second, void *third) -> void * {
            const auto kind = static_cast<SyntaxKind>(rawKind);
            auto *a = static_cast<GreenNode *>(first);
            auto *b = static_cast<GreenNode *>(second);
            auto *c = static_cast<GreenNode *>(third);
            switch (kind) {
                case SyntaxKind::LogicalNotExpression:
                    return SyntaxFactory::PrefixUnaryExpression(kind, a, b);
                case SyntaxKind::ParenthesizedExpression:
                    return SyntaxFactory::ParenthesizedExpression(a, b, c);
                case SyntaxKind::TrueLiteralExpression:
                case SyntaxKind::FalseLiteralExpression:
                    return SyntaxFactory::LiteralExpression(kind, a);
                default:
                    return SyntaxFactory::BinaryExpression(kind, a, b, c);
            }
        },
    };
    return static_cast<GreenNode *>(cs_directive_parse_expression(&ops, this));
}

// Ignore everything after the 128th character by setting the value text of the token
// from the prefix.  This is for backwards compatibility with Dev 10.
GreenNode *DirectiveParser::TruncateIdentifier(GreenNode *identifier) {
    const size_t limit = cs_directive_identifier_limit();
    if (identifier->Width() > static_cast<int>(limit)) {
        GreenNode *leading = identifier->GetLeadingTrivia();
        GreenNode *trailing = identifier->GetTrailingTrivia();

        Text text = identifier->Text_();
        Text identifierPart = text.substr(0, limit);

        identifier = SyntaxFactory::Identifier(SyntaxKind::IdentifierToken, leading, text, identifierPart, trailing);
    }
    return identifier;
}

bool DirectiveParser::EvaluateBool(GreenNode *expr) {
    static const CsDirectiveExprOps ops{
        [](const void* data) { return static_cast<CsSyntaxKind>(static_cast<const GreenNode*>(data)->kind); },
        [](const void* data, CsDirectiveExprField role) -> const void* {
            static constexpr Field fields[]{Field::Expression, Field::Left, Field::Right, Field::Operand, Field::Token};
            return GetField(static_cast<const GreenNode*>(data), fields[role]);
        },
        [](const void* data) {
            const GreenNode* token = GetField(static_cast<const GreenNode*>(data), Field::Identifier);
            const Text text = token ? token->ValueText_() : Text();
            return CsFactText{text.data(), text.size()};
        },
        [](const void* data, CsFactText name) {
            const auto& context = *static_cast<const DirectiveStack*>(data);
            return context.IsDefined(name.data ? Text(name.data, name.length) : Text()) == DefineState::Defined;
        },
    };
    return cs_directive_eval(&ops, &_context, expr);
}

}  // namespace csharp
