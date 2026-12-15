#include "r_lsp.h"

#include "base/sort.h"
#include "r_lsp_analyze.h"

void r_lsp_document_init(RLspDocument *document, const StrView *lines, size_t count, StrView directory,
                         bool check_files) {
    *document = (RLspDocument){.ast = r_lsp_parse(lines, count), .lines = lines, .count = count};
    r_lsp_analyze(&document->ast, lines, count, directory, check_files, &document->scopes, &document->diagnostics);
}

void r_lsp_document_free(RLspDocument *document) {
    r_lsp_analysis_diagnostics_free(&document->diagnostics);
    r_lsp_scope_table_free(&document->scopes);
    r_lsp_parse_free(&document->ast);
    *document = (RLspDocument){0};
}

static int diagnostic_order(const void *left, const void *right, void *context) {
    (void)context;
    const RDiagnostic *a = left, *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

RDiagnostics r_lsp_document_diagnostics(const RLspDocument *document) {
    RDiagnostics result = {0};
    const RAst *ast = &document->ast;
    for (size_t i = 0; i < ast->errors.len; ++i) {
        const RAstError *error = &ast->errors.items[i];
        r_lsp_diagnostic_add(&result, error->range, R_DIAG_ERROR, error->code, str_from(str_view(&error->message)));
    }
    const RDiagnostics *analysis = &document->diagnostics.items;
    for (size_t i = 0; i < analysis->len; ++i) {
        const RDiagnostic *diag = &analysis->items[i];
        r_lsp_diagnostic_add(&result, diag->range, diag->severity, diag->code, str_from(str_view(&diag->message)));
    }
    RDiagnostics local = r_lsp_local_diagnostics(ast, document->lines, document->count);
    for (size_t i = 0; i < local.len; ++i) array_push(&result, local.items[i]);
    array_free(&local);
    sort_stable(result.items, result.len, sizeof(*result.items), diagnostic_order, NULL);
    return result;
}
