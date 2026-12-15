#include "octave_lsp_document.h"

#include "base/mem.h"

const OctaveParseResult *octave_lsp_document_tree(const OctaveLspNativeDocument *doc) {
    return doc->syntax.has_repair ? &doc->syntax.repaired : &doc->syntax.original;
}

void octave_lsp_document_build(const StrView *lines, size_t count, StrView path, OctaveLspNativeDocument *doc) {
    *doc = (OctaveLspNativeDocument){0};
    octave_lsp_uri_to_path(path, &doc->path);
    doc->line_views = xcalloc(count, sizeof(*doc->line_views));
    for (size_t i = 0; i < count; ++i) {
        strlist_push(&doc->lines, lines[i]);
        doc->line_views[i] = str_view(&doc->lines.items[i]);
    }
    octave_lsp_syntax_build(doc->line_views, count, path, &doc->syntax);
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    octave_lsp_scopes_build(&tree->nodes, &tree->tokens, tree->root, &doc->analysis);
}

void octave_lsp_document_free(OctaveLspNativeDocument *doc) {
    octave_lsp_scopes_free(&doc->analysis);
    octave_lsp_syntax_free(&doc->syntax);
    free(doc->line_views);
    strlist_free(&doc->lines);
    str_free(&doc->path);
}

void octave_lsp_document_outline_input(const OctaveLspNativeDocument *doc, OctaveLspOutlineInput *input) {
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    *input = (OctaveLspOutlineInput){
        .nodes = &tree->nodes, .tokens = &tree->tokens, .analysis = &doc->analysis,
        .line_starts = doc->syntax.line_start.items, .line_count = doc->syntax.line_start.len, .root = tree->root,
    };
}

void octave_lsp_document_build_text(StrView text, StrView path, OctaveLspNativeDocument *doc) {
    ARRAY(StrView) lines = {0};
    if (!text.ptr) text = SV_LIT("");
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (sv_ends_with(line, SV_LIT("\r"))) --line.len;
        array_push(&lines, line);
    }
    octave_lsp_document_build(lines.items, lines.len, path, doc);
    array_free(&lines);
}

void octave_lsp_document_diagnostics(const OctaveLspNativeDocument *doc, OctaveLspDiagnosticsList *out) {
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    const OctaveParseResult *original = &doc->syntax.original;
    const OctaveLspDiagnosticInput input = {
        .source = str_view(&doc->syntax.text), .lines = doc->line_views, .line_count = doc->lines.len,
        .line_starts = doc->syntax.line_start.items, .line_start_count = doc->syntax.line_start.len,
        .error = str_view(&original->error), .error_line = original->error_line,
        .error_col = original->error_col, .error_tok = original->error_tok,
        .original_tokens = &original->tokens, .tokens = &tree->tokens, .nodes = &tree->nodes, .analysis = &doc->analysis,
    };
    octave_lsp_diagnostics(&input, out);
}
