#include "r_lsp_navigation.h"

#include "base/fs.h"

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

RDefinition r_lsp_definition(const RAst *ast, const RScopeTable *scopes, int line, int col, StrView directory) {
    const RNameUse *use = r_lsp_use_at(scopes, line, col);
    if (use && use->binding >= 0) {
        return (RDefinition){.found = true, .range = scopes->bindings.items[use->binding].range};
    }
    RDefinition result = {0};
    if (!directory.len) return result;
    for (size_t i = 0; i < ast->nodes.len; ++i) {
        const RAstNode *node = &ast->nodes.items[i];
        if (node->kind != R_AST_CALL || !node->kids.len || !node->args.len) continue;
        const RAstNode *callee = node_at(ast, node->kids.items[0]);
        StrView name = str_view(&callee->text);
        if (callee->kind != R_AST_IDENT ||
            !(sv_eq_cstr(name, "source") || sv_eq_cstr(name, "sys.source"))) continue;
        const RAstNode *arg = node_at(ast, node->args.items[0].value);
        if (arg->kind != R_AST_STR || !r_lsp_range_contains(arg->range, line, col)) continue;
        result.path = path_join(directory, str_view(&arg->text));
        result.found = fs_exists(str_cstr(&result.path));
        if (!result.found) str_free(&result.path);
        return result;
    }
    return result;
}

RReferences r_lsp_references(const RScopeTable *scopes, int line, int col) {
    RReferences result = {0};
    const RNameUse *target = r_lsp_use_at(scopes, line, col);
    if (!target) return result;

    const RBinding *binding = target->binding >= 0 ? &scopes->bindings.items[target->binding] : NULL;
    // Formal declarations are bindings, but do not appear in the use list.
    if (binding && binding->kind == R_BIND_PARAMETER) {
        RReference formal = {binding->range, true, true};
        array_push(&result, formal);
    }
    for (size_t i = 0; i < scopes->uses.len; ++i) {
        const RNameUse *use = &scopes->uses.items[i];
        if (binding ? use->binding != target->binding
                    : use->binding >= 0 || !sv_eq(str_view(&use->name), str_view(&target->name))) continue;
        bool definition = binding && use->range.line == binding->range.line && use->range.col == binding->range.col;
        RReference ref = {use->range, use->write, definition};
        array_push(&result, ref);
    }
    return result;
}

void r_lsp_references_free(RReferences *refs) {
    array_free(refs);
}
