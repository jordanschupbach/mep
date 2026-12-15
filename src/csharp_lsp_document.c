#include "csharp_lsp_document.h"

void cs_lsp_analyze_tree(const CsParsedTree* tree, CsLspBindings* bindings, CsLspSourceRows* declarations) {
    if (bindings) cs_lsp_bind(&cs_lsp_binding_syntax, bindings, tree->root);
    if (declarations) {
        const CsGreenText text = {tree->source.text, tree->source.length};
        cs_lsp_source_index(&cs_lsp_symbol_ops, &cs_lsp_source_index_ops, text, &tree->source.index,
                             tree->root, declarations);
    }
}
