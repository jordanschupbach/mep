#ifndef MEP_CRYSTAL_LSP_STDLIB_LOOKUP_H
#define MEP_CRYSTAL_LSP_STDLIB_LOOKUP_H

#include "base/str.h"
#include "crystal_lsp_stdlib.h"

#ifdef __cplusplus
extern "C" {
#endif

StrView crystal_lsp_base_type(StrView type);
const CrystalStdType* crystal_std_find_type(StrView name);
const CrystalStdMethod* crystal_std_owner_methods(StrView owner, size_t* count);
const CrystalStdConst* crystal_std_owner_constants(StrView owner, size_t* count);
void crystal_std_method_signature(Str* output, const CrystalStdMethod* method);

typedef struct {
    StrView name, kind, superclass, owner;
    size_t includes;
    bool class_method;
} CrystalAncestorDefinition;
typedef struct {
    CrystalAncestorDefinition (*definition)(const void* context, bool project, size_t index);
    StrView (*included)(const void* context, bool project, size_t definition, size_t index);
    void (*emit)(void* context, StrView type);
} CrystalAncestorOps;
void crystal_lsp_ancestors(StrView type, size_t file_count, size_t project_count,
                           const CrystalAncestorOps* ops, void* context);

typedef struct {
    CrystalAncestorDefinition (*definition)(const void* context, bool project, size_t index);
    StrView (*included)(const void* context, bool project, size_t definition, size_t index);
    void (*user_method)(void* context, bool project, size_t index);
    void (*std_method)(void* context, const CrystalStdMethod* method);
    void (*constructor)(void* context);
} CrystalMemberSearchOps;
void crystal_lsp_members(StrView type, bool class_side, size_t file_count, size_t project_count,
                         const CrystalMemberSearchOps* ops, void* context);

typedef struct {
    StrView name, type;
    bool explicit_receiver, definition, class_side;
} CrystalMethodQuery;
void crystal_lsp_methods_for(CrystalMethodQuery query, size_t file_count, size_t project_count,
                             const CrystalMemberSearchOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
