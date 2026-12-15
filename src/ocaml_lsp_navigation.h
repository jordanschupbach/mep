#ifndef MEP_OCAML_LSP_NAVIGATION_H
#define MEP_OCAML_LSP_NAVIGATION_H

#include "ocaml_lsp_target.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlNavigationRange {
    int line, column, end_line, end_column;
} OcamlNavigationRange;

typedef struct OcamlLocation {
    OcamlNavigationRange range;
    Str path;
    bool found;
} OcamlLocation;

typedef struct OcamlReference {
    OcamlNavigationRange range;
    bool definition;
} OcamlReference;

typedef ARRAY(OcamlReference) OcamlReferences;

OcamlLocation ocaml_lsp_locate(const OcamlTargetModel *model, const OcamlResolvedTarget *target,
                               StrView document_path, bool declaration);
OcamlReferences ocaml_lsp_references(const OcamlTargetModel *model, const OcamlResolvedTarget *target);

#ifdef __cplusplus
}
#endif
#endif
