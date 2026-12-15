#ifndef MEP_TCL_LSP_INDEX_H
#define MEP_TCL_LSP_INDEX_H

#include "tcl_lsp_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclLspVarSite {
#ifdef __cplusplus
    int start = 0, end = 0;
    bool def = false;
#else
    int start, end;
    bool def;
#endif
} TclLspVarSite;

typedef ARRAY(TclLspVarSite) TclLspVarSites;

typedef struct TclLspVarIndex TclLspVarIndex;

TclLspVarIndex *tcl_lsp_var_index_new(void);
void tcl_lsp_var_index_free(TclLspVarIndex *index);
typedef struct TclLspVariable {
    TclLspVarSites sites;
    bool param, linked, read, other_def;
    int link_scope;
} TclLspVariable;

void tcl_lsp_var_read(TclLspVarIndex *index, int scope, StrView raw, int start, int end);
void tcl_lsp_var_write(TclLspVarIndex *index, int scope, StrView raw, int start, bool read, bool plain);
void tcl_lsp_var_link(TclLspVarIndex *index, int scope, StrView raw, int start, int target);
void tcl_lsp_var_param(TclLspVarIndex *index, int scope, StrView name, int start, int end);
void tcl_lsp_var_instance(TclLspVarIndex *index, int scope, StrView name);
void tcl_lsp_var_index_complete(TclLspVarIndex *index);
const TclLspVariable *tcl_lsp_var_find(const TclLspVarIndex *index, int scope, StrView name);
size_t tcl_lsp_var_count(const TclLspVarIndex *index, int scope);
const TclLspVariable *tcl_lsp_var_row(const TclLspVarIndex *index, int scope, size_t row, StrView *name);
bool tcl_lsp_var_index_at(const TclLspVarIndex *index, int offset, int *scope, StrView *name, TclLspVarSite *site);
void tcl_lsp_var_index_sites(const TclLspVarIndex *index, int scope, StrView name, TclLspVarSites *out);

typedef enum {
    TCL_SCOPE_NAMESPACE, TCL_SCOPE_PROC, TCL_SCOPE_DETACHED
} TclLspScopeKind;

typedef struct {
    TclLspScopeKind kind;
    Str ns, name;
    int body_start, body_end;
    bool dynamic;
} TclLspScope;

typedef struct TclLspScopes TclLspScopes;

TclLspScopes *tcl_lsp_scopes_new(void);
void tcl_lsp_scopes_free(TclLspScopes *scopes);
int tcl_lsp_scopes_namespace(TclLspScopes *scopes, StrView ns);
int tcl_lsp_scopes_add(TclLspScopes *scopes, TclLspScopeKind kind, StrView ns, StrView name,
                       int start, int end, bool dynamic);
void tcl_lsp_scopes_region(TclLspScopes *scopes, int start, int end, int scope);
void tcl_lsp_scopes_dynamic(TclLspScopes *scopes, int scope);
const TclLspScope *tcl_lsp_scopes_get(const TclLspScopes *scopes, int scope);
size_t tcl_lsp_scopes_count(const TclLspScopes *scopes);
int tcl_lsp_scopes_at(const TclLspScopes *scopes, int offset);

typedef struct TclLspProcIndex TclLspProcIndex;

TclLspProcIndex *tcl_lsp_proc_index_new(void);
void tcl_lsp_proc_index_free(TclLspProcIndex *index);
void tcl_lsp_proc_index_define(TclLspProcIndex *index, size_t id, StrView name, TclLspSpan span);
void tcl_lsp_proc_index_call(TclLspProcIndex *index, StrView name, StrView ns, TclLspSpan span);
void tcl_lsp_proc_index_complete(TclLspProcIndex *index);
size_t tcl_lsp_proc_index_resolve(const TclLspProcIndex *index, StrView name, StrView ns);
size_t tcl_lsp_proc_index_definition_at(const TclLspProcIndex *index, int offset);
size_t tcl_lsp_proc_index_target_at(const TclLspProcIndex *index, int offset);
const TclLspSpan *tcl_lsp_proc_index_call_at(const TclLspProcIndex *index, int offset);
const TclLspSpan *tcl_lsp_proc_index_references(const TclLspProcIndex *index, size_t id, size_t *count);

typedef ARRAY(TclLspSpan) TclLspSpans;

typedef struct {
    int start, end, scope;
    Str name;
    TclLspSpans words;
} TclLspCommandRecord;

typedef struct {
    Str name, detail;
    TclLspSpan range, selection;
    int kind, parent;
} TclLspSymbolRecord;

typedef struct {
    Str qname, written, params_label, doc, klass;
    StrList params;
    int name_start, name_end, cmd_start, cmd_end;
    bool method;
} TclLspProcRecord;

typedef struct {
    Str qname, doc, ns;
    StrList supers;
    int cmd_start;
} TclLspClassRecord;

typedef struct TclLspRecords TclLspRecords;

TclLspRecords *tcl_lsp_records_new(void);
void tcl_lsp_records_free(TclLspRecords *records);
void tcl_lsp_records_command(TclLspRecords *records, int start, int end, int scope, StrView name,
                             const TclLspSpan *words, size_t count);
const TclLspCommandRecord *tcl_lsp_command_at(const TclLspRecords *records, int offset, bool signature);
StrView tcl_lsp_records_var_class(const TclLspRecords *records, StrView source, StrView var, int offset);
void tcl_lsp_records_symbol(TclLspRecords *records, StrView name, StrView detail, int kind,
                            TclLspSpan range, TclLspSpan selection, int parent);
void tcl_lsp_records_pop_symbol(TclLspRecords *records);
size_t tcl_lsp_records_symbol_count(const TclLspRecords *records);
const TclLspSymbolRecord *tcl_lsp_records_symbols(const TclLspRecords *records);

void tcl_lsp_proc_record_free(TclLspProcRecord *proc);
void tcl_lsp_records_proc(TclLspRecords *records, TclLspProcRecord *proc);
void tcl_lsp_records_pop_proc(TclLspRecords *records);
const TclLspProcRecord *tcl_lsp_records_procs(const TclLspRecords *records, size_t *count);
int tcl_lsp_records_class(TclLspRecords *records, StrView name, StrView ns, StrView doc, int start);
void tcl_lsp_records_super(TclLspRecords *records, int klass, StrView super);
const TclLspClassRecord *tcl_lsp_records_classes(const TclLspRecords *records, size_t *count);
void tcl_lsp_records_index_procs(const TclLspRecords *records, TclLspProcIndex *index);

// Returns true for variable references, which use the legacy sorted order.
bool tcl_lsp_records_references(const TclLspRecords *records, const TclLspProcIndex *procs,
                                 const TclLspVarIndex *variables, int offset, TclLspVarSites *out);
bool tcl_lsp_records_rename_target(const TclLspRecords *records, const TclLspProcIndex *procs,
                                   const TclLspVarIndex *variables, StrView source, int offset,
                                   TclLspSpan *range, StrView *placeholder);
bool tcl_lsp_records_rename(const TclLspRecords *records, const TclLspProcIndex *procs,
                            const TclLspVarIndex *variables, StrView source, int offset, StrView name,
                            TclLspVarSites *out, bool *sort_sites, Str *error);
void tcl_lsp_var_sites_deduplicate(TclLspVarSites *sites);
const TclLspVarSite *tcl_lsp_sites_definition(const TclLspVarSites *sites);

#ifdef __cplusplus
}
#endif

#endif
