#include "zig_check_result.h"
#include "zig_ast_diagnostics.h"

static const char *diagnostic_code(StrView message) {
    if (sv_starts_with(message, SV_LIT("use of undeclared identifier"))) return "undeclared-identifier";
    if (sv_starts_with(message, SV_LIT("unused function parameter"))) return "unused-parameter";
    if (sv_starts_with(message, SV_LIT("unused capture")) ||
        sv_starts_with(message, SV_LIT("unused switch tag capture"))) return "unused-capture";
    if (sv_starts_with(message, SV_LIT("unused local"))) return "unused-local";
    if (sv_starts_with(message, SV_LIT("unused ")) &&
        sv_find(message, SV_LIT("label"), 0) != SV_NPOS) return "unused-label";
    if (sv_starts_with(message, SV_LIT("pointless discard"))) return "pointless-discard";
    if (sv_starts_with(message, SV_LIT("local variable is never mutated"))) return "never-mutated";
    if (sv_find(message, SV_LIT("shadows"), 0) != SV_NPOS) return "shadowing";
    if (sv_starts_with(message, SV_LIT("redeclaration"))) return "redeclaration";
    if (sv_starts_with(message, SV_LIT("duplicate"))) return "duplicate-name";
    if (sv_starts_with(message, SV_LIT("invalid builtin function"))) return "invalid-builtin";
    if (sv_starts_with(message, SV_LIT("expected ")) &&
        sv_find(message, SV_LIT("argument"), 0) != SV_NPOS) return "builtin-arity";
    if (sv_find(message, SV_LIT("outside function scope"), 0) != SV_NPOS) return "outside-function";
    if (sv_starts_with(message, SV_LIT("unreachable code"))) return "unreachable-code";
    if (sv_starts_with(message, SV_LIT("label not found")) ||
        sv_starts_with(message, SV_LIT("redefinition of label"))) return "label";
    if (sv_starts_with(message, SV_LIT("discard of")) ||
        sv_starts_with(message, SV_LIT("pointer modifier invalid on discard"))) return "discard";
    return "astgen";
}

ZigCheckDiagnostic *zig_check_result_diagnostic(ZigCheckResult *result, uint32_t start, uint32_t end, StrView message) {
    ZigCheckDiagnostic *item = array_push_zeroed(&result->diagnostics, 1);
    item->byte_offset = start;
    item->end_offset = end < start ? start : end;
    item->code = diagnostic_code(message);
    str_set(&item->message, message);
    return item;
}

void zig_check_diagnostic_note(ZigCheckDiagnostic *diagnostic, uint32_t offset, StrView message) {
    ZigCheckNote *note = array_push_zeroed(&diagnostic->notes, 1);
    note->byte_offset = offset;
    str_set(&note->message, message);
}

int zig_check_result_scope(ZigCheckResult *result, int parent, uint32_t start, uint32_t end,
                           bool is_container, uint32_t node) {
    ZigCheckScope scope = {start, end, parent, is_container, node, ARRAY_INIT};
    array_push(&result->scopes, scope);
    return (int)(result->scopes.len - 1);
}

int zig_check_result_binding(ZigCheckResult *result, ZigCheckBinding binding) {
    array_push(&result->bindings, binding);
    int index = (int)(result->bindings.len - 1);
    if (binding.scope >= 0) array_push(&result->scopes.items[binding.scope].bindings, index);
    return index;
}

void zig_check_result_reference(ZigCheckResult *result, uint32_t token, int binding) {
    if (binding < 0) return;
    ZigCheckReference reference = {token, binding};
    array_push(&result->references, reference);
}

void zig_check_result_free(ZigCheckResult *result) {
    for (size_t i = 0; i < result->diagnostics.len; ++i) {
        ZigCheckDiagnostic *item = &result->diagnostics.items[i];
        str_free(&item->message);
        for (size_t j = 0; j < item->notes.len; ++j) str_free(&item->notes.items[j].message);
        array_free(&item->notes);
    }
    for (size_t i = 0; i < result->scopes.len; ++i) array_free(&result->scopes.items[i].bindings);
    array_free(&result->diagnostics);
    array_free(&result->bindings);
    array_free(&result->scopes);
    array_free(&result->references);
}

uint32_t zig_check_token_end(ZigAstView tree, StrView source, ZigTokenIndex token) {
    return tree.tokens[token].start + (uint32_t)zig_ast_token_slice(source, tree, token).len;
}

uint32_t zig_check_node_main(ZigAstView tree, StrView source, ZigNodeIndex node) {
    return zig_ast_tokens_to_span(source, tree, zig_ast_first_token(tree, node),
                                  zig_ast_last_token(tree, node), tree.nodes[node].main_token).main;
}

ZigCheckDiagnostic *zig_check_result_token_error(ZigCheckResult *result, ZigAstView tree, StrView source,
                                                 ZigTokenIndex token, StrView message) {
    return zig_check_result_diagnostic(result, tree.tokens[token].start, zig_check_token_end(tree, source, token), message);
}

ZigCheckDiagnostic *zig_check_result_node_error(ZigCheckResult *result, ZigAstView tree, StrView source,
                                                ZigNodeIndex node, StrView message) {
    uint32_t main = zig_check_node_main(tree, source, node);
    uint32_t end = zig_check_token_end(tree, source, zig_ast_last_token(tree, node));
    return zig_check_result_diagnostic(result, main, end, message);
}

int zig_check_result_ast_scope(ZigCheckResult *result, ZigAstView tree, StrView source, int parent,
                               ZigNodeIndex node, bool is_container, bool is_root) {
    uint32_t start = is_root ? 0 : tree.tokens[zig_ast_first_token(tree, node)].start;
    uint32_t end = is_root ? (uint32_t)source.len : zig_check_token_end(tree, source, zig_ast_last_token(tree, node));
    return zig_check_result_scope(result, parent, start, end, is_container, node);
}
