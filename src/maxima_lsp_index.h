#ifndef MEP_MAXIMA_LSP_INDEX_H
#define MEP_MAXIMA_LSP_INDEX_H

#include "maxima_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MxLspBindKind {
    MX_BIND_GLOBAL, MX_BIND_FUNCTION, MX_BIND_ARRAY_FUN, MX_BIND_MACRO,
    MX_BIND_PARAM, MX_BIND_LOCAL, MX_BIND_LOOP_VAR, MX_BIND_OPERATOR,
} MxLspBindKind;

typedef struct MxLspBinding {
    StrView name, signature;
    MxLspBindKind kind;
    MxLexRange range, def_range;
    int scope, reads, writes;
    int arity, min_arity;
    bool variadic, initialized;
} MxLspBinding;

typedef struct MxLspScope {
    int parent;
    ARRAY(int) bindings;
} MxLspScope;

typedef struct MxLspOccurrence {
    StrView name;
    MxLexRange range;
    int binding, scope, argc;
    bool is_write, is_call, quoted;
} MxLspOccurrence;

typedef enum MxLspSeverity {
    MX_LSP_ERROR = 1,
    MX_LSP_WARNING = 2,
    MX_LSP_INFORMATION = 3,
} MxLspSeverity;

typedef struct MxLspIndexDiagnostic {
    MxLexRange range;
    MxLspSeverity severity;
    StrView code;
    StrView message;
} MxLspIndexDiagnostic;

typedef struct MxLspIndex {
    Arena text;
    ARRAY(MxLspScope) scopes;
    ARRAY(MxLspBinding) bindings;
    ARRAY(MxLspOccurrence) occurrences;
    ARRAY(MxLspIndexDiagnostic) diagnostics;
    bool opaque;
} MxLspIndex;

// Names and signatures are owned by the index.
void mx_lsp_index_init(MxLspIndex *index);
void mx_lsp_index_free(MxLspIndex *index);
int mx_lsp_new_scope(MxLspIndex *index, int parent);
int mx_lsp_bind(MxLspIndex *index, StrView name, MxLspBindKind kind, MxLexRange range, int scope);
void mx_lsp_set_signature(MxLspIndex *index, int binding, StrView signature);
int mx_lsp_lookup(const MxLspIndex *index, StrView name, int scope);
int mx_lsp_lookup_local(const MxLspIndex *index, StrView name, int scope);
void mx_lsp_use(MxLspIndex *index, MxLspOccurrence occurrence);
void mx_lsp_resolve_pending(MxLspIndex *index);
void mx_lsp_index_diagnostic(MxLspIndex *index, MxLexRange range, MxLspSeverity severity, StrView code,
                             const StrView *parts, size_t count);
int mx_lsp_occurrence_at(const MxLspIndex *index, int line, int col);
int mx_lsp_binding_at(const MxLspIndex *index, int line, int col);
int mx_lsp_resolved_binding_at(const MxLspIndex *index, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
