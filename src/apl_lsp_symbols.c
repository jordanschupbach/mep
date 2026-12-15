#include "apl_lsp_symbols.h"

#include "base/mem.h"

static AplOutlineKind symbol_kind(AplDefinitionKind kind) {
    switch (kind) {
    case APL_DEF_TRADFN:
    case APL_DEF_DFN: return APL_OUTLINE_FUNCTION;
    case APL_DEF_TRADOP:
    case APL_DEF_DOP: return APL_OUTLINE_OPERATOR;
    case APL_DEF_NAMESPACE: return APL_OUTLINE_NAMESPACE;
    case APL_DEF_CLASS: return APL_OUTLINE_CLASS;
    default: return APL_OUTLINE_VARIABLE;
    }
}

AplOutline apl_lsp_outline(const AplResolveDocument *doc) {
    AplOutline out = {0};
    if (!doc->count) return out;
    int *indices = xmalloc(xmul(doc->count, sizeof(*indices)));
    for (size_t i = 0; i < doc->count; i++) {
        const AplResolveDefinition *def = &doc->definitions[i];
        indices[i] = -1;
        if (def->kind == APL_DEF_LABEL) continue;
        AplOutlineEntry entry = {
            .definition = i,
            .kind = symbol_kind(def->kind),
            .name = def->name,
            .detail = def->kind == APL_DEF_VARIABLE ? (StrView){0} : def->header,
            .parent = def->parent >= 0 && (size_t)def->parent < i ? indices[def->parent] : -1,
        };
        indices[i] = (int)out.len;
        array_push(&out, entry);
    }
    free(indices);
    return out;
}

void apl_lsp_outline_free(AplOutline *outline) {
    array_free(outline);
}
