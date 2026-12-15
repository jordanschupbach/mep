#include "tcl_lsp_document.h"
#include "tcl_lsp_workspace.h"

static TclLspDocumentState *document_new(void) {
    TclLspDocumentState *doc = calloc(1, sizeof(*doc));
    if (!doc) abort();
    doc->scopes = tcl_lsp_scopes_new();
    doc->variables = tcl_lsp_var_index_new();
    doc->procs = tcl_lsp_proc_index_new();
    doc->records = tcl_lsp_records_new();
    doc->lint = tcl_lsp_lint_new();
    return doc;
}

void tcl_lsp_document_free(TclLspDocumentState *doc) {
    if (!doc) return;
    tcl_lsp_lint_free(doc->lint);
    tcl_lsp_records_free(doc->records);
    tcl_lsp_proc_index_free(doc->procs);
    tcl_lsp_var_index_free(doc->variables);
    tcl_lsp_scopes_free(doc->scopes);
    array_free(&doc->functions);
    array_free(&doc->folds);
    array_free(&doc->lines);
    array_free(&doc->line_starts);
    str_free(&doc->path);
    str_free(&doc->text);
    free(doc);
}

static void analyze(TclLspDocumentState *doc, StrView text, Str *report) {
    TclLspAnalysis analysis = {
        .source = text, .scopes = doc->scopes, .variables = doc->variables, .lint = doc->lint,
        .functions = &doc->functions, .folds = &doc->folds, .line_starts = doc->line_starts.items,
        .line_count = doc->line_starts.len, .report = report, .records = doc->records, .procs = doc->procs,
    };
    tcl_lsp_analyze_run(&analysis);
}

TclLspDocumentState *tcl_lsp_document_new(const StrView *lines, size_t count, StrView path) {
    TclLspDocumentState *doc = document_new();
    tcl_lsp_uri_path(path, &doc->path);
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&doc->text, '\n');
        array_push(&doc->line_starts, (int)doc->text.len);
        str_append(&doc->text, lines[i]);
    }
    if (!count) array_push(&doc->line_starts, 0);
    const StrView text = str_view(&doc->text);
    for (size_t i = 0; i < count; ++i)
        array_push(&doc->lines, sv_sub(text, (size_t)doc->line_starts.items[i], lines[i].len));
    analyze(doc, text, NULL);
    return doc;
}

void tcl_lsp_document_report(StrView text, Str *report) {
    TclLspDocumentState *doc = document_new();
    array_push(&doc->line_starts, 0);
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') array_push(&doc->line_starts, (int)(i + 1));
    analyze(doc, text, report);
    tcl_lsp_document_free(doc);
}

void *tcl_lsp_document_load_defs(StrView path, const StrList *input) {
    TclLspWordViews lines = ARRAY_INIT;
    for (size_t i = 0; i < input->len; ++i) array_push(&lines, str_view(&input->items[i]));
    TclLspDocumentState *doc = tcl_lsp_document_new(lines.items, lines.len, path);
    array_free(&lines);
    TclWorkspaceDefs *defs = tcl_workspace_defs_new();
    size_t count;
    const TclLspProcRecord *procs = tcl_lsp_records_procs(doc->records, &count);
    for (size_t i = 0; i < count; ++i) {
        const TclLspProcRecord *p = &procs[i];
        int line, col;
        tcl_lsp_text_pos(doc->line_starts.items, doc->line_starts.len, p->cmd_start, &line, &col);
        tcl_workspace_add_proc(defs, p->method, str_view(&p->klass), str_view(&p->qname), str_view(&p->written),
                               str_view(&p->params_label), &p->params, str_view(&p->doc), path, line);
    }
    const TclLspClassRecord *classes = tcl_lsp_records_classes(doc->records, &count);
    for (size_t i = 0; i < count; ++i) {
        const TclLspClassRecord *c = &classes[i];
        int line, col;
        tcl_lsp_text_pos(doc->line_starts.items, doc->line_starts.len, c->cmd_start, &line, &col);
        tcl_workspace_add_class(defs, str_view(&c->qname), str_view(&c->ns), &c->supers,
                                str_view(&c->doc), path, line);
    }
    tcl_lsp_document_free(doc);
    return defs;
}
