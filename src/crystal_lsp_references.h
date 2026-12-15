#ifndef MEP_CRYSTAL_LSP_REFERENCES_H
#define MEP_CRYSTAL_LSP_REFERENCES_H

#include "base/array.h"
#include "crystal_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CRYSTAL_NAME_CALL, CRYSTAL_NAME_DEFINITION, CRYSTAL_NAME_PATH,
    CRYSTAL_NAME_INSTANCE_VAR, CRYSTAL_NAME_CLASS_VAR
} CrystalNameKind;
typedef struct {
    CrystalDiagRange range;
    bool definition, write;
} CrystalReference;
typedef struct {
    CrystalNameKind kind;
    StrView name, owner;
    CrystalReference reference;
} CrystalNamedReference;

typedef struct {
    CrystalNamedReference name;
    const void* node;
    Str owned_name, owned_owner;
} CrystalNameOccurrence;
typedef ARRAY(CrystalNameOccurrence) CrystalNameOccurrences;

void crystal_lsp_add_name_occurrence(CrystalNameOccurrences* names, CrystalNamedReference name, const void* node);
void crystal_lsp_free_name_occurrences(CrystalNameOccurrences* names);

typedef CrystalNamedReference (*CrystalReferenceRead)(const void* context, size_t index);
typedef void (*CrystalReferenceEmit)(void* context, CrystalReference reference);
void crystal_lsp_document_references(const StrList* lines, int line, int column,
                                     CrystalReferenceEmit emit, void* context);

StrView crystal_lsp_last_segment(StrView path);
void crystal_lsp_named_references(CrystalNamedReference target, size_t count,
                                  CrystalReferenceRead read, CrystalReferenceEmit emit, void* context);

typedef struct { StrView name, kind; } CrystalRenameDefinition;
typedef CrystalRenameDefinition (*CrystalRenameDefinitionRead)(const void* context, size_t index);
bool crystal_lsp_method_kind(StrView kind);
bool crystal_lsp_type_kind(StrView kind);
bool crystal_lsp_prepare_named_rename(CrystalNamedReference target, size_t count,
                                      CrystalRenameDefinitionRead read, const void* context,
                                      CrystalDiagRange* range, StrView* placeholder);
StrView crystal_lsp_ivar_replacement(StrView line, int column, StrView name);

const CrystalNameOccurrence* crystal_lsp_member_definition(const CrystalNameOccurrences* names,
                                                           CrystalNamedReference target);
typedef struct { StrView kind, name, owner, type; } CrystalMemberDefinition;
typedef struct {
    CrystalMemberDefinition (*definition)(const void* context, size_t index);
    bool (*declared_type)(void* context, const void* node, StrView* type);
    StrView (*assigned_type)(void* context, const void* node);
} CrystalMemberTypeOps;
StrView crystal_lsp_ivar_type(const CrystalNameOccurrences* names, size_t definitions, StrView owner,
                             StrView name, const CrystalMemberTypeOps* ops, void* context);

typedef void (*CrystalMemberCompletion)(void* context, StrView label);
void crystal_lsp_member_completions(const CrystalNameOccurrences* names, StrView owner, StrView prefix,
                                    CrystalMemberCompletion emit, void* context);

#ifdef __cplusplus
}
#endif

#endif
