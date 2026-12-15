#ifndef MEP_FORTRAN_LSP_SYMBOLS_H
#define MEP_FORTRAN_LSP_SYMBOLS_H

#include "fortran_lsp_decl.h"
#include "fortran_lsp_name_index.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
enum class FortranModelSymbolKind : int {
    Variable = FORTRAN_SYMBOL_VARIABLE, Parameter = FORTRAN_SYMBOL_PARAMETER, Dummy = FORTRAN_SYMBOL_DUMMY,
    Result = FORTRAN_SYMBOL_RESULT, Function = FORTRAN_SYMBOL_FUNCTION, Subroutine = FORTRAN_SYMBOL_SUBROUTINE,
    Module = FORTRAN_SYMBOL_MODULE, Type = FORTRAN_SYMBOL_TYPE, Interface = FORTRAN_SYMBOL_INTERFACE,
    Namelist = FORTRAN_SYMBOL_NAMELIST, Common = FORTRAN_SYMBOL_COMMON, Use = FORTRAN_SYMBOL_USE,
    Associate = FORTRAN_SYMBOL_ASSOCIATE, Component = FORTRAN_SYMBOL_COMPONENT, Binding = FORTRAN_SYMBOL_BINDING,
    Program = FORTRAN_SYMBOL_PROGRAM, Entry = FORTRAN_SYMBOL_ENTRY,
};
#define FORTRAN_MODEL_STRING mep_cxx::StrField
extern "C" {
#else
typedef FortranSymbolKind FortranModelSymbolKind;
#define FORTRAN_MODEL_STRING Str
#endif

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

#ifdef __cplusplus
}
#endif
#endif
