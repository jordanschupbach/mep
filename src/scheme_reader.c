// mep's Scheme reader: see scheme_reader.h. The structure follows the
// decisions of Guile's reader (ice-9/read.scm) one for one -- which
// characters delimit a token, what `#` followed by each character means,
// which error is reported where -- written afresh here; the function names
// echo the reader's own so the two can be read side by side.
#include "scheme_reader.h"
#include "indexed_lsp_text.h"
#include <ctype.h>
enum { SCM_EOF = -1, STRAY_CLOSE = -2 };
static bool is_ascii_digit(int c) {
    return c >= '0' && c <= '9';
}

static int hex_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int digit_value(int c, int radix) {
    const int v = hex_value(c);
    return v >= 0 && v < radix ? v : -1;
}

static bool starts_with_ci(StrView s, size_t at, const char *word) {
    for (size_t i = 0; word[i]; i++) {
        if (at + i >= s.len) return false;
        if (tolower((unsigned char)(s.ptr[at + i])) != word[i]) return false;
    }
    return true;
}

// ---- string->number --------------------------------------------------------
//
// Guile's (numbers.c) reading of a number: an optional radix and exactness
// prefix (each at most once, either order), then a real, a polar `r@a`, or
// a rectangular `a+bi` complex. Only acceptance matters here.

typedef struct {
    StrView s;
    size_t i;
    int radix;
    char exactness;    // 0, 'e' or 'i'
    long bad_exponent; // an exponent string->number throws on (out of range)
    bool out_of_range;
} NumScan;

// <uinteger R> with Guile's `#` placeholders after the digits.
static bool scan_uinteger(NumScan *n, bool *hashes) {
    const size_t start = n->i;
    while (n->i < n->s.len && digit_value((unsigned char)(n->s.ptr[n->i]), n->radix) >= 0)
        n->i++;
    if (n->i == start) return false;
    while (n->i < n->s.len && n->s.ptr[n->i] == '#') {
        n->i++;
        *hashes = true;
    }
    return true;
}

static bool scan_exponent(NumScan *n) {
    if (n->i >= n->s.len) return true;
    const char c = n->s.ptr[n->i];
    if (c == 0 || !strchr("eEsSfFdDlL", c)) return true;
    size_t j = n->i + 1;
    if (j < n->s.len && (n->s.ptr[j] == '+' || n->s.ptr[j] == '-')) j++;
    const size_t digits = j;
    long value = 0;
    while (j < n->s.len && is_ascii_digit((unsigned char)(n->s.ptr[j]))) {
        if (value < 100000000) value = value * 10 + (n->s.ptr[j] - '0');
        j++;
    }
    if (j == digits) return false;
    if (n->s.ptr[digits - 1] == '-') value = -value;
    // Guile's string->number throws on an exponent a double cannot hold.
    if ((value > 308 || value < -324) && !n->out_of_range) {
        n->out_of_range = true;
        n->bad_exponent = value;
    }
    n->i = j;
    return true;
}

// <ureal R> without its sign. `inf_ok`: a sign was given, so inf.0/nan.0 may follow.
static bool scan_ureal(NumScan *n, bool inf_ok) {
    if (n->i >= n->s.len) return false;
    if (inf_ok && (starts_with_ci(n->s, n->i, "inf.0") || starts_with_ci(n->s, n->i, "nan.0"))) {
        if (n->exactness == 'e') return false;
        const bool nan = n->s.ptr[n->i] == 'n' || n->s.ptr[n->i] == 'N';
        n->i += 5;
        if (nan) // Guile reads `+nan.000` too
            while (n->i < n->s.len && n->s.ptr[n->i] == '0')
                n->i++;
        return true;
    }
    bool hashes = false;
    if (n->s.ptr[n->i] == '.') {
        if (n->radix != 10) return false;
        n->i++;
        const size_t start = n->i;
        while (n->i < n->s.len && is_ascii_digit((unsigned char)(n->s.ptr[n->i])))
            n->i++;
        if (n->i == start) return false;
        while (n->i < n->s.len && n->s.ptr[n->i] == '#')
            n->i++;
        return scan_exponent(n);
    }
    if (!scan_uinteger(n, &hashes)) return false;
    if (n->i >= n->s.len) return true;
    if (n->s.ptr[n->i] == '/') {
        n->i++;
        const size_t den = n->i;
        bool den_hashes = false;
        if (!scan_uinteger(n, &den_hashes)) return false;
        // An exact zero denominator is no number (`1/0`, `#i1/0` alike).
        bool zero = true;
        for (size_t k = den; k < n->i; k++)
            if (n->s.ptr[k] != '0' && n->s.ptr[k] != '#') zero = false;
        return !zero;
    }
    if (n->radix == 10) {
        if (n->s.ptr[n->i] == '.') {
            n->i++;
            if (hashes) {
                while (n->i < n->s.len && n->s.ptr[n->i] == '#')
                    n->i++;
            } else {
                while (n->i < n->s.len && is_ascii_digit((unsigned char)(n->s.ptr[n->i])))
                    n->i++;
                while (n->i < n->s.len && n->s.ptr[n->i] == '#')
                    n->i++;
            }
        }
        return scan_exponent(n);
    }
    return true;
}

// A signed real; true with n->i past it.
static bool scan_real(NumScan *n, bool *signed_out) {
    bool sign = false;
    if (n->i < n->s.len && (n->s.ptr[n->i] == '+' || n->s.ptr[n->i] == '-')) {
        sign = true;
        n->i++;
    }
    if (signed_out) *signed_out = sign;
    return scan_ureal(n, sign);
}

static bool scan_number_body(NumScan *n) {
    const StrView s = n->s;
    bool have_radix = false;
    while (n->i + 1 < s.len && s.ptr[n->i] == '#') {
        const char c = (char)(tolower((unsigned char)(s.ptr[n->i + 1])));
        if (c == 'b' || c == 'o' || c == 'd' || c == 'x') {
            if (have_radix) return false;
            have_radix = true;
            n->radix = c == 'b' ? 2 : c == 'o' ? 8 : c == 'd' ? 10 : 16;
        } else if (c == 'e' || c == 'i') {
            if (n->exactness) return false;
            n->exactness = c;
        } else {
            return false;
        }
        n->i += 2;
    }
    if (n->i >= s.len) return false;
    // `+i` / `-i`
    if ((s.ptr[n->i] == '+' || s.ptr[n->i] == '-') && n->i + 2 == s.len &&
        (s.ptr[n->i + 1] == 'i' || s.ptr[n->i + 1] == 'I'))
        return true;
    bool sign = false;
    if (!scan_real(n, &sign)) return false;
    if (n->i == s.len) return true;
    const char c = s.ptr[n->i];
    if ((c == 'i' || c == 'I') && n->i + 1 == s.len) return sign; // `+5i`: a pure imaginary needs a sign
    if (c == '@') {
        n->i++;
        bool s2 = false;
        if (!scan_real(n, &s2)) return false;
        return n->i == s.len;
    }
    if (c == '+' || c == '-') {
        n->i++;
        if (n->i + 1 == s.len && (s.ptr[n->i] == 'i' || s.ptr[n->i] == 'I')) return true;
        if (!scan_ureal(n, true)) return false;
        return n->i + 1 == s.len && (s.ptr[n->i] == 'i' || s.ptr[n->i] == 'I');
    }
    return false;
}

static bool scan_number(StrView s, int radix, long *bad_exponent) {
    NumScan n = {0};
    n.s = s;
    n.radix = radix;
    const bool ok = scan_number_body(&n);
    // string->number throws as soon as it meets the exponent, before it
    // looks at the rest of the token: `1e400x` is an error, not a symbol.
    if (bad_exponent) *bad_exponent = n.out_of_range ? n.bad_exponent : 0;
    return ok;
}

bool scheme_is_number(StrView token) {
    return scan_number(token, 10, NULL);
}

bool scheme_number_out_of_range(StrView token, long *exponent) {
    long e = 0;
    scan_number(token, 10, &e);
    if (e == 0) return false;
    if (exponent) *exponent = e;
    return true;
}

typedef struct {
    size_t at;
    int line, col;
} Pos;
typedef ARRAY(size_t) Sizes;
typedef struct {
    StrView s;
    SchemeReadResult *out;
    size_t pos;
    int line, col, gcol;
    Pos start;
    bool fold_case, r6rs_escapes, hungry_eol, square_brackets, curly_infix;
    int neoteric;
    bool latin1;
} Reader;
static StrView character(Reader *r, int c) {
    char ch = (char)c;
    return indexed_keep(&r->out->arena, sv_make(&ch, 1));
}
static StrView decimal(Reader *r, long long n) {
    Str s = str_printf("%lld", n);
    return indexed_take(&r->out->arena, &s);
}
static bool directive_char(int c) {
    return c != SCM_EOF && (c == '-' || isalnum(c) || c >= 0x80);
}
static bool all_digits(StrView tok, size_t from, int radix) {
    if (from >= tok.len) return false;
    for (size_t i = from; i < tok.len; i++)
        if (digit_value((unsigned char)tok.ptr[i], radix) < 0) return false;
    return true;
}
#include <string.h>
#include <stdlib.h>
static StrView write_char(Reader *r, int c);
static int next_non_whitespace(Reader *r);
static Pos prev(Reader *r, int c);
static int read_subexpression(Reader *r, const char *what, int depth);
static int read_expr(Reader *r, int ch, int depth);
static int read_neoteric(Reader *r, int ch, Pos from, int depth);
static int read_expr_star(Reader *r, int ch, Pos from, int depth);
static void out_of_range(Reader *r, Pos from, StrView tok);
static int prefix_node(Reader *r, Pos from, const char *prefix, const char *what, int depth);
static void read_parenthesized(Reader *r, int list, char rdelim, int depth);
static int read_string(Reader *r, Pos from);
static void fixed_hex_escape(Reader *r, Pos esc, int len);
static void hex_escape_r6rs(Reader *r, Pos esc);
static void check_array_elements(Reader *r, int node, int rank, StrView tag);
static void check_dimension(Reader *r, int node, int dim, int rank, StrView tag, Sizes *lengths, StrView *why);
static bool element_fits(Reader *r, const SchemeNode k, StrView tag);
static int read_sharp(Reader *r, Pos from, int depth);
static int hash_proc_prefix(Reader *r, Pos from, const char *prefix, int depth);
static int read_extended_symbol(Reader *r, Pos from);
static void read_all(Reader *r) {
    for (;;) {
        const int ch = next_non_whitespace(r);
        if (ch == SCM_EOF) break;
        int node = read_expr(r, ch, 0);
        if (node == STRAY_CLOSE) continue;
        if (node >= 0) arena_push(&r->out->arena, &r->out->top, node);
    }
    r->out->fold_case = r->fold_case;
}

// -- the port --
static int peek(Reader *r) {
    return r->pos < r->s.len ? (unsigned char)(r->s.ptr[r->pos]) : SCM_EOF;
}
static int peek_at(Reader *r, size_t k) {
    return r->pos + k < r->s.len ? (unsigned char)(r->s.ptr[r->pos + k]) : SCM_EOF;
}
static Pos here(Reader *r) {
    return (Pos){r->pos, r->line, r->col};
}
static int next(Reader *r) {
    if (r->pos >= r->s.len) return SCM_EOF;
    const int c = (unsigned char)(r->s.ptr[r->pos++]);
    if (c == '\n') {
        r->line++;
        r->col = 0;
        r->gcol = 0;
    } else {
        r->col++;
        if (c == '\r')
            r->gcol = 0;
        else if (c == '\t')
            r->gcol = (r->gcol / 8 + 1) * 8;
        else if (r->latin1 || (c & 0xC0) != 0x80)
            r->gcol++; // a UTF-8 continuation byte is part of the character before
    }
    return c;
}

static bool delimiter(Reader *r, int c) {
    switch (c) {
        case '(':
        case ')':
        case ';':
        case '"':
        case ' ':
        case '\r':
        case '\f':
        case '\n':
        case '\t': return true;
        case '[':
        case ']': return r->square_brackets || r->curly_infix;
        case '{':
        case '}': return r->curly_infix;
        default: return false;
    }
}

static SchemeRange range_from(Reader *r, Pos a) {
    return (SchemeRange){a.line, a.col, r->line, r->col};
}

// -- errors --
static void error(Reader *r, Pos from, StrView code, StrView message, bool positioned) {
    SchemeReadError e = {0};
    e.range = range_from(r, from);
    if (e.range.end_line == e.range.line && e.range.end_col == e.range.col) e.range.end_col++;
    if (positioned) {
        e.guile_line = r->line + 1;
        e.guile_col = r->gcol + 1;
    }
    e.code = code;
    e.message = message;
    arena_push(&r->out->arena, &r->out->errors, e);
}

// The rest of a UTF-8 character whose first byte c was just read.
static StrView whole_char(Reader *r, int c) {
    size_t begin = r->pos - 1;
    (void)c;
    if (!r->latin1 && c >= 0xC0)
        while ((peek(r) & 0xC0) == 0x80)
            next(r);
    return sv_sub(r->s, begin, r->pos - begin);
}

static StrView write_whole(Reader *r, int c, StrView whole) {
    if (whole.len > 1) return indexed_concat(&r->out->arena, SV_LIT("#\\"), whole);
    return write_char(r, c);
}

static StrView write_char(Reader *r, int c) {
    switch (c) {
        case SCM_EOF: return SV_LIT("#<eof>");
        case ' ': return SV_LIT("#\\space");
        case '\n': return SV_LIT("#\\newline");
        case '\t': return SV_LIT("#\\tab");
        case '\r': return SV_LIT("#\\return");
        case '\f': return SV_LIT("#\\page");
        case 0: return SV_LIT("#\\nul");
        default: break;
    }
    return indexed_concat(&r->out->arena, SV_LIT("#\\"), character(r, (char)(c)));
}
static StrView display_char(Reader *r, int c) {
    return c == SCM_EOF ? SV_LIT("#<eof>") : character(r, (char)(c));
}

// A string as Guile's `write` prints it (for messages that use ~S).
static StrView write_string(Reader *r, StrView str) {
    Str out = str_from_cstr("\"");
    for (size_t b = 0; b < str.len; b++) {
        char c = str.ptr[b];
        switch (c) {
            case '"': str_append_cstr(&out, "\\\""); break;
            case '\\': str_append_cstr(&out, "\\\\"); break;
            case '\n': str_append_cstr(&out, "\\n"); break;
            case '\t': str_append_cstr(&out, "\\t"); break;
            case '\r': str_append_cstr(&out, "\\r"); break;
            case '\f': str_append_cstr(&out, "\\f"); break;
            case '\0': str_append_cstr(&out, "\\0"); break;
            default: str_push(&out, c);
        }
    }
    return indexed_concat(&r->out->arena, indexed_take(&r->out->arena, &out), SV_LIT("\""));
}

// A symbol as Guile prints it: in `#{...}#` when it would not read back
// as that symbol (it reads as a number, starts with a digit or a prefix
// character, or holds a `#`), brackets and braces as hex escapes.
static StrView display_symbol(Reader *r, StrView name) {
    const unsigned char c0 = (!name.len) ? 0 : (unsigned char)(name.ptr[0]);
    const bool extended = (!name.len) || scheme_is_number(name) || sv_eq_cstr(name, ".") || is_ascii_digit(c0) ||
                          strchr("'`,\";#", c0) || sv_find_char(name, '#', 0) != SV_NPOS;
    if (!extended) return name;
    Str out = str_from_cstr("#{");
    for (size_t b = 0; b < name.len; b++) {
        char c = name.ptr[b];
        if (c == '{')
            str_append_cstr(&out, "\\x7b;");
        else if (c == '}')
            str_append_cstr(&out, "\\x7d;");
        else if (c == '[')
            str_append_cstr(&out, "\\x5b;");
        else if (c == ']')
            str_append_cstr(&out, "\\x5d;");
        else
            str_push(&out, c);
    }
    return indexed_concat(&r->out->arena, indexed_take(&r->out->arena, &out), SV_LIT("}#"));
}

// A datum as Guile's `display` prints it (for messages that use ~a);
// atoms as written, which is what display prints for all but numbers
// in another radix.
static StrView display(Reader *r, int node) {
    if (node < 0) return SV_LIT("");
    const SchemeNode n = r->out->nodes.items[(size_t)node];
    switch (n.kind) {
        case SCM_LIST:
        case SCM_VECTOR:
        case SCM_BYTEVECTOR: {
            Str out = str_from(n.kind == SCM_LIST ? SV_LIT("(") : n.text);
            for (size_t i = 0; i < n.kids.len; i++) {
                if (i) str_append_cstr(&out, n.dotted && i + 1 == n.kids.len ? " . " : " ");
                str_append(&out, display(r, n.kids.items[i]));
            }
            return indexed_concat(&r->out->arena, indexed_take(&r->out->arena, &out), SV_LIT(")"));
        }
        case SCM_PREFIX: {
            static const char *const kNames[][2] = {{"'", "quote"},
                                                    {"`", "quasiquote"},
                                                    {",", "unquote"},
                                                    {",@", "unquote-splicing"},
                                                    {"#'", "syntax"},
                                                    {"#`", "quasisyntax"},
                                                    {"#,", "unsyntax"},
                                                    {"#,@", "unsyntax-splicing"},
                                                    {"#~", "gexp"},
                                                    {"#$", "ungexp"},
                                                    {"#$@", "ungexp-splicing"},
                                                    {"#+", "ungexp-native"},
                                                    {"#+@", "ungexp-native-splicing"}};
            StrView name = n.text;
            for (size_t j = 0; j < sizeof(kNames) / sizeof(*kNames); j++)
                if (sv_eq_cstr(n.text, kNames[j][0])) name = sv_from_cstr(kNames[j][1]);
            return indexed_concat(
                &r->out->arena, SV_LIT("("), name,
                ((!n.kids.len) ? SV_LIT("") : indexed_concat(&r->out->arena, SV_LIT(" "), display(r, n.kids.items[0]))),
                SV_LIT(")"));
        }
        case SCM_STRING: {
            // display drops the quotes; escapes are rare in these messages.
            return n.text.len >= 2 ? sv_sub(n.text, 1, n.text.len - 2) : n.text;
        }
        case SCM_SYMBOL: return display_symbol(r, n.name);
        default: return n.text;
    }
}

static int new_node(Reader *r, SchemeNodeKind kind, Pos from, StrView text) {
    SchemeNode n = {.parent = -1, .open = '(', .closed = true};
    n.kind = kind;
    n.range = range_from(r, from);
    n.text = text;
    arena_push(&r->out->arena, &r->out->nodes, n);
    return (int)r->out->nodes.len - 1;
}
static void adopt(Reader *r, int parent, int kid) {
    if (kid < 0) return;
    r->out->nodes.items[(size_t)kid].parent = parent;
    arena_push(&r->out->arena, &r->out->nodes.items[(size_t)parent].kids, kid);
}
static void finish(Reader *r, int node) {
    SchemeRange *range = &r->out->nodes.items[node].range;
    range->end_line = r->line;
    range->end_col = r->col;
}

// -- comments and whitespace --
static void comment(Reader *r, SchemeCommentKind kind, Pos from, int datum) {
    SchemeComment c;
    c.kind = kind;
    c.range = range_from(r, from);
    c.datum = datum;
    arena_push(&r->out->arena, &r->out->comments, c);
}

// After `;`: to the end of the line. Returns the character after the newline.
static int skip_eol_comment(Reader *r, Pos from) {
    for (;;) {
        if (peek(r) == '\n' || peek(r) == SCM_EOF) {
            comment(r, SCM_COMMENT_LINE, from, -1);
            next(r);
            return next(r);
        }
        next(r);
    }
}

static size_t line_start(Reader *r, size_t at) {
    while (at > 0 && r->s.ptr[at - 1] != '\n')
        at--;
    return at;
}

// After `#|`: up to the matching `|#`, nesting.
static bool skip_block_comment(Reader *r, Pos from) {
    int depth = 1;
    for (;;) {
        const int c = next(r);
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unterminated-comment"), SV_LIT("unterminated `#| ... |#' comment"), true);
            return false;
        }
        if (c == '|' && peek(r) == '#') {
            next(r);
            if (--depth == 0) return true;
        } else if (c == '#' && peek(r) == '|') {
            next(r);
            depth++;
        }
    }
}

// After `#!`: a directive or a comment to `!#`. Returns the character after it.
static int process_shebang(Reader *r, Pos from) {

    size_t begin = r->pos;
    if (directive_char(peek(r))) {
        while (directive_char(peek(r)))
            next(r);
    }
    StrView sym = sv_sub(r->s, begin, r->pos - begin);
    bool known = true;
    if (sv_eq_cstr(sym, "r6rs")) {
        r->fold_case = false;
        r->r6rs_escapes = true;
        r->square_brackets = true;
        r->hungry_eol = true;
        r->out->r6rs = true;
    } else if (sv_eq_cstr(sym, "fold-case")) {
        r->fold_case = true;
    } else if (sv_eq_cstr(sym, "no-fold-case")) {
        r->fold_case = false;
    } else if (sv_eq_cstr(sym, "curly-infix")) {
        r->curly_infix = true;
    } else if (sv_eq_cstr(sym, "curly-infix-and-bracket-lists")) {
        r->curly_infix = true;
        r->square_brackets = false;
    } else {
        known = false;
    }
    if (known) {
        comment(r, SCM_COMMENT_DIRECTIVE, from, -1);
        return next(r);
    }
    // A SCSH-style block comment, `#! ... !#`.
    int c = next(r);
    for (;;) {
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unterminated-comment"), SV_LIT("unterminated `#! ... !#' comment"), true);
            return SCM_EOF;
        }
        if (c == '!') {
            c = next(r);
            if (c == '#') {
                comment(r, SCM_COMMENT_SHEBANG, from, -1);
                return next(r);
            }
            continue;
        }
        c = next(r);
    }
}

// Guile's next-non-whitespace: skips blanks and every kind of comment;
// r->start is where the returned character begins.
static int next_non_whitespace(Reader *r) {
    Pos at = here(r);
    int c = next(r);
    for (;;) {
        switch (c) {
            case ';':
                c = skip_eol_comment(r, at);
                at = prev(r, c);
                continue;
            case '#': {
                const int p = peek(r);
                if (p == '!') {
                    next(r);
                    c = process_shebang(r, at);
                    at = prev(r, c);
                    continue;
                }
                if (p == ';') {
                    next(r);
                    const int datum = read_subexpression(r, "#; comment", 0);
                    comment(r, SCM_COMMENT_DATUM, at, datum >= 0 ? datum : -1);
                    at = here(r);
                    c = next(r);
                    continue;
                }
                if (p == '|') {
                    next(r);
                    if (skip_block_comment(r, at)) comment(r, SCM_COMMENT_BLOCK, at, -1);
                    at = here(r);
                    c = next(r);
                    continue;
                }
                r->start = at;
                return c;
            }
            case ' ':
            case '\r':
            case '\f':
            case '\n':
            case '\t':
                at = here(r);
                c = next(r);
                continue;
            default: r->start = at; return c;
        }
    }
}

// The position of the character just returned by Next() (c), for a
// loop that was handed a character rather than reading it.
static Pos prev(Reader *r, int c) {
    if (c == SCM_EOF) return here(r);
    size_t at = r->pos - 1;
    if (c == '\n') return (Pos){at, r->line - 1, (int)(at - line_start(r, at))};
    return (Pos){at, r->line, r->col - 1};
}

// -- tokens --
static StrView read_token(Reader *r) {
    size_t begin = r->pos - 1;
    while (peek(r) != SCM_EOF && !delimiter(r, peek(r)))
        next(r);
    return sv_sub(r->s, begin, r->pos - begin);
}

static StrView fold(Reader *r, StrView s) {
    return r->fold_case ? indexed_lower(&r->out->arena, s) : s;
}

static int symbol(Reader *r, Pos from) {
    StrView tok = read_token(r);
    const int n = new_node(r, SCM_SYMBOL, from, tok);
    r->out->nodes.items[(size_t)n].name = fold(r, tok);
    return n;
}

// -- data --
static int read_subexpression(Reader *r, const char *what, int depth) {
    const int c = next_non_whitespace(r);
    if (c == SCM_EOF) {
        error(r, here(r), SV_LIT("unexpected-eof"),
              indexed_concat(&r->out->arena, SV_LIT("unexpected end of input while reading "), sv_from_cstr(what)),
              true);
        return -1;
    }
    return read_expr(r, c, depth);
}

static int read_expr(Reader *r, int ch, int depth) {
    const Pos from = r->start;
    if (depth > SCHEME_MAX_NESTING) {
        error(r, from, SV_LIT("too-deep"), SV_LIT("nesting too deep"), true);
        // Skip the rest of the input: the tree would not be useful.
        while (next(r) != SCM_EOF) {
        }
        return -1;
    }
    int node = r->neoteric == 0 ? read_expr_star(r, ch, from, depth) : read_neoteric(r, ch, from, depth);
    return node;
}

static int read_neoteric(Reader *r, int ch, Pos from, int depth) {
    int expr = read_expr_star(r, ch, from, depth);
    while (expr >= 0) {
        const int p = peek(r);
        if (p != '(' && p != '[' && p != '{') break;
        next(r);
        const int list = new_node(r, SCM_LIST, from, SV_LIT(""));
        adopt(r, list, expr);
        read_parenthesized(r, list, p == '(' ? ')' : p == '[' ? ']' : '}', depth + 1);
        expr = list;
    }
    return expr;
}

static int read_expr_star(Reader *r, int ch, Pos from, int depth) {
    switch (ch) {
        case '{':
            if (r->curly_infix) {
                r->neoteric++;
                const int list = new_node(r, SCM_LIST, from, SV_LIT(""));
                r->out->nodes.items[(size_t)list].open = '{';
                read_parenthesized(r, list, '}', depth + 1);
                r->neoteric--;
                return list;
            }
            return symbol(r, from);
        case '[':
            if (r->square_brackets || r->curly_infix) {
                const int list = new_node(r, SCM_LIST, from, SV_LIT(""));
                r->out->nodes.items[(size_t)list].open = '[';
                read_parenthesized(r, list, ']', depth + 1);
                return list;
            }
            return symbol(r, from);
        case '(': {
            const int list = new_node(r, SCM_LIST, from, SV_LIT(""));
            read_parenthesized(r, list, ')', depth + 1);
            return list;
        }
        case '"': return read_string(r, from);
        case '\'': return prefix_node(r, from, "'", "quoted expression", depth);
        case '`': return prefix_node(r, from, "`", "quasiquoted expression", depth);
        case ',':
            if (peek(r) == '@') {
                next(r);
                return prefix_node(r, from, ",@", "subexpression of ,@", depth);
            }
            return prefix_node(r, from, ",", "unquoted expression", depth);
        case '#': return read_sharp(r, from, depth);
        case ')': error(r, from, SV_LIT("unexpected-close"), SV_LIT("unexpected \")\""), true); return STRAY_CLOSE;
        case '}':
            if (r->curly_infix) {
                error(r, from, SV_LIT("unexpected-close"), SV_LIT("unexpected \"}\""), true);
                return STRAY_CLOSE;
            }
            return symbol(r, from);
        case ']':
            if (r->square_brackets) {
                error(r, from, SV_LIT("unexpected-close"), SV_LIT("unexpected \"]\""), true);
                return STRAY_CLOSE;
            }
            return symbol(r, from);
        default: break;
    }
    if (is_ascii_digit(ch) || ch == '+' || ch == '-' || ch == '.') {
        StrView tok = read_token(r);
        out_of_range(r, from, tok);
        if (scheme_is_number(tok)) return new_node(r, SCM_NUMBER, from, tok);
        const int n = new_node(r, SCM_SYMBOL, from, tok);
        r->out->nodes.items[(size_t)n].name = fold(r, tok);
        return n;
    }
    return symbol(r, from);
}

static void out_of_range(Reader *r, Pos from, StrView tok) {
    long e = 0;
    if (scheme_number_out_of_range(tok, &e))
        error(r, from, SV_LIT("bad-number"),
              indexed_concat(&r->out->arena, SV_LIT("Value out of range: "), decimal(r, e)), false);
}

static int prefix_node(Reader *r, Pos from, const char *prefix, const char *what, int depth) {
    const int n = new_node(r, SCM_PREFIX, from, sv_from_cstr(prefix));
    const int kid = read_subexpression(r, what, depth + 1);
    if (kid == STRAY_CLOSE) {
        finish(r, n);
        return n;
    }
    adopt(r, n, kid);
    finish(r, n);
    return n;
}

static void read_parenthesized(Reader *r, int list, char rdelim, int depth) {
    const Pos open_at = {0, r->out->nodes.items[(size_t)list].range.line, r->out->nodes.items[(size_t)list].range.col};
    for (;;) {
        const int c = next_non_whitespace(r);
        if (c == SCM_EOF) {
            error(r, here(r), SV_LIT("unbalanced-paren"),
                  indexed_concat(&r->out->arena, SV_LIT("unexpected end of input while searching for: "),
                                 character(r, rdelim)),
                  true);
            r->out->errors.items[r->out->errors.len - 1].range =
                (SchemeRange){open_at.line, open_at.col, open_at.line, open_at.col + 1};
            r->out->nodes.items[(size_t)list].closed = false;
            finish(r, list);
            return;
        }
        if (c == rdelim) {
            finish(r, list);
            return;
        }
        if (c == ')' || ((c == ']') && (r->square_brackets || r->curly_infix)) || (c == '}' && r->curly_infix)) {
            error(r, r->start, SV_LIT("mismatched-paren"),
                  indexed_concat(&r->out->arena, SV_LIT("mismatched close paren: "), character(r, (char)(c))), true);
            finish(r, list); // recovery: let it close this list
            return;
        }
        const bool dot = c == '.' && (peek(r) == SCM_EOF || delimiter(r, peek(r)));
        const int expr = read_expr(r, c, depth);
        if (expr == STRAY_CLOSE) continue;
        if (dot && expr >= 0 && r->out->nodes.items[(size_t)expr].kind == SCM_SYMBOL &&
            sv_eq_cstr(r->out->nodes.items[(size_t)expr].text, ".")) {
            // The dot itself is not a datum: drop its node (the last one made).
            if (expr == (int)r->out->nodes.len - 1) r->out->nodes.len--;
            const int tail = read_subexpression(r, "tail of improper list", depth);
            if (tail == STRAY_CLOSE) {
                finish(r, list);
                return;
            }
            adopt(r, list, tail);
            r->out->nodes.items[(size_t)list].dotted = tail >= 0;
            const int close = next_non_whitespace(r);
            if (close != rdelim) {
                error(r, r->start, SV_LIT("missing-close"),
                      indexed_concat(&r->out->arena, SV_LIT("missing close paren: "), display_char(r, close)), true);
                if (close == SCM_EOF) {
                    r->out->nodes.items[(size_t)list].closed = false;
                    finish(r, list);
                    return;
                }
                // Recovery: read on to the close paren.
                int e = read_expr(r, close, depth);
                for (;;) {
                    if (e >= 0) adopt(r, list, e);
                    const int c2 = next_non_whitespace(r);
                    if (c2 == SCM_EOF || c2 == rdelim || c2 == ')' || c2 == ']' || c2 == '}') break;
                    e = read_expr(r, c2, depth);
                }
            }
            finish(r, list);
            return;
        }
        adopt(r, list, expr);
    }
}

static int read_string(Reader *r, Pos from) {
    for (;;) {
        const int c = next(r);
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unterminated-string"), SV_LIT("unexpected end of input while reading string"), true);
            r->out->errors.items[r->out->errors.len - 1].range =
                (SchemeRange){from.line, from.col, from.line, from.col + 1};
            return new_node(r, SCM_STRING, from, sv_sub(r->s, from.at, r->pos - from.at));
        }
        if (c == '"') break;
        if (c != '\\') continue;
        const Pos esc = prev(r, c);
        const int e = next(r);
        if (e == SCM_EOF) {
            error(r, from, SV_LIT("unterminated-string"), SV_LIT("unexpected end of input while reading string"), true);
            r->out->errors.items[r->out->errors.len - 1].range =
                (SchemeRange){from.line, from.col, from.line, from.col + 1};
            return new_node(r, SCM_STRING, from, sv_sub(r->s, from.at, r->pos - from.at));
        }
        switch (e) {
            case '\n':
                if (r->hungry_eol)
                    while (peek(r) == '\t' || peek(r) == ' ')
                        next(r);
                break;
            case '"':
            case '|':
            case '\\':
            case '(':
            case '0':
            case 'f':
            case 'n':
            case 'r':
            case 't':
            case 'a':
            case 'v':
            case 'b': break;
            case 'x':
                if (r->r6rs_escapes)
                    hex_escape_r6rs(r, esc);
                else
                    fixed_hex_escape(r, esc, 2);
                break;
            case 'u': fixed_hex_escape(r, esc, 4); break;
            case 'U': fixed_hex_escape(r, esc, 6); break;
            default:
                error(r, esc, SV_LIT("bad-escape"),
                      indexed_concat(&r->out->arena, SV_LIT("invalid character in escape sequence: "),
                                     write_whole(r, e, whole_char(r, e))),
                      true);
                break;
        }
    }
    return new_node(r, SCM_STRING, from, sv_sub(r->s, from.at, r->pos - from.at));
}

static void fixed_hex_escape(Reader *r, Pos esc, int len) {
    for (int k = 0; k < len; k++) {
        const int c = next(r);
        if (hex_value(c) >= 0) continue;
        if (c == SCM_EOF)
            error(r, esc, SV_LIT("bad-escape"), SV_LIT("unexpected end of input in character escape sequence"), true);
        else
            error(r, esc, SV_LIT("bad-escape"),
                  indexed_concat(&r->out->arena, SV_LIT("invalid character in escape sequence: "), write_char(r, c)),
                  true);
        if (c == '"') {
            // Recovery: the quote still closes the string.
            r->pos--, r->col--, r->gcol--;
        }
        return;
    }
}

static void hex_escape_r6rs(Reader *r, Pos esc) {
    int c = next(r);
    if (hex_value(c) < 0) {
        if (c == SCM_EOF)
            error(r, esc, SV_LIT("bad-escape"), SV_LIT("unexpected end of input in character escape sequence"), true);
        else
            error(r, esc, SV_LIT("bad-escape"),
                  indexed_concat(&r->out->arena, SV_LIT("invalid character in escape sequence: "), write_char(r, c)),
                  true);
        if (c == '"') r->pos--, r->col--, r->gcol--;
        return;
    }
    for (;;) {
        c = next(r);
        if (hex_value(c) >= 0) continue;
        if (c == ';') return;
        if (c == SCM_EOF)
            error(r, esc, SV_LIT("bad-escape"), SV_LIT("unexpected end of input in character escape sequence"), true);
        else
            error(r, esc, SV_LIT("bad-escape"),
                  indexed_concat(&r->out->arena, SV_LIT("invalid character in escape sequence: "), write_char(r, c)),
                  true);
        if (c == '"') r->pos--, r->col--, r->gcol--;
        return;
    }
}

static size_t utf8_length(Reader *r, StrView s) {
    if (r->latin1) return s.len;
    size_t n = 0;
    for (size_t b = 0; b < s.len; b++)
        if (((unsigned char)(s.ptr[b]) & 0xC0) != 0x80) n++;
    return n;
}

static int read_character(Reader *r, Pos from) {
    const int c = next(r);
    if (c == SCM_EOF) {
        error(r, from, SV_LIT("bad-character"), SV_LIT("unexpected end of input after #\\"), true);
        return new_node(r, SCM_ERROR, from, SV_LIT("#\\"));
    }
    if (delimiter(r, c)) return new_node(r, SCM_CHARACTER, from, sv_sub(r->s, from.at, r->pos - from.at));
    const StrView tok = read_token(r);
    const StrView text = sv_sub(r->s, from.at, r->pos - from.at);
    const size_t len = utf8_length(r, tok);
    if (len == 1) return new_node(r, SCM_CHARACTER, from, text);
    // A dotted circle (U+25CC) keeping a combining character apart.
    if (len == 2 && tok.len >= 3 && sv_ends_with(tok, SV_LIT("\xE2\x97\x8C")))
        return new_node(r, SCM_CHARACTER, from, text);

    if (c >= '0' && c <= '7' && all_digits(tok, 0, 8)) return new_node(r, SCM_CHARACTER, from, text);
    if (c == 'x' && all_digits(tok, 1, 16)) return new_node(r, SCM_CHARACTER, from, text);
    static const char *const kNames[] = {
        "space",  "newline", "nul", "alarm", "backspace", "tab", "linefeed", "vtab", "page", "return", "esc", "delete",
        "escape", "soh",     "stx", "etx",   "eot",       "enq", "ack",      "bel",  "bs",   "ht",     "lf",  "vt",
        "ff",     "cr",      "so",  "si",    "dle",       "dc1", "dc2",      "dc3",  "dc4",  "nak",    "syn", "etb",
        "can",    "em",      "sub", "fs",    "gs",        "rs",  "us",       "sp",   "del",  "null",   "nl",  "np"};
    StrView lower = indexed_lower(&r->out->arena, tok);
    for (size_t b = 0; b < sizeof(kNames) / sizeof(*kNames); b++)
        if (sv_eq_cstr(lower, kNames[b])) return new_node(r, SCM_CHARACTER, from, text);
    error(r, from, SV_LIT("bad-character"), indexed_concat(&r->out->arena, SV_LIT("unknown character name "), tok),
          true);
    return new_node(r, SCM_CHARACTER, from, text);
}

// Guile's maybe-read-boolean-tail: all of the tail, case-insensitively, or none of it.
static void boolean_tail(Reader *r, const char *tail) {
    size_t k = 0;
    while (tail[k] && peek_at(r, k) != SCM_EOF && tolower(peek_at(r, k)) == tail[k])
        k++;
    if (tail[k] == 0)
        for (size_t i = 0; i < k; i++)
            next(r);
}

// #s8( #u8( #f64( #2( #@1( ...: Guile's read-array, for its errors.
static int read_decimal(Reader *r, int c, long alt, long *value) {
    long sign = 1;
    if (c == '-') {
        sign = -1;
        c = next(r);
    }
    bool any = false;
    long res = 0;
    while (is_ascii_digit(c)) {
        any = true;
        if (res < 100000000) res = res * 10 + (c - '0');
        c = next(r);
    }
    *value = any ? res * sign : alt;
    return c;
}
static int read_array(Reader *r, Pos from, int ch, int depth) {
    long rank = 1;
    int c = read_decimal(r, ch, 1, &rank);
    if (rank < 0) {
        error(r, from, SV_LIT("bad-array"), SV_LIT("array rank must be non-negative"), true);
        return new_node(r, SCM_ERROR, from, SV_LIT("#"));
    }
    if (c == SCM_EOF) {
        error(r, from, SV_LIT("unexpected-eof"), SV_LIT("unexpected end of input while reading array"), true);
        return new_node(r, SCM_ERROR, from, SV_LIT("#"));
    }
    size_t tag_start = r->pos - 1;
    while (c != '(' && c != '@' && c != ':') {
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unexpected-eof"), SV_LIT("unexpected end of input while reading array"), true);
            return new_node(r, SCM_ERROR, from, SV_LIT("#"));
        }

        c = next(r);
    }
    StrView tag = indexed_keep(&r->out->arena, sv_sub(r->s, tag_start, r->pos - 1 - tag_start));
    long dims = 0;
    while (c == '@' || c == ':') {
        long lbnd = 0, len = -1;
        if (c == '@') c = read_decimal(r, next(r), 0, &lbnd);
        if (c == ':') {
            c = read_decimal(r, next(r), 0, &len);
            if (len < 0) {
                error(r, from, SV_LIT("bad-array"), SV_LIT("array length must be non-negative"), true);
                return new_node(r, SCM_ERROR, from, SV_LIT("#"));
            }
        }
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unexpected-eof"), SV_LIT("unexpected end of input while reading array"), true);
            return new_node(r, SCM_ERROR, from, SV_LIT("#"));
        }
        dims++;
    }
    if (c != '(') {
        error(r, from, SV_LIT("bad-array"), SV_LIT("missing '(' in vector or array literal"), true);
        return new_node(r, SCM_ERROR, from, SV_LIT("#"));
    }
    const int n = new_node(r, SCM_BYTEVECTOR, from, sv_sub(r->s, from.at, r->pos - from.at));
    read_parenthesized(r, n, ')', depth + 1);
    const size_t elems = r->out->nodes.items[(size_t)n].kids.len;
    if (!r->out->nodes.items[(size_t)n].closed) return n;
    if (rank == 0 && elems == 0)
        error(r, here(r), SV_LIT("bad-array"), SV_LIT("too few elements in array literal, need 1"), true);
    else if (rank == 0 && elems > 1)
        error(r, here(r), SV_LIT("bad-array"), SV_LIT("too many elements in array literal, need 1"), true);
    else if (dims > 0 && dims != rank)
        error(r, here(r), SV_LIT("bad-array"), SV_LIT("the number of shape specifications must match the array rank"),
              true);
    else {
        static const char *const kTags[] = {"",    "vu8", "u8",  "s8",  "u16", "s16", "u32", "s32",
                                            "u64", "s64", "f32", "f64", "c32", "c64", "b",   "a"};
        bool ok = false;
        for (size_t i = 0; i < sizeof(kTags) / sizeof(*kTags); i++)
            ok = ok || sv_eq_cstr(tag, kTags[i]);
        if (!ok)
            error(r, from, SV_LIT("bad-array"),
                  indexed_concat(&r->out->arena, SV_LIT("Wrong type argument in position 1 (expecting array type): "),
                                 tag),
                  false);
        else if (rank > 0)
            check_array_elements(r, n, (int)rank, tag);
    }
    return n;
}

// list->typed-array's checks, which Guile reports without a position:
// a rank-N array's elements nest N lists deep, all of one length per
// dimension, and a typed vector's elements are numbers of its type.
static void check_array_elements(Reader *r, int node, int rank, StrView tag) {
    Sizes lengths = {0};
    StrView why = {0};
    check_dimension(r, node, 0, rank, tag, &lengths, &why);
    if (!(!why.len)) error(r, here(r), SV_LIT("bad-array"), why, false);
}

static void check_dimension(Reader *r, int node, int dim, int rank, StrView tag, Sizes *lengths, StrView *why) {
    if (why->len) return;
    const SchemeNode n = r->out->nodes.items[(size_t)node];
    if (n.dotted) {
        *why = indexed_concat(&r->out->arena, SV_LIT("Wrong type argument in position 3: "), display(r, node));
        return;
    }
    if ((size_t)dim == lengths->len)
        arena_push(&r->out->arena, lengths, n.kids.len);
    else if (lengths->items[(size_t)dim] != n.kids.len) {
        *why = indexed_concat(&r->out->arena, SV_LIT("too many elements for array dimension "), decimal(r, dim),
                              SV_LIT(", want "), decimal(r, (long long)lengths->items[(size_t)dim]));
        return;
    }
    for (size_t b = 0; b < n.kids.len; b++) {
        int kid = n.kids.items[b];
        const SchemeNode k = r->out->nodes.items[(size_t)kid];
        if (dim + 1 < rank) {
            if (k.kind != SCM_LIST) {
                *why = indexed_concat(&r->out->arena, SV_LIT("Wrong type argument in position 3: "), display(r, kid));
                return;
            }
            check_dimension(r, kid, dim + 1, rank, tag, lengths, why);
            if (why->len) return;
        } else if (!element_fits(r, k, tag)) {
            *why = indexed_concat(&r->out->arena, SV_LIT("Wrong type argument: "), display(r, kid));
            return;
        }
    }
}

// Whether a datum can be an element of a vector with this type tag.
static bool element_fits(Reader *r, const SchemeNode k, StrView tag) {
    if ((!tag.len)) return true;
    if (sv_eq_cstr(tag, "a")) return k.kind == SCM_CHARACTER;
    if (sv_eq_cstr(tag, "b")) return k.kind == SCM_BOOLEAN;
    if (k.kind != SCM_NUMBER) return false;
    if (tag.ptr[0] == 'c') return true;
    StrView t = indexed_lower(&r->out->arena, k.text);
    const bool complex = sv_find_char(t, 'i', 0) != SV_NPOS && sv_find(t, SV_LIT("inf"), 0) == SV_NPOS &&
                         sv_find(t, SV_LIT("#i"), 0) == SV_NPOS;
    if (tag.ptr[0] == 'f') return !complex || t.ptr[t.len - 1] != 'i';
    // An exact integer in range: decimal (or #x/#b/#o/#d) digits, no point or exponent.
    int radix = 10;
    size_t i = 0;
    bool inexact = false;
    while (i + 1 < t.len && t.ptr[i] == '#') {
        const char c = t.ptr[i + 1];
        if (c == 'x')
            radix = 16;
        else if (c == 'b')
            radix = 2;
        else if (c == 'o')
            radix = 8;
        else if (c == 'i')
            inexact = true;
        i += 2;
    }
    if (inexact) return false;
    bool neg = false;
    if (i < t.len && (t.ptr[i] == '+' || t.ptr[i] == '-')) neg = t.ptr[i++] == '-';
    if (i >= t.len) return false;
    double v = 0;
    for (; i < t.len; i++) {
        const int d = digit_value((unsigned char)(t.ptr[i]), radix);
        if (d < 0) return false;
        v = v * radix + d;
    }
    if (neg) v = -v;
    const bool is_signed = tag.ptr[0] == 's';
    const int bits = atoi(tag.ptr + (sv_eq_cstr(tag, "vu8") ? 2 : 1));
    const double span = bits >= 64 ? 1.8446744073709552e19 : (double)(1ULL << bits);
    if (is_signed) return v >= -span / 2 && v < span / 2;
    return v >= 0 && v < span;
}

static int read_sharp(Reader *r, Pos from, int depth) {
    const int ch = next(r);
    if (ch == SCM_EOF) {
        error(r, from, SV_LIT("unexpected-eof"), SV_LIT("unexpected end of input after #"), true);
        return new_node(r, SCM_ERROR, from, SV_LIT("#"));
    }
    switch (ch) {
        // Guix's reader extensions, as (guix gexp) installs them.
        case '~': return hash_proc_prefix(r, from, "#~", depth);
        case '$':
        case '+':
            if (peek(r) == '@') {
                next(r);
                return hash_proc_prefix(r, from, ch == '$' ? "#$@" : "#+@", depth);
            }
            return hash_proc_prefix(r, from, ch == '$' ? "#$" : "#+", depth);
        case '.':
            error(r, from, SV_LIT("read-eval"), SV_LIT("#. read expansion found and read-eval? is #f."), false);
            return new_node(r, SCM_ERROR, from, SV_LIT("#."));
        case '\\': return read_character(r, from);
        case '(': {
            const int v = new_node(r, SCM_VECTOR, from, SV_LIT("#("));
            read_parenthesized(r, v, ')', depth + 1);
            return v;
        }
        case 's':
        case 'u':
        case 'c': return read_array(r, from, ch, depth);
        case 'f':
            if (peek(r) == '3' || peek(r) == '6') return read_array(r, from, 'f', depth);
            boolean_tail(r, "alse");
            return new_node(r, SCM_BOOLEAN, from, sv_sub(r->s, from.at, r->pos - from.at));
        case 'v': {
            const char *want = "u8(";
            for (int k = 0; k < 3; k++) {
                const int c = next(r);
                if (c != want[k]) {
                    error(r, from, SV_LIT("bad-bytevector"), SV_LIT("invalid bytevector prefix"), true);
                    return new_node(r, SCM_ERROR, from, sv_sub(r->s, from.at, r->pos - from.at));
                }
            }
            const int n = new_node(r, SCM_BYTEVECTOR, from, SV_LIT("#vu8("));
            read_parenthesized(r, n, ')', depth + 1);
            if (r->out->nodes.items[(size_t)n].closed) check_array_elements(r, n, 1, SV_LIT("vu8"));
            return n;
        }
        case '*': {
            while (peek(r) == '0' || peek(r) == '1')
                next(r);
            return new_node(r, SCM_BIT_VECTOR, from, sv_sub(r->s, from.at, r->pos - from.at));
        }
        case 't':
        case 'T':
            boolean_tail(r, "rue");
            return new_node(r, SCM_BOOLEAN, from, sv_sub(r->s, from.at, r->pos - from.at));
        case 'F':
            boolean_tail(r, "alse");
            return new_node(r, SCM_BOOLEAN, from, sv_sub(r->s, from.at, r->pos - from.at));
        case ':': {
            const int sym = read_subexpression(r, "keyword", depth + 1);
            if (sym == STRAY_CLOSE) return STRAY_CLOSE;
            if (sym < 0) return new_node(r, SCM_ERROR, from, SV_LIT("#:"));
            const SchemeNode sn = r->out->nodes.items[(size_t)sym];
            if (sn.kind != SCM_SYMBOL) {
                error(r, from, SV_LIT("bad-keyword"),
                      indexed_concat(&r->out->arena, SV_LIT("keyword prefix #: not followed by a symbol: "),
                                     display(r, sym)),
                      true);
                return sym;
            }
            // The keyword replaces the symbol node.
            SchemeNode *k = &r->out->nodes.items[(size_t)sym];
            k->kind = SCM_KEYWORD;
            k->range.line = from.line;
            k->range.col = from.col;
            k->text = sv_sub(r->s, from.at, r->pos - from.at);
            return sym;
        }
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
        case '@': return read_array(r, from, ch, depth);
        case 'i':
        case 'e':
        case 'b':
        case 'B':
        case 'o':
        case 'O':
        case 'd':
        case 'D':
        case 'x':
        case 'X':
        case 'I':
        case 'E': {
            const StrView tok = indexed_concat(&r->out->arena, SV_LIT("#"), read_token(r));
            long e = 0;
            if (scheme_number_out_of_range(tok, &e))
                out_of_range(r, from, tok);
            else if (!scheme_is_number(tok))
                error(r, from, SV_LIT("bad-number"),
                      indexed_concat(&r->out->arena, SV_LIT("unknown # object: "), write_string(r, tok)), true);
            return new_node(r, SCM_NUMBER, from, tok);
        }
        case '{': return read_extended_symbol(r, from);
        case '\'': return prefix_node(r, from, "#'", "syntax expression", depth);
        case '`': return prefix_node(r, from, "#`", "quasisyntax expression", depth);
        case ',':
            if (peek(r) == '@') {
                next(r);
                return prefix_node(r, from, "#,@", "unsyntax-splicing expression", depth);
            }
            return prefix_node(r, from, "#,", "unsyntax expression", depth);
        case 'n': {
            const StrView tok = fold(r, read_token(r));
            if (!sv_eq_cstr(tok, "nil"))
                error(r, from, SV_LIT("bad-nil"),
                      indexed_concat(&r->out->arena, SV_LIT("unexpected input while reading #nil: "),
                                     display_symbol(r, tok)),
                      true);
            return new_node(r, SCM_NIL, from, sv_sub(r->s, from.at, r->pos - from.at));
        }
        default: break;
    }
    size_t unknown_start = r->pos - 2;

    if (!r->latin1 && ch >= 0xC0) // the whole character, not its first byte
        while ((peek(r) & 0xC0) == 0x80)
            next(r);
    error(r, from, SV_LIT("unknown-dispatch"),
          indexed_concat(&r->out->arena, SV_LIT("Unknown # object: "),
                         write_string(r, sv_sub(r->s, unknown_start, r->pos - unknown_start))),
          true);
    // Recovery: the rest of the token goes with it.
    while (peek(r) != SCM_EOF && !delimiter(r, peek(r)))
        next(r);
    return new_node(r, SCM_ERROR, from, sv_sub(r->s, from.at, r->pos - from.at));
}

// A reader extension: the datum after it is read by a fresh top-level
// `read`, which returns the end-of-file object (no error) at the end.
static int hash_proc_prefix(Reader *r, Pos from, const char *prefix, int depth) {
    const int n = new_node(r, SCM_PREFIX, from, sv_from_cstr(prefix));
    const int c = next_non_whitespace(r);
    if (c == SCM_EOF) {
        finish(r, n);
        return n;
    }
    const int kid = read_expr(r, c, depth + 1);
    if (kid >= 0) adopt(r, n, kid);
    finish(r, n);
    return n;
}

static int read_extended_symbol(Reader *r, Pos from) {
    Str name = {0};
    bool saw_brace = false;
    for (;;) {
        int c = next(r);
        if (c == SCM_EOF) {
            error(r, from, SV_LIT("unterminated-symbol"), SV_LIT("end of input while reading symbol"), true);
            break;
        }
        if (saw_brace) {
            if (c == '#') break;
            str_push(&name, '}');
            saw_brace = false;
        }
        if (c == '}') {
            saw_brace = true;
            continue;
        }
        if (c == '\\') {
            c = next(r);
            if (c == SCM_EOF) {
                error(r, from, SV_LIT("unterminated-symbol"), SV_LIT("end of input while reading symbol"), true);
                break;
            }
            if (c == 'x') {
                hex_escape_r6rs(r, from);
                continue;
            }
        }
        str_push(&name, (char)c);
    }
    const int n = new_node(r, SCM_SYMBOL, from, sv_sub(r->s, from.at, r->pos - from.at));
    r->out->nodes.items[(size_t)n].name = indexed_take(&r->out->arena, &name);
    return n;
}
bool scheme_range_contains(SchemeRange r, int line, int col) {
    return line >= r.line && line <= r.end_line && (line != r.line || col >= r.col) &&
           (line != r.end_line || col <= r.end_col);
}
const SchemeNode *scheme_at(const SchemeReadResult *result, int index) {
    static const SchemeNode empty = {.parent = -1, .open = '(', .closed = true};
    return index < 0 || (size_t)index >= result->nodes.len ? &empty : &result->nodes.items[index];
}
SchemeReadResult scheme_read(StrView text) {
    SchemeReadResult out = {0};
    Reader r = {.out = &out, .s = indexed_keep(&out.arena, text), .square_brackets = true};
    // Guile counts one character per byte for files declaring Latin-1.
    StrView head = sv_sub(r.s, 0, 1000);
    size_t at = sv_find(head, SV_LIT("coding:"), 0);
    if (at != SV_NPOS) {
        size_t i = at + 7;
        while (i < head.len && (head.ptr[i] == ' ' || head.ptr[i] == '\t'))
            i++;
        r.latin1 = starts_with_ci(head, i, "iso-8859") || starts_with_ci(head, i, "latin") ||
                   starts_with_ci(head, i, "iso8859");
    }
    read_all(&r);
    return out;
}
void scheme_read_free(SchemeReadResult *result) {
    arena_free(&result->arena);
    *result = (SchemeReadResult){0};
}
