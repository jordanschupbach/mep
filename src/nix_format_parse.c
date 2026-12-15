// The formatter grammar follows nixfmt's lexer and parser. Backtracking
// restores the input position and pending trivia together.
#include "nix_format_parse.h"

#include "nix_format_expr.h"
#include "nix_format_string.h"

typedef NixFmtExpr Expr;
typedef NixFmtTerm Term;
typedef NixFmtParam Param;
typedef NixFmtLeaf Leaf;
typedef NixFmtWhole Whole;
typedef NixFmtAnnHdr AnnHdr;
typedef NixFmtSyntaxStringPart StringPart;
typedef NixFmtPathAnn PathAnn;
typedef NixFmtStrAnn StrAnn;
typedef NixFmtInterpAnn InterpAnn;
typedef NixFmtSimpleSel SimpleSel;
typedef NixFmtSelector Selector;
typedef NixFmtBinder Binder;
typedef NixFmtParamAttr ParamAttr;
typedef NixFmtStrLine StrLine;
typedef const Expr *ExprP;
typedef const Term *TermP;
typedef const Param *ParamP;

typedef ARRAY(size_t) LineStarts;
typedef ARRAY(StringPart) Parts;
typedef ARRAY(StrLine) Lines;
typedef ARRAY(Selector) Selectors;
typedef ARRAY(SimpleSel) SimpleSels;
typedef ARRAY(ParamAttr) ParamAttrs;
typedef ARRAY(NixFmtTermItem) TermItems;
typedef ARRAY(NixFmtBinderItem) BinderItems;

enum { MAX_PARSE_DEPTH = 300 };

typedef struct Saved {
    size_t pos;
    NixFmtTriviaSpan pending;
} Saved;

typedef struct Reader {
    Arena *arena;
    StrView source;
    size_t pos;
    size_t far;
    NixFmtTriviaSpan pending;
    LineStarts line_starts;
    bool strict;
    bool too_deep;
    int depth;
} Reader;

static bool expression(Reader *r, ExprP *out);
static bool term(Reader *r, TermP *out);
static bool read_set(Reader *r, Term *t);
static bool read_list(Reader *r, Term *t);

static Saved save(const Reader *r) {
    return (Saved){r->pos, r->pending};
}

static void restore(Reader *r, Saved checkpoint) {
    r->pos = checkpoint.pos;
    r->pending = checkpoint.pending;
}

static bool at_end(const Reader *r) {
    return r->pos >= r->source.len;
}

static char byte_at(const Reader *r, size_t ahead) {
    const size_t pos = r->pos + ahead;
    return pos < r->source.len ? r->source.ptr[pos] : '\0';
}

static bool literal(Reader *r, StrView text) {
    if (text.len > r->source.len - r->pos || !sv_starts_with(sv_tail(r->source, r->pos), text)) return false;
    r->pos += text.len;
    return true;
}

static void fail(Reader *r) {
    if (r->pos > r->far) r->far = r->pos;
}

static void skip_horizontal(Reader *r) {
    r->pos = nixfmt_horizontal_end(r->source, r->pos);
}

static int line_at(const Reader *r, size_t pos) {
    size_t lo = 0, hi = r->line_starts.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (r->line_starts.items[mid] <= pos) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo;
}

static NixFmtTriviaSpan read_trivia(Reader *r, StrView *trailing) {
    NixFmtTriviaRun run = nixfmt_read_trivia(r->source, &r->pos, r->line_starts.items, r->line_starts.len,
                                            trailing != NULL);
    if (trailing) *trailing = nixfmt_syntax_text(r->arena, str_view(&run.trailing));
    const NixFmtTriviaSpan result = nixfmt_syntax_trivia(r->arena, &run);
    nixfmt_trivia_free(&run);
    return result;
}

static Saved start_lexeme(Reader *r) {
    const Saved checkpoint = save(r);
    r->pending = (NixFmtTriviaSpan){0};
    return checkpoint;
}

static bool finish_lexeme(Reader *r, Saved checkpoint, AnnHdr *ann, bool ok) {
    if (!ok) {
        restore(r, checkpoint);
        fail(r);
        return false;
    }
    skip_horizontal(r);
    r->pending = read_trivia(r, &ann->trail);
    ann->line = r->strict ? 1 : line_at(r, checkpoint.pos);
    ann->pre = checkpoint.pending;
    return true;
}

static bool symbol(Reader *r, Leaf *leaf, NixFmtTokenKind tok, const char *text) {
    leaf->tok = tok;
    const Saved checkpoint = start_lexeme(r);
    const bool ok = literal(r, sv_from_cstr(text));
    return finish_lexeme(r, checkpoint, &leaf->ann, ok);
}

static bool reserved(Reader *r, Leaf *leaf, NixFmtTokenKind tok, const char *text) {
    leaf->tok = tok;
    const Saved checkpoint = start_lexeme(r);
    // A reserved word must end before the next identifier or path byte.
    const bool ok = literal(r, sv_from_cstr(text)) && !at_end(r) && byte_at(r, 0) != '\'' &&
                    nixfmt_path_text_end(r->source, r->pos) == r->pos;
    return finish_lexeme(r, checkpoint, &leaf->ann, ok);
}

static bool read_value(Reader *r, Leaf *leaf, NixFmtTokenKind tok) {
    leaf->tok = tok;
    const Saved checkpoint = start_lexeme(r);
    const bool ok = nixfmt_scan_value(r->source, &r->pos, tok, &leaf->text);
    return finish_lexeme(r, checkpoint, &leaf->ann, ok);
}

static void *copy_items(Arena *arena, const void *source, size_t count, size_t element_size) {
    if (!count) return NULL;
    const size_t size = xmul(count, element_size);
    void *copy = arena_alloc(arena, size);
    memcpy(copy, source, size);
    return copy;
}

// Finish a temporary array with immutable arena storage.
#define FREEZE(type, array) \
    ((type){copy_items(r->arena, (array).items, (array).len, sizeof(*(array).items)), (array).len})

static bool interpolation(Reader *r, StringPart *out) {
    if (byte_at(r, 0) != '$' || byte_at(r, 1) != '{') return false;
    const Saved checkpoint = save(r);
    r->pos += 2;
    skip_horizontal(r);
    r->pending = read_trivia(r, NULL);

    // Strict layout retains the line numbers within interpolations.
    const bool strict = r->strict;
    r->strict = false;
    ExprP expr = NULL;
    const bool ok = expression(r, &expr) && byte_at(r, 0) == '}';
    r->strict = strict;
    if (!ok) {
        fail(r);
        restore(r, checkpoint);
        return false;
    }
    ++r->pos;
    Whole *whole = arena_alloc(r->arena, sizeof(*whole));
    *whole = (Whole){expr, r->pending};
    r->pending = checkpoint.pending;
    *out = (StringPart){.interp = true, .whole = whole};
    return true;
}

static bool path_text(Reader *r, StringPart *out) {
    const size_t start = r->pos;
    r->pos = nixfmt_path_text_end(r->source, start);
    if (r->pos == start) return false;
    *out = (StringPart){.text = sv_sub(r->source, start, r->pos - start)};
    return true;
}

static bool path(Reader *r, PathAnn *out) {
    const Saved checkpoint = start_lexeme(r);
    Parts parts = ARRAY_INIT;
    StringPart part;
    if (path_text(r, &part)) array_push(&parts, part);
    bool ok = false;
    while (byte_at(r, 0) == '/' && byte_at(r, 1) != '/') {
        const size_t start = r->pos++;
        const size_t previous_count = parts.len;
        array_push(&parts, ((StringPart){.text = SV_LIT("/")}));
        if (!path_text(r, &part) && !interpolation(r, &part)) {
            r->pos = start;
            parts.len = previous_count;
            break;
        }
        do {
            array_push(&parts, part);
        } while (path_text(r, &part) || interpolation(r, &part));
        ok = true;
    }
    if (ok) {
        const StrLine line = {parts.items, parts.len};
        const NixFmtStrLines normalized =
            nixfmt_normalize_string(r->arena, (NixFmtStrLines){&line, 1}, NIX_FMT_STRING_PATH, NULL);
        out->parts = normalized.items[0];
    }
    array_free(&parts);
    return finish_lexeme(r, checkpoint, &out->ann, ok);
}

static void read_string_parts(Reader *r, Parts *parts, bool indented) {
    for (;;) {
        const size_t start = r->pos;
        r->pos = nixfmt_string_text_end(r->source, start, indented);
        StringPart part;
        if (r->pos != start) part = (StringPart){.text = sv_sub(r->source, start, r->pos - start)};
        else if (!interpolation(r, &part)) break;
        array_push(parts, part);
    }
}

static bool double_quoted(Reader *r, NixFmtStrLines *out) {
    const size_t start = r->pos;
    if (byte_at(r, 0) != '"') return false;
    ++r->pos;
    Parts parts = ARRAY_INIT;
    read_string_parts(r, &parts, false);
    const bool closed = byte_at(r, 0) == '"';
    if (closed) {
        ++r->pos;
        const StrLine line = {parts.items, parts.len};
        *out = nixfmt_normalize_string(r->arena, (NixFmtStrLines){&line, 1}, NIX_FMT_STRING_SIMPLE, NULL);
    } else r->pos = start;
    array_free(&parts);
    return closed;
}

static bool uri(Reader *r, NixFmtStrLines *out) {
    const size_t start = r->pos;
    r->pos = nixfmt_uri_end(r->source, start);
    if (r->pos == start) return false;
    StringPart *part = arena_alloc(r->arena, sizeof(*part));
    *part = (StringPart){.text = sv_sub(r->source, start, r->pos - start)};
    StrLine *line = arena_alloc(r->arena, sizeof(*line));
    *line = (StrLine){part, 1};
    *out = (NixFmtStrLines){line, 1};
    return true;
}

static bool indented_string(Reader *r, NixFmtStrLines *out, bool *simple) {
    const size_t start = r->pos;
    if (!literal(r, SV_LIT("''"))) return false;
    Lines lines = ARRAY_INIT;
    Parts parts = ARRAY_INIT;
    for (;;) {
        read_string_parts(r, &parts, true);
        array_push(&lines, FREEZE(StrLine, parts));
        array_clear(&parts);
        if (byte_at(r, 0) != '\n') break;
        ++r->pos;
    }
    const bool closed = literal(r, SV_LIT("''"));
    if (closed)
        *out = nixfmt_normalize_string(r->arena, (NixFmtStrLines){lines.items, lines.len}, NIX_FMT_STRING_INDENTED, simple);
    else r->pos = start;
    array_free(&parts);
    array_free(&lines);
    return closed;
}

static bool read_string(Reader *r, Term *term_out) {
    StrAnn str = {0};
    Saved checkpoint = start_lexeme(r);
    bool ok = double_quoted(r, &str.lines) || uri(r, &str.lines);
    if (finish_lexeme(r, checkpoint, &str.ann, ok)) {
        term_out->kind = NIX_FMT_TERM_SIMPLE_STRING;
        term_out->str = str;
        return true;
    }
    bool simple = false;
    checkpoint = start_lexeme(r);
    ok = indented_string(r, &str.lines, &simple);
    if (!finish_lexeme(r, checkpoint, &str.ann, ok)) return false;
    term_out->kind = simple ? NIX_FMT_TERM_SIMPLE_STRING : NIX_FMT_TERM_INDENTED_STRING;
    term_out->str = str;
    return true;
}

static bool parens(Reader *r, Term *t) {
    Saved sv = save(r);
    Leaf open = {0}, close = {0};
    ExprP e = {0};
    if (!symbol(r, &open, NIX_FMT_TOK_PAREN_OPEN, "(")) return false;
    if (!expression(r, &e) || !symbol(r, &close, NIX_FMT_TOK_PAREN_CLOSE, ")")) {
        restore(r, sv);
        return false;
    }
    t->kind = NIX_FMT_TERM_PARENTHESIZED;
    t->open = open;
    t->close = close;
    t->paren = e;
    return true;
}

static bool simple_selector(Reader *r, SimpleSel *s, bool restricted) {
    if (read_value(r, &s->id, NIX_FMT_TOK_IDENTIFIER)) {
        s->kind = NIX_FMT_SIMPLE_SEL_ID;
        return true;
    }
    {
        Saved sv = save(r);
        InterpAnn ia = {0};
        const Saved lexeme = start_lexeme(r);
        if (finish_lexeme(r, lexeme, &ia.ann, interpolation(r, &ia.part))) {
            const Expr *e = ia.part.whole->e;
            if (!restricted || (e->kind == NIX_FMT_EXPR_TERM && e->term->kind == NIX_FMT_TERM_SIMPLE_STRING)) {
                s->kind = NIX_FMT_SIMPLE_SEL_INTERP;
                s->interp = ia;
                return true;
            }
            restore(r, sv);
        }
    }
    StrAnn sa = {0};
    const Saved lexeme = start_lexeme(r);
    if (finish_lexeme(r, lexeme, &sa.ann, double_quoted(r, &sa.lines))) {
        s->kind = NIX_FMT_SIMPLE_SEL_STR;
        s->str = sa;
        return true;
    }
    return false;
}

static bool read_selector(Reader *r, Selector *sel, bool with_dot) {
    Saved sv = save(r);
    if (with_dot) {
        Leaf dot = {0};
        if (!symbol(r, &dot, NIX_FMT_TOK_DOT, ".")) return false;
        sel->dot = (NixFmtOptionalLeaf){dot, true};
    }
    {
        Saved look = save(r);
        PathAnn pa = {0};
        const bool is_path = path(r, &pa);
        restore(r, look);
        if (is_path) {
            restore(r, sv);
            return false;
        }
    }
    if (!simple_selector(r, &sel->sel, false)) {
        restore(r, sv);
        return false;
    }
    return true;
}

static bool selector_path(Reader *r, NixFmtSelectors *sels) {
    Selectors values = ARRAY_INIT;
    Selector first = {0};
    if (!read_selector(r, &first, false)) return false;
    array_push(&values, first);
    for (;;) {
        Selector next = {0};
        if (!read_selector(r, &next, true)) break;
        array_push(&values, next);
    }
    *sels = FREEZE(NixFmtSelectors, values);
    array_free(&values);
    return true;
}

static bool simple_term(Reader *r, Term *t) {
    if (read_string(r, t)) return true;
    {
        PathAnn pa = {0};
        if (path(r, &pa)) {
            t->kind = NIX_FMT_TERM_PATH;
            t->path = pa;
            return true;
        }
    }
    if (read_value(r, &t->leaf, NIX_FMT_TOK_ENV_PATH) || read_value(r, &t->leaf, NIX_FMT_TOK_FLOAT) ||
        read_value(r, &t->leaf, NIX_FMT_TOK_INTEGER) || read_value(r, &t->leaf, NIX_FMT_TOK_IDENTIFIER)) {
        t->kind = NIX_FMT_TERM_TOKEN;
        return true;
    }
    if (parens(r, t)) return true;
    if (read_set(r, t)) return true;
    return read_list(r, t);
}

static bool term_inner(Reader *r, TermP *out) {
    Term *t = arena_calloc(r->arena, 1, sizeof(*t));
    if (!simple_term(r, t)) return false;
    Selectors sels = ARRAY_INIT;
    for (;;) {
        Selector s = {0};
        if (!read_selector(r, &s, true)) break;
        array_push(&sels, s);
    }
    if (sels.len == 0) {
        array_free(&sels);
        *out = t;
        return true;
    }
    Term *sel = arena_calloc(r->arena, 1, sizeof(*sel));
    sel->kind = NIX_FMT_TERM_SELECTION;
    sel->sel_term = t;
    sel->sels = FREEZE(NixFmtSelectors, sels);
    array_free(&sels);
    {
        Saved sv2 = save(r);
        Leaf kw = {0};
        TermP def = {0};
        if (reserved(r, &kw, NIX_FMT_TOK_K_OR, "or")) {
            if (term(r, &def)) {
                sel->or_kw = (NixFmtOptionalLeaf){kw, true};
                sel->or_def = def;
            } else {
                restore(r, sv2);
            }
        }
    }
    *out = sel;
    return true;
}

static bool term(Reader *r, TermP *out) {
    if (++r->depth > MAX_PARSE_DEPTH) r->too_deep = true;
    const bool ok = r->depth <= MAX_PARSE_DEPTH && term_inner(r, out);
    --r->depth;
    return ok;
}

static bool inherit_binding(Reader *r, Binder *b) {
    Saved sv = save(r);
    if (!reserved(r, &b->kw, NIX_FMT_TOK_K_INHERIT, "inherit")) return false;
    b->kind = NIX_FMT_BINDER_INHERIT;
    {
        Term *from = arena_calloc(r->arena, 1, sizeof(*from));
        if (parens(r, from)) b->from = from;
    }
    SimpleSels ids = ARRAY_INIT;
    for (;;) {
        SimpleSel s = {0};
        if (!simple_selector(r, &s, true)) break;
        array_push(&ids, s);
    }
    b->ids = FREEZE(NixFmtSimpleSels, ids);
    array_free(&ids);
    if (!symbol(r, &b->semi, NIX_FMT_TOK_SEMICOLON, ";")) {
        restore(r, sv);
        return false;
    }
    return true;
}

static bool assignment(Reader *r, Binder *b) {
    Saved sv = save(r);
    b->kind = NIX_FMT_BINDER_ASSIGNMENT;
    NixFmtSelectors sels = {0};
    if (!selector_path(r, &sels) || !symbol(r, &b->eq, NIX_FMT_TOK_ASSIGN, "=") || !expression(r, &b->rhs) ||
        !symbol(r, &b->semi, NIX_FMT_TOK_SEMICOLON, ";")) {
        restore(r, sv);
        *b = (Binder){0};
        return false;
    }
    b->sels = sels;
    return true;
}

static bool binder(Reader *r, Binder *b) {
    if (assignment(r, b)) return true;
    *b = (Binder){0};
    return inherit_binding(r, b);
}

static void read_binder_items(Reader *r, BinderItems *items) {
    for (;;) {
        if (r->pending.count) {
            array_push(items, ((NixFmtBinderItem){.comments = true, .trivia = r->pending}));
            r->pending = (NixFmtTriviaSpan){0};
            continue;
        }
        NixFmtBinderItem item = {0};
        if (!binder(r, &item.value)) break;
        array_push(items, item);
    }
}

static void read_term_items(Reader *r, TermItems *items) {
    for (;;) {
        if (r->pending.count) {
            array_push(items, ((NixFmtTermItem){.comments = true, .trivia = r->pending}));
            r->pending = (NixFmtTriviaSpan){0};
            continue;
        }
        NixFmtTermItem item = {0};
        if (!term(r, &item.value)) break;
        array_push(items, item);
    }
}

static bool read_set(Reader *r, Term *t) {
    Saved sv = save(r);
    {
        Leaf kw = {0};
        if (reserved(r, &kw, NIX_FMT_TOK_K_REC, "rec") || reserved(r, &kw, NIX_FMT_TOK_K_LET, "let"))
            t->rec = (NixFmtOptionalLeaf){kw, true};
    }
    if (!symbol(r, &t->open, NIX_FMT_TOK_BRACE_OPEN, "{")) {
        restore(r, sv);
        t->rec = (NixFmtOptionalLeaf){0};
        return false;
    }
    BinderItems items = ARRAY_INIT;
    read_binder_items(r, &items);
    if (!symbol(r, &t->close, NIX_FMT_TOK_BRACE_CLOSE, "}")) {
        array_free(&items);
        restore(r, sv);
        t->rec = (NixFmtOptionalLeaf){0};
        return false;
    }
    t->set_items = FREEZE(NixFmtBinderItems, items);
    array_free(&items);
    t->kind = NIX_FMT_TERM_SET;
    return true;
}

static bool read_list(Reader *r, Term *t) {
    Saved sv = save(r);
    if (!symbol(r, &t->open, NIX_FMT_TOK_BRACK_OPEN, "[")) return false;
    TermItems items = ARRAY_INIT;
    read_term_items(r, &items);
    if (!symbol(r, &t->close, NIX_FMT_TOK_BRACK_CLOSE, "]")) {
        array_free(&items);
        restore(r, sv);
        return false;
    }
    t->list_items = FREEZE(NixFmtTermItems, items);
    array_free(&items);
    t->kind = NIX_FMT_TERM_LIST;
    return true;
}

static bool attr_parameter(Reader *r, ParamAttr *a, bool with_comma) {
    Saved sv = save(r);
    if (!read_value(r, &a->name, NIX_FMT_TOK_IDENTIFIER)) return false;
    {
        Saved sv2 = save(r);
        Leaf q = {0};
        ExprP def = {0};
        if (symbol(r, &q, NIX_FMT_TOK_QUESTION, "?")) {
            if (expression(r, &def)) {
                a->qmark = (NixFmtOptionalLeaf){q, true};
                a->def = def;
            } else {
                restore(r, sv2);
            }
        }
    }
    if (with_comma) {
        Leaf comma = {0};
        if (!symbol(r, &comma, NIX_FMT_TOK_COMMA, ",")) {
            restore(r, sv);
            *a = (ParamAttr){0};
            return false;
        }
        a->comma = (NixFmtOptionalLeaf){comma, true};
    }
    return true;
}

static bool id_parameter(Reader *r, ParamP *out) {
    Param *p = arena_calloc(r->arena, 1, sizeof(*p));
    if (!read_value(r, &p->name, NIX_FMT_TOK_IDENTIFIER)) return false;
    p->kind = NIX_FMT_PARAM_ID;
    *out = p;
    return true;
}

static bool set_parameter(Reader *r, ParamP *out) {
    Saved sv = save(r);
    Param *p = arena_calloc(r->arena, 1, sizeof(*p));
    p->kind = NIX_FMT_PARAM_SET;
    if (!symbol(r, &p->open, NIX_FMT_TOK_BRACE_OPEN, "{")) return false;
    ParamAttrs attrs = ARRAY_INIT;
    for (;;) {
        ParamAttr a = {0};
        if (!attr_parameter(r, &a, true)) break;
        array_push(&attrs, a);
    }
    {
        ParamAttr a = {0};
        if (attr_parameter(r, &a, false)) {
            array_push(&attrs, a);
        } else {
            ParamAttr e = {0};
            e.ellipsis = true;
            if (symbol(r, &e.name, NIX_FMT_TOK_ELLIPSIS, "...")) array_push(&attrs, e);
        }
    }
    p->attrs = FREEZE(NixFmtParamAttrs, attrs);
    array_free(&attrs);
    if (!symbol(r, &p->close, NIX_FMT_TOK_BRACE_CLOSE, "}")) {
        restore(r, sv);
        return false;
    }
    *out = p;
    return true;
}

static bool context_parameter(Reader *r, ParamP *out) {
    Saved sv = save(r);
    Param *p = arena_calloc(r->arena, 1, sizeof(*p));
    p->kind = NIX_FMT_PARAM_CONTEXT;
    if (set_parameter(r, &p->first) && symbol(r, &p->at, NIX_FMT_TOK_AT, "@") && id_parameter(r, &p->second)) {
        *out = p;
        return true;
    }
    restore(r, sv);
    p = arena_calloc(r->arena, 1, sizeof(*p));
    p->kind = NIX_FMT_PARAM_CONTEXT;
    if (id_parameter(r, &p->first) && symbol(r, &p->at, NIX_FMT_TOK_AT, "@") && set_parameter(r, &p->second)) {
        *out = p;
        return true;
    }
    restore(r, sv);
    return false;
}

static bool abstraction(Reader *r, ExprP *out) {
    Saved sv = save(r);
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_ABSTRACTION;
    if (!(context_parameter(r, &e->param) || set_parameter(r, &e->param) || id_parameter(r, &e->param))) return false;
    if (!symbol(r, &e->k1, NIX_FMT_TOK_COLON, ":") || !expression(r, &e->a)) {
        restore(r, sv);
        return false;
    }
    *out = e;
    return true;
}

static bool base_term(Reader *r, ExprP *out) {
    Saved sv = save(r);
    TermP t = {0};
    if (!term(r, &t)) return false;
    if (byte_at(r, 0) == ':' || byte_at(r, 0) == '@') {
        restore(r, sv);
        return false;
    }
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_TERM;
    e->term = t;
    *out = e;
    return true;
}

static bool with_expr(Reader *r, ExprP *out) {
    Saved sv = save(r);
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_WITH;
    if (!reserved(r, &e->k1, NIX_FMT_TOK_K_WITH, "with")) return false;
    if (!expression(r, &e->a) || !symbol(r, &e->k2, NIX_FMT_TOK_SEMICOLON, ";") || !expression(r, &e->b)) {
        restore(r, sv);
        return false;
    }
    *out = e;
    return true;
}

static bool let_expr(Reader *r, ExprP *out) {
    Saved sv = save(r);
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_LET;
    if (!reserved(r, &e->k1, NIX_FMT_TOK_K_LET, "let")) return false;
    BinderItems binders = ARRAY_INIT;
    read_binder_items(r, &binders);
    e->binders = FREEZE(NixFmtBinderItems, binders);
    array_free(&binders);
    if (!reserved(r, &e->k2, NIX_FMT_TOK_K_IN, "in") || !expression(r, &e->a)) {
        restore(r, sv);
        return false;
    }
    *out = e;
    return true;
}

static bool if_expr(Reader *r, ExprP *out) {
    Saved sv = save(r);
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_IF;
    if (!reserved(r, &e->k1, NIX_FMT_TOK_K_IF, "if")) return false;
    if (!expression(r, &e->a) || !reserved(r, &e->k2, NIX_FMT_TOK_K_THEN, "then") || !expression(r, &e->b) ||
        !reserved(r, &e->k3, NIX_FMT_TOK_K_ELSE, "else") || !expression(r, &e->c)) {
        restore(r, sv);
        return false;
    }
    *out = e;
    return true;
}

static bool assert_expr(Reader *r, ExprP *out) {
    Saved sv = save(r);
    Expr *e = arena_calloc(r->arena, 1, sizeof(*e));
    e->kind = NIX_FMT_EXPR_ASSERT;
    if (!reserved(r, &e->k1, NIX_FMT_TOK_K_ASSERT, "assert")) return false;
    if (!expression(r, &e->a) || !symbol(r, &e->k2, NIX_FMT_TOK_SEMICOLON, ";") || !expression(r, &e->b)) {
        restore(r, sv);
        return false;
    }
    *out = e;
    return true;
}

typedef struct OperatorReader {
    Reader *reader;
    ARRAY(Saved) saved;
} OperatorReader;

static void operator_save(void *context) {
    OperatorReader *state = context;
    array_push(&state->saved, save(state->reader));
}

static void operator_finish(void *context, bool commit) {
    OperatorReader *state = context;
    const Saved checkpoint = state->saved.items[--state->saved.len];
    if (!commit) restore(state->reader, checkpoint);
}

static const Expr *operator_term(void *context) {
    OperatorReader *state = context;
    ExprP expr = NULL;
    return base_term(state->reader, &expr) ? expr : NULL;
}

static const Leaf *operator_token(void *context, NixFmtTokenKind token) {
    OperatorReader *state = context;
    Reader *r = state->reader;
    Leaf op = {.tok = token};
    const Saved checkpoint = start_lexeme(r);
    const bool ok = nixfmt_match_operator(r->source, &r->pos, token);
    if (!finish_lexeme(r, checkpoint, &op.ann, ok)) return NULL;
    Leaf *stored = arena_alloc(r->arena, sizeof(*stored));
    *stored = op;
    return stored;
}

static NixFmtSelectors operator_selectors(void *context) {
    OperatorReader *state = context;
    NixFmtSelectors selectors = {0};
    selector_path(state->reader, &selectors);
    return selectors;
}

static const Expr *binary(Reader *r, const Expr *left, Leaf op, const Expr *right) {
    Expr *e = arena_alloc(r->arena, sizeof(*e));
    *e = (Expr){.kind = NIX_FMT_EXPR_OPERATION, .k1 = op, .a = left, .b = right};
    return e;
}

static const Expr *operator_reduce(void *context, NixFmtReduction reduction, const Expr *left,
                                   const Leaf *op, const Expr *right, NixFmtSelectors selectors) {
    OperatorReader *state = context;
    Reader *r = state->reader;
    if (reduction == NIX_FMT_INFIX) {
        // nixfmt re-associates '+' chains so the printer sees the first operand.
        if (op->tok == NIX_FMT_TOK_PLUS && left->kind == NIX_FMT_EXPR_OPERATION && left->k1.tok == NIX_FMT_TOK_PLUS)
            return binary(r, left->a, left->k1, binary(r, left->b, *op, right));
        return binary(r, left, *op, right);
    }

    Expr *e = arena_alloc(r->arena, sizeof(*e));
    *e = (Expr){.a = left};
    switch (reduction) {
    case NIX_FMT_APPLY:
        e->kind = NIX_FMT_EXPR_APPLICATION;
        e->b = right;
        break;
    case NIX_FMT_PREFIX:
        e->kind = op->tok == NIX_FMT_TOK_MINUS ? NIX_FMT_EXPR_NEGATION : NIX_FMT_EXPR_INVERSION;
        e->k1 = *op;
        break;
    case NIX_FMT_MEMBER_CHECK:
        e->kind = NIX_FMT_EXPR_MEMBER_CHECK;
        e->k1 = *op;
        e->sels = selectors;
        break;
    case NIX_FMT_INFIX:
        break;
    }
    return e;
}

static bool operator_expression(Reader *r, ExprP *out) {
    OperatorReader state = {.reader = r};
    const NixFmtExprReader operators = {
        &state, operator_save, operator_finish, operator_term, operator_token, operator_selectors, operator_reduce,
    };
    const Expr *expr = nixfmt_parse_operators(&operators);
    array_free(&state.saved);
    if (!expr) return false;
    *out = expr;
    return true;
}

static bool expression(Reader *r, ExprP *out) {
    if (++r->depth > MAX_PARSE_DEPTH) r->too_deep = true;
    const bool ok = !r->too_deep &&
        (operator_expression(r, out) || abstraction(r, out) || with_expr(r, out) ||
         let_expr(r, out) || if_expr(r, out) || assert_expr(r, out));
    --r->depth;
    return ok;
}

static void parse_error(Reader *r, NixFmtParseResult *result) {
    if (r->too_deep) {
        result->error = SV_LIT("nested too deeply to format");
        return;
    }
    const size_t at = r->far < r->source.len ? r->far : r->source.len;
    result->error_line = line_at(r, at);
    if (at == r->source.len) {
        result->error = SV_LIT("syntax error: unexpected end of input");
        return;
    }
    size_t end = at;
    while (end < r->source.len && end - at < 12 && r->source.ptr[end] != '\n') ++end;
    Str message = STR_INIT;
    str_append(&message, SV_LIT("syntax error near '"));
    str_append(&message, sv_sub(r->source, at, end - at));
    str_append(&message, SV_LIT("'"));
    result->error = nixfmt_syntax_text(r->arena, str_view(&message));
    str_free(&message);
}

NixFmtParseResult nixfmt_read_file(Arena *arena, StrView source, bool strict) {
    Reader r = {.arena = arena, .source = source, .strict = strict};
    array_push(&r.line_starts, 0);
    for (size_t i = 0; i < source.len; ++i)
        if (source.ptr[i] == '\n') array_push(&r.line_starts, i + 1);

    NixFmtParseResult result = {0};
    skip_horizontal(&r);
    r.pending = read_trivia(&r, NULL);
    if (expression(&r, &result.file.e)) {
        if (at_end(&r)) result.file.trivia = r.pending;
        else {
            fail(&r);
            parse_error(&r, &result);
        }
    } else parse_error(&r, &result);
    array_free(&r.line_starts);
    return result;
}
