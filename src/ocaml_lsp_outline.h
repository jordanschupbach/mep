#ifndef MEP_OCAML_LSP_OUTLINE_H
#define MEP_OCAML_LSP_OUTLINE_H

#include "ocaml_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef const void *OcamlOutlineRef;

typedef struct OcamlOutlineItem {
    OcamlOutlineRef item, members;
    OcamlIndexedKind kind;
    StrView name, signature, type, owner_type, documentation;
    size_t parameter_count;
    int line, column, end_line, end_column;
} OcamlOutlineItem;

// Borrows the existing model for the duration of the query.
typedef struct OcamlOutlineModel {
    size_t (*count)(OcamlOutlineRef module);
    OcamlOutlineItem (*item)(OcamlOutlineRef module, size_t index);
} OcamlOutlineModel;

typedef struct OcamlOutlineSymbol {
    OcamlOutlineRef item;
    StrView detail;
    int kind, parent;
} OcamlOutlineSymbol;

typedef ARRAY(OcamlOutlineSymbol) OcamlOutlineSymbols;

OcamlOutlineSymbols ocaml_lsp_outline(const OcamlOutlineModel *model, OcamlOutlineRef module);
OcamlOutlineRef ocaml_lsp_item_at(const OcamlOutlineModel *model, OcamlOutlineRef module, int line, int column);
OcamlOutlineRef ocaml_lsp_implementation_item(const OcamlOutlineModel *model, OcamlOutlineRef module,
                                              StrView name, OcamlIndexedKind kind);
int ocaml_lsp_completion_kind(OcamlOutlineItem item);
Str ocaml_lsp_completion_detail(OcamlOutlineItem item);

#ifdef __cplusplus
}
#endif
#endif
