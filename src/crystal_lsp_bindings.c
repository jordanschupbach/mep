#include "crystal_lsp_bindings.h"

#include <stdlib.h>

void crystal_lsp_bind(StrMap* bindings, StrView name, int local) {
    *(int*)strmap_put(bindings, name, NULL) = local;
}

int crystal_lsp_lookup_binding(int scope, StrView name, CrystalBindingScopeRead read, const void* context) {
    while (scope >= 0) {
        const CrystalBindingScope current = read(context, scope);
        const int* local = strmap_get(current.bindings, name);
        if (local) return *local;
        scope = current.closure ? current.parent : -1;
    }
    return -1;
}

void crystal_lsp_visible_bindings(int scope, int line, int column, CrystalBindingScopeRead read_scope,
                                  CrystalBindingLocalRead read_local, CrystalBindingEmit emit, void* context) {
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    while (scope >= 0) {
        const CrystalBindingScope current = read_scope(context, scope);
        size_t* order = strmap_sorted_order(current.bindings);
        const size_t count = strmap_len(current.bindings);
        for (size_t i = 0; i < count; ++i) {
            const int index = *(const int*)strmap_value_at(current.bindings, order[i]);
            const CrystalBindingLocal local = read_local(context, index);
            if (crystal_lsp_position_before(line, column, local.line, local.column)) continue;
            bool added;
            strmap_put(&seen, local.name, &added);
            if (added) emit(context, index);
        }
        free(order);
        scope = current.closure ? current.parent : -1;
    }
    strmap_free(&seen);
}

void crystal_lsp_add_local_occurrence(CrystalLocalOccurrences* all, CrystalLocalOccurrenceChain* chain,
                                      int local, CrystalReference reference) {
    const size_t index = all->len + 1;
    array_push(all, ((CrystalLocalOccurrence){reference, local, 0}));
    if (chain->last) all->items[chain->last - 1].next = index;
    else chain->first = index;
    chain->last = index;
    if (!reference.write) {
        /* A read that introduces a parser-provided local counts as an implicit use. */
        chain->reads += reference.definition ? 2 : 1;
    }
}

void crystal_lsp_free_local_occurrences(CrystalLocalOccurrences* all) {
    array_free(all);
}

int crystal_lsp_local_at_range(const CrystalLocalOccurrences* all, CrystalDiagRange range) {
    for (size_t i = 0; i < all->len; ++i) {
        const CrystalLocalOccurrence* occurrence = &all->items[i];
        const CrystalDiagRange current = occurrence->reference.range;
        if (current.start_line == range.start_line && current.start_col == range.start_col &&
            current.end_line == range.end_line && current.end_col == range.end_col) {
            return occurrence->local;
        }
    }
    return -1;
}

void crystal_lsp_local_references(const CrystalLocalOccurrences* all, CrystalLocalOccurrenceChain chain,
                                  CrystalReferenceEmit emit, void* context) {
    for (size_t i = chain.first; i; i = all->items[i - 1].next) {
        emit(context, all->items[i - 1].reference);
    }
}

typedef struct {
    const CrystalNameOccurrences* names;
    CrystalReferenceEmit emit;
    void* context;
} NamedReferenceQuery;

static CrystalNamedReference read_named_reference(const void* data, size_t index) {
    return ((const NamedReferenceQuery*)data)->names->items[index].name;
}

static void emit_named_reference(void* data, CrystalReference reference) {
    NamedReferenceQuery* query = data;
    query->emit(query->context, reference);
}

void crystal_lsp_collect_references(const CrystalNamedReference* target, const CrystalNameOccurrences* names,
                                    const CrystalLocalOccurrences* locals, CrystalLocalOccurrenceChain local,
                                    CrystalReferenceEmit emit, void* context) {
    if (target) {
        NamedReferenceQuery query = {names, emit, context};
        crystal_lsp_named_references(*target, names->len, read_named_reference, emit_named_reference, &query);
    } else {
        crystal_lsp_local_references(locals, local, emit, context);
    }
}

typedef struct {
    CrystalRenameKind kind;
    StrView replacement;
    size_t lines;
    CrystalPositionLine line_at;
    CrystalRenameEdit emit;
    void* context;
} RenameEdits;

static void emit_rename_edit(void* data, CrystalReference reference) {
    RenameEdits* edits = data;
    const CrystalDiagRange range = reference.range;
    StrView name = edits->replacement;
    if (edits->kind == CRYSTAL_RENAME_INSTANCE && range.start_line >= 0 &&
        (size_t)range.start_line < edits->lines) {
        const StrView line = edits->line_at(edits->context, (size_t)range.start_line);
        name = crystal_lsp_ivar_replacement(line, range.start_col, name);
    }
    edits->emit(edits->context, range, name);
}

bool crystal_lsp_rename_edits(StrView requested, const CrystalNamedReference* target,
                              const CrystalNameOccurrences* names, const CrystalLocalOccurrences* locals,
                              CrystalLocalOccurrenceChain local, size_t lines, CrystalPositionLine line_at,
                              CrystalRenameEdit emit, void* context) {
    CrystalRenameKind kind = CRYSTAL_RENAME_LOCAL;
    if (target) {
        switch (target->kind) {
        case CRYSTAL_NAME_PATH: kind = CRYSTAL_RENAME_PATH; break;
        case CRYSTAL_NAME_INSTANCE_VAR: kind = CRYSTAL_RENAME_INSTANCE; break;
        case CRYSTAL_NAME_CLASS_VAR: kind = CRYSTAL_RENAME_CLASS; break;
        case CRYSTAL_NAME_CALL: case CRYSTAL_NAME_DEFINITION: kind = CRYSTAL_RENAME_METHOD; break;
        }
    }
    size_t add_sigils;
    if (!crystal_lsp_rename_name(requested, kind, &add_sigils)) return false;
    Str prefixed = {0};
    if (add_sigils) {
        str_append_n(&prefixed, "@@", add_sigils);
        str_append(&prefixed, requested);
        requested = str_view(&prefixed);
    }
    RenameEdits edits = {kind, requested, lines, line_at, emit, context};
    crystal_lsp_collect_references(target, names, locals, local, emit_rename_edit, &edits);
    str_free(&prefixed);
    return true;
}

void crystal_lsp_rename_error(Str* error, CrystalRenameStatus status, StrView requested) {
    if (status == CRYSTAL_RENAME_NO_TARGET) {
        str_append(error, SV_LIT("nothing to rename here (a local, an instance variable, or a method or type this file defines)"));
    } else if (status == CRYSTAL_RENAME_INVALID_NAME) {
        str_push(error, '\'');
        str_append(error, requested);
        str_append(error, SV_LIT("' is not a valid name here"));
    }
}
