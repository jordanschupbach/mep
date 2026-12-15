#include "julia_lsp_document.h"

#include "julia_lsp_folds.h"
#include "julia_lsp_format.h"
#include "julia_lsp_outline.h"

static JuliaLspNavigation navigation(const JuliaWireDocument *document) {
    return (JuliaLspNavigation){
        .source = &document->source, .syntax = &document->syntax, .scopes = &document->scopes,
        .vars = &document->vars, .occurrences = &document->occs, .packages = &document->packages,
    };
}

JuliaWireDocument *julia_wire_open(StrView text, StrView path) {
    JuliaWireDocument *document = xcalloc(1, sizeof(*document));
    document->path = str_from(path);
    julia_lsp_source_build_text(&document->source, text);
    julia_lsp_diagnostics_init(&document->diags);

    JuliaParseResult parsed = {0};
    julia_parse(str_view(&document->source.text), &parsed);
    julia_lsp_syntax_build(&document->syntax, &parsed.tree);
    julia_lsp_diagnostics_parse(&document->diags, &document->source, &parsed.diagnostics);
    julia_parse_result_free(&parsed);

    JuliaLspLintFacts facts;
    julia_lsp_lint_facts_init(&facts);
    julia_lsp_analyze_document(document, &facts);
    JuliaLspNavigation nav = navigation(document);
    julia_lsp_lint_run(&nav, &facts, &document->diags);
    julia_lsp_lint_facts_free(&facts);
    return document;
}

void julia_wire_close(JuliaWireDocument *document) {
    if (!document) return;
    julia_lsp_syntax_free(&document->syntax);
    julia_lsp_source_free(&document->source);
    julia_lsp_occurrences_free(&document->occs);
    julia_lsp_scopes_free(&document->scopes);
    julia_lsp_variables_free(&document->vars);
    julia_lsp_packages_free(&document->packages);
    julia_lsp_diagnostics_free(&document->diags);
    str_free(&document->path);
    free(document);
}

void julia_wire_diagnostics(const JuliaWireDocument *document, JuliaWireResult *result) {
    julia_lsp_diagnostics_copy(&document->diags, result);
}

void julia_wire_query(const JuliaWireDocument *document, const JuliaWireQuery *query, JuliaWireResult *result) {
    JuliaLspNavigation nav = navigation(document);
    int line = query->line, column = query->column;
    Arena *arena = &result->arena;
    switch (query->method) {
    case JULIA_WIRE_COMPLETION:
        julia_lsp_completions(&nav, line, column, result);
        break;
    case JULIA_WIRE_HOVER:
        result->data.target = julia_lsp_hover(&nav, line, column, arena);
        break;
    case JULIA_WIRE_SYMBOLS:
        result->data.symbols = julia_lsp_collect_symbols(&document->syntax, &document->source, arena, &result->count);
        break;
    case JULIA_WIRE_FOLDS:
        result->data.folds = julia_lsp_collect_folds(&document->syntax, &document->source, arena, &result->count);
        break;
    case JULIA_WIRE_DEFINITION:
        julia_lsp_definition(&nav, line, column, result);
        break;
    case JULIA_WIRE_REFERENCES:
    case JULIA_WIRE_HIGHLIGHTS:
        julia_lsp_references(&nav, line, column, result);
        break;
    case JULIA_WIRE_SIGNATURE:
        result->data.signature = julia_lsp_signature_at(&nav, line, column, arena);
        break;
    case JULIA_WIRE_PREPARE_RENAME:
        julia_lsp_prepare_rename(&nav, line, column, result);
        break;
    case JULIA_WIRE_FORMAT:
        julia_lsp_format_edits(&document->source, result);
        break;
    case JULIA_WIRE_RENAME:
        julia_lsp_rename(&nav, line, column, query->new_name, result);
        break;
    }
}
