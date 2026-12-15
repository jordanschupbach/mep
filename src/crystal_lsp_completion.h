#ifndef MEP_CRYSTAL_LSP_COMPLETION_H
#define MEP_CRYSTAL_LSP_COMPLETION_H

#include "base/map.h"
#include "crystal_lsp_project.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView label, detail, documentation, sort_prefix;
    int kind;
} CrystalCompletionCandidate;
typedef void (*CrystalCompletionEmit)(void* context, CrystalCompletionCandidate candidate,
                                       StrView sort_text, int start, int end);
void crystal_lsp_document_completion(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalCompletionEmit emit, void* context);
typedef struct {
    StrView prefix;
    StrMap seen;
    Str sort_text;
    int start, end;
    CrystalCompletionEmit emit;
    void* context;
} CrystalCompletion;

void crystal_completion_init(CrystalCompletion* completion, StrView prefix, int start, int end,
                             CrystalCompletionEmit emit, void* context);
void crystal_completion_free(CrystalCompletion* completion);
void crystal_completion_add(CrystalCompletion* completion, CrystalCompletionCandidate candidate);
void crystal_completion_add_std_types(CrystalCompletion* completion);
void crystal_completion_add_std_namespace(CrystalCompletion* completion, StrView container);
void crystal_completion_add_keywords(CrystalCompletion* completion);
int crystal_completion_kind(StrView kind);

typedef enum { CRYSTAL_COMPLETE_PLAIN, CRYSTAL_COMPLETE_RECEIVER, CRYSTAL_COMPLETE_NAMESPACE } CrystalCompletionMode;
typedef struct { StrView name, kind, owner, signature, doc; } CrystalCompletionDefinition;
typedef CrystalCompletionDefinition (*CrystalCompletionRead)(const void* context, size_t index);
void crystal_completion_add_definitions(CrystalCompletion* completion, CrystalCompletionMode mode, StrView container,
                                        size_t file_count, CrystalCompletionRead read, const void* context,
                                        const CrystalProjectDefinitions* project);
void crystal_completion_add_std_methods(CrystalCompletion* completion, bool receiver);
StrView crystal_completion_namespace(StrView line, int separator);

typedef struct {
    CrystalCompletionRead definition;
    bool (*receiver)(void* context, CrystalCompletion* completion, StrView expression);
    void (*member_variables)(void* context);
    void (*lexical)(void* context, CrystalCompletion* completion);
} CrystalCompletionOps;
void crystal_completion_collect(CrystalCompletion* completion, StrView line, char before, int separator,
                                size_t file_count, const CrystalProjectDefinitions* project,
                                const CrystalCompletionOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
