// Go's go/scanner. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.
#include "go_scan.h"

#include <inttypes.h>

enum { GO_EOF_RUNE = -1, GO_BOM = 0xFEFF };

static void scan_error(GoScanner *s, int offset, const char *message) {
    if (s->on_error) s->on_error(s->context, offset, sv_from_cstr(message));
}

static void error_join(GoScanner *s, int offset, const char *prefix, StrView text, const char *suffix) {
    if (!s->on_error) return;
    Str message = str_from_cstr(prefix);
    str_append(&message, text);
    str_append_cstr(&message, suffix);
    s->on_error(s->context, offset, str_view(&message));
    str_free(&message);
}

static void error_quoted(GoScanner *s, int offset, const char *prefix, uint32_t rune, const char *suffix) {
    if (!s->on_error) return;
    Str message = str_from_cstr(prefix);
    go_quote_rune(&message, rune);
    str_append_cstr(&message, suffix);
    s->on_error(s->context, offset, str_view(&message));
    str_free(&message);
}

static void error_rune(GoScanner *s, int offset, const char *prefix, int32_t ch, const char *suffix) {
    if (!s->on_error) return;
    const uint32_t rune = (uint32_t)ch;
    Str message = str_printf("%sU+%04" PRIX32, prefix, rune);
    if (ch >= 0 && go_unicode_is_print(rune)) {
        str_append_cstr(&message, " '");
        str_push_codepoint(&message, rune);
        str_push(&message, '\'');
    }
    str_append_cstr(&message, suffix);
    s->on_error(s->context, offset, str_view(&message));
    str_free(&message);
}

static StrView source_slice(const GoScanner *s, int start, int end) {
    if (start == end) return SV_LIT("");
    return sv_make(s->source.ptr + start, (size_t)(end - start));
}

static unsigned char peek(const GoScanner *s) {
    return (size_t)s->read_offset < s->source.len ? (unsigned char)s->source.ptr[s->read_offset] : 0;
}

static void update_line_info(GoScanner *s, int offs, StrView text);

static int32_t lower(int32_t ch) { return ('a' - 'A') | ch; }
static bool is_decimal(int32_t ch) { return '0' <= ch && ch <= '9'; }
static bool is_hex(int32_t ch) { return ('0' <= ch && ch <= '9') || ('a' <= lower(ch) && lower(ch) <= 'f'); }
static bool is_letter(int32_t ch) {
    return ('a' <= lower(ch) && lower(ch) <= 'z') || ch == '_' ||
           (ch >= 0x80 && go_unicode_is_letter((uint32_t)ch));
}
static bool is_digit(int32_t ch) { return is_decimal(ch) || (ch >= 0x80 && go_unicode_is_digit((uint32_t)ch)); }

static int digit_value(int32_t ch) {
    if ('0' <= ch && ch <= '9') return ch - '0';
    if ('a' <= lower(ch) && lower(ch) <= 'f') return lower(ch) - 'a' + 10;
    return 16;
}

static const char *literal_name(int32_t prefix) {
    switch (prefix) {
    case 'x': return "hexadecimal literal";
    case 'o': case '0': return "octal literal";
    case 'b': return "binary literal";
    default: return "decimal literal";
    }
}

static int invalid_sep(StrView x) {
    int32_t x1 = ' ';
    int32_t d = '.';
    size_t i = 0;
    if (x.len >= 2 && x.ptr[0] == '0') {
        x1 = lower((unsigned char)x.ptr[1]);
        if (x1 == 'x' || x1 == 'o' || x1 == 'b') {
            d = '0';
            i = 2;
        }
    }
    for (; i < x.len; i++) {
        int32_t p = d;
        d = (unsigned char)x.ptr[i];
        if (d == '_') {
            if (p != '0') return (int)i;
        } else if (is_decimal(d) || (x1 == 'x' && is_hex(d))) {
            d = '0';
        } else {
            if (p == '_') return (int)i - 1;
            d = '.';
        }
    }
    if (d == '_') return (int)x.len - 1;
    return -1;
}

static void strip_cr(StrView text, bool comment, Str *out) {
    str_reserve(out, text.len);
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (ch != '\r' || (comment && out->len > 2 && out->ptr[out->len - 1] == '*' &&
                           i + 1 < text.len && text.ptr[i + 1] == '/')) {
            str_push(out, ch);
        }
    }
}

static void next_rune(GoScanner *s) {
    const int n = (int)s->source.len;
    if (s->read_offset < n) {
        s->offset = s->read_offset;
        if (s->ch == '\n') s->line_offset = s->offset;
        int32_t r = (unsigned char)s->source.ptr[s->read_offset];
        int w = 1;
        if (r == 0) {
            scan_error(s, s->offset, "illegal character NUL");
        } else if (r >= 0x80) {
            StrView tail = sv_tail(s->source, (size_t)s->read_offset);
            uint32_t rune;
            w = (int)utf8_decode(tail.ptr, tail.len, &rune);
            r = (int32_t)rune;
            if (rune == UTF8_REPLACEMENT && w == 1) {
                const unsigned char a = (unsigned char)tail.ptr[0];
                const unsigned char b = tail.len > 1 ? (unsigned char)tail.ptr[1] : 0;
                if (s->offset == 0 && ((a == 0xff && b == 0xfe) || (a == 0xfe && b == 0xff))) {
                    scan_error(s, s->offset, "illegal UTF-8 encoding (got UTF-16)");
                    s->read_offset = n;
                    w = 0;
                } else {
                    scan_error(s, s->offset, "illegal UTF-8 encoding");
                }
            } else if (r == GO_BOM && s->offset > 0) {
                scan_error(s, s->offset, "illegal byte order mark");
            }
        }
        s->read_offset += w;
        s->ch = r;
    } else {
        s->offset = n;
        if (s->ch == '\n') s->line_offset = s->offset;
        s->ch = GO_EOF_RUNE;
    }
}

void go_scan_init(GoScanner *s, StrView source, GoScanError on_error, void *context) {
    *s = (GoScanner){.source = source, .on_error = on_error, .context = context, .ch = ' '};
    next_rune(s);
    if (s->ch == GO_BOM) next_rune(s);
}

static void skip_whitespace(GoScanner *s) {
    while (s->ch == ' ' || s->ch == '\t' || (s->ch == '\n' && !s->insert_semi) || s->ch == '\r') next_rune(s);
}

static GoToken switch2(GoScanner *s, GoToken plain, GoToken assigned) {
    if (s->ch != '=') return plain;
    next_rune(s);
    return assigned;
}

static GoToken switch3(GoScanner *s, GoToken plain, GoToken assigned, int32_t second, GoToken combined) {
    if (s->ch == second) {
        next_rune(s);
        return combined;
    }
    return switch2(s, plain, assigned);
}

static GoToken switch4(GoScanner *s, GoToken plain, GoToken assigned, int32_t second,
                       GoToken combined, GoToken combined_assigned) {
    if (s->ch != second) return switch2(s, plain, assigned);
    next_rune(s);
    return switch2(s, combined, combined_assigned);
}

static int scan_comment(GoScanner *s, Str *out) {
    int offs = s->offset - 1;
    int next = -1;
    int num_cr = 0;
    int nl_offset = 0;
    if (s->ch == '/') {
        next_rune(s);
        while (s->ch != '\n' && s->ch >= 0) {
            if (s->ch == '\r') num_cr++;
            next_rune(s);
        }
        next = s->offset;
        if (s->ch == '\n') next++;
    } else {
        next_rune(s);
        bool done = false;
        while (s->ch >= 0) {
            int32_t ch = s->ch;
            if (ch == '\r') {
                num_cr++;
            } else if (ch == '\n' && nl_offset == 0) {
                nl_offset = s->offset;
            }
            next_rune(s);
            if (ch == '*' && s->ch == '/') {
                next_rune(s);
                next = s->offset;
                done = true;
                break;
            }
        }
        if (!done) scan_error(s, offs, "comment not terminated");
    }
    StrView lit = source_slice(s, offs, s->offset);
    if (num_cr > 0 && lit.len >= 2 && lit.ptr[1] == '/' && lit.ptr[lit.len - 1] == '\r') {
        --lit.len;
        num_cr--;
    }
    if (next >= 0 && (lit.ptr[1] == '*' || offs == s->line_offset) && sv_starts_with(sv_tail(lit, 2), SV_LIT("line "))) {
        update_line_info(s, offs, lit);
    }
    if (num_cr > 0) strip_cr(lit, lit.ptr[1] == '*', out);
    else str_set(out, lit);
    return nl_offset;
}

// trailingDigits: (index after the last ':', value, ok).
typedef struct Trailing {
    size_t i;
    uint64_t n;
    bool ok;
} Trailing;
static Trailing trailing_digits(StrView text) {
    Trailing t = {0};
    size_t c = sv_rfind_char(text, ':');
    if (c == SV_NPOS) return t;
    t.i = c + 1;
    StrView d = sv_tail(text, c + 1);
    if (!d.len) return t;
    uint64_t v = 0;
    for (size_t i = 0; i < d.len; ++i) {
        const char ch = d.ptr[i];
        if (ch < '0' || ch > '9') return t;
        uint64_t nv = v * 10 + (uint64_t)(ch - '0');
        if (v > (UINT64_MAX - 9) / 10 && nv / 10 != v) return t;
        v = nv;
    }
    t.n = v;
    t.ok = true;
    return t;
}

static void update_line_info(GoScanner *s, int offs, StrView text) {
    if (text.ptr[1] == '*') text = sv_sub(text, 0, text.len - 2);
    text = sv_tail(text, 7);
    offs += 7;
    Trailing a = trailing_digits(text);
    size_t i = a.i;
    if (i == 0) return;
    if (!a.ok) {
        error_join(s, offs + (int)i, "invalid line number: ", sv_tail(text, i), "");
        return;
    }
    const uint64_t kMaxLineCol = 1u << 30;
    uint64_t line = 0, col = 0;
    Trailing b = trailing_digits(sv_sub(text, 0, i - 1));
    if (b.ok) {
        size_t i2 = i;
        i = b.i;
        line = b.n;
        col = a.n;
        if (col == 0 || col > kMaxLineCol) {
            error_join(s, offs + (int)i2, "invalid column number: ", sv_tail(text, i2), "");
            return;
        }
        text.len = i2 - 1;
    } else {
        line = a.n;
    }
    if (line == 0 || line > kMaxLineCol) {
        error_join(s, offs + (int)i, "invalid line number: ", sv_tail(text, i), "");
    }
}

static StrView scan_identifier(GoScanner *s) {
    int offs = s->offset;
    const int n = (int)s->source.len;
    for (int k = s->read_offset; k < n; k++) {
        unsigned char b = (unsigned char)s->source.ptr[k];
        if (('a' <= b && b <= 'z') || ('A' <= b && b <= 'Z') || b == '_' || ('0' <= b && b <= '9')) continue;
        s->read_offset = k;
        if (0 < b && b < 0x80) {
            s->ch = b;
            s->offset = s->read_offset;
            s->read_offset++;
            return source_slice(s, offs, s->offset);
        }
        next_rune(s);
        while (is_letter(s->ch) || is_digit(s->ch)) next_rune(s);
        return source_slice(s, offs, s->offset);
    }
    s->offset = n;
    s->read_offset = n;
    s->ch = GO_EOF_RUNE;
    return source_slice(s, offs, s->offset);
}

static int scan_digits(GoScanner *s, int base, int *invalid) {
    int digsep = 0;
    if (base <= 10) {
        int32_t max = '0' + base;
        while (is_decimal(s->ch) || s->ch == '_') {
            int ds = 1;
            if (s->ch == '_') {
                ds = 2;
            } else if (s->ch >= max && invalid && *invalid < 0) {
                *invalid = s->offset;
            }
            digsep |= ds;
            next_rune(s);
        }
    } else {
        while (is_hex(s->ch) || s->ch == '_') {
            digsep |= s->ch == '_' ? 2 : 1;
            next_rune(s);
        }
    }
    return digsep;
}

static GoToken scan_number(GoScanner *s, Str *lit) {
    int offs = s->offset;
    GoToken tok = GO_TOK_ILLEGAL;
    int base = 10;
    int32_t prefix = 0;
    int digsep = 0;
    int invalid = -1;
    if (s->ch != '.') {
        tok = GO_TOK_INT;
        if (s->ch == '0') {
            next_rune(s);
            switch (lower(s->ch)) {
            case 'x': next_rune(s); base = 16; prefix = 'x'; break;
            case 'o': next_rune(s); base = 8; prefix = 'o'; break;
            case 'b': next_rune(s); base = 2; prefix = 'b'; break;
            default: base = 8; prefix = '0'; digsep = 1; break;
            }
        }
        digsep |= scan_digits(s, base, &invalid);
    }
    if (s->ch == '.') {
        tok = GO_TOK_FLOAT;
        if (prefix == 'o' || prefix == 'b') error_join(s, s->offset, "invalid radix point in ", sv_from_cstr(literal_name(prefix)), "");
        next_rune(s);
        digsep |= scan_digits(s, base, &invalid);
    }
    if ((digsep & 1) == 0) error_join(s, s->offset, literal_name(prefix), SV_LIT(" has no digits"), "");
    int32_t e = lower(s->ch);
    if (e == 'e' || e == 'p') {
        if (e == 'e' && prefix != 0 && prefix != '0') {
            error_quoted(s, s->offset, "", (uint32_t)s->ch, " exponent requires decimal mantissa");
        } else if (e == 'p' && prefix != 'x') {
            error_quoted(s, s->offset, "", (uint32_t)s->ch, " exponent requires hexadecimal mantissa");
        }
        next_rune(s);
        tok = GO_TOK_FLOAT;
        if (s->ch == '+' || s->ch == '-') next_rune(s);
        int ds = scan_digits(s, 10, NULL);
        digsep |= ds;
        if ((ds & 1) == 0) scan_error(s, s->offset, "exponent has no digits");
    } else if (prefix == 'x' && tok == GO_TOK_FLOAT) {
        scan_error(s, s->offset, "hexadecimal mantissa requires a 'p' exponent");
    }
    if (s->ch == 'i') {
        tok = GO_TOK_IMAG;
        next_rune(s);
    }
    str_set(lit, source_slice(s, offs, s->offset));
    if (tok == GO_TOK_INT && invalid >= 0) {
        Str suffix = str_printf(" in %s", literal_name(prefix));
        error_quoted(s, invalid, "invalid digit ", (unsigned char)lit->ptr[invalid - offs], str_cstr(&suffix));
        str_free(&suffix);
    }
    if (digsep & 2) {
        int i = invalid_sep(str_view(lit));
        if (i >= 0) scan_error(s, offs + i, "'_' must separate successive digits");
    }
    return tok;
}

static bool scan_escape(GoScanner *s, int32_t quote) {
    int offs = s->offset;
    int n = 0;
    uint32_t base = 0, max = 0;
    switch (s->ch) {
    case 'a': case 'b': case 'f': case 'n': case 'r': case 't': case 'v': case '\\':
        next_rune(s);
        return true;
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7':
        n = 3, base = 8, max = 255;
        break;
    case 'x': next_rune(s); n = 2, base = 16, max = 255; break;
    case 'u': next_rune(s); n = 4, base = 16, max = 0x10FFFF; break;
    case 'U': next_rune(s); n = 8, base = 16, max = 0x10FFFF; break;
    default:
        if (s->ch == quote) {
            next_rune(s);
            return true;
        }
        scan_error(s, offs, s->ch < 0 ? "escape sequence not terminated" : "unknown escape sequence");
        return false;
    }
    uint32_t x = 0;
    for (; n > 0; n--) {
        uint32_t d = (uint32_t)digit_value(s->ch);
        if (d >= base) {
            if (s->ch < 0) scan_error(s, s->offset, "escape sequence not terminated");
            else error_rune(s, s->offset, "illegal character ", s->ch, " in escape sequence");
            return false;
        }
        x = x * base + d;
        next_rune(s);
    }
    if (x > max || (0xD800 <= x && x < 0xE000)) {
        scan_error(s, offs, "escape sequence is invalid Unicode code point");
        return false;
    }
    return true;
}

static StrView scan_rune(GoScanner *s) {
    int offs = s->offset - 1;
    bool valid = true;
    int n = 0;
    for (;;) {
        int32_t ch = s->ch;
        if (ch == '\n' || ch < 0) {
            if (valid) {
                scan_error(s, offs, "rune literal not terminated");
                valid = false;
            }
            break;
        }
        next_rune(s);
        if (ch == '\'') break;
        n++;
        if (ch == '\\' && !scan_escape(s, '\'')) valid = false;
    }
    if (valid && n != 1) scan_error(s, offs, "illegal rune literal");
    return source_slice(s, offs, s->offset);
}

static StrView scan_string(GoScanner *s) {
    int offs = s->offset - 1;
    for (;;) {
        int32_t ch = s->ch;
        if (ch == '\n' || ch < 0) {
            scan_error(s, offs, "string literal not terminated");
            break;
        }
        next_rune(s);
        if (ch == '"') break;
        if (ch == '\\') scan_escape(s, '"');
    }
    return source_slice(s, offs, s->offset);
}

static int scan_raw_string(GoScanner *s, Str *out) {
    int offs = s->offset - 1;
    bool has_cr = false;
    for (;;) {
        int32_t ch = s->ch;
        if (ch < 0) {
            scan_error(s, offs, "raw string literal not terminated");
            break;
        }
        next_rune(s);
        if (ch == '`') break;
        if (ch == '\r') has_cr = true;
    }
    StrView lit = source_slice(s, offs, s->offset);
    int raw_len = (int)lit.len;
    if (has_cr) strip_cr(lit, false, out);
    else str_set(out, lit);
    return raw_len;
}

GoToken go_scan_next(GoScanner *s, int *pos_out, Str *lit, int *string_end) {
    str_clear(lit);
    if (s->newline_pos != 0) {
        *pos_out = s->newline_pos;
        str_set(lit, SV_LIT("\n"));
        s->newline_pos = 0;
        return GO_TOK_SEMICOLON;
    }
    skip_whitespace(s);
    int pos = s->offset + 1;
    *pos_out = pos;
    bool insert_semi = false;
    GoToken tok = GO_TOK_ILLEGAL;
    int32_t ch = s->ch;
    if (is_letter(ch)) {
        str_set(lit, scan_identifier(s));
        if (lit->len > 1) {
            tok = go_token_lookup(str_view(lit));
            if (tok == GO_TOK_IDENT || tok == GO_TOK_BREAK || tok == GO_TOK_CONTINUE || tok == GO_TOK_FALLTHROUGH ||
                tok == GO_TOK_RETURN) {
                insert_semi = true;
            }
        } else {
            insert_semi = true;
            tok = GO_TOK_IDENT;
        }
    } else if (is_decimal(ch) || (ch == '.' && is_decimal(peek(s)))) {
        insert_semi = true;
        tok = scan_number(s, lit);
    } else {
        next_rune(s);
        switch (ch) {
        case GO_EOF_RUNE:
            if (s->insert_semi) {
                s->insert_semi = false;
                str_set(lit, SV_LIT("\n"));
                return GO_TOK_SEMICOLON;
            }
            tok = GO_TOK_EOF_;
            break;
        case '\n':
            s->insert_semi = false;
            str_set(lit, SV_LIT("\n"));
            return GO_TOK_SEMICOLON;
        case '"':
            insert_semi = true;
            tok = GO_TOK_STRING;
            str_set(lit, scan_string(s));
            *string_end = pos + (int)(lit->len);
            break;
        case '\'':
            insert_semi = true;
            tok = GO_TOK_CHAR;
            str_set(lit, scan_rune(s));
            break;
        case '`': {
            insert_semi = true;
            tok = GO_TOK_STRING;
            const int raw_len = scan_raw_string(s, lit);
            *string_end = pos + raw_len;
            break;
        }
        case ':': tok = switch2(s, GO_TOK_COLON, GO_TOK_DEFINE); break;
        case '.':
            tok = GO_TOK_PERIOD;
            if (s->ch == '.' && peek(s) == '.') {
                next_rune(s);
                next_rune(s);
                tok = GO_TOK_ELLIPSIS;
            }
            break;
        case ',': tok = GO_TOK_COMMA; break;
        case ';': tok = GO_TOK_SEMICOLON; str_set(lit, SV_LIT(";")); break;
        case '(': tok = GO_TOK_LPAREN; break;
        case ')': insert_semi = true; tok = GO_TOK_RPAREN; break;
        case '[': tok = GO_TOK_LBRACK; break;
        case ']': insert_semi = true; tok = GO_TOK_RBRACK; break;
        case '{': tok = GO_TOK_LBRACE; break;
        case '}': insert_semi = true; tok = GO_TOK_RBRACE; break;
        case '+':
            tok = switch3(s, GO_TOK_ADD, GO_TOK_ADD_ASSIGN, '+', GO_TOK_INC);
            if (tok == GO_TOK_INC) insert_semi = true;
            break;
        case '-':
            tok = switch3(s, GO_TOK_SUB, GO_TOK_SUB_ASSIGN, '-', GO_TOK_DEC);
            if (tok == GO_TOK_DEC) insert_semi = true;
            break;
        case '*': tok = switch2(s, GO_TOK_MUL, GO_TOK_MUL_ASSIGN); break;
        case '/':
            if (s->ch == '/' || s->ch == '*') {
                const int nl_offset = scan_comment(s, lit);
                if (s->insert_semi && nl_offset != 0) {
                    s->newline_pos = nl_offset + 1;
                    s->insert_semi = false;
                } else {
                    insert_semi = s->insert_semi;
                }
                tok = GO_TOK_COMMENT;
            } else {
                tok = switch2(s, GO_TOK_QUO, GO_TOK_QUO_ASSIGN);
            }
            break;
        case '%': tok = switch2(s, GO_TOK_REM, GO_TOK_REM_ASSIGN); break;
        case '^': tok = switch2(s, GO_TOK_XOR, GO_TOK_XOR_ASSIGN); break;
        case '<':
            if (s->ch == '-') {
                next_rune(s);
                tok = GO_TOK_ARROW;
            } else {
                tok = switch4(s, GO_TOK_LSS, GO_TOK_LEQ, '<', GO_TOK_SHL, GO_TOK_SHL_ASSIGN);
            }
            break;
        case '>': tok = switch4(s, GO_TOK_GTR, GO_TOK_GEQ, '>', GO_TOK_SHR, GO_TOK_SHR_ASSIGN); break;
        case '=': tok = switch2(s, GO_TOK_ASSIGN, GO_TOK_EQL); break;
        case '!': tok = switch2(s, GO_TOK_NOT, GO_TOK_NEQ); break;
        case '&':
            if (s->ch == '^') {
                next_rune(s);
                tok = switch2(s, GO_TOK_AND_NOT, GO_TOK_AND_NOT_ASSIGN);
            } else {
                tok = switch3(s, GO_TOK_AND, GO_TOK_AND_ASSIGN, '&', GO_TOK_LAND);
            }
            break;
        case '|': tok = switch3(s, GO_TOK_OR, GO_TOK_OR_ASSIGN, '|', GO_TOK_LOR); break;
        case '~': tok = GO_TOK_TILDE; break;
        default:
            if (ch != GO_BOM) {
                if (ch == 0x201C || ch == 0x201D) {
                    error_quoted(s, pos - 1, "curly quotation mark ", (uint32_t)ch, " (use neutral '\"')");
                } else {
                    error_rune(s, pos - 1, "illegal character ", ch, "");
                }
            }
            insert_semi = s->insert_semi;
            tok = GO_TOK_ILLEGAL;
            str_push_codepoint(lit, (uint32_t)ch);
            break;
        }
    }
    s->insert_semi = insert_semi;
    return tok;
}

void go_quote_rune(Str *out, uint32_t rune) {
    if (rune > 0x10FFFF || (rune >= 0xD800 && rune < 0xE000)) rune = UTF8_REPLACEMENT;
    str_push(out, '\'');
    if (rune == '\'' || rune == '\\') {
        str_push(out, '\\');
        str_push(out, (char)rune);
    } else if (go_unicode_is_print(rune)) {
        str_push_codepoint(out, rune);
    } else {
        switch (rune) {
            case '\a': str_append_cstr(out, "\\a"); break;
            case '\b': str_append_cstr(out, "\\b"); break;
            case '\f': str_append_cstr(out, "\\f"); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            case '\v': str_append_cstr(out, "\\v"); break;
            default:
                if (rune < ' ' || rune == 0x7F) {
                    str_appendf(out, "\\x%02" PRIx32, rune);
                } else if (rune < 0x10000) {
                    str_appendf(out, "\\u%04" PRIx32, rune);
                } else {
                    str_appendf(out, "\\U%08" PRIx32, rune);
                }
                break;
        }
    }
    str_push(out, '\'');
}

static bool read_hex(StrView text, size_t *pos, int count, uint32_t *value) {
    *value = 0;
    for (int i = 0; i < count; ++i) {
        if (*pos >= text.len) return false;
        const int digit = digit_value((unsigned char)text.ptr[(*pos)++]);
        if (digit >= 16) return false;
        *value = *value * 16 + (uint32_t)digit;
    }
    return true;
}

bool go_unquote(StrView literal, Str *out) {
    str_clear(out);
    if (literal.len < 2) return false;
    const char quote = literal.ptr[0];
    if (quote != literal.ptr[literal.len - 1]) return false;
    const StrView body = sv_sub(literal, 1, literal.len - 2);
    if (quote == '`') {
        if (sv_find_char(body, '`', 0) != SV_NPOS) return false;
        strip_cr(body, false, out);
        return true;
    }
    if (quote != '"' && quote != '\'') return false;

    size_t pos = 0;
    size_t runes = 0;
    while (pos < body.len) {
        const char ch = body.ptr[pos++];
        if (ch == quote || ch == '\n') return false;
        ++runes;
        if (ch != '\\') {
            str_push(out, ch);
            continue;
        }
        if (pos == body.len) return false;
        const char escape = body.ptr[pos++];
        uint32_t value;
        switch (escape) {
            case 'a': str_push(out, '\a'); break;
            case 'b': str_push(out, '\b'); break;
            case 'f': str_push(out, '\f'); break;
            case 'n': str_push(out, '\n'); break;
            case 'r': str_push(out, '\r'); break;
            case 't': str_push(out, '\t'); break;
            case 'v': str_push(out, '\v'); break;
            case '\\': str_push(out, '\\'); break;
            case '\'':
            case '"':
                if (escape != quote) return false;
                str_push(out, escape);
                break;
            case 'x':
                if (!read_hex(body, &pos, 2, &value)) return false;
                str_push(out, (char)value);
                break;
            case 'u':
                if (!read_hex(body, &pos, 4, &value)) return false;
                str_push_codepoint(out, value);
                break;
            case 'U':
                if (!read_hex(body, &pos, 8, &value) || value > 0x10FFFF) return false;
                str_push_codepoint(out, value);
                break;
            default:
                if (escape < '0' || escape > '7') return false;
                value = (uint32_t)(escape - '0');
                for (int i = 0; i < 2; ++i) {
                    if (pos >= body.len || body.ptr[pos] < '0' || body.ptr[pos] > '7') return false;
                    value = value * 8 + (uint32_t)(body.ptr[pos++] - '0');
                }
                if (value > 255) return false;
                str_push(out, (char)value);
                break;
        }
    }
    return quote != '\'' || runes == 1;
}
