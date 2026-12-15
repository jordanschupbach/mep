#ifndef MEP_C_LSP_TYPES_H
#define MEP_C_LSP_TYPES_H

#include "base/map.h"
#include "c_ast_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspTypes {
    StrMap tags;
    StrMap aliases;
} CLspTypes;

typedef void (*CLspVisitEnumerator)(void *context, const CNode *enumeration, const CNode *enumerator);

// The index borrows node and type pointers from the analyzed translation units.
void c_lsp_types_init(CLspTypes *types);
void c_lsp_types_free(CLspTypes *types);
void c_lsp_register_tags(CLspTypes *types, const CNode *declaration,
                         void *context, CLspVisitEnumerator visit);
const CNode *c_lsp_find_tag(const CLspTypes *types, StrView tag);
const CNode *c_lsp_find_record(const CLspTypes *types, const CType *type);
const CNode *c_lsp_find_field(const CNode *record, StrView name);
void c_lsp_register_typedef(CLspTypes *types, const CNode *declarator, bool overwrite);
bool c_lsp_has_typedef(const CLspTypes *types, StrView name);
// Initialize out to a resolved copy. It must be empty and distinct from input.
void c_lsp_resolve_typedef(const CLspTypes *types, const CType *input, CType *out);

#ifdef __cplusplus
}
#endif
#endif
