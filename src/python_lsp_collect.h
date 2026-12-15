#ifndef MEP_PYTHON_LSP_COLLECT_H
#define MEP_PYTHON_LSP_COLLECT_H

#include "python_lsp_bindings.h"
#include "python_lsp_source.h"

#ifdef __cplusplus
#define PY_ATTR_TEXT mep_cxx::StrField
extern "C" {
#else
#define PY_ATTR_TEXT Str
#endif

typedef struct {
    PY_ATTR_TEXT owner_text, name;
    PyPos pos;
} PythonAttributeUse;
typedef ARRAY(PythonAttributeUse) PythonAttributeUses;

void python_collect_bindings(PythonLspSource source, const PyNode *module, PythonScopes *scopes,
                             PythonBindingTable *bindings, PythonAttributeUses *attributes,
                             bool *star_import, bool *dynamic_namespace);
void python_attribute_uses_free(PythonAttributeUses *uses);

#ifdef __cplusplus
}
#endif
#undef PY_ATTR_TEXT
#endif
