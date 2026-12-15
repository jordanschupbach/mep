#ifndef MEP_PASCAL_LSP_QUERY_H
#define MEP_PASCAL_LSP_QUERY_H

#include "pascal_lsp_workspace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PascalRenameTarget {
    PascalLspRange range;
    StrView placeholder;
    bool found;
} PascalRenameTarget;

typedef enum PascalDiagnosticSeverity {
    PASCAL_DIAGNOSTIC_ERROR = 1,
    PASCAL_DIAGNOSTIC_WARNING,
    PASCAL_DIAGNOSTIC_INFORMATION,
    PASCAL_DIAGNOSTIC_HINT,
} PascalDiagnosticSeverity;

Str pascal_lsp_documentation(const PascalWorkspace *workspace, const PascalLspDocument *doc, StrView name);
PascalNativeCompletions pascal_lsp_completions(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                               int line, int col, PascalCompletionCursor *cursor);
void pascal_lsp_hover(const PascalWorkspace *workspace, const PascalLspDocument *doc, int line, int col,
                      PascalNativeHover *hover);
PascalNativeSignature pascal_lsp_signature(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                            int line, int col);
PascalNavigationLocations pascal_lsp_definition(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                                  int line, int col);
PascalNavigationReferences pascal_lsp_references(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                                   int line, int col);
void pascal_lsp_prepare_rename(const PascalWorkspace *workspace, const PascalLspDocument *doc, int line, int col,
                                PascalRenameTarget *target);
PascalFormatEdits pascal_lsp_rename(const PascalWorkspace *workspace, const PascalLspDocument *doc,
                                    int line, int col, StrView name, Str *error);
StrView pascal_lsp_location_path(const PascalLspDocument *doc, const PascalNavigationLocation *location);
Str pascal_lsp_format_diagnostic(StrView path, const PascalLspRange *range, PascalDiagnosticSeverity severity,
                                  StrView message, StrView code);
bool pascal_lsp_diagnostic_fails(PascalDiagnosticSeverity severity);

#ifdef __cplusplus
}
#endif
#endif
