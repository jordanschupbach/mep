#include "gap_lsp_document.h"

#include "base/mem.h"
#include "gap_lsp_source.h"

struct GapLspDocument {
    Str text;
    GapNativeParse parse;
    GapBindings bindings;
    GapDocumentOptions options;
    ARRAY(Str) functions;
    GapTokenList function_order;
    StrMap functions_by_name;
};

static void name_function(void *data, int node, StrView name) {
    GapLspDocument *doc = data;
    Str *slot = &doc->functions.items[node];
    if (!slot->ptr) array_push(&doc->function_order, node);
    str_set(slot, name);
}

static void index_function_names(GapLspDocument *doc) {
    for (size_t i = 0; i < doc->function_order.len; i++) {
        int node = doc->function_order.items[i];
        int *slot = strmap_put(&doc->functions_by_name, str_view(&doc->functions.items[node]), NULL);
        *slot = node;
    }
}

GapLspDocument *gap_document_analyze(StrView text, const GapDocumentOptions *options) {
    GapLspDocument *doc = xcalloc(1, sizeof(*doc));
    if (options) doc->options = *options;
    doc->text = str_from(text);
    gap_parse_read(&doc->parse, str_view(&doc->text), false);
    gap_bindings_init(&doc->bindings, doc->parse.cursor.tokens.len);
    array_resize(&doc->functions, doc->parse.tree.nodes.len);
    strmap_init(&doc->functions_by_name, sizeof(int));
    gap_bindings_walk(&doc->bindings, &doc->parse, name_function, doc);
    index_function_names(doc);
    return doc;
}

void gap_document_free(GapLspDocument *doc) {
    if (!doc) return;
    for (size_t i = 0; i < doc->function_order.len; i++) str_free(&doc->functions.items[doc->function_order.items[i]]);
    array_free(&doc->functions);
    array_free(&doc->function_order);
    strmap_free(&doc->functions_by_name);
    gap_bindings_free(&doc->bindings);
    gap_parse_free(&doc->parse);
    str_free(&doc->text);
    free(doc);
}

static int defined_function(const void *context, StrView name) {
    const GapLspDocument *doc = context;
    const int *node = strmap_get(&doc->functions_by_name, name);
    return node ? *node : -1;
}

static StrView function_name(const void *context, int node) {
    const GapLspDocument *doc = context;
    const Str *name = &doc->functions.items[node];
    return name->ptr ? str_view(name) : (StrView){0};
}

static uint32_t offset(const GapLspDocument *doc, int line, int col) {
    const GapScanner *scanner = &doc->parse.cursor.scanner;
    return gap_lsp_offset(scanner, line, col, gap_lsp_line_text(scanner, line).len);
}

void gap_document_diagnostics(const GapLspDocument *doc, GapDiagnosticEmit emit, void *ctx) {
    gap_lsp_diagnostics(&doc->parse, &doc->bindings, doc->options.opaque, doc->options.contains, doc->options.context,
                        emit, ctx);
}

void gap_document_complete(const GapLspDocument *doc, int line, int col,
                           void (*emit)(void *ctx, GapNativeCompletion item), void *ctx) {
    StrView text = gap_lsp_line_text(&doc->parse.cursor.scanner, line);
    gap_lsp_complete(&doc->parse, &doc->bindings, text, line, col, defined_function, doc, emit, ctx);
}

GapNativeHover gap_document_hover(const GapLspDocument *doc, int line, int col) {
    return gap_lsp_hover(&doc->parse, &doc->bindings, offset(doc, line, col), defined_function, function_name, doc);
}

GapNativeSignature gap_document_signature(const GapLspDocument *doc, int line, int col) {
    return gap_lsp_signature_help(&doc->parse, offset(doc, line, col), defined_function, doc);
}

void gap_document_definition(const GapLspDocument *doc, int line, int col, GapRangeEmit emit, void *ctx) {
    gap_lsp_definition(&doc->parse, &doc->bindings, offset(doc, line, col), emit, ctx);
}

void gap_document_references(const GapLspDocument *doc, int line, int col, GapReferenceEmit emit, void *ctx) {
    gap_lsp_references(&doc->parse, &doc->bindings, offset(doc, line, col), emit, ctx);
}

GapNativeRenameTarget gap_document_prepare_rename(const GapLspDocument *doc, int line, int col) {
    return gap_lsp_prepare_rename(&doc->parse, &doc->bindings, offset(doc, line, col));
}

bool gap_document_rename(const GapLspDocument *doc, int line, int col, StrView name,
                         GapRangeEmit emit, void *ctx, Str *error) {
    return gap_lsp_rename(&doc->parse, &doc->bindings, offset(doc, line, col), name, emit, ctx, error);
}

void gap_document_symbols(const GapLspDocument *doc, void (*emit)(void *ctx, GapNativeSymbol symbol), void *ctx) {
    gap_lsp_symbols(&doc->parse, emit, ctx);
}

void gap_document_folds(const GapLspDocument *doc, void (*emit)(void *ctx, GapNativeFold fold), void *ctx) {
    gap_lsp_folds(&doc->parse, emit, ctx);
}

bool gap_document_format(const GapLspDocument *doc, GapLspFormatEdit *edit, Str *error) {
    const GapScanner *scanner = &doc->parse.cursor.scanner;
    size_t count = scanner->line_starts.len;
    StrView *lines = xcalloc(count, sizeof(*lines));
    for (size_t i = 0; i < count; i++) lines[i] = gap_lsp_line_text(scanner, (int)i);
    bool changed = gap_lsp_format_edit(lines, count, edit, error);
    free(lines);
    return changed;
}
