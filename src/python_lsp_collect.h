#ifndef MEP_PYTHON_LSP_COLLECT_H
#define MEP_PYTHON_LSP_COLLECT_H

#include "python_lsp_bindings.h"
#include "python_lsp_source.h"

#define PY_ATTR_TEXT Str

typedef struct {
    PY_ATTR_TEXT owner_text, name;
    PyPos pos;
} PythonAttributeUse;
typedef ARRAY(PythonAttributeUse) PythonAttributeUses;

void python_collect_bindings(PythonLspSource source, const PyNode *module, PythonScopes *scopes,
                             PythonBindingTable *bindings, PythonAttributeUses *attributes,
                             bool *star_import, bool *dynamic_namespace);
void python_attribute_uses_free(PythonAttributeUses *uses);

#undef PY_ATTR_TEXT
#endif
