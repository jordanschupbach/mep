#ifndef MEP_TCL_LSP_WORKSPACE_H
#define MEP_TCL_LSP_WORKSPACE_H

#include "base/str.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclLspWorkspace TclLspWorkspace;
typedef void *(*TclLspWorkspaceLoad)(StrView path, const StrList *lines);
typedef void (*TclLspWorkspaceDrop)(void *payload);

TclLspWorkspace *tcl_lsp_workspace_new(TclLspWorkspaceDrop drop);
void tcl_lsp_workspace_free(TclLspWorkspace *workspace);
void tcl_lsp_workspace_set_paths(TclLspWorkspace *workspace, const StrView *paths, size_t count);
const void *tcl_lsp_workspace_file(TclLspWorkspace *workspace, StrView path, TclLspWorkspaceLoad load);
void tcl_lsp_workspace_list(const StrView *dirs, size_t count, StrList *out);
void tcl_lsp_workspace_search(const TclLspWorkspace *workspace, StrView path, const StrView *lines,
                              size_t count, StrList *out);

typedef struct {
    Str klass, qname, written, params_label, doc, path;
    StrList params;
    bool method;
    int line;
} TclWorkspaceProc;

typedef struct {
    Str qname, doc, path;
    StrList supers;
    int line;
} TclWorkspaceClass;

typedef struct TclWorkspaceDefs TclWorkspaceDefs;
typedef ARRAY(const TclWorkspaceProc *) TclWorkspaceMethods;

TclWorkspaceDefs *tcl_workspace_defs_new(void);
void tcl_workspace_defs_free(void *defs);
void tcl_workspace_add_proc(TclWorkspaceDefs *defs, bool method, StrView klass, StrView qname,
                            StrView written, StrView label, const StrList *params,
                            StrView doc, StrView path, int line);
void tcl_workspace_add_class(TclWorkspaceDefs *defs, StrView qname, StrView ns,
                             const StrList *supers, StrView doc, StrView path, int line);
const TclWorkspaceProc *tcl_workspace_find_proc(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                const StrView *files, size_t count, StrView name, StrView ns);
const TclWorkspaceClass *tcl_workspace_find_class(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                  const StrView *files, size_t count, StrView name, StrView ns);
const TclWorkspaceProc *tcl_workspace_find_method(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                                  const StrView *files, size_t count, StrView klass,
                                                  StrView method, StrView ns);
void tcl_workspace_find_methods(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                const StrView *files, size_t count, StrView method, TclWorkspaceMethods *out);
void tcl_workspace_class_methods(TclLspWorkspace *workspace, TclLspWorkspaceLoad load,
                                 const StrView *files, size_t count, StrView klass, StrList *out);

#ifdef __cplusplus
}
#endif

#endif
