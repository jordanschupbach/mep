#include "scheme_lsp_internal.h"
#include "scheme_format.h"

static int child(const SchemeNode *n, size_t k) {
    return k < n->kids.len ? n->kids.items[k] : -1;
}
static int add_symbol(IndexedQuery q, IndexedSymbols *out, const SchemeNode *form, int name, int kind, StrView detail,
                      int parent) {
    const SchemeNode *sym = scheme_at(&q.doc->read, name);
    IndexedSymbol item = {.name = sym->kind == SCM_SYMBOL ? sym->name : SV_LIT("?"),
                          .kind = kind,
                          .detail = detail,
                          .range = to_lsp(form->range),
                          .selection = to_lsp(name >= 0 ? sym->range : form->range),
                          .parent = parent};
    arena_push(q.arena, out, item);
    return (int)out->len - 1;
}
static StrView module_name(IndexedQuery q, SchemeRange r) {
    Str name = {0};
    for (int l = r.line; l <= r.end_line && (size_t)l < q.doc->lines.len; l++) {
        StrView line = q.doc->lines.items[l];
        if (l != r.line) str_push(&name, ' ');
        size_t start = l == r.line ? (size_t)r.col : 0;
        size_t stop = l == r.end_line ? (size_t)r.end_col : line.len;
        if (stop > start) str_append(&name, sv_sub(line, start, stop - start));
    }
    return indexed_take(q.arena, &name);
}
static void symbols_of(IndexedQuery q, int id, int parent, IndexedSymbols *out) {
    const SchemeReadResult *r = &q.doc->read;
    const SchemeNode *f = scheme_at(r, id);
    if (f->kind != SCM_LIST) return;
    const SchemeNode *head = scheme_at(r, child(f, 0));
    if (head->kind != SCM_SYMBOL) return;
    StrView h = head->name;
    if (sv_eq_cstr(h, "begin") || sv_eq_cstr(h, "eval-when") || sv_eq_cstr(h, "cond-expand")) {
        for (size_t i = 1; i < f->kids.len; i++) {
            int k = child(f, i);
            if (sv_eq_cstr(h, "cond-expand")) {
                const SchemeNode *c = scheme_at(r, k);
                if (c->kind == SCM_LIST)
                    for (size_t j = 1; j < c->kids.len; j++)
                        symbols_of(q, child(c, j), parent, out);
            } else
                symbols_of(q, k, parent, out);
        }
        return;
    }
    int name = child(f, 1);
    const SchemeNode *n = scheme_at(r, name);
    if (sv_eq_cstr(h, "define-module") || sv_eq_cstr(h, "define-library") || sv_eq_cstr(h, "library")) {
        int me = add_symbol(q, out, f, name, 2, h, parent);
        out->items[me].name = name < 0 ? h : module_name(q, n->range);
        if (sv_eq_cstr(h, "define-module")) return;
        for (size_t i = 2; i < f->kids.len; i++) {
            const SchemeNode *decl = scheme_at(r, child(f, i));
            if (sv_eq_cstr(h, "define-library")) {
                const SchemeNode *op = scheme_at(r, child(decl, 0));
                if (decl->kind != SCM_LIST || op->kind != SCM_SYMBOL || !sv_eq_cstr(op->name, "begin")) continue;
            }
            symbols_of(q, child(f, i), me, out);
        }
        return;
    }
    static const char *const definitions[] = {"define",           "define-public",     "define*",     "define*-public",
                                              "define-inlinable", "define-integrable", "define-once", "define-constant",
                                              "define-generic",   "define-accessor"};
    for (size_t i = 0; i < sizeof(definitions) / sizeof(*definitions); i++)
        if (sv_eq_cstr(h, definitions[i])) {
            bool procedure = false;
            while (n->kind == SCM_LIST && n->kids.len) {
                procedure = true;
                name = child(n, 0);
                n = scheme_at(r, name);
            }
            if (n->kind != SCM_SYMBOL) return;
            const SchemeNode *v = scheme_at(r, child(f, 2));
            if (!procedure && v->kind == SCM_LIST) {
                const SchemeNode *op = scheme_at(r, child(v, 0));
                procedure =
                    op->kind == SCM_SYMBOL && (sv_eq_cstr(op->name, "lambda") || sv_eq_cstr(op->name, "lambda*") ||
                                               sv_eq_cstr(op->name, "case-lambda"));
            }
            add_symbol(q, out, f, name, procedure ? 12 : 13, h, parent);
            return;
        }
    if (sv_eq_cstr(h, "define-values")) {
        if (n->kind == SCM_LIST)
            for (size_t i = 0; i < n->kids.len; i++) {
                int k = child(n, i);
                if (scheme_at(r, k)->kind == SCM_SYMBOL) add_symbol(q, out, f, k, 13, h, parent);
            }
        return;
    }
    if (n->kind == SCM_LIST) name = child(n, 0);
    if (scheme_at(r, name)->kind != SCM_SYMBOL) return;
    if (sv_eq_cstr(h, "define-method"))
        add_symbol(q, out, f, name, 6, h, parent);
    else if (sv_eq_cstr(h, "define-syntax") || sv_eq_cstr(h, "define-syntax-rule") || sv_eq_cstr(h, "define-macro") ||
             sv_eq_cstr(h, "defmacro") || sv_eq_cstr(h, "define-syntax-parameter"))
        add_symbol(q, out, f, name, 12, SV_LIT("macro"), parent);
    else if (sv_eq_cstr(h, "define-record-type") || sv_eq_cstr(h, "define-class") ||
             sv_eq_cstr(h, "define-condition-type")) {
        int me = add_symbol(q, out, f, name, 5, h, parent);
        if (sv_eq_cstr(h, "define-record-type"))
            for (size_t i = 4; i < f->kids.len; i++) {
                const SchemeNode *field = scheme_at(r, child(f, i));
                int k = child(field, 0);
                if (field->kind == SCM_LIST && scheme_at(r, k)->kind == SCM_SYMBOL)
                    add_symbol(q, out, field, k, 8, SV_LIT(""), me);
            }
    }
}
IndexedSymbols indexed_symbols(IndexedQuery q) {
    IndexedSymbols out = {0};
    SchemeIndices top = q.doc->read.top;
    for (size_t i = 0; i < top.len; i++)
        symbols_of(q, top.items[i], -1, &out);
    return out;
}
IndexedFolds indexed_folds(IndexedQuery q) {
    const SchemeReadResult *r = &q.doc->read;
    IndexedFolds out = {0};
    IndexedFold *by_line = arena_calloc(q.arena, q.doc->lines.len, sizeof(*by_line));
    for (size_t i = 0; i < r->nodes.len; i++) {
        const SchemeNode *n = &r->nodes.items[i];
        if (n->kind != SCM_LIST && n->kind != SCM_VECTOR && n->kind != SCM_STRING) continue;
        int start = n->range.line, end = n->range.end_line;
        if (end > start && !by_line[start].end_line) by_line[start] = (IndexedFold){start, end, SV_LIT("")};
    }
    for (size_t i = 0; i < r->comments.len; i++) {
        SchemeComment c = r->comments.items[i];
        int start = c.range.line, end = start;
        if (c.kind == SCM_COMMENT_LINE) {
            while (i + 1 < r->comments.len && r->comments.items[i + 1].kind == SCM_COMMENT_LINE &&
                   r->comments.items[i + 1].range.line == end + 1) {
                end++;
                i++;
            }
        } else if (c.kind == SCM_COMMENT_BLOCK)
            end = c.range.end_line;
        if (end > start && !by_line[start].end_line) by_line[start] = (IndexedFold){start, end, SV_LIT("comment")};
    }
    for (size_t i = 0; i < q.doc->lines.len; i++)
        if (by_line[i].end_line) arena_push(q.arena, &out, by_line[i]);
    return out;
}
static bool available(void) {
    return true;
}
static IndexedEdits format_edits(Arena *a, StrView source, StrView path, int indent, int first, int last, Str *error) {
    (void)path;
    (void)indent;
    (void)first;
    (void)last;
    IndexedEdits edits = {0};
    IndexedStrings lines = indexed_lines(a, source);
    Str input = {0};
    for (size_t i = 0; i < lines.len; i++) {
        if (i) str_push(&input, '\n');
        str_append(&input, lines.items[i]);
    }
    SchemeFormatResult r = scheme_format(str_view(&input), (SchemeFormatOptions){0});
    if (!r.ok) {
        if (r.error_line > 0) str_appendf(error, "line %d: ", r.error_line);
        str_append_cstr(error, r.error);
        str_free(&input);
        str_free(&r.text);
        return edits;
    }
    if (input.len && input.ptr[input.len - 1] != '\n' && r.text.len && r.text.ptr[r.text.len - 1] == '\n')
        str_truncate(&r.text, r.text.len - 1);
    bool same = sv_eq(str_view(&input), str_view(&r.text));
    str_free(&input);
    if (same) {
        str_free(&r.text);
        return edits;
    }
    IndexedStrings out = indexed_lines(a, indexed_take(a, &r.text));
    size_t start = 0, before = lines.len, after = out.len;
    while (start < before && start < after && sv_eq(lines.items[start], out.items[start]))
        start++;
    while (before > start && after > start && sv_eq(lines.items[before - 1], out.items[after - 1])) {
        before--;
        after--;
    }
    IndexedRange range = {.line = (int)start, .end_line = (int)before};
    if (before == lines.len) {
        range.end_line--;
        range.end_col = (int)lines.items[before - 1].len;
        if (start == before) {
            range.line = range.end_line;
            range.col = range.end_col;
        }
    }
    Str replacement = {0};
    for (size_t i = start; i < after; i++) {
        if (i > start || start == lines.len) str_push(&replacement, '\n');
        str_append(&replacement, out.items[i]);
    }
    if (before < lines.len && after > start) str_push(&replacement, '\n');
    arena_push(a, &edits, ((IndexedEdit){range, indexed_take(a, &replacement)}));
    return edits;
}
const IndexedFormatter indexed_formatter = {.available = available, .edits = format_edits};
