#include "c_lsp_scope.h"

void c_lsp_scopes_init(CLspScopes *scopes) {
    *scopes = (CLspScopes){0};
    strmap_init(&scopes->globals, sizeof(size_t));
}

void c_lsp_scopes_free(CLspScopes *scopes) {
    for (size_t i = 0; i < scopes->stack.len; ++i) strmap_free(&scopes->stack.items[i]);
    array_free(&scopes->stack);
    strmap_free(&scopes->globals);
}

void c_lsp_scope_push(CLspScopes *scopes) {
    StrMap frame;
    strmap_init(&frame, sizeof(size_t));
    array_push(&scopes->stack, frame);
}

void c_lsp_scope_pop(CLspScopes *scopes) {
    StrMap frame = array_pop(&scopes->stack);
    strmap_free(&frame);
}

void c_lsp_scope_bind_global(CLspScopes *scopes, StrView name, size_t index) {
    *(size_t *)strmap_put(&scopes->globals, name, NULL) = index;
}

void c_lsp_scope_bind(CLspScopes *scopes, StrView name, size_t index) {
    size_t depth = scopes->stack.len;
    if (depth) *(size_t *)strmap_put(&scopes->stack.items[depth - 1], name, NULL) = index;
    if (depth == 1) c_lsp_scope_bind_global(scopes, name, index);
}

size_t c_lsp_scope_index(const StrMap *scope, StrView name) {
    const size_t *index = strmap_get(scope, name);
    return index ? *index : SIZE_MAX;
}

size_t c_lsp_scope_lookup(const CLspScopes *scopes, StrView name) {
    for (size_t i = scopes->stack.len; i > 0; --i) {
        size_t index = c_lsp_scope_index(&scopes->stack.items[i - 1], name);
        if (index != SIZE_MAX) return index;
    }
    return c_lsp_scope_index(&scopes->globals, name);
}

const CNode *c_lsp_enclosing_function(const CNode *unit, int line) {
    for (size_t i = 0; i < unit->body.len; ++i) {
        const CNode *node = unit->body.items[i];
        if ((node->kind == C_AST_NODE_FunctionDef || node->kind == C_AST_NODE_MacroDecl) &&
            node->start.line <= line && line <= node->end.line) return node;
    }
    return NULL;
}

static void visit_local_nodes(const CAstNodeList *nodes, CPos cursor, void *context,
                              CLspVisitLocal visit, CLspVisitLocalDeclaration finish) {
    for (size_t i = 0; i < nodes->len; ++i) {
        const CNode *stmt = nodes->items[i];
        if (!stmt || stmt->start.line > cursor.line) continue;
        if (stmt->kind == C_AST_NODE_DeclStmt && stmt->kids.len) {
            const CNode *declaration = stmt->kids.items[0];
            for (size_t j = 0; j < declaration->kids.len; ++j) {
                const CNode *entry = declaration->kids.items[j];
                if (entry->kind == C_AST_NODE_Declarator && entry->name.len &&
                    !c_ast_position_less(cursor, entry->name_pos)) visit(context, declaration, entry);
            }
            finish(context, declaration);
        }
        visit_local_nodes(&stmt->body, cursor, context, visit, finish);
        visit_local_nodes(&stmt->orelse, cursor, context, visit, finish);
        visit_local_nodes(&stmt->kids, cursor, context, visit, finish);
    }
}

void c_lsp_visit_locals(const CNode *function, CPos cursor, void *context,
                        CLspVisitLocal visit, CLspVisitLocalDeclaration finish) {
    if (!function) return;
    for (size_t i = 0; i < function->params.len; ++i) {
        const CNode *parameter = function->params.items[i];
        if (parameter->name.len && !sv_eq_cstr(str_view(&parameter->name), "..."))
            visit(context, NULL, parameter);
    }
    visit_local_nodes(&function->body, cursor, context, visit, finish);
}
