// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

CsGreenText cs_xml_error_name(CsXmlParseErrorCode code) {
    switch (code) {
        case CS_XML_PARSE_ERROR_CODE_XML_RefUndefinedEntity_1: return CS_TEXT(u"XML_RefUndefinedEntity_1");
        case CS_XML_PARSE_ERROR_CODE_XML_InvalidCharEntity: return CS_TEXT(u"XML_InvalidCharEntity");
        case CS_XML_PARSE_ERROR_CODE_XML_InvalidUnicodeChar: return CS_TEXT(u"XML_InvalidUnicodeChar");
        case CS_XML_PARSE_ERROR_CODE_XML_InvalidWhitespace: return CS_TEXT(u"XML_InvalidWhitespace");
        case CS_XML_PARSE_ERROR_CODE_XML_MissingEqualsAttribute: return CS_TEXT(u"XML_MissingEqualsAttribute");
        case CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoStartQuote: return CS_TEXT(u"XML_StringLiteralNoStartQuote");
        case CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNoEndQuote: return CS_TEXT(u"XML_StringLiteralNoEndQuote");
        case CS_XML_PARSE_ERROR_CODE_XML_StringLiteralNonAsciiQuote: return CS_TEXT(u"XML_StringLiteralNonAsciiQuote");
        case CS_XML_PARSE_ERROR_CODE_XML_LessThanInAttributeValue: return CS_TEXT(u"XML_LessThanInAttributeValue");
        case CS_XML_PARSE_ERROR_CODE_XML_IncorrectComment: return CS_TEXT(u"XML_IncorrectComment");
        case CS_XML_PARSE_ERROR_CODE_XML_ElementTypeMatch: return CS_TEXT(u"XML_ElementTypeMatch");
        case CS_XML_PARSE_ERROR_CODE_XML_DuplicateAttribute: return CS_TEXT(u"XML_DuplicateAttribute");
        case CS_XML_PARSE_ERROR_CODE_XML_WhitespaceMissing: return CS_TEXT(u"XML_WhitespaceMissing");
        case CS_XML_PARSE_ERROR_CODE_XML_EndTagNotExpected: return CS_TEXT(u"XML_EndTagNotExpected");
        case CS_XML_PARSE_ERROR_CODE_XML_CDataEndTagNotAllowed: return CS_TEXT(u"XML_CDataEndTagNotAllowed");
        case CS_XML_PARSE_ERROR_CODE_XML_ExpectedIdentifier: return CS_TEXT(u"XML_ExpectedIdentifier");
        case CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfTag: return CS_TEXT(u"XML_ExpectedEndOfTag");
        case CS_XML_PARSE_ERROR_CODE_XML_InvalidToken: return CS_TEXT(u"XML_InvalidToken");
        case CS_XML_PARSE_ERROR_CODE_XML_ExpectedEndOfXml: return CS_TEXT(u"XML_ExpectedEndOfXml");
        case CS_XML_PARSE_ERROR_CODE_XML_EndTagExpected: return CS_TEXT(u"XML_EndTagExpected");
        default: return CS_TEXT(u"XML_?");
    }
}
void cs_lex_add_xml_error(CsLexer *self, int xmlParseErrorCode, CsErrorArgs args) {
    CsGreenDiagnostic d = {0};
    d.offset = 0;
    d.width = 0;
    d.code = CS_ERROR_WRN_XMLParseError;
    d.args[d.arg_count++] = cs_xml_error_name((CsXmlParseErrorCode)xmlParseErrorCode);
    for (size_t i = 0; i < args.len && d.arg_count < 4; i++)
        d.args[d.arg_count++] = args.items[i];
    cs_lex_add_error_diagnostic(self, d);
}

CsGreenNode *cs_lex_lex_xml_doc_comment(CsLexer *self, CsXmlDocCommentStyle style) {
    CsLexerMode saveMode = self->_mode;
    if (!self->_xmlParser) {
        self->_xmlParser = cs_node_alloc(sizeof(CsParser), alignof(CsParser));
        cs_parser_init(self->_xmlParser, self, CS_LEXER_MODE_XmlDocComment, true);
    }
    cs_document_re_initialize(self->_xmlParser, style == CS_XML_DOC_COMMENT_STYLE_SingleLine
                                                    ? CS_LEXER_MODE_XmlDocCommentStyleSingleLine
                                                    : CS_LEXER_MODE_XmlDocCommentStyleDelimited);
    bool isTerminated = false;
    CsGreenNode *docComment = cs_document_parse_documentation_comment(self->_xmlParser, &isTerminated);
    // We better have finished with the whole comment. There should be error
    // code in the implementation of ParseXmlDocComment that ensures this.
    self->_mode = saveMode;
    if (!isTerminated) {
        // The comment didn't end.  Report an error at the start point.
        // NOTE: report this error even if the DocumentationMode is less than diagnose - the comment
        // would be malformed as a non-doc comment as well.
        cs_lex_add_error_at(self, self->LexemeStartPosition, cs_lex_current_lexeme_width(self),
                            CS_ERROR_ERR_OpenEndedComment);
    }
    return docComment;
}

CsGreenNode *cs_lex_lex_xml_token(CsLexer *self) {
    CsTokenInfo xmlTokenInfo = {0};
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia(self, &leading);
    cs_lex_start(self);
    cs_lex_scan_xml_token(self, &xmlTokenInfo, CS_LEXER_XML_TEXT, 0);
    CsErrors errors = cs_lex_get_errors(self);
    return cs_lex_create(self, &xmlTokenInfo, cs_list_build(leading), NULL, errors);
}

void cs_lex_scan_xml_token(CsLexer *self, CsTokenInfo *info, CsLexerXmlTextMode mode, char16_t quote) {
    const int start = self->TextWindow.position;
    CsLexerXmlToken token = {0};
    cs_lexer_scan_xml_token(&self->TextWindow, mode, cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_End),
                            cs_lex_style_is(self, CS_XML_DOC_COMMENT_STYLE_Delimited), quote, &token);
    info->Kind = token.kind;
    if (info->Kind == CS_SYNTAX_KIND_XmlEntityLiteralToken) {
        cs_lex_scan_xml_entity(self, info);
    } else if (info->Kind == CS_SYNTAX_KIND_XmlTextLiteralNewLineToken) {
        cs_lex_scan_xml_text_literal_new_line_token(self, info);
    } else if (info->Kind == CS_SYNTAX_KIND_IdentifierToken) {
        info->StringValue = info->Text_ = cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start),
                                                        (size_t)(self->TextWindow.position - (start)));
        info->HasStringValue = info->HasText = true;
    } else if (info->Kind == CS_SYNTAX_KIND_XmlTextLiteralToken || token.invalid_text) {
        info->StringValue = info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
        info->HasStringValue = info->HasText = true;
        if (token.unexpected_cdata_end)
            cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_CDataEndTagNotAllowed, (CsErrorArgs){0});
    }
}

void cs_lex_scan_xml_text_literal_new_line_token(CsLexer *self, CsTokenInfo *info) {
    cs_lex_scan_end_of_line(self);
    info->StringValue = info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
    info->HasStringValue = info->HasText = true;
    info->Kind = CS_SYNTAX_KIND_XmlTextLiteralNewLineToken;
    cs_lex_mutate_location(self, CS_XML_DOC_COMMENT_LOCATION_Exterior);
}

void cs_lex_scan_xml_entity(CsLexer *self, CsTokenInfo *info) {
    self->_builder.size = 0;
    CsLexerXmlEntity entity = {0};
    cs_lexer_scan_xml_entity(&self->TextWindow, &entity);
    info->Text_ = cs_lex_get_interned_lexeme_text(self);
    info->HasText = true;
    info->StringValue = entity.length ? cs_lex_intern((CsGreenText){entity.decoded, entity.length}) : info->Text_;
    info->HasStringValue = true;
    switch (entity.issue) {
        case CS_LEXER_ENTITY_UNKNOWN:
            cs_lex_add_xml_error(
                self, CS_XML_PARSE_ERROR_CODE_XML_RefUndefinedEntity_1,
                (CsErrorArgs){.items = {cs_lex_intern((CsGreenText){entity.name.data, entity.name.length})}, .len = 1});
            break;
        case CS_LEXER_ENTITY_INVALID_NUMERIC:
            cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_InvalidCharEntity, (CsErrorArgs){0});
            break;
        case CS_LEXER_ENTITY_INVALID_UNICODE:
            cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_InvalidUnicodeChar, (CsErrorArgs){0});
            break;
        case CS_LEXER_ENTITY_SPACE:
            cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_InvalidWhitespace, (CsErrorArgs){0});
            break;
        case CS_LEXER_ENTITY_INVALID_TOKEN:
            cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_InvalidToken,
                                 (CsErrorArgs){.items = {cs_char_text(entity.argument)}, .len = 1});
            break;
        case CS_LEXER_ENTITY_OK: break;
    }
}

CsGreenNode *cs_lex_lex_xml_element_tag_token(CsLexer *self) {
    CsTokenInfo tagInfo = {0};
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia_with_whitespace(self, &leading);
    cs_lex_start(self);
    cs_lex_scan_xml_token(self, &tagInfo, CS_LEXER_XML_TAG, 0);
    CsErrors errors = cs_lex_get_errors(self);
    // PERF: De-dupe common XML element tags
    if ((!errors.len) && tagInfo.ContextualKind == CS_SYNTAX_KIND_None &&
        tagInfo.Kind == CS_SYNTAX_KIND_IdentifierToken) {
        CsGreenNode *token = cs_xml_lookup_token(self, tagInfo.Text_, leading);
        if (token != NULL) {
            return token;
        }
    }
    return cs_lex_create(self, &tagInfo, cs_list_build(leading), NULL, errors);
}

CsGreenNode *cs_lex_lex_xml_attribute_text_token(CsLexer *self) {
    CsTokenInfo info = {0};
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia(self, &leading);
    cs_lex_start(self);
    cs_lex_scan_xml_token(self, &info, CS_LEXER_XML_ATTRIBUTE,
                          cs_lex_mode_is(self, CS_LEXER_MODE_XmlAttributeTextDoubleQuote) ? u'"' : u'\'');
    CsErrors errors = cs_lex_get_errors(self);
    return cs_lex_create(self, &info, cs_list_build(leading), NULL, errors);
}

CsGreenNode *cs_lex_lex_xml_character(CsLexer *self) {
    CsTokenInfo info = {0};
    // TODO: Dev11 allows C# comments and newlines in cref trivia (DevDiv #530523).
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia_with_whitespace(self, &leading);
    cs_lex_start(self);
    cs_lex_scan_xml_character(self, &info);
    CsErrors errors = cs_lex_get_errors(self);
    return cs_lex_create(self, &info, cs_list_build(leading), NULL, errors);
}

bool cs_lex_scan_xml_character(CsLexer *self, CsTokenInfo *info) {
    char16_t character;
    info->Kind = cs_lexer_scan_xml_character(&self->TextWindow,
                                             cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_End), &character);
    if (info->Kind == CS_SYNTAX_KIND_XmlEntityLiteralToken) {
        cs_lex_scan_xml_entity(self, info);
    } else if (info->Kind == CS_SYNTAX_KIND_XmlTextLiteralToken) {
        info->Text_ = info->StringValue = cs_char_text(character);
        info->HasText = info->HasStringValue = true;
    }
    return true;
}

CsGreenNode *cs_lex_lex_xml_cref_or_name_token(CsLexer *self) {
    CsTokenInfo info = {0};
    // TODO: Dev11 allows C# comments and newlines in cref trivia (DevDiv #530523).
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia_with_whitespace(self, &leading);
    cs_lex_start(self);
    cs_lex_scan_xml_cref_token(self, &info);
    CsErrors errors = cs_lex_get_errors(self);
    return cs_lex_create(self, &info, cs_list_build(leading), NULL, errors);
}

bool cs_lex_scan_xml_cref_token(CsLexer *self, CsTokenInfo *info) {
    const char16_t quote =
        cs_lex_mode_is(self, CS_LEXER_MODE_XmlCrefDoubleQuote) || cs_lex_mode_is(self, CS_LEXER_MODE_XmlNameDoubleQuote)
            ? u'"'
            : u'\'';
    CsLexerCrefToken token = {0};
    cs_lexer_scan_cref_token(&self->TextWindow, cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_End), quote,
                             &token);
    info->Kind = token.kind;
    if (token.literal_less_than) {
        info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
        info->HasText = true;
        cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_LessThanInAttributeValue,
                             (CsErrorArgs){.items = {info->Text_}, .len = 1});
        return true;
    }
    if (info->Kind == CS_SYNTAX_KIND_XmlEntityLiteralToken) {
        cs_lex_scan_xml_entity(self, info);
        return true;
    }
    if (info->Kind == CS_SYNTAX_KIND_XmlTextLiteralNewLineToken) {
        cs_lex_scan_xml_text_literal_new_line_token(self, info);
        return true;
    }
    if (token.extra_dot)
        cs_lex_add_cref_error_args(self, CS_ERROR_ERR_UnexpectedCharacter,
                                   (CsErrorArgs){.items = {CS_TEXT(u".")}, .len = 1});
    if (info->Kind != CS_SYNTAX_KIND_None && !token.punctuation) return true;
    if (token.punctuation) {
        // "Haven't tried to set it yet."
        // "Haven't tried to set it yet."
        CsGreenText valueText = cs_kind_text(info->Kind);
        CsGreenText actualText = cs_lex_get_non_interned_lexeme_text(self);
        if (!(!valueText.size) && !cs_text_equal(actualText, valueText)) {
            info->RequiresTextForXmlEntity = true;
            info->Text_ = actualText;
            info->HasText = true;
            info->StringValue = valueText;
            info->HasStringValue = true;
        }
    } else {
        // If we didn't match any of the above cases, then we either have an
        // identifier or an unexpected character.
        if (cs_lex_scan_identifier(self, info) && info->Text_.size > 0) {
            CsSyntaxKind contextual = {0};
            const CsSyntaxKind kind = cs_lexer_identifier_kind(
                (CsFactText){info->StringValue.data, info->StringValue.size}, false,
                cs_lex_in_xml_name_attribute_value(self) || info->IsVerbatim || info->HasIdentifierEscapeSequence,
                &contextual);
            info->Kind = ((CsSyntaxKind)kind);
            info->ContextualKind = contextual;
            if (info->Kind != CS_SYNTAX_KIND_IdentifierToken)
                info->RequiresTextForXmlEntity = !cs_text_equal(info->Text_, info->StringValue);
        } else {
            const CsLexerCrefRecovery recovery = cs_lexer_recover_cref_token(&self->TextWindow, token.decoded);
            switch (recovery) {
                case CS_LEXER_CREF_AT:
                    info->Text_ = cs_lex_get_interned_lexeme_text(self);
                    info->HasText = true;
                    info->StringValue = CS_TEXT(u"");
                    info->HasStringValue = true;
                    info->Kind = CS_SYNTAX_KIND_IdentifierToken;
                    cs_lex_add_error(self, CS_ERROR_ERR_ExpectedVerbatimLiteral);
                    break;
                case CS_LEXER_CREF_AT_ENTITY:
                    cs_lex_scan_xml_entity(self, info);
                    info->Kind = CS_SYNTAX_KIND_IdentifierToken;
                    cs_lex_add_error(self, CS_ERROR_ERR_ExpectedVerbatimLiteral);
                    break;
                case CS_LEXER_CREF_ENTITY:
                    cs_lex_scan_xml_entity(self, info);
                    info->Kind = CS_SYNTAX_KIND_XmlEntityLiteralToken;
                    cs_lex_add_cref_error_args(self, CS_ERROR_ERR_UnexpectedCharacter,
                                               (CsErrorArgs){.items = {info->Text_}, .len = 1});
                    break;
                default:
                    info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
                    info->HasText = true;
                    if (recovery == CS_LEXER_CREF_UNEXPECTED) {
                        cs_lex_add_cref_error_args(self, CS_ERROR_ERR_UnexpectedCharacter,
                                                   (CsErrorArgs){.items = {info->Text_}, .len = 1});
                    } else {
                        cs_lex_add_xml_error(self, CS_XML_PARSE_ERROR_CODE_XML_InvalidUnicodeChar, (CsErrorArgs){0});
                    }
                    break;
            }
        }
    }
    return info->Kind != CS_SYNTAX_KIND_None;
}

bool cs_lex_advance_if_matches(CsLexer *self, char16_t ch) {
    return cs_lexer_xml_match(&self->TextWindow, ch);
}

bool cs_lex_in_xml_cref_or_name_attribute_value(CsLexer *self) {
    switch (self->_mode & CS_LEXER_MODE_MaskLexMode) {
        case CS_LEXER_MODE_XmlCrefQuote:
        case CS_LEXER_MODE_XmlCrefDoubleQuote:
        case CS_LEXER_MODE_XmlNameQuote:
        case CS_LEXER_MODE_XmlNameDoubleQuote: return true;
        default: return false;
    }
}

bool cs_lex_in_xml_name_attribute_value(CsLexer *self) {
    switch (self->_mode & CS_LEXER_MODE_MaskLexMode) {
        case CS_LEXER_MODE_XmlNameQuote:
        case CS_LEXER_MODE_XmlNameDoubleQuote: return true;
        default: return false;
    }
}

void cs_lex_add_cref_error_args(CsLexer *self, CsErrorCode code, CsErrorArgs args) {
    cs_lex_add_cref_error_optional(self, cs_lex_make_error_args(code, args));
}

void cs_lex_add_cref_error_optional(CsLexer *self, CsGreenDiagnostic info) {
    if (info.code) {
        // AddError(ErrorCode.WRN_ErrorOverride, info, info.Code): {0} is the wrapped diagnostic (formatted as its
        // message), {1} its error number. (Only ever produced inside documentation comments, where Create() drops
        // the token's errors.)
        CsGreenText message = cs_diagnostic_message(info);
        CsGreenText number = cs_base_arg_int(info.code);
        cs_lex_add_error_args(self, CS_ERROR_WRN_ErrorOverride, (CsErrorArgs){.items = {message, number}, .len = 2});
    }
}

CsGreenNode *cs_lex_lex_xml_section_text_token(CsLexer *self, CsLexerXmlTextMode mode) {
    CsTokenInfo info = {0};
    CsSyntaxBuilder *leading = NULL;
    cs_lex_lex_xml_doc_comment_leading_trivia(self, &leading);
    cs_lex_start(self);
    info.Kind =
        cs_lexer_scan_xml_section(&self->TextWindow, mode, cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_End),
                                  cs_lex_style_is(self, CS_XML_DOC_COMMENT_STYLE_Delimited));
    if (info.Kind == CS_SYNTAX_KIND_XmlTextLiteralNewLineToken) {
        cs_lex_scan_xml_text_literal_new_line_token(self, &info);
    } else if (info.Kind == CS_SYNTAX_KIND_XmlTextLiteralToken) {
        info.StringValue = info.Text_ = cs_lex_get_non_interned_lexeme_text(self);
        info.HasStringValue = info.HasText = true;
    }
    return cs_lex_create(self, &info, cs_list_build(leading), NULL, cs_lex_get_errors(self));
}

void cs_lex_lex_xml_doc_comment_leading_trivia(CsLexer *self, CsSyntaxBuilder **trivia) {
    int start = self->TextWindow.position;
    cs_lex_start(self);
    const CsLexerXmlLocation original =
        cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_Start)      ? CS_LEXER_XML_START
        : cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_Exterior) ? CS_LEXER_XML_EXTERIOR
        : cs_lex_location_is(self, CS_XML_DOC_COMMENT_LOCATION_End)      ? CS_LEXER_XML_END
                                                                         : CS_LEXER_XML_INTERIOR;
    CsLexerXmlExterior exterior = {0};
    cs_lexer_scan_xml_exterior(&self->TextWindow, original, cs_lex_style_is(self, CS_XML_DOC_COMMENT_STYLE_Delimited),
                               &exterior);
    if (exterior.exterior_end > start) {
        const CsGreenText text = cs_lex_intern(
            cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start), (size_t)(exterior.exterior_end - start)));
        cs_lex_add_trivia(self, cs_trivia(CS_SYNTAX_KIND_DocumentationCommentExteriorTrivia, text), trivia);
    }
    if (exterior.separate_closing) {
        cs_lex_add_trivia(self, cs_trivia(CS_SYNTAX_KIND_DocumentationCommentExteriorTrivia, CS_TEXT(u"*/")), trivia);
    }
    if (exterior.location != original) {
        cs_lex_mutate_location(self, exterior.location == CS_LEXER_XML_END ? CS_XML_DOC_COMMENT_LOCATION_End
                                                                           : CS_XML_DOC_COMMENT_LOCATION_Interior);
    }
}

typedef struct {
    CsLexer *lexer;
    CsSyntaxBuilder **trivia;
} LexLexXmlDocCommentLeadingTriviaWithWhitespaceState;

static bool lex_lex_xml_doc_comment_leading_trivia_with_whitespace_lex_xml_doc_comment_leading_trivia(void *context) {
    LexLexXmlDocCommentLeadingTriviaWithWhitespaceState *state =
        ((LexLexXmlDocCommentLeadingTriviaWithWhitespaceState *)context);
    cs_lex_lex_xml_doc_comment_leading_trivia(state->lexer, state->trivia);
    return cs_lex_location_is(state->lexer, CS_XML_DOC_COMMENT_LOCATION_Interior);
}

static void lex_lex_xml_doc_comment_leading_trivia_with_whitespace_start(void *context, bool newline) {
    LexLexXmlDocCommentLeadingTriviaWithWhitespaceState *state =
        ((LexLexXmlDocCommentLeadingTriviaWithWhitespaceState *)context);
    cs_lex_start(state->lexer);
    if (newline) {
        CsGreenNode *line = cs_lex_scan_end_of_line(state->lexer);
        cs_lex_add_trivia(state->lexer, line, state->trivia);
        cs_lex_mutate_location(state->lexer, CS_XML_DOC_COMMENT_LOCATION_Exterior);
    } else {
        cs_lex_add_trivia(state->lexer, cs_lex_scan_whitespace(state->lexer), state->trivia);
    }
}

void cs_lex_lex_xml_doc_comment_leading_trivia_with_whitespace(CsLexer *self, CsSyntaxBuilder **trivia) {
    LexLexXmlDocCommentLeadingTriviaWithWhitespaceState frame = {self, trivia};
    cs_lexer_scan_xml_leading(&self->TextWindow, &frame,
                              lex_lex_xml_doc_comment_leading_trivia_with_whitespace_lex_xml_doc_comment_leading_trivia,
                              lex_lex_xml_doc_comment_leading_trivia_with_whitespace_start);
}

bool cs_lex_is_unicode_escape(CsLexer *self) {
    return cs_lexer_is_unicode_escape(&self->TextWindow);
}

char16_t cs_lex_peek_char_or_unicode_escape(CsLexer *self, char16_t *surrogateCharacter) {
    if (cs_lex_is_unicode_escape(self)) {
        return cs_lex_peek_unicode_escape(self, surrogateCharacter);
    } else {
        (*surrogateCharacter) = CS_LEXER_INVALID_CHARACTER;
        return cs_lexer_peek(&self->TextWindow, 0);
    }
}

char16_t cs_lex_peek_unicode_escape(CsLexer *self, char16_t *surrogateCharacter) {
    bool invalid;
    return cs_lexer_scan_unicode_escape(&self->TextWindow, true, surrogateCharacter, &invalid);
}

char16_t cs_lex_next_char_or_unicode_escape(CsLexer *self, char16_t *surrogateCharacter, CsGreenDiagnostic *info) {
    char16_t ch = cs_lexer_peek(&self->TextWindow, 0);
    if (cs_lexer_is_unicode_escape(&self->TextWindow))
        return cs_lex_scan_unicode_escape(self, false, surrogateCharacter, info);
    (*surrogateCharacter) = CS_LEXER_INVALID_CHARACTER;
    *info = (CsGreenDiagnostic){0};
    cs_lexer_advance(&self->TextWindow, 1);
    return ch;
}

char16_t cs_lex_next_unicode_escape(CsLexer *self, char16_t *surrogateCharacter, CsGreenDiagnostic *info) {
    return cs_lex_scan_unicode_escape(self, false, surrogateCharacter, info);
}

char16_t cs_lex_scan_unicode_escape(CsLexer *self, bool peek, char16_t *surrogateCharacter, CsGreenDiagnostic *info) {
    const int start = self->TextWindow.position;
    bool invalid;
    const char16_t decoded = cs_lexer_scan_unicode_escape(&self->TextWindow, peek, surrogateCharacter, &invalid);
    *info = (CsGreenDiagnostic){0};
    if (invalid) (*info) = cs_lex_create_illegal_escape_diagnostic(self, start);
    return decoded;
}

bool cs_lex_try_scan_xml_entity(CsLexer *self, char16_t *ch, char16_t *surrogate) {
    return cs_lexer_try_xml_entity(&self->TextWindow, ch, surrogate);
}

CsGreenDiagnostic cs_lex_create_illegal_escape_diagnostic(CsLexer *self, int start) {
    CsGreenDiagnostic d = {0};
    d.offset = start - self->LexemeStartPosition;
    d.width = self->TextWindow.position - start;
    d.code = CS_ERROR_ERR_IllegalEscape;
    return d;
}

char16_t cs_lex_get_chars_from_utf32(uint32_t codepoint, char16_t *lowSurrogate) {
    return cs_lexer_utf32_to_chars(codepoint, lowSurrogate);
}
