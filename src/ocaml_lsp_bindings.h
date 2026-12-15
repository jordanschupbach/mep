#ifndef MEP_OCAML_LSP_BINDINGS_H
#define MEP_OCAML_LSP_BINDINGS_H

#include "ocaml_lsp_declaration.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlLocalBinding {
    TSNode node;
    StrView name;
    Str display;
    StrList parameters;
    uint32_t start, end;
    bool top_level, let_in, label_pun;
    int references;
} OcamlLocalBinding;

typedef struct OcamlLocalReference {
    TSNode node;
    StrView name;
    int binding;
    bool label_pun, field_pun;
} OcamlLocalReference;

typedef struct OcamlQualifiedReference {
    TSNode node;
    StrView name;
    StrList path;
} OcamlQualifiedReference;

typedef struct OcamlLocalOpen {
    StrList path;
    uint32_t at, start, end;
} OcamlLocalOpen;

typedef struct OcamlLocalAnalysis {
    ARRAY(OcamlLocalBinding) bindings;
    ARRAY(OcamlLocalReference) refs;
    ARRAY(OcamlQualifiedReference) qualified_refs;
    ARRAY(OcamlLocalOpen) opens;
} OcamlLocalAnalysis;

// Nodes and name views borrow the tree and source.
OcamlLocalAnalysis ocaml_lsp_local_analysis(TSNode root, StrView source);
const OcamlLocalBinding *ocaml_lsp_binding_at(const OcamlLocalAnalysis *analysis, StrView name, uint32_t byte);
void ocaml_lsp_local_analysis_free(OcamlLocalAnalysis *analysis);

#ifdef __cplusplus
}
#endif
#endif
