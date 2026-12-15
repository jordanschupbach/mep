#include "lisp_lsp_definition.h"

#include "lisp_lsp_binding.h"
#include "lisp_lsp_library_query.h"
#include "lisp_reader.h"

static LispDocumentDefinition library_definition(const LispReaderTree *tree, int node, StrView path) {
    LispDocumentDefinition out = {0};
    LispLibQuery query = lisp_lib_query(tree, path);
    const LispReaderNode *symbol = &tree->nodes.items[node];
    const LispLibSourcePackage *pkg = lisp_lib_symbol_package(query.view, &query.refs, symbol);
    if (pkg) {
        StrView package = str_view(&pkg->name), name = str_view(&symbol->name);
        LispLibViewDefs defs = lisp_lib_view_defs(query.view, package, name);
        LispLibMethodChoice choice = lisp_lib_choose_method(query.view, &query.refs, tree, package, name, node);
        const LispLibSourceDef *def = choice.method ? choice.method : defs.count ? defs.items[0] : NULL;
        const LispLibIndexedSource *file = def ? lisp_lib_view_def_file(query.view, def) : NULL;
        if (file) {
            out.found = true;
            out.path = str_from(str_view(&file->path));
            out.range = (LispReaderRange){def->line, def->col, def->line, def->end_col};
        }
        strlist_free(&choice.others);
    }
    lisp_lib_query_free(&query);
    return out;
}

LispDocumentDefinition lisp_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView path) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
    LispDocumentDefinition out = {0};
    int node;
    int binding = lisp_scope_binding_at(&index.scopes, &tree, index.bindings.items, lisp_lsp_binding_name_at,
                                        line, col, &node);
    if (node >= 0) {
        StrView pkg = str_view(&tree.nodes.items[node].package);
        bool qualified = pkg.len && !sv_eq_cstr(pkg, "CL") && !sv_eq_cstr(pkg, "COMMON-LISP");
        if (binding < 0 || qualified) out = library_definition(&tree, node, path);
    }
    if (!out.found && binding >= 0) {
        out.found = true;
        out.range = index.bindings.items[binding].range;
    }
    lisp_lsp_binding_index_free(&index);
    lisp_reader_tree_free(&tree);
    return out;
}
