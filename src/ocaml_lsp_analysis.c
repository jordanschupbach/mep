#include "ocaml_lsp_analysis.h"

#include <stdlib.h>

#include "base/mem.h"
#include "ocaml_lsp_query.h"

static TSNode document_root(const OcamlDocument *document) {
    return ts_tree_root_node(document->tree);
}

static OcamlNavigationRange point_range(TSPoint start, TSPoint end) {
    return (OcamlNavigationRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}

static OcamlNavigationRange node_range(TSNode node) {
    return point_range(ts_node_start_point(node), ts_node_end_point(node));
}

static OcamlResolvedTarget target_at(const OcamlDocument *document, const OcamlQuery *query, int line, int column) {
    return ocaml_lsp_resolved_target(document_root(document), str_view(&document->source),
                                      ocaml_lsp_document_offset(document, line, column), &query->target);
}

static OcamlCursorTarget cursor_at(const OcamlDocument *document, int line, int column) {
    return ocaml_lsp_cursor_target(document_root(document), str_view(&document->source),
                                    ocaml_lsp_document_offset(document, line, column), &document->locals);
}

OcamlDocument *ocaml_analysis_open(const StrView *lines, size_t count, StrView path) {
    OcamlDocument *document = xmalloc(sizeof *document);
    *document = ocaml_lsp_document(lines, count, path);
    return document;
}

OcamlDocument *ocaml_analysis_open_text(StrView text, StrView path) {
    ARRAY(StrView) lines = {0};
    StrView rest = sv_make(text.ptr ? text.ptr : "", text.len), line;
    while (sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    OcamlDocument *document = ocaml_analysis_open(lines.items, lines.len, path);
    array_free(&lines);
    return document;
}

void ocaml_analysis_close(OcamlDocument *document) {
    if (!document) return;
    ocaml_lsp_document_free(document);
    free(document);
}

OcamlDiagnostics ocaml_analysis_diagnostics(const OcamlDocument *document) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    OcamlDiagnostics result = ocaml_lsp_diagnostics(document, &query.scope);
    ocaml_query_free(&query);
    return result;
}

OcamlCompletions ocaml_analysis_completions(const OcamlDocument *document, int line, int column) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    const OcamlCompletionModel model = {
        &query.scope, &query.env, query.target.outline, query.target.describe, query.target.twin,
    };
    OcamlCompletions result = ocaml_lsp_completions(document, &model, line, column);
    ocaml_query_free(&query);
    return result;
}

OcamlHover ocaml_analysis_hover(const OcamlDocument *document, int line, int column) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    OcamlResolvedTarget target = target_at(document, &query, line, column);
    OcamlHover result = {.text = ocaml_lsp_target_markdown(&query.target, &target)};
    if (result.text.len) result.range = node_range(target.node);
    ocaml_lsp_resolved_target_free(&target);
    ocaml_query_free(&query);
    return result;
}

OcamlSignatureHelp ocaml_analysis_signature(const OcamlDocument *document, int line, int column) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    OcamlSignatureHelp result = ocaml_lsp_signature_help(document, ocaml_lsp_document_offset(document, line, column),
                                                         &query.target);
    ocaml_query_free(&query);
    return result;
}

OcamlLocation ocaml_analysis_locate(const OcamlDocument *document, int line, int column, bool declaration) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    OcamlResolvedTarget target = target_at(document, &query, line, column);
    OcamlLocation result = ocaml_lsp_locate(&query.target, &target, document->module->path, declaration);
    ocaml_lsp_resolved_target_free(&target);
    ocaml_query_free(&query);
    return result;
}

OcamlReferences ocaml_analysis_references(const OcamlDocument *document, int line, int column) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    OcamlResolvedTarget target = target_at(document, &query, line, column);
    OcamlReferences result = ocaml_lsp_references(&query.target, &target);
    ocaml_lsp_resolved_target_free(&target);
    ocaml_query_free(&query);
    return result;
}

OcamlRenameTarget ocaml_analysis_prepare_rename(const OcamlDocument *document, int line, int column) {
    OcamlCursorTarget target = cursor_at(document, line, column);
    OcamlRenameTarget result = {0};
    if (target.binding && !target.binding->label_pun) {
        result = (OcamlRenameTarget){node_range(target.node), target.binding->name, true};
    }
    strlist_free(&target.path);
    return result;
}

OcamlEdits ocaml_analysis_rename(const OcamlDocument *document, int line, int column, StrView name) {
    OcamlCursorTarget target = cursor_at(document, line, column);
    OcamlEdits result = ocaml_lsp_rename_edits(&document->locals, target.binding, name);
    strlist_free(&target.path);
    return result;
}

Str ocaml_analysis_documentation(const OcamlDocument *document, StrView name) {
    OcamlQuery query;
    ocaml_query_init(&query, document);
    Str result = ocaml_lsp_named_documentation(&query.target, name, (uint32_t)document->source.len);
    ocaml_query_free(&query);
    return result;
}

OcamlSymbols ocaml_analysis_symbols(const OcamlDocument *document) {
    OcamlOutlineSymbols outline = ocaml_lsp_outline(ocaml_index_outline_model(), document->module);
    OcamlSymbols result = {0};
    array_reserve(&result, outline.len);
    for (size_t i = 0; i < outline.len; ++i) {
        const OcamlOutlineSymbol *symbol = &outline.items[i];
        const OcamlIndexedItem *item = symbol->item;
        const OcamlSymbol entry = {str_view(&item->name), symbol->detail, point_range(item->start, item->end),
                                  point_range(item->sel_start, item->sel_end), symbol->kind, symbol->parent};
        array_push(&result, entry);
    }
    array_free(&outline);
    return result;
}

OcamlSyntaxFolds ocaml_analysis_folds(const OcamlDocument *document) {
    return ocaml_lsp_syntax_folds(document_root(document));
}
