#ifndef MEP_COBOL_LSP_NAV_H
#define MEP_COBOL_LSP_NAV_H

#include "cobol_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CobolLspSpan {
    int line, col, end_line, end_col;
} CobolLspSpan;

typedef struct CobolLspDefinitionRef {
    size_t unit;
    int item;
} CobolLspDefinitionRef;

typedef struct CobolLspDefinitionResult {
    bool found;
    StrView path;
    CobolLspSpan range;
} CobolLspDefinitionResult;

typedef struct CobolLspUse {
    CobolLspSpan range;
    bool definition;
} CobolLspUse;

typedef ARRAY(CobolLspUse) CobolLspUses;

typedef struct CobolLspRenameResult {
    bool found;
    StrView placeholder;
    CobolLspSpan range;
} CobolLspRenameResult;

bool cobol_lsp_call_target(const CobolLspSourceDocument *doc, StrView name, CobolLspDefinitionRef *out);
bool cobol_lsp_resolve_word(const CobolLspSourceDocument *doc, const CobolLspParsedUnit *source,
                           int token, CobolLspDefinitionRef *out);
CobolLspDefinitionResult cobol_lsp_definition(const CobolLspSourceDocument *doc, int line, int col);
CobolLspUses cobol_lsp_references(const CobolLspSourceDocument *doc, int line, int col);
CobolLspRenameResult cobol_lsp_prepare_rename(const CobolLspSourceDocument *doc, int line, int col);
typedef struct CobolLspEdit {
    CobolLspSpan range;
    Str replacement;
} CobolLspEdit;

typedef ARRAY(CobolLspEdit) CobolLspEdits;

/** @brief Edit queries set error on refusal. Replacement text is owned by the edit list. */
CobolLspEdits cobol_lsp_rename(const CobolLspSourceDocument *doc, int line, int col, StrView name, Str *error);
CobolLspEdits cobol_lsp_format(const StrView *lines, size_t count, int first, int last, Str *error);
void cobol_lsp_edits_free(CobolLspEdits *edits);

#ifdef __cplusplus
}
#endif
#endif
