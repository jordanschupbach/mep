// rust_format_check.c -- the Rust formatter's self-check: the output must
// lex and parse, and its tokens must be the input's, up to exactly the token
// changes rustfmt makes. Both texts are reduced to a canonical token list
// derived from their own parse trees, independently of the formatter:
//
//  - punctuation is split into single characters (`||` == `| |`, `>>` == `> >`);
//  - a `,` right before a closing `)` `]` `}` `>` `|` is dropped, except the
//    `,` of a one-element tuple `(x,)` (a paren group whose opener does not
//    follow a name / `)` / `]` / `>` / `!`), which is significant;
//  - the trailing `,` of a where clause, and the `;` closing a macro_rules!
//    body's last rule;
//  - match arms: the `,` after an arm, and the braces of an arm body that is a
//    plain block holding one tail expression (rustfmt adds and removes both);
//  - closures without a return type: the braces of such a body;
//  - `;` of empty statements and of `while`/`loop`/`for`/`return`/`break`/
//    `continue` statements (rustfmt drops the first, adds the second);
//  - `((e))` -> `(e)` (remove_nested_parens);
//  - `extern` without an ABI string gets `"C"` (force_explicit_abi);
//  - `pub(in crate|self|super)` -> `pub(crate|self|super)`;
//  - `#[derive(A, B)]` == `#[derive(A)] #[derive(B)]` (merge_derives);
//  - a run of consecutive `use` items (also `extern crate`, `mod x;`) is
//    compared as the sorted multiset of its flattened import paths, each with
//    its attributes and visibility (reorder_imports / reorder_modules and
//    rustfmt's use-tree normalisation);
//  - comments (doc comments included) are compared as a multiset of their
//    texts with whitespace runs collapsed.
// Macro arguments in `(..)` / `[..]` that parse as an expression list are
// canonicalised like code, since rustfmt formats them as code.
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0)
// in the sense that the allowed changes are rustfmt's; the check itself is mep's.
#include <stdlib.h>
#include <string.h>

#include "rust_format_internal.h"
#include "rust_format_token_check.h"

/// One entry of the C++ std::map<uint32_t, ...> tables (kept sorted by key).
typedef struct {
    uint32_t key;
    uint32_t end;       // replace: the exclusive end token
    StrViewVec words;   // the tokens
} CanonEdit;
typedef ARRAY(CanonEdit) CanonEditVec;

/// std::map::operator[]: the entry for `key`, inserted (empty) when absent.
static CanonEdit *edit_slot(CanonEditVec *map, uint32_t key) {
    size_t lo = 0, hi = map->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (map->items[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < map->len && map->items[lo].key == key) return &map->items[lo];
    CanonEdit fresh = {key, 0, {NULL, 0, 0}};
    rf_push(map, fresh);  // grow by one, then shift into place
    memmove(&map->items[lo + 1], &map->items[lo], (map->len - 1 - lo) * sizeof(CanonEdit));
    map->items[lo] = fresh;
    return &map->items[lo];
}

static bool edit_contains(const CanonEditVec *map, uint32_t key) {
    size_t lo = 0, hi = map->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (map->items[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < map->len && map->items[lo].key == key;
}

typedef ARRAY(RustFormatTokenSpan) TokenSpanVec;
typedef ARRAY(const Item *) ConstItemVec;

typedef struct {
    StrView token;
    uint32_t offset;
} CanonToken;
typedef ARRAY(CanonToken) CanonTokenVec;

typedef struct {
    ParseResult *pr;
    TokenSpanVec spans;
    CanonEditVec insert_after;  // token index -> extra tokens
    CanonEditVec replace;       // [lo, hi) -> tokens
    uint32_t depth;
} Canon;

static void canon_init(Canon *c, ParseResult *p) {
    c->pr = p;
    c->spans = (TokenSpanVec){NULL, 0, 0};
    c->insert_after = (CanonEditVec){NULL, 0, 0};
    c->replace = (CanonEditVec){NULL, 0, 0};
    c->depth = 0;
    for (size_t i = 0; i < p->tokens.len; i++) {
        const Token *token = &p->tokens.items[i];
        RustFormatTokenSpan s = {token->span.lo,
                                 token->span.hi,
                                 (RustLexTokenKind)token->kind,
                                 (RustLexKeyword)token->kw,
                                 false,
                                 token->synthetic,
                                 token->kind == RUST_TOK_Literal && token->lit == RUST_LIT_Float &&
                                     token->suffix.len == 0};
        rf_push(&c->spans, s);
    }
}

static StrView canon_src(const Canon *c) { return c->pr->source; }

static uint32_t tok_at(const Canon *c, uint32_t pos) {
    return rust_format_token_starting_at(c->spans.items, c->spans.len, pos);
}
static uint32_t tok_ending_at(const Canon *c, uint32_t pos) {
    return rust_format_token_ending_at(c->spans.items, c->spans.len, pos);
}
static bool is_tok(const Canon *c, uint32_t i, Tok k) { return i < c->pr->tokens.len && c->pr->tokens.items[i].kind == k; }

static void drop_braces_of(Canon *c, const Block *b) {
    rust_format_drop_pair(c->spans.items, c->spans.len, b->span.lo, b->span.hi, RUST_TOK_OpenBrace,
                          RUST_TOK_CloseBrace);
}

// A plain block holding exactly one tail expression (no semicolon).
static bool single_expr_block(const Expr *e) {
    if (!e || e->kind != RUST_AST_EXPR_Block || e->has_label || e->attrs.len != 0) return false;
    const Block *b = e->block;
    return b && b->rules == BlockCheckMode_Default && b->stmts.len == 1 &&
           b->stmts.items[0]->kind == RUST_AST_STMT_Expr;
}

// ------------------------------------------------------------------ walk

static void c_item(Canon *c, const Item *it);
static void c_vis(Canon *c, const Visibility *v);
static void c_field(Canon *c, const FieldDef *f);
static void c_where(Canon *c, const WhereClause *w);
static void c_generic_param(Canon *c, const GenericParam *gp);
static void c_bound(Canon *c, const GenericBound *b);
static void c_path(Canon *c, const Path *p);
static void c_fn_decl(Canon *c, const FnDecl *d);
static void c_ty(Canon *c, const Ty *t);
static void c_pat(Canon *c, const Pat *p);
static void c_mac(Canon *c, const MacCall *m);
static void c_block(Canon *c, const Block *b);
static void c_stmts(Canon *c, const StmtPtrVec *ss);
static void c_item_list(Canon *c, const ItemPtrVec *items);
static void c_item_runs(Canon *c, const ConstItemVec *items);
static void c_expr(Canon *c, const Expr *e);

static void c_item(Canon *c, const Item *it) {
    if (!it || ++c->depth > 400) return;
    c_where(c, &it->generics.where_clause);
    c_where(c, &it->after_where_clause);
    for (size_t i = 0; i < it->generics.params.len; i++) c_generic_param(c, it->generics.params.items[i]);
    c_vis(c, &it->vis);
    if (it->ty) c_ty(c, it->ty);
    if (it->expr) c_expr(c, it->expr);
    if (it->sig.decl) c_fn_decl(c, it->sig.decl);
    if (it->body) c_block(c, it->body);
    c_item_list(c, &it->items);
    for (size_t i = 0; i < it->variants.len; i++) {
        const Variant *v = it->variants.items[i];
        if (v->disr_expr) c_expr(c, v->disr_expr->value);
        for (size_t k = 0; k < v->data.fields.len; k++) c_field(c, v->data.fields.items[k]);
    }
    for (size_t i = 0; i < it->data.fields.len; i++) c_field(c, it->data.fields.items[i]);
    for (size_t i = 0; i < it->bounds.len; i++) c_bound(c, &it->bounds.items[i]);
    if (it->mac) c_mac(c, it->mac);
    if (it->kind == RUST_AST_ITEM_MacroDef && it->macro_rules) {
        // rustfmt ends the last rule with `;`.
        uint32_t t = it->macro_body.tok_hi;
        if (t > it->macro_body.tok_lo && is_tok(c, t - 1, RUST_TOK_Semi)) c->spans.items[t - 1].drop = true;
    }
    c->depth--;
}

static void c_vis(Canon *c, const Visibility *v) {
    if (v->kind != Visibility_Restricted || v->shorthand || !v->path) return;
    if (v->path->segments.len == 1) {
        StrView name = v->path->segments.items[0].ident.name;
        rust_format_drop_visibility_in(c->spans.items, c->spans.len, v->span.lo, v->span.hi, name);
    }
}

static void c_field(Canon *c, const FieldDef *f) {
    if (f->ty) c_ty(c, f->ty);
    if (f->default_) c_expr(c, f->default_->value);
}

static void c_where(Canon *c, const WhereClause *w) {
    if (!w->has_where_token || w->predicates.len == 0) return;
    rust_format_drop_where_comma(c->spans.items, c->spans.len, w->span.lo, w->span.hi);
    for (size_t i = 0; i < w->predicates.len; i++) {
        const WherePredicate *p = w->predicates.items[i];
        if (p->bounded_ty) c_ty(c, p->bounded_ty);
        if (p->lhs_ty) c_ty(c, p->lhs_ty);
        if (p->rhs_ty) c_ty(c, p->rhs_ty);
        for (size_t k = 0; k < p->bounds.len; k++) c_bound(c, &p->bounds.items[k]);
    }
}

static void c_generic_param(Canon *c, const GenericParam *gp) {
    for (size_t i = 0; i < gp->bounds.len; i++) c_bound(c, &gp->bounds.items[i]);
    if (gp->default_ty) c_ty(c, gp->default_ty);
    if (gp->const_ty) c_ty(c, gp->const_ty);
    if (gp->const_default) c_expr(c, gp->const_default->value);
}

static void c_bound(Canon *c, const GenericBound *b) {
    if (b->kind == GenericBound_Trait && b->trait.trait_ref) c_path(c, b->trait.trait_ref);
}

static void c_path(Canon *c, const Path *p) {
    if (!p) return;
    for (size_t i = 0; i < p->segments.len; i++) {
        const PathSegment *s = &p->segments.items[i];
        if (!s->args) continue;
        for (size_t k = 0; k < s->args->args.len; k++) {
            const AngleBracketedArg *a = &s->args->args.items[k];
            if (a->is_constraint) {
                if (a->constraint && a->constraint->term_ty) c_ty(c, a->constraint->term_ty);
                if (a->constraint && a->constraint->term_const.value) c_expr(c, a->constraint->term_const.value);
            } else if (a->arg.kind == GenericArg_Type) {
                c_ty(c, a->arg.ty);
            } else if (a->arg.kind == GenericArg_Const) {
                c_expr(c, a->arg.konst.value);
            }
        }
        for (size_t k = 0; k < s->args->inputs.len; k++) c_ty(c, s->args->inputs.items[k]);
        if (s->args->output.ty) c_ty(c, s->args->output.ty);
    }
}

static void c_fn_decl(Canon *c, const FnDecl *d) {
    for (size_t i = 0; i < d->inputs.len; i++) {
        const Param *p = d->inputs.items[i];
        if (p->ty) c_ty(c, p->ty);
        if (p->pat) c_pat(c, p->pat);
    }
    if (d->output.ty) c_ty(c, d->output.ty);
}

static void c_ty(Canon *c, const Ty *t) {
    if (!t || ++c->depth > 400) return;
    if (t->inner) c_ty(c, t->inner);
    if (t->len.value) c_expr(c, t->len.value);
    for (size_t i = 0; i < t->elems.len; i++) c_ty(c, t->elems.items[i]);
    if (t->path) c_path(c, t->path);
    if (t->qself && t->qself->ty) c_ty(c, t->qself->ty);
    for (size_t i = 0; i < t->bounds.len; i++) c_bound(c, &t->bounds.items[i]);
    if (t->fn_ptr && t->fn_ptr->decl) c_fn_decl(c, t->fn_ptr->decl);
    if (t->mac) c_mac(c, t->mac);
    c->depth--;
}

static void c_pat(Canon *c, const Pat *p) {
    if (!p || ++c->depth > 400) return;
    if (p->sub) c_pat(c, p->sub);
    for (size_t i = 0; i < p->elems.len; i++) c_pat(c, p->elems.items[i]);
    for (size_t i = 0; i < p->fields.len; i++) c_pat(c, p->fields.items[i].pat);
    if (p->expr) c_expr(c, p->expr);
    if (p->range_lo) c_expr(c, p->range_lo);
    if (p->range_hi) c_expr(c, p->range_hi);
    if (p->path) c_path(c, p->path);
    if (p->mac) c_mac(c, p->mac);
    if (p->guard && p->guard->cond) c_expr(c, p->guard->cond);
    c->depth--;
}

static void c_mac(Canon *c, const MacCall *m) {
    if (!m || m->args.delim == DelimKind_Brace) return;
    if (m->args.tok_hi <= m->args.tok_lo) return;
    Fragment f = rust_parse_fragment(c->pr, m->args.tok_lo, m->args.tok_hi, FragmentKind_ExprList, false);
    if (!f.ok) return;
    for (size_t i = 0; i < f.exprs.len; i++) c_expr(c, f.exprs.items[i]);
}

static void c_block(Canon *c, const Block *b) {
    if (!b || ++c->depth > 400) return;
    c_stmts(c, &b->stmts);
    c->depth--;
}

static void c_stmts(Canon *c, const StmtPtrVec *ss) {
    ConstItemVec run = {NULL, 0, 0};
    for (size_t i = 0; i < ss->len; i++) {
        const Stmt *s = ss->items[i];
        if (s->kind == RUST_AST_STMT_Item) {
            rf_push(&run, s->item);
        } else {
            c_item_runs(c, &run);
            run.len = 0;
        }
        switch (s->kind) {
        case RUST_AST_STMT_Let:
            if (s->local->pat) c_pat(c, s->local->pat);
            if (s->local->ty) c_ty(c, s->local->ty);
            if (s->local->init) c_expr(c, s->local->init);
            if (s->local->els) c_block(c, s->local->els);
            break;
        case RUST_AST_STMT_Item: c_item(c, s->item); break;
        case RUST_AST_STMT_Expr: c_expr(c, s->expr); break;
        case RUST_AST_STMT_Semi: {
            c_expr(c, s->expr);
            switch (s->expr->kind) {
            case RUST_AST_EXPR_While:
            case RUST_AST_EXPR_Loop:
            case RUST_AST_EXPR_ForLoop:
            case RUST_AST_EXPR_Ret:
            case RUST_AST_EXPR_Break:
            case RUST_AST_EXPR_Continue: {
                uint32_t t = tok_ending_at(c, s->span.hi);
                if (t != UINT32_MAX && is_tok(c, t, RUST_TOK_Semi)) c->spans.items[t].drop = true;
                break;
            }
            default: break;
            }
            break;
        }
        case RUST_AST_STMT_Empty: {
            uint32_t t = tok_at(c, s->span.lo);
            if (is_tok(c, t, RUST_TOK_Semi)) c->spans.items[t].drop = true;
            break;
        }
        case RUST_AST_STMT_MacCall: c_mac(c, s->mac->mac); break;
        default: break;
        }
    }
    c_item_runs(c, &run);
    run.len = 0;
}

static void c_item_list(Canon *c, const ItemPtrVec *items) {
    ConstItemVec run = {NULL, 0, 0};
    for (size_t i = 0; i < items->len; i++) rf_push(&run, items->items[i]);
    c_item_runs(c, &run);
    for (size_t i = 0; i < items->len; i++) c_item(c, items->items[i]);
}

// ------------------------------------------------------------ use runs

typedef enum { RUN_NONE, RUN_USE, RUN_EXTERN_CRATE, RUN_MOD_DECL } RunKind;
static RunKind run_kind(const Item *it) {
    if (it->kind == RUST_AST_ITEM_Use) return RUN_USE;
    if (it->kind == RUST_AST_ITEM_ExternCrate) return RUN_EXTERN_CRATE;
    if (it->kind == RUST_AST_ITEM_Mod && !it->mod_inline) return RUN_MOD_DECL;
    return RUN_NONE;
}

static StrView token_text(const Canon *c, uint32_t i) {
    const Token *t = &c->pr->tokens.items[i];
    if (t->kind == RUST_TOK_DocComment) return SV_LIT("doc");
    return sv_sub(canon_src(c), t->span.lo, t->span.hi - t->span.lo);
}

static void tokens_text(const Canon *c, uint32_t lo_pos, uint32_t hi_pos, RfBuf *out) {
    for (uint32_t i = tok_at(c, lo_pos); i < c->pr->tokens.len && c->pr->tokens.items[i].span.hi <= hi_pos; i++) {
        if (c->pr->tokens.items[i].kind == RUST_TOK_Eof) break;
        rf_buf_push(out, token_text(c, i));
        rf_buf_push_char(out, ' ');
    }
}

static void flatten_use(const UseTree *t, StrView prefix, StrViewVec *out) {
    if (!t) return;
    RfBuf p = rf_buf_from(prefix);
    if (t->prefix) {
        for (size_t i = 0; i < t->prefix->segments.len; i++) {
            const PathSegment *s = &t->prefix->segments.items[i];
            if (p.len != 0 && p.ptr[p.len - 1] != ':') rf_buf_push(&p, SV_LIT("::"));
            StrView n = s->ident.name;
            bool root = sv_eq_cstr(n, "{{root}}");
            if (s->ident.raw) rf_buf_push(&p, SV_LIT("r#"));
            if (!root) rf_buf_push(&p, n);
            if (root) rf_buf_push(&p, SV_LIT("::"));
        }
    }
    StrView pv = rf_buf_view(&p);
    switch (t->kind) {
    case UseTree_Simple: {
        StrView e = pv;
        // `a::{self}` == `a`
        if (rf_ends_with(e, SV_LIT("::self"))) e.len -= 6;
        if (t->has_rename) e = rf_concat3(e, SV_LIT(" as "), t->rename.name);
        rf_push(out, e);
        break;
    }
    case UseTree_Glob:
        rf_push(out, rf_concat(pv, (pv.len == 0 || pv.ptr[pv.len - 1] == ':') ? SV_LIT("*") : SV_LIT("::*")));
        break;
    case UseTree_Nested:
        if (t->items.len == 0) rf_push(out, rf_concat(pv, SV_LIT("::{}")));
        for (size_t i = 0; i < t->items.len; i++) flatten_use(t->items.items[i], pv, out);
        break;
    default: break;
    }
}

static int cmp_entries(const void *a, const void *b) { return sv_cmp(*(const StrView *)a, *(const StrView *)b); }

static void c_item_runs(Canon *c, const ConstItemVec *items) {
    size_t i = 0;
    while (i < items->len) {
        RunKind k = run_kind(items->items[i]);
        if (k == RUN_NONE) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < items->len && run_kind(items->items[j]) == k) j++;
        StrViewVec entries = {NULL, 0, 0};
        for (size_t m = i; m < j; m++) {
            const Item *it = items->items[m];
            RfBuf head = RF_BUF_INIT;
            for (size_t a = 0; a < it->attrs.len; a++) {
                const Attribute *attr = &it->attrs.items[a];
                if (attr->is_doc_comment) rf_buf_push(&head, SV_LIT("doc "));
                else tokens_text(c, attr->span.lo, attr->span.hi, &head);
            }
            rf_buf_push_char(&head, '|');
            tokens_text(c, it->vis.span.lo, it->vis.span.hi, &head);
            rf_buf_push_char(&head, '|');
            StrView hv = rf_buf_view(&head);
            if (k == RUN_USE) {
                StrViewVec leaves = {NULL, 0, 0};
                flatten_use(it->use_tree, SV_LIT(""), &leaves);
                for (size_t l = 0; l < leaves.len; l++) rf_push(&entries, rf_concat(hv, leaves.items[l]));
            } else {
                RfBuf e = rf_buf_from(hv);
                tokens_text(c, it->span.lo, it->span.hi, &e);
                rf_push(&entries, rf_buf_view(&e));
            }
        }
        if (entries.len > 1) qsort(entries.items, entries.len, sizeof(StrView), cmp_entries);
        uint32_t lo = item_span_with_attributes(items->items[i]).lo;
        uint32_t hi = items->items[j - 1]->span.hi;
        uint32_t tlo = tok_at(c, lo);
        uint32_t thi = tok_at(c, hi);
        CanonEdit *slot = edit_slot(&c->replace, tlo);
        slot->end = thi;
        slot->words = entries;
        i = j;
    }
}

// ----------------------------------------------------------- expressions

static void c_expr(Canon *c, const Expr *e) {
    if (!e || ++c->depth > 400) return;
    if (e->lhs) c_expr(c, e->lhs);
    if (e->rhs) c_expr(c, e->rhs);
    for (size_t i = 0; i < e->exprs.len; i++) c_expr(c, e->exprs.items[i]);
    if (e->ty) c_ty(c, e->ty);
    if (e->pat) c_pat(c, e->pat);
    if (e->block) c_block(c, e->block);
    if (e->path) c_path(c, e->path);
    if (e->qself && e->qself->ty) c_ty(c, e->qself->ty);
    for (size_t i = 0; i < e->struct_fields.len; i++) c_expr(c, e->struct_fields.items[i].expr);
    if (e->anon_const.value) c_expr(c, e->anon_const.value);
    if (e->mac) c_mac(c, e->mac);
    if (e->seg.args) {
        PathSegment seg = e->seg;
        Path tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.segments.items = &seg;
        tmp.segments.len = 1;
        tmp.segments.cap = 1;
        c_path(c, &tmp);
    }
    switch (e->kind) {
    case RUST_AST_EXPR_Match:
        for (size_t i = 0; i < e->arms.len; i++) {
            const Arm *a = &e->arms.items[i];
            if (a->pat) {
                rust_format_drop_match_pipe(c->spans.items, c->spans.len, a->pat->span.lo);
                c_pat(c, a->pat);
            }
            if (a->guard && a->guard->cond) c_expr(c, a->guard->cond);
            if (a->body) {
                c_expr(c, a->body);
                if (single_expr_block(a->body)) drop_braces_of(c, a->body->block);
                if (a->has_comma) {
                    uint32_t t = tok_at(c, a->body->span.hi);
                    if (is_tok(c, t, RUST_TOK_Comma)) c->spans.items[t].drop = true;
                }
            } else if (a->has_comma) {
                uint32_t t = tok_at(c, a->pat->span.hi);
                if (is_tok(c, t, RUST_TOK_Comma)) c->spans.items[t].drop = true;
            }
        }
        break;
    case RUST_AST_EXPR_Closure:
        if (e->closure) {
            if (e->closure->fn_decl) c_fn_decl(c, e->closure->fn_decl);
            c_expr(c, e->closure->body);
            if (e->closure->fn_decl && fn_ret_ty_is_default(&e->closure->fn_decl->output) &&
                single_expr_block(e->closure->body))
                drop_braces_of(c, e->closure->body->block);
        }
        break;
    case RUST_AST_EXPR_Paren:
        if (e->lhs && e->lhs->kind == RUST_AST_EXPR_Paren && e->attrs.len == 0) {
            rust_format_drop_pair(c->spans.items, c->spans.len, e->span.lo, e->span.hi, RUST_TOK_OpenParen,
                                  RUST_TOK_CloseParen);
        }
        break;
    default: break;
    }
    c->depth--;
}

// -------------------------------------------------------- token-level rules

static void expand_derive(Canon *c, uint32_t i, uint32_t close) {
    const TokenVec *toks = &c->pr->tokens;
    StrViewVec out = {NULL, 0, 0};
    RfBuf cur = RF_BUF_INIT;
    for (uint32_t k = i + 4;; k++) {
        bool done = k >= close;
        if (done || toks->items[k].kind == RUST_TOK_Comma) {
            // flush
            if (cur.len != 0) {
                rf_push(&out, SV_LIT("#"));
                rf_push(&out, SV_LIT("["));
                rf_push(&out, SV_LIT("derive"));
                rf_push(&out, SV_LIT("("));
                rf_push(&out, rf_keep(rf_buf_view(&cur)));
                rf_push(&out, SV_LIT(")"));
                rf_push(&out, SV_LIT("]"));
            }
            cur = (RfBuf)RF_BUF_INIT;
            if (done) break;
        } else {
            rf_buf_push(&cur, token_text(c, k));
        }
    }
    if (!edit_contains(&c->replace, i)) {
        CanonEdit *slot = edit_slot(&c->replace, i);
        slot->end = close + 2;
        slot->words = out;
    }
}

static void token_edit(void *context, RustFormatTokenEdit edit, uint32_t start, uint32_t end) {
    Canon *canon = context;
    switch (edit) {
    case RUST_FORMAT_DROP_COMMA: canon->spans.items[start].drop = true; break;
    case RUST_FORMAT_INSERT_ABI: rf_push(&edit_slot(&canon->insert_after, start)->words, SV_LIT("\"C\"")); break;
    case RUST_FORMAT_EXPAND_DERIVE: expand_derive(canon, start, end - 2); break;
    }
}

static void token_rules(Canon *c) {
    ARRAY(RustFormatCheckToken) tokens = {NULL, 0, 0};
    for (size_t i = 0; i < c->pr->tokens.len; i++) {
        const Token *token = &c->pr->tokens.items[i];
        RustFormatCheckToken t = {(RustLexTokenKind)token->kind, (RustLexKeyword)token->kw, token->sym, token->raw};
        rf_push(&tokens, t);
    }
    rust_format_token_rules(tokens.items, c->pr->partner.items, tokens.len, token_edit, c);
}

static void push_canon_token(void *opaque, StrView token, uint32_t offset) {
    CanonToken t = {token.ptr ? token : sv_make("", 0), offset};
    rf_push((CanonTokenVec *)opaque, t);
}

static CanonTokenVec canonical(Canon *c) {
    ARRAY(RustFormatRewrite) replacements = {NULL, 0, 0};
    ARRAY(RustFormatRewrite) insertions = {NULL, 0, 0};
    for (size_t i = 0; i < c->replace.len; i++) {
        const CanonEdit *e = &c->replace.items[i];
        RustFormatRewrite r = {e->key, e->end, e->words.items, e->words.len};
        rf_push(&replacements, r);
    }
    for (size_t i = 0; i < c->insert_after.len; i++) {
        const CanonEdit *e = &c->insert_after.items[i];
        RustFormatRewrite r = {e->key, e->key, e->words.items, e->words.len};
        rf_push(&insertions, r);
    }
    CanonTokenVec output = {NULL, 0, 0};
    rust_format_canonical_tokens(canon_src(c), c->spans.items, c->spans.len, replacements.items, replacements.len,
                                 insertions.items, insertions.len, push_canon_token, &output);
    return output;
}

static CanonTokenVec canonical_tokens(ParseResult *pr) {
    Canon c;
    canon_init(&c, pr);
    token_rules(&c);
    for (size_t i = 0; i < pr->crate->items.len; i++) c_item(&c, pr->crate->items.items[i]);
    {
        ConstItemVec run = {NULL, 0, 0};
        for (size_t i = 0; i < pr->crate->items.len; i++) rf_push(&run, pr->crate->items.items[i]);
        c_item_runs(&c, &run);
    }
    return canonical(&c);
}

typedef ARRAY(RustFormatCommentRange) CommentRangeVec;

static CommentRangeVec comment_ranges(const ParseResult *parsed) {
    CommentRangeVec ranges = {NULL, 0, 0};
    for (size_t i = 0; i < parsed->comments.len; i++) {
        RustFormatCommentRange r = {parsed->comments.items[i].span.lo, parsed->comments.items[i].span.hi};
        rf_push(&ranges, r);
    }
    return ranges;
}

static RfCheckFailure check_failure(StrView msg, uint32_t pos) {
    RfCheckFailure f = {true, msg, pos};
    return f;
}

static RfCheckFailure compare(ParseResult *in, ParseResult *out) {
    CommentRangeVec in_ranges = comment_ranges(in);
    CommentRangeVec out_ranges = comment_ranges(out);
    uint32_t comment_offset = 0;
    RustFormatTokenDiff comment_difference =
        rust_format_compare_comments(in->source, in_ranges.items, in_ranges.len, out->source, out_ranges.items,
                                     out_ranges.len, &comment_offset);
    if (comment_difference == RUST_FORMAT_LOST)
        return check_failure(SV_LIT("a comment was lost or changed"), comment_offset);
    if (comment_difference == RUST_FORMAT_ADDED) return check_failure(SV_LIT("a comment was added"), 0);

    CanonTokenVec a = canonical_tokens(in);
    CanonTokenVec b = canonical_tokens(out);
    StrViewVec before = {NULL, 0, 0}, after = {NULL, 0, 0};
    for (size_t i = 0; i < a.len; i++) rf_push(&before, a.items[i].token);
    for (size_t i = 0; i < b.len; i++) rf_push(&after, b.items[i].token);
    size_t n = 0;
    switch (rust_format_compare_tokens(before.items, before.len, after.items, after.len, &n)) {
    case RUST_FORMAT_CHANGED:
        return check_failure(rf_fmt("token `" RF_SV_FMT "` became `" RF_SV_FMT "`", RF_SV_ARG(a.items[n].token),
                                    RF_SV_ARG(b.items[n].token)),
                             a.items[n].offset);
    case RUST_FORMAT_LOST:
        return check_failure(rf_fmt("token `" RF_SV_FMT "` was lost", RF_SV_ARG(a.items[n].token)),
                             a.items[n].offset);
    case RUST_FORMAT_ADDED:
        return check_failure(rf_fmt("token `" RF_SV_FMT "` was added", RF_SV_ARG(b.items[n].token)),
                             a.len == 0 ? 0u : a.items[a.len - 1].offset);
    case RUST_FORMAT_SAME: break;
    }
    RfCheckFailure none = {false, {"", 0}, 0};
    return none;
}

RfCheckFailure rf_check_tokens(const ParseResult *in, StrView out_text, Edition edition) {
    ParseOptions po = INIT_ParseOptions;
    po.edition = edition;
    ParseResult *out = rust_parse_file(out_text, po);
    if (!out) return check_failure(SV_LIT("the output could not be parsed"), 0);
    if (out->diagnostics.len != 0) {
        const Diagnostic *d = &out->diagnostics.items[0];
        RfCheckFailure f = check_failure(
            rf_fmt("the output does not parse (line %u of the output: " RF_SV_FMT ")", d->line, RF_SV_ARG(d->message)),
            0);
        rust_parse_free(out);
        return f;
    }
    // The input's macro arguments are re-parsed into its arena (the C++ const_cast).
    RfCheckFailure f = compare((ParseResult *)(uintptr_t)in, out);
    rust_parse_free(out);  // f's message is in the session arena
    return f;
}
