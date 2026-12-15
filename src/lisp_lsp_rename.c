#include "lisp_lsp_rename.h"

#include "lisp_lsp_binding.h"
#include "lisp_lsp_document.h"
#include "lisp_reader.h"

static bool rename_range(const LispBindingIndex *index, const LispReaderTree *tree, int line, int col,
                         LispReaderRange *range) {
    int node;
    int binding = lisp_scope_binding_at(&index->scopes, tree, index->bindings.items, lisp_lsp_binding_name_at,
                                        line, col, &node);
    if (binding < 0 || node < 0) return false;
    const LispBinding *b = &index->bindings.items[binding];
    // Generated structure names and compound function names lack a directly editable definition.
    if (b->kind == LISP_BIND_STRUCT_FN || sv_find_char(str_view(&b->name), '(', 0) != SV_NPOS) return false;
    if (b->kind == LISP_BIND_TYPE_NAME && sv_eq_cstr(str_view(&b->origin), "defstruct")) return false;
    const LispReaderNode *symbol = &tree->nodes.items[node];
    if (sv_eq_cstr(str_view(&symbol->package), "KEYWORD")) return false;
    *range = symbol->range;
    range->col = symbol->name_col;
    return true;
}

static bool valid_replacement(StrView name) {
    if (sv_find_any(name, " \t\n", 0) != SV_NPOS) return false;
    LispReaderTree tree = lisp_reader_read(&name, 1);
    bool valid = false;
    if (!tree.errors.len && tree.top.len == 1) {
        const LispReaderNode *node = &tree.nodes.items[tree.top.items[0]];
        valid = node->kind == LISP_READER_SYMBOL && !node->package.len;
    }
    lisp_reader_tree_free(&tree);
    return valid;
}

LispScopeReferences lisp_lsp_references(const StrView *lines, size_t count, int line, int col) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
    LispScopeReferences refs = lisp_scope_references(&index.scopes, &tree, index.bindings.items,
                                                      lisp_lsp_binding_name_at, line, col);
    lisp_lsp_binding_index_free(&index);
    lisp_reader_tree_free(&tree);
    return refs;
}

LispRenameTarget lisp_lsp_prepare_rename(const StrView *lines, size_t count, int line, int col) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
    LispRenameTarget target = {0};
    target.found = rename_range(&index, &tree, line, col, &target.range);
    if (target.found) target.placeholder = lisp_lsp_source_text(lines, count, target.range);
    lisp_lsp_binding_index_free(&index);
    lisp_reader_tree_free(&tree);
    return target;
}

LispRenameResult lisp_lsp_rename(const StrView *lines, size_t count, int line, int col, StrView new_name) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
    LispRenameResult result = {0};
    LispReaderRange range;
    if (!rename_range(&index, &tree, line, col, &range)) {
        result.error = str_from_cstr("Only local variables and names this file defines can be renamed.");
    } else if (!valid_replacement(new_name)) {
        result.error = str_from_cstr("`");
        str_append(&result.error, new_name);
        str_append_cstr(&result.error, "` does not read as one plain symbol.");
    } else {
        result.references = lisp_scope_references(&index.scopes, &tree, index.bindings.items,
                                                  lisp_lsp_binding_name_at, line, col);
    }
    lisp_lsp_binding_index_free(&index);
    lisp_reader_tree_free(&tree);
    return result;
}

void lisp_lsp_rename_result_free(LispRenameResult *result) {
    array_free(&result->references);
    str_free(&result->error);
}
