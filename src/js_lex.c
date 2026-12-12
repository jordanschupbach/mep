// The embedded JS engine's tokenizer (see js_engine_internal.h).

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "js_engine_internal.h"

void js_token_free(JsToken *t) {
    str_free(&t->text);
    str_free(&t->flags);
    t->type = TOK_END;
    t->num = 0;
    t->pos = 0;
}

void js_token_copy(JsToken *dst, const JsToken *src) {
    if (dst == src) return;
    dst->type = src->type;
    str_set(&dst->text, str_view(&src->text));
    dst->num = src->num;
    dst->pos = src->pos;
    str_set(&dst->flags, str_view(&src->flags));
}

void js_lex_init(JsLexer *lex, StrView src) {
    memset(lex, 0, sizeof *lex);
    lex->src = str_from(src);
    lex->regex_allowed = true;
}

void js_lex_free(JsLexer *lex) { str_free(&lex->src); }

#define SRC (lex->src.ptr)
#define SIZE (lex->src.len)

/**
 * @brief Advances past whitespace, line comments, and block comments at the current position.
 */
static void skip_trivia(JsLexer *lex) {
    size_t i = lex->i;
    for (;;) {
        while (i < SIZE && (SRC[i] == ' ' || SRC[i] == '\t' || SRC[i] == '\n' || SRC[i] == '\r' || SRC[i] == '\f' || SRC[i] == '\v')) {
            if (SRC[i] == '\n') lex->newline_before = true;
            i++;
        }
        // U+00A0 (C2 A0), U+FEFF (EF BB BF) and U+2028/2029 (E2 80 A8/A9) are whitespace too.
        if (i + 1 < SIZE && (unsigned char)SRC[i] == 0xC2 && (unsigned char)SRC[i + 1] == 0xA0) {
            i += 2;
            continue;
        }
        if (i + 2 < SIZE && (unsigned char)SRC[i] == 0xEF && (unsigned char)SRC[i + 1] == 0xBB && (unsigned char)SRC[i + 2] == 0xBF) {
            i += 3;
            continue;
        }
        if (i + 2 < SIZE && (unsigned char)SRC[i] == 0xE2 && (unsigned char)SRC[i + 1] == 0x80 &&
            ((unsigned char)SRC[i + 2] == 0xA8 || (unsigned char)SRC[i + 2] == 0xA9)) {
            lex->newline_before = true;
            i += 3;
            continue;
        }
        if (i + 1 < SIZE && SRC[i] == '/' && SRC[i + 1] == '/') {
            while (i < SIZE && SRC[i] != '\n') i++;
            continue;
        }
        if (i + 1 < SIZE && SRC[i] == '/' && SRC[i + 1] == '*') {
            i += 2;
            while (i + 1 < SIZE && !(SRC[i] == '*' && SRC[i + 1] == '/')) {
                if (SRC[i] == '\n') lex->newline_before = true;
                i++;
            }
            i = SIZE < i + 2 ? SIZE : i + 2;
            continue;
        }
        break;
    }
    lex->i = i;
}

static unsigned hex_digit(char c) {
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    return (unsigned)(tolower((unsigned char)c) - 'a' + 10);
}

static bool read_hex(JsLexer *lex, size_t *at, size_t count, unsigned *value) {
    *value = 0;
    for (size_t k = 0; k < count; k++) {
        if (*at >= SIZE || !isxdigit((unsigned char)SRC[*at])) return false;
        *value = *value * 16 + hex_digit(SRC[*at]);
        (*at)++;
    }
    return true;
}

/**
 * @brief Reads and decodes a single-quoted or double-quoted string literal body starting at the current position, consuming both delimiters.
 * @param quote The quote character that opens (and must close) the literal.
 * @param out Receives the decoded contents, with \n \t \r \\ \' \" \` escapes resolved (any other escaped character is kept literally).
 */
static void read_quoted(JsLexer *lex, char quote, Str *out) {
    str_clear(out);
    lex->i++;  // opening quote
    while (lex->i < SIZE && SRC[lex->i] != quote) {
        size_t i = lex->i;
        if (SRC[i] == '\\' && i + 1 < SIZE) {
            char c = SRC[i + 1];
            switch (c) {
                case 'n':
                    str_push(out, '\n');
                    break;
                case 't':
                    str_push(out, '\t');
                    break;
                case 'r':
                    str_push(out, '\r');
                    break;
                case '\\':
                    str_push(out, '\\');
                    break;
                case '\'':
                    str_push(out, '\'');
                    break;
                case '"':
                    str_push(out, '"');
                    break;
                case '`':
                    str_push(out, '`');
                    break;
                case 'b':
                    str_push(out, '\b');
                    break;
                case 'f':
                    str_push(out, '\f');
                    break;
                case 'v':
                    str_push(out, '\v');
                    break;
                case '0':
                    str_push(out, '\0');
                    break;
                case '\n':
                    break;  // line continuation
                case '\r':
                    if (i + 2 < SIZE && SRC[i + 2] == '\n') lex->i++;
                    break;
                case 'x':
                case 'u': {
                    // \xHH, \uHHHH, \u{H...}; a surrogate pair 😀 combines into one code point.
                    size_t at = i + 2;
                    unsigned cp = 0;
                    bool good = false;
                    if (c == 'x') good = read_hex(lex, &at, 2, &cp);
                    else if (at < SIZE && SRC[at] == '{') {
                        at++;
                        good = true;
                        while (at < SIZE && SRC[at] != '}') {
                            if (!isxdigit((unsigned char)SRC[at])) {
                                good = false;
                                break;
                            }
                            cp = cp * 16 + hex_digit(SRC[at]);
                            at++;
                        }
                        if (good && at < SIZE) at++;
                    } else {
                        good = read_hex(lex, &at, 4, &cp);
                        if (good && cp >= 0xD800 && cp <= 0xDBFF && at + 1 < SIZE && SRC[at] == '\\' && SRC[at + 1] == 'u') {
                            const size_t save = at;
                            unsigned low = 0;
                            at += 2;
                            if (read_hex(lex, &at, 4, &low) && low >= 0xDC00 && low <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            else at = save;
                        }
                    }
                    if (!good) {
                        str_push(out, c);
                        break;
                    }
                    if (cp < 0x80) str_push(out, (char)cp);
                    else if (cp < 0x800) {
                        str_push(out, (char)(0xC0 | (cp >> 6)));
                        str_push(out, (char)(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        str_push(out, (char)(0xE0 | (cp >> 12)));
                        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                        str_push(out, (char)(0x80 | (cp & 0x3F)));
                    } else {
                        str_push(out, (char)(0xF0 | (cp >> 18)));
                        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
                        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                        str_push(out, (char)(0x80 | (cp & 0x3F)));
                    }
                    lex->i = at - 2;  // the shared `i += 2` below lands just past the escape
                    break;
                }
                default:
                    str_push(out, c);
            }
            lex->i += 2;
        } else {
            str_push(out, SRC[lex->i++]);
        }
    }
    if (lex->i < SIZE) lex->i++;  // closing quote
}

/**
 * @brief Sets regex_allowed as it stands right after token `t` -- also what the parser calls after rewinding `i` to just past an earlier token.
 */
void js_lex_sync_after(JsLexer *lex, const JsToken *t) {
    switch (t->type) {
        case TOK_NUM:
        case TOK_STR:
        case TOK_TEMPLATE_STR:
        case TOK_IDENT:
        case TOK_PRIVATE_IDENT:
        case TOK_REGEX:
        case TOK_KW_TRUE:
        case TOK_KW_FALSE:
        case TOK_KW_NULL:
        case TOK_KW_UNDEFINED:
        case TOK_KW_SUPER:
        case TOK_RPAREN:
        case TOK_RBRACKET:
        case TOK_PLUS_PLUS:
        case TOK_MINUS_MINUS:
            lex->regex_allowed = false;
            break;
        default:
            lex->regex_allowed = true;
    }
}

typedef struct Keyword {
    const char *word;
    JsTok tok;
} Keyword;

static const Keyword kKeywords[] = {
    {"var", TOK_KW_VAR},
    {"let", TOK_KW_LET},
    {"const", TOK_KW_CONST},
    {"function", TOK_KW_FUNCTION},
    {"return", TOK_KW_RETURN},
    {"if", TOK_KW_IF},
    {"class", TOK_KW_CLASS},
    {"extends", TOK_KW_EXTENDS},
    {"new", TOK_KW_NEW},
    {"super", TOK_KW_SUPER},
    {"yield", TOK_KW_YIELD},
    {"else", TOK_KW_ELSE},
    {"while", TOK_KW_WHILE},
    {"for", TOK_KW_FOR},
    {"in", TOK_KW_IN},
    {"switch", TOK_KW_SWITCH},
    {"case", TOK_KW_CASE},
    {"default", TOK_KW_DEFAULT},
    {"true", TOK_KW_TRUE},
    {"false", TOK_KW_FALSE},
    {"null", TOK_KW_NULL},
    {"undefined", TOK_KW_UNDEFINED},
    {"break", TOK_KW_BREAK},
    {"continue", TOK_KW_CONTINUE},
    {"try", TOK_KW_TRY},
    {"catch", TOK_KW_CATCH},
    {"finally", TOK_KW_FINALLY},
    {"throw", TOK_KW_THROW},
    {"async", TOK_KW_ASYNC},
    {"await", TOK_KW_AWAIT},
    {"typeof", TOK_KW_TYPEOF},
    {"instanceof", TOK_KW_INSTANCEOF},
    {"delete", TOK_KW_DELETE},
    {"void", TOK_KW_VOID},
    {"do", TOK_KW_DO},
    {"debugger", TOK_KW_DEBUGGER},
};

static JsTok keyword_of(StrView word) {
    for (size_t k = 0; k < sizeof kKeywords / sizeof kKeywords[0]; k++)
        if (sv_eq_cstr(word, kKeywords[k].word)) return kKeywords[k].tok;
    return TOK_IDENT;
}

// A one- or two-character operator: two_tok if the next char is c2, otherwise just one_tok.
static void two(JsLexer *lex, JsToken *t, char c2, JsTok two_tok, JsTok one_tok) {
    if (lex->i + 1 < SIZE && SRC[lex->i + 1] == c2) {
        lex->i += 2;
        t->type = two_tok;
    } else {
        lex->i += 1;
        t->type = one_tok;
    }
}

/**
 * @brief Scans one token; js_lex_next() wraps this to keep regex_allowed/newline_before current.
 */
static void next_raw(JsLexer *lex, JsToken *t) {
    skip_trivia(lex);
    t->pos = (int)lex->i;
    if (lex->i >= SIZE) {
        t->type = TOK_END;
        return;
    }
    char c = SRC[lex->i];
    if (c == '/' && lex->regex_allowed) {
        // A regex literal: body up to the unescaped, un-bracketed '/', then flags.
        size_t at = lex->i + 1;
        bool in_class = false;
        while (at < SIZE && SRC[at] != '\n') {
            if (SRC[at] == '\\' && at + 1 < SIZE) {
                at += 2;
                continue;
            }
            if (SRC[at] == '[') in_class = true;
            else if (SRC[at] == ']') in_class = false;
            else if (SRC[at] == '/' && !in_class) break;
            at++;
        }
        if (at < SIZE && SRC[at] == '/') {
            t->type = TOK_REGEX;
            str_set(&t->text, sv_make(SRC + lex->i + 1, at - lex->i - 1));
            at++;
            const size_t flags_start = at;
            while (at < SIZE && isalpha((unsigned char)SRC[at])) at++;
            str_set(&t->flags, sv_make(SRC + flags_start, at - flags_start));
            lex->i = at;
            return;
        }
    }
    size_t i = lex->i;
    if (c == '0' && i + 1 < SIZE && (SRC[i + 1] == 'x' || SRC[i + 1] == 'X' || SRC[i + 1] == 'o' || SRC[i + 1] == 'O' || SRC[i + 1] == 'b' || SRC[i + 1] == 'B')) {
        const int base = (SRC[i + 1] == 'x' || SRC[i + 1] == 'X') ? 16 : ((SRC[i + 1] == 'o' || SRC[i + 1] == 'O') ? 8 : 2);
        i += 2;
        double value = 0;
        while (i < SIZE && (isalnum((unsigned char)SRC[i]) || SRC[i] == '_')) {
            if (SRC[i] != '_') {
                const int digit = isdigit((unsigned char)SRC[i]) ? SRC[i] - '0' : (tolower((unsigned char)SRC[i]) - 'a' + 10);
                if (digit >= base) break;
                value = value * base + digit;
            }
            i++;
        }
        lex->i = i;
        t->type = TOK_NUM;
        t->num = value;
        return;
    }
    if (isdigit((unsigned char)c) || (c == '.' && i + 1 < SIZE && isdigit((unsigned char)SRC[i + 1]))) {
        size_t start = i;
        bool seen_dot = false;
        while (i < SIZE && (isdigit((unsigned char)SRC[i]) || SRC[i] == '_' || (SRC[i] == '.' && !seen_dot))) {
            if (SRC[i] == '.') seen_dot = true;
            i++;
        }
        if (i + 1 < SIZE && (SRC[i] == 'e' || SRC[i] == 'E') &&
            (isdigit((unsigned char)SRC[i + 1]) || ((SRC[i + 1] == '+' || SRC[i + 1] == '-') && i + 2 < SIZE && isdigit((unsigned char)SRC[i + 2])))) {
            i++;
            if (i < SIZE && (SRC[i] == '+' || SRC[i] == '-')) i++;
            while (i < SIZE && isdigit((unsigned char)SRC[i])) i++;
        }
        char *digits = (char *)xmalloc(i - start + 1);
        size_t n = 0;
        for (size_t k = start; k < i; k++)
            if (SRC[k] != '_') digits[n++] = SRC[k];
        digits[n] = '\0';
        if (i < SIZE && SRC[i] == 'n') i++;  // BigInt suffix: carried as a Number
        lex->i = i;
        t->type = TOK_NUM;
        t->num = strtod(digits, NULL);
        free(digits);
        return;
    }
    if (isalpha((unsigned char)c) || c == '_' || c == '$') {
        size_t start = i;
        while (i < SIZE && (isalnum((unsigned char)SRC[i]) || SRC[i] == '_' || SRC[i] == '$')) i++;
        StrView word = sv_make(SRC + start, i - start);
        lex->i = i;
        t->type = keyword_of(word);
        str_set(&t->text, word);
        return;
    }
    if (c == '#' && i + 1 < SIZE && (isalpha((unsigned char)SRC[i + 1]) || SRC[i + 1] == '_' || SRC[i + 1] == '$')) {
        const size_t start = i++;
        while (i < SIZE && (isalnum((unsigned char)SRC[i]) || SRC[i] == '_' || SRC[i] == '$')) ++i;
        lex->i = i;
        t->type = TOK_PRIVATE_IDENT;
        str_set(&t->text, sv_make(SRC + start, i - start));
        return;
    }
    if (c == '"' || c == '\'') {
        t->type = TOK_STR;
        read_quoted(lex, c, &t->text);
        return;
    }
    if (c == '`') {
        // Handed to the parser raw (with escapes still literal) -- it
        // re-scans this for ${...} interpolation boundaries itself
        // (parse_template_literal), since splitting that here would mean
        // the lexer producing a *sequence* of tokens for one backtick
        // literal, which doesn't fit this single-token-per-next shape.
        size_t start = i + 1;
        i++;
        int depth = 0;
        while (i < SIZE && !(SRC[i] == '`' && depth == 0)) {
            if (SRC[i] == '\\' && i + 1 < SIZE) {
                i += 2;
                continue;
            }
            if (SRC[i] == '$' && i + 1 < SIZE && SRC[i + 1] == '{') depth++;
            if (SRC[i] == '}' && depth > 0) depth--;
            i++;
        }
        t->type = TOK_TEMPLATE_STR;
        size_t end = i < SIZE ? i : SIZE;
        str_set(&t->text, sv_make(SRC + start, end > start ? end - start : 0));
        if (i < SIZE) i++;  // closing backtick
        lex->i = i;
        return;
    }
    switch (c) {
        case '(':
            lex->i++;
            t->type = TOK_LPAREN;
            return;
        case ')':
            lex->i++;
            t->type = TOK_RPAREN;
            return;
        case '{':
            lex->i++;
            t->type = TOK_LBRACE;
            return;
        case '}':
            lex->i++;
            t->type = TOK_RBRACE;
            return;
        case '[':
            lex->i++;
            t->type = TOK_LBRACKET;
            return;
        case ']':
            lex->i++;
            t->type = TOK_RBRACKET;
            return;
        case ';':
            lex->i++;
            t->type = TOK_SEMICOLON;
            return;
        case ',':
            lex->i++;
            t->type = TOK_COMMA;
            return;
        case '.':
            if (i + 2 < SIZE && SRC[i + 1] == '.' && SRC[i + 2] == '.') {
                lex->i += 3;
                t->type = TOK_ELLIPSIS;
            } else {
                lex->i++;
                t->type = TOK_DOT;
            }
            return;
        case ':':
            lex->i++;
            t->type = TOK_COLON;
            return;
        case '?':
            if (i + 1 < SIZE && SRC[i + 1] == '.' && !(i + 2 < SIZE && isdigit((unsigned char)SRC[i + 2]))) {
                lex->i += 2;
                t->type = TOK_QUESTION_DOT;
            } else if (i + 1 < SIZE && SRC[i + 1] == '?') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_NULLISH_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_NULLISH;
                }
            } else {
                lex->i++;
                t->type = TOK_QUESTION;
            }
            return;
        case '+':
            if (i + 1 < SIZE && SRC[i + 1] == '+') {
                lex->i += 2;
                t->type = TOK_PLUS_PLUS;
                return;
            }
            two(lex, t, '=', TOK_PLUS_EQ, TOK_PLUS);
            return;
        case '-':
            if (i + 1 < SIZE && SRC[i + 1] == '-') {
                lex->i += 2;
                t->type = TOK_MINUS_MINUS;
                return;
            }
            two(lex, t, '=', TOK_MINUS_EQ, TOK_MINUS);
            return;
        case '*':
            if (i + 1 < SIZE && SRC[i + 1] == '*') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_STAR_STAR_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_STAR_STAR;
                }
                return;
            }
            two(lex, t, '=', TOK_STAR_EQ, TOK_STAR);
            return;
        case '%':
            two(lex, t, '=', TOK_PERCENT_EQ, TOK_PERCENT);
            return;
        case '^':
            two(lex, t, '=', TOK_CARET_EQ, TOK_CARET);
            return;
        case '~':
            lex->i++;
            t->type = TOK_TILDE;
            return;
        case '/':
            two(lex, t, '=', TOK_SLASH_EQ, TOK_SLASH);
            return;
        case '<':
            if (i + 1 < SIZE && SRC[i + 1] == '<') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_SHL_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_SHL;
                }
                return;
            }
            two(lex, t, '=', TOK_LT_EQ, TOK_LT);
            return;
        case '>':
            if (i + 2 < SIZE && SRC[i + 1] == '>' && SRC[i + 2] == '>') {
                if (i + 3 < SIZE && SRC[i + 3] == '=') {
                    lex->i += 4;
                    t->type = TOK_USHR_EQ;
                } else {
                    lex->i += 3;
                    t->type = TOK_USHR;
                }
                return;
            }
            if (i + 1 < SIZE && SRC[i + 1] == '>') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_SHR_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_SHR;
                }
                return;
            }
            two(lex, t, '=', TOK_GT_EQ, TOK_GT);
            return;
        case '&':
            if (i + 1 < SIZE && SRC[i + 1] == '&') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_AND_AND_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_AND_AND;
                }
                return;
            }
            two(lex, t, '=', TOK_AMP_EQ, TOK_AMP);
            return;
        case '|':
            if (i + 1 < SIZE && SRC[i + 1] == '|') {
                if (i + 2 < SIZE && SRC[i + 2] == '=') {
                    lex->i += 3;
                    t->type = TOK_OR_OR_EQ;
                } else {
                    lex->i += 2;
                    t->type = TOK_OR_OR;
                }
                return;
            }
            two(lex, t, '=', TOK_PIPE_EQ, TOK_PIPE);
            return;
        case '=':
            if (i + 2 < SIZE && SRC[i + 1] == '=' && SRC[i + 2] == '=') {
                lex->i += 3;
                t->type = TOK_EQ_EQ_EQ;
                return;
            }
            if (i + 1 < SIZE && SRC[i + 1] == '=') {
                lex->i += 2;
                t->type = TOK_EQ_EQ;
                return;
            }
            if (i + 1 < SIZE && SRC[i + 1] == '>') {
                lex->i += 2;
                t->type = TOK_ARROW;
                return;
            }
            lex->i++;
            t->type = TOK_ASSIGN;
            return;
        case '!':
            if (i + 2 < SIZE && SRC[i + 1] == '=' && SRC[i + 2] == '=') {
                lex->i += 3;
                t->type = TOK_NOT_EQ_EQ;
                return;
            }
            if (i + 1 < SIZE && SRC[i + 1] == '=') {
                lex->i += 2;
                t->type = TOK_NOT_EQ;
                return;
            }
            lex->i++;
            t->type = TOK_BANG;
            return;
        default:
            lex->i++;
            t->type = TOK_END;  // unrecognized byte -- surfaces as an unexpected-end parse error rather than looping
            return;
    }
}

/**
 * @brief Scans the next token into `t` (its previous contents are discarded), first skipping any leading trivia.
 */
void js_lex_next(JsLexer *lex, JsToken *t) {
    lex->newline_before = false;
    js_token_free(t);
    next_raw(lex, t);
    js_lex_sync_after(lex, t);
}
