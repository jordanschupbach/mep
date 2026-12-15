#include "zig_check_scope.h"

#include "zig_ast_core.h"

ZigCheckScopeFrame zig_check_scope_make(void) {
    return (ZigCheckScopeFrame){
        .parent = -1,
        .used = ZIG_INDEX_NONE,
        .discarded = ZIG_INDEX_NONE,
        .binding = -1,
        .label = ZIG_INDEX_NONE,
        .label_binding = -1,
        .cur_defer = ZIG_INDEX_NONE,
    };
}

int zig_check_scope_push(ZigCheckScopeStack *stack, ZigCheckScopeFrame *scope) {
    array_push(stack, *scope);
    *scope = (ZigCheckScopeFrame){0};
    return (int)(stack->len - 1);
}

void zig_check_scope_stack_free(ZigCheckScopeStack *stack) {
    for (size_t i = 0; i < stack->len; ++i) {
        ZigCheckScopeFrame *scope = &stack->items[i];
        str_free(&scope->name);
        strmap_free(&scope->declarations);
    }
    array_free(stack);
}

ZigCheckDeclaration *zig_check_scope_declare(ZigCheckScopeFrame *scope, StrView name, uint32_t node) {
    if (!scope->declarations.core.value_size)
        strmap_init(&scope->declarations, sizeof(ZigCheckDeclaration));
    bool created;
    ZigCheckDeclaration *declaration = strmap_put(&scope->declarations, name, &created);
    declaration->node = node;
    if (created) declaration->binding = -1;
    return declaration;
}

const ZigCheckDeclaration *zig_check_scope_find(const ZigCheckScopeFrame *scope, StrView name) {
    return strmap_get(&scope->declarations, name);
}

bool zig_check_names_add(ZigCheckNames *names, StrView name, uint32_t token, uint32_t *first) {
    if (!names->entries.core.value_size) strmap_init(&names->entries, sizeof(ZigCheckNameTokens));
    bool added;
    ZigCheckNameTokens *tokens = strmap_put(&names->entries, name, &added);
    array_push(tokens, token);
    if (first) *first = tokens->items[0];
    return added;
}

size_t zig_check_names_count(const ZigCheckNames *names) {
    return strmap_len(&names->entries);
}

const ZigCheckNameTokens *zig_check_names_at(const ZigCheckNames *names, size_t index, StrView *name) {
    *name = strmap_key_at(&names->entries, index);
    return strmap_value_at(&names->entries, index);
}

void zig_check_names_free(ZigCheckNames *names) {
    for (size_t i = 0; i < strmap_len(&names->entries); ++i) {
        ZigCheckNameTokens *tokens = strmap_value_at(&names->entries, i);
        array_free(tokens);
    }
    strmap_free(&names->entries);
}

const char *zig_check_id_category_name(ZigCheckIdCategory category) {
    switch (category) {
        case ZIG_ID_LOCAL_CONSTANT: return "local constant";
        case ZIG_ID_LOCAL_VARIABLE: return "local variable";
        case ZIG_ID_FUNCTION_PARAMETER: return "function parameter";
        case ZIG_ID_CAPTURE: return "capture";
        case ZIG_ID_SWITCH_TAG_CAPTURE: return "switch tag capture";
    }
    return "";
}

void zig_check_scope_check_used(const ZigCheckScopeStack *stack, int outer, int inner,
                                ZigCheckScopeIssueFn *report, void *context) {
    Str message = STR_INIT;
    for (int i = inner; i != outer && i >= 0; i = stack->items[i].parent) {
        const ZigCheckScopeFrame *scope = &stack->items[i];
        if (scope->kind != ZIG_SCOPE_LOCAL_VAL && scope->kind != ZIG_SCOPE_LOCAL_PTR) continue;
        bool used = scope->used != ZIG_INDEX_NONE;
        bool discarded = scope->discarded != ZIG_INDEX_NONE;
        const char *category = zig_check_id_category_name(scope->cat);
        if (!used && !discarded) {
            str_set(&message, SV_LIT("unused "));
            str_append_cstr(&message, category);
            report(context, scope->token, str_view(&message), ZIG_INDEX_NONE, NULL);
            continue;
        }
        if (used && discarded) {
            str_set(&message, SV_LIT("pointless discard of "));
            str_append_cstr(&message, category);
            report(context, scope->discarded, str_view(&message), scope->used, "used here");
        }
        if (scope->kind == ZIG_SCOPE_LOCAL_PTR && scope->cat == ZIG_ID_LOCAL_VARIABLE && !scope->used_as_lvalue)
            report(context, scope->token, SV_LIT("local variable is never mutated"), scope->token, "consider using 'const'");
    }
    str_free(&message);
}

ZigCheckShadow zig_check_scope_shadow(const ZigCheckScopeStack *stack, int scope, StrView name) {
    bool outer = false;
    for (int i = scope; i >= 0; i = stack->items[i].parent) {
        const ZigCheckScopeFrame *frame = &stack->items[i];
        switch (frame->kind) {
            case ZIG_SCOPE_LOCAL_VAL:
            case ZIG_SCOPE_LOCAL_PTR:
                if (sv_eq(str_view(&frame->name), name)) {
                    ZigCheckShadowKind kind = outer ? ZIG_SHADOW_OUTER_SCOPE : ZIG_SHADOW_SAME_SCOPE;
                    return (ZigCheckShadow){kind, frame->cat, frame->token};
                }
                break;
            case ZIG_SCOPE_NS: {
                outer = true;
                const ZigCheckDeclaration *declaration = zig_check_scope_find(frame, name);
                if (declaration) return (ZigCheckShadow){.kind = ZIG_SHADOW_NAMESPACE, .location = declaration->node};
                break;
            }
            case ZIG_SCOPE_GEN: outer = true; break;
            case ZIG_SCOPE_DEFER: break;
            case ZIG_SCOPE_TOP: return (ZigCheckShadow){0};
        }
    }
    return (ZigCheckShadow){0};
}

uint32_t zig_check_scope_previous_label(const ZigCheckScopeStack *stack, int scope, uint32_t label,
                                        ZigCheckTokenEqualFn *equal, void *context) {
    for (int i = scope; i >= 0; i = stack->items[i].parent) {
        const ZigCheckScopeFrame *frame = &stack->items[i];
        if (frame->kind == ZIG_SCOPE_NS || frame->kind == ZIG_SCOPE_TOP) break;
        if (frame->kind == ZIG_SCOPE_GEN && frame->label != ZIG_INDEX_NONE && equal(context, label, frame->label))
            return frame->label;
    }
    return ZIG_INDEX_NONE;
}

ZigCheckResolution zig_check_scope_resolve(ZigCheckScopeStack *stack, ZigCheckResult *result,
                                          int scope, StrView name, uint32_t token,
                                          ZigCheckResultInfo info, bool in_typeof, bool decltest) {
    uint32_t found = ZIG_INDEX_NONE;
    int binding = -1;
    uint32_t capture_namespace = ZIG_INDEX_NONE;
    for (int i = scope; i >= 0; i = stack->items[i].parent) {
        ZigCheckScopeFrame *frame = &stack->items[i];
        if (frame->kind == ZIG_SCOPE_TOP) break;
        if (frame->kind == ZIG_SCOPE_NS) {
            const ZigCheckDeclaration *decl = zig_check_scope_find(frame, name);
            if (decl) {
                if (found != ZIG_INDEX_NONE)
                    return (ZigCheckResolution){.kind = ZIG_RESOLVE_AMBIGUOUS, .first = found, .second = decl->node};
                found = decl->node;
                binding = decl->binding;
            }
            capture_namespace = frame->node;
            continue;
        }
        if (frame->kind != ZIG_SCOPE_LOCAL_VAL && frame->kind != ZIG_SCOPE_LOCAL_PTR) continue;
        if (!sv_eq(str_view(&frame->name), name)) continue;
        if (decltest) {
            frame->used = token;
            return (ZigCheckResolution){.kind = ZIG_RESOLVE_TEST_LOCAL, .first = frame->token, .category = frame->cat};
        }
        if (info.rl == ZIG_RL_DISCARD && info.ctx == ZIG_CTX_ASSIGNMENT) frame->discarded = token;
        else frame->used = token;
        zig_check_result_reference(result, token, frame->binding);
        if (frame->kind == ZIG_SCOPE_LOCAL_PTR) {
            if (!frame->maybe_comptime && !in_typeof) {
                if (capture_namespace != ZIG_INDEX_NONE)
                    return (ZigCheckResolution){.kind = ZIG_RESOLVE_MUTABLE_CAPTURE, .first = frame->token,
                                                .second = capture_namespace};
                if (info.ctx == ZIG_CTX_RETURN_ADDROF)
                    return (ZigCheckResolution){.kind = ZIG_RESOLVE_EXPIRED_ADDRESS, .first = frame->token};
            }
            if (info.rl == ZIG_RL_REF) frame->used_as_lvalue = true;
        }
        return (ZigCheckResolution){0};
    }
    if (found == ZIG_INDEX_NONE) return (ZigCheckResolution){.kind = ZIG_RESOLVE_UNDECLARED};
    zig_check_result_reference(result, token, binding);
    return (ZigCheckResolution){0};
}

ZigCheckControlTarget zig_check_scope_control(ZigCheckScopeStack *stack, ZigCheckResult *result,
                                             int scope, uint32_t label, bool has_operand, bool is_continue,
                                             ZigCheckTokenEqualFn *equal, void *context) {
    ZigCheckControlTarget target = {.defer_node = ZIG_INDEX_NONE};
    bool labeled = label != ZIG_INDEX_NONE;
    if (is_continue && !labeled && has_operand) {
        target.error = "cannot continue with operand without label";
        return target;
    }
    for (int i = scope; i >= 0; i = stack->items[i].parent) {
        ZigCheckScopeFrame *frame = &stack->items[i];
        if (frame->kind == ZIG_SCOPE_NS || frame->kind == ZIG_SCOPE_TOP) {
            if (labeled) target.missing_label = true;
            else target.error = is_continue ? "continue expression outside loop" : "break expression outside loop";
            return target;
        }
        if (frame->kind != ZIG_SCOPE_GEN) continue;
        if (frame->cur_defer != ZIG_INDEX_NONE) {
            target.error = is_continue ? "cannot continue out of defer expression" : "cannot break out of defer expression";
            target.defer_node = frame->cur_defer;
            return target;
        }
        if (labeled) {
            if (frame->label == ZIG_INDEX_NONE || !equal(context, frame->label, label)) continue;
            if (is_continue) {
                if (frame->cont == ZIG_CONT_NONE)
                    target.error = "continue outside of loop or labeled switch expression";
                else if (frame->cont == ZIG_CONT_BREAK && has_operand)
                    target.error = "cannot continue loop with operand";
                else if (frame->cont == ZIG_CONT_SWITCH_CONTINUE && !has_operand)
                    target.error = "cannot continue switch without operand";
                if (target.error) return target;
            }
            frame->label_used = true;
            zig_check_result_reference(result, label, frame->label_binding);
        } else if (!frame->allow_unlabeled || (is_continue && frame->cont != ZIG_CONT_BREAK)) {
            continue;
        }
        target.check_operand = has_operand;
        if (!is_continue) target.operand_info = frame->break_ri;
        return target;
    }
    return target;
}
