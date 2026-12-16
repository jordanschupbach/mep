#ifndef MEP_FORTRAN_LSP_SYMBOLS_H
#define MEP_FORTRAN_LSP_SYMBOLS_H

#include "fortran_lsp_decl.h"
#include "fortran_lsp_name_index.h"

typedef FortranSymbolKind FortranModelSymbolKind;
#define FORTRAN_MODEL_STRING Str

typedef struct FortranModelSymbol {
    FORTRAN_MODEL_STRING name, spelling;
    FortranModelSymbolKind kind;
    int line, col, end_col, scope, unit;
    FORTRAN_MODEL_STRING type;
    uint32_t attrs;
    bool array;
    FortranSymbolLists lists;
    FORTRAN_MODEL_STRING from, detail;
    bool declared, in_common, in_namelist, equivalenced;
    int stmt;
    bool placeholder, constructor;
    FORTRAN_MODEL_STRING extends, target, pass;
    int owner, decl_line, decl_end;
    FORTRAN_MODEL_STRING prefix, result;
} FortranModelSymbol;

#undef FORTRAN_MODEL_STRING

typedef ARRAY(FortranModelSymbol) FortranModelSymbols;

FortranModelSymbol *fortran_model_symbol_append(FortranModelSymbols *symbols);
int fortran_model_add_named_symbol(FortranModelSymbols *symbols, FortranNameIndex *names, int scope,
                                    StrView name, FortranDeclarationSite site);
FortranDeclaredSymbol fortran_model_declaration(const FortranModelSymbol *symbol);
void fortran_model_set_declaration(FortranModelSymbol *symbol, FortranDeclaredSymbol state);
void fortran_model_symbols_free(FortranModelSymbols *symbols);

#endif
