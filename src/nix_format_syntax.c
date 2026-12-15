#include "nix_format_syntax.h"

StrView nixfmt_syntax_text(Arena *arena, StrView text) {
    if (!text.len) return (StrView){0};
    return sv_make(arena_strndup(arena, text.ptr, text.len), text.len);
}

NixFmtTriviaSpan nixfmt_syntax_trivia(Arena *arena, const NixFmtTriviaRun *run) {
    if (!run->leading.len) return (NixFmtTriviaSpan){0};
    NixFmtTriviaView *items = arena_alloc(arena, xmul(run->leading.len, sizeof(*items)));
    for (size_t i = 0; i < run->leading.len; ++i) {
        const NixFmtTrivia *source = &run->leading.items[i];
        StrView *lines = NULL;
        if (source->lines.len) {
            lines = arena_alloc(arena, xmul(source->lines.len, sizeof(*lines)));
            for (size_t j = 0; j < source->lines.len; ++j)
                lines[j] = nixfmt_syntax_text(arena, str_view(&source->lines.items[j]));
        }
        items[i] = (NixFmtTriviaView){
            source->kind, source->doc, nixfmt_syntax_text(arena, str_view(&source->text)), lines, source->lines.len,
        };
    }
    return (NixFmtTriviaSpan){items, run->leading.len};
}

NixFmtTriviaSpan nixfmt_trivia_concat(Arena *arena, NixFmtTriviaSpan left, NixFmtTriviaSpan right) {
    if (!left.count) return right;
    if (!right.count) return left;
    const size_t count = left.count + right.count;
    NixFmtTriviaView *items = arena_alloc(arena, xmul(count, sizeof(*items)));
    memcpy(items, left.items, left.count * sizeof(*items));
    memcpy(items + left.count, right.items, right.count * sizeof(*items));
    return (NixFmtTriviaSpan){items, count};
}

NixFmtTriviaSpan nixfmt_trivia_append_trail(Arena *arena, NixFmtTriviaSpan leading, StrView trailing) {
    if (!trailing.len) return leading;
    const size_t count = leading.count + 1;
    NixFmtTriviaView *items = arena_alloc(arena, xmul(count, sizeof(*items)));
    if (leading.count) memcpy(items, leading.items, leading.count * sizeof(*items));
    char *text = arena_alloc(arena, trailing.len + 1);
    text[0] = ' ';
    memcpy(text + 1, trailing.ptr, trailing.len);
    items[leading.count] = (NixFmtTriviaView){NIX_FMT_LINE_COMMENT, false, sv_make(text, trailing.len + 1), NULL, 0};
    return (NixFmtTriviaSpan){items, count};
}

StrView nixfmt_comment_word(StrView text, size_t *offset) {
    size_t width;
    while ((width = nixfmt_space_at(text, *offset))) *offset += width;
    const size_t start = *offset;
    while (*offset < text.len && !nixfmt_space_at(text, *offset)) ++*offset;
    return *offset == start ? (StrView){0} : sv_sub(text, start, *offset - start);
}

// Boundary-token rewrites preserve the input and share unaffected branches.
static NixFmtAnnHdr *simple_field(NixFmtSimpleSel *sel) {
    switch (sel->kind) {
    case NIX_FMT_SIMPLE_SEL_ID: return &sel->id.ann;
    case NIX_FMT_SIMPLE_SEL_INTERP: return &sel->interp.ann;
    case NIX_FMT_SIMPLE_SEL_STR: return &sel->str.ann;
    }
    return &sel->id.ann;
}

static const NixFmtAnnHdr *simple_annotation(const NixFmtSimpleSel *sel) {
    return simple_field((NixFmtSimpleSel *)sel);
}

static NixFmtSelectors replace_last_selector(Arena *arena, NixFmtSelectors selectors, NixFmtAnnHdr annotation) {
    const size_t size = xmul(selectors.count, sizeof(*selectors.items));
    NixFmtSelector *items = arena_alloc(arena, size);
    memcpy(items, selectors.items, size);
    *simple_field(&items[selectors.count - 1].sel) = annotation;
    return (NixFmtSelectors){items, selectors.count};
}

const NixFmtAnnHdr *nixfmt_first_term_token(const NixFmtTerm *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_TOKEN: return &t->leaf.ann;
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING: return &t->str.ann;
    case NIX_FMT_TERM_PATH: return &t->path.ann;
    case NIX_FMT_TERM_LIST: return &t->open.ann;
    case NIX_FMT_TERM_SET: return t->rec.present ? &t->rec.value.ann : &t->open.ann;
    case NIX_FMT_TERM_SELECTION: return nixfmt_first_term_token(t->sel_term);
    case NIX_FMT_TERM_PARENTHESIZED: return &t->open.ann;
    }
    return &t->leaf.ann;
}

static const NixFmtAnnHdr *first_param(const NixFmtParam *p) {
    switch (p->kind) {
    case NIX_FMT_PARAM_ID: return &p->name.ann;
    case NIX_FMT_PARAM_SET: return &p->open.ann;
    case NIX_FMT_PARAM_CONTEXT: return first_param(p->first);
    }
    return &p->name.ann;
}

const NixFmtAnnHdr *nixfmt_first_expr_token(const NixFmtExpr *e) {
    switch (e->kind) {
    case NIX_FMT_EXPR_TERM: return nixfmt_first_term_token(e->term);
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_LET:
    case NIX_FMT_EXPR_ASSERT:
    case NIX_FMT_EXPR_IF:
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION: return &e->k1.ann;
    case NIX_FMT_EXPR_ABSTRACTION: return first_param(e->param);
    case NIX_FMT_EXPR_APPLICATION:
    case NIX_FMT_EXPR_OPERATION:
    case NIX_FMT_EXPR_MEMBER_CHECK: return nixfmt_first_expr_token(e->a);
    }
    return &e->k1.ann;
}

static const NixFmtTerm *replace_first_term(Arena *arena, const NixFmtTerm *t, NixFmtAnnHdr annotation) {
    NixFmtTerm *c = arena_alloc(arena, sizeof(*c));
    *c = *t;
    switch (c->kind) {
    case NIX_FMT_TERM_TOKEN: c->leaf.ann = annotation; break;
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING: c->str.ann = annotation; break;
    case NIX_FMT_TERM_PATH: c->path.ann = annotation; break;
    case NIX_FMT_TERM_LIST: c->open.ann = annotation; break;
    case NIX_FMT_TERM_SET:
        if (c->rec.present) c->rec.value.ann = annotation;
        else c->open.ann = annotation;
        break;
    case NIX_FMT_TERM_SELECTION: c->sel_term = replace_first_term(arena, c->sel_term, annotation); break;
    case NIX_FMT_TERM_PARENTHESIZED: c->open.ann = annotation; break;
    }
    return c;
}

static const NixFmtParam *replace_first_param(Arena *arena, const NixFmtParam *p, NixFmtAnnHdr annotation) {
    NixFmtParam *c = arena_alloc(arena, sizeof(*c));
    *c = *p;
    switch (c->kind) {
    case NIX_FMT_PARAM_ID: c->name.ann = annotation; break;
    case NIX_FMT_PARAM_SET: c->open.ann = annotation; break;
    case NIX_FMT_PARAM_CONTEXT: c->first = replace_first_param(arena, c->first, annotation); break;
    }
    return c;
}

const NixFmtExpr *nixfmt_replace_first_token(Arena *arena, const NixFmtExpr *e, NixFmtAnnHdr annotation) {
    NixFmtExpr *c = arena_alloc(arena, sizeof(*c));
    *c = *e;
    switch (c->kind) {
    case NIX_FMT_EXPR_TERM: c->term = replace_first_term(arena, c->term, annotation); break;
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_LET:
    case NIX_FMT_EXPR_ASSERT:
    case NIX_FMT_EXPR_IF:
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION: c->k1.ann = annotation; break;
    case NIX_FMT_EXPR_ABSTRACTION: c->param = replace_first_param(arena, c->param, annotation); break;
    case NIX_FMT_EXPR_APPLICATION:
    case NIX_FMT_EXPR_OPERATION:
    case NIX_FMT_EXPR_MEMBER_CHECK: c->a = nixfmt_replace_first_token(arena, c->a, annotation); break;
    }
    return c;
}

static const NixFmtTerm *replace_last_term(Arena *arena, const NixFmtTerm *t, NixFmtAnnHdr annotation);
static const NixFmtAnnHdr *last_term(const NixFmtTerm *t);

const NixFmtExpr *nixfmt_replace_last_token(Arena *arena, const NixFmtExpr *e, NixFmtAnnHdr annotation) {
    NixFmtExpr *c = arena_alloc(arena, sizeof(*c));
    *c = *e;
    switch (c->kind) {
    case NIX_FMT_EXPR_TERM: c->term = replace_last_term(arena, c->term, annotation); break;
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_ASSERT:
    case NIX_FMT_EXPR_APPLICATION:
    case NIX_FMT_EXPR_OPERATION: c->b = nixfmt_replace_last_token(arena, c->b, annotation); break;
    case NIX_FMT_EXPR_LET:
    case NIX_FMT_EXPR_ABSTRACTION:
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION: c->a = nixfmt_replace_last_token(arena, c->a, annotation); break;
    case NIX_FMT_EXPR_IF: c->c = nixfmt_replace_last_token(arena, c->c, annotation); break;
    case NIX_FMT_EXPR_MEMBER_CHECK:
        if (c->sels.count == 0) c->k1.ann = annotation;
        else c->sels = replace_last_selector(arena, c->sels, annotation);
        break;
    }
    return c;
}

const NixFmtAnnHdr *nixfmt_last_expr_token(const NixFmtExpr *e) {
    switch (e->kind) {
    case NIX_FMT_EXPR_TERM: return last_term(e->term);
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_ASSERT:
    case NIX_FMT_EXPR_APPLICATION:
    case NIX_FMT_EXPR_OPERATION: return nixfmt_last_expr_token(e->b);
    case NIX_FMT_EXPR_LET:
    case NIX_FMT_EXPR_ABSTRACTION:
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION: return nixfmt_last_expr_token(e->a);
    case NIX_FMT_EXPR_IF: return nixfmt_last_expr_token(e->c);
    case NIX_FMT_EXPR_MEMBER_CHECK: return e->sels.count == 0 ? &e->k1.ann : simple_annotation(&e->sels.items[e->sels.count - 1].sel);
    }
    return &e->k1.ann;
}

static const NixFmtTerm *replace_last_term(Arena *arena, const NixFmtTerm *t, NixFmtAnnHdr annotation) {
    NixFmtTerm *c = arena_alloc(arena, sizeof(*c));
    *c = *t;
    switch (c->kind) {
    case NIX_FMT_TERM_TOKEN: c->leaf.ann = annotation; break;
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING: c->str.ann = annotation; break;
    case NIX_FMT_TERM_PATH: c->path.ann = annotation; break;
    case NIX_FMT_TERM_LIST:
    case NIX_FMT_TERM_SET:
    case NIX_FMT_TERM_PARENTHESIZED: c->close.ann = annotation; break;
    case NIX_FMT_TERM_SELECTION:
        if (c->or_def) c->or_def = replace_last_term(arena, c->or_def, annotation);
        else if (c->sels.count != 0) c->sels = replace_last_selector(arena, c->sels, annotation);
        else c->sel_term = replace_last_term(arena, c->sel_term, annotation);
        break;
    }
    return c;
}

static const NixFmtAnnHdr *last_term(const NixFmtTerm *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_TOKEN: return &t->leaf.ann;
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING: return &t->str.ann;
    case NIX_FMT_TERM_PATH: return &t->path.ann;
    case NIX_FMT_TERM_LIST:
    case NIX_FMT_TERM_SET:
    case NIX_FMT_TERM_PARENTHESIZED: return &t->close.ann;
    case NIX_FMT_TERM_SELECTION:
        if (t->or_def) return last_term(t->or_def);
        if (t->sels.count != 0) return simple_annotation(&t->sels.items[t->sels.count - 1].sel);
        return last_term(t->sel_term);
    }
    return &t->leaf.ann;
}
