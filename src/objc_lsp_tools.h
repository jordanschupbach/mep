#ifndef MEP_OBJC_LSP_TOOLS_H
#define MEP_OBJC_LSP_TOOLS_H

#include "objc_lsp_workspace.h"
#include "objc_lsp_clang_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

Str objc_shell_quote(StrView text);
Str objc_find_tool(const char *override, const char *name);
Str objc_capture(const char *command, int *status);
bool objc_can_format(void);
// filename is the document's absolute path, or empty for an unsaved buffer.
Str objc_format_text(StrView text, StrView filename, Str *error);
// Path may be relative, or empty for an unsaved buffer.
Str objc_format_source(StrView text, StrView path, Str *error);

typedef struct ObjcLintResult {
    Str capture;
    ObjcClangDiagnostics diagnostics;
    bool ran;
} ObjcLintResult;

ObjcLintResult objc_lint_source(const StrView *lines, size_t count, StrView path);
ObjcLintResult objc_lint_lines(const StrList *lines, StrView path);
void objc_lint_result_free(ObjcLintResult *result);
Str objc_run_source(StrView path, uint64_t (*cache_key)(StrView source));

#ifdef __cplusplus
}
#endif
#endif
