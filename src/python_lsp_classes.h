#ifndef MEP_PYTHON_LSP_CLASSES_H
#define MEP_PYTHON_LSP_CLASSES_H

#include "python_lsp_bindings.h"
#include "python_lsp_source.h"

#ifdef __cplusplus
#define PY_CLASS_TEXT mep_cxx::StrField
extern "C" {
#else
#define PY_CLASS_TEXT Str
#endif

typedef struct {
    PY_CLASS_TEXT name, detail, doc;
    PyPos pos;
    int kind;
} PythonClassMember;
typedef ARRAY(PythonClassMember) PythonClassMembers;

typedef struct {
    const PyNode *node;
    PY_CLASS_TEXT name;
    StrList bases;
    PythonClassMembers members;
    int scope;
} PythonClass;
typedef ARRAY(PythonClass) PythonClasses;

typedef ARRAY(const PythonClassMember *) PythonInheritedMembers;

PythonClasses python_lsp_classes(PythonLspSource source, const PythonScopes *scopes,
                                 const PythonBindingTable *bindings, const PyNode *module);
void python_lsp_classes_free(PythonClasses *classes);
const PythonClass *python_class_named(const PythonClasses *classes, StrView name);
const PythonClass *python_class_enclosing(const PythonClasses *classes, const PythonScopes *scopes, int index);
PythonInheritedMembers python_class_members(const PythonClasses *classes, const PythonClass *info);
void python_inherited_members_free(PythonInheritedMembers *members);

#ifdef __cplusplus
}
#endif
#undef PY_CLASS_TEXT
#endif
