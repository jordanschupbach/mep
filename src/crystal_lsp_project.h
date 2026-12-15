#ifndef MEP_CRYSTAL_LSP_PROJECT_H
#define MEP_CRYSTAL_LSP_PROJECT_H

#include "base/array.h"
#include "base/map.h"
#include "crystal_ast_storage.h"
#include "crystal_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView kind, owner, name, signature, doc, ret, superclass, path;
    bool class_method;
    CrystalDiagRange range;
    StrList includes;
} CrystalProjectDefinition;
typedef ARRAY(CrystalProjectDefinition) CrystalProjectDefinitions;

void crystal_lsp_project_free(CrystalProjectDefinitions* definitions);
void crystal_lsp_project_document(CrystalProjectDefinitions* definitions, StrView path, const StrList* lines);

typedef struct {
    CrystalNodeKind kind;
    const void* name;
    const void* child;
    size_t statements;
} CrystalProjectNode;
typedef struct {
    CrystalProjectNode (*read)(const void* node);
    const void* (*statement)(const void* node, size_t index);
    void (*render)(Str* output, const void* node);
} CrystalProjectIncludeOps;
typedef CrystalProjectDefinition (*CrystalProjectDefinitionRead)(const void* context, size_t index);
void crystal_lsp_project_index(CrystalProjectDefinitions* definitions, StrView path, const void* root,
                               const CrystalProjectIncludeOps* includes, size_t count,
                               CrystalProjectDefinitionRead read, const void* context);

#ifdef __cplusplus
}
#endif

#endif
