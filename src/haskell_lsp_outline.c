#include "haskell_lsp_outline.h"

#include "haskell_haddock.h"

static const char *const kind_names[] = {
    [HS_DECL_MODULE] = "module",
    [HS_DECL_FUNCTION] = "function",
    [HS_DECL_DATA] = "data",
    [HS_DECL_NEWTYPE] = "newtype",
    [HS_DECL_TYPE] = "type",
    [HS_DECL_FAMILY] = "family",
    [HS_DECL_CLASS] = "class",
    [HS_DECL_METHOD] = "method",
    [HS_DECL_INSTANCE] = "instance",
    [HS_DECL_CONSTRUCTOR] = "constructor",
    [HS_DECL_FIELD] = "field",
    [HS_DECL_PATTERN] = "pattern",
    [HS_DECL_FOREIGN] = "foreign",
};

HaskellOutline haskell_outline(const HaskellDeclTable *table, bool has_module) {
    HaskellOutline out = {0};
    if (table->declarations.len) array_reserve(&out, table->declarations.len);
    for (size_t i = 0; i < table->declarations.len; i++) {
        const HaskellDecl *decl = &table->declarations.items[i];
        int depth = 1;
        if (decl->kind == HS_DECL_MODULE) depth = 0;
        else if (decl->kind == HS_DECL_FIELD) depth = 3;
        else if (decl->kind == HS_DECL_CONSTRUCTOR || decl->container.len) depth = 2;
        if (!has_module && depth > 0) depth--;
        HaskellOutlineEntry entry = {
            .decl = decl, .kind = kind_names[decl->kind], .depth = depth,
            .summary = haskell_haddock_first_sentence(str_view(&decl->doc)),
        };
        array_push(&out, entry);
    }
    return out;
}

void haskell_outline_free(HaskellOutline *outline) {
    for (size_t i = 0; i < outline->len; i++) str_free(&outline->items[i].summary);
    array_free(outline);
}

enum {
    SYMBOL_MODULE = 2, SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_FIELD = 8,
    SYMBOL_INTERFACE = 11, SYMBOL_FUNCTION = 12, SYMBOL_CONSTANT = 14,
    SYMBOL_ENUM_MEMBER = 22, SYMBOL_STRUCT = 23, SYMBOL_TYPE_PARAMETER = 26,
};

static const int symbol_kinds[] = {
    [HS_DECL_MODULE] = SYMBOL_MODULE,
    [HS_DECL_FUNCTION] = SYMBOL_FUNCTION,
    [HS_DECL_DATA] = SYMBOL_STRUCT,
    [HS_DECL_NEWTYPE] = SYMBOL_STRUCT,
    [HS_DECL_TYPE] = SYMBOL_TYPE_PARAMETER,
    [HS_DECL_FAMILY] = SYMBOL_TYPE_PARAMETER,
    [HS_DECL_CLASS] = SYMBOL_INTERFACE,
    [HS_DECL_METHOD] = SYMBOL_METHOD,
    [HS_DECL_INSTANCE] = SYMBOL_CLASS,
    [HS_DECL_CONSTRUCTOR] = SYMBOL_ENUM_MEMBER,
    [HS_DECL_FIELD] = SYMBOL_FIELD,
    [HS_DECL_PATTERN] = SYMBOL_CONSTANT,
    [HS_DECL_FOREIGN] = SYMBOL_FUNCTION,
};

static bool whole_line(HaskellDeclKind kind) {
    return kind == HS_DECL_MODULE || kind == HS_DECL_FUNCTION || kind == HS_DECL_DATA ||
           kind == HS_DECL_NEWTYPE || kind == HS_DECL_CLASS || kind == HS_DECL_INSTANCE ||
           kind == HS_DECL_TYPE;
}

static bool parent_kind(HaskellDeclKind kind) {
    return kind == HS_DECL_DATA || kind == HS_DECL_NEWTYPE || kind == HS_DECL_TYPE ||
           kind == HS_DECL_FAMILY || kind == HS_DECL_CLASS || kind == HS_DECL_INSTANCE;
}

HaskellSymbols haskell_symbols(const HaskellDeclTable *table, const StrView *lines, size_t count) {
    HaskellSymbols out = {0};
    StrMap parents;
    strmap_init(&parents, sizeof(int));
    int module = -1;
    int constructor = -1;
    if (table->declarations.len) array_reserve(&out, table->declarations.len);
    for (size_t i = 0; i < table->declarations.len; i++) {
        const HaskellDecl *decl = &table->declarations.items[i];
        int end_line = decl->end_line > decl->line ? decl->end_line : decl->line;
        int end_col = (size_t)end_line < count ? (int)lines[end_line].len : decl->end_col;
        if (end_line == decl->line && decl->end_col > end_col) end_col = decl->end_col;
        HaskellSymbolEntry entry = {
            .decl = decl, .kind = symbol_kinds[decl->kind],
            .range = {decl->line, whole_line(decl->kind) ? 0 : decl->col, end_line, end_col},
            .selection = {decl->line, decl->col, decl->line, decl->end_col},
            .parent = module,
        };
        if (decl->kind == HS_DECL_MODULE) {
            entry.parent = -1;
            module = (int)i;
            if (count) entry.range = (HaskellSymbolRange){decl->line, 0, (int)count - 1, (int)lines[count - 1].len};
        } else if (decl->kind == HS_DECL_FIELD && constructor >= 0) {
            entry.parent = constructor;
        } else if (decl->container.len) {
            const int *parent = strmap_get(&parents, str_view(&decl->container));
            if (parent) entry.parent = *parent;
        }
        if (parent_kind(decl->kind)) {
            int *parent = strmap_put(&parents, str_view(&decl->name), NULL);
            *parent = (int)i;
        }
        if (decl->kind == HS_DECL_CONSTRUCTOR) constructor = (int)i;
        else if (decl->kind != HS_DECL_FIELD) constructor = -1;
        array_push(&out, entry);
    }
    strmap_free(&parents);
    return out;
}

void haskell_symbols_free(HaskellSymbols *symbols) {
    array_free(symbols);
}
