#ifndef MEP_CRYSTAL_LSP_BINDINGS_H
#define MEP_CRYSTAL_LSP_BINDINGS_H

#include "base/array.h"
#include "base/map.h"
#include "crystal_lsp_references.h"
#include "crystal_lsp_positions.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const StrMap* bindings;
    int parent;
    bool closure;
} CrystalBindingScope;
typedef struct {
    StrView name;
    int line, column;
} CrystalBindingLocal;
typedef CrystalBindingScope (*CrystalBindingScopeRead)(const void* context, int index);
typedef CrystalBindingLocal (*CrystalBindingLocalRead)(const void* context, int index);
typedef void (*CrystalBindingEmit)(void* context, int index);

void crystal_lsp_bind(StrMap* bindings, StrView name, int local);
int crystal_lsp_lookup_binding(int scope, StrView name, CrystalBindingScopeRead read, const void* context);
void crystal_lsp_visible_bindings(int scope, int line, int column, CrystalBindingScopeRead read_scope,
                                  CrystalBindingLocalRead read_local, CrystalBindingEmit emit, void* context);

typedef struct {
    CrystalReference reference;
    int local;
    size_t next;  /* One-based index, or zero at the end. */
} CrystalLocalOccurrence;
typedef ARRAY(CrystalLocalOccurrence) CrystalLocalOccurrences;
typedef struct {
    size_t first, last;
    int reads;
} CrystalLocalOccurrenceChain;

void crystal_lsp_add_local_occurrence(CrystalLocalOccurrences* all, CrystalLocalOccurrenceChain* chain,
                                      int local, CrystalReference reference);
void crystal_lsp_free_local_occurrences(CrystalLocalOccurrences* all);
int crystal_lsp_local_at_range(const CrystalLocalOccurrences* all, CrystalDiagRange range);
void crystal_lsp_local_references(const CrystalLocalOccurrences* all, CrystalLocalOccurrenceChain chain,
                                  CrystalReferenceEmit emit, void* context);

void crystal_lsp_collect_references(const CrystalNamedReference* target, const CrystalNameOccurrences* names,
                                    const CrystalLocalOccurrences* locals, CrystalLocalOccurrenceChain local,
                                    CrystalReferenceEmit emit, void* context);

typedef void (*CrystalRenameEdit)(void* context, CrystalDiagRange range, StrView replacement);
bool crystal_lsp_rename_edits(StrView requested, const CrystalNamedReference* target,
                              const CrystalNameOccurrences* names, const CrystalLocalOccurrences* locals,
                              CrystalLocalOccurrenceChain local, size_t lines, CrystalPositionLine line_at,
                              CrystalRenameEdit emit, void* context);

typedef enum { CRYSTAL_RENAME_OK, CRYSTAL_RENAME_NO_TARGET, CRYSTAL_RENAME_INVALID_NAME } CrystalRenameStatus;
bool crystal_lsp_document_prepare_rename(const StrList* lines, int line, int column,
                                        CrystalRenameEdit emit, void* context);
CrystalRenameStatus crystal_lsp_document_rename(const StrList* lines, int line, int column, StrView requested,
                                                CrystalRenameEdit emit, void* context);
void crystal_lsp_rename_error(Str* error, CrystalRenameStatus status, StrView requested);

#ifdef __cplusplus
}
#endif

#endif
