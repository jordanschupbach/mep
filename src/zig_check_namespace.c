// Namespace declaration collection and diagnostics, following Zig's AstGen.
#include "zig_check_rules.h"

#include "zig_ast_diagnostics.h"
#include "zig_check_literals.h"

static Str name_text(StrView token) {
    if (sv_starts_with(token, SV_LIT("@"))) return zig_check_decode_string(sv_sub(token, 1, token.len - 1));
    Str name = STR_INIT;
    str_set(&name, token);
    return name;
}

static bool check_member_shadow(ZigAstView tree, StrView source, const ZigCheckScopeStack *stack,
                                int parent, ZigTokenIndex token, StrView bytes, StrView name, ZigCheckResult *result) {
    Str message = STR_INIT;
    if (!sv_starts_with(bytes, SV_LIT("@")) && zig_check_is_primitive(bytes)) {
        str_set(&message, SV_LIT("name shadows primitive '"));
        str_append(&message, bytes);
        str_push(&message, '\'');
        ZigCheckDiagnostic *diagnostic = zig_check_result_token_error(result, tree, source, token, str_view(&message));
        str_set(&message, SV_LIT("consider using @\""));
        str_append(&message, bytes);
        str_append(&message, SV_LIT("\" to disambiguate"));
        zig_check_diagnostic_note(diagnostic, tree.tokens[token].start, str_view(&message));
        str_free(&message);
        return false;
    }
    for (int i = parent; i >= 0; i = stack->items[i].parent) {
        const ZigCheckScopeFrame *frame = &stack->items[i];
        if (frame->kind == ZIG_SCOPE_TOP) break;
        if (frame->kind != ZIG_SCOPE_LOCAL_VAL && frame->kind != ZIG_SCOPE_LOCAL_PTR) continue;
        if (!sv_eq(str_view(&frame->name), name)) continue;
        str_append(&message, SV_LIT("declaration '"));
        str_append(&message, bytes);
        str_append(&message, SV_LIT("' shadows "));
        str_append_cstr(&message, zig_check_id_category_name(frame->cat));
        str_append(&message, SV_LIT(" from outer scope"));
        ZigCheckDiagnostic *diagnostic = zig_check_result_token_error(result, tree, source, token, str_view(&message));
        zig_check_diagnostic_note(diagnostic, tree.tokens[frame->token].start, SV_LIT("previous declaration here"));
        str_free(&message);
        return false;
    }
    return true;
}

static void report_duplicates(ZigAstView tree, StrView source, const ZigCheckNames *group, ZigNodeIndex container,
                              StrView prefix, StrView note, StrView kind, ZigCheckResult *result) {
    Str message = STR_INIT;
    Str container_note = STR_INIT;
    str_append(&container_note, kind);
    str_append(&container_note, SV_LIT(" declared here"));
    for (size_t i = 0; i < zig_check_names_count(group); ++i) {
        StrView name;
        const ZigCheckNameTokens *tokens = zig_check_names_at(group, i, &name);
        if (tokens->len < 2) continue;
        str_set(&message, prefix);
        str_append(&message, name);
        str_push(&message, '\'');
        ZigCheckDiagnostic *diagnostic =
            zig_check_result_token_error(result, tree, source, tokens->items[0], str_view(&message));
        for (size_t j = 1; j < tokens->len; ++j)
            zig_check_diagnostic_note(diagnostic, tree.tokens[tokens->items[j]].start, note);
        zig_check_diagnostic_note(diagnostic, zig_check_node_main(tree, source, container), str_view(&container_note));
    }
    str_free(&container_note);
    str_free(&message);
}

bool zig_check_scan_namespace(ZigAstView tree, StrView source, ZigNodeSlice members, ZigCheckContainerKind kind,
                              ZigCheckScopeStack *stack, int scope_index, int result_scope, ZigCheckResult *result) {
    ZigCheckScopeFrame *frame = &stack->items[scope_index];
    ZigCheckNames names = {0}, tests = {0}, decltests = {0};
    bool valid = true;
    bool duplicates = false;
    for (size_t i = 0; i < members.len; ++i) {
        ZigNodeIndex node = members.items[i];
        ZigCheckMember member = zig_check_container_member(tree, node, kind);
        ZigTokenIndex token = member.name;
        bool field = member.kind == ZIG_CHECK_MEMBER_FIELD;
        if (field) {
            if (token == ZIG_INDEX_NONE) continue;
            zig_check_result_binding(result, (ZigCheckBinding){token, ZIG_BINDING_FIELD, node, result_scope});
        } else if (member.kind == ZIG_CHECK_MEMBER_FUNCTION) {
            if (token == ZIG_INDEX_NONE) {
                zig_check_result_node_error(result, tree, source, node, SV_LIT("missing function name"));
                valid = false;
                continue;
            }
        } else if (member.kind == ZIG_CHECK_MEMBER_TEST) {
            ZigTokenTag tag = tree.tokens[token].tag;
            StrView bytes = zig_ast_token_slice(source, tree, token);
            if (tag == ZIG_TOKEN_string_literal || tag == ZIG_TOKEN_identifier) {
                Str name = tag == ZIG_TOKEN_string_literal ? zig_check_decode_string(bytes) : name_text(bytes);
                ZigCheckNames *group = tag == ZIG_TOKEN_string_literal ? &tests : &decltests;
                if (!zig_check_names_add(group, str_view(&name), token, NULL)) duplicates = true;
                str_free(&name);
            }
            continue;
        } else if (member.kind != ZIG_CHECK_MEMBER_VARIABLE) {
            continue;
        }

        StrView bytes = zig_ast_token_slice(source, tree, token);
        Str name = name_text(bytes);
        StrView key = str_view(&name);
        if (!field) {
            ZigCheckDeclaration *decl = zig_check_scope_declare(frame, key, node);
            if (decl->binding < 0) {
                ZigCheckBindingKind binding = ZIG_BINDING_CONTAINER_CONST;
                if (member.kind == ZIG_CHECK_MEMBER_FUNCTION) binding = ZIG_BINDING_FUNCTION;
                else if (member.is_mutable) binding = ZIG_BINDING_CONTAINER_VAR;
                decl->binding = zig_check_result_binding(result, (ZigCheckBinding){token, binding, node, result_scope});
            }
        }
        if (!zig_check_names_add(&names, key, token, NULL)) duplicates = true;
        else if (!field && !check_member_shadow(tree, source, stack, frame->parent, token, bytes, key, result))
            valid = false;
        str_free(&name);
    }
    if (duplicates) {
        StrView kind_name = sv_from_cstr(zig_check_container_name(kind));
        Str prefix = STR_INIT;
        str_appendf(&prefix, "duplicate %s member name '", zig_check_container_name(kind));
        report_duplicates(tree, source, &names, frame->node, str_view(&prefix), SV_LIT("duplicate name here"), kind_name, result);
        report_duplicates(tree, source, &tests, frame->node, SV_LIT("duplicate test name '"), SV_LIT("duplicate test here"), kind_name, result);
        report_duplicates(tree, source, &decltests, frame->node, SV_LIT("duplicate decltest '"), SV_LIT("duplicate decltest here"), kind_name, result);
        str_free(&prefix);
    }
    zig_check_names_free(&names);
    zig_check_names_free(&tests);
    zig_check_names_free(&decltests);
    return valid && !duplicates;
}

bool zig_check_error_set(ZigAstView tree, StrView source, ZigNodeIndex node, ZigCheckResult *result) {
    ZigAstData braces = tree.nodes[node].data;
    ZigCheckNames names = {0};
    bool valid = true;
    for (ZigTokenIndex token = braces.lhs + 1; token < braces.rhs; ++token) {
        if (tree.tokens[token].tag != ZIG_TOKEN_identifier) continue;
        Str name = name_text(zig_ast_token_slice(source, tree, token));
        ZigTokenIndex previous;
        if (!zig_check_names_add(&names, str_view(&name), token, &previous)) {
            Str message = STR_INIT;
            str_set(&message, SV_LIT("duplicate error set field '"));
            str_append(&message, str_view(&name));
            str_push(&message, '\'');
            ZigCheckDiagnostic *diagnostic = zig_check_result_token_error(result, tree, source, token, str_view(&message));
            zig_check_diagnostic_note(diagnostic, tree.tokens[previous].start, SV_LIT("previous declaration here"));
            str_free(&message);
            valid = false;
        }
        str_free(&name);
        if (!valid) break;
    }
    zig_check_names_free(&names);
    return valid;
}
