#include "maxima_lsp_navigation.h"

#include "base/sort.h"
#include "maxima_lsp_position.h"
#include "maxima_lsp_walker.h"

static MxLspWord word_at(const StrView *lines, size_t count, int line, int col) {
    if (line < 0 || (size_t)line >= count) return (MxLspWord){0};
    return mx_lsp_name_at(lines[line], col);
}

MxLspLocation mx_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView directory) {
    MxLspLocation location = {0};
    MxLexResult lex = {0};
    mx_lex(lines, count, NULL, 0, false, false, &lex);
    const MxLexToken *arg = mx_lsp_load_argument_at(lex.tokens.items, lex.tokens.len, line, col);
    const bool is_load = arg != NULL;
    if (arg != NULL) {
        location.path = mx_lsp_existing_load_path(directory, arg->text);
        location.found = location.path.len != 0;
    }
    mx_lex_free(&lex);
    if (is_load) return location;

    const MxLspWord word = word_at(lines, count, line, col);
    if (word.text.len == 0) return location;
    MxLspIndex index;
    mx_lsp_build_index(&index, lines, count);
    const int binding = mx_lsp_resolved_binding_at(&index, line, word.start);
    if (binding >= 0) {
        location.found = true;
        location.range = index.bindings.items[binding].range;
    }
    mx_lsp_index_free(&index);
    return location;
}

static int compare_references(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const MxLspReference *a = left;
    const MxLspReference *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

MxLspReferences mx_lsp_references(const StrView *lines, size_t count, int line, int col) {
    MxLspReferences out = ARRAY_INIT;
    const MxLspWord word = word_at(lines, count, line, col);
    if (word.text.len == 0) return out;

    MxLspIndex index;
    mx_lsp_build_index(&index, lines, count);
    const int binding = mx_lsp_resolved_binding_at(&index, line, word.start);
    if (binding >= 0) {
        const MxLexRange definition = index.bindings.items[binding].range;
        array_push(&out, ((MxLspReference){.range = definition, .is_write = true, .is_definition = true}));
    }
    // A free symbol has references too, even if this document never binds it.
    for (size_t i = 0; i < index.occurrences.len; ++i) {
        const MxLspOccurrence *occ = &index.occurrences.items[i];
        if (binding >= 0 ? occ->binding != binding : occ->binding >= 0 || !sv_eq(occ->name, word.text)) continue;
        array_push(&out, ((MxLspReference){.range = occ->range, .is_write = occ->is_write}));
    }
    mx_lsp_index_free(&index);

    sort_stable(out.items, out.len, sizeof(*out.items), compare_references, NULL);
    size_t unique = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (unique == 0 || compare_references(&out.items[unique - 1], &out.items[i], NULL) != 0)
            out.items[unique++] = out.items[i];
    }
    out.len = unique;
    return out;
}

void mx_lsp_references_free(MxLspReferences *references) { array_free(references); }
