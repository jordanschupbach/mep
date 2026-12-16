#include "scheme_format.h"
#include "indexed_lsp_text.h"
#include <limits.h>
#include <string.h>
// Two halves, the same two as lisp_format.c's. The whitespace rules work
// on the gaps between the tokens Guile's reader sees (Lex). The
// indentation is Emacs's, ported function by function from lisp-mode.el
// (`lisp-indent-region', `lisp-indent-calc-next', `calculate-lisp-indent',
// `lisp-indent-specform', `lisp-indent-defform') and scheme.el
// (`scheme-indent-function', `scheme-let-indent', the syntax table and the
// `#;' datum comments its syntax-propertize function marks) over a small
// model of the Emacs primitives they use -- `parse-partial-sexp',
// `forward-sexp', `current-column' -- so that the corners come out the way
// Emacs's do. The engine is lisp_format.c's with scheme-mode's syntax
// table and indent function in place of lisp-mode's and cl-indent's.
// Comments name the Emacs function each piece stands for.

typedef enum { TK_OPEN, TK_CLOSE, TK_ATOM, TK_STRING, TK_PREFIX, TK_COMMENT, TK_BLOCK } TK;
typedef struct {
    size_t a, b;
    TK k;
} Tok;
typedef ARRAY(Tok) Tokens;
typedef struct {
    size_t at;
    char close;
} Opening;
typedef struct {
    Tokens toks;
    ARRAY(Opening) opens;
    const char *error;
    int error_line;
} Lexed;
static size_t minimum(size_t x, size_t y) {
    return x < y ? x : y;
}
static size_t maximum(size_t x, size_t y) {
    return x > y ? x : y;
}
static size_t last_kept(StrView s, const char *set) {
    size_t n = s.len;
    while (n && s.ptr[n - 1] && strchr(set, s.ptr[n - 1]))
        n--;
    return n ? n - 1 : SV_NPOS;
}
static size_t first_kept(StrView s, const char *set) {
    for (size_t i = 0; i < s.len; i++)
        if (!s.ptr[i] || !strchr(set, s.ptr[i])) return i;
    return SV_NPOS;
}
static bool is_white(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

// Guile's delimiters (read.scm's `delimiter?', square brackets on).
static bool is_delimiter(char c) {
    return is_white(c) || c == '(' || c == ')' || c == '[' || c == ']' || c == '"' || c == ';';
}

static int line_at(StrView s, size_t off) {
    int line = 1;
    for (size_t i = 0; i < s.len && i < off; i++)
        if (s.ptr[i] == '\n') line++;
    return line;
}
static size_t utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 6) return 2;
    if ((c >> 4) == 14) return 3;
    if ((c >> 3) == 30) return 4;
    return 1;
}

/** @brief The bytes of the character at `k`: a whole UTF-8 sequence, or one byte when it is not one. */
static size_t char_len(StrView s, size_t k) {
    const size_t len = utf8_len((unsigned char)(s.ptr[k]));
    for (size_t j = 1; j < len; j++) {
        if (k + j >= s.len || ((unsigned char)(s.ptr[k + j]) & 0xC0) != 0x80) return 1;
    }
    return len;
}

/** @brief Where the string whose body starts at `k` ends: its closing `close`, or the size when unclosed. */
static size_t string_end(StrView s, size_t k, char close) {
    while (k < s.len && s.ptr[k] != close)
        k += s.ptr[k] == '\\' ? 2 : 1;
    return minimum(k, s.len);
}

// The `#!' words that are reader directives rather than the start of a
// `#! ... !#' comment. `#!eof' ends the file: what follows is not read.
static bool is_directive_word(StrView word) {
    static const char *const kWords[] = {
        "r6rs", "fold-case", "no-fold-case", "curly-infix", "curly-infix-and-bracket-lists", "eof"};
    for (size_t j = 0; j < sizeof(kWords) / sizeof(*kWords); j++)
        if (sv_eq_cstr(word, kWords[j])) return true;
    return false;
}

static bool is_directive(StrView s, size_t i, size_t *end) {
    size_t e = i + 2;
    while (e < s.len && !is_delimiter(s.ptr[e]))
        e++;
    if (!is_directive_word(sv_sub(s, i + 2, e - i - 2))) return false;
    *end = e;
    return true;
}

static void push_token(Arena *a, Lexed *r, size_t start, size_t end, TK kind) {
    arena_push(a, &r->toks, ((Tok){start, end, kind}));
}
static void push_open(Arena *a, Lexed *r, size_t start, size_t end, char close) {
    arena_push(a, &r->opens, ((Opening){start, close}));
    push_token(a, r, start, end, TK_OPEN);
}
static size_t atom_end(StrView s, size_t k) {
    while (k < s.len && !is_delimiter(s.ptr[k]))
        k++;
    return k;
}
/**
 * @brief Splits Scheme source into the tokens Guile's reader sees; fails on what cannot be balanced.
 * Strings, comments, `#\' characters and `#{...}#' symbols are single tokens, so the whitespace rules
 * never reach inside them.
 */

static Lexed lex(Arena *a, StrView s) {
    Lexed r = {0};
    const size_t n = s.len;
    size_t i = 0;
    while (i < n) {
        const char c = s.ptr[i];
        if (is_white(c)) {
            i++;
        } else if (c == ';') {
            size_t e = sv_find_char(s, '\n', i);
            if (e == SV_NPOS) e = n;
            push_token(a, &r, i, e, TK_COMMENT);
            i = e;
        } else if (c == '"' || c == '|') {
            // A string, or an R7RS `|...|' symbol (a string to Emacs too).
            const size_t k = string_end(s, i + 1, c);
            if (k >= n) {
                r.error = "unterminated string";
                r.error_line = line_at(s, i);
                return r;
            }
            push_token(a, &r, i, k + 1, TK_STRING);
            i = k + 1;
        } else if (c == '(' || c == '[') {
            push_open(a, &r, i, i + 1, c == '(' ? ')' : ']');
            i++;
        } else if (c == ')' || c == ']') {
            if (!r.opens.len) {
                r.error = "unexpected close paren";
                r.error_line = line_at(s, i);
                return r;
            }
            if (r.opens.items[r.opens.len - 1].close != c) {
                r.error = "mismatched close paren";
                r.error_line = line_at(s, i);
                return r;
            }
            r.opens.len--;
            push_token(a, &r, i, i + 1, TK_CLOSE);
            i++;
        } else if (c == '\'' || c == '`') {
            push_token(a, &r, i, i + 1, TK_PREFIX);
            i++;
        } else if (c == ',') {
            const size_t e = i + 1 < n && s.ptr[i + 1] == '@' ? i + 2 : i + 1;
            push_token(a, &r, i, e, TK_PREFIX);
            i = e;
        } else if (c == '#' && i + 1 < n) {
            const char d = s.ptr[i + 1];
            if (d == '|') {
                int depth = 1;
                size_t k = i + 2;
                while (k < n) {
                    if (s.ptr[k] == '|' && k + 1 < n && s.ptr[k + 1] == '#') {
                        k += 2;
                        if (--depth == 0) break;
                    } else if (s.ptr[k] == '#' && k + 1 < n && s.ptr[k + 1] == '|') {
                        k += 2;
                        depth++;
                    } else {
                        k++;
                    }
                }
                if (depth > 0) {
                    r.error = "unterminated #| comment";
                    r.error_line = line_at(s, i);
                    return r;
                }
                push_token(a, &r, i, k, TK_BLOCK);
                i = k;
            } else if (d == '!') {
                size_t e = 0;
                if (is_directive(s, i, &e)) {
                    if (sv_eq_cstr(sv_sub(s, i, e - i), "#!eof") && !r.opens.len) {
                        // At the top level the rest of the file is not read: one block, its trailing blank
                        // lines left out. (Inside a list it is the end-of-file object.)
                        const size_t last = last_kept(s, " \t\r\n");
                        push_token(a, &r, i, maximum(e, last + 1), TK_BLOCK);
                        i = n;
                        continue;
                    }
                    push_token(a, &r, i, e, TK_ATOM);
                    i = e;
                    continue;
                }
                const size_t k = sv_find(s, SV_LIT("!#"), i + 2);
                if (k == SV_NPOS) {
                    // Chez's `#!chezscheme', `#!eof': a word, not a comment.
                    push_token(a, &r, i, atom_end(s, i + 2), TK_ATOM);
                    i = atom_end(s, i + 2);
                    continue;
                }
                push_token(a, &r, i, k + 2, TK_BLOCK);
                i = k + 2;
            } else if (d == '\\') {
                // A character: one character, then whatever constituents follow (#\space, #\x41).
                size_t k = i + 2;
                if (k >= n) {
                    r.error = "unterminated character";
                    r.error_line = line_at(s, i);
                    return r;
                }
                k = minimum(n, k + char_len(s, k));
                push_token(a, &r, i, atom_end(s, k), TK_ATOM);
                i = atom_end(s, k);
            } else if (d == '{') {
                // Guile's `#{...}#' symbol; Chez's `#{name unique}' gensym ends at the brace.
                const size_t k = sv_find_char(s, '}', i + 2);
                if (k == SV_NPOS) {
                    r.error = "unterminated #{ symbol";
                    r.error_line = line_at(s, i);
                    return r;
                }
                const size_t e = k + 1 < n && s.ptr[k + 1] == '#' ? k + 2 : k + 1;
                push_token(a, &r, i, e, TK_ATOM);
                i = e;
            } else if (d == '[') {
                // Gauche's `#[a-z]' character set: a string to the layout.
                const size_t k = string_end(s, i + 2, ']');
                if (k >= n) {
                    r.error = "unterminated #[ character set";
                    r.error_line = line_at(s, i);
                    return r;
                }
                push_token(a, &r, i, k + 1, TK_STRING);
                i = k + 1;
            } else if (d == ';' || d == '\'' || d == '`' || d == '~') {
                push_token(a, &r, i, i + 2, TK_PREFIX);
                i += 2;
            } else if (d == ',' || d == '$' || d == '+') {
                const size_t e = i + 2 < n && s.ptr[i + 2] == '@' ? i + 3 : i + 2;
                push_token(a, &r, i, e, TK_PREFIX);
                i = e;
            } else if (d == '"' || d == '/') {
                // Gauche's `#"...~(x)"' interpolation and `#/regex/' literal: strings to Emacs.
                const size_t k = string_end(s, i + 2, d);
                if (k >= n) {
                    r.error = "unterminated string";
                    r.error_line = line_at(s, i);
                    return r;
                }
                push_token(a, &r, i, k + 1, TK_STRING);
                i = k + 1;
            } else if (d == '(') {
                push_open(a, &r, i, i + 2, ')');
                i += 2;
            } else {
                // #t, #:key, #x1F, and the array / bytevector openers #vu8( #u8( #f64( #2(.
                size_t k = i + 1;
                while (k < n && !is_delimiter(s.ptr[k]))
                    k++;
                if (k < n && s.ptr[k] == '(') {
                    push_open(a, &r, i, k + 1, ')');
                    i = k + 1;
                } else {
                    push_token(a, &r, i, k, TK_ATOM);
                    i = k;
                }
            }
        } else {
            const size_t e = maximum(atom_end(s, i), i + 1);
            push_token(a, &r, i, e, TK_ATOM);
            i = e;
        }
    }

    if (r.opens.len) {
        r.error = "unclosed paren";
        r.error_line = line_at(s, r.opens.items[0].at);
    }
    return r;
}
/** @brief The last token of the datum starting at token `k` (comments skipped); npos when there is none. */

static size_t datum_last(StrView s, Tokens t, size_t k) {
    // Each nested datum comment consumes one additional datum.
    size_t need = 1;
    for (; k < t.len; k++) {
        Tok tok = t.items[k];
        if (tok.k == TK_COMMENT || tok.k == TK_BLOCK) continue;
        if (tok.k == TK_PREFIX) {
            if (sv_eq_cstr(sv_sub(s, tok.a, tok.b - tok.a), "#;")) need++;
            continue;
        }
        if (tok.k == TK_CLOSE) return SV_NPOS;
        if (tok.k == TK_OPEN) {
            int depth = 1;
            while (depth && ++k < t.len) {
                if (t.items[k].k == TK_OPEN) depth++;
                if (t.items[k].k == TK_CLOSE) depth--;
            }
            if (depth) return SV_NPOS;
        }
        if (--need == 0) return k;
    }
    return SV_NPOS;
}
// Coalesce datum comments in place so layout cannot touch their contents.
static Tokens merge_comments(StrView s, Tokens t) {
    size_t n = 0;
    for (size_t k = 0; k < t.len; k++) {
        Tok tok = t.items[k];
        if (tok.k == TK_PREFIX && sv_eq_cstr(sv_sub(s, tok.a, tok.b - tok.a), "#;")) {
            size_t end = datum_last(s, t, k + 1);
            if (end != SV_NPOS) {
                tok.k = TK_BLOCK;
                tok.b = t.items[end].b;
                k = end;
            }
        }
        t.items[n++] = tok;
    }
    t.len = n;
    return t;
}
static StrView rstrip_blanks(StrView s) {
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t'))
        s.len--;
    return s;
}
/**
 * @brief A multi-line `#!...!#' comment: its lines lose their trailing blanks, as a `;' comment's do
 * (and as Emacs, which reads it as code, strips them).
 */
static bool is_bang_block(Tok t, StrView text) {
    return t.k == TK_BLOCK && sv_eq_cstr(sv_sub(text, 0, 2), "#!") && sv_find_char(text, '\n', 0) != SV_NPOS;
}

static StrView fix_lines(Arena *a, StrView gap) {
    Str out = {0};
    int blanks = 0;
    size_t p = 0;
    for (;;) {
        size_t nl = sv_find_char(gap, '\n', p);
        if (nl == SV_NPOS) {
            str_append(&out, sv_sub(gap, p, SV_NPOS));
            break;
        }
        StrView line = rstrip_blanks(sv_sub(gap, p, nl - p));
        if (line.len)
            blanks = 0;
        else if (p && ++blanks > 2) {
            p = nl + 1;
            continue;
        }
        str_append(&out, line);
        str_push(&out, '\n');
        p = nl + 1;
    }
    return indexed_take(a, &out);
}
static StrView token_text(Arena *a, StrView s, Tok t) {
    StrView v = sv_sub(s, t.a, t.b - t.a);
    if (t.k == TK_COMMENT) return rstrip_blanks(v);
    return is_bang_block(t, v) ? fix_lines(a, v) : v;
}
static bool same_tokens(Arena *a, StrView src, Tokens before, StrView out, Tokens after) {
    if (before.len != after.len) return false;
    for (size_t k = 0; k < before.len; k++) {
        Tok x = before.items[k], y = after.items[k];
        if (x.k != y.k || !sv_eq(token_text(a, src, x), token_text(a, out, y))) return false;
    }
    return true;
}
/** @brief Whether the close parens starting at token `k` are followed on their line by a `;` comment. */
static bool closers_carry_comment(StrView s, Tokens t, size_t k) {
    while (k + 1 < t.len && t.items[k + 1].k == TK_CLOSE && sv_find_char(s, '\n', t.items[k].b) >= t.items[k + 1].a)
        k++;
    return k + 1 < t.len && t.items[k + 1].k == TK_COMMENT && sv_find_char(s, '\n', t.items[k].b) >= t.items[k + 1].a;
}

/** @brief The whitespace rules, on the gaps between tokens. */
static Str fix_gaps(Arena *a, StrView s, Tokens t) {
    Str out = {0};
    str_reserve(&out, s.len);
    if (!t.len) return out;
    {
        StrView lead = sv_sub(s, 0, t.items[0].a);
        str_append(&out, sv_find_char(lead, '\n', 0) == SV_NPOS ? (lead) : fix_lines(a, lead));
    }
    for (size_t k = 0; k < t.len; k++) {
        str_append(&out, token_text(a, s, t.items[k]));
        if (k + 1 == t.len) {
            // The end: blank lines and blanks go, a form feed stays.
            StrView tail = sv_sub(s, t.items[k].b, s.len - t.items[k].b);
            StrView kept = sv_find_char(tail, '\n', 0) == SV_NPOS ? (tail) : fix_lines(a, tail);
            while (kept.len &&
                   (kept.ptr[kept.len - 1] == ' ' || kept.ptr[kept.len - 1] == '\t' || kept.ptr[kept.len - 1] == '\n'))
                kept.len--;
            str_append(&out, kept);
            break;
        }
        StrView gap = sv_sub(s, t.items[k].b, t.items[k + 1].a - t.items[k].b);
        const bool lines = sv_find_char(gap, '\n', 0) != SV_NPOS;
        if (t.items[k + 1].k == TK_CLOSE && t.items[k].k != TK_COMMENT &&
            !(lines && closers_carry_comment(s, t, k + 1))) {
            // `foo )' and a lone `)': the blanks and newlines go (a carriage return stays).
            const size_t keep = last_kept(gap, " \t\n");
            if (keep != SV_NPOS) {
                const StrView head = sv_sub(gap, 0, keep + 1);
                str_append(&out, sv_find_char(head, '\n', 0) == SV_NPOS ? (head) : fix_lines(a, head));
            }
            continue;
        }
        if (t.items[k].k == TK_OPEN && !lines && t.items[k + 1].k != TK_COMMENT) {
            // `( foo': the blanks after the paren go.
            const size_t keep = first_kept(gap, " \t");
            if (keep != SV_NPOS) str_append(&out, (sv_sub(gap, keep, SV_NPOS)));
            continue;
        }
        str_append(&out, lines ? fix_lines(a, gap) : (gap));
    }
    str_push(&out, '\n');
    return out;
}

// ============================================================================ indentation specs

// A `scheme-indent-function' property: `defun', a count of distinguished
// arguments (`lisp-indent-specform'), or `scheme-let-indent'.

typedef struct {
    enum { METHOD_NONE, METHOD_DEFUN, METHOD_SPEC, METHOD_LET } kind;
    int count;
} Method;
static Method base_method(StrView name) {
    static const struct {
        const char *name;
        Method method;
    } table[] = {{"access-components", {METHOD_SPEC, 1}},
                 {"and-let*", {METHOD_SPEC, 1}},
                 {"assignment-components", {METHOD_SPEC, 1}},
                 {"begin", {METHOD_SPEC, 0}},
                 {"call-with-input-file", {METHOD_SPEC, 1}},
                 {"call-with-output-file", {METHOD_SPEC, 1}},
                 {"call-with-port", {METHOD_SPEC, 1}},
                 {"call-with-values", {METHOD_SPEC, 1}},
                 {"case", {METHOD_SPEC, 1}},
                 {"combination-components", {METHOD_SPEC, 1}},
                 {"comment-components", {METHOD_SPEC, 1}},
                 {"conditional-components", {METHOD_SPEC, 1}},
                 {"declaration-components", {METHOD_SPEC, 1}},
                 {"define-library", {METHOD_SPEC, 1}},
                 {"define-record-type", {METHOD_SPEC, 1}},
                 {"define-values", {METHOD_SPEC, 1}},
                 {"definition-components", {METHOD_SPEC, 1}},
                 {"delay", {METHOD_SPEC, 0}},
                 {"delay-components", {METHOD_SPEC, 1}},
                 {"disjunction-components", {METHOD_SPEC, 1}},
                 {"do", {METHOD_SPEC, 2}},
                 {"dynamic-wind", {METHOD_SPEC, 3}},
                 {"element", {METHOD_SPEC, 1}},
                 {"eval-when", {METHOD_SPEC, 1}},
                 {"fluid-let", {METHOD_SPEC, 1}},
                 {"in-package", {METHOD_SPEC, 1}},
                 {"in-package-components", {METHOD_SPEC, 1}},
                 {"lambda", {METHOD_SPEC, 1}},
                 {"lambda-components", {METHOD_SPEC, 1}},
                 {"lambda-components*", {METHOD_SPEC, 1}},
                 {"lambda-components**", {METHOD_SPEC, 1}},
                 {"let", {METHOD_LET, 0}},
                 {"let*", {METHOD_SPEC, 1}},
                 {"let*-values", {METHOD_SPEC, 1}},
                 {"let-syntax", {METHOD_SPEC, 1}},
                 {"let-values", {METHOD_SPEC, 1}},
                 {"letrec", {METHOD_SPEC, 1}},
                 {"letrec*", {METHOD_SPEC, 1}},
                 {"letrec-syntax", {METHOD_SPEC, 1}},
                 {"library", {METHOD_SPEC, 1}},
                 {"list-search-negative", {METHOD_SPEC, 1}},
                 {"list-search-positive", {METHOD_SPEC, 1}},
                 {"list-transform-negative", {METHOD_SPEC, 1}},
                 {"list-transform-positive", {METHOD_SPEC, 1}},
                 {"local-declare", {METHOD_SPEC, 1}},
                 {"macro", {METHOD_SPEC, 1}},
                 {"make", {METHOD_SPEC, 1}},
                 {"make-environment", {METHOD_SPEC, 0}},
                 {"match", {METHOD_SPEC, 1}},
                 {"match-lambda", {METHOD_SPEC, 0}},
                 {"match-lambda*", {METHOD_SPEC, 0}},
                 {"match-let", {METHOD_LET, 0}},
                 {"match-let*", {METHOD_SPEC, 1}},
                 {"match-letrec", {METHOD_SPEC, 1}},
                 {"mode", {METHOD_SPEC, 1}},
                 {"named-lambda", {METHOD_SPEC, 1}},
                 {"open-block-components", {METHOD_SPEC, 1}},
                 {"parameterize", {METHOD_SPEC, 1}},
                 {"pathname-components", {METHOD_SPEC, 1}},
                 {"procedure-components", {METHOD_SPEC, 1}},
                 {"receive", {METHOD_SPEC, 2}},
                 {"root", {METHOD_SPEC, 1}},
                 {"sequence", {METHOD_SPEC, 0}},
                 {"sequence-components", {METHOD_SPEC, 1}},
                 {"style", {METHOD_SPEC, 1}},
                 {"syntax-case", {METHOD_SPEC, 2}},
                 {"syntax-rules", {METHOD_DEFUN, 0}},
                 {"syntax-table-define", {METHOD_SPEC, 2}},
                 {"unassigned?-components", {METHOD_SPEC, 1}},
                 {"unbound?-components", {METHOD_SPEC, 1}},
                 {"unless", {METHOD_SPEC, 1}},
                 {"using-syntax", {METHOD_SPEC, 1}},
                 {"variable-components", {METHOD_SPEC, 1}},
                 {"when", {METHOD_SPEC, 1}},
                 {"with-input-from-file", {METHOD_SPEC, 1}},
                 {"with-input-from-port", {METHOD_SPEC, 1}},
                 {"with-input-from-string", {METHOD_SPEC, 1}},
                 {"with-mode", {METHOD_SPEC, 1}},
                 {"with-output-to-file", {METHOD_SPEC, 1}},
                 {"with-output-to-port", {METHOD_SPEC, 1}},
                 {"with-output-to-string", {METHOD_SPEC, 0}},
                 {"with-syntax", {METHOD_SPEC, 1}},
                 {"with-values", {METHOD_SPEC, 1}},
                 {"\xce"
                  "\xbb"
                  "",
                  {METHOD_SPEC, 1}}};

    for (size_t i = 0; i < sizeof(table) / sizeof(*table); i++)
        if (sv_eq_cstr(name, table[i].name)) return table[i].method;
    return (Method){0};
}
static Method lookup_method(SchemeFormatOptions opts, StrView name) {
    for (size_t i = opts.count; i > 0; i--) {
        SchemeIndentRule rule = opts.rules[i - 1];
        if (!sv_eq(rule.name, name)) continue;
        StrView spec = rule.spec;
        if (!spec.len) return (Method){0};
        if (sv_eq_cstr(spec, "defun")) return (Method){METHOD_DEFUN, 0};
        if (sv_eq_cstr(spec, "let") || sv_eq_cstr(spec, "scheme-let-indent")) return (Method){METHOD_LET, 0};
        if (spec.len < 6) {
            int count = 0;
            size_t j = 0;
            for (; j < spec.len && spec.ptr[j] >= '0' && spec.ptr[j] <= '9'; j++)
                count = count * 10 + spec.ptr[j] - '0';
            if (j == spec.len) return (Method){METHOD_SPEC, count};
        }
        Method alias = base_method(spec);
        if (alias.kind) return alias;
    }
    return base_method(name);
}
// ============================================================================ the Emacs model

// scheme-mode-syntax-table, as far as indentation can tell. The text
// properties scheme-syntax-propertize adds -- `#;' starting a comment that
// ends with its datum, `#/' starting a regexp string -- are applied where
// the scanners meet them.
typedef enum {
    SYN_WS,
    SYN_PUNCT,
    SYN_WORD,
    SYN_SYMBOL,
    SYN_OPEN,
    SYN_CLOSE,
    SYN_QUOTE,
    SYN_STRING,
    SYN_ESCAPE,
    SYN_COMMENT,
    SYN_END_COMMENT
} Syn;

static Syn class(unsigned char c) {
    switch (c) {
        case ' ':
        case '\t':
        case '\r':
        case '\f': return SYN_WS;
        case '\n': return SYN_END_COMMENT;
        case '(':
        case '[':
        case '{': return SYN_OPEN;
        case ')':
        case ']':
        case '}': return SYN_CLOSE;
        case '"':
        case '|': return SYN_STRING;
        case '\\': return SYN_ESCAPE;
        case ';': return SYN_COMMENT;
        case '\'':
        case '`':
        case ',':
        case '@':
        case '#': return SYN_QUOTE;
        default: break;
    }
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c >= 0x80) return SYN_WORD;
    return SYN_SYMBOL;
}

typedef struct {
    unsigned lo, hi;
    Syn syn;
} UniRange;

// The characters past ASCII that the standard syntax table (characters.el)
// does not make word constituents, as Emacs 30 has them: punctuation such as
// `…' and the curly quotes, symbol characters such as `→', the
// paired brackets, and the blanks. Generated with `(aref (syntax-table) c)'.
static const UniRange kUniSyntax[] = {
    {0xA0, 0xA0, SYN_WS},          {0xA1, 0xA1, SYN_PUNCT},        {0xA2, 0xA4, SYN_SYMBOL},
    {0xA6, 0xA6, SYN_SYMBOL},      {0xA7, 0xA7, SYN_PUNCT},        {0xA8, 0xAA, SYN_SYMBOL},
    {0xAB, 0xAB, SYN_PUNCT},       {0xAC, 0xB1, SYN_SYMBOL},       {0xB4, 0xB4, SYN_SYMBOL},
    {0xB6, 0xB8, SYN_SYMBOL},      {0xBA, 0xBA, SYN_SYMBOL},       {0xBB, 0xBB, SYN_PUNCT},
    {0xBC, 0xBE, SYN_SYMBOL},      {0xBF, 0xBF, SYN_PUNCT},        {0xD7, 0xD7, SYN_SYMBOL},
    {0xF7, 0xF7, SYN_SYMBOL},      {0x2C7, 0x2C7, SYN_SYMBOL},     {0x2C9, 0x2C9, SYN_SYMBOL},
    {0x2D0, 0x2D0, SYN_SYMBOL},    {0x2D8, 0x2DB, SYN_SYMBOL},     {0x2DD, 0x2DD, SYN_SYMBOL},
    {0x384, 0x385, SYN_SYMBOL},    {0x5BE, 0x5BE, SYN_PUNCT},      {0x5C0, 0x5C0, SYN_PUNCT},
    {0x5C3, 0x5C3, SYN_PUNCT},     {0x5C6, 0x5C6, SYN_PUNCT},      {0x5F3, 0x5F4, SYN_PUNCT},
    {0xE2F, 0xE2F, SYN_SYMBOL},    {0xE3F, 0xE3F, SYN_SYMBOL},     {0xE46, 0xE46, SYN_SYMBOL},
    {0xE4F, 0xE4F, SYN_SYMBOL},    {0xE5A, 0xE5B, SYN_SYMBOL},     {0xEAF, 0xEAF, SYN_SYMBOL},
    {0xEC6, 0xEC6, SYN_SYMBOL},    {0xF00, 0xF0B, SYN_PUNCT},      {0xF0D, 0xF18, SYN_PUNCT},
    {0xF1A, 0xF1F, SYN_PUNCT},     {0xF34, 0xF34, SYN_PUNCT},      {0xF36, 0xF36, SYN_PUNCT},
    {0xF38, 0xF3F, SYN_PUNCT},     {0xF7F, 0xF7F, SYN_PUNCT},      {0xF85, 0xF85, SYN_PUNCT},
    {0xFBE, 0xFCF, SYN_PUNCT},     {0x1361, 0x1368, SYN_PUNCT},    {0x1800, 0x180A, SYN_PUNCT},
    {0x2000, 0x200B, SYN_WS},      {0x200C, 0x2027, SYN_PUNCT},    {0x202F, 0x202F, SYN_WS},
    {0x2030, 0x2038, SYN_PUNCT},   {0x2039, 0x203A, SYN_SYMBOL},   {0x203B, 0x2043, SYN_PUNCT},
    {0x2044, 0x2044, SYN_SYMBOL},  {0x2045, 0x2045, SYN_OPEN},     {0x2046, 0x2046, SYN_CLOSE},
    {0x2047, 0x2051, SYN_PUNCT},   {0x2052, 0x2052, SYN_SYMBOL},   {0x2053, 0x205E, SYN_PUNCT},
    {0x205F, 0x205F, SYN_WS},      {0x207D, 0x207D, SYN_OPEN},     {0x207E, 0x207E, SYN_CLOSE},
    {0x208D, 0x208D, SYN_OPEN},    {0x208E, 0x208E, SYN_CLOSE},    {0x20AC, 0x20AC, SYN_SYMBOL},
    {0x2103, 0x2103, SYN_SYMBOL},  {0x2109, 0x2109, SYN_SYMBOL},   {0x2116, 0x2116, SYN_PUNCT},
    {0x2121, 0x2122, SYN_SYMBOL},  {0x2153, 0x2154, SYN_SYMBOL},   {0x215B, 0x215E, SYN_SYMBOL},
    {0x2190, 0x2328, SYN_SYMBOL},  {0x2329, 0x2329, SYN_OPEN},     {0x232A, 0x232A, SYN_CLOSE},
    {0x232B, 0x23B3, SYN_SYMBOL},  {0x23B4, 0x23B4, SYN_OPEN},     {0x23B5, 0x23B5, SYN_CLOSE},
    {0x23B6, 0x244F, SYN_SYMBOL},  {0x2460, 0x246E, SYN_SYMBOL},   {0x2474, 0x24B5, SYN_SYMBOL},
    {0x2500, 0x254B, SYN_SYMBOL},  {0x2592, 0x2592, SYN_SYMBOL},   {0x25A0, 0x25A1, SYN_SYMBOL},
    {0x25A3, 0x25A9, SYN_SYMBOL},  {0x25B2, 0x25B3, SYN_SYMBOL},   {0x25B6, 0x25B7, SYN_SYMBOL},
    {0x25BC, 0x25BD, SYN_SYMBOL},  {0x25C0, 0x25C1, SYN_SYMBOL},   {0x25C6, 0x25C8, SYN_SYMBOL},
    {0x25CB, 0x25CB, SYN_SYMBOL},  {0x25CE, 0x25D1, SYN_SYMBOL},   {0x25EF, 0x25EF, SYN_SYMBOL},
    {0x2605, 0x2606, SYN_SYMBOL},  {0x260E, 0x260F, SYN_SYMBOL},   {0x261C, 0x261C, SYN_SYMBOL},
    {0x261E, 0x261E, SYN_SYMBOL},  {0x2640, 0x2640, SYN_SYMBOL},   {0x2642, 0x2642, SYN_SYMBOL},
    {0x2660, 0x2661, SYN_SYMBOL},  {0x2663, 0x2665, SYN_SYMBOL},   {0x2667, 0x266A, SYN_SYMBOL},
    {0x266C, 0x266D, SYN_SYMBOL},  {0x266F, 0x266F, SYN_SYMBOL},   {0x2768, 0x2768, SYN_OPEN},
    {0x2769, 0x2769, SYN_CLOSE},   {0x276A, 0x276A, SYN_OPEN},     {0x276B, 0x276B, SYN_CLOSE},
    {0x276C, 0x276C, SYN_OPEN},    {0x276D, 0x276D, SYN_CLOSE},    {0x2770, 0x2770, SYN_OPEN},
    {0x2771, 0x2771, SYN_CLOSE},   {0x2772, 0x2772, SYN_OPEN},     {0x2773, 0x2773, SYN_CLOSE},
    {0x2774, 0x2774, SYN_OPEN},    {0x2775, 0x2775, SYN_CLOSE},    {0x27E6, 0x27E6, SYN_OPEN},
    {0x27E7, 0x27E7, SYN_CLOSE},   {0x27E8, 0x27E8, SYN_OPEN},     {0x27E9, 0x27E9, SYN_CLOSE},
    {0x27EA, 0x27EA, SYN_OPEN},    {0x27EB, 0x27EB, SYN_CLOSE},    {0x2983, 0x2983, SYN_OPEN},
    {0x2984, 0x2984, SYN_CLOSE},   {0x2985, 0x2985, SYN_OPEN},     {0x2986, 0x2986, SYN_CLOSE},
    {0x2987, 0x2987, SYN_OPEN},    {0x2988, 0x2988, SYN_CLOSE},    {0x2989, 0x2989, SYN_OPEN},
    {0x298A, 0x298A, SYN_CLOSE},   {0x298B, 0x298B, SYN_OPEN},     {0x298C, 0x298C, SYN_CLOSE},
    {0x298D, 0x298D, SYN_OPEN},    {0x298E, 0x298E, SYN_CLOSE},    {0x298F, 0x298F, SYN_OPEN},
    {0x2990, 0x2990, SYN_CLOSE},   {0x2991, 0x2991, SYN_OPEN},     {0x2992, 0x2992, SYN_CLOSE},
    {0x2993, 0x2993, SYN_OPEN},    {0x2994, 0x2994, SYN_CLOSE},    {0x2995, 0x2995, SYN_OPEN},
    {0x2996, 0x2996, SYN_CLOSE},   {0x2997, 0x2997, SYN_OPEN},     {0x2998, 0x2998, SYN_CLOSE},
    {0x29FC, 0x29FC, SYN_OPEN},    {0x29FD, 0x29FD, SYN_CLOSE},    {0x2A00, 0x2BFF, SYN_SYMBOL},
    {0x2E00, 0x2E7F, SYN_PUNCT},   {0x3000, 0x3000, SYN_WS},       {0x3001, 0x3003, SYN_PUNCT},
    {0x3008, 0x3008, SYN_OPEN},    {0x3009, 0x3009, SYN_CLOSE},    {0x300A, 0x300A, SYN_OPEN},
    {0x300B, 0x300B, SYN_CLOSE},   {0x300C, 0x300C, SYN_OPEN},     {0x300D, 0x300D, SYN_CLOSE},
    {0x300E, 0x300E, SYN_OPEN},    {0x300F, 0x300F, SYN_CLOSE},    {0x3010, 0x3010, SYN_OPEN},
    {0x3011, 0x3011, SYN_CLOSE},   {0x3012, 0x3013, SYN_SYMBOL},   {0x3014, 0x3014, SYN_OPEN},
    {0x3015, 0x3015, SYN_CLOSE},   {0x3016, 0x3016, SYN_OPEN},     {0x3017, 0x3017, SYN_CLOSE},
    {0x3018, 0x3018, SYN_OPEN},    {0x3019, 0x3019, SYN_CLOSE},    {0x301A, 0x301A, SYN_OPEN},
    {0x301B, 0x301B, SYN_CLOSE},   {0x301C, 0x301C, SYN_SYMBOL},   {0x30FB, 0x30FB, SYN_PUNCT},
    {0x3200, 0x321C, SYN_SYMBOL},  {0x3220, 0x3229, SYN_SYMBOL},   {0x3260, 0x327B, SYN_SYMBOL},
    {0x327E, 0x327F, SYN_SYMBOL},  {0x3380, 0x3384, SYN_SYMBOL},   {0x3388, 0x33CA, SYN_SYMBOL},
    {0x33CF, 0x33D0, SYN_SYMBOL},  {0x33D3, 0x33D3, SYN_SYMBOL},   {0x33D6, 0x33D6, SYN_SYMBOL},
    {0x33D8, 0x33D8, SYN_SYMBOL},  {0x33DB, 0x33DD, SYN_SYMBOL},   {0xAADB, 0xAADF, SYN_SYMBOL},
    {0xFD3E, 0xFD3E, SYN_OPEN},    {0xFD3F, 0xFD3F, SYN_CLOSE},    {0xFE35, 0xFE35, SYN_OPEN},
    {0xFE36, 0xFE36, SYN_CLOSE},   {0xFE37, 0xFE37, SYN_OPEN},     {0xFE38, 0xFE38, SYN_CLOSE},
    {0xFE39, 0xFE39, SYN_OPEN},    {0xFE3A, 0xFE3A, SYN_CLOSE},    {0xFE3B, 0xFE3B, SYN_OPEN},
    {0xFE3C, 0xFE3C, SYN_CLOSE},   {0xFE3D, 0xFE3D, SYN_OPEN},     {0xFE3E, 0xFE3E, SYN_CLOSE},
    {0xFE3F, 0xFE3F, SYN_OPEN},    {0xFE40, 0xFE40, SYN_CLOSE},    {0xFE41, 0xFE41, SYN_OPEN},
    {0xFE42, 0xFE42, SYN_CLOSE},   {0xFE43, 0xFE43, SYN_OPEN},     {0xFE44, 0xFE44, SYN_CLOSE},
    {0xFE59, 0xFE59, SYN_OPEN},    {0xFE5A, 0xFE5A, SYN_CLOSE},    {0xFE5B, 0xFE5B, SYN_OPEN},
    {0xFE5C, 0xFE5C, SYN_CLOSE},   {0xFE5D, 0xFE5D, SYN_OPEN},     {0xFE5E, 0xFE5E, SYN_CLOSE},
    {0xFF01, 0xFF03, SYN_PUNCT},   {0xFF04, 0xFF04, SYN_SYMBOL},   {0xFF05, 0xFF07, SYN_PUNCT},
    {0xFF08, 0xFF08, SYN_OPEN},    {0xFF09, 0xFF09, SYN_CLOSE},    {0xFF0A, 0xFF0A, SYN_PUNCT},
    {0xFF0B, 0xFF0B, SYN_SYMBOL},  {0xFF0C, 0xFF0F, SYN_PUNCT},    {0xFF1A, 0xFF1B, SYN_PUNCT},
    {0xFF1C, 0xFF1E, SYN_SYMBOL},  {0xFF1F, 0xFF20, SYN_PUNCT},    {0xFF3B, 0xFF3B, SYN_OPEN},
    {0xFF3C, 0xFF3C, SYN_SYMBOL},  {0xFF3D, 0xFF3D, SYN_CLOSE},    {0xFF3E, 0xFF40, SYN_SYMBOL},
    {0xFF5B, 0xFF5B, SYN_OPEN},    {0xFF5C, 0xFF5C, SYN_SYMBOL},   {0xFF5D, 0xFF5D, SYN_CLOSE},
    {0xFF5E, 0xFF5E, SYN_SYMBOL},  {0xFF5F, 0xFF5F, SYN_OPEN},     {0xFF60, 0xFF60, SYN_CLOSE},
    {0xFF61, 0xFF61, SYN_PUNCT},   {0xFF62, 0xFF62, SYN_OPEN},     {0xFF63, 0xFF63, SYN_CLOSE},
    {0xFF64, 0xFF65, SYN_PUNCT},   {0xFFE0, 0xFFE3, SYN_SYMBOL},   {0xFFE5, 0xFFE5, SYN_SYMBOL},
    {0x11660, 0x1166C, SYN_PUNCT}, {0x1FB00, 0x1FBCA, SYN_SYMBOL}, {0x1FBCB, 0x1FBFF, SYN_PUNCT},
};

static Syn uni_class(unsigned cp) {

    size_t lo = 0, hi = sizeof(kUniSyntax) / sizeof(*kUniSyntax);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < kUniSyntax[mid].lo)
            hi = mid;
        else if (cp > kUniSyntax[mid].hi)
            lo = mid + 1;
        else
            return kUniSyntax[mid].syn;
    }
    return SYN_WORD;
}
// The East Asian wide ranges Emacs's `char-width' gives two columns.
static bool is_wide(unsigned cp) {
    return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
           (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) ||
           (cp >= 0x1F900 && cp <= 0x1F9FF) || (cp >= 0x20000 && cp <= 0x3FFFD);
}

// An indentation answer: nothing, a column (which indent-region caches
// for the lines that follow at the same depth), or `(COLUMN START)' (which
// it does not).

typedef struct {
    enum { IND_NONE, IND_INT, IND_LIST } kind;
    int col;
} Ind;
static Ind int_ind(int c) {
    return (Ind){IND_INT, c};
}
static Ind list_ind(int c) {
    return (Ind){IND_LIST, c};
}
typedef ARRAY(long) Positions;
typedef struct {
    int depth;
    long inner, last;
    char instr;
    int comment;
    long comstr, datum_end;
    Positions opens;
} PState;
#define INITIAL_STATE {.inner = -1, .last = -1, .comstr = -1, .datum_end = -1}
typedef struct {
    PState st;
    long pos;
} Stop;
typedef struct {
    long previous, current;
} Level;
enum { kNoTarget = INT_MIN, kBodyIndent = 2 };
/**
 * The buffer: the lines already indented (`done`), then the rest of the
 * text as it still is. Indentation only ever looks back at finished lines
 * and forward at unfinished ones, whose leading blanks do not matter to it,
 * exactly as in Emacs, where indent-region changes the buffer as it goes.
 */

typedef struct {
    Str done;
    StrView rest;
    size_t roff;
    SchemeFormatOptions options;
    Arena scratch;
} Engine;
static Stop parse(Engine *eng, long from, long to, int target, bool stopbefore, const PState *old,
                  bool stop_string_end);
static long forward_sexp(Engine *eng, long p);
static Ind scheme_indent(Engine *eng, long ip, PState st, long last_sexp, int normal);
static Ind spec_form(Engine *eng, int count, PState st, long ip, int normal);
static Ind def_form(Engine *eng, PState st);
static long size(Engine *eng) {
    return (long)(eng->done.len + eng->rest.len - eng->roff);
}
static unsigned char at(Engine *eng, long p) {
    if (p < 0) return 0;
    const long d = (long)(eng->done.len);
    if (p < d) return (unsigned char)(eng->done.ptr[(size_t)(p)]);
    const size_t r = (size_t)(p - d) + eng->roff;
    return r < eng->rest.len ? (unsigned char)(eng->rest.ptr[r]) : 0;
}

static long bol(Engine *eng, long p) {
    while (p > 0 && at(eng, p - 1) != '\n')
        p--;
    return p;
}
static long eol(Engine *eng, long p) {
    const long n = size(eng);
    while (p < n && at(eng, p) != '\n')
        p++;
    return p;
}
/** @brief `(save-excursion (forward-line 1) (point))'. */
static long next_line(Engine *eng, long p) {
    const long e = eol(eng, p);
    return e < size(eng) ? e + 1 : e;
}

/** @brief `current-column': tabs to multiples of 8, control characters as ^X, wide characters as two. */
static int column(Engine *eng, long p) {
    int col = 0;
    for (long q = bol(eng, p); q < p;) {
        const unsigned char c = at(eng, q);
        if (c == '\t') {
            col = (col / 8 + 1) * 8;
            q++;
        } else if (c < 0x20 || c == 0x7f) {
            col += 2;
            q++;
        } else if (c < 0x80) {
            col++;
            q++;
        } else {
            const size_t len = utf8_len(c);
            unsigned cp = len == 2 ? c & 0x1Fu : len == 3 ? c & 0x0Fu : len == 4 ? c & 0x07u : c;
            bool valid = len > 1;
            for (size_t k = 1; k < len; k++) {
                const unsigned char cc = at(eng, q + (long)(k));
                if ((cc & 0xC0) != 0x80) valid = false;
                cp = (cp << 6) | (cc & 0x3Fu);
            }
            if (!valid) {
                col += 4; // a raw byte shows as \351
                q++;
                continue;
            }
            col += is_wide(cp) ? 2 : 1;
            q += (long)(len);
        }
    }
    return col;
}

/** @brief The syntax class of the character starting at `p' (a UTF-8 sequence read whole). */
static Syn syn_at(Engine *eng, long p) {
    const unsigned char c = at(eng, p);
    if (c < 0xC0) return class(c);
    const size_t len = utf8_len(c);
    unsigned cp = len == 2 ? c & 0x1Fu : len == 3 ? c & 0x0Fu : c & 0x07u;
    for (size_t k = 1; k < len; k++) {
        const unsigned char cc = at(eng, p + (long)(k));
        if ((cc & 0xC0) != 0x80) return SYN_WORD;
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    return uni_class(cp);
}
/** @brief The start of the character after the one at `p'. */
static long next(Engine *eng, long p) {
    const unsigned char c = at(eng, p);
    if (c < 0xC0) return p + 1;
    const long len = (long)(utf8_len(c));
    for (long k = 1; k < len; k++) {
        if ((at(eng, p + k) & 0xC0) != 0x80) return p + k;
    }
    return p + len;
}

static long backward_prefix_chars(Engine *eng, long p) {
    while (p > 0 && class(at(eng, p - 1)) == SYN_QUOTE)
        p--;
    return p;
}

static long skip_blanks(Engine *eng, long p) {
    while (p < size(eng) && (at(eng, p) == ' ' || at(eng, p) == '\t'))
        p++;
    return p;
}

static StrView span(Engine *eng, long start, long end) {
    size_t n = (size_t)(end - start);
    if (start >= 0 && end <= (long)eng->done.len) return sv_sub(str_view(&eng->done), (size_t)start, n);
    if (start >= (long)eng->done.len && end <= size(eng))
        return sv_sub(eng->rest, eng->roff + (size_t)start - eng->done.len, n);
    char *copy = arena_alloc(&eng->scratch, n);
    for (size_t i = 0; i < n; i++)
        copy[i] = (char)at(eng, start + (long)i);
    return sv_make(copy, n);
}
/** @brief Where a `#;' comment whose datum starts at `p' ends: scheme-syntax-propertize-sexp-comment. */
static long datum_end(Engine *eng, long p) {
    const long e = forward_sexp(eng, p);
    return e >= 0 ? e : LONG_MAX;
}
/**
 * @brief Where a Guile `#!...!#' comment starting at `p' ends; -1 for a directive (`#!r6rs') or no `!#';
 * after `#!eof' in the first column (the top level, where Guile stops reading), never.
 * Emacs's scheme-mode does not know these (scheme.el says so) and reads the text as code; here it is a
 * comment, as Guile reads it.
 */
static long bang_end(Engine *eng, long p) {
    const long n = size(eng);
    long w = p + 2;

    while (w < n && !is_delimiter((char)at(eng, w)))
        w++;
    StrView word = span(eng, p + 2, w);
    if (sv_eq_cstr(word, "eof")) return p == bol(eng, p) ? LONG_MAX : -1; // the rest of the file, at the top level
    if (is_directive_word(word)) return -1;
    for (long q = p + 2; q + 1 < n; q++) {
        if (at(eng, q) == '!' && at(eng, q + 1) == '#') return q + 2;
    }
    return -1;
}
/**
 * @brief Where a Guile `#{...}#' symbol starting at `p' ends; -1 when its first brace is not `}#' (Chez's
 * `#{name unique}'). Emacs reads one as a braced list -- and re-indents the lines of a multi-line one,
 * changing the symbol; here it is one token, its lines kept as they are, as a string's are.
 */
static long brace_symbol_end(Engine *eng, long p) {
    const long n = size(eng);
    for (long q = p + 2; q < n; q++) {
        if (at(eng, q) == '}') return at(eng, q + 1) == '#' ? q + 2 : -1;
    }
    return -1;
}
static long sexp_start(Engine *eng, long from, long limit) {
    return parse(eng, from, limit, 0, true, NULL, false).pos;
}
/** @brief `parse-partial-sexp' (scan_sexps_forward) from `from' to `to', optionally resuming `old'. */
static Stop parse(Engine *eng, long from, long to, int target, bool stopbefore, const PState *old,
                  bool stop_string_end) {

    PState s = INITIAL_STATE;
    if (old) s = *old;
    ARRAY(Level) lv = {0};
    arena_push(&eng->scratch, &lv, ((Level){-1, -1}));
    for (size_t i = 0; i < s.opens.len; i++) {
        lv.items[lv.len - 1].current = s.opens.items[i];
        arena_push(&eng->scratch, &lv, ((Level){-1, -1}));
    }
    if (old) {
        // Resuming at a line start: the innermost level's last complete sexp, or the string being read.
        lv.items[lv.len - 1].previous = s.last;
        lv.items[lv.len - 1].current = s.instr ? s.comstr : s.last;
    }
    long p = from;
    for (;;) {
        if (s.instr) {
            const bool sym = s.instr == '}'; // a `#{...}#' symbol
            while (p < to) {
                const unsigned char c = at(eng, p);
                if (sym ? c == '}' && at(eng, p + 1) == '#' : c == (unsigned char)(s.instr)) break;
                p += c == '\\' && !sym ? 2 : 1;
            }
            if (p >= to) {
                p = p < to ? p : to;
                goto finish;
            }
            p += sym ? 2 : 1;
            s.instr = 0;
            lv.items[lv.len - 1].previous = lv.items[lv.len - 1].current;
            if (stop_string_end) goto finish;
            continue;
        }
        if (s.comment > 0 && s.datum_end >= 0) {
            if (s.datum_end > to) {
                p = p > to ? p : to;
                goto finish;
            }
            p = p > s.datum_end ? p : s.datum_end;
            s.comment = 0;
            s.datum_end = -1;
            continue;
        }
        if (s.comment > 0) {
            while (p < to) {
                if (at(eng, p) == '|' && p + 1 < to && at(eng, p + 1) == '#') {
                    p += 2;
                    if (--s.comment == 0) break;
                } else if (at(eng, p) == '#' && p + 1 < to && at(eng, p + 1) == '|') {
                    p += 2;
                    s.comment++;
                } else {
                    p++;
                }
            }
            if (s.comment > 0) goto finish;
            continue;
        }
        if (s.comment < 0) {
            while (p < to && at(eng, p) != '\n')
                p++;
            if (p >= to) goto finish;
            p++;
            s.comment = 0;
            continue;
        }
        if (p >= to) goto finish;
        const unsigned char c = at(eng, p);
        if (c == '#' && p + 1 < to) {
            const unsigned char d = at(eng, p + 1);
            if (d == '|') {
                s.comment = 1;
                s.comstr = p;
                p += 2;
                continue;
            }
            const long bang = d == '!' ? bang_end(eng, p) : -1;
            if (d == ';' || bang >= 0) {
                s.comment = 1;
                s.comstr = p;
                s.datum_end = d == ';' ? datum_end(eng, p + 2) : bang;
                p += 2;
                continue;
            }
            if (d == '/' || (d == '{' && brace_symbol_end(eng, p) >= 0)) {
                if (stopbefore) goto finish;
                s.comstr = p;
                lv.items[lv.len - 1].current = p;
                s.instr = d == '/' ? '/' : '}';
                p += 2;
                continue;
            }
        }
        const Syn cls = syn_at(eng, p);
        switch (cls) {
            case SYN_WS:
            case SYN_PUNCT:
            case SYN_END_COMMENT:
            case SYN_QUOTE: p = next(eng, p); break;
            case SYN_COMMENT:
                s.comment = -1;
                s.comstr = p;
                p++;
                break;
            case SYN_ESCAPE:
            case SYN_WORD:
            case SYN_SYMBOL: {
                if (stopbefore) goto finish;
                lv.items[lv.len - 1].current = p;
                p = cls == SYN_ESCAPE ? next(eng, p + 1) : next(eng, p);
                while (p < to) {
                    const Syn k = syn_at(eng, p);
                    if (k == SYN_ESCAPE) {
                        p = next(eng, p + 1);
                    } else if (k == SYN_WORD || k == SYN_SYMBOL || k == SYN_QUOTE) {
                        p = next(eng, p);
                    } else {
                        break;
                    }
                }
                p = p < to ? p : to;
                lv.items[lv.len - 1].previous = lv.items[lv.len - 1].current;
                break;
            }
            case SYN_OPEN:
                if (stopbefore) goto finish;
                s.depth++;
                lv.items[lv.len - 1].current = p;
                arena_push(&eng->scratch, &s.opens, p);
                arena_push(&eng->scratch, &lv, ((Level){-1, -1}));
                p++;
                if (target == s.depth) goto finish;
                break;
            case SYN_CLOSE:
                s.depth--;
                if (lv.len > 1) {
                    lv.len--;
                    s.opens.len--;
                }
                lv.items[lv.len - 1].previous = lv.items[lv.len - 1].current;
                p++;
                if (target == s.depth) goto finish;
                break;
            case SYN_STRING:
                if (stopbefore) goto finish;
                s.comstr = p;
                lv.items[lv.len - 1].current = p;
                s.instr = (char)(c);
                p++;
                break;
        }
    }

finish:
    s.inner = s.opens.len ? s.opens.items[s.opens.len - 1] : -1;
    s.last = lv.items[lv.len - 1].previous;
    return (Stop){s, p};
}
static long scan_string(Engine *eng, long q, unsigned char close) {
    long n = size(eng);
    for (;;) {
        if (q >= n) return -1;
        const unsigned char d = at(eng, q);
        if (d == close) return q + 1;
        q += d == '\\' ? 2 : 1;
    }
}
/** @brief `forward-sexp' (scan_lists): where the next sexp ends; -1 where Emacs signals a scan error. */
static long forward_sexp(Engine *eng, long p) {
    const long n = size(eng);
    int depth = 0;
    while (p < n) {
        const unsigned char c = at(eng, p);
        if (c == '#' && p + 1 < n && at(eng, p + 1) == '|') {
            int nest = 1;
            p += 2;
            while (p < n && nest > 0) {
                if (at(eng, p) == '|' && p + 1 < n && at(eng, p + 1) == '#') {
                    nest--;
                    p += 2;
                } else if (at(eng, p) == '#' && p + 1 < n && at(eng, p + 1) == '|') {
                    nest++;
                    p += 2;
                } else {
                    p++;
                }
            }
            if (nest > 0) return depth == 0 ? n : -1;
            continue;
        }
        if (c == '#' && p + 1 < n && (at(eng, p + 1) == ';' || (at(eng, p + 1) == '!' && bang_end(eng, p) >= 0))) {
            const long e = at(eng, p + 1) == ';' ? datum_end(eng, p + 2) : bang_end(eng, p);
            if (e >= n) return depth == 0 ? n : -1;
            p = e;
            continue;
        }
        if (c == '#' && p + 1 < n && at(eng, p + 1) == '/') {
            const long e = scan_string(eng, p + 2, '/');
            if (e < 0) return -1;
            p = e;
            if (depth == 0) return p;
            continue;
        }
        if (c == '#' && p + 1 < n && at(eng, p + 1) == '{' && brace_symbol_end(eng, p) >= 0) {
            p = brace_symbol_end(eng, p);
            if (depth == 0) return p;
            continue;
        }
        const Syn cls = syn_at(eng, p);
        p = next(eng, p);
        switch (cls) {
            case SYN_ESCAPE:
            case SYN_WORD:
            case SYN_SYMBOL:
                if (cls == SYN_ESCAPE) {
                    if (p >= n) return -1;
                    p = next(eng, p);
                }
                if (depth) break;
                while (p < n) {
                    const Syn k = syn_at(eng, p);
                    if (k == SYN_ESCAPE) {
                        p++;
                        if (p >= n) return -1;
                        p = next(eng, p);
                    } else if (k == SYN_WORD || k == SYN_SYMBOL || k == SYN_QUOTE) {
                        p = next(eng, p);
                    } else {
                        break;
                    }
                }
                return p;
            case SYN_COMMENT:
                while (p < n && at(eng, p) != '\n')
                    p++;
                if (p >= n) return depth == 0 ? n : -1;
                p++;
                break;
            case SYN_OPEN: depth++; break;
            case SYN_CLOSE:
                depth--;
                if (depth == 0) return p;
                if (depth < 0) return -1;
                break;
            case SYN_STRING: {
                const long e = scan_string(eng, p, c);
                if (e < 0) return -1;
                p = e;
                if (depth == 0) return p;
                break;
            }
            default: break;
        }
    }
    return depth == 0 ? n : -1;
}

/** @brief `calculate-lisp-indent' for the line starting at `ip', given the parse state there. */
static Ind calculate(Engine *eng, long ip, PState st) {
    long last_sexp = -1, containing = -1;
    bool retry = true;
    while (retry && st.depth > 0) {
        retry = false;
        last_sexp = st.last;
        containing = st.inner;
        if (containing < 0) break;
        if (last_sexp >= 0 && last_sexp > containing + 1) {
            // Is there a containing sexp after the last complete one?
            Stop peek = parse(eng, last_sexp, ip, 0, false, NULL, false);
            if (peek.st.inner >= 0) {
                retry = true;
                st = peek.st;
            }
        }
    }
    if (st.instr) return (Ind){0};
    if (retry || containing < 0) return int_ind(0);
    const long after_open = containing + 1;
    const bool ws_after_open = syn_at(eng, after_open) == SYN_WS;
    if (last_sexp < 0) return int_ind(column(eng, after_open)); // right after the open paren
    long pt = sexp_start(eng, after_open, last_sexp);
    if (syn_at(eng, pt) == SYN_OPEN) {
        // The first element is a list: indent under it.
    } else if (next_line(eng, pt) > last_sexp) {
        // The first line inside the containing sexp: almost certainly a call.
        if (!(pt == last_sexp || ws_after_open)) {
            const long e = forward_sexp(eng, pt);
            if (e >= 0) pt = sexp_start(eng, e, last_sexp);
        }
        pt = backward_prefix_chars(eng, pt);
    } else {
        // Under the first sexp on the last sexp's line.
        pt = backward_prefix_chars(eng, sexp_start(eng, bol(eng, last_sexp), last_sexp));
    }
    const int normal = column(eng, pt);
    const Ind got = scheme_indent(eng, ip, st, last_sexp, normal);
    if (got.kind != IND_NONE) return got;
    // A keyword under the keyword above it.
    if (at(eng, skip_blanks(eng, ip)) == ':') {
        // The starts (prefixes included) of the elements up to the last sexp,
        // which is what backward-sexp steps between.
        Positions elts = {0};
        for (long q = after_open;;) {
            const long s = sexp_start(eng, q, last_sexp + 1);
            if (s > last_sexp || s >= size(eng)) break;
            arena_push(&eng->scratch, &elts, backward_prefix_chars(eng, s));
            const long e = forward_sexp(eng, s);
            if (e < 0 || e <= s) break;
            q = e;
        }
        long pt2 = backward_prefix_chars(eng, last_sexp);
        int i = (int)(elts.len) - 1;
        while (i > 0 && elts.items[(size_t)(i)] > pt2)
            i--;
        bool ok = i >= 0;
        while (ok) {
            long q = pt2;
            while (q > 0 && (at(eng, q - 1) == ' ' || at(eng, q - 1) == '\t'))
                q--;
            if (q == bol(eng, q) || q == after_open) break;
            if (i <= 0) {
                ok = false;
                break;
            }
            i--;
            pt2 = elts.items[(size_t)(i)];
        }
        if (ok && pt2 > sexp_start(eng, after_open, pt2)) {
            if (at(eng, pt2) == ':') return int_ind(column(eng, pt2));
            if (i > 0) {
                const long prev = elts.items[(size_t)(i - 1)];
                if (bol(eng, pt2) < prev && at(eng, prev) == ':') return int_ind(column(eng, prev));
            }
        }
    }
    return int_ind(normal);
}

/** @brief `scheme-indent-function': the head's `scheme-indent-function' property, or a `def...' head. */
static Ind scheme_indent(Engine *eng, long ip, PState st, long last_sexp, int normal) {
    long pt = sexp_start(eng, st.inner + 1, last_sexp);
    const Syn k = syn_at(eng, pt);
    if (!(k == SYN_WORD || k == SYN_SYMBOL) || (at(eng, pt) == '#' && at(eng, pt + 1) == '/')) {
        // The car is not a symbol: under the list, or under the first sexp on the last sexp's line.
        if (next_line(eng, pt) <= last_sexp) pt = sexp_start(eng, bol(eng, last_sexp), last_sexp);
        return int_ind(column(eng, backward_prefix_chars(eng, pt)));
    }
    const long end = forward_sexp(eng, pt);
    if (end < 0) return (Ind){0};

    StrView name = span(eng, pt, end);
    Method method = lookup_method(eng->options, name);
    if (!method.kind) {
        // `(string-match "\\`def" function)', case-fold-search on; more than three characters.
        size_t chars = 0;
        for (size_t j = 0; j < name.len; j++)
            chars += ((unsigned char)name.ptr[j] & 0xC0) != 0x80 ? 1 : 0;
        const bool def =
            chars > 3 && (name.ptr[0] | 0x20) == 'd' && (name.ptr[1] | 0x20) == 'e' && (name.ptr[2] | 0x20) == 'f';
        return def ? def_form(eng, st) : (Ind){0};
    }
    switch (method.kind) {
        case METHOD_NONE: break;
        case METHOD_DEFUN: return def_form(eng, st);
        case METHOD_SPEC: return spec_form(eng, method.count, st, ip, normal);
        case METHOD_LET: {
            // `scheme-let-indent': a named let has one more distinguished form.
            const unsigned char c = at(eng, skip_blanks(eng, end));
            const bool named = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                               (c != 0 && strchr("-+*/?!@$%^&_:~", c) != NULL);
            return spec_form(eng, named ? 2 : 1, st, ip, normal);
        }
    }
    return (Ind){0};
}

/** @brief `lisp-indent-specform': `count' distinguished forms at twice the body indent, then a body. */
static Ind spec_form(Engine *eng, int count, PState st, long ip, int normal) {
    const long start = st.inner;
    const int start_col = column(eng, start);
    const int body = start_col + kBodyIndent;
    const int i = count;
    const long head = forward_sexp(eng, start + 1);
    if (head < 0) return (Ind){0};
    long p = parse(eng, head, ip, 1, true, NULL, false).pos;
    while (p < ip) {
        count--;
        const long e = forward_sexp(eng, p);
        if (e < 0) break;
        p = parse(eng, e, ip, 1, true, NULL, false).pos;
    }
    if (count > 0) return list_ind(i - count <= 1 ? start_col + 2 * kBodyIndent : normal);
    if ((i == 0 && count == 0) || (count == 0 && body <= normal)) return int_ind(body);
    return int_ind(normal);
}

/** @brief `lisp-indent-defform': a body indent, once the line is past the head's line. */
static Ind def_form(Engine *eng, PState st) {
    if (next_line(eng, st.inner) > st.last) return int_ind(column(eng, st.inner) + kBodyIndent);
    return (Ind){0};
}

/** @brief The first line of the rest (up to and including its newline), with its new margin. */
static void commit_line(Engine *eng, Ind indent, PState at_start) {
    size_t e = sv_find_char(eng->rest, '\n', eng->roff);
    e = e == SV_NPOS ? eng->rest.len : e + 1;
    StrView line = sv_sub(eng->rest, eng->roff, e - eng->roff);
    eng->roff = e;
    size_t f = 0;
    while (f < line.len && (line.ptr[f] == ' ' || line.ptr[f] == '\t'))
        f++;
    StrView body = sv_sub(line, f, SV_NPOS);
    if (at_start.instr || at_start.comment > 0) {
        str_append(&eng->done, line); // in a string or a `#|' or `#;' comment: as it is
        return;
    }
    if (!body.len || body.ptr[0] == '\n') {
        str_append(&eng->done, body); // blank: empty
        return;
    }
    int margin = 0;
    for (size_t k = 0; k < f; k++)
        margin = line.ptr[k] == '\t' ? (margin / 8 + 1) * 8 : margin + 1;
    // Kept where they are: `;;;' and single-`;' comment lines.
    bool keep = indent.kind == IND_NONE;
    if (body.ptr[0] == ';') keep = keep || sv_eq_cstr(sv_sub(body, 0, 3), ";;;") || body.len < 2 || body.ptr[1] != ';';
    const size_t at = eng->done.len;
    int width = keep ? margin : indent.col;
    for (int i = 0; i < width; i++)
        str_push(&eng->done, ' ');
    str_append(&eng->done, body);
    // And the first line of a `#|', `#;' or `#!' comment that goes on past it.
    if (!keep && body.ptr[body.len - 1] == '\n' &&
        (sv_eq_cstr(sv_sub(body, 0, 2), "#|") || sv_eq_cstr(sv_sub(body, 0, 2), "#;") ||
         sv_eq_cstr(sv_sub(body, 0, 2), "#!"))) {
        const long from = (long)(eng->done.len - body.len);
        const PState ps = parse(eng, from, (long)(eng->done.len), kNoTarget, false, NULL, false).st;
        if (ps.comment > 0) {
            str_truncate(&eng->done, at);
            for (int i = 0; i < margin; i++)
                str_push(&eng->done, ' ');
            str_append(&eng->done, body);
        }
    }
}

/**
 * @brief `indent-region' as scheme-mode has it: no `indent-region-function', so
 * `indent-region-line-by-line' -- `lisp-indent-line' on every non-empty line, each
 * from a full `lisp-ppss' of the text above it as indented so far, no column cache.
 */
static Str indent_region(Engine *eng) {

    PState st = INITIAL_STATE;
    Positions saved = {0};
    long line_start = 0;
    while (eng->roff < eng->rest.len) {
        commit_line(eng, st.instr ? (Ind){0} : calculate(eng, line_start, st), st);
        const long next = (long)(eng->done.len);
        st = parse(eng, line_start, next, kNoTarget, false, &st, false).st;

        // Carry only the open parens across lines. Discard temporary scan levels.
        array_reserve(&saved, st.opens.len);
        if (st.opens.len && saved.items != st.opens.items)
            memcpy(saved.items, st.opens.items, st.opens.len * sizeof(long));
        saved.len = st.opens.len;
        st.opens = saved;
        arena_free(&eng->scratch);
        line_start = next;
    }

    array_free(&saved);
    return eng->done;
}

Str scheme_reindent(StrView src, SchemeFormatOptions options) {
    Engine eng = {.rest = src, .options = options};
    return indent_region(&eng);
}
int scheme_indent_line(StrView src, int line, SchemeFormatOptions options) {
    if (line <= 0) return 0;
    size_t start = 0;
    while (line-- > 0) {
        size_t nl = sv_find_char(src, '\n', start);
        if (nl == SV_NPOS) break;
        start = nl + 1;
    }
    Engine engine = {.rest = src, .options = options};
    PState st = parse(&engine, 0, (long)start, kNoTarget, false, NULL, false).st;
    Ind got = {0};
    if (!st.instr && st.comment <= 0) got = calculate(&engine, (long)start, st);
    arena_free(&engine.scratch);
    return got.kind == IND_NONE ? -1 : got.col;
}
SchemeFormatResult scheme_format(StrView src, SchemeFormatOptions options) {
    Arena a = {0};
    Lexed in = lex(&a, src);
    SchemeFormatResult res = {.error = in.error, .error_line = in.error_line};
    if (!in.error) {
        Tokens tokens = merge_comments(src, in.toks);
        Str gaps = fix_gaps(&a, src, tokens);
        Str out = scheme_reindent(str_view(&gaps), options);
        str_free(&gaps);
        StrView text = str_view(&out);
        Lexed again = lex(&a, text);
        if (!again.error && same_tokens(&a, src, tokens, text, merge_comments(text, again.toks))) {
            res.ok = true;
            res.text = out;
        } else {
            str_free(&out);
            res.error = "could not lay this file out without changing it; left as it is";
        }
    }
    if (!res.ok) res.text = str_from(src);
    arena_free(&a);
    return res;
}
