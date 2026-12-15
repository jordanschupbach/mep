#ifndef MEP_OCAML_LSP_TARGET_H
#define MEP_OCAML_LSP_TARGET_H

#include "ocaml_lsp_bindings.h"
#include "ocaml_lsp_outline.h"
#include "ocaml_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OcamlTargetKind {
    OCAML_TARGET_NONE, OCAML_TARGET_VALUE, OCAML_TARGET_MODULE, OCAML_TARGET_MODULE_TYPE, OCAML_TARGET_TYPE,
    OCAML_TARGET_CONSTRUCTOR, OCAML_TARGET_FIELD, OCAML_TARGET_CLASS, OCAML_TARGET_METHOD, OCAML_TARGET_LABEL,
} OcamlTargetKind;

typedef struct OcamlCursorTarget {
    TSNode node;
    StrView name;
    OcamlTargetKind kind;
    bool module_definition, qualified;
    StrList path;
    const OcamlLocalBinding *binding;
} OcamlCursorTarget;

// name and binding borrow the document. Free path with strlist_free.
OcamlCursorTarget ocaml_lsp_cursor_target(TSNode root, StrView source, uint32_t cursor,
                                         const OcamlLocalAnalysis *locals);

typedef struct OcamlResolvedTarget {
    TSNode node;
    StrView name;
    Str module_name, qualifier;
    const OcamlLocalBinding *binding;
    OcamlFoundItem found;
    OcamlModuleRef module, module_item_owner;
    OcamlItemRef module_item;
    bool module_definition;
} OcamlResolvedTarget;

typedef struct OcamlTargetModel {
    const OcamlResolveScope *scope;
    const OcamlOutlineModel *outline;
    OcamlOutlineItem (*describe)(OcamlItemRef item);
    OcamlResolveItem (*resolve_item)(OcamlItemRef item);
    StrView (*parameter)(OcamlItemRef item, size_t index);
    OcamlModuleRef (*load_file)(void *context, StrView path);
    OcamlModuleRef twin;
} OcamlTargetModel;

OcamlResolvedTarget ocaml_lsp_resolved_target(TSNode root, StrView source, uint32_t byte,
                                              const OcamlTargetModel *model);
void ocaml_lsp_resolved_target_free(OcamlResolvedTarget *target);
Str ocaml_lsp_target_markdown(const OcamlTargetModel *model, const OcamlResolvedTarget *target);
Str ocaml_lsp_named_documentation(const OcamlTargetModel *model, StrView name, uint32_t byte);

#ifdef __cplusplus
}
#endif
#endif
