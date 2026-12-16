// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"
#include <inttypes.h>
#include <stdio.h>
#include <math.h>

static CsGreenLiteralValue *new_value(unsigned type) {
    CsGreenLiteralValue *v = cs_node_alloc(sizeof *v, alignof(CsGreenLiteralValue));
    v->type = type;
    return v;
}
static CsGreenText unsigned_text(uint64_t value) {
    char out[32];
    snprintf(out, sizeof out, "%" PRIu64, value);
    return cs_text_utf16(sv_from_cstr(out));
}
static void append_escape(void *data, char16_t ch) {
    cs_buffer_push(data, ch);
}
static CsGreenText escaped_literal(CsGreenText text) {
    CsTextBuffer buffer = {0};
    cs_lexer_escape_nonprintable(cs_fact_text(text), append_escape, &buffer);
    return cs_buffer_text(buffer);
}
static double read_real(const char *text, bool single) {
    return single ? (double)strtof(text, NULL) : strtod(text, NULL);
}
// Find the shortest decimal representation that reads back to the same
// binary value, then apply the .NET general format's exponent thresholds.
static CsGreenText real_text(double value, bool single) {
    if (isinf(value)) return value > 0 ? CS_TEXT(u"Infinity") : CS_TEXT(u"-Infinity");
    if (isnan(value)) return CS_TEXT(u"NaN");
    if (value == 0.0) return signbit(value) ? CS_TEXT(u"-0") : CS_TEXT(u"0");
    char buf[64], out[CS_LEXER_NUMBER_TEXT_CAPACITY];
    for (int precision = 0; precision <= (single ? 8 : 16); ++precision) {
        snprintf(buf, sizeof buf, "%.*e", precision, value);
        if (read_real(buf, single) == value) break;
        // At powers of two the interval extends farther above the value.
        int exponent;
        if (frexp(value, &exponent) == 0.5) {
            char *end = strchr(buf, 'e');
            if (end && end[-1] < '9') {
                ++end[-1];
                if (read_real(buf, single) == value) break;
            }
        }
    }
    size_t size = cs_lexer_format_real(buf, strlen(buf), single, out);
    return cs_text_utf16((StrView){out, size});
}

CsGreenDiagnostic cs_lex_make_error_at(CsLexer *self, int position, int width, CsErrorCode code) {
    int offset = cs_lex_get_lexeme_offset_from_position(self, position);
    CsGreenDiagnostic d = {0};
    d.offset = offset;
    d.width = width;
    d.code = code;
    return d;
}

CsGreenDiagnostic cs_lex_make_error_at_args(CsLexer *self, int position, int width, CsErrorCode code,
                                            CsErrorArgs args) {
    CsGreenDiagnostic d = cs_lex_make_error_at(self, position, width, code);
    for (size_t i = 0; i < args.len && d.arg_count < 4; i++)
        d.args[d.arg_count++] = args.items[i];
    return d;
}

CsGreenDiagnostic cs_lex_make_error(CsErrorCode code) {
    CsGreenDiagnostic d = {0};
    d.code = code;
    return d;
}

CsGreenDiagnostic cs_lex_make_error_args(CsErrorCode code, CsErrorArgs args) {
    CsGreenDiagnostic d = cs_lex_make_error(code);
    for (size_t i = 0; i < args.len && d.arg_count < 4; i++)
        d.args[d.arg_count++] = args.items[i];
    return d;
}

bool cs_lex_in_documentation_comment(CsLexer *self) {
    switch (cs_lex_mode_of(self->_mode)) {
        case CS_LEXER_MODE_XmlDocComment:
        case CS_LEXER_MODE_XmlElementTag:
        case CS_LEXER_MODE_XmlAttributeTextQuote:
        case CS_LEXER_MODE_XmlAttributeTextDoubleQuote:
        case CS_LEXER_MODE_XmlCrefQuote:
        case CS_LEXER_MODE_XmlCrefDoubleQuote:
        case CS_LEXER_MODE_XmlNameQuote:
        case CS_LEXER_MODE_XmlNameDoubleQuote:
        case CS_LEXER_MODE_XmlCDataSectionText:
        case CS_LEXER_MODE_XmlCommentText:
        case CS_LEXER_MODE_XmlProcessingInstructionText:
        case CS_LEXER_MODE_XmlCharacter: return true;
        default: return false;
    }
}

CsGreenNode *cs_lex_lex_ref(CsLexer *self, CsLexerMode *mode) {
    CsGreenNode *result = cs_lex_lex(self, (*mode));
    (*mode) = self->_mode;
    return result;
}

CsGreenNode *cs_lex_lex(CsLexer *self, CsLexerMode mode) {
    self->_mode = mode;
    switch (self->_mode) {
        case CS_LEXER_MODE_Syntax:
        case CS_LEXER_MODE_DebuggerSyntax:
            // QuickScanSyntaxToken is an optimization that yields the same tokens: not ported.
            return cs_lex_lex_token_with_trivia(self, false);
        case CS_LEXER_MODE_Directive: return cs_lex_lex_token_with_trivia(self, true);
        default: break;
    }
    switch (cs_lex_mode_of(self->_mode)) {
        case CS_LEXER_MODE_XmlDocComment: return cs_lex_lex_xml_token(self);
        case CS_LEXER_MODE_XmlElementTag: return cs_lex_lex_xml_element_tag_token(self);
        case CS_LEXER_MODE_XmlAttributeTextQuote:
        case CS_LEXER_MODE_XmlAttributeTextDoubleQuote: return cs_lex_lex_xml_attribute_text_token(self);
        case CS_LEXER_MODE_XmlCDataSectionText: return cs_lex_lex_xml_section_text_token(self, CS_LEXER_XML_CDATA);
        case CS_LEXER_MODE_XmlCommentText: return cs_lex_lex_xml_section_text_token(self, CS_LEXER_XML_COMMENT);
        case CS_LEXER_MODE_XmlProcessingInstructionText:
            return cs_lex_lex_xml_section_text_token(self, CS_LEXER_XML_INSTRUCTION);
        case CS_LEXER_MODE_XmlCrefQuote:
        case CS_LEXER_MODE_XmlCrefDoubleQuote: return cs_lex_lex_xml_cref_or_name_token(self);
        case CS_LEXER_MODE_XmlNameQuote:
        case CS_LEXER_MODE_XmlNameDoubleQuote:
            // Same lexing as a cref attribute, just treat the identifiers a little differently.
            return cs_lex_lex_xml_cref_or_name_token(self);
        case CS_LEXER_MODE_XmlCharacter: return cs_lex_lex_xml_character(self);
        default:
            // ExceptionUtilities.UnexpectedValue: unreachable for the modes the parsers use.
            ;
            return cs_lex_lex_token_with_trivia(self, false);
    }
}

typedef struct {
    CsLexer *lexer;
    CsTokenInfo token;
    CsSyntaxBuilder *leading;
    CsSyntaxBuilder *trailing;
    CsErrors errors;
    bool directive;
} LexLexTokenWithTriviaState;

static void lex_lex_token_with_trivia_leading(void *context, bool followingToken) {
    LexLexTokenWithTriviaState *state = ((LexLexTokenWithTriviaState *)context);
    CsLexer *lexer = state->lexer;
    lexer->_leadingTriviaCache->count = 0;
    cs_lex_lex_syntax_trivia(lexer, followingToken, false, &lexer->_leadingTriviaCache);
    state->leading = lexer->_leadingTriviaCache;
}

static CsSyntaxKind lex_lex_token_with_trivia_scan(void *context, bool directiveMode) {
    LexLexTokenWithTriviaState *state = ((LexLexTokenWithTriviaState *)context);
    CsLexer *lexer = state->lexer;
    cs_lex_start(lexer);
    if (directiveMode)
        cs_lex_scan_directive_token(lexer, &state->token);
    else
        cs_lex_scan_syntax_token(lexer, &state->token);
    state->errors = cs_lex_get_errors(lexer);
    return state->token.Kind;
}

static void lex_lex_token_with_trivia_trailing(void *context, bool directiveMode, bool includeNewline) {
    LexLexTokenWithTriviaState *state = ((LexLexTokenWithTriviaState *)context);
    CsLexer *lexer = state->lexer;
    if (directiveMode) {
        state->trailing = lexer->_directiveTriviaCache;
        if ((state->trailing != NULL)) state->trailing->count = 0;
        lexer->_directiveTriviaCache = NULL;
        cs_lex_lex_directive_trailing_trivia(lexer, includeNewline, &state->trailing);
    } else {
        lexer->_trailingTriviaCache->count = 0;
        cs_lex_lex_syntax_trivia(lexer, true, true, &lexer->_trailingTriviaCache);
        state->trailing = lexer->_trailingTriviaCache;
    }
}

static void *lex_lex_token_with_trivia_finish(void *context) {
    LexLexTokenWithTriviaState *state = ((LexLexTokenWithTriviaState *)context);
    CsLexer *lexer = state->lexer;
    CsGreenNode *leading = state->directive ? NULL : cs_list_build(state->leading);
    CsGreenNode *trailing = state->directive ? cs_list_build(state->trailing) : cs_list_build(state->trailing);
    CsGreenNode *result = cs_lex_create(lexer, &state->token, leading, trailing, state->errors);
    if (state->directive) lexer->_directiveTriviaCache = state->trailing;
    return result;
}

CsGreenNode *cs_lex_lex_token_with_trivia(CsLexer *self, bool directive) {
    LexLexTokenWithTriviaState frame = {self, {0}, NULL, NULL, {0}, directive};
    static const CsLexerTokenOps ops = {
        lex_lex_token_with_trivia_leading,
        lex_lex_token_with_trivia_scan,
        lex_lex_token_with_trivia_trailing,
        lex_lex_token_with_trivia_finish,
    };
    return ((CsGreenNode *)cs_lexer_lex_token(&ops, &frame, directive, self->TextWindow.position > 0));
}

CsGreenNode *cs_lex_lex_syntax_leading_trivia(CsLexer *self) {
    self->_leadingTriviaCache->count = 0;
    cs_lex_lex_syntax_trivia(self, self->TextWindow.position > 0, false, &self->_leadingTriviaCache);
    return cs_list_build(self->_leadingTriviaCache);
}

CsGreenNode *cs_lex_lex_syntax_trailing_trivia(CsLexer *self) {
    self->_trailingTriviaCache->count = 0;
    cs_lex_lex_syntax_trivia(self, true, true, &self->_trailingTriviaCache);
    return cs_list_build(self->_trailingTriviaCache);
}

CsGreenNode *cs_lex_create(CsLexer *self, const CsTokenInfo *info, CsGreenNode *leadingNode, CsGreenNode *trailingNode,
                           CsErrors errors) {
    CsGreenNode *token;
    switch (cs_lexer_token_form(((CsSyntaxKind)info->Kind), info->RequiresTextForXmlEntity)) {
        case CS_LEXER_FORM_ENCODED:
            token = cs_text_token(leadingNode, info->Kind, info->Text_, info->StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_IDENTIFIER:
            token =
                cs_identifier_token(info->ContextualKind, leadingNode, info->Text_, info->StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_NUMERIC: {
            // SyntaxFactory.Literal(leading, text, <value>, trailing): ValueText is the value's ToString().
            CsGreenLiteralValue *value = NULL;
            CsGreenText valueText = {0};
            switch (info->ValueKind) {
                case CS_SPECIAL_TYPE_System_Int32:
                    value = new_value(CS_VALUE_Int32);
                    value->bits = ((uint64_t)((int64_t)info->IntValue));
                    valueText = cs_base_arg_int(info->IntValue);
                    break;
                case CS_SPECIAL_TYPE_System_UInt32:
                    value = new_value(CS_VALUE_UInt32);
                    value->bits = info->UintValue;
                    valueText = unsigned_text(info->UintValue);
                    break;
                case CS_SPECIAL_TYPE_System_Int64:
                    value = new_value(CS_VALUE_Int64);
                    value->bits = ((uint64_t)info->LongValue);
                    valueText = cs_base_arg_int(info->LongValue);
                    break;
                case CS_SPECIAL_TYPE_System_UInt64:
                    value = new_value(CS_VALUE_UInt64);
                    value->bits = info->UlongValue;
                    valueText = unsigned_text(info->UlongValue);
                    break;
                case CS_SPECIAL_TYPE_System_Single:
                    value = new_value(CS_VALUE_Single);
                    value->real = ((double)info->FloatValue);
                    valueText = cs_text_copy(real_text(((double)info->FloatValue), true));
                    break;
                case CS_SPECIAL_TYPE_System_Double:
                    value = new_value(CS_VALUE_Double);
                    value->real = info->DoubleValue;
                    valueText = cs_text_copy(real_text(info->DoubleValue, false));
                    break;
                case CS_SPECIAL_TYPE_System_Decimal:
                    value = new_value(CS_VALUE_Decimal);
                    value->real = info->DecimalValue;
                    valueText = self->_decimalValueText;
                    break;
                default:
                    // ExceptionUtilities.UnexpectedValue(info.ValueKind)
                    ;
                    valueText = info->Text_;
                    break;
            }
            token = cs_node_require(cs_green_value_token(cs_syntax_current_arena(), CS_SYNTAX_KIND_NumericLiteralToken,
                                                         info->Text_, valueText, value, leadingNode, trailingNode));
            break;
        }
        case CS_LEXER_FORM_INTERPOLATED:
            // we do not record a separate "value" for an interpolated string token, as it must be rescanned during
            // parsing.
            token = cs_literal_token(leadingNode, info->Text_, info->Kind, info->Text_, trailingNode);
            break;
        case CS_LEXER_FORM_STRING:
            token = cs_literal_token(leadingNode, info->Text_, info->Kind, info->StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_CHARACTER: {
            CsGreenLiteralValue *value = new_value(CS_VALUE_Char);
            value->bits = info->CharValue;
            CsGreenText valueText = cs_char_text(info->CharValue);
            token =
                cs_node_require(cs_green_value_token(cs_syntax_current_arena(), CS_SYNTAX_KIND_CharacterLiteralToken,
                                                     info->Text_, valueText, value, leadingNode, trailingNode));
            break;
        }
        case CS_LEXER_FORM_XML_NEWLINE:
            token = cs_literal_token(leadingNode, info->Text_, CS_SYNTAX_KIND_XmlTextLiteralNewLineToken,
                                     info->StringValue, trailingNode);
            break;
        case CS_LEXER_FORM_XML_TEXT:
            token = cs_literal_token(leadingNode, info->Text_, CS_SYNTAX_KIND_XmlTextLiteralToken, info->StringValue,
                                     trailingNode);
            break;
        case CS_LEXER_FORM_XML_ENTITY:
            token = cs_literal_token(leadingNode, info->Text_, CS_SYNTAX_KIND_XmlEntityLiteralToken, info->StringValue,
                                     trailingNode);
            break;
        case CS_LEXER_FORM_FIXED:
            token = cs_node_require(
                cs_green_default_token(cs_syntax_current_arena(), info->Kind, leadingNode, trailingNode));
            break;
        case CS_LEXER_FORM_SOURCE:
            token = cs_text_token(leadingNode, info->Kind, info->Text_, info->Text_, trailingNode);
            break;
        case CS_LEXER_FORM_BAD:
            token = cs_literal_token(leadingNode, info->Text_, CS_SYNTAX_KIND_BadToken, info->Text_, trailingNode);
            break;
    }
    // DocumentationMode.Parse < Diagnose: errors are dropped inside documentation comments.
    if (!(!errors.len) && !cs_lex_in_documentation_comment(self)) {
        token = cs_node_diagnostics(token, errors.items, ((int)errors.len));
    }
    return token;
}

void cs_lex_scan_syntax_token(CsLexer *self, CsTokenInfo *info) {
    // Initialize for new token scan
    info->Kind = CS_SYNTAX_KIND_None;
    info->ContextualKind = CS_SYNTAX_KIND_None;
    info->Text_ = (CsGreenText){0};
    info->HasText = false;
    const int start = self->TextWindow.position;
    CsSyntaxKind fixed = {0};
    const CsLexerTokenRoute route = cs_lexer_syntax_token(&self->TextWindow, self->LexemeStartPosition,
                                                          cs_lex_mode_is(self, CS_LEXER_MODE_DebuggerSyntax), &fixed);
    switch (route) {
        case CS_LEXER_TOKEN_FIXED: info->Kind = fixed; return;
        case CS_LEXER_TOKEN_LITERAL: cs_lex_scan_string_literal(self, info, false); return;
        case CS_LEXER_TOKEN_NUMBER: cs_lex_scan_numeric_literal(self, info); return;
        case CS_LEXER_TOKEN_DOT:
            if (!cs_lex_scan_numeric_literal(self, info)) {
                cs_lexer_advance(&self->TextWindow, 1);
                info->Kind = CS_SYNTAX_KIND_DotToken;
            }
            return;
        case CS_LEXER_TOKEN_AT:
            if (cs_lex_try_scan_prefixed_string(self, info) || cs_lex_scan_identifier_or_keyword(self, info)) return;
            ;
            if (cs_lexer_peek(&self->TextWindow, 1) == u':') {
                // Consume a Razor HTML transition as a single token through the end of the line.
                info->Kind = CS_SYNTAX_KIND_RazorContentToken;
                cs_lex_add_error_at(self, self->TextWindow.position + 1, 1, CS_ERROR_ERR_ExpectedVerbatimLiteral);
                cs_lex_scan_to_end_of_line(self);
                info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
            } else {
                cs_lex_consume_at_sign_sequence(self);
                info->Text_ = cs_lex_get_interned_lexeme_text(self);
                cs_lex_add_error(self, CS_ERROR_ERR_ExpectedVerbatimLiteral);
            }
            info->HasText = true;
            return;
        case CS_LEXER_TOKEN_INTERPOLATED: cs_lex_scan_interpolated_string_literal(self, info); return;
        case CS_LEXER_TOKEN_IDENTIFIER: cs_lex_scan_identifier_or_keyword(self, info); return;
        case CS_LEXER_TOKEN_END:
            if (cs_directive_is_branch(cs_directive_previous_branch_or_region(self->_directives)))
                cs_lex_add_error(self, CS_ERROR_ERR_EndifDirectiveExpected);
            if (cs_directive_previous_branch_or_region(self->_directives) == CS_SYNTAX_KIND_RegionDirectiveTrivia)
                cs_lex_add_error(self, CS_ERROR_ERR_EndRegionDirectiveExpected);
            info->Kind = CS_SYNTAX_KIND_EndOfFileToken;
            return;
        case CS_LEXER_TOKEN_ESCAPE: {
            char16_t surrogate;
            if (cs_fact_is_identifier_start_character(cs_lex_peek_char_or_unicode_escape(self, &surrogate))) {
                cs_lex_scan_identifier_or_keyword(self, info);
                return;
            }
            CsGreenDiagnostic error = {0};
            cs_lex_next_char_or_unicode_escape(self, &surrogate, &error);
            cs_lex_add_error_optional(self, error);
            break;
        }
        case CS_LEXER_TOKEN_INVALID: break;
    }
    const bool escaped = route == CS_LEXER_TOKEN_ESCAPE;
    const bool exhausted = cs_lexer_recover_unexpected(&self->TextWindow, escaped, &self->_badTokenCount);
    info->Text_ = exhausted ? cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start),
                                            (size_t)(self->TextWindow.position - (start)))
                            : cs_lex_get_interned_lexeme_text(self);
    info->HasText = true;
    const CsGreenText message = escaped ? info->Text_ : cs_lex_intern(escaped_literal(info->Text_));
    cs_lex_add_error_args(self, CS_ERROR_ERR_UnexpectedCharacter, (CsErrorArgs){.items = {message}, .len = 1});
}

bool cs_lex_try_scan_prefixed_string(CsLexer *self, CsTokenInfo *info) {
    switch (cs_lexer_string_prefix(&self->TextWindow)) {
        case CS_LEXER_STRING_VERBATIM: cs_lex_scan_verbatim_string_literal(self, info); return true;
        case CS_LEXER_STRING_INTERPOLATED: cs_lex_scan_interpolated_string_literal(self, info); return true;
        default: return false;
    }
}

static void lex_scan_numeric_literal_push_back(void *context, char16_t ch) {
    cs_buffer_push(&((CsLexer *)context)->_builder, ch);
}

static void lex_scan_numeric_literal_add_error(void *context) {
    CsLexer *lexer = ((CsLexer *)context);
    cs_lex_add_error_diagnostic(lexer, cs_lex_make_error(CS_ERROR_ERR_InvalidReal));
}

bool cs_lex_scan_numeric_literal(CsLexer *self, CsTokenInfo *info) {
    int start = self->TextWindow.position;
    info->Text_ = (CsGreenText){0};
    info->HasText = false;
    info->ValueKind = CS_SPECIAL_TYPE_None;
    self->_builder.size = 0;
    CsLexerNumber number = {0};
    if (!cs_lexer_scan_number(&self->TextWindow, cs_lex_mode_is(self, CS_LEXER_MODE_DebuggerSyntax), self,
                              lex_scan_numeric_literal_push_back, lex_scan_numeric_literal_add_error, &number)) {
        return false;
    }
    if (number.debugger_identifier) {
        info->StringValue = info->Text_ = cs_lex_get_interned_lexeme_text(self);
        info->HasStringValue = info->HasText = true;
        info->Kind = CS_SYNTAX_KIND_IdentifierToken;
        cs_lex_add_error_diagnostic(self, cs_lex_make_error(CS_ERROR_ERR_LegacyObjectIdSyntax));
        return true;
    }
    switch (number.kind) {
        case CS_LEXER_NUMBER_SINGLE: info->ValueKind = CS_SPECIAL_TYPE_System_Single; break;
        case CS_LEXER_NUMBER_DOUBLE: info->ValueKind = CS_SPECIAL_TYPE_System_Double; break;
        case CS_LEXER_NUMBER_DECIMAL: info->ValueKind = CS_SPECIAL_TYPE_System_Decimal; break;
        default: break;
    }
    const bool isHex = number.hexadecimal;
    const bool isBinary = number.binary;
    const bool hasUSuffix = number.unsigned_suffix;
    const bool hasLSuffix = number.long_suffix;
    const bool underscoreInWrongPlace = number.misplaced_underscore;
    if (underscoreInWrongPlace) {
        int width = self->TextWindow.position - start;
        cs_lex_add_error_diagnostic(self, cs_lex_make_error_at(self, start, width, CS_ERROR_ERR_InvalidNumber));
    }
    info->Kind = CS_SYNTAX_KIND_NumericLiteralToken;
    info->Text_ = cs_lex_get_interned_lexeme_text(self);
    info->HasText = true;
    CsGreenText valueText = cs_buffer_text(self->_builder);
    // TextWindow.Intern(_builder)
    uint64_t val = {0};
    switch (info->ValueKind) {
        case CS_SPECIAL_TYPE_System_Single: info->FloatValue = cs_lex_get_value_single(self, valueText); break;
        case CS_SPECIAL_TYPE_System_Double: info->DoubleValue = cs_lex_get_value_double(self, valueText); break;
        case CS_SPECIAL_TYPE_System_Decimal: {
            int end = self->TextWindow.position;
            info->DecimalValue = cs_lex_get_value_decimal(self, valueText, start, end);
            break;
        }
        default:
            if ((!valueText.size)) {
                if (!underscoreInWrongPlace) {
                    cs_lex_add_error_diagnostic(self, cs_lex_make_error(CS_ERROR_ERR_InvalidNumber));
                }
                val = 0;
                // safe default
            } else {
                val = cs_lex_get_value_u_int64(self, valueText, isHex, isBinary);
            }

            switch (cs_lexer_integer_kind(val, hasUSuffix, hasLSuffix)) {
                case CS_LEXER_INT32:
                    info->ValueKind = CS_SPECIAL_TYPE_System_Int32;
                    info->IntValue = ((int32_t)val);
                    break;
                case CS_LEXER_UINT32:
                    info->ValueKind = CS_SPECIAL_TYPE_System_UInt32;
                    info->UintValue = ((uint32_t)val);
                    break;
                case CS_LEXER_INT64:
                    info->ValueKind = CS_SPECIAL_TYPE_System_Int64;
                    info->LongValue = ((int64_t)val);
                    break;
                case CS_LEXER_UINT64:
                    info->ValueKind = CS_SPECIAL_TYPE_System_UInt64;
                    info->UlongValue = val;
                    break;
            }

            break;
    }
    return true;
}

int32_t cs_lex_get_value_int32(CsLexer *self, CsGreenText text, bool isHex) {
    // Int32.TryParse(text, isHex ? AllowHexSpecifier : None, Invariant): digits only here.
    int32_t result = 0;
    uint64_t wide = 0;
    bool ok = cs_lexer_parse_uint64((CsFactText){text.data, text.size}, isHex, false, &wide);
    if (ok) {
        if (isHex) {
            ok = wide <= UINT32_MAX;
            if (ok) result = ((int32_t)((uint32_t)wide));
        } else {
            ok = wide <= ((uint64_t)INT32_MAX);
            if (ok) result = ((int32_t)wide);
        }
    }
    if (!ok) {
        // we've already lexed the literal, so the error must be from overflow
        result = 0;
        cs_lex_add_error_diagnostic(self, cs_lex_make_error(CS_ERROR_ERR_IntOverflow));
    }
    return result;
}

uint64_t cs_lex_get_value_u_int64(CsLexer *self, CsGreenText text, bool isHex, bool isBinary) {
    uint64_t result = {0};
    if (!cs_lexer_parse_uint64((CsFactText){text.data, text.size}, isHex, isBinary, &result)) {
        cs_lex_add_error_diagnostic(self, cs_lex_make_error(CS_ERROR_ERR_IntOverflow));
    }
    return result;
}

static double parse_real(CsLexer *self, CsGreenText text, bool single) {
    Str ascii = cs_text_utf8(text);
    double result = read_real(str_cstr(&ascii), single);
    str_free(&ascii);
    if (isinf(result))
        cs_lex_add_error_args(self, CS_ERROR_ERR_FloatOverflow,
                              (CsErrorArgs){.items = {single ? CS_TEXT(u"float") : CS_TEXT(u"double")}, .len = 1});
    return result;
}
double cs_lex_get_value_double(CsLexer *self, CsGreenText text) {
    return parse_real(self, text, false);
}
float cs_lex_get_value_single(CsLexer *self, CsGreenText text) {
    return (float)parse_real(self, text, true);
}
double cs_lex_get_value_decimal(CsLexer *self, CsGreenText text, int start, int end) {
    uint32_t hi = 0;
    uint64_t lo = 0;
    int scale = 0;
    Str ascii = cs_text_utf8(text);
    if (!cs_lexer_parse_decimal(str_cstr(&ascii), ascii.len, &hi, &lo, &scale)) {
        cs_lex_add_error_at_args(self, start, end - start, CS_ERROR_ERR_FloatOverflow,
                                 (CsErrorArgs){.items = {CS_TEXT(u"decimal")}, .len = 1});
        hi = 0;
        lo = 0;
        scale = 0;
    }
    str_free(&ascii);
    char out[CS_LEXER_NUMBER_TEXT_CAPACITY];
    size_t len = cs_lexer_format_decimal(hi, lo, scale, out);
    self->_decimalValueText = cs_text_utf16((StrView){out, len});
    return ((double)hi * 18446744073709551616.0 + (double)lo) / pow(10.0, scale);
}
void cs_lex_reset_ident_buffer(CsLexer *self) {
    self->_identBuffer.size = 0;
}
void cs_lex_add_ident_char(CsLexer *self, char16_t ch) {
    cs_buffer_push(&self->_identBuffer, ch);
}
bool cs_lex_scan_identifier(CsLexer *self, CsTokenInfo *info) {
    return cs_lex_scan_identifier_fast_path(self, info) ||
           (cs_lex_in_xml_cref_or_name_attribute_value(self) ? cs_lex_scan_identifier_cref_slow_path(self, info)
                                                             : cs_lex_scan_identifier_slow_path(self, info));
}

bool cs_lex_scan_identifier_fast_path(CsLexer *self, CsTokenInfo *info) {
    if ((self->_mode & CS_LEXER_MODE_MaskLexMode) == CS_LEXER_MODE_DebuggerSyntax) {
        // Debugger syntax is wonky.  Can't use the fast path for it.
        return false;
    }
    const int start = self->TextWindow.position;
    if (!cs_lexer_scan_ascii_identifier(&self->TextWindow, cs_lex_in_xml_cref_or_name_attribute_value(self)))
        return false;
    info->Text_ = info->StringValue = cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start),
                                                    (size_t)(self->TextWindow.position - (start)));
    info->HasText = info->HasStringValue = true;
    info->IsVerbatim = false;
    return true;
}

static bool lex_scan_identifier_slow_path_is_escape(void *context) {
    return cs_lex_is_unicode_escape(((CsLexer *)context));
}

static char16_t lex_scan_identifier_slow_path_peek_escape(void *context, char16_t *surrogate) {
    return cs_lex_peek_unicode_escape(((CsLexer *)context), surrogate);
}

static void lex_scan_identifier_slow_path_consume_escape(void *context) {
    CsLexer *lexer = ((CsLexer *)context);
    char16_t surrogate;
    CsGreenDiagnostic error = {0};
    cs_lex_next_char_or_unicode_escape(lexer, &surrogate, &error);
    cs_lex_add_error_optional(lexer, error);
}

static void lex_scan_identifier_slow_path_append(void *context, char16_t ch) {
    cs_lex_add_ident_char(((CsLexer *)context), ch);
}

bool cs_lex_scan_identifier_slow_path(CsLexer *self, CsTokenInfo *info) {
    int start = self->TextWindow.position;
    cs_lex_reset_ident_buffer(self);
    static const CsLexerIdentifierOps ops = {
        lex_scan_identifier_slow_path_is_escape,
        lex_scan_identifier_slow_path_peek_escape,
        lex_scan_identifier_slow_path_consume_escape,
        lex_scan_identifier_slow_path_append,
    };
    CsLexerIdentifier identifier = {0};
    cs_lexer_scan_identifier(&self->TextWindow, cs_lex_mode_is(self, CS_LEXER_MODE_DebuggerSyntax), &ops, self,
                             &identifier);
    info->IsVerbatim = identifier.at_count > 0;
    if (identifier.escaped) info->HasIdentifierEscapeSequence = true;
    const int width = cs_lex_current_lexeme_width(self);
    if (((int)self->_identBuffer.size) > 0) {
        info->Text_ = cs_lex_get_interned_lexeme_text(self);
        info->HasText = true;
        // id buffer is identical to width in input
        if (((int)self->_identBuffer.size) == width) {
            info->StringValue = info->Text_;
        } else {
            info->StringValue = cs_lex_intern(
                cs_text_slice(cs_buffer_text(self->_identBuffer), 0, ((size_t)((int)self->_identBuffer.size))));
        }
        info->HasStringValue = true;
        if (identifier.object_address) {
            // @0x[hexdigit]+
            const int objectAddressOffset = 2;
            CsGreenText valueText = cs_text_slice(cs_buffer_text(self->_identBuffer), ((size_t)objectAddressOffset),
                                                  ((size_t)((int)self->_identBuffer.size) - objectAddressOffset));
            if (!cs_lexer_valid_object_address((CsFactText){valueText.data, valueText.size})) goto Fail;
            // Parse hex value to check for overflow.
            cs_lex_get_value_u_int64(self, valueText, true, false);
        }
        if (identifier.at_count >= 2) {
            cs_lex_add_error_at(self, start, identifier.at_count, CS_ERROR_ERR_IllegalAtSequence);
        }
        return true;
    }
Fail:
    info->Text_ = (CsGreenText){0};
    info->HasText = false;
    info->StringValue = (CsGreenText){0};
    info->HasStringValue = false;
    self->TextWindow.position = start;
    return false;
}

static bool lex_scan_identifier_cref_slow_path_entity(void *context, char16_t *ch, char16_t *surrogate) {
    return cs_lex_try_scan_xml_entity(((CsLexer *)context), ch, surrogate);
}

static char16_t lex_scan_identifier_cref_slow_path_escape(void *context, char16_t *surrogate) {
    CsLexer *lexer = ((CsLexer *)context);
    CsGreenDiagnostic error = {0};
    const char16_t decoded = cs_lex_next_unicode_escape(lexer, surrogate, &error);
    cs_lex_add_cref_error_optional(lexer, error);
    return decoded;
}

static void lex_scan_identifier_cref_slow_path_append(void *context, char16_t ch) {
    cs_lex_add_ident_char(((CsLexer *)context), ch);
}

bool cs_lex_scan_identifier_cref_slow_path(CsLexer *self, CsTokenInfo *info) {
    int start = self->TextWindow.position;
    cs_lex_reset_ident_buffer(self);
    if (cs_lex_advance_if_matches(self, u'@')) {
        // In xml name attribute values, the '@' is part of the value text of the identifier
        // (to match dev11).
        if (cs_lex_in_xml_name_attribute_value(self)) {
            cs_lex_add_ident_char(self, u'@');
        } else {
            info->IsVerbatim = true;
        }
    }
    static const CsLexerCrefIdentifierOps ops = {
        lex_scan_identifier_cref_slow_path_entity,
        lex_scan_identifier_cref_slow_path_escape,
        lex_scan_identifier_cref_slow_path_append,
    };
    if (cs_lexer_scan_cref_identifier(&self->TextWindow, ((int)self->_identBuffer.size) == 0, &ops, self))
        info->HasIdentifierEscapeSequence = true;
    if (((int)self->_identBuffer.size) > 0) {
        // NOTE: If we don't intern the string value, then we won't get a hit
        // in the keyword dictionary!  (It searches for a key using identity.)
        // The text does not have to be interned (and probably shouldn't be
        // if it contains entities (else-case).
        int width = cs_lex_current_lexeme_width(self);
        // exact size of input characters
        // id buffer is identical to width in input
        if (((int)self->_identBuffer.size) == width) {
            info->StringValue = cs_lex_get_interned_lexeme_text(self);
            info->Text_ = info->StringValue;
        } else {
            info->StringValue = cs_lex_intern(
                cs_text_slice(cs_buffer_text(self->_identBuffer), 0, ((size_t)((int)self->_identBuffer.size))));
            info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
        }
        info->HasStringValue = info->HasText = true;
        return true;
    } else {
        info->Text_ = (CsGreenText){0};
        info->HasText = false;
        info->StringValue = (CsGreenText){0};
        info->HasStringValue = false;
        self->TextWindow.position = start;
        return false;
    }
}

bool cs_lex_scan_identifier_or_keyword(CsLexer *self, CsTokenInfo *info) {
    info->ContextualKind = CS_SYNTAX_KIND_None;
    if (!cs_lex_scan_identifier(self, info)) {
        info->Kind = CS_SYNTAX_KIND_None;
        return false;
    }
    CsSyntaxKind contextual = {0};
    const CsSyntaxKind kind = cs_lexer_identifier_kind(
        (CsFactText){info->Text_.data, info->Text_.size}, cs_lex_mode_is(self, CS_LEXER_MODE_Directive),
        info->IsVerbatim || info->HasIdentifierEscapeSequence, &contextual);
    info->Kind = ((CsSyntaxKind)kind);
    info->ContextualKind = contextual;
    return true;
}

typedef struct {
    CsLexer *lexer;
    bool followingToken;
    CsSyntaxBuilder **list;
} LexLexSyntaxTriviaState;

static void lex_lex_syntax_trivia_start(void *context) {
    cs_lex_start(((LexLexSyntaxTriviaState *)context)->lexer);
}

static void lex_lex_syntax_trivia_emit(void *context, CsLexerSyntaxTrivia trivia) {
    LexLexSyntaxTriviaState *state = ((LexLexSyntaxTriviaState *)context);
    CsLexer *lexer = state->lexer;
    CsSyntaxBuilder **list = state->list;
    switch (trivia) {
        case CS_LEXER_SYNTAX_SPACE: cs_lex_add_trivia(lexer, cs_lex_scan_whitespace(lexer), list); break;
        case CS_LEXER_SYNTAX_NEWLINE: {
            CsGreenNode *line = cs_lex_scan_end_of_line(lexer);
            cs_lex_add_trivia(lexer, line, list);
            break;
        }
        case CS_LEXER_SYNTAX_LINE_COMMENT:
            cs_lex_scan_to_end_of_line(lexer);
            cs_lex_add_trivia(lexer,
                              cs_node_require(cs_green_make_comment(cs_syntax_current_arena(),
                                                                    cs_lex_get_non_interned_lexeme_text(lexer))),
                              list);
            break;
        case CS_LEXER_SYNTAX_RAZOR_COMMENT:
        case CS_LEXER_SYNTAX_BLOCK_COMMENT: {
            const bool razor = trivia == CS_LEXER_SYNTAX_RAZOR_COMMENT;
            if (razor) {
                cs_lex_add_error_at_args(lexer, lexer->TextWindow.position, 1, CS_ERROR_ERR_UnexpectedCharacter,
                                         (CsErrorArgs){.items = {CS_TEXT(u"@")}, .len = 1});
            }
            bool terminated;
            cs_lex_scan_multi_line_comment(lexer, &terminated, razor ? u'@' : u'/');
            if (!terminated) cs_lex_add_error(lexer, CS_ERROR_ERR_OpenEndedComment);
            cs_lex_add_trivia(lexer,
                              cs_node_require(cs_green_make_comment(cs_syntax_current_arena(),
                                                                    cs_lex_get_non_interned_lexeme_text(lexer))),
                              list);
            break;
        }
        case CS_LEXER_SYNTAX_LINE_DOC:
        case CS_LEXER_SYNTAX_BLOCK_DOC: {
            const CsXmlDocCommentStyle style = trivia == CS_LEXER_SYNTAX_LINE_DOC ? CS_XML_DOC_COMMENT_STYLE_SingleLine
                                                                                  : CS_XML_DOC_COMMENT_STYLE_Delimited;
            cs_lex_add_trivia(lexer, cs_lex_lex_xml_doc_comment(lexer, style), list);
            break;
        }
        case CS_LEXER_SYNTAX_DIRECTIVE:
            cs_lex_lex_directive_and_excluded_trivia(lexer, state->followingToken, list);
            break;
        case CS_LEXER_SYNTAX_MISPLACED_DIRECTIVE: {
            const int start = lexer->TextWindow.position;
            cs_lex_parse_directive(lexer, false, false, false);
            const CsGreenText text = cs_text_slice(cs_window_text(&lexer->TextWindow), (size_t)(start),
                                                   (size_t)(lexer->TextWindow.position - (start)));
            CsGreenDiagnostic error = {0};
            error.offset = 0;
            error.width = 1;
            error.code = CS_ERROR_ERR_BadDirectivePlacement;
            CsGreenNode *token =
                cs_node_diagnostics(cs_literal_token(NULL, text, CS_SYNTAX_KIND_BadToken, text, NULL), &error, 1);
            cs_lex_add_trivia(lexer, cs_factory_make_SkippedTokensTrivia(token), list);
            break;
        }
        case CS_LEXER_SYNTAX_CONFLICT: cs_lex_lex_conflict_marker_trivia(lexer, list); break;
    }
}

void cs_lex_lex_syntax_trivia(CsLexer *self, bool isFollowingToken, bool isTrailing, CsSyntaxBuilder **triviaList) {
    LexLexSyntaxTriviaState frame = {self, isFollowingToken, triviaList};
    static const CsLexerTriviaOps ops = {
        lex_lex_syntax_trivia_start,
        lex_lex_syntax_trivia_emit,
    };
    cs_lexer_scan_syntax_trivia(&self->TextWindow, isTrailing, self->_allowPreprocessorDirectives,
                                cs_lex_suppress_documentation_comment_parse(self), &ops, &frame);
}

void cs_lex_lex_conflict_marker_trivia(CsLexer *self, CsSyntaxBuilder **triviaList) {
    cs_lex_start(self);
    cs_lex_add_error_at(self, self->TextWindow.position, CS_LEXER_CONFLICT_MARKER_WIDTH,
                        CS_ERROR_ERR_Merge_conflict_marker_encountered);
    char16_t startCh = cs_lexer_peek(&self->TextWindow, 0);
    // First create a trivia from the start of this merge conflict marker to the
    // end of line/file (whichever comes first).
    cs_lex_lex_conflict_marker_header(self, triviaList);
    // Now add the newlines as the next trivia.
    cs_lex_lex_conflict_marker_end_of_line(self, triviaList);
    // Now, if it was an ||||||| or ======= marker, then also created a DisabledText trivia for
    // the contents of the file after it, up until the next >>>>>>> marker we see.
    if (startCh == u'|' || startCh == u'=') {
        cs_lex_lex_conflict_marker_disabled_text(self, startCh == u'=', triviaList);
    }
}

CsSyntaxBuilder *cs_lex_lex_conflict_marker_disabled_text(CsLexer *self, bool atSecondMiddleMarker,
                                                          CsSyntaxBuilder **triviaList) {
    // Consume everything from the end of the current mid-conflict marker to the start of the next
    // end-conflict marker
    cs_lex_start(self);
    const bool hitNextMarker = cs_lexer_scan_conflict_body(&self->TextWindow, atSecondMiddleMarker);
    if (cs_lex_current_lexeme_width(self) > 0) {
        cs_lex_add_trivia(self, cs_trivia(CS_SYNTAX_KIND_DisabledTextTrivia, cs_lex_get_non_interned_lexeme_text(self)),
                          triviaList);
    }
    if (hitNextMarker) {
        cs_lex_lex_conflict_marker_trivia(self, triviaList);
    }
    return (*triviaList);
}

void cs_lex_lex_conflict_marker_end_of_line(CsLexer *self, CsSyntaxBuilder **triviaList) {
    cs_lex_start(self);
    cs_lexer_scan_newlines(&self->TextWindow);
    if (cs_lex_current_lexeme_width(self) > 0) {
        cs_lex_add_trivia(self, cs_trivia(CS_SYNTAX_KIND_EndOfLineTrivia, cs_lex_get_non_interned_lexeme_text(self)),
                          triviaList);
    }
}

void cs_lex_lex_conflict_marker_header(CsLexer *self, CsSyntaxBuilder **triviaList) {
    cs_lexer_scan_line(&self->TextWindow, true);
    cs_lex_add_trivia(self, cs_trivia(CS_SYNTAX_KIND_ConflictMarkerTrivia, cs_lex_get_non_interned_lexeme_text(self)),
                      triviaList);
}

void cs_lex_add_trivia(CsLexer *self, CsGreenNode *trivia, CsSyntaxBuilder **list) {
    if (cs_lex_has_errors(self)) {
        trivia = cs_node_diagnostics(trivia, self->_errors.items, ((int)self->_errors.len));
    }
    if ((*list) == NULL) {
        (*list) = cs_list_builder();
    }
    cs_list_add((*list), trivia);
}

void cs_lex_scan_multi_line_comment(CsLexer *self, bool *isTerminated, char16_t delimiter) {
    (*isTerminated) = cs_lexer_scan_block_comment(&self->TextWindow, delimiter);
}

void cs_lex_scan_to_end_of_line(CsLexer *self) {
    cs_lexer_scan_line(&self->TextWindow, false);
}

CsGreenNode *cs_lex_scan_end_of_line(CsLexer *self) {
    const int start = self->TextWindow.position;
    const char16_t ch = cs_lexer_peek(&self->TextWindow, 0);
    const int width = cs_lexer_scan_newline(&self->TextWindow);
    if (width == 0) return NULL;
    if (ch == u'\r') return cs_trivia(CS_SYNTAX_KIND_EndOfLineTrivia, width == 2 ? CS_TEXT(u"\r\n") : CS_TEXT(u"\r"));
    if (ch == u'\n') return cs_trivia(CS_SYNTAX_KIND_EndOfLineTrivia, CS_TEXT(u"\n"));
    return cs_trivia(CS_SYNTAX_KIND_EndOfLineTrivia,
                     cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start), (size_t)(width)));
}

CsGreenNode *cs_lex_scan_whitespace(CsLexer *self) {
    const bool onlySpaces = cs_lexer_scan_whitespace(&self->TextWindow);
    if (cs_lex_current_lexeme_width(self) == 1 && onlySpaces) {
        return cs_green_space();
    } else {
        // (LexerCache.LookupWhitespaceTrivia only shares identical trivia.)
        return cs_trivia(CS_SYNTAX_KIND_WhitespaceTrivia, cs_lex_get_interned_lexeme_text(self));
    }
}

typedef struct {
    CsLexer *lexer;
    CsSyntaxBuilder **list;
} LexLexDirectiveAndExcludedTriviaState;

static void lex_lex_directive_and_excluded_trivia_directive(void *context, bool active, bool endActive,
                                                            bool followingToken, CsDirectiveRecord *result) {
    LexLexDirectiveAndExcludedTriviaState *state = ((LexLexDirectiveAndExcludedTriviaState *)context);
    CsGreenNode *directive = cs_lex_lex_single_directive(state->lexer, active, endActive, followingToken, state->list);
    (*result) = (CsDirectiveRecord){directive->kind, {0}, ((directive->bool_fields & 1) != 0)};
}

static bool lex_lex_directive_and_excluded_trivia_disabled(void *context) {
    LexLexDirectiveAndExcludedTriviaState *state = ((LexLexDirectiveAndExcludedTriviaState *)context);
    bool hasDirective;
    CsGreenNode *text = cs_lex_lex_disabled_text(state->lexer, &hasDirective);
    if (text) cs_lex_add_trivia(state->lexer, text, state->list);
    return hasDirective;
}

void cs_lex_lex_directive_and_excluded_trivia(CsLexer *self, bool isFollowingToken, CsSyntaxBuilder **triviaList) {
    LexLexDirectiveAndExcludedTriviaState frame = {self, triviaList};
    static const CsDirectiveTriviaOps ops = {
        lex_lex_directive_and_excluded_trivia_directive,
        lex_lex_directive_and_excluded_trivia_disabled,
    };
    cs_directive_lex_trivia(&ops, &frame, isFollowingToken);
}

CsGreenNode *cs_lex_lex_single_directive(CsLexer *self, bool isActive, bool endIsActive, bool isFollowingToken,
                                         CsSyntaxBuilder **triviaList) {
    if (cs_fact_is_whitespace(cs_lexer_peek(&self->TextWindow, 0))) {
        cs_lex_start(self);
        cs_lex_add_trivia(self, cs_lex_scan_whitespace(self), triviaList);
    }
    CsGreenNode *directive = cs_lex_parse_directive(self, isActive, endIsActive, isFollowingToken);
    cs_lex_add_trivia(self, directive, triviaList);
    cs_apply_directives(self, directive);
    return directive;
}

CsGreenNode *cs_lex_parse_directive(CsLexer *self, bool isActive, bool endIsActive, bool isFollowingToken) {
    CsLexerMode saveMode = self->_mode;
    if (!self->_directiveParser) {
        self->_directiveParser = cs_node_alloc(sizeof(CsParser), alignof(CsParser));
        cs_parser_init(self->_directiveParser, self, CS_LEXER_MODE_Directive, false);
    }
    cs_dir_re_initialize(self->_directiveParser, self->_directives);
    CsGreenNode *directive = cs_dir_parse_directive(self->_directiveParser, isActive, endIsActive, isFollowingToken);
    self->_mode = saveMode;
    return directive;
}

CsGreenNode *cs_lex_lex_disabled_text(CsLexer *self, bool *followedByDirective) {
    cs_lex_start(self);
    (*followedByDirective) = cs_lexer_scan_disabled(&self->TextWindow, self->_allowPreprocessorDirectives);
    return cs_lex_current_lexeme_width(self) > 0
               ? cs_trivia(CS_SYNTAX_KIND_DisabledTextTrivia, cs_lex_get_non_interned_lexeme_text(self))
               : NULL;
}

CsGreenText cs_lex_lex_optional_preprocessing_message(CsLexer *self) {
    int start = self->TextWindow.position;
    cs_lex_scan_to_end_of_line(self);
    if (self->TextWindow.position == start) return (CsGreenText){0};
    return cs_text_slice(cs_window_text(&self->TextWindow), (size_t)(start),
                         (size_t)(self->TextWindow.position - (start)));
}

CsGreenNode *cs_lex_lex_end_of_directive_after_optional_preprocessing_message(CsLexer *self, CsGreenNode *leading) {
    // now try to consume the EOL if there.
    CsSyntaxBuilder *directiveTriviaCache = self->_directiveTriviaCache;
    if ((directiveTriviaCache != NULL)) directiveTriviaCache->count = 0;
    self->_directiveTriviaCache = NULL;
    cs_lex_lex_directive_trailing_trivia(self, true, &directiveTriviaCache);
    CsGreenNode *trailing = cs_list_build(directiveTriviaCache);
    self->_directiveTriviaCache = directiveTriviaCache;
    CsGreenNode *endOfDirective = cs_node_require(
        cs_green_default_token(cs_syntax_current_arena(), CS_SYNTAX_KIND_EndOfDirectiveToken, leading, trailing));
    return endOfDirective;
}

CsGreenNode *cs_lex_lex_end_of_directive_with_optional_preprocessing_message(CsLexer *self) {
    CsGreenText message = cs_lex_lex_optional_preprocessing_message(self);
    CsGreenNode *leading = message.size ? cs_trivia(CS_SYNTAX_KIND_PreprocessingMessageTrivia, message) : NULL;
    return cs_lex_lex_end_of_directive_after_optional_preprocessing_message(self, leading);
}

CsGreenNode *cs_lex_lex_end_of_directive_with_optional_content(CsLexer *self, CsGreenNode **content) {
    CsGreenText message = cs_lex_lex_optional_preprocessing_message(self);
    // SyntaxToken.StringLiteral(message): a StringLiteralToken whose text and value are the message.
    (*content) =
        message.size ? cs_literal_token(NULL, message, CS_SYNTAX_KIND_StringLiteralToken, message, NULL) : NULL;
    return cs_lex_lex_end_of_directive_after_optional_preprocessing_message(self, NULL);
}

bool cs_lex_scan_directive_token(CsLexer *self, CsTokenInfo *info) {
    const CsSyntaxKind kind = cs_lexer_scan_directive_token(&self->TextWindow);
    switch (kind) {
        case CS_SYNTAX_KIND_NumericLiteralToken:
            info->Kind = kind;
            info->Text_ = cs_lex_get_interned_lexeme_text(self);
            info->HasText = true;
            info->ValueKind = CS_SPECIAL_TYPE_System_Int32;
            info->IntValue = cs_lex_get_value_int32(self, info->Text_, false);
            break;
        case CS_SYNTAX_KIND_StringLiteralToken: cs_lex_scan_string_literal(self, info, true); break;
        case CS_SYNTAX_KIND_None: {
            char16_t character = cs_lexer_peek(&self->TextWindow, 0);
            const bool escaped = character == u'\\';
            char16_t surrogate;
            if (escaped) character = cs_lex_peek_char_or_unicode_escape(self, &surrogate);
            if (cs_fact_is_identifier_start_character(character)) {
                cs_lex_scan_identifier_or_keyword(self, info);
                break;
            }
            if (escaped) {
                CsGreenDiagnostic error = {0};
                cs_lex_next_char_or_unicode_escape(self, &surrogate, &error);
                cs_lex_add_error_optional(self, error);
            } else {
                cs_lexer_advance(&self->TextWindow, 1);
            }
            info->Kind = CS_SYNTAX_KIND_None;
            info->Text_ = cs_lex_get_interned_lexeme_text(self);
            info->HasText = true;
            break;
        }
        default: info->Kind = kind; break;
    }
    return info->Kind != CS_SYNTAX_KIND_None;
}

typedef struct {
    CsLexer *lexer;
    CsSyntaxBuilder **list;
    CsGreenNode *node;
} LexLexDirectiveTrailingTriviaState;

static CsLexerDirectiveTrivia lex_lex_directive_trailing_trivia_lex_directive_trivia(void *context) {
    LexLexDirectiveTrailingTriviaState *state = ((LexLexDirectiveTrailingTriviaState *)context);
    state->node = cs_lex_lex_directive_trivia(state->lexer);
    if (!state->node) return CS_LEXER_TRIVIA_NONE;
    if (state->node->kind == CS_SYNTAX_KIND_EndOfLineTrivia) return CS_LEXER_TRIVIA_NEWLINE;
    return CS_LEXER_TRIVIA_COMMENT;
}

static void lex_lex_directive_trailing_trivia_add_trivia(void *context) {
    LexLexDirectiveTrailingTriviaState *state = ((LexLexDirectiveTrailingTriviaState *)context);
    cs_lex_add_trivia(state->lexer, state->node, state->list);
}

void cs_lex_lex_directive_trailing_trivia(CsLexer *self, bool includeEndOfLine, CsSyntaxBuilder **trivia) {
    LexLexDirectiveTrailingTriviaState frame = {self, trivia, NULL};
    cs_lexer_scan_directive_trivia(&self->TextWindow, includeEndOfLine, &frame,
                                   lex_lex_directive_trailing_trivia_lex_directive_trivia,
                                   lex_lex_directive_trailing_trivia_add_trivia);
}

CsGreenNode *cs_lex_lex_directive_trivia(CsLexer *self) {
    cs_lex_start(self);
    switch (cs_lexer_directive_trivia(&self->TextWindow)) {
        case CS_LEXER_TRIVIA_COMMENT:
            cs_lex_scan_to_end_of_line(self);
            return cs_node_require(
                cs_green_make_comment(cs_syntax_current_arena(), cs_lex_get_non_interned_lexeme_text(self)));
        case CS_LEXER_TRIVIA_NEWLINE: return cs_lex_scan_end_of_line(self);
        case CS_LEXER_TRIVIA_SPACE: return cs_lex_scan_whitespace(self);
        default: return NULL;
    }
}
