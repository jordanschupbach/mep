// C# syntax parser. Based on Roslyn (MIT, .NET Foundation and Contributors).
#include "csharp_parser_internal.h"

static char16_t lex_scan_string_literal_escape(void *context, char16_t *surrogate) {
    return cs_lex_scan_escape_sequence(((CsLexer *)context), surrogate);
}

static void lex_scan_string_literal_append(void *context, char16_t ch) {
    cs_buffer_push(&((CsLexer *)context)->_builder, ch);
}

void cs_lex_scan_string_literal(CsLexer *self, CsTokenInfo *info, bool inDirective) {
    if (cs_lexer_peek(&self->TextWindow, 0) == u'"' && cs_lexer_peek(&self->TextWindow, 1) == u'"' &&
        cs_lexer_peek(&self->TextWindow, 2) == u'"') {
        cs_lex_scan_raw_string_literal(self, info, inDirective);
        if (inDirective) {
            // Reinterpret this as just a string literal so that the directive parser can consume this.
            // But report this is illegal so that the user knows to fix this up to be a normal string.
            info->Kind = CS_SYNTAX_KIND_StringLiteralToken;
            info->StringValue = CS_TEXT(u"");
            info->HasStringValue = true;
            cs_lex_add_error(self, CS_ERROR_ERR_RawStringNotInDirectives);
        }
        return;
    }
    static const CsLexerLiteralOps ops = {
        lex_scan_string_literal_escape,
        lex_scan_string_literal_append,
    };
    self->_builder.size = 0;
    CsLexerLiteral literal = {0};
    cs_lexer_scan_literal(&self->TextWindow, inDirective, &ops, self, &literal);
    if (!literal.terminated) cs_lex_add_error(self, CS_ERROR_ERR_NewlineInConst);
    info->Kind = literal.kind;
    info->Text_ = cs_lex_get_interned_lexeme_text(self);
    info->HasText = true;
    if (info->Kind == CS_SYNTAX_KIND_CharacterLiteralToken && literal.decoded_length != 1) {
        cs_lex_add_error(self, literal.decoded_length ? CS_ERROR_ERR_TooManyCharsInConst : CS_ERROR_ERR_EmptyCharConst);
    }
    info->StringValue = (!self->_builder.size) ? CS_TEXT(u"") : cs_lex_intern(cs_buffer_text(self->_builder));
    info->HasStringValue = true;
    if (info->Kind == CS_SYNTAX_KIND_CharacterLiteralToken) {
        info->CharValue = (!self->_builder.size) ? CS_LEXER_INVALID_CHARACTER : info->StringValue.data[0];
    }
}

char16_t cs_lex_scan_escape_sequence(CsLexer *self, char16_t *surrogateCharacter) {
    const int start = self->TextWindow.position;
    (*surrogateCharacter) = CS_LEXER_INVALID_CHARACTER;
    char16_t decoded;
    const CsLexerEscapeKind kind = cs_lexer_scan_escape(&self->TextWindow, &decoded);
    if (kind == CS_LEXER_ESCAPE_UNICODE) {
        CsGreenDiagnostic error = {0};
        decoded = cs_lex_next_unicode_escape(self, surrogateCharacter, &error);
        cs_lex_add_error_optional(self, error);
    } else if (kind == CS_LEXER_ESCAPE_INVALID) {
        cs_lex_add_error_at(self, start, self->TextWindow.position - start, CS_ERROR_ERR_IllegalEscape);
    }
    return decoded;
}

static void lex_scan_verbatim_string_literal_push_back(void *context, char16_t ch) {
    cs_buffer_push(&((CsLexer *)context)->_builder, ch);
}

void cs_lex_scan_verbatim_string_literal(CsLexer *self, CsTokenInfo *info) {
    self->_builder.size = 0;
    const int start = self->TextWindow.position;
    int prefixWidth;
    CsLexerLiteral literal = {0};
    cs_lexer_scan_verbatim(&self->TextWindow, lex_scan_verbatim_string_literal_push_back, self, &prefixWidth, &literal);
    if (prefixWidth >= 2) cs_lex_add_error_at(self, start, prefixWidth, CS_ERROR_ERR_IllegalAtSequence);
    if (!literal.terminated) cs_lex_add_error(self, CS_ERROR_ERR_UnterminatedStringLit);
    info->Kind = literal.kind;
    info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
    info->HasText = true;
    info->StringValue = cs_lex_intern(cs_buffer_text(self->_builder));
    info->HasStringValue = true;
}

void cs_lex_scan_interpolated_string_literal(CsLexer *self, CsTokenInfo *info) {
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
    CsGreenDiagnostic error = {0};
    CsInterpolatedStringKind kind = {0};
    CsTextRange openQuoteRange = {0};
    CsTextRange closeQuoteRange = {0};
    cs_lex_scan_interpolated_or_raw_string_literal_top(self, info, true, &error, &kind, &openQuoteRange, NULL,
                                                       &closeQuoteRange);
    cs_lex_add_error_optional(self, error);
}

void cs_lex_scan_interpolated_or_raw_string_literal_top(CsLexer *self, CsTokenInfo *info, bool isInterpolatedString,
                                                        CsGreenDiagnostic *error, CsInterpolatedStringKind *kind,
                                                        CsTextRange *openQuoteRange, CsInterpolations *interpolations,
                                                        CsTextRange *closeQuoteRange) {
    CsStringScanner subScanner = {._lexer = self, ._isInterpolatedString = isInterpolatedString};
    cs_string_scan_string_literal_top(&subScanner, kind, openQuoteRange, interpolations, closeQuoteRange);
    (*error) = subScanner.Error;
    info->Kind = CS_SYNTAX_KIND_InterpolatedStringToken;
    info->Text_ = cs_lex_get_non_interned_lexeme_text(self);
    info->HasText = true;
}

CsGreenNode *cs_lex_rescan_interpolated_string(CsGreenNode *interpolatedString) {
    // interpolatedString.ToString(): the text without the first token's leading and the last token's trailing trivia.
    CsGreenText text = cs_node_string(interpolatedString, false);
    CsSyntaxKind kind = CS_SYNTAX_KIND_InterpolatedStringToken;
    // TODO: scan the contents (perhaps using ScanInterpolatedStringLiteralContents) to reconstruct any lexical
    // errors such as // inside an expression hole
    CsGreenNode *firstToken = ((CsGreenNode *)cs_green_terminal(interpolatedString, false, false));
    CsGreenNode *lastToken = ((CsGreenNode *)cs_green_terminal(interpolatedString, true, false));
    return cs_literal_token(firstToken ? firstToken->leading : NULL, text, kind, text,
                            lastToken ? lastToken->trailing : NULL);
}

void cs_string_try_set_error(CsStringScanner *self, CsGreenDiagnostic error) {
    // only need to record the first error we hit
    if (!self->Error.code) self->Error = error;
}

typedef struct {
    CsStringScanner *scanner;
    CsInterpolations *interpolations;
} StringScanStringLiteralTopState;

static void string_scan_string_literal_top_open_issue(void *context, const CsLexerInterpolatedOpen *opener) {
    CsStringScanner *scanner = ((StringScanStringLiteralTopState *)context)->scanner;
    CsErrorCode diagnostic = {0};
    switch (opener->issue) {
        case CS_LEXER_OPEN_MISSING: diagnostic = CS_ERROR_ERR_StringMustStartWithQuoteCharacter; break;
        case CS_LEXER_OPEN_AT_SEQUENCE: diagnostic = CS_ERROR_ERR_IllegalAtSequence; break;
        case CS_LEXER_OPEN_TOO_FEW_QUOTES: diagnostic = CS_ERROR_ERR_NotEnoughQuotesForRawString; break;
        default: return;
    }
    cs_string_try_set_error(
        scanner, cs_lex_make_error_at(scanner->_lexer, opener->error_start, opener->error_width, diagnostic));
}

static void string_scan_string_literal_top_content(void *context, CsLexerInterpolatedKind literal, int dollars,
                                                   int quotes) {
    StringScanStringLiteralTopState *state = ((StringScanStringLiteralTopState *)context);
    cs_string_scan_interpolated_string_literal_contents(state->scanner, ((CsInterpolatedStringKind)literal), dollars,
                                                        quotes, state->interpolations);
}

static void string_scan_string_literal_top_close_issue(void *context, const CsLexerInterpolatedClose *closer) {
    CsStringScanner *scanner = ((StringScanStringLiteralTopState *)context)->scanner;
    CsErrorCode diagnostic = {0};
    switch (closer->issue) {
        case CS_LEXER_CLOSE_UNTERMINATED: diagnostic = CS_ERROR_ERR_UnterminatedStringLit; break;
        case CS_LEXER_CLOSE_RAW_UNTERMINATED: diagnostic = CS_ERROR_ERR_UnterminatedRawString; break;
        case CS_LEXER_CLOSE_EXCESS_QUOTES: diagnostic = CS_ERROR_ERR_TooManyQuotesForRawString; break;
        case CS_LEXER_CLOSE_OWN_LINE: diagnostic = CS_ERROR_ERR_RawStringDelimiterOnOwnLine; break;
        default: return;
    }
    cs_string_try_set_error(
        scanner, cs_lex_make_error_at(scanner->_lexer, closer->error_start, closer->error_width, diagnostic));
}

void cs_string_scan_string_literal_top(CsStringScanner *self, CsInterpolatedStringKind *kind,
                                       CsTextRange *openQuoteRange, CsInterpolations *interpolations,
                                       CsTextRange *closeQuoteRange) {
    StringScanStringLiteralTopState frame = {self, interpolations};
    static const CsLexerInterpolatedOps ops = {
        string_scan_string_literal_top_open_issue,
        string_scan_string_literal_top_content,
        string_scan_string_literal_top_close_issue,
    };
    CsLexerInterpolatedRanges result = {0};
    cs_lexer_scan_interpolated(&self->_lexer->TextWindow, self->_isInterpolatedString, &ops, &frame, &result);
    (*kind) = ((CsInterpolatedStringKind)result.kind);
    (*openQuoteRange) = (CsTextRange){result.open_start, result.open_end};
    (*closeQuoteRange) = (CsTextRange){result.close_start, result.close_end};
}

typedef struct {
    CsStringScanner *scanner;
    CsInterpolatedStringKind kind;
    int dollars;
    CsInterpolations *interpolations;
} StringScanInterpolatedStringLiteralContentsState;

static bool string_scan_interpolated_string_literal_contents_recovering(void *context) {
    return cs_string_recovering_from_runaway_lexing(
        ((StringScanInterpolatedStringLiteralContentsState *)context)->scanner);
}

static void string_scan_interpolated_string_literal_contents_brace(void *context, bool opening) {
    StringScanInterpolatedStringLiteralContentsState *state =
        ((StringScanInterpolatedStringLiteralContentsState *)context);
    cs_string_scan_brace_in_content(state->scanner, state->kind, state->dollars, opening, state->interpolations);
}

static char16_t string_scan_interpolated_string_literal_contents_escape(void *context) {
    char16_t surrogate;
    return cs_lex_scan_escape_sequence(((StringScanInterpolatedStringLiteralContentsState *)context)->scanner->_lexer,
                                       &surrogate);
}

static void string_scan_interpolated_string_literal_contents_diagnose(void *context, int start, int width,
                                                                      char16_t brace) {
    CsStringScanner *scanner = ((StringScanInterpolatedStringLiteralContentsState *)context)->scanner;
    if (brace) {
        cs_string_try_set_error(scanner,
                                cs_lex_make_error_at_args(scanner->_lexer, start, width, CS_ERROR_ERR_EscapedCurly,
                                                          (CsErrorArgs){.items = {cs_char_text(brace)}, .len = 1}));
    } else {
        cs_string_try_set_error(
            scanner, cs_lex_make_error_at(scanner->_lexer, start, width, CS_ERROR_ERR_RawStringMustContainContent));
    }
}

void cs_string_scan_interpolated_string_literal_contents(CsStringScanner *self, CsInterpolatedStringKind kind,
                                                         int startingDollarSignCount, int startingQuoteCount,
                                                         CsInterpolations *interpolations) {
    StringScanInterpolatedStringLiteralContentsState frame = {self, kind, startingDollarSignCount, interpolations};
    static const CsLexerInterpolatedContentOps ops = {
        string_scan_interpolated_string_literal_contents_recovering,
        string_scan_interpolated_string_literal_contents_brace,
        string_scan_interpolated_string_literal_contents_escape,
        string_scan_interpolated_string_literal_contents_diagnose,
    };
    cs_lexer_scan_interpolated_content(&self->_lexer->TextWindow, ((CsLexerInterpolatedKind)kind), startingQuoteCount,
                                       self->_isInterpolatedString, &ops, &frame);
}

typedef struct {
    CsStringScanner *scanner;
    CsInterpolatedStringKind kind;
    CsInterpolations *interpolations;
} StringScanBraceInContentState;

static void string_scan_brace_in_content_hole(void *context, int *colonStart, int *colonEnd) {
    StringScanBraceInContentState *state = ((StringScanBraceInContentState *)context);
    CsTextRange colon = {0};
    cs_string_scan_interpolated_string_literal_hole_balanced_text(state->scanner, state->kind, u'}', true, &colon);
    (*colonStart) = colon.start;
    (*colonEnd) = colon.end;
}

static void string_scan_brace_in_content_diagnose(void *context, CsLexerBraceIssue issue, int start, int width) {
    CsStringScanner *scanner = ((StringScanBraceInContentState *)context)->scanner;
    if (issue == CS_LEXER_BRACE_UNESCAPED) {
        cs_string_try_set_error(scanner,
                                cs_lex_make_error_at_args(scanner->_lexer, start, width, CS_ERROR_ERR_UnescapedCurly,
                                                          (CsErrorArgs){.items = {CS_TEXT(u"}")}, .len = 1}));
        return;
    }
    CsErrorCode diagnostic = {0};
    switch (issue) {
        case CS_LEXER_BRACE_RAW_CLOSE_EXCESS: diagnostic = CS_ERROR_ERR_TooManyCloseBracesForRawString; break;
        case CS_LEXER_BRACE_RAW_OPEN_EXCESS: diagnostic = CS_ERROR_ERR_TooManyOpenBracesForRawString; break;
        case CS_LEXER_BRACE_RAW_CLOSE_SHORT: diagnostic = CS_ERROR_ERR_NotEnoughCloseBracesForRawString; break;
        default: diagnostic = CS_ERROR_ERR_UnclosedExpressionHole; break;
    }
    cs_string_try_set_error(scanner, cs_lex_make_error_at(scanner->_lexer, start, width, diagnostic));
}

static void string_scan_brace_in_content_record(void *context, int openStart, int openEnd, int colonStart, int colonEnd,
                                                int closeStart, int closeEnd) {
    CsInterpolations *items = ((StringScanBraceInContentState *)context)->interpolations;
    if (items)
        array_push(items, ((CsInterpolation){{openStart, openEnd}, {colonStart, colonEnd}, {closeStart, closeEnd}}));
}

void cs_string_scan_brace_in_content(CsStringScanner *self, CsInterpolatedStringKind kind, int dollars, bool opening,
                                     CsInterpolations *interpolations) {
    StringScanBraceInContentState frame = {self, kind, interpolations};
    static const CsLexerBraceOps ops = {
        string_scan_brace_in_content_hole,
        string_scan_brace_in_content_diagnose,
        string_scan_brace_in_content_record,
    };
    cs_lexer_scan_interpolated_brace(&self->_lexer->TextWindow, ((CsLexerInterpolatedKind)kind), dollars, opening, &ops,
                                     &frame);
}

static bool string_scan_interpolated_string_literal_hole_balanced_text_recovering(void *context) {
    return cs_string_recovering_from_runaway_lexing(((CsStringScanner *)context));
}

static void string_scan_interpolated_string_literal_hole_balanced_text_nested_string(void *context, bool prefixed) {
    CsLexer *lexer = ((CsStringScanner *)context)->_lexer;
    CsTokenInfo discard = {0};
    if (prefixed)
        cs_lex_try_scan_prefixed_string(lexer, &discard);
    else
        cs_lex_scan_string_literal(lexer, &discard, false);
}

static char16_t string_scan_interpolated_string_literal_hole_balanced_text_escape(void *context) {
    char16_t surrogate;
    return cs_lex_scan_escape_sequence(((CsStringScanner *)context)->_lexer, &surrogate);
}

static void string_scan_interpolated_string_literal_hole_balanced_text_diagnose(void *context, CsLexerHoleIssue issue,
                                                                                int start, char16_t argument) {
    CsStringScanner *scanner = ((CsStringScanner *)context);
    CsErrorCode diagnostic = {0};
    switch (issue) {
        case CS_LEXER_HOLE_ESCAPED: diagnostic = CS_ERROR_ERR_EscapedCurly; break;
        case CS_LEXER_HOLE_UNEXPECTED: diagnostic = CS_ERROR_ERR_UnexpectedCharacter; break;
        default: diagnostic = CS_ERROR_ERR_SyntaxError; break;
    }
    cs_string_try_set_error(scanner,
                            cs_lex_make_error_at_args(scanner->_lexer, start, 1, diagnostic,
                                                      (CsErrorArgs){.items = {cs_char_text(argument)}, .len = 1}));
}

void cs_string_scan_interpolated_string_literal_hole_balanced_text(CsStringScanner *self, CsInterpolatedStringKind kind,
                                                                   char16_t endingChar, bool isHole,
                                                                   CsTextRange *colonRange) {
    static const CsLexerHoleOps ops = {
        string_scan_interpolated_string_literal_hole_balanced_text_recovering,
        string_scan_interpolated_string_literal_hole_balanced_text_nested_string,
        string_scan_interpolated_string_literal_hole_balanced_text_escape,
        string_scan_interpolated_string_literal_hole_balanced_text_diagnose,
    };
    cs_lexer_scan_interpolated_hole(&self->_lexer->TextWindow, ((CsLexerInterpolatedKind)kind), endingChar, isHole,
                                    &ops, self, &colonRange->start, &colonRange->end);
}

void cs_lex_scan_raw_string_literal(CsLexer *self, CsTokenInfo *info, bool inDirective) {
    self->_builder.size = 0;
    info->Kind = cs_lexer_scan_raw_literal(&self->TextWindow, inDirective);
    // The parser validates raw-string delimiters and computes the value.
    info->Text_ = cs_lex_get_interned_lexeme_text(self);
    info->HasText = true;
}
bool cs_string_recovering_from_runaway_lexing(CsStringScanner *self) {
    return self->Error.code != 0;
}
