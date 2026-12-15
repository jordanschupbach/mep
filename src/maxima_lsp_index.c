#include "maxima_lsp_index.h"

static StrView own_text(MxLspIndex *index, StrView text) {
    return text.len ? sv_make(arena_strndup(&index->text, text.ptr, text.len), text.len) : (StrView){0};
}

void mx_lsp_index_init(MxLspIndex *index) {
    *index = (MxLspIndex){0};
    arena_init(&index->text);
}

void mx_lsp_index_free(MxLspIndex *index) {
    for (size_t i = 0; i < index->scopes.len; ++i) array_free(&index->scopes.items[i].bindings);
    array_free(&index->scopes);
    array_free(&index->bindings);
    array_free(&index->occurrences);
    array_free(&index->diagnostics);
    arena_free(&index->text);
    index->opaque = false;
}

int mx_lsp_new_scope(MxLspIndex *index, int parent) {
    const int id = (int)index->scopes.len;
    array_push(&index->scopes, ((MxLspScope){.parent = parent}));
    return id;
}

int mx_lsp_bind(MxLspIndex *index, StrView name, MxLspBindKind kind, MxLexRange range, int scope) {
    const int id = (int)index->bindings.len;
    const MxLspBinding binding = {
        .name = own_text(index, name), .kind = kind, .range = range, .def_range = range,
        .scope = scope, .arity = -1, .min_arity = -1,
    };
    array_push(&index->bindings, binding);
    array_push(&index->scopes.items[scope].bindings, id);
    return id;
}

void mx_lsp_set_signature(MxLspIndex *index, int binding, StrView signature) {
    index->bindings.items[binding].signature = own_text(index, signature);
}

int mx_lsp_lookup(const MxLspIndex *index, StrView name, int scope) {
    for (int current = scope; current >= 0; current = index->scopes.items[current].parent) {
        const MxLspScope *local = &index->scopes.items[current];
        for (size_t i = local->bindings.len; i > 0; --i) {
            const int id = local->bindings.items[i - 1];
            if (sv_eq(index->bindings.items[id].name, name)) return id;
        }
    }
    return -1;
}

int mx_lsp_lookup_local(const MxLspIndex *index, StrView name, int scope) {
    if (scope < 0) return -1;
    const MxLspScope *local = &index->scopes.items[scope];
    for (size_t i = 0; i < local->bindings.len; ++i) {
        const int id = local->bindings.items[i];
        if (sv_eq(index->bindings.items[id].name, name)) return id;
    }
    return -1;
}

static void resolve_occurrence(MxLspIndex *index, MxLspOccurrence *occurrence) {
    occurrence->binding = mx_lsp_lookup(index, occurrence->name, occurrence->scope);
    if (occurrence->binding < 0) return;
    MxLspBinding *binding = &index->bindings.items[occurrence->binding];
    if (occurrence->is_write) {
        ++binding->writes;
    } else {
        ++binding->reads;
    }
}

void mx_lsp_use(MxLspIndex *index, MxLspOccurrence occurrence) {
    occurrence.name = own_text(index, occurrence.name);
    resolve_occurrence(index, &occurrence);
    array_push(&index->occurrences, occurrence);
}

void mx_lsp_resolve_pending(MxLspIndex *index) {
    // A function can be called before its definition appears in the file.
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        MxLspOccurrence *occurrence = &index->occurrences.items[i];
        if (occurrence->binding < 0) resolve_occurrence(index, occurrence);
    }
}

void mx_lsp_index_diagnostic(MxLspIndex *index, MxLexRange range, MxLspSeverity severity, StrView code,
                             const StrView *parts, size_t count) {
    size_t length = 0;
    for (size_t i = 0; i < count; ++i) length += parts[i].len;
    char *message = arena_alloc(&index->text, length + 1);
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        if (parts[i].len != 0) memcpy(message + offset, parts[i].ptr, parts[i].len);
        offset += parts[i].len;
    }
    message[length] = '\0';
    array_push(&index->diagnostics, ((MxLspIndexDiagnostic){range, severity, own_text(index, code), sv_make(message, length)}));
}

int mx_lsp_occurrence_at(const MxLspIndex *index, int line, int col) {
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        if (mx_lex_range_contains(index->occurrences.items[i].range, line, col)) return (int)i;
    }
    return -1;
}

int mx_lsp_binding_at(const MxLspIndex *index, int line, int col) {
    for (size_t i = 0; i < index->bindings.len; ++i) {
        if (mx_lex_range_contains(index->bindings.items[i].range, line, col)) return (int)i;
    }
    return -1;
}

int mx_lsp_resolved_binding_at(const MxLspIndex *index, int line, int col) {
    const int occurrence = mx_lsp_occurrence_at(index, line, col);
    const int binding = occurrence >= 0 ? index->occurrences.items[occurrence].binding : -1;
    return binding >= 0 ? binding : mx_lsp_binding_at(index, line, col);
}
