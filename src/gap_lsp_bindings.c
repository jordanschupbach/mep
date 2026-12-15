#include "gap_lsp_bindings.h"

void gap_bindings_init(GapBindings *bindings, size_t token_count) {
    *bindings = (GapBindings){0};
    strmap_init(&bindings->globals, sizeof(int));
    strmap_init(&bindings->bound_from, sizeof(int));
    strmap_init(&bindings->definitions, sizeof(GapTokenList));
    strmap_init(&bindings->fields, sizeof(bool));
    array_resize(&bindings->by_token, token_count);
    for (size_t i = 0; i < token_count; i++) bindings->by_token.items[i] = -1;
}

void gap_bindings_free(GapBindings *bindings) {
    for (size_t i = 0; i < bindings->records.len; i++) str_free(&bindings->records.items[i].name);
    array_free(&bindings->records);
    array_free(&bindings->occurrences);
    array_free(&bindings->by_token);
    strmap_free(&bindings->globals);
    strmap_free(&bindings->bound_from);
    for (size_t i = 0; i < strmap_len(&bindings->definitions); i++) {
        GapTokenList *tokens = strmap_value_at(&bindings->definitions, i);
        array_free(tokens);
    }
    strmap_free(&bindings->definitions);
    strmap_free(&bindings->fields);
    strlist_free(&bindings->definition_names);
    strlist_free(&bindings->field_names);
}

int gap_binding_add(GapBindings *bindings, StrView name, char kind, int decl, int function) {
    int id = (int)bindings->records.len;
    GapBinding binding = {.name = str_from(name), .kind = kind, .decl_tok = decl, .func = function};
    array_push(&bindings->records, binding);
    return id;
}

int gap_binding_global(GapBindings *bindings, StrView name) {
    bool added = false;
    int *id = strmap_put(&bindings->globals, name, &added);
    if (added) *id = gap_binding_add(bindings, name, 'g', -1, -1);
    return *id;
}

void gap_binding_occurrence(GapBindings *bindings, int token, int binding, char how, int function) {
    GapOccurrence occurrence = {token, binding, how, function};
    if (token >= 0 && (size_t)token < bindings->by_token.len)
        bindings->by_token.items[token] = (int)bindings->occurrences.len;
    array_push(&bindings->occurrences, occurrence);
    GapBinding *record = &bindings->records.items[binding];
    switch (how) {
    case 'r': record->reads++; break;
    case 'w': record->writes++; break;
    case 'b': record->isbound++; break;
    case 'u': record->unbinds++; break;
    default: break;
    }
}

const GapOccurrence *gap_binding_at(const GapBindings *bindings, int token) {
    if (token < 0 || (size_t)token >= bindings->by_token.len) return NULL;
    int index = bindings->by_token.items[token];
    return index >= 0 ? &bindings->occurrences.items[index] : NULL;
}

void gap_binding_loop_write(GapBindings *bindings, int token) {
    const GapOccurrence *occurrence = gap_binding_at(bindings, token);
    if (occurrence) bindings->records.items[occurrence->binding].loop_writes++;
}

void gap_binding_mark_bound(GapBindings *bindings, StrView name, int token) {
    bool added = false;
    int *from = strmap_put(&bindings->bound_from, name, &added);
    if (added || *from > token) *from = token;
}

int gap_binding_bound_from(const GapBindings *bindings, StrView name) {
    const int *from = strmap_get(&bindings->bound_from, name);
    return from ? *from : -1;
}
