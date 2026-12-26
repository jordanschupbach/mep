// The D lexer behind mep's D formatter: see d_format_lex.h. A port of
// libdparse's dparse.lexer (Boost Software License 1.0, Copyright Brian
// Schott and the libdparse contributors) as dfmt configures it.
#include "d_format_lex.h"

#include <string.h>

static const char *const kTokStr[DT_COUNT] = {
    "",
#define D_TOK_TEXT(name, text) text,
    D_TOK_OPERATORS(D_TOK_TEXT) D_TOK_KEYWORDS(D_TOK_TEXT) D_TOK_DYNAMIC(D_TOK_TEXT)
#undef D_TOK_TEXT
};

const char *d_tok_str(DTok type) { return (unsigned)type < DT_COUNT ? kTokStr[type] : ""; }

bool d_tok_is_operator(DTok type) { return type >= DT_COMMA && type <= DT_TILDE_EQ; }

bool d_tok_is_basic_type(DTok type) {
    switch (type) {
    case DT_INT: case DT_BOOL: case DT_BYTE: case DT_CDOUBLE: case DT_CENT: case DT_CFLOAT: case DT_CHAR:
    case DT_CREAL: case DT_DCHAR: case DT_DOUBLE: case DT_FLOAT: case DT_IDOUBLE: case DT_IFLOAT: case DT_IREAL:
    case DT_LONG: case DT_REAL: case DT_SHORT: case DT_UBYTE: case DT_UCENT: case DT_UINT: case DT_ULONG:
    case DT_USHORT: case DT_VOID: case DT_WCHAR:
        return true;
    default:
        return false;
    }
}

bool d_tok_is_keyword(DTok type) {
    // libdparse's Keywords: every keyword token except the basic types.
    return type >= DT_ABSTRACT && type <= DT_U_VERSION && !d_tok_is_basic_type(type);
}

bool d_tok_is_string_literal(DTok type) {
    return type == DT_STRING_LITERAL || type == DT_WSTRING_LITERAL || type == DT_DSTRING_LITERAL;
}

bool d_tok_is_number_literal(DTok type) {
    switch (type) {
    case DT_DOUBLE_LITERAL: case DT_FLOAT_LITERAL: case DT_IDOUBLE_LITERAL: case DT_IFLOAT_LITERAL:
    case DT_INT_LITERAL: case DT_LONG_LITERAL: case DT_REAL_LITERAL: case DT_IREAL_LITERAL:
    case DT_UINT_LITERAL: case DT_ULONG_LITERAL:
        return true;
    default:
        return false;
    }
}

typedef struct Lexer {
    const unsigned char *b;
    size_t len, i, line;
    bool error;
    size_t error_line;
    const char *message;
} Lexer;

static void fail(Lexer *lx, const char *message) {
    if (!lx->error) {
        lx->error = true;
        lx->error_line = lx->line;
        lx->message = message;
    }
}

static bool at_end(const Lexer *lx) { return lx->i >= lx->len; }
static unsigned char cur(const Lexer *lx) { return lx->b[lx->i]; }
static bool peek_is(const Lexer *lx, size_t off, unsigned char c) {
    return lx->i + off < lx->len && lx->b[lx->i + off] == c;
}

static bool is_long_newline_at(const Lexer *lx, size_t at) {
    return at + 2 < lx->len && lx->b[at] == 0xe2 && lx->b[at + 1] == 0x80 &&
           (lx->b[at + 2] == 0xa8 || lx->b[at + 2] == 0xa9);
}

// libdparse's popFrontWhitespaceAware.
static void pop_ws_aware(Lexer *lx) {
    const unsigned char c = cur(lx);
    if (c == '\r') {
        lx->i++;
        if (!at_end(lx) && cur(lx) == '\n') lx->i++;
        lx->line++;
    } else if (c == '\n') {
        lx->i++;
        lx->line++;
    } else {
        // (libdparse's U+2028/U+2029 case here compares a 4-byte peek with
        // length 3, so inside comments and strings they never count a line.)
        lx->i++;
    }
}

static bool is_newline(const Lexer *lx) {
    const unsigned char c = cur(lx);
    if (c == '\n' || c == '\r') return true;
    return (c & 0x80) && lx->i + 2 < lx->len && is_long_newline_at(lx, lx->i);
}

// libdparse's isSeparating: whether the byte at `off` ends an identifier.
static bool is_separating(const Lexer *lx, size_t off) {
    const size_t at = lx->i + off;
    if (at >= lx->len) return true;
    const unsigned char c = lx->b[at];
    if (c >= 0x80) return is_long_newline_at(lx, at);
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') return false;
    return true;
}

static bool is_hex(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static void lex_identifier(Lexer *lx) {
    if (is_separating(lx, 0)) {
        fail(lx, "Invalid identifier");
        lx->i++;
    }
    while (!is_separating(lx, 0)) lx->i++;
}

static void lex_float_suffix(Lexer *lx, DTok *type) {
    if (at_end(lx)) return;
    switch (cur(lx)) {
    case 'L':
        lx->i++;
        *type = DT_DOUBLE_LITERAL;
        break;
    case 'f':
    case 'F':
        lx->i++;
        *type = DT_FLOAT_LITERAL;
        break;
    default:
        break;
    }
    if (!at_end(lx) && cur(lx) == 'i') {
        fail(lx, "Complex number literals are deprecated");
        lx->i++;
        *type = *type == DT_FLOAT_LITERAL ? DT_IFLOAT_LITERAL : DT_IDOUBLE_LITERAL;
    }
}

static void lex_int_suffix(Lexer *lx, DTok *type) {
    bool second_pass = false;
    if (cur(lx) == 'u' || cur(lx) == 'U') goto U;
    if (cur(lx) == 'L' || cur(lx) == 'l') goto L;
    goto I;
U:
    *type = *type == DT_INT_LITERAL ? DT_UINT_LITERAL : DT_ULONG_LITERAL;
    lx->i++;
    if (second_pass) return;
    if (!at_end(lx) && (cur(lx) == 'L' || cur(lx) == 'l')) goto L;
    goto I;
L:
    *type = *type == DT_UINT_LITERAL ? DT_ULONG_LITERAL : DT_LONG_LITERAL;
    lx->i++;
    if (!at_end(lx) && (cur(lx) == 'U' || cur(lx) == 'u')) {
        second_pass = true;
        goto U;
    }
I:
    if (!at_end(lx) && cur(lx) == 'i') {
        fail(lx, "Complex number literals are deprecated");
        lx->i++;
        *type = (*type == DT_LONG_LITERAL || *type == DT_ULONG_LITERAL) ? DT_IDOUBLE_LITERAL : DT_IFLOAT_LITERAL;
    }
}

static void lex_exponent(Lexer *lx, DTok *type) {
    lx->i++;
    bool found_sign = false, found_digit = false;
    while (!at_end(lx)) {
        switch (cur(lx)) {
        case '-':
        case '+':
            if (found_sign) {
                if (!found_digit) fail(lx, "Expected an exponent");
                return;
            }
            found_sign = true;
            lx->i++;
            break;
        case '_':
            found_digit = true;
            lx->i++;
            break;
        case 'L':
        case 'f':
        case 'F':
        case 'i':
            lex_float_suffix(lx, type);
            return;
        default:
            if (cur(lx) >= '0' && cur(lx) <= '9') {
                found_digit = true;
                lx->i++;
                break;
            }
            if (!found_digit) fail(lx, "Expected an exponent");
            return;
        }
    }
}

static DTok lex_hex(Lexer *lx) {
    DTok type = DT_INT_LITERAL;
    bool found_dot = false;
    while (!at_end(lx)) {
        const unsigned char c = cur(lx);
        if (is_hex(c) || c == '_') {
            lx->i++;
        } else if (c == 'u' || c == 'U') {
            lex_int_suffix(lx, &type);
            break;
        } else if (c == 'i') {
            if (found_dot) lex_float_suffix(lx, &type);
            break;
        } else if (c == 'L') {
            if (found_dot)
                lex_float_suffix(lx, &type);
            else
                lex_int_suffix(lx, &type);
            break;
        } else if (c == 'p' || c == 'P') {
            lex_exponent(lx, &type);
            break;
        } else if (c == '.') {
            if (found_dot || lx->i + 1 >= lx->len || lx->b[lx->i + 1] == '.') break;
            if (!is_hex(lx->b[lx->i + 1])) break;
            lx->i++;
            found_dot = true;
            type = DT_DOUBLE_LITERAL;
        } else {
            break;
        }
    }
    return type;
}

static DTok lex_binary(Lexer *lx) {
    DTok type = DT_INT_LITERAL;
    while (!at_end(lx)) {
        const unsigned char c = cur(lx);
        if (c == '0' || c == '1' || c == '_') {
            lx->i++;
        } else if (c == 'u' || c == 'U' || c == 'L') {
            lex_int_suffix(lx, &type);
            break;
        } else {
            break;
        }
    }
    return type;
}

static DTok lex_decimal(Lexer *lx) {
    bool found_dot = cur(lx) == '.';
    DTok type = DT_INT_LITERAL;
    if (found_dot) {
        lx->i++;
        type = DT_DOUBLE_LITERAL;
    }
    while (!at_end(lx)) {
        const unsigned char c = cur(lx);
        if ((c >= '0' && c <= '9') || c == '_') {
            lx->i++;
        } else if (c == 'u' || c == 'U') {
            if (!found_dot) lex_int_suffix(lx, &type);
            break;
        } else if (c == 'i') {
            lex_float_suffix(lx, &type);
            break;
        } else if (c == 'L') {
            if (found_dot)
                lex_float_suffix(lx, &type);
            else
                lex_int_suffix(lx, &type);
            break;
        } else if (c == 'f' || c == 'F') {
            lex_float_suffix(lx, &type);
            break;
        } else if (c == 'e' || c == 'E') {
            lex_exponent(lx, &type);
            break;
        } else if (c == '.') {
            if (found_dot || lx->i + 1 >= lx->len || lx->b[lx->i + 1] == '.') break;
            const unsigned char ch = lx->b[lx->i + 1];
            if (ch <= 0x2f || (ch >= '0' && ch <= '9') || (ch >= ':' && ch <= '@') || (ch >= '[' && ch <= '^') ||
                (ch >= '{' && ch <= '~') || ch == '`' || ch == '_') {
                lx->i++;
                found_dot = true;
                type = DT_DOUBLE_LITERAL;
            } else {
                break;
            }
        } else {
            break;
        }
    }
    return type;
}

static DTok lex_number(Lexer *lx) {
    if (cur(lx) == '0' && lx->i + 1 < lx->len) {
        const unsigned char a = lx->b[lx->i + 1];
        if (a == 'x' || a == 'X') {
            lx->i += 2;
            return lex_hex(lx);
        }
        if (a == 'b' || a == 'B') {
            lx->i += 2;
            return lex_binary(lx);
        }
    }
    return lex_decimal(lx);
}

static bool lex_escape(Lexer *lx) {
    lx->i++;
    if (at_end(lx)) {
        fail(lx, "non-terminated character escape sequence");
        return false;
    }
    const unsigned char c = cur(lx);
    switch (c) {
    case '&': {
        lx->i++;
        const size_t start = lx->i;
        if (is_separating(lx, 0)) {
            fail(lx, "invalid named character entity");
            return false;
        }
        while (!is_separating(lx, 0)) lx->i++;
        if (lx->i == start || at_end(lx) || cur(lx) != ';') {
            fail(lx, "invalid named character entity");
            return false;
        }
        lx->i++;
        return true;
    }
    case '\'': case '"': case '?': case '$': case '\\': case 'a': case 'b': case 'f': case 'n': case 'r':
    case 't': case 'v':
        lx->i++;
        return true;
    case 'x':
    case 'u':
    case 'U': {
        lx->i++;
        const int n = c == 'x' ? 2 : c == 'u' ? 4 : 8;
        for (int k = 0; k < n; ++k) {
            if (at_end(lx) || !is_hex(cur(lx))) {
                fail(lx, "hex digits expected");
                return false;
            }
            lx->i++;
        }
        return true;
    }
    case '0':
        if (lx->i + 1 >= lx->len || lx->b[lx->i + 1] == '\'') {
            lx->i++;
            return true;
        }
        D_FALLTHROUGH;
    default:
        if (c >= '0' && c <= '7') {
            for (int k = 0; k < 3 && !at_end(lx) && cur(lx) >= '0' && cur(lx) <= '7'; ++k) lx->i++;
            return true;
        }
        fail(lx, "Invalid escape sequence");
        return false;
    }
}

static DTok lex_string_suffix(Lexer *lx) {
    if (at_end(lx)) return DT_STRING_LITERAL;
    switch (cur(lx)) {
    case 'w': lx->i++; return DT_WSTRING_LITERAL;
    case 'd': lx->i++; return DT_DSTRING_LITERAL;
    case 'c': lx->i++; return DT_STRING_LITERAL;
    default: return DT_STRING_LITERAL;
    }
}

static DTok lex_string(Lexer *lx) {
    lx->i++;
    for (;;) {
        if (at_end(lx)) {
            fail(lx, "unterminated string literal");
            return DT_STRING_LITERAL;
        }
        if (cur(lx) == '"') {
            lx->i++;
            break;
        }
        if (cur(lx) == '\\') {
            if (!lex_escape(lx)) return DT_STRING_LITERAL;
        } else {
            pop_ws_aware(lx);
        }
    }
    return lex_string_suffix(lx);
}

static DTok lex_wysiwyg(Lexer *lx) {
    const bool backtick = cur(lx) == '`';
    if (backtick) {
        lx->i++;
        for (;;) {
            if (at_end(lx)) {
                fail(lx, "unterminated string literal");
                return DT_STRING_LITERAL;
            }
            if (cur(lx) == '`') {
                lx->i++;
                break;
            }
            pop_ws_aware(lx);
        }
    } else {
        lx->i += 2;  // r"
        for (;;) {
            if (at_end(lx)) {
                fail(lx, "unterminated string literal");
                return DT_STRING_LITERAL;
            }
            if (cur(lx) == '"') {
                lx->i++;
                break;
            }
            pop_ws_aware(lx);
        }
    }
    return lex_string_suffix(lx);
}

static DTok lex_hex_string(Lexer *lx) {
    lx->i += 2;
    for (;;) {
        if (at_end(lx)) {
            fail(lx, "unterminated hex string literal");
            return DT_STRING_LITERAL;
        }
        const unsigned char c = cur(lx);
        if (c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r' || c == '\n' || is_long_newline_at(lx, lx->i)) {
            pop_ws_aware(lx);
        } else if (is_hex(c)) {
            lx->i++;
        } else if (c == '"') {
            lx->i++;
            break;
        } else {
            fail(lx, "invalid character in hex string");
            return DT_STRING_LITERAL;
        }
    }
    return lex_string_suffix(lx);
}

static DTok lex_delimited(Lexer *lx) {
    lx->i += 2;  // q"
    if (at_end(lx)) {
        fail(lx, "unterminated delimited string");
        return DT_STRING_LITERAL;
    }
    unsigned char open = 0, close = 0;
    switch (cur(lx)) {
    case '<': open = '<'; close = '>'; break;
    case '{': open = '{'; close = '}'; break;
    case '[': open = '['; close = ']'; break;
    case '(': open = '('; close = ')'; break;
    default: break;
    }
    if (open) {
        lx->i++;
        int depth = 1;
        while (!at_end(lx) && depth > 0) {
            if (cur(lx) == open) {
                depth++;
                lx->i++;
            } else if (cur(lx) == close) {
                depth--;
                lx->i++;
                if (depth <= 0) {
                    if (!at_end(lx) && cur(lx) == '"') {
                        lx->i++;
                    } else {
                        fail(lx, "`\"` expected to end delimited string literal");
                        return DT_STRING_LITERAL;
                    }
                }
            } else {
                pop_ws_aware(lx);
            }
        }
        return lex_string_suffix(lx);
    }
    // Heredoc: q"IDENT\n ... \nIDENT"
    const size_t id_start = lx->i;
    if (is_separating(lx, 0)) {
        fail(lx, "Invalid identifier");
        return DT_STRING_LITERAL;
    }
    while (!is_separating(lx, 0)) lx->i++;
    const size_t id_len = lx->i - id_start;
    if (!at_end(lx) && is_newline(lx))
        pop_ws_aware(lx);
    else
        fail(lx, "Newline expected");
    while (!at_end(lx)) {
        if (is_newline(lx)) {
            pop_ws_aware(lx);
            if (lx->i + id_len > lx->len) {
                fail(lx, "heredoc identifier expected");
                break;
            }
            if (memcmp(lx->b + lx->i, lx->b + id_start, id_len) == 0) {
                lx->i += id_len;
                break;
            }
        } else {
            lx->i++;
        }
    }
    DTok type = DT_NONE;
    if (!at_end(lx) && cur(lx) == '"') {
        // libdparse reads the suffix before consuming the quote.
        type = DT_STRING_LITERAL;
        lx->i++;
    } else {
        fail(lx, "`\"` expected");
    }
    return type;
}

static bool lex_one(Lexer *lx, DToken *out, bool *produced);

static DTok lex_token_string(Lexer *lx) {
    lx->i += 2;  // q{
    if (at_end(lx)) {
        fail(lx, "unterminated token string literal");
        return DT_STRING_LITERAL;
    }
    int depth = 1;
    while (depth > 0 && !at_end(lx) && !lx->error) {
        DToken t;
        bool produced = false;
        if (!lex_one(lx, &t, &produced)) break;
        if (!produced) continue;
        if (t.type == DT_RBRACE)
            depth--;
        else if (t.type == DT_LBRACE)
            depth++;
    }
    if (depth > 0 && !lx->error) fail(lx, "unterminated token string literal");
    return lex_string_suffix(lx);
}

static DTok lex_char(Lexer *lx) {
    lx->i++;
    if (at_end(lx)) {
        fail(lx, "Expected `'` to end character literal");
        return DT_CHARACTER_LITERAL;
    }
    if (cur(lx) == '\\') {
        lex_escape(lx);
    } else if (cur(lx) == '\'') {
        lx->i++;
        return DT_CHARACTER_LITERAL;
    } else if (cur(lx) & 0x80) {
        while (!at_end(lx) && (cur(lx) & 0x80)) lx->i++;
    } else {
        pop_ws_aware(lx);
    }
    if (!at_end(lx) && cur(lx) == '\'') {
        lx->i++;
    } else {
        fail(lx, "Expected `'` to end character literal");
    }
    return DT_CHARACTER_LITERAL;
}

static DTok keyword_or_identifier(const unsigned char *p, size_t n) {
    if (n < 2 || n > 19) return DT_IDENTIFIER;
    for (int t = DT_ABSTRACT; t <= DT_U_VERSION; ++t) {
        const char *s = kTokStr[t];
        if ((unsigned char)s[0] == p[0] && strlen(s) == n && memcmp(s, p, n) == 0) return (DTok)t;
    }
    return DT_IDENTIFIER;
}

// The operators sorted longest first for maximal munch.
static DTok lex_operator(Lexer *lx) {
    static DTok order[DT_TILDE_EQ - DT_COMMA + 1];
    static bool sorted = false;
    if (!sorted) {
        size_t n = 0;
        for (size_t len = 4; len >= 1; --len)
            for (int t = DT_COMMA; t <= DT_TILDE_EQ; ++t)
                if (strlen(kTokStr[t]) == len) order[n++] = (DTok)t;
        sorted = true;
    }
    for (size_t k = 0; k < sizeof order / sizeof *order; ++k) {
        const char *s = kTokStr[order[k]];
        const size_t n = strlen(s);
        if (lx->i + n <= lx->len && memcmp(lx->b + lx->i, s, n) == 0) {
            lx->i += n;
            return order[k];
        }
    }
    return DT_NONE;
}

static bool starts_with(const Lexer *lx, const char *s) {
    const size_t n = strlen(s);
    return lx->i + n <= lx->len && memcmp(lx->b + lx->i, s, n) == 0;
}

// Lexes one token or a run of whitespace at lx->i. Returns false at the end
// of input (or a NUL byte, where libdparse stops); *produced says whether
// `out` is a token rather than whitespace.
static bool lex_one(Lexer *lx, DToken *out, bool *produced) {
    *produced = false;
    if (at_end(lx)) return false;
    const unsigned char c = cur(lx);
    if (c == 0) return false;
    if (c == ' ' || c == '\t' || c == '\v' || c == '\f') {
        lx->i++;
        return true;
    }
    if (c == '\r' || c == '\n') {
        pop_ws_aware(lx);
        return true;
    }
    if (is_long_newline_at(lx, lx->i)) {
        lx->i += 3;
        lx->line++;
        return true;
    }
    DToken t = {.index = lx->i, .line = lx->line};
    if (c == '"') {
        t.type = lex_string(lx);
    } else if (c == '`') {
        t.type = lex_wysiwyg(lx);
    } else if (c == '/' && peek_is(lx, 1, '/')) {
        lx->i += 2;
        while (!at_end(lx) && cur(lx) != '\r' && cur(lx) != '\n') lx->i++;
        t.type = DT_COMMENT;
    } else if (c == '/' && peek_is(lx, 1, '*')) {
        lx->i += 2;
        while (!at_end(lx)) {
            if (cur(lx) == '*') {
                lx->i++;
                if (!at_end(lx) && cur(lx) == '/') {
                    lx->i++;
                    break;
                }
            } else {
                pop_ws_aware(lx);
            }
        }
        t.type = DT_COMMENT;
    } else if (c == '/' && peek_is(lx, 1, '+')) {
        lx->i += 2;
        int depth = 1;
        while (depth > 0 && !at_end(lx)) {
            if (cur(lx) == '+') {
                lx->i++;
                if (!at_end(lx) && cur(lx) == '/') {
                    lx->i++;
                    depth--;
                }
            } else if (cur(lx) == '/') {
                lx->i++;
                if (!at_end(lx) && cur(lx) == '+') {
                    lx->i++;
                    depth++;
                }
            } else {
                pop_ws_aware(lx);
            }
        }
        t.type = DT_COMMENT;
    } else if (c == '.') {
        if (lx->i + 1 < lx->len && lx->b[lx->i + 1] >= '0' && lx->b[lx->i + 1] <= '9') {
            t.type = lex_number(lx);
        } else if (peek_is(lx, 1, '.')) {
            lx->i += 2;
            if (!at_end(lx) && cur(lx) == '.') {
                lx->i++;
                t.type = DT_ELLIPSIS;
            } else {
                t.type = DT_DOTDOT;
            }
        } else {
            lx->i++;
            t.type = DT_DOT;
        }
    } else if (c == '\'') {
        t.type = lex_char(lx);
    } else if (c >= '0' && c <= '9') {
        t.type = lex_number(lx);
    } else if (starts_with(lx, "i\"") || starts_with(lx, "i`") || starts_with(lx, "iq{")) {
        // Interpolated strings: newer than the libdparse dfmt 0.15 is built on.
        fail(lx, "interpolated strings are not supported");
        lx->i++;
        return false;
    } else if (starts_with(lx, "q\"")) {
        t.type = lex_delimited(lx);
    } else if (starts_with(lx, "q{")) {
        t.type = lex_token_string(lx);
    } else if (starts_with(lx, "r\"")) {
        t.type = lex_wysiwyg(lx);
    } else if (starts_with(lx, "x\"")) {
        t.type = lex_hex_string(lx);
    } else if (starts_with(lx, "#!")) {
        while (!at_end(lx) && !is_newline(lx)) lx->i++;
        t.type = DT_SCRIPT_LINE;
    } else if (starts_with(lx, "#line")) {
        while (!at_end(lx) && !is_newline(lx)) lx->i++;
        t.type = DT_SPECIAL_TOKEN_SEQUENCE;
    } else {
        const DTok op = lex_operator(lx);
        if (op != DT_NONE) {
            t.type = op;
        } else {
            const size_t start = lx->i;
            lex_identifier(lx);
            t.type = keyword_or_identifier(lx->b + start, lx->i - start);
        }
    }
    t.len = lx->i - t.index;
    *out = t;
    *produced = true;
    return true;
}

DLexResult d_lex(StrView src) {
    DLexResult r = {.ok = true};
    Lexer lx = {.b = (const unsigned char *)src.ptr, .len = src.len, .line = 1};
    for (;;) {
        DToken t;
        bool produced = false;
        if (!lex_one(&lx, &t, &produced)) break;
        if (lx.error) break;
        if (produced) array_push(&r.tokens, t);
    }
    if (!lx.error && lx.i < lx.len) fail(&lx, "NUL byte in the source");
    if (lx.error) {
        r.ok = false;
        r.error_line = lx.error_line;
        str_set(&r.error, sv_from_cstr(lx.message));
    }
    return r;
}

void d_lex_free(DLexResult *result) {
    array_free(&result->tokens);
    str_free(&result->error);
}
