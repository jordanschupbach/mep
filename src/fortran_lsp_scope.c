#include "fortran_lsp_scope.h"

void fortran_build_scopes(const FortranScopeSource *source, int *by_construct, int *by_stmt,
                          void (*emit)(void *ctx, int index, const FortranScopeEntry *scope), void *ctx) {
    FortranScopeEntry file = {.parent = -1, .last_line = source->line_count};
    emit(ctx, 0, &file);
    by_construct[0] = 0;
    int next = 1;
    for (size_t i = 1; i < source->construct_count; i++) {
        by_construct[i] = -1;
        FortranOutlineConstruct c = source->construct(source->ctx, i);
        if (!fortran_stmt_is_unit(c.kind) && c.kind != FORTRAN_STMT_Block) continue;
        int parent = c.parent;
        bool in_interface = false;
        while (parent > 0 && by_construct[parent] < 0) {
            FortranOutlineConstruct host = source->construct(source->ctx, (size_t)parent);
            if (host.kind == FORTRAN_STMT_Interface) in_interface = true;
            parent = host.parent;
        }
        FortranScopeStmt open = source->stmt(source->ctx, c.open);
        FortranScopeEntry scope = {
            .kind = c.kind, .name = open.name, .construct = (int)i,
            .parent = in_interface ? -1 : (parent >= 0 ? by_construct[parent] : 0),
            .first_line = open.first_line,
            .last_line = c.close >= 0 ? source->stmt(source->ctx, c.close).end_line : source->line_count,
            .interface_body = in_interface,
            .opaque_use = c.kind == FORTRAN_STMT_ModuleProcedureUnit || sv_find(open.prefix, SV_LIT("module"), 0) != SV_NPOS,
        };
        by_construct[i] = next;
        emit(ctx, next++, &scope);
    }
    for (size_t i = 0; i < source->stmt_count; i++) {
        int construct = source->stmt_construct(source->ctx, i);
        while (construct > 0 && by_construct[construct] < 0) {
            construct = source->construct(source->ctx, (size_t)construct).parent;
        }
        by_stmt[i] = construct >= 0 ? by_construct[construct] : 0;
    }
}

int fortran_scope_at_line(const void *ctx, size_t count, int line,
                          FortranScopeBounds (*bounds)(const void *ctx, size_t index)) {
    int best = 0, first = 0;
    for (size_t i = 1; i < count; i++) {
        FortranScopeBounds scope = bounds(ctx, i);
        if (line >= scope.first_line && line <= scope.last_line && (!best || scope.first_line >= first)) {
            best = (int)i;
            first = scope.first_line;
        }
    }
    return best;
}

FortranScopeFlags fortran_scope_inherit(FortranScopeFlags scope, FortranScopeFlags host) {
    if (!scope.has_implicit && host.implicit_none) scope.implicit_none = true;
    if (host.opaque_use) scope.opaque_use = true;
    return scope;
}

bool fortran_scope_trailing_doc(StrView line, int column, StrView comment) {
    if (!sv_starts_with(comment, SV_LIT("!!")) && !sv_starts_with(comment, SV_LIT("!<"))) return false;
    for (size_t i = 0; i < line.len && column > 0 && i < (size_t)column; i++) {
        if (line.ptr[i] != ' ' && line.ptr[i] != '\t') return true;
    }
    return false;
}

static void add_model_scope(void *ctx, int index, const FortranScopeEntry *scope) {
    fortran_model_scope_add(ctx, index, scope);
}

void fortran_build_model(const FortranScopeSource *source, size_t comment_count, FortranModelScopes *scopes,
                         const FortranModelBuildOps *ops, void *ctx) {
    fortran_model_scope_map(scopes, source->construct_count, source->stmt_count);
    fortran_build_scopes(source, scopes->by_construct.items, scopes->by_statement.items, add_model_scope, scopes);
    for (size_t i = 0; i < source->stmt_count; i++) ops->declare(ctx, (int)i, scopes->by_statement.items[i]);
    for (size_t i = 0; i < comment_count; i++) {
        FortranModelComment comment = ops->comment(ctx, i);
        if (fortran_scope_trailing_doc(comment.line, comment.column, comment.text))
            ops->trailing_doc(ctx, comment.row, comment.text);
    }
    for (size_t i = 0; i < scopes->records.len; i++) {
        FortranModelScope *scope = &scopes->records.items[i];
        if (scope->parent > 0) {
            const FortranModelScope *host = &scopes->records.items[scope->parent];
            FortranScopeFlags flags = fortran_scope_inherit(
                (FortranScopeFlags){scope->implicit_none, scope->has_implicit, scope->opaque_use},
                (FortranScopeFlags){host->implicit_none, host->has_implicit, host->opaque_use});
            scope->implicit_none = flags.implicit_none;
            scope->opaque_use = flags.opaque_use;
        }
        fortran_name_index_seal(&scope->names);
    }
    fortran_name_index_seal(&scopes->modules);
    ops->seal_indexes(ctx);
    ops->resolve(ctx);
    ops->lints(ctx);
}

void fortran_model_scopes_init(FortranModelScopes *scopes) {
    fortran_name_index_init(&scopes->modules);
    fortran_name_index_init(&scopes->types);
}

void fortran_model_scope_add(FortranModelScopes *scopes, int index, const FortranScopeEntry *entry) {
    FortranModelScope scope = {
        .construct = entry->construct, .parent = entry->parent,
        .first_line = entry->first_line, .last_line = entry->last_line,
        .kind = entry->kind, .name = str_from(entry->name),
        .opaque_use = entry->opaque_use, .is_interface_body = entry->interface_body,
    };
    fortran_name_index_init(&scope.names);
    if (entry->kind == FORTRAN_STMT_Module || entry->kind == FORTRAN_STMT_Submodule)
        fortran_name_index_put(&scopes->modules, entry->name, index);
    array_push(&scopes->records, scope);
}

void fortran_model_scope_map(FortranModelScopes *scopes, size_t constructs, size_t statements) {
    if (constructs) array_resize(&scopes->by_construct, constructs);
    if (statements) array_resize(&scopes->by_statement, statements);
}

void fortran_model_scopes_free(FortranModelScopes *scopes) {
    for (size_t i = 0; i < scopes->records.len; i++) {
        FortranModelScope *scope = &scopes->records.items[i];
        str_free(&scope->name);
        fortran_name_index_free(&scope->names);
        fortran_uses_free(&scope->uses);
    }
    array_free(&scopes->records);
    array_free(&scopes->by_construct);
    array_free(&scopes->by_statement);
    fortran_name_index_free(&scopes->modules);
    fortran_name_index_free(&scopes->types);
}
