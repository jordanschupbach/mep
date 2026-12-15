#ifndef MEP_JULIA_LSP_NAVIGATION_H
#define MEP_JULIA_LSP_NAVIGATION_H

#include "julia_lsp_syntax.h"
#include "julia_lsp_scope.h"
#include "julia_lsp_wire.h"
#include "julia_package_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaLspOccurrence {
    uint32_t b, e;
    int var, scope;
    bool def, write;
    Str name;
} JuliaLspOccurrence;

typedef ARRAY(JuliaLspOccurrence) JuliaLspOccurrences;

void julia_lsp_occurrence_add(JuliaLspOccurrences *occurrences, uint32_t begin, uint32_t end,
                              int var, int scope, bool def, bool write, StrView name);
void julia_lsp_occurrences_free(JuliaLspOccurrences *occurrences);
const JuliaLspOccurrence *julia_lsp_occurrence_at(const JuliaLspOccurrences *occurrences, uint32_t byte);

typedef enum JuliaLspVariableKind {
    JL_VAR_GLOBAL, JL_VAR_LOCAL, JL_VAR_ARGUMENT, JL_VAR_KW_ARGUMENT, JL_VAR_TYPE_PARAM,
    JL_VAR_FUNCTION, JL_VAR_MACRO, JL_VAR_STRUCT, JL_VAR_ABSTRACT_TYPE, JL_VAR_PRIMITIVE_TYPE,
    JL_VAR_MODULE_NAME, JL_VAR_CONST, JL_VAR_IMPORT, JL_VAR_LOOP_VAR, JL_VAR_CATCH_VAR, JL_VAR_LET_VAR,
} JuliaLspVariableKind;

typedef struct JuliaLspVariable {
    Str name, type;
    uint32_t b, e;
    JuliaLspVariableKind kind;
    int scope, reads, writes;
    bool from_macro, destructured, underscore, splat, declared_local;
    ARRAY(int) defs;
} JuliaLspVariable;

typedef ARRAY(JuliaLspVariable) JuliaLspVariables;
typedef ARRAY(const JuliaPackage *) JuliaLspPackages;

int julia_lsp_variable_add(JuliaLspVariables *vars, StrView name, JuliaLspVariableKind kind,
                           int scope, uint32_t begin, uint32_t end, int definition);
int julia_lsp_variable_clone(JuliaLspVariables *vars, int id, uint32_t begin, uint32_t end);
void julia_lsp_variable_add_definition(JuliaLspVariable *var, int definition);
void julia_lsp_variables_free(JuliaLspVariables *vars);
const JuliaPackage *julia_lsp_package_named(const JuliaLspPackages *packages, StrView name);
/** Takes ownership of the lookup reference. */
void julia_lsp_package_add(JuliaLspPackages *packages, StrView name, const JuliaPackage *package);
void julia_lsp_packages_free(JuliaLspPackages *packages);

typedef ARRAY(int) JuliaLspTargetNodes;
void julia_lsp_assignment_targets(const JuliaLspSyntax *syntax, int lhs, JuliaLspTargetNodes *targets);
void julia_lsp_target_nodes_free(JuliaLspTargetNodes *targets);

typedef struct JuliaLspAssignment {
    const JuliaLspSyntax *syntax;
    StrView text;
    JuliaLspScopes *scopes;
    JuliaLspVariables *vars;
    JuliaLspOccurrences *occurrences;
    void *context;
    void (*read)(void *context, int node, int scope);
    void (*method)(void *context, int definition, int signature, int body, int scope, int name_scope);
    void (*lowering)(void *context, uint32_t begin, uint32_t end, StrView message, const char *code);
    bool inside_macro;
} JuliaLspAssignment;

int julia_lsp_enclosing_local(const JuliaLspScopes *scopes, int scope, StrView name);
int julia_lsp_bind_variable(JuliaLspScopes *scopes, JuliaLspVariables *vars, int scope, StrView name,
                           JuliaLspVariableKind kind, uint32_t begin, uint32_t end, int definition);
int julia_lsp_assign_variable(JuliaLspScopes *scopes, JuliaLspVariables *vars, int scope, StrView name,
                             JuliaLspVariableKind kind, uint32_t begin, uint32_t end, int definition);
void julia_lsp_read_call(const JuliaLspAssignment *analysis, int node, int scope);
void julia_lsp_read_quote(const JuliaLspAssignment *analysis, int node, int scope);
void julia_lsp_declaration(const JuliaLspAssignment *assignment, int node, int scope, bool global);
void julia_lsp_bind_assignment(const JuliaLspAssignment *assignment, int lhs, int scope,
                               JuliaLspVariableKind kind, int definition);

typedef ARRAY(int) JuliaLspArguments;
void julia_lsp_argument(const JuliaLspAssignment *assignment, int node, int scope, JuliaLspArguments *args,
                        JuliaLspVariableKind kind);
void julia_lsp_check_duplicate_arguments(const JuliaLspAssignment *assignment, const JuliaLspArguments *args);
void julia_lsp_arguments_free(JuliaLspArguments *args);

typedef struct JuliaLspPendingRead {
    uint32_t begin, end;
    int scope;
    Str name;
} JuliaLspPendingRead;

typedef ARRAY(JuliaLspPendingRead) JuliaLspPendingReads;

void julia_lsp_record_occurrence(JuliaLspOccurrences *occurrences, JuliaLspVariables *vars,
                                 uint32_t begin, uint32_t end, int var, int scope, bool def, bool write, StrView name);
void julia_lsp_occurrences_sort(JuliaLspOccurrences *occurrences);
void julia_lsp_pending_read_add(JuliaLspPendingReads *reads, uint32_t begin, uint32_t end, int scope, StrView name);
void julia_lsp_pending_reads_free(JuliaLspPendingReads *reads);
void julia_lsp_resolve_reads(JuliaLspPendingReads *reads, size_t start, const JuliaLspScopes *scopes,
                            JuliaLspVariables *vars, JuliaLspOccurrences *occurrences);

void julia_lsp_macro_call(const JuliaLspAssignment *analysis, int node, int scope, bool statement,
                          int *depth, JuliaLspPendingReads *soft_reads, StrMap *maybe_defined,
                          void (*visit_statement)(void *context, int node, int scope));

void julia_lsp_scoped_statement(const JuliaLspAssignment *analysis, int node, int scope, int *loop_depth,
                                 JuliaLspPendingReads *reads, void (*body)(void *, int, int),
                                 void (*statement)(void *, int, int));

typedef struct JuliaLspNavigation {
    const JuliaLspSource *source;
    const JuliaLspSyntax *syntax;
    const JuliaLspOccurrences *occurrences;
    const JuliaLspScopes *scopes;
    const JuliaLspVariables *vars;
    const JuliaLspPackages *packages;
} JuliaLspNavigation;

const char *const *julia_lsp_keywords(size_t *count);
bool julia_lsp_identifier_byte(unsigned char byte);
const JuliaLspApi *julia_lsp_scoped_vocab(const JuliaLspNavigation *nav, int module, StrView name);
const char *julia_lsp_variable_kind_name(JuliaLspVariableKind kind);
JuliaWireTextTarget julia_lsp_hover(const JuliaLspNavigation *nav, int line, int column, Arena *arena);
void julia_lsp_completions(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result);
JuliaWireSignature julia_lsp_signature_at(const JuliaLspNavigation *nav, int line, int column, Arena *arena);
void julia_lsp_definition(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result);
void julia_lsp_references(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result);
void julia_lsp_prepare_rename(const JuliaLspNavigation *nav, int line, int column, JuliaWireResult *result);
void julia_lsp_rename(const JuliaLspNavigation *nav, int line, int column, StrView name, JuliaWireResult *result);

#ifdef __cplusplus
}
#endif
#endif
