#ifndef MEP_OCAML_LSP_RESOLVE_H
#define MEP_OCAML_LSP_RESOLVE_H

#include "base/array.h"
#include "base/str.h"
#include "ocaml_lsp_bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef const void *OcamlModuleRef;
typedef const void *OcamlItemRef;

typedef struct OcamlResolveItem {
    OcamlItemRef item;
    unsigned kind;
    StrView name, alias, module_type, deprecation;
    bool deprecated;
} OcamlResolveItem;

typedef struct OcamlResolveModule {
    StrView name, path, documentation;
    size_t items, includes, include_types;
    bool has_path, opaque, interface;
} OcamlResolveModule;

// References and string views returned by this interface live through one query.
typedef struct OcamlResolveScope {
    void *context;
    OcamlModuleRef local;
    OcamlResolveModule (*module)(OcamlModuleRef module);
    OcamlResolveItem (*item)(OcamlModuleRef module, size_t index);
    OcamlModuleRef (*members)(void *context, OcamlItemRef item);
    StrView (*include)(OcamlModuleRef module, size_t index, bool type);
    OcamlModuleRef (*load)(void *context, StrView name);
    OcamlModuleRef (*stdlib)(void *context);
    OcamlModuleRef (*fallback)(void *context, StrView name);
    unsigned module_kind, module_type_kind;
    const OcamlLocalAnalysis *locals;
} OcamlResolveScope;

typedef struct OcamlFoundItem {
    OcamlResolveItem item;
    OcamlModuleRef module;
} OcamlFoundItem;

typedef ARRAY(OcamlFoundItem) OcamlFoundItems;

OcamlModuleRef ocaml_resolve_path(const OcamlResolveScope *scope, const StrView *path, size_t count, int depth);
OcamlModuleRef ocaml_resolve_members(const OcamlResolveScope *scope, OcamlResolveItem item,
                                      OcamlModuleRef owner, int depth);
OcamlFoundItem ocaml_resolve_find(const OcamlResolveScope *scope, OcamlModuleRef module, StrView name,
                                    uint32_t kinds, int depth);
OcamlFoundItems ocaml_resolve_items(const OcamlResolveScope *scope, OcamlModuleRef module, int depth);

typedef ARRAY(OcamlModuleRef) OcamlOpenModules;

OcamlOpenModules ocaml_resolve_opens(const OcamlResolveScope *scope, uint32_t byte, bool stdlib);
OcamlModuleRef ocaml_resolve_at(const OcamlResolveScope *scope, const StrView *path, size_t count, uint32_t byte);
OcamlFoundItem ocaml_resolve_visible_module(const OcamlResolveScope *scope, StrView name, uint32_t byte);
OcamlFoundItem ocaml_resolve_unqualified(const OcamlResolveScope *scope, StrView name, uint32_t kinds,
                                        uint32_t byte, bool include_local);

#ifdef __cplusplus
}
#endif
#endif
