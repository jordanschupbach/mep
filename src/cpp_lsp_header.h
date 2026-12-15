#ifndef MEP_CPP_LSP_HEADER_H
#define MEP_CPP_LSP_HEADER_H

#include "cpp_frontend.h"
#include "cpp_lsp_symbol_kind.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppHeaderSymbol {
    Str name, qualified, detail, doc, type_base, alias_target;
    StrList bases;
    CppSymbolKind kind;
    CppPos pos;
    int end_col;
    bool function_like_macro;
} CppHeaderSymbol;

typedef struct CppLspHeader {
    ARRAY(CppHeaderSymbol) symbols;
    StrList includes;
} CppLspHeader;

CppLspHeader *cpp_lsp_parse_header(const StrList *lines, const CppFrontendOptions *options);
void cpp_lsp_free_header(CppLspHeader *header);

#ifdef __cplusplus
}
#endif
#endif
