// The Dart formatter's parser: dart_format_internal.h.
//
// Recursive descent over Dart 3.13's grammar, building nodes shaped after
// the analyzer's AST, each holding its tokens and child nodes in source
// order. It accepts what the analyzer accepts closely enough to format it;
// anything it cannot parse makes the formatter refuse the input, never guess.
#include "dart_format_internal.h"

#include <stdio.h>
#include <string.h>

enum { MAX_DEPTH = 1500 };

// ---- Tokens -----------------------------------------------------------------

static uint32_t ntoks(DartParser *p) { return (uint32_t)p->src->toks.len; }
static const DartTok *tok_at(DartParser *p, uint32_t i) {
    if (i >= ntoks(p)) i = ntoks(p) - 1;
    return &p->src->toks.items[i];
}
static StrView text_at(DartParser *p, uint32_t i) {
    if (i >= ntoks(p)) i = ntoks(p) - 1;
    return dart_tok_text(p->src, i);
}
static uint8_t kind_at(DartParser *p, uint32_t i) { return tok_at(p, i)->kind; }
static bool is_at(DartParser *p, uint32_t i, const char *s) {
    uint8_t k = kind_at(p, i);
    if (k != DT_IDENT && k != DT_OP) return false;
    return sv_eq_cstr(text_at(p, i), s);
}
static bool at(DartParser *p, const char *s) { return is_at(p, p->pos, s); }
static bool at_eof(DartParser *p) { return kind_at(p, p->pos) == DT_EOF; }
// Whether tokens i and i+1 touch (no whitespace or comment between).
static bool adjacent(DartParser *p, uint32_t i) {
    const DartTok *a = tok_at(p, i), *b = tok_at(p, i + 1);
    return a->end == b->start && !b->ncomments;
}

static const char *const kReserved[] = {
    "assert", "break", "case", "catch", "class", "const", "continue", "default", "do", "else", "enum",
    "extends", "false", "final", "finally", "for", "if", "in", "is", "new", "null", "rethrow", "return",
    "super", "switch", "this", "throw", "true", "try", "var", "void", "while", "with", NULL};

static bool is_reserved_text(StrView t) {
    for (const char *const *k = kReserved; *k; k++)
        if (sv_eq_cstr(t, *k)) return true;
    return false;
}
// An identifier usable as a name (built-in and contextual keywords included).
static bool is_name(DartParser *p, uint32_t i) {
    return kind_at(p, i) == DT_IDENT && !is_reserved_text(text_at(p, i));
}

// ---- Nodes ------------------------------------------------------------------

static void fail_at(DartParser *p, uint32_t i, const char *msg) {
    if (p->failed) return;
    p->failed = true;
    if (p->spec) return;  // speculating: no message
    str_clear(&p->src->error);
    StrView t = text_at(p, i);
    if (kind_at(p, i) == DT_EOF)
        str_appendf(&p->src->error, "%s at end of file", msg);
    else
        str_appendf(&p->src->error, "%s at '%.*s'", msg, (int)(t.len > 40 ? 40 : t.len), t.ptr);
    p->src->error_line = tok_at(p, i)->line + 1;
}
static void fail(DartParser *p, const char *msg) { fail_at(p, p->pos, msg); }

static DartNode *node_new(DartParser *p, DartKind kind) {
    DartNode *n = arena_calloc(p->arena, 1, sizeof *n);
    n->kind = (uint16_t)kind;
    n->first = p->pos;
    n->last = p->pos;
    return n;
}
static void push_item(DartParser *p, DartNode *n, DartItem it) {
    if (n->n == n->cap) {
        uint32_t cap = n->cap ? n->cap * 2 : 4;
        DartItem *items = arena_alloc(p->arena, cap * sizeof *items);
        if (n->n) memcpy(items, n->items, n->n * sizeof *items);
        n->items = items;
        n->cap = cap;
    }
    n->items[n->n++] = it;
}
static void add(DartParser *p, DartNode *n, DartNode *child) {
    if (!child) return;
    DartItem it = {child, 0};
    if (!n->n) n->first = child->first;
    push_item(p, n, it);
    if (child->last >= n->last || n->n == 1) n->last = child->last;
}
static void add_tok(DartParser *p, DartNode *n, uint32_t t) {
    DartItem it = {NULL, t};
    if (!n->n) n->first = t;
    push_item(p, n, it);
    if (t > n->last || n->n == 1) n->last = t;
}
// Takes the current token into `n`.
static void take(DartParser *p, DartNode *n) {
    if (at_eof(p)) {
        fail(p, "unexpected end of file");
        return;
    }
    add_tok(p, n, p->pos++);
}
static bool expect(DartParser *p, DartNode *n, const char *s) {
    if (p->failed) return false;
    if (!at(p, s)) {
        char msg[64];
        snprintf(msg, sizeof msg, "expected '%s'", s);
        fail(p, msg);
        return false;
    }
    take(p, n);
    return true;
}
static bool accept(DartParser *p, DartNode *n, const char *s) {
    if (p->failed || !at(p, s)) return false;
    take(p, n);
    return true;
}
static void expect_name(DartParser *p, DartNode *n) {
    if (p->failed) return;
    if (kind_at(p, p->pos) != DT_IDENT) {
        fail(p, "expected a name");
        return;
    }
    take(p, n);
}
// A node holding just `left`, to grow into a larger node.
static DartNode *wrap(DartParser *p, DartKind kind, DartNode *left) {
    DartNode *n = node_new(p, kind);
    add(p, n, left);
    return n;
}

// Speculation: run `fn` from the current position without reporting errors;
// true (and the position left after it) when it succeeds.
typedef DartNode *(*ParseFn)(DartParser *p);
static DartNode *attempt(DartParser *p, ParseFn fn) {
    uint32_t save = p->pos;
    bool failed = p->failed;
    uint32_t depth = p->depth;
    p->spec++;
    DartNode *n = fn(p);
    bool ok = !p->failed;
    p->spec--;
    p->depth = depth;
    p->failed = failed;
    if (!ok) {
        p->pos = save;
        return NULL;
    }
    return n;
}

// Whether `fn` would succeed here, leaving the position unchanged.
static bool attempt_peek(DartParser *p, ParseFn fn) {
    uint32_t save = p->pos;
    bool ok = attempt(p, fn) != NULL;
    p->pos = save;
    return ok;
}

// The index of the token matching the bracket at `i`, or 0.
static uint32_t matching(DartParser *p, uint32_t i) {
    int depth = 0;
    for (uint32_t j = i; j < ntoks(p); j++) {
        uint8_t k = kind_at(p, j);
        if (k == DT_EOF) return 0;
        if (k == DT_INTERP_OPEN) {
            depth++;
            continue;
        }
        if (k == DT_INTERP_CLOSE) {
            depth--;
            continue;
        }
        if (k != DT_OP) continue;
        StrView t = text_at(p, j);
        if (t.len != 1) continue;
        char c = t.ptr[0];
        if (c == '(' || c == '[' || c == '{') depth++;
        if (c == ')' || c == ']' || c == '}') {
            depth--;
            if (depth == 0) return j;
            if (depth < 0) return 0;
        }
    }
    return 0;
}

// ---- Forward declarations ---------------------------------------------------

static DartNode *parse_expression(DartParser *p);
static DartNode *parse_expression_no_cascade(DartParser *p);
static DartNode *parse_type(DartParser *p);
static DartNode *parse_type_args(DartParser *p);
static DartNode *parse_type_params(DartParser *p);
static DartNode *parse_params(DartParser *p);
static DartNode *parse_block(DartParser *p);
static DartNode *parse_statement(DartParser *p);
static DartNode *parse_pattern(DartParser *p);
static DartNode *parse_function_body(DartParser *p, bool expression_needs_semicolon);
static DartNode *parse_args(DartParser *p);
static DartNode *parse_element(DartParser *p);
static DartNode *parse_annotation(DartParser *p);
static DartNode *parse_member(DartParser *p, StrView class_name, bool top_level);
static DartNode *parse_conditional(DartParser *p);
static DartNode *parse_unary(DartParser *p);
static DartNode *parse_binary(DartParser *p, int prec);

static bool enter(DartParser *p) {
    if (p->depth >= MAX_DEPTH) {
        fail(p, "nesting too deep");
        return false;
    }
    p->depth++;
    return true;
}
static void leave(DartParser *p) { p->depth--; }

// ---- Types ------------------------------------------------------------------

// Record type fields: ( T a, U, {V b} )
static DartNode *parse_record_type_fields(DartParser *p) {
    DartNode *n = node_new(p, DN_RECORD_TYPE_FIELDS);
    expect(p, n, "(");
    bool named = false;
    while (!p->failed && !at(p, ")")) {
        if (at(p, "{")) {
            take(p, n);
            named = true;
            continue;
        }
        if (named && at(p, "}")) {
            take(p, n);
            continue;
        }
        DartNode *field = node_new(p, DN_PARAM);
        while (at(p, "@")) add(p, field, parse_annotation(p));
        add(p, field, parse_type(p));
        if (is_name(p, p->pos)) take(p, field);
        add(p, n, field);
        if (!accept(p, n, ",")) {
            if (named) accept(p, n, "}");
            break;
        }
    }
    expect(p, n, ")");
    return n;
}

// A nullable type's `?`: only touching the type, so that `x is T ? a : b`
// stays a conditional.
static void accept_nullable(DartParser *p, DartNode *n) {
    if (at(p, "?") && p->pos > 0 && adjacent(p, p->pos - 1)) take(p, n);
}

// After the identifier at i: a type parameter list and then `(`? (A generic
// function's name, not a generic type.)
static bool generic_function_name_at(DartParser *p, uint32_t i) {
    if (!is_at(p, i + 1, "<")) return false;
    int depth = 0;
    for (uint32_t j = i + 1; j < ntoks(p); j++) {
        if (is_at(p, j, "<")) depth++;
        else if (is_at(p, j, ">")) {
            if (--depth == 0) return is_at(p, j + 1, "(");
        } else if (kind_at(p, j) == DT_EOF || is_at(p, j, ";") || is_at(p, j, "{") || is_at(p, j, "=")) {
            return false;
        }
    }
    return false;
}

static DartNode *parse_type_inner(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = node_new(p, DN_TYPE);
    if (at(p, "(")) {
        add(p, n, parse_record_type_fields(p));
        accept_nullable(p, n);
    } else if (at(p, "void")) {
        take(p, n);
    } else if (at(p, "Function")) {
        // A bare `Function` (a named type), or the start of a function type
        // (handled below).
        if (!is_at(p, p->pos + 1, "(") && !is_at(p, p->pos + 1, "<")) {
            take(p, n);
            accept_nullable(p, n);
        }
    } else if (kind_at(p, p->pos) == DT_IDENT && !is_reserved_text(text_at(p, p->pos))) {
        take(p, n);
        while (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
            take(p, n);
            take(p, n);
        }
        if (at(p, "<")) add(p, n, parse_type_args(p));
        accept_nullable(p, n);
    } else {
        fail(p, "expected a type");
        leave(p);
        return n;
    }
    // Function types: R Function<T>(params)?, possibly repeated.
    while (!p->failed && at(p, "Function") && (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, "<"))) {
        if (n->n) {
            DartNode *outer = wrap(p, DN_TYPE, n);
            n = outer;
        }
        n->sub = 1;  // a function type
        take(p, n);
        if (at(p, "<")) add(p, n, parse_type_params(p));
        if (at(p, "(")) {
            add(p, n, parse_params(p));
            accept_nullable(p, n);
        } else {
            // A bare `Function`: a named type.
            n->sub = 0;
            accept_nullable(p, n);
            break;
        }
    }
    leave(p);
    return n;
}
static DartNode *parse_type(DartParser *p) { return parse_type_inner(p); }

static DartNode *parse_type_args(DartParser *p) {
    DartNode *n = node_new(p, DN_TYPE_ARGS);
    expect(p, n, "<");
    while (!p->failed) {
        add(p, n, parse_type(p));
        if (!accept(p, n, ",")) break;
        if (at(p, ">")) break;
    }
    expect(p, n, ">");
    return n;
}

static DartNode *parse_type_params(DartParser *p) {
    DartNode *n = node_new(p, DN_TYPE_PARAMS);
    expect(p, n, "<");
    while (!p->failed) {
        DartNode *tp = node_new(p, DN_TYPE_PARAM);
        while (at(p, "@")) add(p, tp, parse_annotation(p));
        if (at(p, "in") || at(p, "out") || at(p, "inout")) {
            if (kind_at(p, p->pos + 1) == DT_IDENT) take(p, tp);
        }
        expect_name(p, tp);
        if (accept(p, tp, "extends")) add(p, tp, parse_type(p));
        add(p, n, tp);
        if (!accept(p, n, ",")) break;
        if (at(p, ">")) break;
    }
    expect(p, n, ">");
    return n;
}

// Is there a type at the current position followed by a name? (A variable
// declaration, a parameter with a type, a pattern variable.)
static DartNode *type_then_name(DartParser *p) {
    DartNode *t = parse_type(p);
    if (p->failed) return NULL;
    if (kind_at(p, p->pos) != DT_IDENT || is_reserved_text(text_at(p, p->pos))) {
        if (!(at(p, "this") || at(p, "super"))) fail(p, "no name after type");
    }
    return t;
}

static DartNode *type_alone(DartParser *p) {
    DartNode *t = parse_type(p);
    if (p->failed) return NULL;
    if (!(at(p, ",") || at(p, ")") || at(p, "]") || at(p, "}"))) fail(p, "not a lone type");
    return t;
}

// ---- Annotations -------------------------------------------------------------

static DartNode *parse_annotation(DartParser *p) {
    DartNode *n = node_new(p, DN_ANNOTATION);
    expect(p, n, "@");
    expect_name(p, n);
    while (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
        take(p, n);
        take(p, n);
    }
    if (at(p, "<")) add(p, n, parse_type_args(p));
    if (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
        take(p, n);
        take(p, n);
    }
    if (at(p, "(")) add(p, n, parse_args(p));
    return n;
}

// ---- Parameters -------------------------------------------------------------

static DartNode *parse_param(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = node_new(p, DN_PARAM);
    while (at(p, "@")) add(p, n, parse_annotation(p));
    for (;;) {
        if ((at(p, "required") || at(p, "covariant") || at(p, "final") || at(p, "var") || at(p, "const")) &&
            !is_at(p, p->pos + 1, ",") && !is_at(p, p->pos + 1, ")") && !is_at(p, p->pos + 1, "=") &&
            !is_at(p, p->pos + 1, "]") && !is_at(p, p->pos + 1, "}") && !is_at(p, p->pos + 1, "(")) {
            take(p, n);
            continue;
        }
        break;
    }
    // A type, if a name (or this./super.) follows it.
    if (!(at(p, "this") || at(p, "super")) || is_at(p, p->pos + 1, "<")) {
        uint32_t save = p->pos;
        DartNode *t = attempt(p, type_then_name);
        if (t) {
            add(p, n, t);
        } else {
            p->pos = save;
            // A function type's parameter can be a type alone.
            t = attempt(p, type_alone);
            if (t) {
                add(p, n, t);
                leave(p);
                return n;
            }
            p->pos = save;
        }
    }
    if ((at(p, "this") || at(p, "super")) && is_at(p, p->pos + 1, ".")) {
        take(p, n);
        take(p, n);
    }
    expect_name(p, n);
    // A function-typed parameter: name<T>(params)?
    if (at(p, "<")) add(p, n, parse_type_params(p));
    if (at(p, "(")) {
        add(p, n, parse_params(p));
        accept(p, n, "?");
    }
    if (at(p, "=") || at(p, ":")) {
        take(p, n);
        add(p, n, parse_expression(p));
    }
    leave(p);
    return n;
}

static DartNode *parse_params(DartParser *p) {
    DartNode *n = node_new(p, DN_PARAMS);
    expect(p, n, "(");
    while (!p->failed && !at(p, ")")) {
        if (at(p, "[") || at(p, "{")) {
            const char *close = at(p, "[") ? "]" : "}";
            take(p, n);
            while (!p->failed && !at(p, close)) {
                add(p, n, parse_param(p));
                if (!accept(p, n, ",")) break;
            }
            expect(p, n, close);
            break;
        }
        add(p, n, parse_param(p));
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, ")");
    return n;
}

// ---- Expressions ------------------------------------------------------------

static bool is_assignment_op(DartParser *p, uint32_t i, uint32_t *len) {
    *len = 1;
    if (kind_at(p, i) != DT_OP) return false;
    StrView t = text_at(p, i);
    static const char *const ops[] = {"=", "*=", "/=", "~/=", "%=", "+=", "-=", "<<=", "&=", "^=", "|=", "?" "?=",
                                      "&&=", "||=", NULL};
    for (const char *const *o = ops; *o; o++)
        if (sv_eq_cstr(t, *o)) return true;
    // >>= and >>>=, from separate `>` tokens.
    if (sv_eq_cstr(t, ">") && adjacent(p, i) && is_at(p, i + 1, ">")) {
        if (adjacent(p, i + 1) && is_at(p, i + 2, "=")) {
            *len = 3;
            return true;
        }
        if (adjacent(p, i + 1) && is_at(p, i + 2, ">") && adjacent(p, i + 2) && is_at(p, i + 3, "=")) {
            *len = 4;
            return true;
        }
    }
    return false;
}

// Binary operator at i: its precedence (0 = none) and token count.
static int binary_prec(DartParser *p, uint32_t i, uint32_t *len) {
    *len = 1;
    if (kind_at(p, i) == DT_IDENT) {
        StrView t = text_at(p, i);
        if (sv_eq_cstr(t, "is")) {
            if (is_at(p, i + 1, "!")) *len = 2;
            return 5;
        }
        if (sv_eq_cstr(t, "as")) return 5;
        return 0;
    }
    if (kind_at(p, i) != DT_OP) return 0;
    StrView t = text_at(p, i);
    if (sv_eq_cstr(t, ">")) {
        if (adjacent(p, i) && is_at(p, i + 1, "=")) {
            *len = 2;
            return 5;
        }
        if (adjacent(p, i) && is_at(p, i + 1, ">")) {
            if (adjacent(p, i + 1) && is_at(p, i + 2, ">")) {
                if (adjacent(p, i + 2) && is_at(p, i + 3, "=")) return 0;  // >>>=
                *len = 3;
                return 9;
            }
            if (adjacent(p, i + 1) && is_at(p, i + 2, "=")) return 0;  // >>=
            *len = 2;
            return 9;
        }
        return 5;
    }
    static const struct {
        const char *op;
        int prec;
    } ops[] = {{"??", 1}, {"||", 2}, {"&&", 3}, {"==", 4}, {"!=", 4}, {"<", 5}, {"<=", 5}, {"|", 6}, {"^", 7},
               {"&", 8},  {"<<", 9}, {"+", 10}, {"-", 10}, {"*", 11}, {"/", 11}, {"%", 11}, {"~/", 11}, {NULL, 0}};
    for (int k = 0; ops[k].op; k++)
        if (sv_eq_cstr(t, ops[k].op)) return ops[k].prec;
    return 0;
}

// Whether a type argument list ending just before `i` makes the `<` a type
// argument list rather than a less-than (the follow set the analyzer uses).
static bool type_args_follow(DartParser *p, uint32_t i) {
    uint8_t k = kind_at(p, i);
    if (k == DT_EOF) return true;
    if (k == DT_INTERP_CLOSE) return true;
    if (k != DT_OP) return false;
    static const char *const ok[] = {"(", ")", "]", "}", ":", ";", ",", ".", "==", "!=", "?.", "..", "?..", "?", NULL};
    for (const char *const *o = ok; *o; o++)
        if (is_at(p, i, *o)) {
            // `a < b > ?` is fine as a type only before `.`, `?.`, etc.; a
            // plain `?` would be a conditional.
            if (!strcmp(*o, "?")) return false;
            return true;
        }
    return false;
}

static DartNode *parse_type_args_quiet(DartParser *p) {
    DartNode *n = parse_type_args(p);
    if (!p->failed && !type_args_follow(p, p->pos)) fail(p, "not type arguments");
    return n;
}

// Is the `(` at i the start of a function expression's parameters?
static bool is_function_expression_at(DartParser *p, uint32_t i) {
    if (is_at(p, i, "<")) {
        // <T>(params) ...
        uint32_t j = i, depth = 0;
        for (; j < ntoks(p); j++) {
            if (is_at(p, j, "<")) depth++;
            else if (is_at(p, j, ">")) {
                if (--depth == 0) break;
            } else if (kind_at(p, j) == DT_EOF || is_at(p, j, ";") || is_at(p, j, "{")) {
                return false;
            }
        }
        if (!is_at(p, j + 1, "(")) return false;
        i = j + 1;
    }
    if (!is_at(p, i, "(")) return false;
    uint32_t close = matching(p, i);
    if (!close) return false;
    uint32_t after = close + 1;
    bool body = is_at(p, after, "=>") || is_at(p, after, "{") ||
                ((is_at(p, after, "async") || is_at(p, after, "sync")) &&
                 (is_at(p, after + 1, "{") || is_at(p, after + 1, "=>") || is_at(p, after + 1, "*")));
    if (!body) return false;
    // `(a ?? b) {` ends a constructor's initializer before its body: the
    // parentheses must hold a parameter list.
    uint32_t save = p->pos;
    p->pos = i;
    DartNode *params = attempt(p, parse_params);
    bool ok = params && p->pos == close + 1;
    p->pos = save;
    return ok;
}

static DartNode *parse_function_expression(DartParser *p) {
    DartNode *n = node_new(p, DN_FUNC_EXPR);
    if (at(p, "<")) add(p, n, parse_type_params(p));
    add(p, n, parse_params(p));
    add(p, n, parse_function_body(p, false));
    return n;
}

static DartNode *parse_string_literal(DartParser *p) {
    DartNode *n = node_new(p, DN_STRING);
    if (kind_at(p, p->pos) != DT_STRING || !(tok_at(p, p->pos)->flags & DT_STR_OPEN)) {
        fail(p, "expected a string");
        return n;
    }
    n->sub = tok_at(p, p->pos)->flags;
    for (;;) {
        if (p->failed) break;
        const DartTok *t = tok_at(p, p->pos);
        if (t->kind != DT_STRING) {
            fail(p, "bad string");
            break;
        }
        bool close = t->flags & DT_STR_CLOSE;
        take(p, n);
        if (close) break;
        // ${ expr }
        DartNode *in = node_new(p, DN_INTERP);
        if (kind_at(p, p->pos) != DT_INTERP_OPEN) {
            fail(p, "bad interpolation");
            break;
        }
        take(p, in);
        add(p, in, parse_expression(p));
        if (kind_at(p, p->pos) != DT_INTERP_CLOSE) {
            fail(p, "expected '}' to end the interpolation");
            break;
        }
        take(p, in);
        add(p, n, in);
    }
    return n;
}

static DartNode *parse_strings(DartParser *p) {
    DartNode *first = parse_string_literal(p);
    if (kind_at(p, p->pos) != DT_STRING) return first;
    DartNode *n = wrap(p, DN_ADJACENT, first);
    while (!p->failed && kind_at(p, p->pos) == DT_STRING) add(p, n, parse_string_literal(p));
    return n;
}

static DartNode *parse_args(DartParser *p) {
    DartNode *n = node_new(p, DN_ARGS);
    expect(p, n, "(");
    while (!p->failed && !at(p, ")")) {
        if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":") && !is_at(p, p->pos + 2, ":")) {
            DartNode *named = node_new(p, DN_NAMED);
            take(p, named);
            take(p, named);
            add(p, named, parse_expression(p));
            add(p, n, named);
        } else {
            add(p, n, parse_expression(p));
        }
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, ")");
    return n;
}

// Collection elements (lists, sets, maps).
static DartNode *parse_element(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = NULL;
    if (at(p, "...") || at(p, "...?")) {
        n = node_new(p, DN_SPREAD);
        take(p, n);
        add(p, n, parse_expression(p));
    } else if (at(p, "if") && is_at(p, p->pos + 1, "(")) {
        n = node_new(p, DN_IF_ELEMENT);
        take(p, n);
        expect(p, n, "(");
        add(p, n, parse_expression(p));
        if (accept(p, n, "case")) {
            add(p, n, parse_pattern(p));
            if (at(p, "when")) {
                DartNode *g = node_new(p, DN_GUARD);
                take(p, g);
                add(p, g, parse_expression(p));
                add(p, n, g);
            }
        }
        expect(p, n, ")");
        add(p, n, parse_element(p));
        if (accept(p, n, "else")) add(p, n, parse_element(p));
    } else if ((at(p, "for") && is_at(p, p->pos + 1, "(")) ||
               (at(p, "await") && is_at(p, p->pos + 1, "for"))) {
        n = node_new(p, DN_FOR_ELEMENT);
        if (at(p, "await")) take(p, n);
        take(p, n);
        extern DartNode *dart_parse_for_parts(DartParser * p);
        add(p, n, dart_parse_for_parts(p));
        add(p, n, parse_element(p));
    } else if (at(p, "?")) {
        n = node_new(p, DN_NULL_AWARE_ELEMENT);
        take(p, n);
        add(p, n, parse_expression(p));
    } else {
        DartNode *key = parse_expression(p);
        if (at(p, ":")) {
            n = wrap(p, DN_MAP_ENTRY, key);
            take(p, n);
            if (at(p, "?")) {
                DartNode *value = node_new(p, DN_NULL_AWARE_ELEMENT);
                take(p, value);
                add(p, value, parse_expression(p));
                add(p, n, value);
            } else {
                add(p, n, parse_expression(p));
            }
        } else {
            n = key;
        }
    }
    leave(p);
    return n;
}

static void parse_elements(DartParser *p, DartNode *n, const char *close) {
    while (!p->failed && !at(p, close)) {
        add(p, n, parse_element(p));
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, close);
}

// Record literal or parenthesized expression, from `(`.
static DartNode *parse_paren_or_record(DartParser *p) {
    DartNode *n = node_new(p, DN_PAREN);
    expect(p, n, "(");
    if (accept(p, n, ")")) {
        n->kind = DN_RECORD;
        return n;
    }
    int count = 0;
    while (!p->failed && !at(p, ")")) {
        if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":")) {
            DartNode *named = node_new(p, DN_NAMED);
            take(p, named);
            take(p, named);
            add(p, named, parse_expression(p));
            add(p, n, named);
            n->kind = DN_RECORD;
        } else {
            add(p, n, parse_expression(p));
        }
        count++;
        if (!accept(p, n, ",")) break;
        n->kind = DN_RECORD;
    }
    expect(p, n, ")");
    return n;
}

static DartNode *parse_switch_expression(DartParser *p) {
    DartNode *n = node_new(p, DN_SWITCH_EXPR);
    expect(p, n, "switch");
    expect(p, n, "(");
    add(p, n, parse_expression(p));
    expect(p, n, ")");
    expect(p, n, "{");
    while (!p->failed && !at(p, "}")) {
        DartNode *c = node_new(p, DN_SWITCH_EXPR_CASE);
        add(p, c, parse_pattern(p));
        if (at(p, "when")) {
            DartNode *g = node_new(p, DN_GUARD);
            take(p, g);
            add(p, g, parse_expression(p));
            add(p, c, g);
        }
        expect(p, c, "=>");
        add(p, c, parse_expression(p));
        add(p, n, c);
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, "}");
    return n;
}

static bool starts_expression(DartParser *p, uint32_t i) {
    uint8_t k = kind_at(p, i);
    if (k == DT_IDENT) {
        StrView t = text_at(p, i);
        if (sv_eq_cstr(t, "in") || sv_eq_cstr(t, "is") || sv_eq_cstr(t, "as") || sv_eq_cstr(t, "when")) return false;
        return true;
    }
    if (k == DT_NUMBER || k == DT_STRING) return true;
    if (k != DT_OP) return false;
    static const char *const ok[] = {"(", "[", "{", "-", "!", "~", "++", "--", "<", "#", "@", ".", NULL};
    for (const char *const *o = ok; *o; o++)
        if (is_at(p, i, *o)) return true;
    return false;
}

static DartNode *parse_primary(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = NULL;
    uint8_t k = kind_at(p, p->pos);
    if (k == DT_NUMBER) {
        n = node_new(p, DN_ATOM);
        take(p, n);
    } else if (k == DT_STRING) {
        n = parse_strings(p);
    } else if (at(p, "(") || at(p, "<")) {
        if (is_function_expression_at(p, p->pos)) {
            n = parse_function_expression(p);
        } else if (at(p, "<")) {
            // <T>[...] / <K, V>{...}
            DartNode *args = parse_type_args(p);
            if (at(p, "[")) {
                n = wrap(p, DN_LIST, args);
                take(p, n);
                parse_elements(p, n, "]");
            } else if (at(p, "{")) {
                n = wrap(p, DN_MAP, args);
                take(p, n);
                parse_elements(p, n, "}");
            } else {
                fail(p, "expected a collection literal");
            }
        } else {
            n = parse_paren_or_record(p);
        }
    } else if (at(p, "[")) {
        n = node_new(p, DN_LIST);
        take(p, n);
        parse_elements(p, n, "]");
    } else if (at(p, "{")) {
        n = node_new(p, DN_MAP);
        take(p, n);
        parse_elements(p, n, "}");
    } else if (at(p, "const") || at(p, "new")) {
        bool is_const = at(p, "const");
        uint32_t next = p->pos + 1;
        if (is_const && (is_at(p, next, "[") || is_at(p, next, "{") || is_at(p, next, "<") || is_at(p, next, "("))) {
            uint32_t kw = p->pos++;
            DartNode *inner = parse_primary(p);
            n = node_new(p, inner ? (DartKind)inner->kind : DN_LIST);
            if (inner) {
                // Prepend `const` to the literal's items.
                n = inner;
                DartItem it = {NULL, kw};
                push_item(p, n, it);
                memmove(n->items + 1, n->items, (n->n - 1) * sizeof *n->items);
                n->items[0] = it;
                n->first = kw;
            }
        } else if (is_const && is_at(p, next, ".")) {
            n = node_new(p, DN_DOT_SHORTHAND);
            take(p, n);
            take(p, n);
            if (kind_at(p, p->pos) == DT_IDENT) take(p, n);
            else fail(p, "expected a name");
            if (at(p, "<")) add(p, n, parse_type_args(p));
            if (at(p, "(")) add(p, n, parse_args(p));
        } else {
            n = node_new(p, DN_NEW);
            take(p, n);
            DartNode *type = node_new(p, DN_TYPE);
            expect_name(p, type);
            while (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT && !is_at(p, p->pos + 2, "(") &&
                   !is_at(p, p->pos + 2, "<")) {
                take(p, type);
                take(p, type);
            }
            if (at(p, "<")) add(p, type, parse_type_args(p));
            add(p, n, type);
            if (at(p, ".")) {
                take(p, n);
                expect_name(p, n);
            }
            add(p, n, parse_args(p));
        }
    } else if (at(p, "switch")) {
        n = parse_switch_expression(p);
    } else if (at(p, "#")) {
        n = node_new(p, DN_ATOM);
        take(p, n);
        if (kind_at(p, p->pos) == DT_IDENT) {
            take(p, n);
            while (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
                take(p, n);
                take(p, n);
            }
        } else {
            // An operator symbol: #+, #[]=, #unary-, ...
            if (at(p, "[")) {
                take(p, n);
                expect(p, n, "]");
                accept(p, n, "=");
            } else if (kind_at(p, p->pos) == DT_OP) {
                take(p, n);
                if (is_at(p, n->last, ">") && at(p, ">")) take(p, n);
                if (is_at(p, n->last, ">") && at(p, ">")) take(p, n);
            } else {
                fail(p, "bad symbol");
            }
        }
    } else if (at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
        n = node_new(p, DN_DOT_SHORTHAND);
        take(p, n);
        take(p, n);
    } else if (k == DT_IDENT) {
        StrView t = text_at(p, p->pos);
        if (is_reserved_text(t) && !sv_eq_cstr(t, "this") && !sv_eq_cstr(t, "super") && !sv_eq_cstr(t, "true") &&
            !sv_eq_cstr(t, "false") && !sv_eq_cstr(t, "null") && !sv_eq_cstr(t, "void")) {
            fail(p, "expected an expression");
        } else {
            n = node_new(p, DN_ATOM);
            take(p, n);
        }
    } else {
        fail(p, "expected an expression");
    }
    leave(p);
    return n;
}

static DartNode *parse_postfix(DartParser *p, DartNode *e, bool in_cascade) {
    (void)in_cascade;
    while (!p->failed) {
        if ((at(p, ".") || at(p, "?.")) && kind_at(p, p->pos + 1) == DT_IDENT) {
            e = wrap(p, DN_PROPERTY, e);
            take(p, e);
            take(p, e);
        } else if (at(p, "!") && !is_at(p, p->pos + 1, "=")) {
            // A postfix `!`: only directly after an expression.
            e = wrap(p, DN_POSTFIX, e);
            take(p, e);
        } else if (at(p, "[") || (at(p, "?") && adjacent(p, p->pos) && is_at(p, p->pos + 1, "["))) {
            e = wrap(p, DN_INDEX, e);
            if (at(p, "?")) take(p, e);
            take(p, e);
            add(p, e, parse_expression(p));
            expect(p, e, "]");
        } else if (at(p, "(")) {
            e = wrap(p, DN_CALL, e);
            add(p, e, parse_args(p));
        } else if (at(p, "<")) {
            DartNode *args = attempt(p, parse_type_args_quiet);
            if (!args) break;
            if (at(p, "(")) {
                e = wrap(p, DN_CALL, e);
                add(p, e, args);
                add(p, e, parse_args(p));
            } else {
                e = wrap(p, DN_TYPE_EXPR, e);
                add(p, e, args);
            }
        } else if (at(p, "++") || at(p, "--")) {
            e = wrap(p, DN_POSTFIX, e);
            take(p, e);
        } else {
            break;
        }
    }
    return e;
}

static DartNode *parse_unary(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n;
    if (at(p, "-") || at(p, "!") || at(p, "~") || at(p, "++") || at(p, "--")) {
        n = node_new(p, DN_PREFIX);
        take(p, n);
        add(p, n, parse_unary(p));
    } else if (at(p, "await") && starts_expression(p, p->pos + 1) && !is_at(p, p->pos + 1, "(") &&
               !is_at(p, p->pos + 1, ".")) {
        n = node_new(p, DN_PREFIX);
        take(p, n);
        add(p, n, parse_unary(p));
    } else if (at(p, "await") && is_at(p, p->pos + 1, "(")) {
        // await (x) -- an await of a parenthesized expression, unless this
        // is a call of a function named await.
        n = node_new(p, DN_PREFIX);
        take(p, n);
        add(p, n, parse_unary(p));
    } else {
        n = parse_postfix(p, parse_primary(p), false);
    }
    leave(p);
    return n;
}

static DartNode *parse_binary(DartParser *p, int min_prec) {
    if (!enter(p)) return NULL;
    DartNode *left = parse_unary(p);
    while (!p->failed) {
        uint32_t len;
        int prec = binary_prec(p, p->pos, &len);
        if (!prec || prec < min_prec) break;
        DartNode *n = wrap(p, DN_BINARY, left);
        bool type_op = at(p, "is") || at(p, "as");
        for (uint32_t i = 0; i < len; i++) take(p, n);
        if (type_op) {
            add(p, n, parse_type(p));
        } else {
            add(p, n, parse_binary(p, prec + 1));
        }
        left = n;
        // == and != do not chain, nor do relational operators, but the
        // analyzer reports that rather than failing to parse: chain them.
    }
    leave(p);
    return left;
}

static DartNode *parse_conditional(DartParser *p) {
    DartNode *cond = parse_binary(p, 1);
    if (p->failed || !at(p, "?")) return cond;
    DartNode *n = wrap(p, DN_CONDITIONAL, cond);
    take(p, n);
    add(p, n, parse_expression_no_cascade(p));
    expect(p, n, ":");
    add(p, n, parse_expression_no_cascade(p));
    return n;
}

static DartNode *parse_cascade_section(DartParser *p) {
    DartNode *n = node_new(p, DN_CASCADE_SECTION);
    take(p, n);  // .. or ?..
    DartNode *e;
    if (at(p, "[")) {
        e = node_new(p, DN_INDEX);
        take(p, e);
        add(p, e, parse_expression(p));
        expect(p, e, "]");
    } else {
        e = node_new(p, DN_ATOM);
        expect_name(p, e);
    }
    e = parse_postfix(p, e, true);
    add(p, n, e);
    uint32_t len;
    if (is_assignment_op(p, p->pos, &len)) {
        for (uint32_t i = 0; i < len; i++) take(p, n);
        add(p, n, parse_expression_no_cascade(p));
    }
    return n;
}

static DartNode *parse_expression_inner(DartParser *p, bool allow_cascade) {
    if (!enter(p)) return NULL;
    DartNode *n;
    if (at(p, "throw")) {
        n = node_new(p, DN_THROW);
        take(p, n);
        add(p, n, allow_cascade ? parse_expression(p) : parse_expression_no_cascade(p));
        leave(p);
        return n;
    }
    if ((at(p, "(") || at(p, "<")) && is_function_expression_at(p, p->pos)) {
        DartNode *f = parse_function_expression(p);
        // A function expression can be invoked or have selectors.
        n = parse_postfix(p, f, false);
        if (n != f) n = parse_postfix(p, n, false);
        leave(p);
        return n;
    }
    n = parse_conditional(p);
    uint32_t len;
    if (!p->failed && is_assignment_op(p, p->pos, &len)) {
        DartNode *a = wrap(p, DN_ASSIGN, n);
        for (uint32_t i = 0; i < len; i++) take(p, a);
        add(p, a, allow_cascade ? parse_expression(p) : parse_expression_no_cascade(p));
        leave(p);
        return a;
    }
    if (allow_cascade && !p->failed && (at(p, "..") || at(p, "?.."))) {
        DartNode *c = wrap(p, DN_CASCADE, n);
        while (!p->failed && (at(p, "..") || at(p, "?.."))) add(p, c, parse_cascade_section(p));
        n = c;
    }
    leave(p);
    return n;
}
static DartNode *parse_expression(DartParser *p) { return parse_expression_inner(p, true); }
static DartNode *parse_expression_no_cascade(DartParser *p) { return parse_expression_inner(p, false); }

// ---- Patterns -----------------------------------------------------------------

static DartNode *parse_pattern_fields(DartParser *p, DartNode *n, const char *close) {
    while (!p->failed && !at(p, close)) {
        DartNode *f;
        if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":")) {
            f = node_new(p, DN_PAT_FIELD);
            take(p, f);
            take(p, f);
            add(p, f, parse_pattern(p));
        } else if (at(p, ":")) {
            f = node_new(p, DN_PAT_FIELD);
            take(p, f);
            add(p, f, parse_pattern(p));
        } else {
            f = parse_pattern(p);
        }
        add(p, n, f);
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, close);
    return n;
}

static DartNode *var_pattern_type(DartParser *p) {
    // A type followed by a name that is not `when`/`as` (which end a
    // constant pattern instead).
    DartNode *t = parse_type(p);
    if (p->failed) return NULL;
    if (kind_at(p, p->pos) != DT_IDENT || is_reserved_text(text_at(p, p->pos)) || at(p, "when") || at(p, "as"))
        fail(p, "not a variable pattern");
    return t;
}
static DartNode *object_pattern_type(DartParser *p) {
    DartNode *t = parse_type(p);
    if (p->failed) return NULL;
    if (!at(p, "(")) fail(p, "not an object pattern");
    return t;
}

static DartNode *parse_pattern_primary(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n;
    if (at(p, "var") || at(p, "final")) {
        n = node_new(p, DN_PAT_VAR);
        take(p, n);
        if (!(kind_at(p, p->pos) == DT_IDENT && (is_at(p, p->pos + 1, ")") || is_at(p, p->pos + 1, ",") ||
                                                  is_at(p, p->pos + 1, "]") || is_at(p, p->pos + 1, "}") ||
                                                  is_at(p, p->pos + 1, ":") || is_at(p, p->pos + 1, "=") ||
                                                  is_at(p, p->pos + 1, "when") || is_at(p, p->pos + 1, "=>") ||
                                                  is_at(p, p->pos + 1, "in") || is_at(p, p->pos + 1, "as") ||
                                                  ((is_at(p, p->pos + 1, "?") || is_at(p, p->pos + 1, "!")) &&
                                                   !(is_name(p, p->pos + 2) && !is_at(p, p->pos + 2, "when") &&
                                                     !is_at(p, p->pos + 2, "as"))) ||
                                                  is_at(p, p->pos + 1, "&&") || is_at(p, p->pos + 1, "||")))) {
            if (at(p, "(") || at(p, "[") || at(p, "{")) {
                // `final (a, b)` in a declaration: the parser for those takes
                // the keyword separately; here it is a typed record pattern.
                add(p, n, parse_type(p));
            } else {
                add(p, n, parse_type(p));
            }
        }
        expect_name(p, n);
    } else if (at(p, "(")) {
        n = node_new(p, DN_PAT_PAREN);
        take(p, n);
        if (accept(p, n, ")")) {
            n->kind = DN_PAT_RECORD;
        } else {
            uint32_t count = 0;
            while (!p->failed && !at(p, ")")) {
                DartNode *f;
                if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":")) {
                    f = node_new(p, DN_PAT_FIELD);
                    take(p, f);
                    take(p, f);
                    add(p, f, parse_pattern(p));
                    n->kind = DN_PAT_RECORD;
                } else if (at(p, ":")) {
                    f = node_new(p, DN_PAT_FIELD);
                    take(p, f);
                    add(p, f, parse_pattern(p));
                    n->kind = DN_PAT_RECORD;
                } else {
                    f = parse_pattern(p);
                }
                add(p, n, f);
                count++;
                if (!accept(p, n, ",")) break;
                n->kind = DN_PAT_RECORD;
            }
            expect(p, n, ")");
        }
    } else if (at(p, "[") || (at(p, "<") && 0)) {
        n = node_new(p, DN_PAT_LIST);
        take(p, n);
        while (!p->failed && !at(p, "]")) {
            if (at(p, "...")) {
                DartNode *r = node_new(p, DN_PAT_REST);
                take(p, r);
                if (!at(p, ",") && !at(p, "]")) add(p, r, parse_pattern(p));
                add(p, n, r);
            } else {
                add(p, n, parse_pattern(p));
            }
            if (!accept(p, n, ",")) break;
        }
        expect(p, n, "]");
    } else if (at(p, "<")) {
        DartNode *args = parse_type_args(p);
        if (at(p, "[")) {
            n = wrap(p, DN_PAT_LIST, args);
            take(p, n);
            while (!p->failed && !at(p, "]")) {
                if (at(p, "...")) {
                    DartNode *r = node_new(p, DN_PAT_REST);
                    take(p, r);
                    if (!at(p, ",") && !at(p, "]")) add(p, r, parse_pattern(p));
                    add(p, n, r);
                } else {
                    add(p, n, parse_pattern(p));
                }
                if (!accept(p, n, ",")) break;
            }
            expect(p, n, "]");
        } else {
            n = wrap(p, DN_PAT_MAP, args);
            expect(p, n, "{");
            goto map_entries;
        }
    } else if (at(p, "{")) {
        n = node_new(p, DN_PAT_MAP);
        take(p, n);
    map_entries:
        while (!p->failed && !at(p, "}")) {
            if (at(p, "...")) {
                DartNode *r = node_new(p, DN_PAT_REST);
                take(p, r);
                add(p, n, r);
            } else {
                DartNode *e = node_new(p, DN_PAT_MAP_ENTRY);
                add(p, e, parse_expression(p));
                expect(p, e, ":");
                add(p, e, parse_pattern(p));
                add(p, n, e);
            }
            if (!accept(p, n, ",")) break;
        }
        expect(p, n, "}");
    } else if (at(p, "const")) {
        n = node_new(p, DN_PAT_CONST);
        if (is_at(p, p->pos + 1, "(")) {
            take(p, n);
            take(p, n);
            add(p, n, parse_expression(p));
            expect(p, n, ")");
        } else {
            add(p, n, parse_primary(p));
            DartNode *inner = n->items[n->n - 1].node;
            if (inner && inner->kind == DN_NEW) {
                // const Foo(1) parsed whole.
            }
        }
    } else if (at(p, "-") || kind_at(p, p->pos) == DT_NUMBER || kind_at(p, p->pos) == DT_STRING || at(p, "true") ||
               at(p, "false") || at(p, "null") || at(p, "#")) {
        n = node_new(p, DN_PAT_CONST);
        add(p, n, parse_unary(p));
    } else if (at(p, ".")) {
        n = node_new(p, DN_PAT_CONST);
        add(p, n, parse_postfix(p, parse_primary(p), false));
    } else if (kind_at(p, p->pos) == DT_IDENT) {
        DartNode *t;
        if (at(p, "_") && !is_at(p, p->pos + 1, ".") && !is_at(p, p->pos + 1, "(") && !is_at(p, p->pos + 1, "<")) {
            n = node_new(p, DN_PAT_VAR);
            take(p, n);
        } else if ((t = attempt(p, var_pattern_type)) != NULL) {
            n = wrap(p, DN_PAT_VAR, t);
            expect_name(p, n);
        } else if ((t = attempt(p, object_pattern_type)) != NULL) {
            n = wrap(p, DN_PAT_OBJECT, t);
            take(p, n);
            parse_pattern_fields(p, n, ")");
        } else {
            // A constant: a (qualified) name, possibly with selectors.
            n = node_new(p, DN_PAT_CONST);
            DartNode *e = node_new(p, DN_ATOM);
            take(p, e);
            while (!p->failed && at(p, ".") && kind_at(p, p->pos + 1) == DT_IDENT) {
                e = wrap(p, DN_PROPERTY, e);
                take(p, e);
                take(p, e);
            }
            if (at(p, "<") || at(p, "(")) e = parse_postfix(p, e, false);
            add(p, n, e);
        }
    } else {
        fail(p, "expected a pattern");
        n = node_new(p, DN_PAT_CONST);
    }
    leave(p);
    return n;
}

static DartNode *parse_pattern_unary(DartParser *p) {
    DartNode *n;
    if ((at(p, "==") || at(p, "!=") || at(p, "<") || at(p, "<=") || at(p, ">")) && !is_at(p, p->pos + 1, ">")) {
        n = node_new(p, DN_PAT_RELATIONAL);
        take(p, n);
        if (is_at(p, n->last, ">") && at(p, "=") && adjacent(p, n->last)) take(p, n);
        add(p, n, parse_binary(p, 6));
        return n;
    }
    n = parse_pattern_primary(p);
    while (!p->failed) {
        if (at(p, "as")) {
            n = wrap(p, DN_PAT_CAST, n);
            take(p, n);
            add(p, n, parse_type(p));
        } else if ((at(p, "?") || at(p, "!")) && !is_at(p, p->pos + 1, ".")) {
            n = wrap(p, DN_PAT_POSTFIX, n);
            take(p, n);
        } else {
            break;
        }
    }
    return n;
}

static DartNode *parse_pattern_and(DartParser *p) {
    DartNode *n = parse_pattern_unary(p);
    while (!p->failed && at(p, "&&")) {
        n = wrap(p, DN_PAT_BINARY, n);
        take(p, n);
        add(p, n, parse_pattern_unary(p));
    }
    return n;
}

static DartNode *parse_pattern(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = parse_pattern_and(p);
    while (!p->failed && at(p, "||")) {
        n = wrap(p, DN_PAT_BINARY, n);
        take(p, n);
        add(p, n, parse_pattern_and(p));
    }
    leave(p);
    return n;
}

// ---- Statements ---------------------------------------------------------------

static DartNode *parse_block(DartParser *p) {
    DartNode *n = node_new(p, DN_BLOCK);
    expect(p, n, "{");
    while (!p->failed && !at(p, "}") && !at_eof(p)) add(p, n, parse_statement(p));
    expect(p, n, "}");
    return n;
}

// Variables after the modifiers and type: a = 1, b, c = 2
static void parse_variable_list(DartParser *p, DartNode *n) {
    while (!p->failed) {
        DartNode *v = node_new(p, DN_VARIABLE);
        expect_name(p, v);
        if (accept(p, v, "=")) add(p, v, parse_expression(p));
        add(p, n, v);
        if (!accept(p, n, ",")) break;
    }
}

static bool is_modifier(DartParser *p, uint32_t i) {
    static const char *const mods[] = {"external", "static", "abstract", "covariant", "late", "final", "const",
                                       "var", "augment", NULL};
    if (kind_at(p, i) != DT_IDENT) return false;
    for (const char *const *m = mods; *m; m++)
        if (is_at(p, i, *m)) return true;
    return false;
}

// A local variable declaration's head: modifiers and an optional type, then
// a name. Used speculatively.
static DartNode *local_variable_head(DartParser *p) {
    DartNode *n = node_new(p, DN_VARIABLES);
    while (at(p, "@")) add(p, n, parse_annotation(p));
    bool any = false;
    while (at(p, "late") || at(p, "final") || at(p, "const") || at(p, "var")) {
        take(p, n);
        any = true;
    }
    if (is_name(p, p->pos) &&
        (is_at(p, p->pos + 1, "=") || is_at(p, p->pos + 1, ";") || is_at(p, p->pos + 1, ",") ||
         is_at(p, p->pos + 1, "in")) &&
        any) {
        return n;
    }
    if (at(p, "await") || at(p, "yield")) {
        fail(p, "not a declaration");
        return n;
    }
    add(p, n, parse_type(p));
    if (!is_name(p, p->pos)) fail(p, "not a declaration");
    if (!p->failed && !any) {
        // Without a modifier, a type and a name must be followed by what a
        // declaration has.
        if (!(is_at(p, p->pos + 1, "=") || is_at(p, p->pos + 1, ";") || is_at(p, p->pos + 1, ",") ||
              is_at(p, p->pos + 1, "in")))
            fail(p, "not a declaration");
    }
    return n;
}

// A local function: [type] name [<T>] ( ... ) body
static DartNode *local_function_head(DartParser *p) {
    DartNode *n = node_new(p, DN_FUNCTION);
    uint32_t save = p->pos;
    while (at(p, "@")) add(p, n, parse_annotation(p));
    if (!(is_name(p, p->pos) && (is_at(p, p->pos + 1, "(") || generic_function_name_at(p, p->pos)))) {
        add(p, n, parse_type(p));
        if (p->failed) return n;
    }
    (void)save;
    expect_name(p, n);
    uint32_t i = p->pos;
    if (is_at(p, i, "<")) {
        DartNode *tp = parse_type_params(p);
        if (p->failed) return n;
        add(p, n, tp);
        i = p->pos;
    }
    if (!is_at(p, i, "(")) {
        fail(p, "not a function");
        return n;
    }
    uint32_t close = matching(p, i);
    if (!close) {
        fail(p, "not a function");
        return n;
    }
    uint32_t a = close + 1;
    if (!(is_at(p, a, "{") || is_at(p, a, "=>") || is_at(p, a, "async") || is_at(p, a, "sync"))) fail(p, "not a function");
    return n;
}

DartNode *dart_parse_for_parts(DartParser *p) {
    DartNode *n = node_new(p, DN_FOR_PARTS);
    expect(p, n, "(");
    // for (var (a, b) in ...) / for (final [a] in ...)
    if ((at(p, "var") || at(p, "final")) &&
        (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, "[") || is_at(p, p->pos + 1, "{") ||
         (kind_at(p, p->pos + 1) == DT_IDENT && is_at(p, p->pos + 2, "(")))) {
        DartNode *d = node_new(p, DN_PATTERN_DECL);
        take(p, d);
        add(p, d, parse_pattern(p));
        add(p, n, d);
        expect(p, n, "in");
        add(p, n, parse_expression(p));
        expect(p, n, ")");
        return n;
    }
    if (at(p, ";")) {
        take(p, n);
    } else {
        DartNode *head = attempt(p, local_variable_head);
        if (head) {
            if (at(p, "in")) {
                // for (var x in xs)
                DartNode *v = node_new(p, DN_VARIABLE);
                expect_name(p, v);
                (void)v;
                DartNode *last = head;
                add(p, last, v);
                add(p, n, head);
                expect(p, n, "in");
                add(p, n, parse_expression(p));
                expect(p, n, ")");
                return n;
            }
            parse_variable_list(p, head);
            if (at(p, "in")) {
                add(p, n, head);
                take(p, n);
                add(p, n, parse_expression(p));
                expect(p, n, ")");
                return n;
            }
            add(p, n, head);
            expect(p, n, ";");
        } else {
            DartNode *e = parse_expression(p);
            if (at(p, "in")) {
                add(p, n, e);
                take(p, n);
                add(p, n, parse_expression(p));
                expect(p, n, ")");
                return n;
            }
            add(p, n, e);
            while (accept(p, n, ",")) add(p, n, parse_expression(p));
            expect(p, n, ";");
        }
    }
    if (!at(p, ";")) add(p, n, parse_expression(p));
    expect(p, n, ";");
    while (!p->failed && !at(p, ")")) {
        add(p, n, parse_expression(p));
        if (!accept(p, n, ",")) break;
    }
    expect(p, n, ")");
    return n;
}

static DartNode *parse_switch_statement(DartParser *p) {
    DartNode *n = node_new(p, DN_SWITCH);
    expect(p, n, "switch");
    expect(p, n, "(");
    add(p, n, parse_expression(p));
    expect(p, n, ")");
    expect(p, n, "{");
    while (!p->failed && !at(p, "}")) {
        DartNode *c = node_new(p, DN_SWITCH_CASE);
        // Labels, then one or more `case p when g:` / `default:`, then statements.
        bool any = false;
        while (!p->failed) {
            if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":") && !at(p, "default")) {
                take(p, c);
                take(p, c);
                continue;
            }
            if (at(p, "case")) {
                take(p, c);
                add(p, c, parse_pattern(p));
                if (at(p, "when")) {
                    DartNode *g = node_new(p, DN_GUARD);
                    take(p, g);
                    add(p, g, parse_expression(p));
                    add(p, c, g);
                }
                expect(p, c, ":");
                any = true;
                continue;
            }
            if (at(p, "default")) {
                take(p, c);
                expect(p, c, ":");
                any = true;
                continue;
            }
            break;
        }
        if (!any) {
            fail(p, "expected 'case' or 'default'");
            break;
        }
        c->sub = (uint16_t)c->n;  // items before the statements
        while (!p->failed && !at(p, "}") && !at(p, "case") && !at(p, "default") &&
               !(kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":") &&
                 (is_at(p, p->pos + 2, "case") || is_at(p, p->pos + 2, "default"))))
            add(p, c, parse_statement(p));
        add(p, n, c);
    }
    expect(p, n, "}");
    return n;
}

static DartNode *parse_statement(DartParser *p) {
    if (!enter(p)) return NULL;
    DartNode *n = NULL;
    if (at(p, "{")) {
        n = parse_block(p);
    } else if (at(p, ";")) {
        n = node_new(p, DN_EMPTY);
        take(p, n);
    } else if (at(p, "if") && is_at(p, p->pos + 1, "(")) {
        n = node_new(p, DN_IF);
        take(p, n);
        take(p, n);
        add(p, n, parse_expression(p));
        if (accept(p, n, "case")) {
            add(p, n, parse_pattern(p));
            if (at(p, "when")) {
                DartNode *g = node_new(p, DN_GUARD);
                take(p, g);
                add(p, g, parse_expression(p));
                add(p, n, g);
            }
        }
        expect(p, n, ")");
        add(p, n, parse_statement(p));
        if (accept(p, n, "else")) add(p, n, parse_statement(p));
    } else if ((at(p, "for") && is_at(p, p->pos + 1, "(")) ||
               (at(p, "await") && is_at(p, p->pos + 1, "for"))) {
        n = node_new(p, DN_FOR);
        if (at(p, "await")) take(p, n);
        take(p, n);
        add(p, n, dart_parse_for_parts(p));
        add(p, n, parse_statement(p));
    } else if (at(p, "while") && is_at(p, p->pos + 1, "(")) {
        n = node_new(p, DN_WHILE);
        take(p, n);
        take(p, n);
        add(p, n, parse_expression(p));
        expect(p, n, ")");
        add(p, n, parse_statement(p));
    } else if (at(p, "do")) {
        n = node_new(p, DN_DO);
        take(p, n);
        add(p, n, parse_statement(p));
        expect(p, n, "while");
        expect(p, n, "(");
        add(p, n, parse_expression(p));
        expect(p, n, ")");
        expect(p, n, ";");
    } else if (at(p, "switch") && is_at(p, p->pos + 1, "(") && !0) {
        // A switch statement, unless it is a switch expression statement
        // (which the analyzer does not allow anyway).
        n = parse_switch_statement(p);
    } else if (at(p, "try")) {
        n = node_new(p, DN_TRY);
        take(p, n);
        add(p, n, parse_block(p));
        while (!p->failed && (at(p, "on") || at(p, "catch"))) {
            DartNode *c = node_new(p, DN_CATCH);
            if (accept(p, c, "on")) add(p, c, parse_type(p));
            if (accept(p, c, "catch")) {
                expect(p, c, "(");
                expect_name(p, c);
                if (accept(p, c, ",")) expect_name(p, c);
                accept(p, c, ",");
                expect(p, c, ")");
            }
            add(p, c, parse_block(p));
            add(p, n, c);
        }
        if (at(p, "finally")) {
            DartNode *c = node_new(p, DN_CATCH);
            take(p, c);
            add(p, c, parse_block(p));
            add(p, n, c);
        }
    } else if (at(p, "return") || at(p, "break") || at(p, "continue") || at(p, "rethrow") ||
               (at(p, "yield") && !is_at(p, p->pos + 1, "=") && !is_at(p, p->pos + 1, "(") &&
                !is_at(p, p->pos + 1, "."))) {
        n = node_new(p, DN_RETURN);
        bool jump = at(p, "break") || at(p, "continue");
        take(p, n);
        if (at(p, "*")) take(p, n);
        if (!at(p, ";")) {
            if (jump) {
                expect_name(p, n);
            } else {
                add(p, n, parse_expression(p));
            }
        }
        expect(p, n, ";");
    } else if (at(p, "assert") && is_at(p, p->pos + 1, "(")) {
        n = node_new(p, DN_ASSERT);
        take(p, n);
        add(p, n, parse_args(p));
        expect(p, n, ";");
    } else if (kind_at(p, p->pos) == DT_IDENT && is_at(p, p->pos + 1, ":") && !is_reserved_text(text_at(p, p->pos))) {
        n = node_new(p, DN_LABELED);
        take(p, n);
        take(p, n);
        add(p, n, parse_statement(p));
    } else if ((at(p, "var") || at(p, "final")) && !(at(p, "final") && attempt_peek(p, local_variable_head)) &&
               (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, "[") || is_at(p, p->pos + 1, "{") ||
                (kind_at(p, p->pos + 1) == DT_IDENT && (is_at(p, p->pos + 2, "(") ||
                                                        (is_at(p, p->pos + 2, "<") && 0))))) {
        n = node_new(p, DN_PATTERN_DECL);
        take(p, n);
        add(p, n, parse_pattern(p));
        expect(p, n, "=");
        add(p, n, parse_expression(p));
        expect(p, n, ";");
    } else {
        DartNode *head = NULL;
        bool maybe_decl = at(p, "@") || kind_at(p, p->pos) == DT_IDENT || at(p, "(");
        if (maybe_decl) {
            DartNode *f = attempt(p, local_function_head);
            if (f) {
                n = node_new(p, DN_LOCAL_FUNCTION);
                // Rebuild: the head was parsed speculatively; parse for real.
                p->pos = f->first;
                DartNode *fn = node_new(p, DN_FUNCTION);
                while (at(p, "@")) add(p, fn, parse_annotation(p));
                if (!(is_name(p, p->pos) && (is_at(p, p->pos + 1, "(") || generic_function_name_at(p, p->pos))))
                    add(p, fn, parse_type(p));
                expect_name(p, fn);
                if (at(p, "<")) add(p, fn, parse_type_params(p));
                add(p, fn, parse_params(p));
                add(p, fn, parse_function_body(p, true));
                add(p, n, fn);
                leave(p);
                return n;
            }
            head = attempt(p, local_variable_head);
        }
        if (head) {
            n = node_new(p, DN_LOCAL_VARS);
            parse_variable_list(p, head);
            add(p, n, head);
            expect(p, n, ";");
        } else {
            n = node_new(p, DN_EXPR_STMT);
            add(p, n, parse_expression(p));
            expect(p, n, ";");
        }
    }
    leave(p);
    return n;
}

// ---- Declarations ---------------------------------------------------------------

static DartNode *parse_function_body(DartParser *p, bool expression_needs_semicolon) {
    DartNode *n = node_new(p, DN_FUNCTION_BODY);
    if (at(p, "async") || at(p, "sync")) {
        take(p, n);
        accept(p, n, "*");
    }
    if (at(p, "=>")) {
        n->sub = 1;
        take(p, n);
        add(p, n, parse_expression(p));
        if (expression_needs_semicolon) expect(p, n, ";");
    } else if (at(p, "{")) {
        n->sub = 2;
        add(p, n, parse_block(p));
    } else if (at(p, ";")) {
        n->sub = 0;
        take(p, n);
    } else if (at(p, "native")) {
        n->sub = 3;
        take(p, n);
        if (kind_at(p, p->pos) == DT_STRING) add(p, n, parse_strings(p));
        expect(p, n, ";");
    } else {
        fail(p, "expected a function body");
    }
    return n;
}

static DartNode *parse_initializers(DartParser *p) {
    DartNode *n = node_new(p, DN_INITIALIZERS);
    expect(p, n, ":");
    while (!p->failed) {
        if (at(p, "assert") && is_at(p, p->pos + 1, "(")) {
            DartNode *a = node_new(p, DN_ASSERT);
            take(p, a);
            add(p, a, parse_args(p));
            add(p, n, a);
        } else {
            add(p, n, parse_expression(p));
        }
        if (!accept(p, n, ",")) break;
    }
    return n;
}

static DartNode *parse_header_clause(DartParser *p) {
    DartNode *n = node_new(p, DN_HEADER_CLAUSE);
    take(p, n);
    while (!p->failed) {
        add(p, n, parse_type(p));
        if (!accept(p, n, ",")) break;
    }
    return n;
}

static DartNode *parse_class_body(DartParser *p, StrView name) {
    DartNode *n = node_new(p, DN_CLASS_BODY);
    expect(p, n, "{");
    while (!p->failed && !at(p, "}") && !at_eof(p)) {
        if (at(p, ";")) {
            DartNode *e = node_new(p, DN_EMPTY);
            take(p, e);
            add(p, n, e);
            continue;
        }
        add(p, n, parse_member(p, name, false));
    }
    expect(p, n, "}");
    return n;
}

static DartNode *parse_enum_body(DartParser *p, StrView name) {
    DartNode *n = node_new(p, DN_ENUM_BODY);
    expect(p, n, "{");
    while (!p->failed && !at(p, "}") && !at(p, ";")) {
        DartNode *v = node_new(p, DN_ENUM_VALUE);
        while (at(p, "@")) add(p, v, parse_annotation(p));
        expect_name(p, v);
        if (at(p, "<")) add(p, v, parse_type_args(p));
        if (at(p, ".")) {
            take(p, v);
            expect_name(p, v);
        }
        if (at(p, "(")) add(p, v, parse_args(p));
        add(p, n, v);
        if (!accept(p, n, ",")) break;
    }
    if (accept(p, n, ";")) {
        n->sub = 1;
        while (!p->failed && !at(p, "}") && !at_eof(p)) add(p, n, parse_member(p, name, false));
    }
    expect(p, n, "}");
    return n;
}

static bool at_class_keyword_start(DartParser *p) {
    uint32_t i = p->pos;
    while (is_at(p, i, "abstract") || is_at(p, i, "base") || is_at(p, i, "interface") || is_at(p, i, "final") ||
           is_at(p, i, "sealed") || is_at(p, i, "mixin") || is_at(p, i, "augment") || is_at(p, i, "macro")) {
        if (is_at(p, i, "mixin") && !is_at(p, i + 1, "class")) return kind_at(p, i + 1) == DT_IDENT;
        i++;
    }
    return is_at(p, i, "class");
}

static DartNode *parse_class_like(DartParser *p, DartNode *n) {
    n->kind = DN_CLASS;
    StrView name = {0};
    // Modifiers and the keyword.
    while (!p->failed && !(at(p, "class") || at(p, "enum") || at(p, "extension") ||
                           (at(p, "mixin") && !is_at(p, p->pos + 1, "class")))) {
        take(p, n);
    }
    if (at(p, "extension")) {
        n->sub = 2;
        take(p, n);
        if (at(p, "type") && kind_at(p, p->pos + 1) == DT_IDENT) {
            n->sub = 3;
            take(p, n);
            accept(p, n, "const");
            name = text_at(p, p->pos);
            expect_name(p, n);
            if (at(p, "<")) add(p, n, parse_type_params(p));
            if (at(p, ".")) {
                take(p, n);
                expect_name(p, n);
            }
            DartNode *rep = node_new(p, DN_PARAMS);
            expect(p, rep, "(");
            DartNode *param = node_new(p, DN_PARAM);
            while (at(p, "@")) add(p, param, parse_annotation(p));
            accept(p, param, "final");
            add(p, param, parse_type(p));
            expect_name(p, param);
            add(p, rep, param);
            accept(p, rep, ",");
            expect(p, rep, ")");
            add(p, n, rep);
        } else {
            if (!at(p, "on") && !at(p, "<")) {
                name = text_at(p, p->pos);
                expect_name(p, n);
            }
            if (at(p, "<")) add(p, n, parse_type_params(p));
        }
    } else {
        n->sub = at(p, "enum") ? 4 : at(p, "mixin") ? 1 : 0;
        take(p, n);
        name = text_at(p, p->pos);
        expect_name(p, n);
        if (at(p, "<")) add(p, n, parse_type_params(p));
    }
    if (at(p, "=")) {
        // class A = B with C;
        take(p, n);
        add(p, n, parse_type(p));
        while (at(p, "with") || at(p, "implements")) add(p, n, parse_header_clause(p));
        expect(p, n, ";");
        return n;
    }
    while (!p->failed && (at(p, "extends") || at(p, "with") || at(p, "implements") || at(p, "on")))
        add(p, n, parse_header_clause(p));
    if (n->sub == 4) {
        add(p, n, parse_enum_body(p, name));
    } else if (at(p, ";") && n->sub == 3) {
        take(p, n);
    } else {
        add(p, n, parse_class_body(p, name));
    }
    return n;
}

static DartNode *parse_directive(DartParser *p, DartNode *n) {
    n->kind = DN_DIRECTIVE;
    take(p, n);  // library / import / export / part
    if (is_at(p, n->last, "part") && at(p, "of")) {
        take(p, n);
        if (kind_at(p, p->pos) == DT_STRING) {
            add(p, n, parse_strings(p));
        } else {
            expect_name(p, n);
            while (at(p, ".")) {
                take(p, n);
                expect_name(p, n);
            }
        }
        expect(p, n, ";");
        return n;
    }
    if (is_at(p, n->last, "library")) {
        if (!at(p, ";")) {
            expect_name(p, n);
            while (at(p, ".")) {
                take(p, n);
                expect_name(p, n);
            }
        }
        expect(p, n, ";");
        return n;
    }
    add(p, n, parse_strings(p));
    while (at(p, "if")) {
        DartNode *c = node_new(p, DN_CONFIGURATION);
        take(p, c);
        expect(p, c, "(");
        expect_name(p, c);
        while (at(p, ".")) {
            take(p, c);
            expect_name(p, c);
        }
        if (accept(p, c, "==")) add(p, c, parse_strings(p));
        expect(p, c, ")");
        add(p, c, parse_strings(p));
        add(p, n, c);
    }
    accept(p, n, "deferred");
    if (accept(p, n, "as")) expect_name(p, n);
    while (at(p, "show") || at(p, "hide")) {
        DartNode *c = node_new(p, DN_COMBINATOR);
        take(p, c);
        while (!p->failed) {
            expect_name(p, c);
            if (!accept(p, c, ",")) break;
        }
        add(p, n, c);
    }
    expect(p, n, ";");
    return n;
}

static DartNode *parse_typedef(DartParser *p, DartNode *n) {
    n->kind = DN_TYPEDEF;
    take(p, n);
    // typedef Name<T> = Type;  or  typedef R Name<T>(params);
    uint32_t i = p->pos;
    bool new_style = false;
    if (kind_at(p, i) == DT_IDENT) {
        uint32_t j = i + 1;
        if (is_at(p, j, "<")) {
            int depth = 0;
            for (; j < ntoks(p); j++) {
                if (is_at(p, j, "<")) depth++;
                else if (is_at(p, j, ">") && --depth == 0) break;
                else if (is_at(p, j, ";")) break;
            }
            j++;
        }
        new_style = is_at(p, j, "=");
    }
    if (new_style) {
        n->sub = 1;
        expect_name(p, n);
        if (at(p, "<")) add(p, n, parse_type_params(p));
        expect(p, n, "=");
        add(p, n, parse_type(p));
    } else {
        if (!(kind_at(p, p->pos) == DT_IDENT && (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, "<"))))
            add(p, n, parse_type(p));
        expect_name(p, n);
        if (at(p, "<")) add(p, n, parse_type_params(p));
        add(p, n, parse_params(p));
    }
    expect(p, n, ";");
    return n;
}

// A member or top-level declaration other than directives and types.
static DartNode *parse_member(DartParser *p, StrView class_name, bool top_level) {
    if (!enter(p)) return NULL;
    DartNode *n = node_new(p, DN_FUNCTION);
    while (at(p, "@")) add(p, n, parse_annotation(p));
    if (top_level) {
        if ((at(p, "import") || at(p, "export") || at(p, "part") || at(p, "library")) &&
            (kind_at(p, p->pos + 1) == DT_STRING || is_at(p, p->pos + 1, "of") ||
             (is_at(p, p->pos, "library") && (kind_at(p, p->pos + 1) == DT_IDENT || is_at(p, p->pos + 1, ";"))))) {
            parse_directive(p, n);
            leave(p);
            return n;
        }
        if (at_class_keyword_start(p) || (at(p, "enum") && kind_at(p, p->pos + 1) == DT_IDENT) ||
            (at(p, "mixin") && kind_at(p, p->pos + 1) == DT_IDENT) ||
            (at(p, "extension") && (kind_at(p, p->pos + 1) == DT_IDENT || is_at(p, p->pos + 1, "<"))) ||
            ((at(p, "base") || at(p, "augment")) && is_at(p, p->pos + 1, "mixin"))) {
            parse_class_like(p, n);
            leave(p);
            return n;
        }
        if (at(p, "typedef")) {
            parse_typedef(p, n);
            leave(p);
            return n;
        }
    }
    // Modifiers.
    bool is_var = false, factory = false;
    for (;;) {
        if (at(p, "factory")) {
            factory = true;
            take(p, n);
            continue;
        }
        if (is_modifier(p, p->pos) && !is_at(p, p->pos + 1, "=") && !is_at(p, p->pos + 1, ";") &&
            !is_at(p, p->pos + 1, ".") && !is_at(p, p->pos + 1, ",")) {
            if (at(p, "var") || at(p, "final") || at(p, "const") || at(p, "late")) is_var = true;
            if (at(p, "const") && !top_level && class_name.len &&
                (sv_eq(text_at(p, p->pos + 1), class_name) || is_at(p, p->pos + 1, "new")) &&
                (is_at(p, p->pos + 2, "(") || is_at(p, p->pos + 2, "."))) {
                // const constructor
                take(p, n);
                is_var = false;
                continue;
            }
            take(p, n);
            continue;
        }
        break;
    }
    // Constructors: Name(…) / Name.named(…) / new(…) / factory …
    if (!top_level && class_name.len &&
        ((sv_eq(text_at(p, p->pos), class_name) && (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, "."))) ||
         (at(p, "new") && (is_at(p, p->pos + 1, "(") || is_at(p, p->pos + 1, ".") ||
                           (kind_at(p, p->pos + 1) == DT_IDENT && is_at(p, p->pos + 2, "(")))) ||
         (factory && (kind_at(p, p->pos) == DT_IDENT || at(p, "(") || at(p, "."))))) {
        n->sub = 1;
        if (!at(p, "(") && !at(p, ".")) take(p, n);
        if (at(p, ".")) {
            take(p, n);
            expect_name(p, n);
        } else if (is_at(p, n->last, "new") && kind_at(p, p->pos) == DT_IDENT) {
            take(p, n);
        }
        add(p, n, parse_params(p));
        if (at(p, ":")) add(p, n, parse_initializers(p));
        if (at(p, "=")) {
            // factory A() = B<T>.named;
            DartNode *body = node_new(p, DN_FUNCTION_BODY);
            body->sub = 4;
            take(p, body);
            add(p, body, parse_type(p));
            if (at(p, ".")) {
                take(p, body);
                expect_name(p, body);
            }
            expect(p, body, ";");
            add(p, n, body);
        } else {
            add(p, n, parse_function_body(p, true));
        }
        leave(p);
        return n;
    }
    // Return type or variable type.
    bool has_type = false;
    {
        uint32_t i = p->pos;
        bool name_next = kind_at(p, i) == DT_IDENT &&
                         (is_at(p, i + 1, "(") || is_at(p, i + 1, "=") || is_at(p, i + 1, ";") || is_at(p, i + 1, ",") ||
                          (!is_var && generic_function_name_at(p, i)));
        bool getter_setter = (at(p, "get") || at(p, "set")) && kind_at(p, i + 1) == DT_IDENT &&
                             !is_at(p, i + 1, "(");
        bool op = at(p, "operator") && kind_at(p, i + 1) == DT_OP && !is_at(p, i + 1, "(") && !is_at(p, i + 1, "=") &&
                  !is_at(p, i + 1, ";") && !is_at(p, i + 1, ",");
        if (!name_next && !getter_setter && !op) {
            add(p, n, parse_type(p));
            has_type = true;
        }
    }
    (void)has_type;
    if ((at(p, "get") || at(p, "set")) && kind_at(p, p->pos + 1) == DT_IDENT && !is_at(p, p->pos + 1, "(")) {
        bool getter = at(p, "get");
        take(p, n);
        expect_name(p, n);
        if (!getter) add(p, n, parse_params(p));
        add(p, n, parse_function_body(p, true));
        leave(p);
        return n;
    }
    if (at(p, "operator") && kind_at(p, p->pos + 1) == DT_OP && !is_at(p, p->pos + 1, "(") &&
        !is_at(p, p->pos + 1, ";") && !is_at(p, p->pos + 1, "=") && !is_at(p, p->pos + 1, ",")) {
        take(p, n);
        // The operator itself: [] []= == ~/ unary- > >> >>> ...
        if (at(p, "[")) {
            take(p, n);
            expect(p, n, "]");
            if (at(p, "=") && adjacent(p, p->pos - 1)) take(p, n);
        } else {
            take(p, n);
            if (is_at(p, n->last, ">")) {
                while (at(p, ">") && adjacent(p, p->pos - 1)) take(p, n);
                if (at(p, "=") && adjacent(p, p->pos - 1)) take(p, n);
            }
        }
        if (at(p, "<")) add(p, n, parse_type_params(p));
        add(p, n, parse_params(p));
        add(p, n, parse_function_body(p, true));
        leave(p);
        return n;
    }
    if (kind_at(p, p->pos) == DT_IDENT && (is_at(p, p->pos + 1, "(") || generic_function_name_at(p, p->pos)) &&
        !is_var) {
        take(p, n);
        if (at(p, "<")) add(p, n, parse_type_params(p));
        add(p, n, parse_params(p));
        add(p, n, parse_function_body(p, true));
        leave(p);
        return n;
    }
    // Variables.
    n->kind = DN_VARIABLES;
    parse_variable_list(p, n);
    expect(p, n, ";");
    leave(p);
    return n;
}

DartNode *dart_parse_unit(DartSource *src, Arena *arena) {
    DartParser p = {0};
    p.src = src;
    p.arena = arena;
    DartNode *unit = node_new(&p, DN_UNIT);
    if (kind_at(&p, 0) == DT_SCRIPT) take(&p, unit);
    while (!p.failed && !at_eof(&p)) {
        if (at(&p, ";")) {
            DartNode *e = node_new(&p, DN_EMPTY);
            take(&p, e);
            add(&p, unit, e);
            continue;
        }
        add(&p, unit, parse_member(&p, sv_make("", 0), true));
    }
    if (p.failed) return NULL;
    add_tok(&p, unit, p.pos);  // EOF: carries the trailing comments
    return unit;
}

const char *dart_kind_name(int kind) {
    static const char *const names[DN_KIND_COUNT] = {
        "token_list", "unit", "directive", "combinator", "configuration", "annotation", "class", "header_clause",
        "class_body", "enum_body", "enum_value", "typedef", "function", "function_body", "initializers",
        "variables", "variable", "representation", "type", "type_args", "type_params", "type_param", "params",
        "param", "record_type_fields", "block", "expr_stmt", "local_vars", "local_function", "if", "for",
        "for_parts", "while", "do", "switch", "switch_case", "try", "catch", "return", "assert", "labeled",
        "empty", "pattern_decl", "atom", "string", "adjacent", "interp", "binary", "prefix", "postfix",
        "conditional", "assign", "cascade", "cascade_section", "property", "index", "call", "args", "named",
        "list", "map", "map_entry", "spread", "if_element", "for_element", "null_aware_element", "record",
        "paren", "func_expr", "new", "throw", "switch_expr", "switch_expr_case", "type_expr", "dot_shorthand",
        "pat_binary", "pat_relational", "pat_cast", "pat_postfix", "pat_var", "pat_const", "pat_list", "pat_map",
        "pat_map_entry", "pat_record", "pat_field", "pat_object", "pat_paren", "pat_rest", "guard"};
    return kind >= 0 && kind < DN_KIND_COUNT && names[kind] ? names[kind] : "?";
}
