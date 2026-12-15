#ifndef MEP_R_LSP_SCOPE_H
#define MEP_R_LSP_SCOPE_H

#include "base/map.h"
#include "r_lsp_parse_native.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
extern "C" {
#define R_BIND_TEXT mep_cxx::StrField
#else
#define R_BIND_TEXT Str
#endif

typedef enum { R_BIND_VARIABLE, R_BIND_FUNCTION, R_BIND_PARAMETER, R_BIND_LOOP } RBindKind;

typedef struct {
    R_BIND_TEXT name;
    RLexRange range;
    RBindKind kind;
    int value_node, scope;
    bool used, reassigned;
} RBinding;

typedef struct {
    int parent;
    RLexRange range;
    StrMap names;
} RScope;

typedef struct {
    Str name;
    RLexRange range;
    int binding;
    bool write;
} RNameUse;

typedef struct {
    ARRAY(RNameUse) uses;
    ARRAY(RBinding) bindings;
    ARRAY(RScope) scopes;
} RScopeTable;

int r_lsp_scope_add(RScopeTable *table, int parent, RLexRange range);
int r_lsp_scope_at(const RScopeTable *table, int line, int col);
int r_lsp_lookup(const RScopeTable *table, StrView name, int scope);
void r_lsp_bind(RScopeTable *table, StrView name, RLexRange range, RBindKind kind, int value, int scope);
void r_lsp_collect_bindings(RScopeTable *table, const RAst *ast, int index, int scope);
RAstIndices r_lsp_scope_sorted_bindings(const RScopeTable *table, int scope);
int r_lsp_record_use(RScopeTable *table, StrView name, RLexRange range, int scope, bool write);
const RNameUse *r_lsp_use_at(const RScopeTable *table, int line, int col);
void r_lsp_scope_table_free(RScopeTable *table);
bool r_lsp_environment_opaque(const RAst *ast);

#undef R_BIND_TEXT
#ifdef __cplusplus
}
#endif
#endif
