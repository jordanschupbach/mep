#include "nix_lsp_document.h"

NixLspAnalyzed *nix_lsp_analyze(const StrView *lines, size_t count, NixParseOptions options) {
    NixLspAnalyzed *doc = xcalloc(1, sizeof(*doc));
    doc->source = nix_lsp_join_lines(lines, count);
    array_push(&doc->line_starts, 0);
    for (size_t i = 0; i < doc->source.len; ++i) {
        if (doc->source.ptr[i] == '\n') array_push(&doc->line_starts, (int)(i + 1));
    }
    doc->parse = nix_parse(str_view(&doc->source), options);
    doc->index = nix_lsp_resolve(doc->parse->root, (int)doc->source.len);
    return doc;
}

NixLspText nix_lsp_document_text(const NixLspAnalyzed *doc) {
    return (NixLspText){str_view(&doc->source), doc->line_starts.items, doc->line_starts.len};
}

void nix_lsp_document_free(NixLspAnalyzed *doc) {
    if (!doc) return;
    nix_lsp_index_free(doc->index);
    nix_parse_result_free(doc->parse);
    array_free(&doc->line_starts);
    str_free(&doc->source);
    free(doc);
}

NixCheckResult nix_lsp_check(StrView source, NixParseOptions options) {
    NixCheckResult result = {0};
    NixParseResult *parse = nix_parse(source, options);
    if (parse->errors.len) {
        result.parse_error = true;
        result.offset = parse->errors.items[0].nix_offset;
        result.message = str_from(parse->errors.items[0].message);
    } else {
        NixLspIndex *index = nix_lsp_resolve(parse->root, (int)source.len);
        for (size_t i = 0; i < index->undefined.len; ++i) {
            const NixUndefined *undefined = &index->undefined.items[i];
            const NixUse *use = &index->uses.items[undefined->use];
            NixCheckName name = {.offset = undefined->offset};
            if (use->var) name.name = str_from(use->var->name);
            array_push(&result.undefined, name);
        }
        nix_lsp_index_free(index);
    }
    nix_parse_result_free(parse);
    return result;
}

void nix_lsp_check_free(NixCheckResult *result) {
    str_free(&result->message);
    for (size_t i = 0; i < result->undefined.len; ++i) str_free(&result->undefined.items[i].name);
    array_free(&result->undefined);
}
