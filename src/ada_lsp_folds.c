#include "ada_lsp_internal.h"
#include "base/sort.h"
static bool foldable(const char *type) {
    static const char *const types[] = {
        "package_declaration",
        "generic_package_declaration",
        "package_body",
        "subprogram_body",
        "subprogram_declaration",
        "expression_function_declaration",
        "full_type_declaration",
        "private_extension_declaration",
        "task_type_declaration",
        "single_task_declaration",
        "task_body",
        "protected_type_declaration",
        "single_protected_declaration",
        "protected_body",
        "entry_body",
        "block_statement",
        "if_statement",
        "case_statement",
        "loop_statement",
        "extended_return_statement",
        "selective_accept",
        "accept_statement",
        "exception_handler",
        "record_aggregate",
        "positional_array_aggregate",
        "named_array_aggregate",
        "actual_parameter_part",
        "formal_part",
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        if (!strcmp(type, types[i])) return true;
    return false;
}
static void fold_nodes(Arena *a, IndexedFolds *out, IntMap *seen, TSNode n, int depth) {
    if (depth > 200) return;
    TSPoint start = ts_node_start_point(n), end = ts_node_end_point(n);
    if (end.row > start.row && foldable(ts_node_type(n))) {
        if (!end.column) end.row--;
        if (end.row > start.row) {
            bool added;
            intmap_put(seen, ((uint64_t)start.row << 32) | end.row, &added);
            IndexedFold fold = {(int)start.row, (int)end.row, SV_LIT("")};
            if (added) arena_push(a, out, fold);
        }
    }
    uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; i++)
        fold_nodes(a, out, seen, ts_node_named_child(n, i), depth + 1);
}
static int by_line(const void *l, const void *r, void *ctx) {
    (void)ctx;
    const IndexedFold *x = l, *y = r;
    return x->start_line != y->start_line ? x->start_line - y->start_line : y->end_line - x->end_line;
}
IndexedFolds indexed_folds(IndexedQuery q) {
    IndexedFolds out = {0};
    const IndexedDocument *d = q.doc;
    if (d->tree) {
        IntMap seen;
        intmap_init(&seen, 1);
        fold_nodes(q.arena, &out, &seen, ts_tree_root_node(d->tree), 0);
        intmap_free(&seen);
    }
    IndexedFold run = {-1, -1, SV_LIT("comment")};
    for (size_t i = 0; i < d->toks.len; i++) {
        Token t = d->toks.items[i];
        if (t.kind != TK_COMMENT || (i && d->toks.items[i - 1].kind != TK_NEWLINE)) continue;
        if (run.start_line < 0 || run.end_line != t.line - 1) {
            if (run.end_line > run.start_line) arena_push(q.arena, &out, run);
            run.start_line = t.line;
        }
        run.end_line = t.line;
    }
    if (run.end_line > run.start_line) arena_push(q.arena, &out, run);
    IndexedFold ctx = {-1, -1, SV_LIT("imports")};
    for (size_t k = 0; k < d->sig.len; k++) {
        StrView w = d->lw.items[k];
        if (!(sv_eq_cstr(w, "with") || sv_eq_cstr(w, "use") || sv_eq_cstr(w, "limited") ||
              (sv_eq_cstr(w, "private") && k + 1 < d->sig.len && sv_eq_cstr(d->lw.items[k + 1], "with"))))
            break;
        if (ctx.start_line < 0) ctx.start_line = d->toks.items[d->sig.items[k]].line;
        while (k < d->sig.len && !sv_eq_cstr(d->lw.items[k], ";"))
            k++;
        if (k < d->sig.len) ctx.end_line = d->toks.items[d->sig.items[k]].line;
    }
    if (ctx.end_line > ctx.start_line) arena_push(q.arena, &out, ctx);
    sort_like_std(out.items, out.len, sizeof(IndexedFold), by_line, NULL);
    return out;
}
