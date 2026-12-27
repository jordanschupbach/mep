// The Haskell formatter's expressions, patterns and types: ormolu's
// Printer/Meat/Declaration/Value.hs, OpTree.hs and Printer/Meat/Type.hs over
// tree-sitter-haskell nodes. A node kind this file has no rule for is printed
// as written (hf_verbatim), shifted with its first line.
#include "haskell_format_internal.h"

#include <stdlib.h>
#include <string.h>

typedef ARRAY(TSNode) Nodes;

static void nodes_named(TSNode n, Nodes *out) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!hf_is_extra(c)) array_push(out, c);
    }
}

static bool type_is(TSNode n, const char *t) { return hf_is(n, t); }

static TSNode first_named(TSNode n) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (!hf_is_extra(c)) return c;
    }
    return (TSNode){0};
}

static bool rows_one_line(int a, int b) { return a == b; }

// --- brackets ---------------------------------------------------------------

typedef void (*HfBody)(Hf *h, void *arg);

// ormolu's brackets_ False open close style m: sitcc (vlayout single multi)
static void brackets(Hf *h, const char *open, const char *close, bool shifted, HfBody body, void *arg) {
    const HfCtx outer = hf_save(h);
    hf_sitcc_begin(h);
    if (!h->multiline) {
        hf_txt_c(h, open);
        body(h, arg);
        hf_txt_c(h, close);
    } else {
        hf_txt_c(h, open);
        hf_space(h);
        const HfCtx in = hf_save(h);
        hf_sitcc_begin(h);
        body(h, arg);
        hf_restore(h, in);
        hf_newline(h);
        if (shifted) {
            const int saved = hf_inci_begin(h);
            hf_txt_c(h, close);
            h->indent = saved;
        } else {
            hf_txt_c(h, close);
        }
    }
    hf_restore(h, outer);
}

typedef void (*HfItem)(Hf *h, TSNode n);

typedef struct SepArg {
    TSNode *items;
    size_t count;
    HfItem item;
    bool sitcc;
} SepArg;

static void comma_sep_body(Hf *h, void *p) {
    SepArg *a = p;
    for (size_t i = 0; i < a->count; ++i) {
        if (i) {
            hf_txt_c(h, ",");
            hf_breakpoint(h);
        }
        if (a->sitcc) {
            const HfCtx c = hf_save(h);
            hf_sitcc_begin(h);
            a->item(h, a->items[i]);
            hf_restore(h, c);
        } else {
            a->item(h, a->items[i]);
        }
    }
}

static void bracket_list(Hf *h, const char *open, const char *close, bool shifted, TSNode *items, size_t count,
                         HfItem item, bool sitcc) {
    SepArg a = {items, count, item, sitcc};
    brackets(h, open, close, shifted, comma_sep_body, &a);
}

static void expr_item(Hf *h, TSNode n) { hf_expr(h, n); }
static void pat_item(Hf *h, TSNode n) { hf_pat(h, n); }
static void type_item(Hf *h, TSNode n) { hf_type(h, n); }

static void place_hanging(Hf *h, HfPlacement p, HfItem body, TSNode n) {
    if (p == HF_HANGING) {
        hf_space(h);
        body(h, n);
    } else {
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        body(h, n);
        h->indent = saved;
    }
}

// --- names ------------------------------------------------------------------

static bool has_space(StrView t) {
    for (size_t i = 0; i < t.len; ++i)
        if (t.ptr[i] == ' ' || t.ptr[i] == '\n' || t.ptr[i] == '\t') return true;
    return false;
}

void hf_name(Hf *h, TSNode n) {
    HfLoc loc = hf_enter(h, n);
    StrView t = hf_text(h, n);
    if (type_is(n, "prefix_id") && has_space(t)) {
        // ( + ) -> (+)
        Str s = STR_INIT;
        for (size_t i = 0; i < t.len; ++i)
            if (t.ptr[i] != ' ' && t.ptr[i] != '\n') str_push(&s, t.ptr[i]);
        if (sv_starts_with(str_view(&s), SV_LIT("(#"))) hf_verbatim(h, n);
        else hf_atom(h, str_view(&s));
        str_free(&s);
    } else if (has_space(t)) {
        hf_verbatim(h, n);
    } else {
        hf_atom(h, t);
        hf_skip_comments_in(h, n);
    }
    hf_leave(h, loc);
}

static bool is_atom_kind(TSNode n) {
    static const char *const kinds[] = {"variable",  "constructor", "name",     "qualified", "literal",
                                        "integer",   "float",       "char",     "string",    "unit",
                                        "wildcard",  "operator",    "implicit_variable", "label",
                                        "empty_list", "star",       "constructor_operator", "unboxed_unit",
                                        "prefix_tuple", "prefix_list", "prefix_unboxed_tuple", "prefix_unboxed_sum",
                                        "field_name", "type_role", "all_names", "module", "module_id"};
    const char *t = ts_node_type(n);
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; ++i)
        if (!strcmp(t, kinds[i])) return true;
    return false;
}

// --- operator trees -----------------------------------------------------------

typedef struct OpTree OpTree;
struct OpTree {
    TSNode leaf;       // non-null for a leaf
    OpTree **kids;     // branches
    TSNode *ops;       // count - 1 operators
    HfFix *fix;        // their fixities
    size_t count;
    HfSpan span;
};

typedef ARRAY(OpTree *) OpTrees;

static OpTree *op_leaf(TSNode n) {
    OpTree *t = calloc(1, sizeof *t);
    t->leaf = n;
    t->span = hf_span(n);
    return t;
}

static void op_free(OpTree *t) {
    if (!t) return;
    for (size_t i = 0; i < t->count; ++i) op_free(t->kids[i]);
    free(t->kids);
    free(t->ops);
    free(t->fix);
    free(t);
}

static void flatten_infix(TSNode n, Nodes *exprs, Nodes *ops) {
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (hf_is_extra(c)) continue;
        const char *f = ts_node_field_name_for_named_child(n, i);
        if (f && !strcmp(f, "operator")) {
            array_push(ops, c);
        } else if (type_is(c, "infix")) {
            flatten_infix(c, exprs, ops);
        } else {
            array_push(exprs, c);
        }
    }
}

static StrView op_name(const Hf *h, TSNode op) {
    StrView t = hf_text(h, op);
    if (hf_is(op, "infix_id")) {
        TSNode inner = first_named(op);
        if (!ts_node_is_null(inner)) t = hf_text(h, inner);
    }
    return t;
}

static HfSpan span_union(HfSpan a, HfSpan b) {
    HfSpan r = a;
    if (b.start < r.start) {
        r.start = b.start;
        r.start_row = b.start_row;
        r.start_col = b.start_col;
    }
    if (b.end > r.end) {
        r.end = b.end;
        r.end_row = b.end_row;
        r.end_col = b.end_col;
    }
    return r;
}

// ormolu's reassociateFlatOpTree (Printer/Operators.hs), over approximate
// fixities: split at the loosest operators when they can be told apart,
// else group the tightest, else split at the hard splitters ($ and kin).
static int compare_fix(HfFix a, HfFix b) {
    const bool same = a.named && b.named && sv_eq(a.name, b.name);
    if (a.min == b.min && a.max == b.max && (a.min == a.max || same)) return 0;
    if (a.max < b.min) return -1;
    if (b.max < a.min) return 1;
    return 2;
}

static HfFix combine_fix(HfFix a, HfFix b) {
    HfFix r = a;
    if (a.dir != b.dir) r.dir = 0;
    r.min = a.min < b.min ? a.min : b.min;
    r.max = a.max > b.max ? a.max : b.max;
    r.named = false;
    return r;
}

static bool is_hard_fix(HfFix f) { return f.dir == 'r' && f.min == 0 && f.max == 0; }

static OpTree *branch_of(OpTree **kids, TSNode *ops, HfFix *fix, size_t n) {
    OpTree *t = calloc(1, sizeof *t);
    t->kids = malloc(n * sizeof *t->kids);
    t->ops = malloc((n ? n - 1 : 0) * sizeof *t->ops + 1);
    t->fix = malloc((n ? n - 1 : 0) * sizeof *t->fix + 1);
    t->count = n;
    for (size_t i = 0; i < n; ++i) t->kids[i] = kids[i];
    for (size_t i = 0; i + 1 < n; ++i) {
        t->ops[i] = ops[i];
        t->fix[i] = fix[i];
    }
    t->span = kids[0]->span;
    for (size_t i = 1; i < n; ++i) t->span = span_union(t->span, kids[i]->span);
    return t;
}

static OpTree *reassoc(OpTree **exprs, TSNode *ops, HfFix *fix, size_t n);

static OpTree *from_sub(OpTree **exprs, TSNode *ops, HfFix *fix, size_t n) {
    return n == 1 ? exprs[0] : reassoc(exprs, ops, fix, n);
}

static OpTree *split_at(OpTree **exprs, TSNode *ops, HfFix *fix, size_t n, const bool *at) {
    OpTrees kids = ARRAY_INIT;
    ARRAY(TSNode) kops = ARRAY_INIT;
    ARRAY(HfFix) kfix = ARRAY_INIT;
    size_t start = 0;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (!at[i]) continue;
        array_push(&kids, from_sub(exprs + start, ops + start, fix + start, i + 1 - start));
        array_push(&kops, ops[i]);
        array_push(&kfix, fix[i]);
        start = i + 1;
    }
    array_push(&kids, from_sub(exprs + start, ops + start, fix + start, n - start));
    OpTree *t = branch_of(kids.items, kops.items, kfix.items, kids.len);
    array_free(&kids);
    array_free(&kops);
    array_free(&kfix);
    return t;
}

static OpTree *group_at(OpTree **exprs, TSNode *ops, HfFix *fix, size_t n, const bool *at) {
    OpTrees kids = ARRAY_INIT;
    ARRAY(TSNode) kops = ARRAY_INIT;
    ARRAY(HfFix) kfix = ARRAY_INIT;
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j + 1 < n && at[j]) ++j; // exprs i..j joined by the tightest operators
        array_push(&kids, from_sub(exprs + i, ops + i, fix + i, j + 1 - i));
        if (j + 1 < n) {
            array_push(&kops, ops[j]);
            array_push(&kfix, fix[j]);
        }
        i = j + 1;
    }
    OpTree *t = branch_of(kids.items, kops.items, kfix.items, kids.len);
    array_free(&kids);
    array_free(&kops);
    array_free(&kfix);
    return t;
}

static OpTree *reassoc(OpTree **exprs, TSNode *ops, HfFix *fix, size_t n) {
    if (n == 1) return exprs[0];
    bool *min_at = calloc(n, 1), *max_at = calloc(n, 1), *hard_at = calloc(n, 1);
    HfFix mn = fix[0], mx = fix[0];
    bool has_min = true, has_max = true, any_hard = false;
    min_at[0] = max_at[0] = true;
    for (size_t i = 1; i + 1 < n; ++i) {
        switch (compare_fix(fix[i], mn)) {
        case 0:
            if (has_min) min_at[i] = true;
            break;
        case -1:
            mn = fix[i];
            memset(min_at, 0, n);
            min_at[i] = true;
            has_min = true;
            break;
        case 1: break;
        default:
            mn = combine_fix(mn, fix[i]);
            has_min = false;
            memset(min_at, 0, n);
            break;
        }
        switch (compare_fix(fix[i], mx)) {
        case 0:
            if (has_max) max_at[i] = true;
            break;
        case 1:
            mx = fix[i];
            memset(max_at, 0, n);
            max_at[i] = true;
            has_max = true;
            break;
        case -1: break;
        default:
            mx = combine_fix(mx, fix[i]);
            has_max = false;
            memset(max_at, 0, n);
            break;
        }
    }
    for (size_t i = 0; i + 1 < n; ++i)
        if (is_hard_fix(fix[i])) hard_at[i] = any_hard = true;
    OpTree *t;
    if (has_min) t = split_at(exprs, ops, fix, n, min_at);
    else if (has_max) t = group_at(exprs, ops, fix, n, max_at);
    else if (any_hard) t = split_at(exprs, ops, fix, n, hard_at);
    else t = branch_of(exprs, ops, fix, n);
    free(min_at);
    free(max_at);
    free(hard_at);
    return t;
}

static OpTree *build_tree(const Hf *h, TSNode *exprs, TSNode *ops, size_t n) {
    OpTree **leaves = malloc(n * sizeof *leaves);
    HfFix *fix = malloc(n * sizeof *fix);
    for (size_t i = 0; i < n; ++i) leaves[i] = op_leaf(exprs[i]);
    for (size_t i = 0; i + 1 < n; ++i) fix[i] = hf_fixity(h, op_name(h, ops[i]));
    OpTree *t = reassoc(leaves, ops, fix, n);
    free(leaves);
    free(fix);
    return t;
}

static bool span_one_line(HfSpan s) { return s.start_row == s.end_row; }

static HfPlacement op_branch_placement(const Hf *h, const OpTree *first, const OpTree *last) {
    if (rows_one_line(first->span.start_row, last->span.start_row) && !ts_node_is_null(last->leaf))
        return hf_expr_placement(h, last->leaf);
    return HF_NORMAL;
}

static void print_op(Hf *h, TSNode op) {
    HfLoc loc = hf_enter(h, op);
    if (type_is(op, "infix_id")) {
        hf_txt_c(h, "`");
        TSNode inner = first_named(op);
        hf_atom(h, ts_node_is_null(inner) ? hf_text(h, op) : hf_text(h, inner));
        hf_txt_c(h, "`");
    } else {
        hf_atom(h, hf_text(h, op));
    }
    hf_leave(h, loc);
}


static const OpTree *rightmost(const OpTree *t) {
    while (ts_node_is_null(t->leaf)) t = t->kids[t->count - 1];
    return t;
}

static void print_tree(Hf *h, const OpTree *t, bool shifted);

typedef struct PutOps {
    const OpTree *t;
    size_t index; // print ops[index-1] and kids[index] onwards
    bool trailing;
    HfPlacement placement;
} PutOps;

static void put_ops(Hf *h, PutOps p);

static void put_ops_trailing_rest(Hf *h, void *arg) {
    PutOps *p = arg;
    print_tree(h, p->t->kids[p->index], false);
    PutOps next = *p;
    next.index++;
    put_ops(h, next);
}

static void put_ops(Hf *h, PutOps p) {
    const OpTree *t = p.t;
    if (p.index >= t->count) return;
    const bool is_last = p.index + 1 == t->count;
    const OpTree *expr = t->kids[p.index];
    const OpTree *prev = t->kids[p.index - 1];
    if (p.trailing) {
        hf_space(h);
        print_op(h, t->ops[p.index - 1]);
        HfPlacement pl = HF_NORMAL;
        if (is_last && !span_one_line(expr->span)) pl = op_branch_placement(h, prev, expr);
        if (pl == HF_HANGING) {
            hf_space(h);
            put_ops_trailing_rest(h, &p);
        } else {
            hf_breakpoint(h);
            const int saved = hf_inci_begin(h);
            put_ops_trailing_rest(h, &p);
            h->indent = saved;
        }
    } else {
        if (p.placement == HF_HANGING) {
            hf_space(h);
            print_op(h, t->ops[p.index - 1]);
            hf_space(h);
            print_tree(h, expr, false);
        } else {
            hf_breakpoint(h);
            const int saved = hf_inci_begin(h);
            print_op(h, t->ops[p.index - 1]);
            hf_space(h);
            print_tree(h, expr, false);
            h->indent = saved;
        }
        PutOps next = p;
        next.index++;
        put_ops(h, next);
    }
}

static bool is_do_leaf(const OpTree *t) { return !ts_node_is_null(t->leaf) && type_is(t->leaf, "do"); }

static void print_tree(Hf *h, const OpTree *t, bool shifted) {
    if (!ts_node_is_null(t->leaf)) {
        hf_expr_s(h, t->leaf, shifted, false);
        return;
    }
    const HfPlacement placement = op_branch_placement(h, t->kids[0], t->kids[t->count - 1]);
    bool trailing = true;
    for (size_t i = 0; i + 1 < t->count; ++i) {
        const OpTree *prev = t->kids[i];
        if (!(is_hard_fix(t->fix[i]) && span_one_line(prev->span) && placement == HF_NORMAL &&
              !is_do_leaf(rightmost(prev)))) {
            trailing = false;
            break;
        }
    }
    const HfCtx saved = hf_save(h);
    h->multiline = !span_one_line(t->span);
    print_tree(h, t->kids[0], shifted);
    PutOps p = {t, 1, trailing, placement};
    put_ops(h, p);
    hf_restore(h, saved);
}

static OpTree *expr_op_tree(const Hf *h, TSNode infix) {
    Nodes exprs = ARRAY_INIT, ops = ARRAY_INIT;
    flatten_infix(infix, &exprs, &ops);
    OpTree *t = NULL;
    if (exprs.len == ops.len + 1 && exprs.len >= 2) t = build_tree(h, exprs.items, ops.items, exprs.len);
    array_free(&exprs);
    array_free(&ops);
    return t;
}

// --- placement ------------------------------------------------------------------

static TSNode last_operand(TSNode infix) {
    TSNode r = hf_field(infix, "right_operand");
    while (!ts_node_is_null(r) && type_is(r, "infix")) r = hf_field(r, "right_operand");
    return r;
}

static TSNode last_operator(TSNode infix) {
    TSNode r = infix;
    while (type_is(hf_field(r, "right_operand"), "infix")) r = hf_field(r, "right_operand");
    return hf_field(r, "operator");
}

HfPlacement hf_expr_placement(const Hf *h, TSNode n) {
    if (ts_node_is_null(n)) return HF_NORMAL;
    if (type_is(n, "lambda")) {
        TSNode pats = hf_field(n, "patterns");
        return !ts_node_is_null(pats) && hf_one_line(pats) ? HF_HANGING : HF_NORMAL;
    }
    if (type_is(n, "lambda_case") || type_is(n, "lambda_cases") || type_is(n, "case") || type_is(n, "do"))
        return HF_HANGING;
    if (type_is(n, "infix")) {
        TSNode op = last_operator(n);
        if (!ts_node_is_null(op) && sv_eq_cstr(hf_text(h, op), "$")) return hf_expr_placement(h, last_operand(n));
        return HF_NORMAL;
    }
    if (type_is(n, "apply")) return hf_expr_placement(h, hf_field(n, "argument"));
    return HF_NORMAL;
}

// --- expressions --------------------------------------------------------------

static void gather_apply(TSNode n, TSNode *func, Nodes *args) {
    TSNode f = n;
    Nodes rev = ARRAY_INIT;
    while (type_is(f, "apply")) {
        TSNode arg = hf_field(f, "argument");
        if (ts_node_is_null(arg)) break;
        array_push(&rev, arg);
        f = hf_field(f, "function");
        if (ts_node_is_null(f)) break;
    }
    *func = f;
    for (size_t i = rev.len; i-- > 0;) array_push(args, rev.items[i]);
    array_free(&rev);
}

static void print_apply(Hf *h, TSNode n, bool shifted) {
    TSNode func;
    Nodes args = ARRAY_INIT;
    gather_apply(n, &func, &args);
    if (ts_node_is_null(func) || args.len == 0) {
        hf_verbatim(h, n);
        array_free(&args);
        return;
    }
    TSNode lastp = args.items[args.len - 1];
    const bool init_one_line = ts_node_start_point(func).row == ts_node_start_point(lastp).row;
    const HfPlacement placement = init_one_line ? hf_expr_placement(h, lastp) : HF_NORMAL;
    if (placement == HF_NORMAL) {
        hf_expr_s(h, func, shifted, true);
        hf_breakpoint(h);
        int saved = hf_inci_begin(h);
        for (size_t i = 0; i + 1 < args.len; ++i) {
            if (i) hf_breakpoint(h);
            hf_expr(h, args.items[i]);
        }
        h->indent = saved;
        saved = hf_inci_begin(h);
        if (args.len > 1) hf_breakpoint(h);
        hf_expr(h, lastp);
        h->indent = saved;
    } else {
        const HfCtx c = hf_save(h);
        h->multiline = !init_one_line;
        hf_expr_s(h, func, shifted, true);
        for (size_t i = 0; i + 1 < args.len; ++i) {
            hf_breakpoint(h);
            hf_expr(h, args.items[i]);
        }
        hf_restore(h, c);
        hf_space(h);
        hf_expr(h, lastp);
    }
    array_free(&args);
}

typedef struct ParenArg {
    TSNode inner;
    int kind; // 0 expr, 1 pat, 2 type
} ParenArg;

static void paren_body(Hf *h, void *p) {
    ParenArg *a = p;
    if (a->kind == 0) hf_expr(h, a->inner);
    else if (a->kind == 1) hf_pat(h, a->inner);
    else hf_type(h, a->inner);
}

static bool comments_inside_multirow(const Hf *h, TSNode n, TSNode inner) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    for (size_t i = h->next_comment; i < h->comments.len; ++i) {
        const HfComment *c = &h->comments.items[i];
        if (c->start >= e) break;
        if (c->lines.len == 0 || c->start < s) continue;
        if (c->start_row != (int)ts_node_start_point(inner).row || c->end_row != (int)ts_node_end_point(inner).row)
            return true;
    }
    return false;
}

static void print_parens(Hf *h, TSNode n, TSNode inner, int kind, bool shifted) {
    ParenArg a = {inner, kind};
    const HfCtx c = hf_save(h);
    h->multiline = !hf_one_line(inner) || comments_inside_multirow(h, n, inner);
    brackets(h, "(", ")", shifted, paren_body, &a);
    hf_restore(h, c);
}

static size_t count_anon(TSNode n, const char *tok) {
    size_t k = 0;
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (!ts_node_is_named(c) && !strcmp(ts_node_type(c), tok)) ++k;
    }
    return k;
}

static void print_tuple_like(Hf *h, TSNode n, const char *open, const char *close, bool shifted, HfItem item) {
    Nodes kids = ARRAY_INIT;
    nodes_named(n, &kids);
    if (kids.len != count_anon(n, ",") + 1) {
        hf_verbatim(h, n); // a tuple section or something unusual
    } else {
        bracket_list(h, open, close, shifted, kids.items, kids.len, item, true);
    }
    array_free(&kids);
}

// the statement of a guard or a do block
static void print_stmt(Hf *h, TSNode n);

static void print_stmts(Hf *h, TSNode block, TSNode *stmts, size_t count, bool applicand) {
    (void)block;
    hf_breakpoint(h);
    const int saved = h->indent;
    h->indent += applicand ? 4 : 2;
    const HfCtx c = hf_save(h);
    for (size_t i = 0; i < count; ++i) {
        if (i) {
            if (h->multiline) hf_newline(h);
            else {
                hf_txt_c(h, ";");
                hf_space(h);
            }
        }
        HfLoc loc = hf_enter(h, stmts[i]);
        if (h->mark == HF_MARK_STATEMENT && (int)ts_node_start_point(stmts[i]).row > h->mark_span.end_row + 1)
            hf_newline(h);
        print_stmt(h, stmts[i]);
        hf_set_statement_mark(h, stmts[i]);
        hf_leave(h, loc);
    }
    hf_restore(h, c);
    h->indent = saved;
}

static void print_do(Hf *h, TSNode n, bool applicand) {
    // `do`, `mdo` or `M.do`
    TSNode mod = {0};
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (type_is(c, "do_module")) mod = c;
    }
    if (!ts_node_is_null(mod)) hf_atom(h, hf_text(h, mod));
    else {
        StrView t = hf_text(h, n);
        hf_txt_c(h, sv_starts_with(t, SV_LIT("mdo")) ? "mdo" : "do");
    }
    Nodes stmts = ARRAY_INIT;
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        TSNode c = ts_node_named_child(n, i);
        const char *f = ts_node_field_name_for_named_child(n, i);
        if (f && !strcmp(f, "statement")) array_push(&stmts, c);
    }
    if (stmts.len == 0) {
        hf_verbatim(h, n);
        array_free(&stmts);
        return;
    }
    // the layout is the whole block's span, `do` included, as ormolu's is:
    // `do` ending a line puts even a single statement on the next
    const HfCtx c = hf_save(h);
    HfSpan s = span_union(hf_span(n), hf_span(stmts.items[stmts.len - 1]));
    h->multiline = !span_one_line(s);
    print_stmts(h, n, stmts.items, stmts.len, applicand);
    hf_restore(h, c);
    array_free(&stmts);
}

static void print_alternatives(Hf *h, TSNode alts, int style);

static void print_case(Hf *h, TSNode n, bool applicand) {
    hf_txt_c(h, "case");
    hf_space(h);
    TSNode scrut = {0}, alts = hf_field(n, "alternatives");
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (hf_is_extra(c) || ts_node_eq(c, alts)) continue;
        scrut = c;
        break;
    }
    if (ts_node_is_null(scrut) || ts_node_is_null(alts)) {
        hf_fail(h, n, "unsupported case expression");
        return;
    }
    hf_expr(h, scrut);
    hf_space(h);
    hf_txt_c(h, "of");
    hf_breakpoint(h);
    const int saved = h->indent;
    h->indent += applicand ? 4 : 2;
    print_alternatives(h, alts, HF_STYLE_CASE);
    h->indent = saved;
}

static void print_lambda(Hf *h, TSNode n) {
    TSNode pats = hf_field(n, "patterns"), body = hf_field(n, "expression");
    if (ts_node_is_null(pats) || ts_node_is_null(body)) {
        hf_verbatim(h, n);
        return;
    }
    Nodes ps = ARRAY_INIT;
    nodes_named(pats, &ps);
    {
        const HfCtx c = hf_save(h);
        h->multiline = !hf_one_line(pats);
        hf_txt_c(h, "\\");
        if (ps.len && (type_is(ps.items[0], "irrefutable") || type_is(ps.items[0], "strict") ||
                       type_is(ps.items[0], "splice")))
            hf_space(h);
        const HfCtx c2 = hf_save(h);
        hf_sitcc_begin(h);
        for (size_t i = 0; i < ps.len; ++i) {
            if (i) hf_breakpoint(h);
            hf_pat(h, ps.items[i]);
        }
        hf_restore(h, c2);
        hf_restore(h, c);
    }
    const bool indent_body = !hf_one_line(pats);
    const int saved = h->indent;
    if (indent_body) h->indent += 2;
    hf_space(h);
    hf_txt_c(h, "->");
    HfPlacement placement = ts_node_start_point(body).row != ts_node_end_point(pats).row ? HF_NORMAL
                                                                                         : hf_expr_placement(h, body);
    const HfCtx c = hf_save(h);
    HfSpan s = span_union(hf_span(body), (HfSpan){(int)ts_node_end_point(pats).row, 0, (int)ts_node_end_point(pats).row,
                                                  0, ts_node_end_byte(pats), ts_node_end_byte(pats)});
    h->multiline = !span_one_line(s);
    place_hanging(h, placement, expr_item, body);
    hf_restore(h, c);
    h->indent = saved;
    array_free(&ps);
}

static void print_if(Hf *h, TSNode n) {
    TSNode c = hf_field(n, "if"), t = hf_field(n, "then"), e = hf_field(n, "else");
    if (ts_node_is_null(c) || ts_node_is_null(t) || ts_node_is_null(e)) {
        hf_verbatim(h, n);
        return;
    }
    hf_txt_c(h, "if");
    hf_space(h);
    hf_expr(h, c);
    hf_breakpoint(h);
    const int saved = hf_inci_begin(h);
    for (int k = 0; k < 2; ++k) {
        TSNode body = k == 0 ? t : e;
        if (k) hf_breakpoint(h);
        hf_txt_c(h, k == 0 ? "then" : "else");
        hf_space(h);
        // placement: hanging when the body's form allows it and no comment sits between keyword and body
        HfPlacement pl = hf_expr_placement(h, body);
        const HfCtx cx = hf_save(h);
        // the keyword token precedes the body: find its row
        uint32_t kw_end = ts_node_start_byte(body);
        int kw_row = (int)ts_node_start_point(body).row;
        for (uint32_t i = 0; i < ts_node_child_count(n); ++i) {
            TSNode ch = ts_node_child(n, i);
            if (!ts_node_is_named(ch) && !strcmp(ts_node_type(ch), k == 0 ? "then" : "else")) {
                kw_end = ts_node_end_byte(ch);
                kw_row = (int)ts_node_start_point(ch).row;
            }
        }
        for (size_t i = h->next_comment; i < h->comments.len; ++i) {
            const HfComment *cm = &h->comments.items[i];
            if (cm->lines.len && cm->start >= kw_end && cm->end <= ts_node_start_byte(body)) pl = HF_NORMAL;
        }
        h->multiline = kw_row != (int)ts_node_end_point(body).row;
        place_hanging(h, pl, expr_item, body);
        hf_restore(h, cx);
    }
    h->indent = saved;
}

static void print_let_in(Hf *h, TSNode n) {
    TSNode binds = hf_field(n, "binds"), body = hf_field(n, "expression");
    if (ts_node_is_null(binds) || ts_node_is_null(body)) {
        hf_verbatim(h, n);
        return;
    }
    const HfCtx c = hf_save(h);
    hf_sitcc_begin(h);
    hf_txt_c(h, "let");
    hf_space(h);
    {
        const HfCtx c2 = hf_save(h);
        hf_sitcc_begin(h);
        hf_local_binds(h, binds);
        hf_restore(h, c2);
    }
    if (h->multiline) {
        hf_newline(h);
        hf_txt_c(h, " ");
    } else {
        hf_space(h);
    }
    hf_txt_c(h, "in");
    hf_space(h);
    {
        const HfCtx c2 = hf_save(h);
        hf_sitcc_begin(h);
        hf_expr(h, body);
        hf_restore(h, c2);
    }
    hf_restore(h, c);
}

static void print_list_comp(Hf *h, TSNode n, bool shifted) {
    TSNode yield = hf_field(n, "expression");
    Nodes quals = ARRAY_INIT;
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        const char *f = ts_node_field_name_for_named_child(n, i);
        if (f && !strcmp(f, "qualifiers")) array_push(&quals, ts_node_named_child(n, i));
    }
    if (ts_node_is_null(yield) || quals.len == 0) {
        hf_verbatim(h, n);
        array_free(&quals);
        return;
    }
    const HfCtx outer = hf_save(h);
    hf_sitcc_begin(h);
    if (!h->multiline) hf_txt_c(h, "[");
    else {
        hf_txt_c(h, "[");
        hf_space(h);
    }
    const HfCtx shift_c = hf_save(h);
    if (h->multiline && shifted) hf_sitcc_begin(h);
    {
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        hf_expr(h, yield);
        hf_restore(h, c);
    }
    for (size_t q = 0; q < quals.len; ++q) {
        hf_breakpoint(h);
        hf_txt_c(h, "|");
        hf_space(h);
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        Nodes qs = ARRAY_INIT;
        nodes_named(quals.items[q], &qs);
        for (size_t i = 0; i < qs.len; ++i) {
            if (i) {
                hf_txt_c(h, ",");
                hf_breakpoint(h);
            }
            HfLoc loc = hf_enter(h, qs.items[i]);
            const HfCtx c3 = hf_save(h);
            hf_sitcc_begin(h);
            print_stmt(h, qs.items[i]);
            hf_restore(h, c3);
            hf_leave(h, loc);
        }
        array_free(&qs);
        hf_restore(h, c);
    }
    if (h->multiline) {
        hf_newline(h);
        hf_txt_c(h, "]");
    } else {
        hf_txt_c(h, "]");
    }
    hf_restore(h, shift_c);
    hf_restore(h, outer);
    array_free(&quals);
}

static void print_arith(Hf *h, TSNode n, bool shifted) {
    TSNode from = hf_field(n, "from"), step = hf_field(n, "step"), to = hf_field(n, "to");
    if (ts_node_is_null(from)) {
        hf_verbatim(h, n);
        return;
    }
    (void)shifted;
    const HfCtx outer = hf_save(h);
    hf_sitcc_begin(h);
    hf_txt_c(h, "[");
    if (h->multiline) hf_space(h);
    const HfCtx in = hf_save(h);
    if (h->multiline) hf_sitcc_begin(h);
    hf_expr(h, from);
    if (!ts_node_is_null(step)) {
        hf_txt_c(h, ",");
        hf_breakpoint(h);
        hf_expr(h, step);
    }
    hf_breakpoint(h);
    hf_txt_c(h, "..");
    if (!ts_node_is_null(to)) {
        hf_space(h);
        hf_expr(h, to);
    }
    hf_restore(h, in);
    if (h->multiline) hf_newline(h);
    hf_txt_c(h, "]");
    hf_restore(h, outer);
}

static void print_field_update(Hf *h, TSNode f) {
    HfLoc loc = hf_enter(h, f);
    TSNode field = hf_field(f, "field"), e = hf_field(f, "expression");
    if (ts_node_is_null(field)) {
        hf_verbatim(h, f);
    } else {
        hf_name(h, field);
        if (!ts_node_is_null(e)) {
            hf_space(h);
            hf_interfering(h, "=");
            HfPlacement pl = hf_same_line(field, e) ? hf_expr_placement(h, e) : HF_NORMAL;
            place_hanging(h, pl, expr_item, e);
        }
    }
    hf_leave(h, loc);
}

typedef struct RecArg {
    TSNode *fields;
    size_t count;
    bool wildcard;
    bool pattern;
} RecArg;

static void print_field_pattern(Hf *h, TSNode f);

static void rec_body(Hf *h, void *p) {
    RecArg *a = p;
    for (size_t i = 0; i < a->count; ++i) {
        if (i) {
            hf_txt_c(h, ",");
            hf_breakpoint(h);
        }
        const HfCtx c = hf_save(h);
        if (!a->pattern) hf_sitcc_begin(h);
        if (type_is(a->fields[i], "wildcard")) {
            HfLoc loc = hf_enter(h, a->fields[i]);
            hf_txt_c(h, "..");
            hf_leave(h, loc);
        } else if (a->pattern) {
            print_field_pattern(h, a->fields[i]);
        } else {
            print_field_update(h, a->fields[i]);
        }
        hf_restore(h, c);
    }
}

static void print_braces_fields(Hf *h, TSNode *fields, size_t count, bool pattern) {
    RecArg a = {fields, count, false, pattern};
    if (count == 0) {
        hf_txt_c(h, "{}");
        return;
    }
    brackets(h, "{", "}", false, rec_body, &a);
}

static void print_record(Hf *h, TSNode n, bool pattern) {
    // record: (expression | constructor) followed by field children
    TSNode head = hf_field(n, "expression");
    if (ts_node_is_null(head)) head = hf_field(n, "constructor");
    if (ts_node_is_null(head)) head = hf_field(n, "name");
    Nodes fields = ARRAY_INIT;
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        const char *f = ts_node_field_name_for_named_child(n, i);
        TSNode c = ts_node_named_child(n, i);
        if (f && !strcmp(f, "field")) array_push(&fields, c);
        else if (!f && type_is(c, "wildcard") && !hf_is_extra(c)) array_push(&fields, c);
    }
    if (ts_node_is_null(head)) {
        hf_verbatim(h, n);
        array_free(&fields);
        return;
    }
    if (pattern) hf_name(h, head);
    else hf_expr(h, head);
    hf_breakpoint(h);
    const int saved = hf_inci_begin(h);
    print_braces_fields(h, fields.items, fields.len, pattern);
    h->indent = saved;
    array_free(&fields);
}

static void print_signature_expr(Hf *h, TSNode n) {
    TSNode e = hf_field(n, "expression"), t = hf_field(n, "type");
    if (ts_node_is_null(e) || ts_node_is_null(t)) {
        hf_verbatim(h, n);
        return;
    }
    const HfCtx c = hf_save(h);
    hf_sitcc_begin(h);
    hf_expr(h, e);
    hf_space(h);
    hf_txt_c(h, "::");
    hf_breakpoint(h);
    const int saved = hf_inci_begin(h);
    hf_type(h, t);
    h->indent = saved;
    hf_restore(h, c);
}

static void print_section(Hf *h, TSNode n, bool left, bool shifted) {
    // the section's span inside its parentheses decides its layout
    Nodes kids = ARRAY_INIT;
    nodes_named(n, &kids);
    TSNode operand = left ? hf_field(n, "left_operand") : hf_field(n, "right_operand");
    TSNode op = left ? hf_field(n, "operator") : (TSNode){0};
    if (!left) {
        for (size_t i = 0; i < kids.len; ++i)
            if (!ts_node_eq(kids.items[i], operand)) op = kids.items[i];
    }
    if (ts_node_is_null(operand) || ts_node_is_null(op)) {
        hf_verbatim(h, n);
        array_free(&kids);
        return;
    }
    TSNode a = left ? operand : op, b = left ? op : operand;
    HfSpan s = span_union(hf_span(a), hf_span(b));
    const HfCtx c = hf_save(h);
    h->multiline = !span_one_line(s);
    const HfCtx outer = hf_save(h);
    hf_sitcc_begin(h);
    hf_txt_c(h, "(");
    if (h->multiline) hf_space(h);
    const HfCtx in = hf_save(h);
    if (h->multiline) hf_sitcc_begin(h);
    if (left) hf_expr(h, a);
    else print_op(h, a);
    hf_breakpoint(h);
    const int saved = hf_inci_begin(h);
    if (left) print_op(h, b);
    else hf_expr(h, b);
    h->indent = saved;
    hf_restore(h, in);
    if (h->multiline) {
        hf_newline(h);
        if (shifted) {
            const int s2 = hf_inci_begin(h);
            hf_txt_c(h, ")");
            h->indent = s2;
        } else hf_txt_c(h, ")");
    } else {
        hf_txt_c(h, ")");
    }
    hf_restore(h, outer);
    hf_restore(h, c);
    array_free(&kids);
}

static void print_multi_way_if(Hf *h, TSNode n, bool applicand);

static void expr_inner(Hf *h, TSNode n, bool shifted, bool applicand) {
    const char *t = ts_node_type(n);
    if (is_atom_kind(n)) {
        StrView text = hf_text(h, n);
        if (has_space(text) || type_is(n, "literal")) hf_verbatim(h, n);
        else hf_atom(h, text);
        return;
    }
    if (!strcmp(t, "prefix_id") || !strcmp(t, "infix_id")) {
        if (!strcmp(t, "infix_id")) {
            print_op(h, n);
        } else {
            hf_name(h, n);
        }
        return;
    }
    if (!strcmp(t, "apply")) {
        print_apply(h, n, shifted);
        return;
    }
    if (!strcmp(t, "infix")) {
        OpTree *tree = expr_op_tree(h, n);
        if (!tree) {
        hf_verbatim(h, n);
        return;
    }
        print_tree(h, tree, shifted);
        op_free(tree);
        return;
    }
    if (!strcmp(t, "parens")) {
        TSNode inner = hf_field(n, "expression");
        if (ts_node_is_null(inner)) inner = first_named(n);
        if (ts_node_is_null(inner)) {
        hf_verbatim(h, n);
        return;
    }
        {
        print_parens(h, n, inner, 0, shifted);
        return;
    }
    }
    if (!strcmp(t, "tuple")) {
        print_tuple_like(h, n, "(", ")", shifted, expr_item);
        return;
    }
    if (!strcmp(t, "list")) {
        Nodes kids = ARRAY_INIT;
        nodes_named(n, &kids);
        if (kids.len == 0) hf_txt_c(h, "[]");
        else bracket_list(h, "[", "]", shifted, kids.items, kids.len, expr_item, true);
        array_free(&kids);
        return;
    }
    if (!strcmp(t, "negation")) {
        TSNode e = hf_field(n, "expression");
        if (ts_node_is_null(e)) e = hf_field(n, "number");
        if (ts_node_is_null(e)) {
        hf_verbatim(h, n);
        return;
    }
        hf_txt_c(h, "-");
        hf_expr(h, e);
        return;
    }
    if (!strcmp(t, "left_section")) {
        print_section(h, n, true, shifted);
        return;
    }
    if (!strcmp(t, "right_section")) {
        print_section(h, n, false, shifted);
        return;
    }
    if (!strcmp(t, "lambda")) {
        print_lambda(h, n);
        return;
    }
    if (!strcmp(t, "lambda_case") || !strcmp(t, "lambda_cases")) {
        hf_txt_c(h, !strcmp(t, "lambda_case") ? "\\case" : "\\cases");
        TSNode alts = hf_field(n, "alternatives");
        if (ts_node_is_null(alts)) return;
        hf_breakpoint(h);
        const int saved = h->indent;
        h->indent += applicand ? 4 : 2;
        print_alternatives(h, alts, HF_STYLE_LAMBDACASE);
        h->indent = saved;
        return;
    }
    if (!strcmp(t, "case")) {
        print_case(h, n, applicand);
        return;
    }
    if (!strcmp(t, "conditional")) {
        print_if(h, n);
        return;
    }
    if (!strcmp(t, "multi_way_if")) {
        print_multi_way_if(h, n, applicand);
        return;
    }
    if (!strcmp(t, "let_in")) {
        print_let_in(h, n);
        return;
    }
    if (!strcmp(t, "do")) {
        print_do(h, n, applicand);
        return;
    }
    if (!strcmp(t, "list_comprehension")) {
        print_list_comp(h, n, shifted);
        return;
    }
    if (!strcmp(t, "arithmetic_sequence")) {
        print_arith(h, n, shifted);
        return;
    }
    if (!strcmp(t, "record")) {
        print_record(h, n, false);
        return;
    }
    if (!strcmp(t, "signature")) {
        print_signature_expr(h, n);
        return;
    }
    if (!strcmp(t, "exp")) {
        TSNode inner = first_named(n);
        if (ts_node_is_null(inner)) {
        hf_verbatim(h, n);
        return;
    }
        {
        hf_expr_s(h, inner, shifted, applicand);
        return;
    }
    }
    hf_verbatim(h, n);
}

void hf_expr_s(Hf *h, TSNode n, bool shifted, bool applicand) {
    if (h->failed) return;
    HfLoc loc = hf_enter(h, n);
    expr_inner(h, n, shifted, applicand);
    hf_leave(h, loc);
}

void hf_expr(Hf *h, TSNode n) { hf_expr_s(h, n, false, false); }

// --- statements and guards -------------------------------------------------------

static void print_stmt(Hf *h, TSNode n) {
    const char *t = ts_node_type(n);
    if (!strcmp(t, "exp") || !strcmp(t, "boolean")) {
        TSNode inner = first_named(n);
        if (ts_node_is_null(inner)) {
        hf_verbatim(h, n);
        return;
    }
        {
        hf_expr(h, inner);
        return;
    }
    }
    if (!strcmp(t, "bind") || !strcmp(t, "generator") || !strcmp(t, "pattern_guard")) {
        TSNode p = hf_field(n, "pattern"), e = hf_field(n, "expression");
        if (ts_node_is_null(p) || ts_node_is_null(e)) {
        hf_verbatim(h, n);
        return;
    }
        hf_pat(h, p);
        hf_space(h);
        hf_txt_c(h, "<-");
        HfSpan between = {(int)ts_node_end_point(p).row, 0, (int)ts_node_start_point(e).row, 0, 0, 0};
        HfPlacement pl = span_one_line(between) ? hf_expr_placement(h, e) : HF_NORMAL;
        const HfCtx c = hf_save(h);
        h->multiline = !span_one_line(span_union(hf_span(p), hf_span(e)));
        place_hanging(h, pl, expr_item, e);
        hf_restore(h, c);
        return;
    }
    if (!strcmp(t, "let")) {
        TSNode binds = hf_field(n, "binds");
        if (ts_node_is_null(binds)) {
        hf_verbatim(h, n);
        return;
    }
        hf_txt_c(h, "let");
        hf_space(h);
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        hf_local_binds(h, binds);
        hf_restore(h, c);
        return;
    }
    hf_verbatim(h, n);
}

// --- matches -------------------------------------------------------------------

static bool match_has_guards(TSNode m) { return !ts_node_is_null(hf_field(m, "guards")); }

static void guards_list(TSNode m, Nodes *out) {
    TSNode g = hf_field(m, "guards");
    if (!ts_node_is_null(g)) nodes_named(g, out);
}

static void print_grhs(Hf *h, TSNode m, HfPlacement parent, bool arrow) {
    HfLoc loc = hf_enter(h, m);
    TSNode body = hf_field(m, "expression");
    if (ts_node_is_null(body)) {
        hf_fail(h, m, "a right-hand side without an expression");
        hf_leave(h, loc);
        return;
    }
    Nodes gs = ARRAY_INIT;
    guards_list(m, &gs);
    if (gs.len == 0) {
        hf_expr(h, body);
    } else {
        hf_txt_c(h, "|");
        hf_space(h);
        {
            const HfCtx c = hf_save(h);
            hf_sitcc_begin(h);
            for (size_t i = 0; i < gs.len; ++i) {
                if (i) {
                    hf_txt_c(h, ",");
                    hf_breakpoint(h);
                }
                const HfCtx c2 = hf_save(h);
                hf_sitcc_begin(h);
                HfLoc gl = hf_enter(h, gs.items[i]);
                print_stmt(h, gs.items[i]);
                hf_leave(h, gl);
                hf_restore(h, c2);
            }
            hf_restore(h, c);
        }
        hf_space(h);
        {
            const int saved = hf_inci_begin(h);
            if (arrow) hf_txt_c(h, "->");
            else hf_interfering(h, "=");
            h->indent = saved;
        }
        TSNode last_guard = gs.items[gs.len - 1];
        HfPlacement pl = hf_same_line(last_guard, body) ? hf_expr_placement(h, body) : HF_NORMAL;
        const int saved = h->indent;
        if (parent == HF_NORMAL) h->indent += 2;
        place_hanging(h, pl, expr_item, body);
        h->indent = saved;
    }
    array_free(&gs);
    hf_leave(h, loc);
}

static bool guard_needs_break(TSNode m) {
    Nodes gs = ARRAY_INIT;
    guards_list(m, &gs);
    bool r = gs.len > 1 || (gs.len == 1 && !hf_one_line(gs.items[0]));
    array_free(&gs);
    return r;
}

// The right-hand sides of a match (one per guard) and its where clause.
// head_last: the last node before the right-hand side (name or last pattern),
// may be null (lambda case alternatives always have a pattern).
void hf_match_rhs(Hf *h, TSNode head_last, TSNode *matches, size_t nmatches, TSNode binds, int style) {
    bool has_guards = false;
    for (size_t i = 0; i < nmatches; ++i) has_guards |= match_has_guards(matches[i]);
    const bool is_case = style == HF_STYLE_CASE || style == HF_STYLE_LAMBDACASE;
    if (nmatches <= 1) {
        if (style == HF_STYLE_FUNCTION && has_guards) {
        } else if (style == HF_STYLE_FUNCTION || style == HF_STYLE_PATBIND) {
            hf_space(h);
            hf_interfering(h, "=");
        } else if (is_case && has_guards) {
        } else {
            hf_space(h);
            hf_txt_c(h, "->");
        }
    }
    HfSpan grhss = hf_span(matches[0]);
    for (size_t i = 1; i < nmatches; ++i) grhss = span_union(grhss, hf_span(matches[i]));
    HfPlacement placement;
    bool any_break = false;
    for (size_t i = 0; i < nmatches; ++i) any_break |= guard_needs_break(matches[i]);
    const bool same_line = ts_node_is_null(head_last) || (int)ts_node_end_point(head_last).row == grhss.start_row;
    if (!ts_node_is_null(head_last) && (any_break || !same_line)) {
        placement = HF_NORMAL;
    } else if (nmatches == 1) {
        placement = hf_expr_placement(h, hf_field(matches[0], "expression"));
    } else {
        placement = HF_NORMAL;
    }
    const HfCtx c = hf_save(h);
    HfSpan pg = grhss;
    if (!ts_node_is_null(head_last)) {
        const TSPoint e = ts_node_end_point(head_last);
        pg = span_union(pg, (HfSpan){(int)e.row, (int)e.column, (int)e.row, (int)e.column, ts_node_end_byte(head_last),
                                     ts_node_end_byte(head_last)});
    }
    h->multiline = !span_one_line(pg);
    const bool arrow = is_case && has_guards;
    if (placement == HF_HANGING) {
        hf_space(h);
    } else {
        hf_breakpoint(h);
        h->indent += 2;
    }
    for (size_t i = 0; i < nmatches; ++i) {
        if (i) hf_breakpoint(h);
        print_grhs(h, matches[i], placement, arrow);
    }
    hf_restore(h, c);
    if (!ts_node_is_null(binds)) {
        const int saved = hf_inci_begin(h);
        hf_breakpoint(h);
        hf_txt_c(h, "where");
        hf_breakpoint(h);
        const int s2 = hf_inci_begin(h);
        hf_local_binds(h, binds);
        h->indent = s2;
        h->indent = saved;
    }
}

static void matches_of(TSNode n, Nodes *out) {
    for (uint32_t i = 0; i < ts_node_named_child_count(n); ++i) {
        const char *f = ts_node_field_name_for_named_child(n, i);
        if (f && !strcmp(f, "match")) array_push(out, ts_node_named_child(n, i));
    }
}

static void print_alternative(Hf *h, TSNode alt, int style) {
    TSNode pat = hf_field(alt, "pattern"), pats = hf_field(alt, "patterns"), binds = hf_field(alt, "binds");
    Nodes ms = ARRAY_INIT;
    matches_of(alt, &ms);
    if (ms.len == 0 || (ts_node_is_null(pat) && ts_node_is_null(pats))) {
        hf_verbatim(h, alt);
        array_free(&ms);
        return;
    }
    TSNode last;
    if (!ts_node_is_null(pat)) {
        hf_pat(h, pat);
        last = pat;
    } else {
        Nodes ps = ARRAY_INIT;
        nodes_named(pats, &ps);
        const HfCtx c = hf_save(h);
        h->multiline = !hf_one_line(pats);
        for (size_t i = 0; i < ps.len; ++i) {
            if (i) {
                hf_breakpoint(h);
                if (i == 1) h->indent += 2;
            }
            hf_pat(h, ps.items[i]);
        }
        hf_restore(h, c);
        last = ps.len ? ps.items[ps.len - 1] : pats;
        array_free(&ps);
    }
    const bool indent_body = !ts_node_is_null(pats) && !hf_one_line(pats);
    const int saved = h->indent;
    if (indent_body) h->indent += 2;
    hf_match_rhs(h, last, ms.items, ms.len, binds, style);
    h->indent = saved;
    array_free(&ms);
}

static void print_alternatives(Hf *h, TSNode alts, int style) {
    HfLoc loc = hf_enter(h, alts);
    Nodes as = ARRAY_INIT;
    nodes_named(alts, &as);
    if (as.len == 0) {
        hf_txt_c(h, "{}");
    }
    for (size_t i = 0; i < as.len; ++i) {
        if (i) {
            if (h->multiline) hf_newline(h);
            else {
                hf_txt_c(h, ";");
                hf_space(h);
            }
        }
        HfLoc l = hf_enter(h, as.items[i]);
        print_alternative(h, as.items[i], style);
        hf_leave(h, l);
    }
    array_free(&as);
    hf_leave(h, loc);
}

static void print_multi_way_if(Hf *h, TSNode n, bool applicand) {
    Nodes ms = ARRAY_INIT;
    matches_of(n, &ms);
    if (ms.len == 0) {
        hf_verbatim(h, n);
        array_free(&ms);
        return;
    }
    hf_txt_c(h, "if");
    hf_breakpoint(h);
    const int saved = h->indent;
    h->indent += applicand ? 4 : 2;
    for (size_t i = 0; i < ms.len; ++i) {
        if (i) hf_breakpoint(h);
        print_grhs(h, ms.items[i], HF_NORMAL, true);
    }
    h->indent = saved;
    array_free(&ms);
}

// --- patterns --------------------------------------------------------------------

static void print_field_pattern(Hf *h, TSNode f) {
    HfLoc loc = hf_enter(h, f);
    TSNode field = hf_field(f, "field"), p = hf_field(f, "pattern");
    if (ts_node_is_null(field)) {
        hf_verbatim(h, f);
    } else {
        hf_name(h, field);
        if (!ts_node_is_null(p)) {
            hf_space(h);
            hf_interfering(h, "=");
            hf_breakpoint(h);
            const int saved = hf_inci_begin(h);
            hf_pat(h, p);
            h->indent = saved;
        }
    }
    hf_leave(h, loc);
}

static void pat_inner(Hf *h, TSNode n) {
    const char *t = ts_node_type(n);
    if (is_atom_kind(n)) {
        StrView text = hf_text(h, n);
        if (has_space(text) || type_is(n, "literal")) hf_verbatim(h, n);
        else hf_atom(h, text);
        return;
    }
    if (!strcmp(t, "prefix_id")) {
        hf_name(h, n);
        return;
    }
    if (!strcmp(t, "apply")) {
        TSNode func;
        Nodes args = ARRAY_INIT;
        gather_apply(n, &func, &args);
        if (ts_node_is_null(func) || args.len == 0) {
            hf_verbatim(h, n);
            array_free(&args);
            return;
        }
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        hf_pat(h, func);
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        const HfCtx c2 = hf_save(h);
        hf_sitcc_begin(h);
        for (size_t i = 0; i < args.len; ++i) {
            if (i) hf_breakpoint(h);
            const HfCtx c3 = hf_save(h);
            hf_sitcc_begin(h);
            if (type_is(args.items[i], "type_binder") || type_is(args.items[i], "type_application")) {
                hf_verbatim(h, args.items[i]);
            } else {
                hf_pat(h, args.items[i]);
            }
            hf_restore(h, c3);
        }
        hf_restore(h, c2);
        h->indent = saved;
        hf_restore(h, c);
        array_free(&args);
        return;
    }
    if (!strcmp(t, "infix")) {
        TSNode l = hf_field(n, "left_operand"), op = hf_field(n, "operator"), r = hf_field(n, "right_operand");
        if (ts_node_is_null(l) || ts_node_is_null(op) || ts_node_is_null(r)) {
        hf_verbatim(h, n);
        return;
    }
        const HfCtx c = hf_save(h);
        h->multiline = !span_one_line(span_union(hf_span(l), hf_span(r)));
        hf_pat(h, l);
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        print_op(h, op);
        hf_space(h);
        hf_pat(h, r);
        h->indent = saved;
        hf_restore(h, c);
        return;
    }
    if (!strcmp(t, "parens")) {
        TSNode inner = hf_field(n, "pattern");
        if (ts_node_is_null(inner)) inner = first_named(n);
        if (ts_node_is_null(inner)) {
        hf_verbatim(h, n);
        return;
    }
        // ormolu: located pat (parens S . p_pat) -- the parenthesized pattern's own layout
        ParenArg a = {inner, 1};
        const HfCtx c = hf_save(h);
        h->multiline = !hf_one_line(n);
        brackets(h, "(", ")", true, paren_body, &a);
        hf_restore(h, c);
        return;
    }
    if (!strcmp(t, "tuple")) {
        print_tuple_like(h, n, "(", ")", true, pat_item);
        return;
    }
    if (!strcmp(t, "unboxed_tuple")) {
        hf_verbatim(h, n);
        return;
    }
    if (!strcmp(t, "list")) {
        Nodes kids = ARRAY_INIT;
        nodes_named(n, &kids);
        if (kids.len == 0) hf_txt_c(h, "[]");
        else bracket_list(h, "[", "]", true, kids.items, kids.len, pat_item, false);
        array_free(&kids);
        return;
    }
    if (!strcmp(t, "as")) {
        TSNode b = hf_field(n, "bind"), p = hf_field(n, "pattern");
        if (ts_node_is_null(b) || ts_node_is_null(p)) {
        hf_verbatim(h, n);
        return;
    }
        hf_name(h, b);
        hf_txt_c(h, "@");
        hf_pat(h, p);
        return;
    }
    if (!strcmp(t, "strict") || !strcmp(t, "irrefutable")) {
        TSNode p = hf_field(n, "pattern");
        if (ts_node_is_null(p)) {
        hf_verbatim(h, n);
        return;
    }
        hf_txt_c(h, !strcmp(t, "strict") ? "!" : "~");
        hf_pat(h, p);
        return;
    }
    if (!strcmp(t, "negation")) {
        TSNode e = hf_field(n, "number");
        if (ts_node_is_null(e)) e = hf_field(n, "expression");
        if (ts_node_is_null(e)) {
        hf_verbatim(h, n);
        return;
    }
        hf_txt_c(h, "-");
        hf_pat(h, e);
        return;
    }
    if (!strcmp(t, "record")) {
        print_record(h, n, true);
        return;
    }
    if (!strcmp(t, "view_pattern")) {
        TSNode e = hf_field(n, "expression"), p = hf_field(n, "pattern");
        if (ts_node_is_null(e) || ts_node_is_null(p)) {
        hf_verbatim(h, n);
        return;
    }
        const HfCtx c = hf_save(h);
        hf_sitcc_begin(h);
        hf_expr(h, e);
        hf_space(h);
        hf_txt_c(h, "->");
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        hf_pat(h, p);
        h->indent = saved;
        hf_restore(h, c);
        return;
    }
    if (!strcmp(t, "signature")) {
        TSNode p = hf_field(n, "pattern"), ty = hf_field(n, "type");
        if (ts_node_is_null(p) || ts_node_is_null(ty)) {
        hf_verbatim(h, n);
        return;
    }
        hf_pat(h, p);
        const int saved = hf_inci_begin(h);
        hf_space(h);
        hf_txt_c(h, "::");
        hf_breakpoint(h);
        hf_type(h, ty);
        h->indent = saved;
        return;
    }
    hf_verbatim(h, n);
}

void hf_pat(Hf *h, TSNode n) {
    if (h->failed) return;
    HfLoc loc = hf_enter(h, n);
    pat_inner(h, n);
    hf_leave(h, loc);
}

// --- types -------------------------------------------------------------------------

static void print_forall(Hf *h, TSNode n) {
    TSNode vars = hf_field(n, "variables");
    Nodes vs = ARRAY_INIT;
    if (!ts_node_is_null(vars)) nodes_named(vars, &vs);
    const bool visible = type_is(n, "forall_required");
    if (vs.len == 0) {
        hf_txt_c(h, visible ? "forall ->" : "forall.");
    } else {
        const HfCtx c = hf_save(h);
        h->multiline = !hf_one_line(vars);
        hf_txt_c(h, "forall");
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        const HfCtx c2 = hf_save(h);
        hf_sitcc_begin(h);
        for (size_t i = 0; i < vs.len; ++i) {
            if (i) hf_breakpoint(h);
            const HfCtx c3 = hf_save(h);
            hf_sitcc_begin(h);
            hf_type(h, vs.items[i]);
            hf_restore(h, c3);
        }
        hf_restore(h, c2);
        if (visible) {
            hf_space(h);
            hf_txt_c(h, "->");
        } else {
            hf_txt_c(h, ".");
        }
        h->indent = saved;
        hf_restore(h, c);
    }
    array_free(&vs);
}

static void print_qual_rest(Hf *h, TSNode t, bool after_context);

// the constraint(s) of a context, parenthesized as ormolu prints them
void hf_context(Hf *h, TSNode cx) {
    if (type_is(cx, "tuple")) {
        Nodes kids = ARRAY_INIT;
        nodes_named(cx, &kids);
        HfLoc loc = hf_enter(h, cx);
        if (kids.len == 0) hf_txt_c(h, "()");
        else bracket_list(h, "(", ")", false, kids.items, kids.len, type_item, true);
        hf_leave(h, loc);
        array_free(&kids);
    } else if (type_is(cx, "parens") || type_is(cx, "unit")) {
        hf_type(h, cx);
    } else {
        // a single constraint: ormolu parenthesizes it
        const HfCtx c = hf_save(h);
        h->multiline = !hf_one_line(cx);
        ParenArg a = {cx, 2};
        brackets(h, "(", ")", false, paren_body, &a);
        hf_restore(h, c);
    }
}

static void type_inner(Hf *h, TSNode n);

// HsFunTy's and HsQualTy's continuation: a function result that is itself
// a function or a qualified type continues without its own located wrapper.
static void print_qual_rest(Hf *h, TSNode t, bool after_context) {
    // HsFunTy continues a function type unlocated; HsQualTy continues a
    // qualified type unlocated; anything else is located (its own layout)
    if (after_context ? hf_is(t, "context") : hf_is(t, "function")) type_inner(h, t);
    else hf_type(h, t);
}

static void type_inner(Hf *h, TSNode n) {
    const char *t = ts_node_type(n);
    if (is_atom_kind(n)) {
        StrView text = hf_text(h, n);
        if (has_space(text) || type_is(n, "literal")) hf_verbatim(h, n);
        else hf_atom(h, text);
        return;
    }
    if (!strcmp(t, "prefix_id")) {
        hf_name(h, n);
        return;
    }
    if (!strcmp(t, "variable") || !strcmp(t, "name")) {
        hf_atom(h, hf_text(h, n));
        return;
    }
    if (!strcmp(t, "apply")) {
        TSNode func = n;
        Nodes args = ARRAY_INIT, rev = ARRAY_INIT;
        while (type_is(func, "apply")) {
            TSNode a = hf_field(func, "argument");
            TSNode f = hf_field(func, "constructor");
            if (ts_node_is_null(f)) f = hf_field(func, "function");
            if (ts_node_is_null(a) || ts_node_is_null(f)) break;
            array_push(&rev, a);
            func = f;
        }
        for (size_t i = rev.len; i-- > 0;) array_push(&args, rev.items[i]);
        array_free(&rev);
        if (args.len == 0 || type_is(func, "apply")) {
            hf_verbatim(h, n);
            array_free(&args);
            return;
        }
        HfSpan s = hf_span(func);
        for (size_t i = 0; i < args.len; ++i) s = span_union(s, hf_span(args.items[i]));
        const HfCtx c = hf_save(h);
        h->multiline = !span_one_line(s);
        hf_sitcc_begin(h);
        hf_type(h, func);
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        for (size_t i = 0; i < args.len; ++i) {
            if (i) hf_breakpoint(h);
            if (type_is(args.items[i], "kind_application")) {
                hf_verbatim(h, args.items[i]);
            } else {
                hf_type(h, args.items[i]);
            }
        }
        h->indent = saved;
        hf_restore(h, c);
        array_free(&args);
        return;
    }
    if (!strcmp(t, "function") || !strcmp(t, "linear_function")) {
        TSNode p = hf_field(n, "parameter"), r = hf_field(n, "result");
        if (ts_node_is_null(p) || ts_node_is_null(r) || !strcmp(t, "linear_function")) {
        hf_verbatim(h, n);
        return;
    }
        hf_type(h, p);
        hf_space(h);
        hf_txt_c(h, "->");
        hf_breakpoint(h);
        print_qual_rest(h, r, false);
        return;
    }
    if (!strcmp(t, "context")) {
        TSNode cx = hf_field(n, "context"), ty = hf_field(n, "type");
        if (ts_node_is_null(cx) || ts_node_is_null(ty)) {
        hf_verbatim(h, n);
        return;
    }
        hf_context(h, cx);
        hf_space(h);
        hf_txt_c(h, "=>");
        hf_breakpoint(h);
        print_qual_rest(h, ty, true);
        return;
    }
    if (!strcmp(t, "forall") || !strcmp(t, "forall_required")) {
        TSNode ty = hf_field(n, "type");
        print_forall(h, n);
        if (!ts_node_is_null(ty)) {
            hf_breakpoint(h);
            hf_type(h, ty);
        }
        return;
    }
    if (!strcmp(t, "list")) {
        Nodes kids = ARRAY_INIT;
        nodes_named(n, &kids);
        if (kids.len == 1) bracket_list(h, "[", "]", false, kids.items, 1, type_item, false);
        else hf_verbatim(h, n);
        array_free(&kids);
        return;
    }
    if (!strcmp(t, "tuple")) {
        print_tuple_like(h, n, "(", ")", false, type_item);
        return;
    }
    if (!strcmp(t, "parens")) {
        TSNode inner = hf_field(n, "type");
        if (ts_node_is_null(inner)) inner = first_named(n);
        if (ts_node_is_null(inner) || type_is(inner, "annotated") || !ts_node_is_null(hf_field(n, "kind")))
            {
        hf_verbatim(h, n);
        return;
    }
        {
        print_parens(h, n, inner, 2, false);
        return;
    }
    }
    if (!strcmp(t, "strict_field") || !strcmp(t, "lazy_field")) {
        TSNode ty = hf_field(n, "type");
        if (ts_node_is_null(ty)) {
        hf_verbatim(h, n);
        return;
    }
        hf_txt_c(h, !strcmp(t, "strict_field") ? "!" : "~");
        hf_type(h, ty);
        return;
    }
    if (!strcmp(t, "infix")) {
        TSNode l = hf_field(n, "left_operand"), op = hf_field(n, "operator"), r = hf_field(n, "right_operand");
        if (ts_node_is_null(l) || ts_node_is_null(op) || ts_node_is_null(r)) {
        hf_verbatim(h, n);
        return;
    }
        // type operators: a flat chain, all of one placement
        hf_type(h, l);
        hf_breakpoint(h);
        const int saved = hf_inci_begin(h);
        print_op(h, op);
        hf_space(h);
        hf_type(h, r);
        h->indent = saved;
        return;
    }
    hf_verbatim(h, n);
}

void hf_type(Hf *h, TSNode n) {
    if (h->failed) return;
    HfLoc loc = hf_enter(h, n);
    type_inner(h, n);
    hf_leave(h, loc);
}

