// Connect the single-threaded Tcl server to the native analysis records.
#include "tcl_lsp_wire.h"
#include "tcl_lsp_document.h"
#include "tcl_lsp_completion.h"
#include "tcl_lsp_help.h"
#include "base/mem.h"
#include "base/umap.h"
#include <stdlib.h>

static TclLspWorkspace *workspace;
static TclLspCompletionOrder order;
static void cleanup(void) {
    tcl_lsp_workspace_free(workspace);
    free((void *)order.functions);
    free((void *)order.variables);
}
static TclLspWorkspace *get_workspace(void) {
    if (!workspace) {
        workspace = tcl_lsp_workspace_new(tcl_workspace_defs_free);
        atexit(cleanup);
    }
    return workspace;
}
static const TclLspApi **ordered_group(TclVocabGroup group, size_t *len) {
    size_t count;
    const TclLspApi *rows = tcl_lsp_vocab_group(group, &count);
    UMap map = UMAP_INIT;
    for (size_t i = 0; i < count; i++)
        umap_put(&map, sv_from_cstr(rows[i].name), NULL);
    const TclLspApi **result = xcalloc(count, sizeof *result);
    *len = 0;
    for (const UMapNode *n = umap_first(&map); n; n = n->next)
        result[(*len)++] = tcl_lsp_vocab_find(group, str_view(&n->key));
    umap_free(&map);
    return result;
}
static StrView *views(const StrList *list) {
    StrView *out = xcalloc(list->len ? list->len : 1, sizeof *out);
    for (size_t i = 0; i < list->len; i++)
        out[i] = str_view(&list->items[i]);
    return out;
}
static int by_diagnostic(const void *a, const void *b) {
    const TclLspDiagRow *x = a, *y = b;
    return x->start != y->start ? x->start - y->start : sv_cmp(str_view(&x->code), str_view(&y->code));
}
static int by_site(const void *a, const void *b) {
    return ((const TclLspVarSite *)a)->start - ((const TclLspVarSite *)b)->start;
}
static int by_line(const void *a, const void *b) {
    return ((const TclLspFoldRow *)a)->start_line - ((const TclLspFoldRow *)b)->start_line;
}
TclLspWireDocument *tcl_lsp_wire_document_new(StrView uri, StrView source) {
    ARRAY(StrView) lines = {0};
    StrView rest = source.len ? source : SV_LIT(""), line;
    while (sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        array_push(&lines, line);
    }
    TclLspWireDocument *doc = tcl_lsp_document_new(lines.items, lines.len, uri);
    array_free(&lines);
    size_t count;
    TclLspDiagRow *rows = tcl_lsp_lint_rows(doc->lint, &count);
    if (count > 1) qsort(rows, count, sizeof *rows, by_diagnostic);
    return doc;
}
void tcl_lsp_wire_document_free(TclLspWireDocument *doc) {
    tcl_lsp_document_free(doc);
}
size_t tcl_lsp_wire_line_count(const TclLspWireDocument *doc) {
    return doc->lines.len;
}
int tcl_lsp_wire_line_size(const TclLspWireDocument *doc, size_t line) {
    return (int)doc->lines.items[line].len;
}
static TclWireRange range(const TclLspWireDocument *doc, int start, int end) {
    TclLspTextRange r;
    tcl_lsp_text_range(doc->line_starts.items, doc->line_starts.len, start, end, &r);
    return (TclWireRange){r.line, r.col, r.end_line, r.end_col};
}
JsonValue tcl_lsp_wire_diagnostics(const TclLspWireDocument *doc) {
    JsonValue arr = {0};
    json_set_array(&arr);
    size_t count;
    const TclLspDiagRow *rows = tcl_lsp_lint_rows(doc->lint, &count);
    for (size_t i = 0; i < count; i++) {
        const TclLspDiagRow *d = &rows[i];
        tcl_wire_diagnostic(&arr, range(doc, d->start, d->end), (int)d->severity, str_view(&d->code),
                            str_view(&d->message), d->unnecessary, false);
    }
    return arr;
}
bool tcl_lsp_wire_lint(const TclLspWireDocument *doc, StrView path, Str *out) {
    size_t count;
    const TclLspDiagRow *rows = tcl_lsp_lint_rows(doc->lint, &count);
    bool failed = false;
    for (size_t i = 0; i < count; i++) {
        const TclLspDiagRow *d = &rows[i];
        TclWireRange r = range(doc, d->start, d->end);
        Str text = {0};
        tcl_lsp_lint_format(&text, path, r.line, r.col, d->severity, str_view(&d->code), str_view(&d->message));
        str_append(out, str_view(&text));
        str_push(out, '\n');
        str_free(&text);
        failed |= tcl_lsp_lint_fails(d->severity);
    }
    return failed;
}
static JsonValue complete(const TclLspWireDocument *d, TclWireQuery q) {
    if (!order.functions) {
        get_workspace();
        order.functions = ordered_group(TCL_VOCAB_FUNCTION, &order.function_count);
        order.variables = ordered_group(TCL_VOCAB_VARIABLE, &order.variable_count);
    }
    TclLspCompletionResult result = {0};
    tcl_lsp_complete(d->lines.items, d->line_starts.items, d->lines.len, d->scopes, d->variables, d->records, order,
                     q.line, q.col, &result);
    JsonValue items = {0};
    json_set_array(&items);
    for (size_t i = 0; i < result.rows.len; i++) {
        const TclLspCompletionRow *r = &result.rows.items[i];
        tcl_wire_completion(&items, q.line, result.start, result.end, r->label, r->kind, r->label, r->detail,
                            r->documentation);
    }
    tcl_lsp_completion_free(&result);
    return tcl_wire_completion_list(items);
}
static JsonValue symbols(const TclLspWireDocument *d) {
    size_t n = tcl_lsp_records_symbol_count(d->records);
    const TclLspSymbolRecord *rows = tcl_lsp_records_symbols(d->records);
    TclWireSymbol *out = xcalloc(n ? n : 1, sizeof *out);
    for (size_t i = 0; i < n; i++) {
        const TclLspSymbolRecord *s = &rows[i];
        out[i] = (TclWireSymbol){range(d, s->range.start, s->range.end),
                                 range(d, s->selection.start, s->selection.end),
                                 str_view(&s->name),
                                 str_view(&s->detail),
                                 (int)s->kind,
                                 s->parent};
    }
    JsonValue result = tcl_wire_symbols(out, n);
    free(out);
    return result;
}
static JsonValue folds(const TclLspWireDocument *d) {
    TclLspFoldRows rows = {0};
    tcl_lsp_text_folds(d->line_starts.items, d->line_starts.len, d->folds.items, d->folds.len, d->lines.items,
                       d->lines.len, &rows);
    if (rows.len > 1) qsort(rows.items, rows.len, sizeof *rows.items, by_line);
    JsonValue arr = {0};
    json_set_array(&arr);
    for (size_t i = 0; i < rows.len; i++) {
        TclLspFoldRow r = rows.items[i];
        tcl_wire_fold(&arr, r.start_line, r.end_line, r.comment ? SV_LIT("comment") : SV_LIT(""));
    }
    array_free(&rows);
    return arr;
}
static JsonValue help_at(const TclLspWireDocument *d, int off, bool hover) {
    TclLspHelpContext ctx = {
        str_view(&d->text), str_view(&d->path), d->lines.items, d->lines.len,    d->scopes,
        d->variables,       d->records,         d->procs,       get_workspace(), tcl_lsp_document_load_defs};
    JsonValue out = {0};
    if (hover) {
        TclLspSpan span;
        Str text = {0};
        if (tcl_lsp_hover(&ctx, d->functions.items, d->functions.len, off, &span, &text))
            out = tcl_wire_hover(range(d, span.start, span.end), str_view(&text));
        str_free(&text);
    } else {
        TclLspSignature s = {0};
        if (tcl_lsp_signature(&ctx, off, &s)) {
            StrView *params = views(&s.params);
            out = tcl_wire_signature(str_view(&s.label), str_view(&s.documentation), params, s.params.len, s.active);
            free(params);
        }
        tcl_lsp_help_signature_free(&s);
    }
    return out;
}
static JsonValue navigation(const TclLspWireDocument *d, TclLspMethod kind, TclWireQuery q, int off, Str *error) {
    JsonValue arr = {0};
    TclLspVarSites sites = {0};
    bool sort = false;
    if (kind == TCL_LSP_RENAME) {
        if (!tcl_lsp_records_rename(d->records, d->procs, d->variables, str_view(&d->text), off, q.new_name, &sites,
                                    &sort, error)) {
            array_free(&sites);
            return arr;
        }
    } else
        sort = tcl_lsp_records_references(d->records, d->procs, d->variables, off, &sites);
    if (sort && sites.len > 1) {
        qsort(sites.items, sites.len, sizeof *sites.items, by_site);
        tcl_lsp_var_sites_deduplicate(&sites);
    }
    if (kind == TCL_LSP_DEFINITION) {
        const TclLspVarSite *site = tcl_lsp_sites_definition(&sites);
        if (site) tcl_wire_location(&arr, q.uri, range(d, site->start, site->end));
    } else {
        json_set_array(&arr);
        for (size_t i = 0; i < sites.len; i++) {
            TclLspVarSite site = sites.items[i];
            TclWireRange r = range(d, site.start, site.end);
            if (kind == TCL_LSP_RENAME)
                tcl_wire_edit(&arr, r, q.new_name);
            else if (kind == TCL_LSP_HIGHLIGHTS)
                tcl_wire_highlight(&arr, r, site.def);
            else if (!site.def || q.include_declaration)
                tcl_wire_location(&arr, q.uri, r);
        }
    }
    array_free(&sites);
    return kind == TCL_LSP_RENAME ? tcl_wire_rename(q.uri, arr) : arr;
}
JsonValue tcl_lsp_wire_query(const TclLspWireDocument *d, TclLspMethod kind, TclWireQuery q, Str *error) {
    str_clear(error);
    int off = tcl_lsp_text_offset(d->line_starts.items, d->line_starts.len, (int)d->text.len, q.line, q.col);
    switch (kind) {
        case TCL_LSP_COMPLETION: return complete(d, q);
        case TCL_LSP_HOVER:
        case TCL_LSP_SIGNATURE: return help_at(d, off, kind == TCL_LSP_HOVER);
        case TCL_LSP_SYMBOLS: return symbols(d);
        case TCL_LSP_FOLDS: return folds(d);
        case TCL_LSP_DEFINITION:
        case TCL_LSP_REFERENCES:
        case TCL_LSP_HIGHLIGHTS:
        case TCL_LSP_RENAME: return navigation(d, kind, q, off, error);
        case TCL_LSP_PREPARE_RENAME: {
            TclLspSpan span;
            StrView name;
            if (tcl_lsp_records_rename_target(d->records, d->procs, d->variables, str_view(&d->text), off, &span,
                                              &name))
                return tcl_wire_rename_target(range(d, span.start, span.end), name);
            break;
        }
        case TCL_LSP_FORMAT: {
            TclLspTextRange r;
            Str text = {0};
            JsonValue edits = {0};
            bool changed = tcl_lsp_text_format(d->lines.items, d->lines.len, 100, &r, &text, error);
            if (!error->len) json_set_array(&edits);
            if (changed) tcl_wire_edit(&edits, (TclWireRange){r.line, r.col, r.end_line, r.end_col}, str_view(&text));
            str_free(&text);
            return edits;
        }
        default: break;
    }
    return (JsonValue){0};
}

void tcl_lsp_wire_set_paths(const StrList *paths) {
    StrView *v = views(paths);
    tcl_lsp_workspace_set_paths(get_workspace(), v, paths->len);
    free(v);
}
void tcl_lsp_wire_files(const StrList *dirs, StrList *files) {
    StrView *v = views(dirs);
    tcl_lsp_workspace_list(v, dirs->len, files);
    free(v);
}
void tcl_lsp_wire_uri_path(StrView uri, Str *out) {
    tcl_lsp_uri_path(uri, out);
}
void tcl_lsp_wire_parse_report(StrView source, Str *out) {
    tcl_lsp_document_report(source, out);
}
void tcl_lsp_wire_builtin_doc(StrView name, Str *out) {
    tcl_lsp_vocab_doc(name, out);
}
bool tcl_lsp_wire_proc_doc(StrView name, StrView method, const StrList *files, Str *out) {
    StrView *v = views(files);
    const TclWorkspaceProc *p = method.ptr ? tcl_workspace_find_method(get_workspace(), tcl_lsp_document_load_defs, v,
                                                                       files->len, name, method, SV_LIT("::"))
                                           : tcl_workspace_find_proc(get_workspace(), tcl_lsp_document_load_defs, v,
                                                                     files->len, name, SV_LIT("::"));
    free(v);
    if (p)
        tcl_wire_proc_doc(out, p->method, str_view(&p->qname), str_view(&p->params_label), str_view(&p->doc),
                          str_view(&p->path), p->line);
    return p != NULL;
}
bool tcl_lsp_wire_class_doc(StrView name, const StrList *files, Str *out) {
    StrView *v = views(files);
    TclLspWorkspace *ws = get_workspace();
    const TclWorkspaceClass *c =
        tcl_workspace_find_class(ws, tcl_lsp_document_load_defs, v, files->len, name, SV_LIT("::"));
    if (c) {
        StrList methods = {0};
        tcl_workspace_class_methods(ws, tcl_lsp_document_load_defs, v, files->len, str_view(&c->qname), &methods);
        tcl_wire_class_doc(out, str_view(&c->qname), &c->supers, &methods, str_view(&c->doc), str_view(&c->path),
                           c->line);
        strlist_free(&methods);
    }
    free(v);
    return c != NULL;
}
void tcl_lsp_wire_exercise(const TclLspWireDocument *d, int line, int col) {
    if (line < 0) {
        JsonValue ds = tcl_lsp_wire_diagnostics(d), syms = symbols(d), fs = folds(d);
        json_free(&ds);
        json_free(&syms);
        json_free(&fs);
        return;
    }
    TclWireQuery q = {.line = line, .col = col, .new_name = SV_LIT("renamed"), .include_declaration = true};
    const TclLspMethod kinds[] = {TCL_LSP_COMPLETION, TCL_LSP_HOVER,          TCL_LSP_SIGNATURE, TCL_LSP_DEFINITION,
                                  TCL_LSP_REFERENCES, TCL_LSP_PREPARE_RENAME, TCL_LSP_RENAME};
    Str err = {0};
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        JsonValue v = tcl_lsp_wire_query(d, kinds[i], q, &err);
        json_free(&v);
    }
    str_free(&err);
}
