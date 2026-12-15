#include "c_format_raw_lexer.h"

#include <ctype.h>

static bool isIdentStart(unsigned char C) { return isalpha(C) || C == '_' || C == '$' || C >= 0x80; }
static bool isIdentBody(unsigned char C) { return isalnum(C) || C == '_' || C == '$' || C >= 0x80; }
static bool isHorizontalWhitespace(char C) { return C == ' ' || C == '\t' || C == '\f' || C == '\v'; }
static bool isVerticalWhitespace(char C) { return C == '\n' || C == '\r'; }
static bool isWhitespaceChar(char C) { return isHorizontalWhitespace(C) || isVerticalWhitespace(C); }

static char at(const CFmtRawLexer *lexer, size_t I) { return I < lexer->text.len ? lexer->text.ptr[I] : '\0'; }

// A backslash, optional horizontal whitespace and a newline: the length of
// that line splice at I, or 0.
static size_t spliceAt(const CFmtRawLexer *lexer, size_t I) {
    if (at(lexer, I) != '\\') return 0;
    size_t J = I + 1;
    while (isHorizontalWhitespace(at(lexer, J))) ++J;
    if (at(lexer, J) == '\r') return at(lexer, J + 1) == '\n' ? J + 2 - I : J + 1 - I;
    if (at(lexer, J) == '\n') return J + 1 - I;
    return 0;
}

// Character at I with line splices skipped: returns the char and sets Next.
static char peek(const CFmtRawLexer *lexer, size_t I, size_t *Next) {
    for (;;) {
        size_t S = spliceAt(lexer, I);
        if (!S) break;
        I += S;
    }
    *Next = I + 1;
    return at(lexer, I);
}


static CFmtRawToken finish(CFmtRawLexer *lexer, size_t Start, uint16_t Kind, size_t End) {
    lexer->position = End;
    return (CFmtRawToken){Kind, Start, End - Start, false};
}

static CFmtRawToken punct(CFmtRawLexer *lexer, size_t Start, char C, size_t AfterFirst) {
    // Longest-match punctuator starting with C; AfterFirst is the
    // position after C.
    size_t N2, N3;
    char C2 = peek(lexer, AfterFirst, &N2);
    char C3 = peek(lexer, N2, &N3);
    switch (C) {
    case '[': return finish(lexer, Start, CFMT_TOK_l_square, AfterFirst);
    case ']': return finish(lexer, Start, CFMT_TOK_r_square, AfterFirst);
    case '(': return finish(lexer, Start, CFMT_TOK_l_paren, AfterFirst);
    case ')': return finish(lexer, Start, CFMT_TOK_r_paren, AfterFirst);
    case '{': return finish(lexer, Start, CFMT_TOK_l_brace, AfterFirst);
    case '}': return finish(lexer, Start, CFMT_TOK_r_brace, AfterFirst);
    case ';': return finish(lexer, Start, CFMT_TOK_semi, AfterFirst);
    case ',': return finish(lexer, Start, CFMT_TOK_comma, AfterFirst);
    case '?': return finish(lexer, Start, CFMT_TOK_question, AfterFirst);
    case '~': return finish(lexer, Start, CFMT_TOK_tilde, AfterFirst);
    case '@': return finish(lexer, Start, CFMT_TOK_at, AfterFirst);
    case '.':
        if (C2 == '.' && C3 == '.') return finish(lexer, Start, CFMT_TOK_ellipsis, N3);
        return finish(lexer, Start, CFMT_TOK_period, AfterFirst);
    case '&':
        if (C2 == '&') return finish(lexer, Start, CFMT_TOK_ampamp, N2);
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_ampequal, N2);
        return finish(lexer, Start, CFMT_TOK_amp, AfterFirst);
    case '*':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_starequal, N2);
        return finish(lexer, Start, CFMT_TOK_star, AfterFirst);
    case '+':
        if (C2 == '+') return finish(lexer, Start, CFMT_TOK_plusplus, N2);
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_plusequal, N2);
        return finish(lexer, Start, CFMT_TOK_plus, AfterFirst);
    case '-':
        if (C2 == '-') return finish(lexer, Start, CFMT_TOK_minusminus, N2);
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_minusequal, N2);
        if (C2 == '>') return finish(lexer, Start, CFMT_TOK_arrow, N2);
        return finish(lexer, Start, CFMT_TOK_minus, AfterFirst);
    case '!':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_exclaimequal, N2);
        return finish(lexer, Start, CFMT_TOK_exclaim, AfterFirst);
    case '/':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_slashequal, N2);
        return finish(lexer, Start, CFMT_TOK_slash, AfterFirst);
    case '%':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_percentequal, N2);
        if (C2 == '>') return finish(lexer, Start, CFMT_TOK_r_brace, N2);  // digraph
        if (C2 == ':') {
            size_t N4;
            if (C3 == '%' && peek(lexer, N3, &N4) == ':') return finish(lexer, Start, CFMT_TOK_hashhash, N4);
            return finish(lexer, Start, CFMT_TOK_hash, N2);
        }
        return finish(lexer, Start, CFMT_TOK_percent, AfterFirst);
    case '<':
        if (C2 == '<') {
            if (C3 == '=') return finish(lexer, Start, CFMT_TOK_lesslessequal, N3);
            return finish(lexer, Start, CFMT_TOK_lessless, N2);
        }
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_lessequal, N2);
        if (C2 == ':') return finish(lexer, Start, CFMT_TOK_l_square, N2);  // digraph
        if (C2 == '%') return finish(lexer, Start, CFMT_TOK_l_brace, N2);   // digraph
        return finish(lexer, Start, CFMT_TOK_less, AfterFirst);
    case '>':
        if (C2 == '>') {
            if (C3 == '=') return finish(lexer, Start, CFMT_TOK_greatergreaterequal, N3);
            return finish(lexer, Start, CFMT_TOK_greatergreater, N2);
        }
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_greaterequal, N2);
        return finish(lexer, Start, CFMT_TOK_greater, AfterFirst);
    case '^':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_caretequal, N2);
        return finish(lexer, Start, CFMT_TOK_caret, AfterFirst);
    case '|':
        if (C2 == '|') return finish(lexer, Start, CFMT_TOK_pipepipe, N2);
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_pipeequal, N2);
        return finish(lexer, Start, CFMT_TOK_pipe, AfterFirst);
    case ':':
        if (C2 == ':') return finish(lexer, Start, CFMT_TOK_coloncolon, N2);
        if (C2 == '>') return finish(lexer, Start, CFMT_TOK_r_square, N2);  // digraph
        return finish(lexer, Start, CFMT_TOK_colon, AfterFirst);
    case '=':
        if (C2 == '=') return finish(lexer, Start, CFMT_TOK_equalequal, N2);
        return finish(lexer, Start, CFMT_TOK_equal, AfterFirst);
    case '#':
        if (C2 == '#') return finish(lexer, Start, CFMT_TOK_hashhash, N2);
        if (C2 == '@') return finish(lexer, Start, CFMT_TOK_hashat, N2);
        return finish(lexer, Start, CFMT_TOK_hash, AfterFirst);
    default:
        return finish(lexer, Start, CFMT_TOK_unknown, AfterFirst);
    }
}

static CFmtRawToken lexQuoted(CFmtRawLexer *lexer, size_t Start, size_t QuotePos, char Quote, uint16_t Kind) {
    size_t I = QuotePos + 1;
    for (;;) {
        if (I >= lexer->text.len) return finish(lexer, Start, CFMT_TOK_unknown, I);
        const size_t S = spliceAt(lexer, I);
        if (S) {
            I += S;
            continue;
        }
        char D = lexer->text.ptr[I];
        if (D == '\\') {
            I += 2;
            continue;
        }
        if (D == '\n' || D == '\r') return finish(lexer, Start, CFMT_TOK_unknown, I);
        ++I;
        if (D == Quote) break;
    }
    if (Quote == '\'' && I == QuotePos + 2) return finish(lexer, Start, CFMT_TOK_unknown, I);  // ''
    return finish(lexer, Start, Kind, I);
}

CFmtRawToken cfmt_raw_next(CFmtRawLexer *lexer) {
    size_t Start = lexer->position;
    if (lexer->position >= lexer->text.len) return (CFmtRawToken){CFMT_TOK_eof, lexer->position, 0, false};
    // Whitespace run (including line splices and ??/ trigraph splices).
    {
        size_t I = lexer->position;
        for (;;) {
            const size_t S = spliceAt(lexer, I);
            if (I < lexer->text.len && isWhitespaceChar(lexer->text.ptr[I])) {
                ++I;
            } else if (S) {
                I += S;
            } else if (at(lexer, I) == '?' && at(lexer, I + 1) == '?' && at(lexer, I + 2) == '/' &&
                       (at(lexer, I + 3) == '\n' || at(lexer, I + 3) == '\r')) {
                I += 4;
            } else {
                break;
            }
        }
        if (I > lexer->position) {
            lexer->position = I;
            return (CFmtRawToken){CFMT_TOK_unknown, Start, I - Start, true};
        }
    }
    size_t N;
    char C = peek(lexer, lexer->position, &N);
    // Comments.
    if (C == '/') {
        size_t N2;
        char C2 = peek(lexer, N, &N2);
        if (C2 == '/') {
            // To the end of the line; a line splice continues the comment.
            size_t I = N2;
            for (;;) {
                if (I >= lexer->text.len) break;
                const size_t S = spliceAt(lexer, I);
                if (S) {
                    I += S;
                    continue;
                }
                if (lexer->text.ptr[I] == '\n' || lexer->text.ptr[I] == '\r') break;
                ++I;
            }
            return finish(lexer, Start, CFMT_TOK_comment, I);
        }
        if (C2 == '*') {
            size_t I = N2;
            while (I < lexer->text.len) {
                size_t J;
                char D = peek(lexer, I, &J);
                if (D == '*') {
                    size_t K;
                    if (peek(lexer, J, &K) == '/') {
                        I = K;
                        break;
                    }
                }
                if (J > lexer->text.len) {
                    I = lexer->text.len;
                    break;
                }
                I = J;
            }
            return finish(lexer, Start, CFMT_TOK_comment, I < lexer->text.len ? I : lexer->text.len);
        }
    }

    // Character and string literals, with prefixes.
    if (C == '"') return lexQuoted(lexer, Start, lexer->position, '"', CFMT_TOK_string_literal);
    if (C == '\'') return lexQuoted(lexer, Start, lexer->position, '\'', CFMT_TOK_char_constant);
    if (C == 'L' || C == 'u' || C == 'U') {
        size_t P = N;
        bool U8 = false;
        if (C == 'u' && at(lexer, P) == '8') {
            U8 = true;
            ++P;
        }
        if (at(lexer, P) == '"') {
            uint16_t K = C == 'L'  ? CFMT_TOK_wide_string_literal
                    : U8      ? CFMT_TOK_utf8_string_literal
                    : C == 'u' ? CFMT_TOK_utf16_string_literal
                               : CFMT_TOK_utf32_string_literal;
            return lexQuoted(lexer, Start, P, '"', K);
        }
        if (at(lexer, P) == '\'') {
            uint16_t K = C == 'L'  ? CFMT_TOK_wide_char_constant
                    : U8      ? CFMT_TOK_utf8_char_constant
                    : C == 'u' ? CFMT_TOK_utf16_char_constant
                               : CFMT_TOK_utf32_char_constant;
            return lexQuoted(lexer, Start, P, '\'', K);
        }
    }

    // Numbers (pp-numbers).
    size_t N2;
    if (isdigit((unsigned char)(C)) ||
        (C == '.' && isdigit((unsigned char)peek(lexer, N, &N2)))) {
        size_t I = N;
        char Prev = C;
        for (;;) {
            size_t J;
            char D = peek(lexer, I, &J);
            if (isIdentBody((unsigned char)(D)) || D == '.') {
                Prev = D;
                I = J;
                continue;
            }
            if ((D == '+' || D == '-') && (Prev == 'e' || Prev == 'E' || Prev == 'p' || Prev == 'P')) {
                Prev = D;
                I = J;
                continue;
            }
            if (D == '\'') {
                size_t K;
                char E = peek(lexer, J, &K);
                if (isIdentBody((unsigned char)(E))) {
                    Prev = E;
                    I = K;
                    continue;
                }
            }
            break;
        }
        return finish(lexer, Start, CFMT_TOK_numeric_constant, I);
    }

    // Identifiers and keywords.
    if (isIdentStart((unsigned char)(C)) ||
        (C == '\\' && (at(lexer, N) == 'u' || at(lexer, N) == 'U'))) {
        size_t I = N;
        if (C == '\\') I = N + 1;
        for (;;) {
            size_t J;
            char D = peek(lexer, I, &J);
            if (isIdentBody((unsigned char)(D))) {
                I = J;
                continue;
            }
            if (D == '\\' && (at(lexer, J) == 'u' || at(lexer, J) == 'U')) {
                I = J + 1;
                continue;
            }
            break;
        }
        return finish(lexer, Start, CFMT_TOK_identifier, I);
    }

    return punct(lexer, Start, C, N);
}
