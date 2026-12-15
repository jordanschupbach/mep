#ifndef MEP_OCAML_LSP_INDEX_H
#define MEP_OCAML_LSP_INDEX_H

#include "ocaml_lsp_declaration.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OcamlIndexedKind {
    OCAML_INDEX_VALUE, OCAML_INDEX_EXTERNAL, OCAML_INDEX_TYPE, OCAML_INDEX_CONSTRUCTOR,
    OCAML_INDEX_FIELD, OCAML_INDEX_EXCEPTION, OCAML_INDEX_MODULE, OCAML_INDEX_MODULE_TYPE,
    OCAML_INDEX_CLASS, OCAML_INDEX_METHOD,
} OcamlIndexedKind;

typedef struct OcamlIndexedModule OcamlIndexedModule;

typedef struct OcamlIndexedItem {
    OcamlIndexedKind kind;
    Str name, signature, type, doc, deprecated, owner_type, alias, module_type;
    StrList param_names;
    bool is_deprecated;
    TSPoint start, end, sel_start, sel_end;
    OcamlIndexedModule *members;
} OcamlIndexedItem;

struct OcamlIndexedModule {
    ARRAY(OcamlIndexedItem) items;
    StrList includes, include_types;
    Str doc, name;
    StrView path;  // borrows the root's owned_path
    Str owned_path;
    size_t references;
    bool interface, opaque;
};

OcamlIndexedModule *ocaml_index_node(TSNode container, StrView source, bool interface);
void ocaml_index_set_file(OcamlIndexedModule *module, StrView path, StrView name);
void ocaml_index_retain(OcamlIndexedModule *module);
void ocaml_index_free(OcamlIndexedModule *module);

#ifdef __cplusplus
}
#endif
#endif
