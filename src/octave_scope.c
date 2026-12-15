#include "octave_scope.h"

void octave_scopes_init(OctaveScopes *scopes) {
    *scopes = (OctaveScopes){0};
    strmap_init(&scopes->all_names, sizeof(bool));
}

void octave_scopes_free(OctaveScopes *scopes) {
    for (size_t i = 0; i < scopes->scopes.len; ++i) {
        OctaveScope *scope = &scopes->scopes.items[i];
        strmap_free(&scope->variables);
        array_free(&scope->commands);
    }
    array_free(&scopes->scopes);
    array_free(&scopes->stack);
    strlist_free(&scopes->parent_names);
    strmap_free(&scopes->all_names);
}

static int current_scope(const OctaveScopes *scopes) {
    return scopes->stack.len ? scopes->stack.items[scopes->stack.len - 1] : -1;
}

void octave_scope_open(OctaveScopes *scopes, bool has_function, bool nested) {
    OctaveScope scope = {.parent = nested ? current_scope(scopes) : -1};
    strmap_init(&scope.variables, sizeof(bool));
    int id = (int)scopes->scopes.len;
    array_push(&scopes->scopes, scope);
    array_push(&scopes->stack, id);
    if (has_function) strlist_push(&scopes->parent_names, SV_LIT(""));
}

void octave_scope_close_function(OctaveScopes *scopes, bool explicit_end) {
    int id = current_scope(scopes);
    scopes->scopes.items[id].explicit_end = explicit_end;
    --scopes->stack.len;
    str_free(&scopes->parent_names.items[--scopes->parent_names.len]);
}

void octave_scope_mark_variable(OctaveScopes *scopes, StrView name) {
    int id = current_scope(scopes);
    if (id >= 0) strmap_put(&scopes->scopes.items[id].variables, name, NULL);
}

void octave_scope_add_command(OctaveScopes *scopes, int node) {
    int id = current_scope(scopes);
    if (id >= 0) array_push(&scopes->scopes.items[id].commands, node);
}

bool octave_scope_name_function(OctaveScopes *scopes, StrView name, StrView file_base,
                                bool qualify_with_file, bool check, bool reject_duplicates) {
    Str qualified = STR_INIT;
    if (qualify_with_file) {
        str_append(&qualified, file_base);
        str_push(&qualified, '>');
        str_append(&qualified, name);
        name = str_view(&qualified);
    }
    bool ok = true;
    if (check) {
        Str full = STR_INIT;
        for (size_t i = 0; i + 1 < scopes->parent_names.len; ++i) {
            StrView parent = str_view(&scopes->parent_names.items[i]);
            if (sv_eq(name, parent)) ok = false;
            str_append(&full, parent);
            str_push(&full, '>');
        }
        str_append(&full, name);
        if (reject_duplicates && strmap_has(&scopes->all_names, str_view(&full))) ok = false;
        if (ok) strmap_put(&scopes->all_names, str_view(&full), NULL);
        str_free(&full);
    }
    if (ok && scopes->parent_names.len) str_set(&scopes->parent_names.items[scopes->parent_names.len - 1], name);
    str_free(&qualified);
    return ok;
}

static bool is_variable(const OctaveScopes *scopes, int id, StrView name) {
    while (id >= 0) {
        const OctaveScope *scope = &scopes->scopes.items[id];
        if (strmap_has(&scope->variables, name)) return true;
        id = scope->parent;
        // Functions without an explicit end are siblings.
        if (id >= 0 && !scopes->scopes.items[id].explicit_end) break;
    }
    return false;
}

int octave_scope_command_conflict(const OctaveScopes *scopes, const OctaveAst *ast, const OctaveTokenBuffer *tokens) {
    for (size_t i = 0; i < scopes->scopes.len; ++i) {
        const OctaveScope *scope = &scopes->scopes.items[i];
        for (size_t j = 0; j < scope->commands.len; ++j) {
            int token = ast->items[scope->commands.items[j]].tok;
            if (is_variable(scopes, (int)i, str_view(&tokens->items[token].text))) return token;
        }
    }
    return -1;
}
