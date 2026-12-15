#ifndef MEP_ZIG_CHECK_RESULT_H
#define MEP_ZIG_CHECK_RESULT_H

#include "base/array.h"
#include "base/str.h"
#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigCheckNote {
    uint32_t byte_offset;
    Str message;
} ZigCheckNote;
typedef ARRAY(ZigCheckNote) ZigCheckNotes;

typedef struct ZigCheckDiagnostic {
    uint32_t byte_offset, end_offset;
    Str message;
    const char *code;
    ZigCheckNotes notes;
} ZigCheckDiagnostic;

typedef enum ZigCheckBindingKind {
    ZIG_BINDING_CONTAINER_CONST,
    ZIG_BINDING_CONTAINER_VAR,
    ZIG_BINDING_FUNCTION,
    ZIG_BINDING_TEST,
    ZIG_BINDING_FIELD,
    ZIG_BINDING_LOCAL_CONST,
    ZIG_BINDING_LOCAL_VAR,
    ZIG_BINDING_PARAM,
    ZIG_BINDING_CAPTURE,
    ZIG_BINDING_LABEL,
} ZigCheckBindingKind;

typedef struct ZigCheckBinding {
    uint32_t name_token;
    ZigCheckBindingKind kind;
    uint32_t node;
    int scope;
} ZigCheckBinding;

typedef ARRAY(int) ZigCheckBindingIndices;
typedef struct ZigCheckScope {
    uint32_t start, end;
    int parent;
    bool is_container;
    uint32_t node;
    ZigCheckBindingIndices bindings;
} ZigCheckScope;

typedef struct ZigCheckReference {
    uint32_t token;
    int binding;
} ZigCheckReference;

typedef ARRAY(ZigCheckDiagnostic) ZigCheckDiagnostics;
typedef ARRAY(ZigCheckBinding) ZigCheckBindings;
typedef ARRAY(ZigCheckScope) ZigCheckScopes;
typedef ARRAY(ZigCheckReference) ZigCheckReferences;
typedef struct ZigCheckResult {
    ZigCheckDiagnostics diagnostics;
    ZigCheckBindings bindings;
    ZigCheckScopes scopes;
    ZigCheckReferences references;
} ZigCheckResult;

ZigCheckDiagnostic *zig_check_result_diagnostic(ZigCheckResult *result, uint32_t start, uint32_t end, StrView message);
void zig_check_diagnostic_note(ZigCheckDiagnostic *diagnostic, uint32_t offset, StrView message);
int zig_check_result_scope(ZigCheckResult *result, int parent, uint32_t start, uint32_t end,
                           bool is_container, uint32_t node);
int zig_check_result_binding(ZigCheckResult *result, ZigCheckBinding binding);
void zig_check_result_reference(ZigCheckResult *result, uint32_t token, int binding);
uint32_t zig_check_token_end(ZigAstView tree, StrView source, ZigTokenIndex token);
uint32_t zig_check_node_main(ZigAstView tree, StrView source, ZigNodeIndex node);
ZigCheckDiagnostic *zig_check_result_token_error(ZigCheckResult *result, ZigAstView tree, StrView source,
                                                 ZigTokenIndex token, StrView message);
ZigCheckDiagnostic *zig_check_result_node_error(ZigCheckResult *result, ZigAstView tree, StrView source,
                                                ZigNodeIndex node, StrView message);
int zig_check_result_ast_scope(ZigCheckResult *result, ZigAstView tree, StrView source, int parent,
                               ZigNodeIndex node, bool is_container, bool is_root);

void zig_check_result_free(ZigCheckResult *result);

#ifdef __cplusplus
}
#endif
#endif
