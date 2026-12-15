#include "csharp_lexer_cursor.h"
#include <limits.h>
#include <string.h>

bool cs_lexer_scan_whitespace(CsLexerCursor* cursor) {
    bool only_spaces = true;
    for (;;) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch != u' ') {
            if (ch != u'\t' && ch != u'\v' && ch != u'\f' && ch != u'\x1a' &&
                !(ch > 127 && cs_fact_is_whitespace(ch))) {
                return only_spaces;
            }
            only_spaces = false;
        }
        cs_lexer_advance(cursor, 1);
    }
}

int cs_lexer_scan_newline(CsLexerCursor* cursor) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (!cs_fact_is_new_line(ch)) return 0;
    const int width = cs_lexer_newline_width(ch, cs_lexer_peek(cursor, 1));
    cs_lexer_advance(cursor, width);
    return width;
}

void cs_lexer_scan_newlines(CsLexerCursor* cursor) {
    while (cs_fact_is_new_line(cs_lexer_peek(cursor, 0))) cs_lexer_advance(cursor, 1);
}

void cs_lexer_scan_line(CsLexerCursor* cursor, bool stop_on_invalid) {
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_new_line(ch) || (stop_on_invalid && ch == CS_LEXER_INVALID_CHARACTER)) return;
        cs_lexer_advance(cursor, 1);
    }
}

bool cs_lexer_scan_block_comment(CsLexerCursor* cursor, char16_t delimiter) {
    cs_lexer_advance(cursor, 2);
    while (!cs_lexer_at_end(cursor)) {
        if (cs_lexer_peek(cursor, 0) == u'*' && cs_lexer_peek(cursor, 1) == delimiter) {
            cs_lexer_advance(cursor, 2);
            return true;
        }
        cs_lexer_advance(cursor, 1);
    }
    return false;
}

bool cs_lexer_is_conflict_marker(const CsLexerCursor* cursor) {
    if (cursor->position != 0 && !cs_fact_is_new_line(cs_lexer_previous(cursor))) return false;
    if (cs_lexer_at_end(cursor) || cursor->length - cursor->position < CS_LEXER_CONFLICT_MARKER_WIDTH) {
        return false;
    }
    const char16_t first = cs_lexer_peek(cursor, 0);
    for (int i = 1; i < CS_LEXER_CONFLICT_MARKER_WIDTH; ++i) {
        if (cs_lexer_peek(cursor, i) != first) return false;
    }
    return first == u'|' || first == u'=' || cs_lexer_peek(cursor, CS_LEXER_CONFLICT_MARKER_WIDTH) == u' ';
}

bool cs_lexer_scan_conflict_body(CsLexerCursor* cursor, bool at_second_middle_marker) {
    for (;;) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch == CS_LEXER_INVALID_CHARACTER) return false;
        if ((ch == u'>' || (!at_second_middle_marker && ch == u'=')) && cs_lexer_is_conflict_marker(cursor)) {
            return true;
        }
        cs_lexer_advance(cursor, 1);
    }
}

bool cs_lexer_scan_disabled(CsLexerCursor* cursor, bool allow_directives) {
    int line_start = cursor->position;
    bool all_whitespace = true;
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch == u'#' && allow_directives && all_whitespace) {
            // Leave indentation for the directive lexer.
            cursor->position = line_start;
            return true;
        }
        if (cs_lexer_scan_newline(cursor)) {
            line_start = cursor->position;
            all_whitespace = true;
        } else {
            all_whitespace = all_whitespace && cs_fact_is_whitespace(ch);
            cs_lexer_advance(cursor, 1);
        }
    }
    return false;
}

CsLexerDirectiveTrivia cs_lexer_directive_trivia(const CsLexerCursor* cursor) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (ch == u'/' && cs_lexer_peek(cursor, 1) == u'/') return CS_LEXER_TRIVIA_COMMENT;
    if (ch == u'\r' || ch == u'\n') return CS_LEXER_TRIVIA_NEWLINE;
    if (cs_fact_is_whitespace(ch)) return CS_LEXER_TRIVIA_SPACE;
    if (cs_fact_is_new_line(ch)) return CS_LEXER_TRIVIA_NEWLINE;
    return CS_LEXER_TRIVIA_NONE;
}

CsSyntaxKind cs_lexer_scan_directive_token(CsLexerCursor* cursor) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (cs_lexer_at_end(cursor) || cs_fact_is_new_line(ch)) return CS_SYNTAX_KIND_EndOfDirectiveToken;
    if (ch >= u'0' && ch <= u'9') {
        do {
            cs_lexer_advance(cursor, 1);
        } while (cs_fact_is_dec_digit(cs_lexer_peek(cursor, 0)));
        return CS_SYNTAX_KIND_NumericLiteralToken;
    }

    CsSyntaxKind kind;
    switch (ch) {
        case u'"': return CS_SYNTAX_KIND_StringLiteralToken;
        case u'#': kind = CS_SYNTAX_KIND_HashToken; break;
        case u'(': kind = CS_SYNTAX_KIND_OpenParenToken; break;
        case u')': kind = CS_SYNTAX_KIND_CloseParenToken; break;
        case u',': kind = CS_SYNTAX_KIND_CommaToken; break;
        case u'-': kind = CS_SYNTAX_KIND_MinusToken; break;
        case u':': kind = CS_SYNTAX_KIND_ColonToken; break;
        case u'!':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_ExclamationEqualsToken
                                                      : CS_SYNTAX_KIND_ExclamationToken;
        case u'=':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_EqualsEqualsToken
                                                      : CS_SYNTAX_KIND_EqualsToken;
        case u'&':
        case u'|':
            if (cs_lexer_peek(cursor, 1) != ch) return CS_SYNTAX_KIND_None;
            cs_lexer_advance(cursor, 2);
            return ch == u'&' ? CS_SYNTAX_KIND_AmpersandAmpersandToken : CS_SYNTAX_KIND_BarBarToken;
        default:
            return CS_SYNTAX_KIND_None;
    }
    cs_lexer_advance(cursor, 1);
    return kind;
}

static bool scan_digits(CsLexerCursor* cursor, void* context, void (*append)(void*, char16_t),
                        CsLexerNumber* result) {
    bool digits = false;
    bool trailing_underscore = false;
    if (cs_lexer_peek(cursor, 0) == u'_' && !result->hexadecimal && !result->binary) {
        result->misplaced_underscore = true;
    }
    for (;;) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch == u'_') {
            trailing_underscore = true;
        } else {
            const bool valid = result->hexadecimal ? cs_fact_is_hex_digit(ch) :
                               result->binary ? cs_fact_is_binary_digit(ch) : cs_fact_is_dec_digit(ch);
            if (!valid) break;
            append(context, ch);
            digits = true;
            trailing_underscore = false;
        }
        cs_lexer_advance(cursor, 1);
    }
    result->misplaced_underscore |= trailing_underscore;
    return digits;
}

static void scan_integer_suffix(CsLexerCursor* cursor, CsLexerNumber* result) {
    for (int i = 0; i < 2; ++i) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if ((ch == u'l' || ch == u'L') && !result->long_suffix) result->long_suffix = true;
        else if ((ch == u'u' || ch == u'U') && !result->unsigned_suffix) result->unsigned_suffix = true;
        else break;
        cs_lexer_advance(cursor, 1);
    }
}

bool cs_lexer_scan_number(CsLexerCursor* cursor, bool debugger, void* context,
                          void (*append)(void*, char16_t), void (*invalid_exponent)(void*), CsLexerNumber* result) {
    const int start = cursor->position;
    *result = (CsLexerNumber){0};
    if (cs_lexer_peek(cursor, 0) == u'0') {
        const char16_t next = cs_lexer_peek(cursor, 1);
        result->hexadecimal = next == u'x' || next == u'X';
        result->binary = next == u'b' || next == u'B';
        if (result->hexadecimal || result->binary) cs_lexer_advance(cursor, 2);
    }
    const bool digits = scan_digits(cursor, context, append, result);
    if (result->hexadecimal || result->binary) {
        scan_integer_suffix(cursor, result);
        return true;
    }

    if (debugger && cs_lexer_try_advance(cursor, u'#')) {
        result->debugger_identifier = true;
        return true;
    }

    bool real = false;
    if (cs_lexer_peek(cursor, 0) == u'.') {
        if (cs_fact_is_dec_digit(cs_lexer_peek(cursor, 1))) {
            real = true;
            append(context, cs_lexer_next(cursor));
            scan_digits(cursor, context, append, result);
        } else if (!digits) {
            cursor->position = start;
            return false;
        }
    }

    char16_t ch = cs_lexer_peek(cursor, 0);
    if (ch == u'e' || ch == u'E') {
        real = true;
        append(context, cs_lexer_next(cursor));
        ch = cs_lexer_peek(cursor, 0);
        if (ch == u'-' || ch == u'+') append(context, cs_lexer_next(cursor));
        ch = cs_lexer_peek(cursor, 0);
        if (!cs_fact_is_dec_digit(ch) && ch != u'_') {
            invalid_exponent(context);
            append(context, u'0');
        } else {
            scan_digits(cursor, context, append, result);
        }
    }

    ch = cs_lexer_peek(cursor, 0);
    switch (ch) {
        case u'f': case u'F': result->kind = CS_LEXER_NUMBER_SINGLE; break;
        case u'd': case u'D': result->kind = CS_LEXER_NUMBER_DOUBLE; break;
        case u'm': case u'M': result->kind = CS_LEXER_NUMBER_DECIMAL; break;
        default:
            if (real) result->kind = CS_LEXER_NUMBER_DOUBLE;
            else scan_integer_suffix(cursor, result);
            return true;
    }
    cs_lexer_advance(cursor, 1);
    return true;
}

bool cs_lexer_parse_uint64(CsFactText text, bool hexadecimal, bool binary, uint64_t* result) {
    *result = 0;
    if (binary) {
        for (size_t i = 0; i < text.length; ++i) {
            if ((*result >> 63) != 0) return false;
            *result = (*result << 1) | (uint64_t)cs_fact_binary_value(text.data[i]);
        }
        return true;
    }
    if (text.length == 0) return false;

    uint64_t value = 0;
    for (size_t i = 0; i < text.length; ++i) {
        const char16_t ch = text.data[i];
        if (hexadecimal) {
            if (!cs_fact_is_hex_digit(ch) || (value >> 60) != 0) return false;
            value = (value << 4) | (uint64_t)cs_fact_hex_value(ch);
        } else {
            if (!cs_fact_is_dec_digit(ch)) return false;
            const uint64_t digit = (uint64_t)(ch - u'0');
            if (value > (UINT64_MAX - digit) / 10) return false;
            value = value * 10 + digit;
        }
    }
    *result = value;
    return true;
}

CsLexerIntegerKind cs_lexer_integer_kind(uint64_t value, bool unsigned_suffix, bool long_suffix) {
    if (!long_suffix) {
        if (!unsigned_suffix && value <= INT32_MAX) return CS_LEXER_INT32;
        if (value <= UINT32_MAX) return CS_LEXER_UINT32;
    }
    if (!unsigned_suffix && value <= INT64_MAX) return CS_LEXER_INT64;
    return CS_LEXER_UINT64;
}

bool cs_lexer_scan_ascii_identifier(CsLexerCursor* cursor, bool xml_attribute) {
    const int start = cursor->position;
    for (int position = start; position < cursor->length; ++position) {
        const char16_t ch = cursor->text[position];
        switch (ch) {
        case u'&':
            if (xml_attribute) return false;
            cursor->position = position;
            return true;
        case u'\0':
        case u' ':
        case u'\r':
        case u'\n':
        case u'\t':
        case u'!':
        case u'%':
        case u'(':
        case u')':
        case u'*':
        case u'+':
        case u',':
        case u'-':
        case u'.':
        case u'/':
        case u':':
        case u';':
        case u'<':
        case u'=':
        case u'>':
        case u'?':
        case u'[':
        case u']':
        case u'^':
        case u'{':
        case u'|':
        case u'}':
        case u'~':
        case u'"':
        case u'\'':
            cursor->position = position;
            return true;
        default:
            if ((ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') || ch == u'_') continue;
            if (position > start && cs_fact_is_dec_digit(ch)) continue;
            return false;
        }
    }
    // Preserve the slow path at the end of the source window.
    return false;
}

int cs_lexer_scan_run(CsLexerCursor* cursor, char16_t character) {
    const int start = cursor->position;
    while (!cs_lexer_at_end(cursor) && cs_lexer_peek(cursor, 0) == character) cs_lexer_advance(cursor, 1);
    return cursor->position - start;
}

typedef enum { IDENT_STOP, IDENT_KEEP, IDENT_OMIT } IdentifierCharacter;

static IdentifierCharacter identifier_character(char16_t ch, bool first, bool debugger) {
    if (ch == u'$') return debugger && first ? IDENT_KEEP : IDENT_STOP;
    if (ch >= u'0' && ch <= u'9') return first ? IDENT_STOP : IDENT_KEEP;
    if ((ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') || ch == u'_') return IDENT_KEEP;
    if (ch <= 127) return IDENT_STOP;
    if (first) return cs_fact_is_identifier_start_character(ch) ? IDENT_KEEP : IDENT_STOP;
    if (!cs_fact_is_identifier_part_character(ch)) return IDENT_STOP;
    return cs_fact_is_formatting_char(ch) ? IDENT_OMIT : IDENT_KEEP;
}

void cs_lexer_scan_identifier(CsLexerCursor* cursor, bool debugger, const CsLexerIdentifierOps* ops,
                              void* context, CsLexerIdentifier* result) {
    *result = (CsLexerIdentifier){0};
    result->at_count = cs_lexer_scan_run(cursor, u'@');
    bool first = true;
    while (!cs_lexer_at_end(cursor)) {
        char16_t ch = cs_lexer_peek(cursor, 0);
        char16_t surrogate = CS_LEXER_INVALID_CHARACTER;
        const bool escaped = ch == u'\\' && ops->is_escape(context);
        if (escaped) {
            result->escaped = true;
            ch = ops->peek_escape(context, &surrogate);
        }

        const char16_t next = cs_lexer_peek(cursor, 1);
        if (first && debugger && ch == u'<' && next == u'>') {
            cs_lexer_advance(cursor, 2);
            ops->append(context, u'<');
            ops->append(context, u'>');
            first = false;
            continue;
        }
        IdentifierCharacter action = identifier_character(ch, first, debugger);
        if (first && debugger && result->at_count > 0 && ch == u'0' && (next == u'x' || next == u'X')) {
            result->object_address = true;
            action = IDENT_KEEP;
        }
        if (action == IDENT_STOP) return;
        if (escaped) ops->consume_escape(context);
        else cs_lexer_advance(cursor, 1);

        if (action == IDENT_KEEP) {
            ops->append(context, ch);
            if (surrogate != CS_LEXER_INVALID_CHARACTER) ops->append(context, surrogate);
            first = false;
        }
    }
}

bool cs_lexer_valid_object_address(CsFactText digits) {
    if (digits.length == 0) return false;
    for (size_t i = 0; i < digits.length; ++i) {
        if (!cs_fact_is_hex_digit(digits.data[i])) return false;
    }
    return true;
}

CsSyntaxKind cs_lexer_keyword(CsFactText spelling) {
    if (spelling.length > 10) return CS_SYNTAX_KIND_None;
    const CsSyntaxKind kind = cs_fact_keyword(spelling.data, spelling.length);
    return kind == CS_SYNTAX_KIND_None ? cs_fact_contextual_keyword(spelling.data, spelling.length) : kind;
}

CsSyntaxKind cs_lexer_identifier_kind(CsFactText spelling, bool directive, bool escaped_or_verbatim,
                                     CsSyntaxKind* contextual) {
    *contextual = CS_SYNTAX_KIND_None;
    if (escaped_or_verbatim) {
        *contextual = CS_SYNTAX_KIND_IdentifierToken;
        return CS_SYNTAX_KIND_IdentifierToken;
    }
    const CsSyntaxKind kind = directive ? cs_fact_preprocessor_keyword(spelling.data, spelling.length)
                                        : cs_lexer_keyword(spelling);
    if (directive ? cs_fact_is_preprocessor_contextual_keyword(kind) : cs_fact_is_contextual_keyword(kind)) {
        *contextual = kind;
        return CS_SYNTAX_KIND_IdentifierToken;
    }
    if (kind == CS_SYNTAX_KIND_None) {
        if (!directive) *contextual = CS_SYNTAX_KIND_IdentifierToken;
        return CS_SYNTAX_KIND_IdentifierToken;
    }
    return kind;
}

static CsSyntaxKind scan_syntax_punctuation(CsLexerCursor* cursor, int lexeme_start) {
    switch (cs_lexer_peek(cursor, 0)) {
        case u'.':
            // In a range such as ..0, the second dot cannot start a decimal literal.
            if (cursor->position == lexeme_start && cs_lexer_previous(cursor) == u'.' &&
                cs_fact_is_dec_digit(cs_lexer_peek(cursor, 1))) {
                cs_lexer_advance(cursor, 1);
                return CS_SYNTAX_KIND_DotToken;
            }
            return CS_SYNTAX_KIND_None;
        case u'/':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_SlashEqualsToken : CS_SYNTAX_KIND_SlashToken;
        case u',':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_CommaToken;
        case u':':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u':') ? CS_SYNTAX_KIND_ColonColonToken : CS_SYNTAX_KIND_ColonToken;
        case u';':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_SemicolonToken;
        case u'~':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_TildeToken;
        case u'!':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_ExclamationEqualsToken : CS_SYNTAX_KIND_ExclamationToken;
        case u'=':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=')   ? CS_SYNTAX_KIND_EqualsEqualsToken
                   : cs_lexer_try_advance(cursor, u'>') ? CS_SYNTAX_KIND_EqualsGreaterThanToken
                   : CS_SYNTAX_KIND_EqualsToken;
        case u'*':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_AsteriskEqualsToken : CS_SYNTAX_KIND_AsteriskToken;
        case u'(':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_OpenParenToken;
        case u')':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_CloseParenToken;
        case u'{':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_OpenBraceToken;
        case u'}':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_CloseBraceToken;
        case u'[':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_OpenBracketToken;
        case u']':
            cs_lexer_advance(cursor, 1);
            return CS_SYNTAX_KIND_CloseBracketToken;
        case u'?':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'?') ? cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_QuestionQuestionEqualsToken
                   : CS_SYNTAX_KIND_QuestionQuestionToken
                   : CS_SYNTAX_KIND_QuestionToken;
        case u'+':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=')   ? CS_SYNTAX_KIND_PlusEqualsToken
                   : cs_lexer_try_advance(cursor, u'+') ? CS_SYNTAX_KIND_PlusPlusToken
                   : CS_SYNTAX_KIND_PlusToken;
        case u'-':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=')   ? CS_SYNTAX_KIND_MinusEqualsToken
                   : cs_lexer_try_advance(cursor, u'-') ? CS_SYNTAX_KIND_MinusMinusToken
                   : cs_lexer_try_advance(cursor, u'>') ? CS_SYNTAX_KIND_MinusGreaterThanToken
                   : CS_SYNTAX_KIND_MinusToken;
        case u'%':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_PercentEqualsToken : CS_SYNTAX_KIND_PercentToken;
        case u'&':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=')   ? CS_SYNTAX_KIND_AmpersandEqualsToken
                   : cs_lexer_try_advance(cursor, u'&') ? CS_SYNTAX_KIND_AmpersandAmpersandToken
                   : CS_SYNTAX_KIND_AmpersandToken;
        case u'^':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_CaretEqualsToken : CS_SYNTAX_KIND_CaretToken;
        case u'|':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=')   ? CS_SYNTAX_KIND_BarEqualsToken
                   : cs_lexer_try_advance(cursor, u'|') ? CS_SYNTAX_KIND_BarBarToken
                   : CS_SYNTAX_KIND_BarToken;
        case u'<':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_LessThanEqualsToken
                   : cs_lexer_try_advance(cursor, u'<')
                   ? cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_LessThanLessThanEqualsToken
                   : CS_SYNTAX_KIND_LessThanLessThanToken
                   : CS_SYNTAX_KIND_LessThanToken;
        case u'>':
            cs_lexer_advance(cursor, 1);
            return cs_lexer_try_advance(cursor, u'=') ? CS_SYNTAX_KIND_GreaterThanEqualsToken : CS_SYNTAX_KIND_GreaterThanToken;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

CsLexerStringPrefix cs_lexer_string_prefix(const CsLexerCursor* cursor) {
    const char16_t first = cs_lexer_peek(cursor, 0);
    if (first == u'@') {
        int offset = 1;
        while (cs_lexer_peek(cursor, offset) == u'@') ++offset;
        const char16_t next = cs_lexer_peek(cursor, offset);
        if (next == u'"') return CS_LEXER_STRING_VERBATIM;
        if (next == u'$') return CS_LEXER_STRING_INTERPOLATED;
    } else if (first == u'$') {
        const char16_t next = cs_lexer_peek(cursor, 1);
        if (next == u'$' || next == u'@' || next == u'"') return CS_LEXER_STRING_INTERPOLATED;
    }
    return CS_LEXER_STRING_NONE;
}

void cs_lexer_consume_whitespace(CsLexerCursor* cursor) {
    while (cs_fact_is_whitespace(cs_lexer_peek(cursor, 0))) cs_lexer_advance(cursor, 1);
}

void cs_lexer_scan_syntax_trivia(CsLexerCursor* cursor, bool trailing, bool allow_directives,
                                 bool suppress_docs, const CsLexerTriviaOps* ops, void* context) {
    bool whitespace_on_line = !trailing;
    for (;;) {
        ops->start(context);
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_whitespace(ch)) {
            ops->emit(context, CS_LEXER_SYNTAX_SPACE);
            continue;
        }
        if (cs_fact_is_new_line(ch)) {
            ops->emit(context, CS_LEXER_SYNTAX_NEWLINE);
            if (trailing) return;
            whitespace_on_line = true;
            continue;
        }
        if (ch == u'#' && allow_directives) {
            ops->emit(context, trailing || !whitespace_on_line ? CS_LEXER_SYNTAX_MISPLACED_DIRECTIVE
                                                              : CS_LEXER_SYNTAX_DIRECTIVE);
            whitespace_on_line = true;
            continue;
        }
        if (!trailing && (ch == u'|' || ch == u'=' || ch == u'<') && cs_lexer_is_conflict_marker(cursor)) {
            ops->emit(context, CS_LEXER_SYNTAX_CONFLICT);
            continue;
        }

        const char16_t next = cs_lexer_peek(cursor, 1);
        if (ch == u'@' && next == u'*') {
            ops->emit(context, CS_LEXER_SYNTAX_RAZOR_COMMENT);
        } else if (ch == u'/' && (next == u'/' || next == u'*')) {
            const char16_t fourth = cs_lexer_peek(cursor, 3);
            const bool doc = !suppress_docs && cs_lexer_peek(cursor, 2) == next &&
                             fourth != next && (next != u'*' || fourth != u'/');
            if (doc) {
                if (trailing) return;
                ops->emit(context, next == u'/' ? CS_LEXER_SYNTAX_LINE_DOC : CS_LEXER_SYNTAX_BLOCK_DOC);
                continue;
            }
            ops->emit(context, next == u'/' ? CS_LEXER_SYNTAX_LINE_COMMENT : CS_LEXER_SYNTAX_BLOCK_COMMENT);
        } else {
            return;
        }
        whitespace_on_line = false;
    }
}

/* Distinguish binary floating-point overflow from underflow. */
bool cs_lexer_huge_magnitude(const char* text, size_t length) {
    int64_t point_exponent = 0;  // decimal exponent of the first significant digit (roughly)
    bool seen_nonzero = false, in_fraction = false;
    size_t i = 0;
    for (; i < length && text[i] != 'e' && text[i] != 'E'; i++) {
        char c = text[i];
        if (c == '.') {
            in_fraction = true;
            continue;
        }
        if (!seen_nonzero) {
            if (c != '0') {
                seen_nonzero = true;
                if (!in_fraction) point_exponent++;
            } else if (in_fraction) {
                point_exponent--;
            }
        } else if (!in_fraction) {
            point_exponent++;
        }
    }
    int64_t exp = 0;
    bool neg = false;
    if (i < length) {
        i++;
        if (i < length && (text[i] == '+' || text[i] == '-')) neg = text[i++] == '-';
        for (; i < length; i++) {
            if (exp < 100000000000LL) exp = exp * 10 + (text[i] - '0');
        }
    }
    return point_exponent + (neg ? -exp : exp) > 0;
}

/* Parse the decimal coefficient and round it to fit the 96-bit representation. */
bool cs_lexer_parse_decimal(const char* text, size_t length, uint32_t* high_out, uint64_t* low_out, int* scale_out) {
    enum { MAX_DIGITS = 30 };  // DecimalNumberBufferLength (29 + 1 + 1) - 1
    unsigned char digits[MAX_DIGITS + 1] = {0};
    int64_t digit_count = 0, scale = 0;
    int digit_end = 0;
    bool nonzero = false, in_decimal = false, has_nonzero_tail = false;
    size_t i = 0;
    for (; i < length; i++) {
        char ch = text[i];
        if (ch == '.') {
            in_decimal = true;
            continue;
        }
        if (ch == 'e' || ch == 'E') break;
        if (ch != '0' || nonzero) {
            if (digit_count < MAX_DIGITS) {
                digits[digit_count] = (unsigned char)ch;
                digit_end = (int)digit_count + 1;  // NumberBufferKind.Decimal: trailing zeros are kept
            } else if (ch != '0') {
                has_nonzero_tail = true;
            }
            if (!in_decimal) scale++;
            digit_count++;
            nonzero = true;
        } else if (in_decimal) {
            scale--;
        }
    }
    if (i < length) {
        i++;
        bool negative_exponent = false;
        if (i < length && (text[i] == '+' || text[i] == '-')) negative_exponent = text[i++] == '-';
        if (i < length && text[i] >= '0' && text[i] <= '9') {
            int exp = 0;
            for (; i < length && text[i] >= '0' && text[i] <= '9'; i++) {
                if (exp >= 100000000) {
                    exp = INT_MAX;
                    scale = 0;
                    break;
                }
                exp = exp * 10 + (text[i] - '0');
            }
            if (negative_exponent) exp = -exp;
            scale += exp;
        }
    }
    digits[digit_end] = 0;

    // Number.TryNumberToDecimal.
    const unsigned char *p = digits;
    int64_t e = scale;
    uint32_t c = *p;
    if (c == 0) {
        *high_out = 0;
        *low_out = 0;
        *scale_out = e >= 0 ? 0 : e < -28 ? 28 : (int)-e;
        return true;
    }
    if (e > 29) return false;  // DecimalPrecision

    uint64_t low64 = 0;
    while (e > -28) {
        e--;
        low64 *= 10;
        low64 += c - '0';
        c = *++p;
        if (low64 >= UINT64_MAX / 10) break;
        if (c == 0) {
            while (e > 0) {
                e--;
                low64 *= 10;
                if (low64 >= UINT64_MAX / 10) break;
            }
            break;
        }
    }

    uint32_t high = 0;
    while ((e > 0 || (c != 0 && e > -28)) &&
           (high < UINT32_MAX / 10 ||
            (high == UINT32_MAX / 10 &&
             (low64 < 0x9999999999999999ULL || (low64 == 0x9999999999999999ULL && c <= '5'))))) {
        // multiply by 10
        uint64_t low_product = (uint64_t)(uint32_t)low64 * 10ULL;
        uint64_t upper_product = (uint64_t)(uint32_t)(low64 >> 32) * 10ULL + (low_product >> 32);
        low64 = (uint32_t)low_product + (upper_product << 32);
        high = (uint32_t)(upper_product >> 32) + high * 10;
        if (c != 0) {
            c -= '0';
            low64 += c;
            if (low64 < c) high++;
            c = *++p;
        }
        e--;
    }

    if (c >= '5') {
        bool round = true;
        if (c == '5' && (low64 & 1) == 0) {
            c = *++p;
            bool has_zero_tail = !has_nonzero_tail;
            while (c != 0 && has_zero_tail) {
                has_zero_tail &= (c == '0');
                c = *++p;
            }
            if (has_zero_tail) round = false;  // goto NoRounding
        }
        if (round) {
            if (++low64 == 0 && ++high == 0) {
                low64 = 0x999999999999999AULL;
                high = UINT32_MAX / 10;
                e++;
            }
        }
    }
    // NoRounding:
    if (e > 0) return false;
    if (e <= -29) {
        *high_out = 0;
        *low_out = 0;
        *scale_out = 28;  // DecimalPrecision - 1
    } else {
        *high_out = high;
        *low_out = low64;
        *scale_out = (int)-e;
    }
    return true;
}

size_t cs_lexer_format_decimal(uint32_t high, uint64_t low, int scale, char* output) {
    uint32_t limbs[] = {high, (uint32_t)(low >> 32), (uint32_t)low};
    char reversed[CS_LEXER_NUMBER_TEXT_CAPACITY];
    int count = 0;
    do {
        uint64_t remainder = 0;
        for (size_t i = 0; i < sizeof(limbs) / sizeof(limbs[0]); ++i) {
            const uint64_t value = (remainder << 32) | limbs[i];
            limbs[i] = (uint32_t)(value / 10);
            remainder = value % 10;
        }
        reversed[count++] = (char)('0' + remainder);
    } while (limbs[0] || limbs[1] || limbs[2]);
    while (count <= scale) reversed[count++] = '0';

    size_t length = 0;
    for (int i = count; i > 0; --i) {
        if (i == scale) output[length++] = '.';
        output[length++] = reversed[i - 1];
    }
    return length;
}

size_t cs_lexer_format_real(const char* scientific, size_t length, bool single, char* output) {
    char digits[CS_LEXER_NUMBER_TEXT_CAPACITY];
    size_t count = 0;
    size_t input = 0;
    size_t used = 0;
    if (scientific[input] == '-') output[used++] = scientific[input++];
    for (; input < length && scientific[input] != 'e'; ++input) {
        if (scientific[input] != '.') digits[count++] = scientific[input];
    }
    ++input;
    const bool negative_exponent = input < length && scientific[input] == '-';
    if (input < length && (scientific[input] == '-' || scientific[input] == '+')) ++input;
    int exponent = 0;
    for (; input < length; ++input) exponent = exponent * 10 + (scientific[input] - '0');
    const int point = (negative_exponent ? -exponent : exponent) + 1;
    while (count > 1 && digits[count - 1] == '0') --count;
    const int precision = single ? 7 : 15;
    const int max_digits = (int)count > precision ? (int)count : precision;

    if (point > max_digits || point < -3) {
        output[used++] = digits[0];
        if (count > 1) {
            output[used++] = '.';
            memcpy(output + used, digits + 1, count - 1);
            used += count - 1;
        }
        output[used++] = 'E';
        output[used++] = negative_exponent ? '-' : '+';
        if (exponent >= 100) output[used++] = (char)('0' + exponent / 100);
        output[used++] = (char)('0' + exponent / 10 % 10);
        output[used++] = (char)('0' + exponent % 10);
    } else if (point <= 0) {
        output[used++] = '0';
        output[used++] = '.';
        memset(output + used, '0', (size_t)-point);
        used += (size_t)-point;
        memcpy(output + used, digits, count);
        used += count;
    } else if ((size_t)point >= count) {
        memcpy(output + used, digits, count);
        memset(output + used + count, '0', (size_t)point - count);
        used += (size_t)point;
    } else {
        const size_t split = (size_t)point;
        memcpy(output + used, digits, split);
        used += split;
        output[used++] = '.';
        memcpy(output + used, digits + split, count - split);
        used += count - split;
    }
    return used;
}

static bool high_surrogate(char16_t ch) {
    return ch >= 0xd800 && ch <= 0xdbff;
}

static bool low_surrogate(char16_t ch) {
    return ch >= 0xdc00 && ch <= 0xdfff;
}

bool cs_lexer_recover_unexpected(CsLexerCursor* cursor, bool escaped, int* bad_token_count) {
    if (!escaped) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        const bool pair = high_surrogate(ch) && low_surrogate(cs_lexer_peek(cursor, 1));
        cs_lexer_advance(cursor, pair ? 2 : 1);
    }
    if ((*bad_token_count)++ <= 200) return false;
    cursor->position = cursor->length;
    return true;
}

static bool supplementary_unassigned(uint32_t point) {
    if ((point & 0xfffe) == 0xfffe) return true;
    if (point >= 0x323b0 && point < 0xe0000) return true;
    if (point >= 0xe0000 && point < 0xf0000) {
        return !(point == 0xe0001 || (point >= 0xe0020 && point <= 0xe007f) ||
                 (point >= 0xe0100 && point <= 0xe01ef));
    }
    return false;
}

static void escape_hex(void (*append)(void*, char16_t), void* context, uint32_t point, bool supplementary) {
    static const char16_t digits[] = u"0123456789abcdef";
    append(context, u'\\');
    append(context, supplementary ? u'U' : u'u');
    for (int i = supplementary ? 7 : 3; i >= 0; --i) append(context, digits[(point >> (i * 4)) & 0xf]);
}

void cs_lexer_escape_nonprintable(CsFactText text, void (*append)(void* context, char16_t ch), void* context) {
    enum { LINE_SEPARATOR = 12, PARAGRAPH_SEPARATOR = 13, CONTROL = 14, SURROGATE = 16, UNASSIGNED = 29 };
    for (size_t i = 0; i < text.length; ++i) {
        const char16_t ch = text.data[i];
        const int category = cs_fact_unicode_category(ch);
        if (category == SURROGATE) {
            if (high_surrogate(ch) && i + 1 < text.length && low_surrogate(text.data[i + 1])) {
                const char16_t low = text.data[++i];
                const uint32_t point = 0x10000u + (((uint32_t)ch - 0xd800u) << 10) + ((uint32_t)low - 0xdc00u);
                if (supplementary_unassigned(point)) escape_hex(append, context, point, true);
                else {
                    append(context, ch);
                    append(context, low);
                }
            } else {
                escape_hex(append, context, ch, false);
            }
            continue;
        }

        char16_t escaped = 0;
        switch (ch) {
            case u'\\': escaped = u'\\'; break;
            case u'\0': escaped = u'0'; break;
            case u'\a': escaped = u'a'; break;
            case u'\b': escaped = u'b'; break;
            case u'\f': escaped = u'f'; break;
            case u'\n': escaped = u'n'; break;
            case u'\r': escaped = u'r'; break;
            case u'\t': escaped = u't'; break;
            case u'\v': escaped = u'v'; break;
            default: break;
        }
        if (escaped) {
            append(context, u'\\');
            append(context, escaped);
        } else if (category == CONTROL || category == UNASSIGNED || category == LINE_SEPARATOR ||
                   category == PARAGRAPH_SEPARATOR) {
            escape_hex(append, context, ch, false);
        } else {
            append(context, ch);
        }
    }
}

CsLexerTokenRoute cs_lexer_syntax_token(CsLexerCursor* cursor, int lexeme_start, bool debugger, CsSyntaxKind* fixed) {
    *fixed = scan_syntax_punctuation(cursor, lexeme_start);
    if (*fixed != CS_SYNTAX_KIND_None) return CS_LEXER_TOKEN_FIXED;

    const char16_t ch = cs_lexer_peek(cursor, 0);
    switch (ch) {
        case u'"':
        case u'\'': return CS_LEXER_TOKEN_LITERAL;
        case u'.': return CS_LEXER_TOKEN_DOT;
        case u'@': return CS_LEXER_TOKEN_AT;
        case u'$':
            if (cs_lexer_string_prefix(cursor) == CS_LEXER_STRING_INTERPOLATED) return CS_LEXER_TOKEN_INTERPOLATED;
            if (debugger) return CS_LEXER_TOKEN_IDENTIFIER;
            return CS_LEXER_TOKEN_INVALID;
        case u'\\': return CS_LEXER_TOKEN_ESCAPE;
        default:
            if (cs_lexer_at_end(cursor)) return CS_LEXER_TOKEN_END;
            if (cs_fact_is_dec_digit(ch)) return CS_LEXER_TOKEN_NUMBER;
            if (cs_fact_is_identifier_start_character(ch)) return CS_LEXER_TOKEN_IDENTIFIER;
            return CS_LEXER_TOKEN_INVALID;
    }
}

bool cs_lexer_scan_cref_identifier(CsLexerCursor* cursor, bool first, const CsLexerCrefIdentifierOps* ops,
                                   void* context) {
    bool escaped = false;
    for (;;) {
        const int start = cursor->position;
        char16_t ch;
        char16_t surrogate = CS_LEXER_INVALID_CHARACTER;
        if (cs_lexer_peek(cursor, 0) == u'&') {
            if (!ops->entity(context, &ch, &surrogate)) {
                cursor->position = start;
                return escaped;
            }
        } else {
            ch = cs_lexer_next(cursor);
        }

        if (ch == u'\\' && cursor->position == start + 1) {
            const char16_t next = cs_lexer_peek(cursor, 0);
            if (next == u'u' || next == u'U') {
                cursor->position = start;
                escaped = true;
                ch = ops->escape(context, &surrogate);
            }
        }
        const IdentifierCharacter action = identifier_character(ch, first, false);
        if (action == IDENT_STOP || (ch == CS_LEXER_INVALID_CHARACTER && cs_lexer_at_end(cursor))) {
            cursor->position = start;
            return escaped;
        }
        if (action == IDENT_KEEP) {
            ops->append(context, ch);
            if (surrogate != CS_LEXER_INVALID_CHARACTER) ops->append(context, surrogate);
            first = false;
        }
    }
}

void cs_lexer_scan_directive_trivia(CsLexerCursor* cursor, bool include_newline, void* context,
                                    CsLexerDirectiveTrivia (*scan)(void*), void (*append)(void*)) {
    for (;;) {
        const int start = cursor->position;
        const CsLexerDirectiveTrivia trivia = scan(context);
        if (trivia == CS_LEXER_TRIVIA_NONE) return;
        if (trivia == CS_LEXER_TRIVIA_NEWLINE) {
            if (include_newline) append(context);
            else cursor->position = start;
            return;
        }
        append(context);
    }
}

bool cs_lexer_scan_utf8_suffix(CsLexerCursor* cursor) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if ((ch != u'u' && ch != u'U') || cs_lexer_peek(cursor, 1) != u'8') return false;
    cs_lexer_advance(cursor, 2);
    return true;
}

void cs_lexer_scan_literal(CsLexerCursor* cursor, bool directive, const CsLexerLiteralOps* ops,
                           void* context, CsLexerLiteral* result) {
    *result = (CsLexerLiteral){0};
    const char16_t quote = cs_lexer_next(cursor);
    for (;;) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch == u'\\' && !directive) {
            char16_t surrogate;
            const char16_t decoded = ops->escape(context, &surrogate);
            ops->append(context, decoded);
            ++result->decoded_length;
            if (surrogate != CS_LEXER_INVALID_CHARACTER) {
                ops->append(context, surrogate);
                ++result->decoded_length;
            }
        } else if (ch == quote) {
            cs_lexer_advance(cursor, 1);
            result->terminated = true;
            break;
        } else if (cs_lexer_at_end(cursor) || cs_fact_is_new_line(ch)) {
            break;
        } else {
            cs_lexer_advance(cursor, 1);
            ops->append(context, ch);
            ++result->decoded_length;
        }
    }
    if (quote == u'\'') result->kind = CS_SYNTAX_KIND_CharacterLiteralToken;
    else if (!directive && cs_lexer_scan_utf8_suffix(cursor)) result->kind = CS_SYNTAX_KIND_Utf8StringLiteralToken;
    else result->kind = CS_SYNTAX_KIND_StringLiteralToken;
}

CsLexerEscapeKind cs_lexer_scan_escape(CsLexerCursor* cursor, char16_t* decoded) {
    const int start = cursor->position;
    cs_lexer_advance(cursor, 1);
    *decoded = cs_lexer_next(cursor);
    switch (*decoded) {
        case u'\'':
        case u'"':
        case u'\\': break;
        case u'0': *decoded = u'\0'; break;
        case u'a': *decoded = u'\a'; break;
        case u'b': *decoded = u'\b'; break;
        case u'e': *decoded = 0x1b; break;
        case u'f': *decoded = u'\f'; break;
        case u'n': *decoded = u'\n'; break;
        case u'r': *decoded = u'\r'; break;
        case u't': *decoded = u'\t'; break;
        case u'v': *decoded = u'\v'; break;
        case u'x':
        case u'u':
        case u'U':
            cursor->position = start;
            return CS_LEXER_ESCAPE_UNICODE;
        default:
            return CS_LEXER_ESCAPE_INVALID;
    }
    return CS_LEXER_ESCAPE_SIMPLE;
}

void cs_lexer_scan_verbatim(CsLexerCursor* cursor, void (*append)(void*, char16_t), void* context,
                            int* prefix_width, CsLexerLiteral* result) {
    *result = (CsLexerLiteral){0};
    *prefix_width = cs_lexer_scan_run(cursor, u'@');
    cs_lexer_advance(cursor, 1);
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_next(cursor);
        if (ch == u'"' && !cs_lexer_try_advance(cursor, u'"')) {
            result->terminated = true;
            break;
        }
        append(context, ch);
        ++result->decoded_length;
    }
    result->kind = cs_lexer_scan_utf8_suffix(cursor) ? CS_SYNTAX_KIND_Utf8StringLiteralToken
                                                    : CS_SYNTAX_KIND_StringLiteralToken;
}

CsSyntaxKind cs_lexer_scan_raw_literal(CsLexerCursor* cursor, bool directive) {
    const int opening_width = cs_lexer_scan_run(cursor, u'"');
    cs_lexer_consume_whitespace(cursor);
    const bool multiline = cs_fact_is_new_line(cs_lexer_peek(cursor, 0));
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_new_line(ch)) {
            if (!multiline) break;
            cs_lexer_scan_newline(cursor);
            cs_lexer_consume_whitespace(cursor);
        } else if (ch == u'"') {
            // A quote run at least as wide as the opening ends the token. The parser validates its placement and width.
            if (cs_lexer_scan_run(cursor, u'"') >= opening_width) break;
        } else {
            cs_lexer_advance(cursor, 1);
        }
    }

    const bool utf8 = !directive && cs_lexer_scan_utf8_suffix(cursor);
    if (multiline) {
        return utf8 ? CS_SYNTAX_KIND_Utf8MultiLineRawStringLiteralToken : CS_SYNTAX_KIND_MultiLineRawStringLiteralToken;
    }
    return utf8 ? CS_SYNTAX_KIND_Utf8SingleLineRawStringLiteralToken : CS_SYNTAX_KIND_SingleLineRawStringLiteralToken;
}

static bool scan_interpolated_open(CsLexerCursor* cursor, CsLexerInterpolatedOpen* result) {
    *result = (CsLexerInterpolatedOpen){0};
    const int start = cursor->position;
    const char16_t first = cs_lexer_peek(cursor, 0);
    const char16_t second = cs_lexer_peek(cursor, 1);
    const char16_t third = cs_lexer_peek(cursor, 2);
    if (((first == u'$' && second == u'@') || (first == u'@' && second == u'$')) && third == u'"') {
        result->kind = CS_LEXER_INTERPOLATED_VERBATIM;
        result->dollars = result->quotes = 1;
        cs_lexer_advance(cursor, 3);
        return true;
    }
    if (first == u'$' && second == u'"' && (third != u'"' || cs_lexer_peek(cursor, 3) != u'"')) {
        result->kind = CS_LEXER_INTERPOLATED_NORMAL;
        result->dollars = result->quotes = 1;
        cs_lexer_advance(cursor, 2);
        return true;
    }

    const int prefix = cs_lexer_scan_run(cursor, u'@');
    result->dollars = cs_lexer_scan_run(cursor, u'$');
    const int at_count = prefix + cs_lexer_scan_run(cursor, u'@');
    result->quotes = cs_lexer_scan_run(cursor, u'"');
    const int after_quotes = cursor->position;
    result->error_start = start;
    result->error_width = after_quotes - start;
    if (result->quotes == 0) {
        result->issue = CS_LEXER_OPEN_MISSING;
        result->kind = at_count == 1 && result->dollars == 1 ? CS_LEXER_INTERPOLATED_VERBATIM
                                                           : CS_LEXER_INTERPOLATED_SINGLE_RAW;
        return false;
    }
    if (at_count) {
        result->issue = CS_LEXER_OPEN_AT_SEQUENCE;
    } else if (result->quotes < 3) {
        result->issue = CS_LEXER_OPEN_TOO_FEW_QUOTES;
        result->error_start = after_quotes - result->quotes;
        result->error_width = result->quotes;
    }

    cs_lexer_consume_whitespace(cursor);
    if (cs_lexer_scan_newline(cursor)) {
        result->kind = CS_LEXER_INTERPOLATED_MULTI_RAW;
    } else {
        cursor->position = after_quotes;
        result->kind = CS_LEXER_INTERPOLATED_SINGLE_RAW;
    }
    return true;
}

static void scan_interpolated_close(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, int quotes,
                                      bool interpolated, CsLexerInterpolatedClose* result) {
    *result = (CsLexerInterpolatedClose){0};
    const int start = cursor->position;
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (kind == CS_LEXER_INTERPOLATED_NORMAL || kind == CS_LEXER_INTERPOLATED_VERBATIM) {
        if (!cs_lexer_try_advance(cursor, u'"')) {
            result->issue = CS_LEXER_CLOSE_UNTERMINATED;
            result->error_start = cs_lexer_at_end(cursor) ? start - 1 : start;
            result->error_width = 1;
        }
        return;
    }

    const bool multiline = kind == CS_LEXER_INTERPOLATED_MULTI_RAW;
    if (cs_lexer_at_end(cursor) || (!multiline && ch != u'"')) {
        result->issue = CS_LEXER_CLOSE_RAW_UNTERMINATED;
        result->error_start = start;
        result->error_width = !multiline && cs_fact_is_new_line(ch) ? 1 : 0;
    } else if (multiline && ch == u'"') {
        result->issue = CS_LEXER_CLOSE_OWN_LINE;
        result->error_start = start;
        result->error_width = cs_lexer_scan_run(cursor, u'"');
    } else {
        if (multiline) {
            cs_lexer_advance(cursor, cs_lexer_newline_width(ch, cs_lexer_peek(cursor, 1)));
            cs_lexer_consume_whitespace(cursor);
        }
        const int count = cs_lexer_scan_run(cursor, u'"');
        if (count > quotes) {
            result->issue = CS_LEXER_CLOSE_EXCESS_QUOTES;
            result->error_width = count - quotes;
            result->error_start = cursor->position - result->error_width;
        }
    }

    if (!interpolated) cs_lexer_scan_utf8_suffix(cursor);
}

void cs_lexer_scan_interpolated_content(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, int quotes,
                                        bool interpolated, const CsLexerInterpolatedContentOps* ops, void* context) {
    const bool multiline_raw = kind == CS_LEXER_INTERPOLATED_MULTI_RAW;
    const bool raw = multiline_raw || kind == CS_LEXER_INTERPOLATED_SINGLE_RAW;
    const bool allow_newline = multiline_raw || kind == CS_LEXER_INTERPOLATED_VERBATIM;

    if (multiline_raw) {
        cs_lexer_consume_whitespace(cursor);
        const int start = cursor->position;
        const int count = cs_lexer_scan_run(cursor, u'"');
        if (count >= quotes) {
            ops->diagnose(context, start, count, 0);
            cursor->position = start;
            return;
        }
    }

    while (!cs_lexer_at_end(cursor)) {
        const int start = cursor->position;
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_new_line(ch)) {
            if (!allow_newline) return;
            if (multiline_raw) {
                cs_lexer_scan_newline(cursor);
                cs_lexer_consume_whitespace(cursor);
                const int count = cs_lexer_scan_run(cursor, u'"');
                cursor->position = start;
                if (count >= quotes) return;
            }
        }
        if (ch == u'"') {
            if (!raw) {
                if (kind == CS_LEXER_INTERPOLATED_NORMAL || ops->recovering(context) ||
                    cs_lexer_peek(cursor, 1) != u'"') return;
                cs_lexer_advance(cursor, 2);
            } else if (cs_lexer_scan_run(cursor, u'"') >= quotes) {
                cursor->position = start;
                return;
            }
        } else if (interpolated && (ch == u'{' || ch == u'}')) {
            ops->brace(context, ch == u'{');
        } else if (ch == u'\\' && kind == CS_LEXER_INTERPOLATED_NORMAL) {
            const char16_t decoded = ops->escape(context);
            if (decoded == u'{' || decoded == u'}') {
                ops->diagnose(context, start, cursor->position - start, decoded);
            }
        } else {
            cs_lexer_advance(cursor, 1);
        }
    }
}

void cs_lexer_scan_interpolated_brace(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, int dollars,
                                      bool opening, const CsLexerBraceOps* ops, void* context) {
    const bool raw = kind == CS_LEXER_INTERPOLATED_SINGLE_RAW || kind == CS_LEXER_INTERPOLATED_MULTI_RAW;
    const int start = cursor->position;
    const char16_t brace = opening ? u'{' : u'}';
    int open_start = start;

    if (!raw) {
        cs_lexer_advance(cursor, 1);
        if (cs_lexer_try_advance(cursor, brace)) return;
        if (!opening) {
            ops->diagnose(context, CS_LEXER_BRACE_UNESCAPED, start, 1);
            return;
        }
    } else {
        const int count = cs_lexer_scan_run(cursor, brace);
        if (count < dollars) return;
        if (!opening) {
            ops->diagnose(context, CS_LEXER_BRACE_RAW_CLOSE_EXCESS, start, count);
            return;
        }
        const int content = count - dollars;
        if (content >= dollars) ops->diagnose(context, CS_LEXER_BRACE_RAW_OPEN_EXCESS, start, content);
        open_start = cursor->position - dollars;
    }

    const int open_end = cursor->position;
    int colon_start;
    int colon_end;
    ops->hole(context, &colon_start, &colon_end);
    const int close_start = cursor->position;
    if (!raw) {
        if (!cs_lexer_try_advance(cursor, u'}')) {
            ops->diagnose(context, CS_LEXER_BRACE_UNCLOSED, open_start - 1, 2);
        }
    } else {
        const int count = cs_lexer_scan_run(cursor, u'}');
        if (!count) {
            ops->diagnose(context, CS_LEXER_BRACE_UNCLOSED, open_start, dollars);
        } else if (count < dollars) {
            ops->diagnose(context, CS_LEXER_BRACE_RAW_CLOSE_SHORT, start, open_start - start);
        } else {
            cursor->position = close_start + dollars;
        }
    }
    ops->record(context, open_start, open_end, colon_start, colon_end, close_start, cursor->position);
}

static void scan_interpolated_format(CsLexerCursor* cursor, CsLexerInterpolatedKind kind,
                                     const CsLexerHoleOps* ops, void* context) {
    cs_lexer_advance(cursor, 1);
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (ch == u'\\' && kind == CS_LEXER_INTERPOLATED_NORMAL) {
            const int start = cursor->position;
            const char16_t decoded = ops->escape(context);
            if (decoded == u'{' || decoded == u'}') ops->diagnose(context, CS_LEXER_HOLE_ESCAPED, start, decoded);
        } else if (ch == u'"') {
            if (kind != CS_LEXER_INTERPOLATED_VERBATIM || cs_lexer_peek(cursor, 1) != u'"') return;
            cs_lexer_advance(cursor, 2);
        } else if (ch == u'}') {
            return;
        } else {
            if (ch == u'{') ops->diagnose(context, CS_LEXER_HOLE_UNEXPECTED, cursor->position, ch);
            cs_lexer_advance(cursor, 1);
        }
    }
}

void cs_lexer_scan_interpolated_hole(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, char16_t ending,
                                     bool format_allowed, const CsLexerHoleOps* ops, void* context,
                                     int* colon_start, int* colon_end) {
    *colon_start = *colon_end = 0;
    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        char16_t nested_end = 0;
        switch (ch) {
            case u'#':
                ops->diagnose(context, CS_LEXER_HOLE_EXPECTED, cursor->position, ending);
                break;
            case u'}':
            case u')':
            case u']':
                if (ch == ending) return;
                ops->diagnose(context, CS_LEXER_HOLE_EXPECTED, cursor->position, ending);
                break;
            case u':':
                if (format_allowed) {
                    *colon_start = cursor->position;
                    *colon_end = cursor->position + 1;
                    scan_interpolated_format(cursor, kind, ops, context);
                    return;
                }
                break;
            case u'"':
                if (ops->recovering(context)) return;
                ops->nested_string(context, false);
                continue;
            case u'\'':
                ops->nested_string(context, false);
                continue;
            case u'$':
            case u'@':
                if (cs_lexer_string_prefix(cursor) != CS_LEXER_STRING_NONE) {
                    ops->nested_string(context, true);
                    continue;
                }
                if (ch == u'@' && cs_lexer_peek(cursor, 1) == u'*') {
                    cs_lexer_scan_block_comment(cursor, u'@');
                    continue;
                }
                break;
            case u'/':
                if (cs_lexer_peek(cursor, 1) == u'/') {
                    cs_lexer_scan_line(cursor, false);
                    continue;
                }
                if (cs_lexer_peek(cursor, 1) == u'*') {
                    cs_lexer_scan_block_comment(cursor, u'/');
                    continue;
                }
                break;
            case u'{': nested_end = u'}'; break;
            case u'(': nested_end = u')'; break;
            case u'[': nested_end = u']'; break;
            default: break;
        }

        cs_lexer_advance(cursor, 1);
        if (nested_end) {
            int ignored_start;
            int ignored_end;
            cs_lexer_scan_interpolated_hole(cursor, kind, nested_end, false, ops, context, &ignored_start, &ignored_end);
            cs_lexer_try_advance(cursor, nested_end);
        }
    }
}

void cs_lexer_scan_interpolated(CsLexerCursor* cursor, bool interpolated, const CsLexerInterpolatedOps* ops,
                                void* context, CsLexerInterpolatedRanges* result) {
    result->open_start = cursor->position;
    CsLexerInterpolatedOpen opener;
    const bool success = scan_interpolated_open(cursor, &opener);
    result->kind = opener.kind;
    result->open_end = cursor->position;
    if (opener.issue != CS_LEXER_OPEN_OK) ops->open_issue(context, &opener);
    result->close_start = result->close_end = cursor->position;
    if (!success) return;

    ops->content(context, opener.kind, opener.dollars, opener.quotes);
    result->close_start = cursor->position;
    CsLexerInterpolatedClose closer;
    scan_interpolated_close(cursor, opener.kind, opener.quotes, interpolated, &closer);
    result->close_end = cursor->position;
    if (closer.issue != CS_LEXER_CLOSE_OK) ops->close_issue(context, &closer);
}

char16_t cs_lexer_utf32_to_chars(uint32_t point, char16_t* surrogate) {
    if (point < 0x10000u) {
        *surrogate = CS_LEXER_INVALID_CHARACTER;
        return (char16_t)point;
    }
    // The fast XML entity scanner preserves truncation for out-of-range code points.
    point -= 0x10000u;
    *surrogate = (char16_t)(point % 0x400u + 0xdc00u);
    return (char16_t)(point / 0x400u + 0xd800u);
}

bool cs_lexer_is_unicode_escape(const CsLexerCursor* cursor) {
    if (cs_lexer_peek(cursor, 0) != u'\\') return false;
    const char16_t kind = cs_lexer_peek(cursor, 1);
    return kind == u'u' || kind == u'U';
}

char16_t cs_lexer_scan_unicode_escape(CsLexerCursor* cursor, bool peek, char16_t* surrogate, bool* invalid) {
    const int start = cursor->position;
    *surrogate = CS_LEXER_INVALID_CHARACTER;
    *invalid = false;

    cs_lexer_advance(cursor, 1);
    const char16_t kind = cs_lexer_next(cursor);
    char16_t decoded = kind;
    if (!cs_fact_is_hex_digit(cs_lexer_peek(cursor, 0))) {
        *invalid = true;
    } else {
        uint32_t point = 0;
        const int limit = kind == u'U' ? 8 : 4;
        for (int i = 0; i < limit; ++i) {
            const char16_t digit = cs_lexer_peek(cursor, 0);
            if (kind == u'U') decoded = digit;
            if (!cs_fact_is_hex_digit(digit)) {
                *invalid = kind != u'x';
                break;
            }
            point = (point << 4) + (uint32_t)cs_fact_hex_value(digit);
            cs_lexer_advance(cursor, 1);
        }
        if (kind == u'U' && point > 0x10ffffu) *invalid = true;
        else decoded = cs_lexer_utf32_to_chars(point, surrogate);
    }
    if (peek) {
        cursor->position = start;
        *invalid = false;
    }
    return decoded;
}

bool cs_lexer_try_xml_entity(CsLexerCursor* cursor, char16_t* decoded, char16_t* surrogate) {
    *decoded = u'&';
    *surrogate = CS_LEXER_INVALID_CHARACTER;
    cs_lexer_advance(cursor, 1);

    if (cs_lexer_try_advance(cursor, u'#')) {
        const bool hex = cs_lexer_try_advance(cursor, u'x');
        uint32_t point = 0;
        for (;;) {
            const char16_t digit = cs_lexer_peek(cursor, 0);
            if (!(hex ? cs_fact_is_hex_digit(digit) : cs_fact_is_dec_digit(digit))) break;
            cs_lexer_advance(cursor, 1);
            if (point > 0x7ffffffu) return false;
            point = hex ? (point << 4) + (uint32_t)cs_fact_hex_value(digit)
                        : point * 10 + (uint32_t)cs_fact_dec_value(digit);
        }
        if (!cs_lexer_try_advance(cursor, u';')) return false;
        *decoded = cs_lexer_utf32_to_chars(point, surrogate);
        return true;
    }

    static const struct { const char16_t* text; int length; char16_t value; } named[] = {
        {u"lt;", 3, u'<'}, {u"gt;", 3, u'>'}, {u"amp;", 4, u'&'},
        {u"apos;", 5, u'\''}, {u"quot;", 5, u'"'},
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); ++i) {
        if (cs_lexer_advance_if_matches(cursor, named[i].text, named[i].length)) {
            *decoded = named[i].value;
            return true;
        }
    }
    return false;
}

void* cs_lexer_lex_token(const CsLexerTokenOps* ops, void* context, bool directive, bool following_token) {
    if (!directive) ops->leading(context, following_token);
    const CsSyntaxKind kind = ops->scan(context, directive);
    ops->trailing(context, directive, kind == CS_SYNTAX_KIND_EndOfDirectiveToken);
    return ops->finish(context);
}

CsLexerTokenForm cs_lexer_token_form(CsSyntaxKind kind, bool encoded_text) {
    if (encoded_text) return CS_LEXER_FORM_ENCODED;
    switch (kind) {
        case CS_SYNTAX_KIND_IdentifierToken:
            return CS_LEXER_FORM_IDENTIFIER;
        case CS_SYNTAX_KIND_NumericLiteralToken:
            return CS_LEXER_FORM_NUMERIC;
        case CS_SYNTAX_KIND_InterpolatedStringToken:
            return CS_LEXER_FORM_INTERPOLATED;
        case CS_SYNTAX_KIND_StringLiteralToken:
        case CS_SYNTAX_KIND_Utf8StringLiteralToken:
        case CS_SYNTAX_KIND_SingleLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_Utf8SingleLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_MultiLineRawStringLiteralToken:
        case CS_SYNTAX_KIND_Utf8MultiLineRawStringLiteralToken:
            return CS_LEXER_FORM_STRING;
        case CS_SYNTAX_KIND_CharacterLiteralToken:
            return CS_LEXER_FORM_CHARACTER;
        case CS_SYNTAX_KIND_XmlTextLiteralNewLineToken:
            return CS_LEXER_FORM_XML_NEWLINE;
        case CS_SYNTAX_KIND_XmlTextLiteralToken:
            return CS_LEXER_FORM_XML_TEXT;
        case CS_SYNTAX_KIND_XmlEntityLiteralToken:
            return CS_LEXER_FORM_XML_ENTITY;
        case CS_SYNTAX_KIND_RazorContentToken:
            return CS_LEXER_FORM_SOURCE;
        case CS_SYNTAX_KIND_None:
            return CS_LEXER_FORM_BAD;
        default:
            return CS_LEXER_FORM_FIXED;
    }
}
