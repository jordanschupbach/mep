#ifndef MEP_CSHARP_LSP_SCOPE_H
#define MEP_CSHARP_LSP_SCOPE_H

#include "base/str.h"
#include "csharp_lsp_symbols.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsLspScopes CsLspScopes;

CsLspScopes* cs_lsp_scopes_create(void);
void cs_lsp_scopes_free(CsLspScopes* scopes);
void cs_lsp_scope_push(CsLspScopes* scopes, const void* node);
void cs_lsp_scope_pop(CsLspScopes* scopes);
const void* cs_lsp_scope_node(const CsLspScopes* scopes);
void cs_lsp_scope_set(CsLspScopes* scopes, StrView name, int symbol);
int cs_lsp_scope_find(const CsLspScopes* scopes, StrView name);
void cs_lsp_labels_push(CsLspScopes* scopes, bool body_boundary);
void cs_lsp_labels_pop(CsLspScopes* scopes);
void cs_lsp_label_set(CsLspScopes* scopes, StrView name, int symbol);
int cs_lsp_label_find(const CsLspScopes* scopes, StrView name);

typedef struct CsLspBindings CsLspBindings;

typedef enum {
    CS_LSP_LOCAL_LOCAL,
    CS_LSP_LOCAL_PARAMETER,
    CS_LSP_LOCAL_RANGE_VARIABLE,
    CS_LSP_LOCAL_LOCAL_FUNCTION,
    CS_LSP_LOCAL_LABEL,
    CS_LSP_LOCAL_TYPE_PARAMETER,
    CS_LSP_LOCAL_PATTERN_VARIABLE,
    CS_LSP_LOCAL_OUT_VARIABLE,
    CS_LSP_LOCAL_FOR_EACH_VARIABLE,
    CS_LSP_LOCAL_CATCH_VARIABLE,
    CS_LSP_LOCAL_USING_VARIABLE,
} CsLspLocalKind;

typedef struct {
    CsLspLocalKind kind;
    const void* name_token;
    const void* declaration;
    const void* type;
    const void* initializer;
    const void* scope;
} CsLspBindingDecl;

typedef struct {
    const void* token;
    bool write;
} CsLspBindingReference;

typedef struct {
    CsLspBindingDecl declaration;
    StrView name;
    const CsLspBindingReference* references;
    size_t reference_count;
    const void* const* writes;
    size_t write_count;
} CsLspLocalBindingView;

CsLspBindings* cs_lsp_bindings_create(void);
void cs_lsp_bindings_free(CsLspBindings* bindings);
int cs_lsp_binding_find(const CsLspBindings* bindings, const void* token);
int cs_lsp_binding_declare(CsLspBindings* bindings, CsLspScopes* scopes, CsLspBindingDecl declaration, StrView name);
void cs_lsp_binding_reference(CsLspBindings* bindings, const void* token, int symbol, bool write, const void* assigned);
size_t cs_lsp_binding_count(const CsLspBindings* bindings);
CsLspLocalBindingView cs_lsp_binding_at(const CsLspBindings* bindings, size_t index);

typedef struct {
    CsTreeReadOps nodes;
    unsigned statement;
    unsigned statements;
    unsigned identifier;
    unsigned type;
    unsigned return_type;
    unsigned parameters;
    unsigned default_value;
    unsigned variables;
    unsigned type_argument_list;
    unsigned parameter_list;
    unsigned declaration;
    unsigned using_keyword;
    unsigned expression;
    unsigned variable;
    unsigned designation;
    unsigned in_expression;
    unsigned parameter;
    unsigned initializer;
    unsigned value;
    CsLspNameFields names;
} CsLspBindingSyntax;

void cs_lsp_bind(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, const void* root);
extern const CsLspBindingSyntax cs_lsp_binding_syntax;

#ifdef __cplusplus
}
#endif
#endif
