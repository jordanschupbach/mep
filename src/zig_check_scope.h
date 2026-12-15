#ifndef MEP_ZIG_CHECK_SCOPE_H
#define MEP_ZIG_CHECK_SCOPE_H

#include "base/array.h"
#include "base/map.h"
#include "zig_check_result.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigCheckResultLocation { ZIG_RL_NONE, ZIG_RL_REF, ZIG_RL_REF_CONST, ZIG_RL_DISCARD } ZigCheckResultLocation;
typedef enum ZigCheckContext { ZIG_CTX_NONE, ZIG_CTX_ASSIGNMENT, ZIG_CTX_RETURN, ZIG_CTX_RETURN_ADDROF } ZigCheckContext;

typedef struct ZigCheckResultInfo {
    ZigCheckResultLocation rl;
    ZigCheckContext ctx;
} ZigCheckResultInfo;

typedef enum ZigCheckIdCategory {
    ZIG_ID_LOCAL_CONSTANT, ZIG_ID_LOCAL_VARIABLE, ZIG_ID_FUNCTION_PARAMETER,
    ZIG_ID_CAPTURE, ZIG_ID_SWITCH_TAG_CAPTURE
} ZigCheckIdCategory;

typedef enum ZigCheckContinuation {
    ZIG_CONT_NONE, ZIG_CONT_BREAK, ZIG_CONT_SWITCH_CONTINUE
} ZigCheckContinuation;

typedef enum ZigCheckScopeKind {
    ZIG_SCOPE_TOP, ZIG_SCOPE_LOCAL_VAL, ZIG_SCOPE_LOCAL_PTR,
    ZIG_SCOPE_NS, ZIG_SCOPE_GEN, ZIG_SCOPE_DEFER
} ZigCheckScopeKind;

typedef struct ZigCheckDeclaration {
    uint32_t node;
    int binding;
} ZigCheckDeclaration;

typedef struct ZigCheckScopeFrame {
    ZigCheckScopeKind kind;
    int parent;
    Str name;
    uint32_t token;
    ZigCheckIdCategory cat;
    uint32_t used, discarded;
    bool used_as_lvalue, maybe_comptime;
    int binding;
    StrMap declarations;
    uint32_t node;
    uint32_t label;
    bool label_used;
    int label_binding;
    bool allow_unlabeled;
    ZigCheckContinuation cont;
    uint32_t cur_defer;
    ZigCheckResultInfo break_ri;
} ZigCheckScopeFrame;

typedef ARRAY(ZigCheckScopeFrame) ZigCheckScopeStack;

ZigCheckScopeFrame zig_check_scope_make(void);
int zig_check_scope_push(ZigCheckScopeStack *stack, ZigCheckScopeFrame *scope);
void zig_check_scope_stack_free(ZigCheckScopeStack *stack);
ZigCheckDeclaration *zig_check_scope_declare(ZigCheckScopeFrame *scope, StrView name, uint32_t node);
const ZigCheckDeclaration *zig_check_scope_find(const ZigCheckScopeFrame *scope, StrView name);

const char *zig_check_id_category_name(ZigCheckIdCategory category);

typedef void ZigCheckScopeIssueFn(void *context, uint32_t token, StrView message,
                                  uint32_t note_token, const char *note);
void zig_check_scope_check_used(const ZigCheckScopeStack *stack, int outer, int inner,
                                ZigCheckScopeIssueFn *report, void *context);

typedef enum ZigCheckShadowKind {
    ZIG_SHADOW_NONE, ZIG_SHADOW_SAME_SCOPE, ZIG_SHADOW_OUTER_SCOPE, ZIG_SHADOW_NAMESPACE
} ZigCheckShadowKind;

typedef struct ZigCheckShadow {
    ZigCheckShadowKind kind;
    ZigCheckIdCategory category;
    uint32_t location;
} ZigCheckShadow;

ZigCheckShadow zig_check_scope_shadow(const ZigCheckScopeStack *stack, int scope, StrView name);
typedef bool ZigCheckTokenEqualFn(void *context, uint32_t a, uint32_t b);
uint32_t zig_check_scope_previous_label(const ZigCheckScopeStack *stack, int scope, uint32_t label,
                                        ZigCheckTokenEqualFn *equal, void *context);

typedef struct ZigCheckControlTarget {
    const char *error;
    uint32_t defer_node;
    bool missing_label;
    bool check_operand;
    ZigCheckResultInfo operand_info;
} ZigCheckControlTarget;

ZigCheckControlTarget zig_check_scope_control(ZigCheckScopeStack *stack, ZigCheckResult *result,
                                             int scope, uint32_t label, bool has_operand, bool is_continue,
                                             ZigCheckTokenEqualFn *equal, void *context);

typedef enum ZigCheckResolveKind {
    ZIG_RESOLVE_OK,
    ZIG_RESOLVE_UNDECLARED,
    ZIG_RESOLVE_AMBIGUOUS,
    ZIG_RESOLVE_MUTABLE_CAPTURE,
    ZIG_RESOLVE_EXPIRED_ADDRESS,
    ZIG_RESOLVE_TEST_LOCAL,
} ZigCheckResolveKind;

typedef struct ZigCheckResolution {
    ZigCheckResolveKind kind;
    uint32_t first, second;
    ZigCheckIdCategory category;
} ZigCheckResolution;

ZigCheckResolution zig_check_scope_resolve(ZigCheckScopeStack *stack, ZigCheckResult *result,
                                          int scope, StrView name, uint32_t token,
                                          ZigCheckResultInfo info, bool in_typeof, bool decltest);

typedef ARRAY(uint32_t) ZigCheckNameTokens;
typedef struct ZigCheckNames {
    StrMap entries;
} ZigCheckNames;

/* Reports whether this is the first occurrence. The map retains first-seen order. */
bool zig_check_names_add(ZigCheckNames *names, StrView name, uint32_t token, uint32_t *first);
size_t zig_check_names_count(const ZigCheckNames *names);
const ZigCheckNameTokens *zig_check_names_at(const ZigCheckNames *names, size_t index, StrView *name);
void zig_check_names_free(ZigCheckNames *names);

#ifdef __cplusplus
}
#endif
#endif
