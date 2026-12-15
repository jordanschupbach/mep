#ifndef MEP_TCL_LSP_HELP_H
#define MEP_TCL_LSP_HELP_H

#include "tcl_lsp_vocab_lookup.h"
#include "tcl_lsp_text.h"
#include "tcl_lsp_index.h"
#include "tcl_lsp_workspace.h"

#ifdef __cplusplus
extern "C" {
#endif

void tcl_lsp_help_api(const TclLspApi *api, Str *out);
void tcl_lsp_help_proc(bool method, StrView name, StrView label, StrView doc, StrView path, int line, Str *out);
void tcl_lsp_help_class(StrView name, const StrView *supers, size_t count, StrView doc,
                        StrView path, int line, Str *out);
void tcl_lsp_help_variable(StrView name, bool parameter, bool linked, bool procedure,
                           StrView scope, StrView doc, Str *out);

typedef struct {
    Str label, documentation;
    StrList params;
    int active;
} TclLspSignature;

void tcl_lsp_help_signature_proc(StrView name, StrView label, StrView doc, const StrList *params,
                                 int arg, TclLspSignature *out);
void tcl_lsp_help_signature_api(const TclLspApi *api, StrView source, const TclLspSpan *words,
                                size_t count, int arg, TclLspSignature *out);
void tcl_lsp_help_signature_free(TclLspSignature *signature);

typedef struct {
    StrView source, path;
    const StrView *lines;
    size_t line_count;
    const TclLspScopes *scopes;
    const TclLspVarIndex *variables;
    const TclLspRecords *records;
    const TclLspProcIndex *procs;
    TclLspWorkspace *workspace;
    TclLspWorkspaceLoad load;
} TclLspHelpContext;

bool tcl_lsp_signature(const TclLspHelpContext *context, int offset, TclLspSignature *out);

bool tcl_lsp_hover(const TclLspHelpContext *context, const TclLspSpan *functions, size_t count,
                   int offset, TclLspSpan *range, Str *out);

#ifdef __cplusplus
}
#endif

#endif
