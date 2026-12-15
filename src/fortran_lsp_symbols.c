#include "fortran_lsp_symbols.h"

FortranModelSymbol *fortran_model_symbol_append(FortranModelSymbols *symbols) {
    FortranModelSymbol record = {
        .scope = -1, .unit = -1, .stmt = -1, .owner = -1, .decl_line = -1, .decl_end = -1,
        .kind = FORTRAN_SYMBOL_VARIABLE,
    };
    array_push(symbols, record);
    return &array_last(symbols);
}

int fortran_model_add_named_symbol(FortranModelSymbols *symbols, FortranNameIndex *names, int scope,
                                    StrView name, FortranDeclarationSite site) {
    int id = fortran_name_index_get(names, name);
    FortranModelSymbol *symbol;
    if (id < 0) {
        id = (int)symbols->len;
        symbol = fortran_model_symbol_append(symbols);
        symbol->name = str_from(name);
        symbol->scope = scope;
        fortran_name_index_put(names, name, id);
    } else {
        symbol = &symbols->items[id];
        if (!fortran_declaration_replaces(symbol->placeholder, site.placeholder)) return id;
    }
    str_set(&symbol->spelling, site.spelling);
    symbol->kind = site.kind;
    symbol->line = site.start.line;
    symbol->col = site.start.col;
    symbol->end_col = site.end_col;
    symbol->stmt = site.stmt;
    symbol->placeholder = site.placeholder;
    return id;
}

FortranDeclaredSymbol fortran_model_declaration(const FortranModelSymbol *s) {
    return (FortranDeclaredSymbol){s->kind, s->attrs, s->stmt, s->decl_line, s->decl_end,
                                    s->array, s->declared, s->in_common};
}

void fortran_model_set_declaration(FortranModelSymbol *s, FortranDeclaredSymbol state) {
    s->kind = state.kind;
    s->attrs = state.attrs;
    s->stmt = state.stmt;
    s->decl_line = state.decl_line;
    s->decl_end = state.decl_end;
    s->array = state.array;
    s->declared = state.declared;
    s->in_common = state.in_common;
}

void fortran_model_symbols_free(FortranModelSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; i++) {
        FortranModelSymbol *s = &symbols->items[i];
        str_free(&s->name);
        str_free(&s->spelling);
        str_free(&s->type);
        fortran_symbol_lists_free(&s->lists);
        str_free(&s->from);
        str_free(&s->detail);
        str_free(&s->extends);
        str_free(&s->target);
        str_free(&s->pass);
        str_free(&s->prefix);
        str_free(&s->result);
    }
    array_free(symbols);
}
