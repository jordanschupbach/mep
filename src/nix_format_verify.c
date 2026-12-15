#include "nix_format_syntax.h"

static bool eq_expr(const NixFmtExpr *a, const NixFmtExpr *b);
static bool eq_term(const NixFmtTerm *a, const NixFmtTerm *b);

static bool eq_leaf(NixFmtLeaf a, NixFmtLeaf b) {
    return a.tok == b.tok && sv_eq(a.text, b.text);
}

static bool eq_optional(NixFmtOptionalLeaf a, NixFmtOptionalLeaf b) {
    return a.present == b.present && (!a.present || eq_leaf(a.value, b.value));
}

static bool eq_line(NixFmtStrLine a, NixFmtStrLine b) {
    if (a.count != b.count) return false;
    for (size_t i = 0; i < a.count; ++i) {
        const NixFmtSyntaxStringPart x = a.items[i], y = b.items[i];
        if (x.interp != y.interp) return false;
        if (x.interp ? !eq_expr(x.whole->e, y.whole->e) : !sv_eq(x.text, y.text)) return false;
    }
    return true;
}

static bool eq_lines(NixFmtStrLines a, NixFmtStrLines b) {
    if (a.count != b.count) return false;
    for (size_t i = 0; i < a.count; ++i)
        if (!eq_line(a.items[i], b.items[i])) return false;
    return true;
}

static bool eq_simple(const NixFmtSimpleSel *a, const NixFmtSimpleSel *b) {
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case NIX_FMT_SIMPLE_SEL_ID: return eq_leaf(a->id, b->id);
    case NIX_FMT_SIMPLE_SEL_INTERP: return eq_expr(a->interp.part.whole->e, b->interp.part.whole->e);
    case NIX_FMT_SIMPLE_SEL_STR: return eq_lines(a->str.lines, b->str.lines);
    }
    return false;
}

static bool eq_selectors(NixFmtSelectors a, NixFmtSelectors b) {
    if (a.count != b.count) return false;
    for (size_t i = 0; i < a.count; ++i) {
        const NixFmtSelector *x = &a.items[i], *y = &b.items[i];
        if (!eq_optional(x->dot, y->dot) || !eq_simple(&x->sel, &y->sel)) return false;
    }
    return true;
}

static bool eq_binder(const NixFmtBinder *a, const NixFmtBinder *b) {
    if (a->kind != b->kind || !eq_leaf(a->semi, b->semi)) return false;
    if (a->kind == NIX_FMT_BINDER_INHERIT) {
        if (!eq_leaf(a->kw, b->kw) || !eq_term(a->from, b->from) || a->ids.count != b->ids.count) return false;
        for (size_t i = 0; i < a->ids.count; ++i)
            if (!eq_simple(&a->ids.items[i], &b->ids.items[i])) return false;
        return true;
    }
    return eq_selectors(a->sels, b->sels) && eq_leaf(a->eq, b->eq) && eq_expr(a->rhs, b->rhs);
}

static bool eq_binders(NixFmtBinderItems a, NixFmtBinderItems b) {
    size_t i = 0, j = 0;
    for (;;) {
        while (i < a.count && a.items[i].comments) ++i;
        while (j < b.count && b.items[j].comments) ++j;
        if (i == a.count || j == b.count) return i == a.count && j == b.count;
        if (!eq_binder(&a.items[i++].value, &b.items[j++].value)) return false;
    }
}

static bool eq_list(NixFmtTermItems a, NixFmtTermItems b) {
    size_t i = 0, j = 0;
    for (;;) {
        while (i < a.count && a.items[i].comments) ++i;
        while (j < b.count && b.items[j].comments) ++j;
        if (i == a.count || j == b.count) return i == a.count && j == b.count;
        if (!eq_term(a.items[i++].value, b.items[j++].value)) return false;
    }
}

static bool eq_term(const NixFmtTerm *a, const NixFmtTerm *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case NIX_FMT_TERM_TOKEN:
        return eq_leaf(a->leaf, b->leaf);
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING:
        return eq_lines(a->str.lines, b->str.lines);
    case NIX_FMT_TERM_PATH:
        return eq_line(a->path.parts, b->path.parts);
    case NIX_FMT_TERM_LIST:
        return eq_leaf(a->open, b->open) && eq_leaf(a->close, b->close) && eq_list(a->list_items, b->list_items);
    case NIX_FMT_TERM_SET:
        return eq_optional(a->rec, b->rec) && eq_leaf(a->open, b->open) && eq_leaf(a->close, b->close) &&
               eq_binders(a->set_items, b->set_items);
    case NIX_FMT_TERM_SELECTION:
        return eq_term(a->sel_term, b->sel_term) && eq_selectors(a->sels, b->sels) &&
               eq_optional(a->or_kw, b->or_kw) && eq_term(a->or_def, b->or_def);
    case NIX_FMT_TERM_PARENTHESIZED:
        return eq_leaf(a->open, b->open) && eq_leaf(a->close, b->close) && eq_expr(a->paren, b->paren);
    }
    return false;
}

static bool eq_param(const NixFmtParam *a, const NixFmtParam *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case NIX_FMT_PARAM_ID:
        return eq_leaf(a->name, b->name);
    case NIX_FMT_PARAM_SET:
        if (!eq_leaf(a->open, b->open) || !eq_leaf(a->close, b->close) || a->attrs.count != b->attrs.count) return false;
        for (size_t i = 0; i < a->attrs.count; ++i) {
            const NixFmtParamAttr *x = &a->attrs.items[i], *y = &b->attrs.items[i];
            if (x->ellipsis != y->ellipsis || !eq_leaf(x->name, y->name) ||
                !eq_optional(x->qmark, y->qmark) || !eq_expr(x->def, y->def)) return false;
            // A trailing comma on a named parameter is optional.
            if ((i + 1 != a->attrs.count || x->ellipsis) && !eq_optional(x->comma, y->comma)) return false;
        }
        return true;
    case NIX_FMT_PARAM_CONTEXT:
        return eq_param(a->first, b->first) && eq_leaf(a->at, b->at) && eq_param(a->second, b->second);
    }
    return false;
}

static bool eq_expr(const NixFmtExpr *a, const NixFmtExpr *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case NIX_FMT_EXPR_TERM:
        return eq_term(a->term, b->term);
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_ASSERT:
        return eq_leaf(a->k1, b->k1) && eq_expr(a->a, b->a) && eq_leaf(a->k2, b->k2) && eq_expr(a->b, b->b);
    case NIX_FMT_EXPR_LET:
        return eq_leaf(a->k1, b->k1) && eq_binders(a->binders, b->binders) &&
               eq_leaf(a->k2, b->k2) && eq_expr(a->a, b->a);
    case NIX_FMT_EXPR_IF:
        return eq_leaf(a->k1, b->k1) && eq_expr(a->a, b->a) && eq_leaf(a->k2, b->k2) && eq_expr(a->b, b->b) &&
               eq_leaf(a->k3, b->k3) && eq_expr(a->c, b->c);
    case NIX_FMT_EXPR_ABSTRACTION:
        return eq_param(a->param, b->param) && eq_leaf(a->k1, b->k1) && eq_expr(a->a, b->a);
    case NIX_FMT_EXPR_APPLICATION:
        return eq_expr(a->a, b->a) && eq_expr(a->b, b->b);
    case NIX_FMT_EXPR_OPERATION:
        return eq_expr(a->a, b->a) && eq_leaf(a->k1, b->k1) && eq_expr(a->b, b->b);
    case NIX_FMT_EXPR_MEMBER_CHECK:
        return eq_expr(a->a, b->a) && eq_leaf(a->k1, b->k1) && eq_selectors(a->sels, b->sels);
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION:
        return eq_leaf(a->k1, b->k1) && eq_expr(a->a, b->a);
    }
    return false;
}

bool nixfmt_syntax_equal(const NixFmtWhole *a, const NixFmtWhole *b) {
    return eq_expr(a->e, b->e);
}

typedef struct DepthFrame {
    const NixFmtExpr *expr;
    const NixFmtTerm *term;
    const NixFmtParam *param;
    int depth;
} DepthFrame;

typedef ARRAY(DepthFrame) DepthStack;

static void push_expr(DepthStack *stack, const NixFmtExpr *expr, int depth) {
    if (expr) array_push(stack, ((DepthFrame){.expr = expr, .depth = depth}));
}

static void push_term(DepthStack *stack, const NixFmtTerm *term, int depth) {
    if (term) array_push(stack, ((DepthFrame){.term = term, .depth = depth}));
}

static void push_param(DepthStack *stack, const NixFmtParam *param, int depth) {
    if (param) array_push(stack, ((DepthFrame){.param = param, .depth = depth}));
}

static void push_line(DepthStack *stack, NixFmtStrLine line, int depth) {
    for (size_t i = 0; i < line.count; ++i) {
        const NixFmtSyntaxStringPart *part = &line.items[i];
        if (part->interp) push_expr(stack, part->whole->e, depth);
    }
}

static void push_lines(DepthStack *stack, NixFmtStrLines lines, int depth) {
    for (size_t i = 0; i < lines.count; ++i) push_line(stack, lines.items[i], depth);
}

static void push_simple(DepthStack *stack, const NixFmtSimpleSel *sel, int depth) {
    if (sel->kind == NIX_FMT_SIMPLE_SEL_INTERP && sel->interp.part.interp)
        push_expr(stack, sel->interp.part.whole->e, depth);
    if (sel->kind == NIX_FMT_SIMPLE_SEL_STR) push_lines(stack, sel->str.lines, depth);
}

static void push_selectors(DepthStack *stack, NixFmtSelectors sels, int depth) {
    for (size_t i = 0; i < sels.count; ++i) push_simple(stack, &sels.items[i].sel, depth);
}

static void push_binders(DepthStack *stack, NixFmtBinderItems binders, int depth) {
    for (size_t i = 0; i < binders.count; ++i) {
        if (binders.items[i].comments) continue;
        const NixFmtBinder *binder = &binders.items[i].value;
        push_term(stack, binder->from, depth);
        push_expr(stack, binder->rhs, depth);
        push_selectors(stack, binder->sels, depth);
        for (size_t j = 0; j < binder->ids.count; ++j) push_simple(stack, &binder->ids.items[j], depth);
    }
}

int nixfmt_syntax_max_depth(const NixFmtWhole *whole) {
    DepthStack stack = ARRAY_INIT;
    int max = 0;
    push_expr(&stack, whole->e, 1);
    while (stack.len) {
        const DepthFrame frame = stack.items[--stack.len];
        if (frame.depth > max) max = frame.depth;
        const int depth = frame.depth + 1;
        if (frame.expr) {
            const NixFmtExpr *expr = frame.expr;
            push_term(&stack, expr->term, depth);
            push_expr(&stack, expr->a, depth);
            push_expr(&stack, expr->b, depth);
            push_expr(&stack, expr->c, depth);
            push_param(&stack, expr->param, depth);
            push_binders(&stack, expr->binders, depth);
            push_selectors(&stack, expr->sels, depth);
        } else if (frame.term) {
            const NixFmtTerm *term = frame.term;
            for (size_t i = 0; i < term->list_items.count; ++i) {
                const NixFmtTermItem item = term->list_items.items[i];
                if (!item.comments) push_term(&stack, item.value, depth);
            }
            push_binders(&stack, term->set_items, depth);
            push_term(&stack, term->sel_term, depth);
            push_term(&stack, term->or_def, depth);
            push_expr(&stack, term->paren, depth);
            push_lines(&stack, term->str.lines, depth);
            push_line(&stack, term->path.parts, depth);
            push_selectors(&stack, term->sels, depth);
        } else {
            const NixFmtParam *param = frame.param;
            for (size_t i = 0; i < param->attrs.count; ++i) push_expr(&stack, param->attrs.items[i].def, depth);
            push_param(&stack, param->first, depth);
            push_param(&stack, param->second, depth);
        }
    }
    array_free(&stack);
    return max;
}

// The formatter verifies the multiset of words so it may relocate comments
// while preserving their contents. Each word borrows from the syntax arena.
typedef ARRAY(StrView) WordList;

static void collect_whole(WordList *words, const NixFmtWhole *w);
static void collect_term(WordList *words, const NixFmtTerm *t);
static void collect_expr(WordList *words, const NixFmtExpr *e);

static void collect_words(WordList *words, StrView text) {
    size_t offset = 0;
    for (StrView word = nixfmt_comment_word(text, &offset); word.len; word = nixfmt_comment_word(text, &offset))
        array_push(words, word);
}

static void collect_trivia(WordList *words, NixFmtTriviaSpan trivia) {
    for (size_t index = 0; index < trivia.count; ++index) {
        const NixFmtTriviaView item = trivia.items[index];
        collect_words(words, item.text);
        for (size_t i = 0; i < item.line_count; ++i) collect_words(words, item.lines[i]);
    }
}

static void collect_ann(WordList *words, NixFmtAnnHdr ann) {
    collect_trivia(words, ann.pre);
    collect_words(words, ann.trail);
}

static void collect_line(WordList *words, NixFmtStrLine l) {
    for (size_t index = 0; index < l.count; ++index) {
        const NixFmtSyntaxStringPart p = l.items[index];
        if (p.interp) collect_whole(words, p.whole);
    }
}

static void collect_whole(WordList *words, const NixFmtWhole *w) {
    collect_expr(words, w->e);
    collect_trivia(words, w->trivia);
}

static void collect_simple(WordList *words, const NixFmtSimpleSel *s) {
    switch (s->kind) {
    case NIX_FMT_SIMPLE_SEL_ID: collect_ann(words, s->id.ann); break;
    case NIX_FMT_SIMPLE_SEL_INTERP:
        collect_ann(words, s->interp.ann);
        if (s->interp.part.interp) collect_whole(words, s->interp.part.whole);
        break;
    case NIX_FMT_SIMPLE_SEL_STR:
        collect_ann(words, s->str.ann);
        for (size_t i = 0; i < s->str.lines.count; ++i) collect_line(words, s->str.lines.items[i]);
        break;
    }
}

static void collect_selector(WordList *words, const NixFmtSelector *s) {
    if (s->dot.present) collect_ann(words, s->dot.value.ann);
    collect_simple(words, &s->sel);
}

static void collect_binder(WordList *words, const NixFmtBinder *b) {
    if (b->kind == NIX_FMT_BINDER_INHERIT) {
        collect_ann(words, b->kw.ann);
        if (b->from) collect_term(words, b->from);
        for (size_t i = 0; i < b->ids.count; ++i) collect_simple(words, &b->ids.items[i]);
    } else {
        for (size_t i = 0; i < b->sels.count; ++i) collect_selector(words, &b->sels.items[i]);
        collect_ann(words, b->eq.ann);
        collect_expr(words, b->rhs);
    }
    collect_ann(words, b->semi.ann);
}

static void collect_binders(WordList *words, NixFmtBinderItems items) {
    for (size_t index = 0; index < items.count; ++index) {
        const NixFmtBinderItem *item = &items.items[index];
        if (item->comments) collect_trivia(words, item->trivia);
        else collect_binder(words, &item->value);
    }
}

static void collect_term(WordList *words, const NixFmtTerm *t) {
    switch (t->kind) {
    case NIX_FMT_TERM_TOKEN: collect_ann(words, t->leaf.ann); break;
    case NIX_FMT_TERM_SIMPLE_STRING:
    case NIX_FMT_TERM_INDENTED_STRING:
        collect_ann(words, t->str.ann);
        for (size_t i = 0; i < t->str.lines.count; ++i) collect_line(words, t->str.lines.items[i]);
        break;
    case NIX_FMT_TERM_PATH:
        collect_ann(words, t->path.ann);
        collect_line(words, t->path.parts);
        break;
    case NIX_FMT_TERM_LIST:
        collect_ann(words, t->open.ann);
        for (size_t index = 0; index < t->list_items.count; ++index) {
            const NixFmtTermItem i = t->list_items.items[index];
            if (i.comments) collect_trivia(words, i.trivia);
            else collect_term(words, i.value);
        }
        collect_ann(words, t->close.ann);
        break;
    case NIX_FMT_TERM_SET:
        if (t->rec.present) collect_ann(words, t->rec.value.ann);
        collect_ann(words, t->open.ann);
        collect_binders(words, t->set_items);
        collect_ann(words, t->close.ann);
        break;
    case NIX_FMT_TERM_SELECTION:
        collect_term(words, t->sel_term);
        for (size_t i = 0; i < t->sels.count; ++i) collect_selector(words, &t->sels.items[i]);
        if (t->or_kw.present) {
            collect_ann(words, t->or_kw.value.ann);
            collect_term(words, t->or_def);
        }
        break;
    case NIX_FMT_TERM_PARENTHESIZED:
        collect_ann(words, t->open.ann);
        collect_expr(words, t->paren);
        collect_ann(words, t->close.ann);
        break;
    }
}

static void collect_param(WordList *words, const NixFmtParam *p) {
    switch (p->kind) {
    case NIX_FMT_PARAM_ID: collect_ann(words, p->name.ann); break;
    case NIX_FMT_PARAM_SET:
        collect_ann(words, p->open.ann);
        for (size_t index = 0; index < p->attrs.count; ++index) {
            const NixFmtParamAttr *a = &p->attrs.items[index];
            collect_ann(words, a->name.ann);
            if (a->qmark.present) {
                collect_ann(words, a->qmark.value.ann);
                collect_expr(words, a->def);
            }
            if (a->comma.present) collect_ann(words, a->comma.value.ann);
        }
        collect_ann(words, p->close.ann);
        break;
    case NIX_FMT_PARAM_CONTEXT:
        collect_param(words, p->first);
        collect_ann(words, p->at.ann);
        collect_param(words, p->second);
        break;
    }
}

static void collect_expr(WordList *words, const NixFmtExpr *e) {
    switch (e->kind) {
    case NIX_FMT_EXPR_TERM: collect_term(words, e->term); break;
    case NIX_FMT_EXPR_WITH:
    case NIX_FMT_EXPR_ASSERT:
        collect_ann(words, e->k1.ann);
        collect_expr(words, e->a);
        collect_ann(words, e->k2.ann);
        collect_expr(words, e->b);
        break;
    case NIX_FMT_EXPR_LET:
        collect_ann(words, e->k1.ann);
        collect_binders(words, e->binders);
        collect_ann(words, e->k2.ann);
        collect_expr(words, e->a);
        break;
    case NIX_FMT_EXPR_IF:
        collect_ann(words, e->k1.ann);
        collect_expr(words, e->a);
        collect_ann(words, e->k2.ann);
        collect_expr(words, e->b);
        collect_ann(words, e->k3.ann);
        collect_expr(words, e->c);
        break;
    case NIX_FMT_EXPR_ABSTRACTION:
        collect_param(words, e->param);
        collect_ann(words, e->k1.ann);
        collect_expr(words, e->a);
        break;
    case NIX_FMT_EXPR_APPLICATION:
        collect_expr(words, e->a);
        collect_expr(words, e->b);
        break;
    case NIX_FMT_EXPR_OPERATION:
        collect_expr(words, e->a);
        collect_ann(words, e->k1.ann);
        collect_expr(words, e->b);
        break;
    case NIX_FMT_EXPR_MEMBER_CHECK:
        collect_expr(words, e->a);
        collect_ann(words, e->k1.ann);
        for (size_t i = 0; i < e->sels.count; ++i) collect_selector(words, &e->sels.items[i]);
        break;
    case NIX_FMT_EXPR_NEGATION:
    case NIX_FMT_EXPR_INVERSION:
        collect_ann(words, e->k1.ann);
        collect_expr(words, e->a);
        break;
    }
}

static int compare_word(const void *a, const void *b) {
    return sv_cmp(*(const StrView *)a, *(const StrView *)b);
}

bool nixfmt_comment_words_equal(const NixFmtWhole *a, const NixFmtWhole *b) {
    WordList before = ARRAY_INIT, after = ARRAY_INIT;
    collect_whole(&before, a);
    collect_whole(&after, b);
    bool equal = before.len == after.len;
    if (equal && before.len) {
        qsort(before.items, before.len, sizeof(*before.items), compare_word);
        qsort(after.items, after.len, sizeof(*after.items), compare_word);
        for (size_t i = 0; i < before.len; ++i) {
            if (!sv_eq(before.items[i], after.items[i])) {
                equal = false;
                break;
            }
        }
    }
    array_free(&before);
    array_free(&after);
    return equal;
}
