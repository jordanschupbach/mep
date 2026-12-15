#include "ocaml_lsp_outline.h"

static bool function_value(OcamlOutlineItem item) {
    return item.parameter_count || sv_find(item.type, SV_LIT("->"), 0) != SV_NPOS;
}

static int symbol_kind(OcamlOutlineItem item) {
    // LSP SymbolKind values.
    switch (item.kind) {
    case OCAML_INDEX_VALUE: return function_value(item) ? 12 : 13;
    case OCAML_INDEX_EXTERNAL: return 12;
    case OCAML_INDEX_TYPE:
        if (sv_find_char(item.signature, '{', 0) != SV_NPOS) return 23;
        return sv_find_char(item.signature, '|', 0) != SV_NPOS ? 10 : 26;
    case OCAML_INDEX_CONSTRUCTOR: return 22;
    case OCAML_INDEX_FIELD: return 8;
    case OCAML_INDEX_EXCEPTION: return 24;
    case OCAML_INDEX_MODULE: return 2;
    case OCAML_INDEX_MODULE_TYPE: return 11;
    case OCAML_INDEX_CLASS: return 5;
    case OCAML_INDEX_METHOD: return 6;
    }
    return 13;
}

static StrView symbol_detail(OcamlOutlineItem item) {
    switch (item.kind) {
    case OCAML_INDEX_VALUE:
    case OCAML_INDEX_EXTERNAL:
    case OCAML_INDEX_FIELD:
    case OCAML_INDEX_METHOD: return item.type;
    default: return (StrView){0};
    }
}

static void add_symbols(const OcamlOutlineModel *model, OcamlOutlineRef module, int parent,
                        OcamlOutlineSymbols *out) {
    if (!module) return;
    const size_t count = model->count(module);
    int last_type = -1;
    StrView last_type_name = {0};
    for (size_t i = 0; i < count; ++i) {
        const OcamlOutlineItem item = model->item(module, i);
        OcamlOutlineSymbol symbol = {item.item, symbol_detail(item), symbol_kind(item), parent};
        if ((item.kind == OCAML_INDEX_CONSTRUCTOR || item.kind == OCAML_INDEX_FIELD) &&
            last_type >= 0 && sv_eq(item.owner_type, last_type_name)) symbol.parent = last_type;
        const int index = (int)out->len;
        array_push(out, symbol);
        if (item.kind == OCAML_INDEX_TYPE) {
            last_type = index;
            last_type_name = item.name;
        }
        add_symbols(model, item.members, index, out);
    }
}

OcamlOutlineSymbols ocaml_lsp_outline(const OcamlOutlineModel *model, OcamlOutlineRef module) {
    OcamlOutlineSymbols out = {0};
    add_symbols(model, module, -1, &out);
    return out;
}

OcamlOutlineRef ocaml_lsp_item_at(const OcamlOutlineModel *model, OcamlOutlineRef module, int line, int column) {
    if (!module) return NULL;
    const size_t count = model->count(module);
    for (size_t i = 0; i < count; ++i) {
        const OcamlOutlineItem item = model->item(module, i);
        if (item.line == line && item.column == column) return item.item;
        const OcamlOutlineRef nested = ocaml_lsp_item_at(model, item.members, line, column);
        if (nested) return nested;
    }
    return NULL;
}

OcamlOutlineRef ocaml_lsp_implementation_item(const OcamlOutlineModel *model, OcamlOutlineRef module,
                                              StrView name, OcamlIndexedKind kind) {
    if (!module) return NULL;
    const size_t count = model->count(module);
    for (size_t i = count; i-- > 0;) {
        const OcamlOutlineItem item = model->item(module, i);
        if (sv_eq(item.name, name) &&
            (item.kind == kind || (kind == OCAML_INDEX_VALUE && item.kind == OCAML_INDEX_EXTERNAL))) return item.item;
    }
    for (size_t i = 0; i < count; ++i) {
        const OcamlOutlineItem item = model->item(module, i);
        const OcamlOutlineRef nested = ocaml_lsp_implementation_item(model, item.members, name, kind);
        if (nested) return nested;
    }
    return NULL;
}

int ocaml_lsp_completion_kind(OcamlOutlineItem item) {
    // LSP CompletionItemKind values.
    switch (item.kind) {
    case OCAML_INDEX_VALUE: return function_value(item) ? 3 : 12;
    case OCAML_INDEX_EXTERNAL: return 3;
    case OCAML_INDEX_TYPE: return 22;
    case OCAML_INDEX_CONSTRUCTOR: return 20;
    case OCAML_INDEX_FIELD: return 5;
    case OCAML_INDEX_EXCEPTION: return 23;
    case OCAML_INDEX_MODULE: return 9;
    case OCAML_INDEX_MODULE_TYPE: return 8;
    case OCAML_INDEX_CLASS: return 7;
    case OCAML_INDEX_METHOD: return 2;
    }
    return 1;
}

Str ocaml_lsp_completion_detail(OcamlOutlineItem item) {
    if (item.type.len) return str_from(item.type);
    if (item.kind == OCAML_INDEX_CONSTRUCTOR || item.kind == OCAML_INDEX_FIELD) {
        Str detail = str_from(item.signature);
        str_append_cstr(&detail, " : ");
        str_append(&detail, item.owner_type);
        return detail;
    }
    const size_t newline = sv_find_char(item.signature, '\n', 0);
    if (newline == SV_NPOS) return str_from(item.signature);
    Str detail = str_from(sv_sub(item.signature, 0, newline));
    str_append_cstr(&detail, " ...");
    return detail;
}
